/*
 * prx_parse.c - parser for search and replace patterns, plus resolution of
 * replace pattern references against the search pattern.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "prx_internal.h"

typedef enum parse_mode { MODE_SEARCH, MODE_REPLACE } parse_mode;

/* Terminators of a sequence */
#define TERM_GROUP 1 /* stop at "|>"       */
#define TERM_ARG 2   /* stop at ',' or '>' */

typedef struct parser {
    const cp_t *s;
    size_t n;
    size_t i;
    parse_mode mode;
    arena *mem;
    prx_error *err;
    int failed;
    int repl_group_depth; /* replace pattern: nesting inside group bodies */
    nodelist registry;    /* search pattern: every class/group node      */
    int nrefs;            /* replace pattern: number of references        */
} parser;

static const char class_letters[] = "lwndaprsvcg"; /* class_kind order */

/* ------------------------------------------------------------------------ */
/* Helpers                                                                  */
/* ------------------------------------------------------------------------ */

static void fail(parser *p, size_t pos, const char *fmt, const char *arg)
{
    if (p->failed)
        return;
    p->failed = 1;
    prx_set_error(p->err, PRX_SYNTAX_ERROR,
                  p->mode == MODE_SEARCH ? PRX_SOURCE_SEARCH
                                         : PRX_SOURCE_REPLACE,
                  (int)pos + 1, fmt, arg ? arg : "");
}

static void fail_oom(parser *p)
{
    if (p->failed)
        return;
    p->failed = 1;
    prx_set_error(p->err, PRX_OUT_OF_MEMORY, PRX_SOURCE_NONE, 0,
                  "out of memory");
}

static cp_t peek(const parser *p, size_t off)
{
    return p->i + off < p->n ? p->s[p->i + off] : 0;
}

static int at_end(const parser *p)
{
    return p->i >= p->n;
}

static void list_push(parser *p, nodelist *l, node *nd)
{
    if (!nd)
        return;
    if (l->n == l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 4;
        node **items = (node **)arena_grow(p->mem, l->items,
                                           l->n * sizeof(node *),
                                           cap * sizeof(node *));
        if (!items) {
            fail_oom(p);
            return;
        }
        l->items = items;
        l->cap = cap;
    }
    l->items[l->n++] = nd;
}

static node *new_node(parser *p, node_type type, size_t pos)
{
    node *nd = (node *)arena_alloc(p->mem, sizeof(node));
    if (!nd) {
        fail_oom(p);
        return NULL;
    }
    nd->type = type;
    nd->id = -1;
    nd->pos = (int)pos;
    nd->ref_index = -1;
    return nd;
}

static void text_push(parser *p, node *nd, cp_t c)
{
    if (nd->text_len + 1 > nd->text_cap) {
        size_t cap = nd->text_cap ? nd->text_cap * 2 : 16;
        cp_t *t = (cp_t *)arena_grow(p->mem, nd->text,
                                     nd->text_len * sizeof(cp_t),
                                     cap * sizeof(cp_t));
        if (!t) {
            fail_oom(p);
            return;
        }
        nd->text = t;
        nd->text_cap = cap;
    }
    nd->text[nd->text_len++] = c;
}

/* Appends a character to the literal at the end of `out` (creating it). */
static void literal_add(parser *p, nodelist *out, cp_t c, int escaped,
                        size_t pos)
{
    node *last = out->n ? out->items[out->n - 1] : NULL;
    if (!last || last->type != N_LITERAL) {
        last = new_node(p, N_LITERAL, pos);
        if (!last)
            return;
        list_push(p, out, last);
    }
    text_push(p, last, c);
    if (!escaped && prx_is_space(c))
        last->trailing_spaces++;
    else
        last->trailing_spaces = 0;
}

/* Removes unescaped spaces at the end of a function argument. */
static void trim_trailing_spaces(nodelist *l)
{
    node *last = l->n ? l->items[l->n - 1] : NULL;
    if (!last || last->type != N_LITERAL)
        return;
    last->text_len -= (size_t)last->trailing_spaces;
    last->trailing_spaces = 0;
    if (last->text_len == 0)
        l->n--;
}

static void skip_spaces(parser *p)
{
    while (!at_end(p) && prx_is_space(p->s[p->i]))
        p->i++;
}

/* Parses an unsigned decimal number; returns -1 if there are no digits and
 * -2 if the value exceeds `limit`. */
static long parse_number(parser *p, long limit)
{
    long v = 0;
    int any = 0;
    while (!at_end(p) && prx_is_digit(p->s[p->i])) {
        any = 1;
        if (v <= limit)
            v = v * 10 + (long)(p->s[p->i] - '0');
        p->i++;
    }
    if (!any)
        return -1;
    return v > limit ? -2 : v;
}

static int parse_id(parser *p)
{
    size_t pos = p->i;
    long v = parse_number(p, PRX_MAX_ID);
    if (v == -2) {
        fail(p, pos, "identifier is out of range (0..32767)%s", NULL);
        return -1;
    }
    return (int)v; /* -1 when omitted */
}

static int kind_from_letter(cp_t c)
{
    const char *q;
    if (c == 0 || c > 0x7F)
        return -1;
    q = strchr(class_letters, (int)c);
    return q ? (int)(q - class_letters) : -1;
}

static char letter_from_kind(int kind)
{
    return class_letters[kind];
}

/* Default repetition bounds when no {min,max} is written. */
static void set_default_quant(node *nd)
{
    if (nd->type == N_GROUP) {
        nd->qmin = 1; /* {1,} */
        nd->qmax = PRX_INF;
        return;
    }
    switch (nd->kind) {
    case K_WORD:      /* <w> = <l>{1,} */
    case K_NUMBER:    /* <n> = <d>{1,} */
    case K_PRINTABLE:
    case K_NONSPACE:
        nd->qmin = 1;
        nd->qmax = PRX_INF;
        break;
    case K_ANY:
        nd->qmin = 0;
        nd->qmax = PRX_INF;
        break;
    default:
        nd->qmin = 1;
        nd->qmax = 1;
        break;
    }
}

/* Parses an optional {min,max} / {num} / {min,} after a class or group. */
static void parse_quant_opt(parser *p, node *nd)
{
    size_t start = p->i;
    long lo, hi;
    set_default_quant(nd);
    if (peek(p, 0) != '{')
        return;
    if (p->mode == MODE_REPLACE && p->repl_group_depth > 0) {
        fail(p, start,
             "the number of repetitions cannot be changed inside a group in "
             "the replace pattern%s",
             NULL);
        return;
    }
    p->i++;
    skip_spaces(p);
    lo = parse_number(p, PRX_MAX_REPEAT);
    if (lo < 0) {
        fail(p, p->i,
             lo == -2 ? "repetition count is too large%s"
                      : "expected a number in {min,max}%s",
             NULL);
        return;
    }
    skip_spaces(p);
    if (peek(p, 0) == '}') {
        hi = lo;
    } else if (peek(p, 0) == ',') {
        p->i++;
        skip_spaces(p);
        if (peek(p, 0) == '}') {
            hi = PRX_INF;
        } else {
            hi = parse_number(p, PRX_MAX_REPEAT);
            if (hi < 0) {
                fail(p, p->i,
                     hi == -2 ? "repetition count is too large%s"
                              : "expected a number or '}' in {min,max}%s",
                     NULL);
                return;
            }
            skip_spaces(p);
        }
    } else {
        fail(p, p->i, "expected ',' or '}' in {min,max}%s", NULL);
        return;
    }
    if (peek(p, 0) != '}') {
        fail(p, p->i, "expected '}' to close {min,max}%s", NULL);
        return;
    }
    p->i++;
    if (hi != PRX_INF && hi < lo) {
        fail(p, start, "maximum is less than minimum in {min,max}%s", NULL);
        return;
    }
    nd->has_quant = 1;
    nd->qmin = (int)lo;
    nd->qmax = (int)hi;
}

static void format_ref(char *buf, const node *nd);

/* Search pattern: identifiers must be unique per class kind. */
static void register_search_node(parser *p, node *nd)
{
    size_t i;
    if (p->mode != MODE_SEARCH)
        return;
    if (nd->id >= 0) {
        for (i = 0; i < p->registry.n; i++) {
            node *o = p->registry.items[i];
            if (o->kind == nd->kind && o->id == nd->id) {
                char buf[16];
                format_ref(buf, nd);
                fail(p, (size_t)nd->pos,
                     "identifier <%s> is used more than once in the search "
                     "pattern",
                     buf);
                return;
            }
        }
    }
    list_push(p, &p->registry, nd);
}

/* ------------------------------------------------------------------------ */
/* Recursive descent                                                        */
/* ------------------------------------------------------------------------ */

static void parse_seq(parser *p, nodelist *out, int term);

/* After "<|" or "<g#|": content up to "|>" followed by an optional
 * quantifier. */
static node *parse_group_body(parser *p, size_t start, int id)
{
    node *g = new_node(p, N_GROUP, start);
    if (!g)
        return NULL;
    g->kind = K_GROUP;
    g->id = id;
    if (p->mode == MODE_REPLACE)
        p->repl_group_depth++;
    parse_seq(p, &g->children, TERM_GROUP);
    if (p->mode == MODE_REPLACE)
        p->repl_group_depth--;
    if (p->failed)
        return NULL;
    if (!(peek(p, 0) == '|' && peek(p, 1) == '>')) {
        fail(p, start, "group is not closed with '|>'%s", NULL);
        return NULL;
    }
    p->i += 2;
    parse_quant_opt(p, g);
    if (p->mode == MODE_REPLACE)
        p->nrefs++;
    register_search_node(p, g);
    return g;
}

/* Parses a construct starting with '<'. */
static node *parse_angle(parser *p)
{
    size_t start = p->i;
    int kind, id;
    cp_t c;
    node *nd;

    p->i++; /* '<' */
    if (peek(p, 0) == '|') {
        p->i++;
        return parse_group_body(p, start, -1);
    }
    c = peek(p, 0);
    kind = kind_from_letter(c);
    if (kind < 0) {
        fail(p, start,
             "unknown class after '<' (expected l, w, n, d, a, p, v, c, r, s, g or "
             "'|'; use \\< for a literal '<')%s",
             NULL);
        return NULL;
    }
    p->i++;
    id = parse_id(p);
    if (p->failed)
        return NULL;

    if (kind == K_GROUP) {
        if (peek(p, 0) == '|') {
            p->i++;
            return parse_group_body(p, start, id);
        }
        if (p->mode == MODE_REPLACE && peek(p, 0) == '>') {
            p->i++;
            nd = new_node(p, N_GROUP, start);
            if (!nd)
                return NULL;
            nd->kind = K_GROUP;
            nd->id = id;
            nd->short_form = 1;
            parse_quant_opt(p, nd);
            p->nrefs++;
            return nd;
        }
        fail(p, p->i,
             p->mode == MODE_REPLACE ? "expected '|' or '>' after <g%s"
                                     : "expected '|' after <g%s",
             NULL);
        return NULL;
    }

    nd = new_node(p, N_CLASS, start);
    if (!nd)
        return NULL;
    nd->kind = kind;
    nd->id = id;

    if (kind == K_RANGE || kind == K_STRING) {
        if (peek(p, 0) == ':') {
            p->i++;
            while (!at_end(p) && p->s[p->i] != '>') {
                cp_t ch = p->s[p->i];
                if (ch == '\\') {
                    if (p->i + 1 >= p->n) {
                        fail(p, p->i, "dangling escape character '\\'%s",
                             NULL);
                        return NULL;
                    }
                    text_push(p, nd, p->s[p->i + 1]);
                    p->i += 2;
                    continue;
                }
                if (ch == '<') {
                    fail(p, p->i,
                         "unescaped '<' inside <r:...>/<s:...> (use \\<)%s",
                         NULL);
                    return NULL;
                }
                text_push(p, nd, ch);
                p->i++;
            }
            if (at_end(p)) {
                fail(p, start, "class is not closed with '>'%s", NULL);
                return NULL;
            }
            p->i++; /* '>' */
            if (nd->text_len == 0 && p->mode == MODE_SEARCH) {
                fail(p, start,
                     kind == K_RANGE ? "empty character set in <r:...>%s"
                                     : "empty string in <s:...>%s",
                     NULL);
                return NULL;
            }
        } else if (p->mode == MODE_REPLACE && peek(p, 0) == '>') {
            p->i++;
        } else {
            fail(p, p->i,
                 kind == K_RANGE ? "expected ':' after <r (e.g. <r1:abc>)%s"
                                 : "expected ':' after <s (e.g. <s1:abc>)%s",
                 NULL);
            return NULL;
        }
    } else {
        if (peek(p, 0) != '>') {
            fail(p, p->i, "expected '>' to close the class%s", NULL);
            return NULL;
        }
        p->i++;
    }
    parse_quant_opt(p, nd);
    if (p->mode == MODE_REPLACE)
        p->nrefs++;
    register_search_node(p, nd);
    return nd;
}

/* Tries the compact form of the first function argument:
 *   w1          -> <w1>
 *   w1{2}       -> <w1>{2}
 *   g1          -> <g1>
 *   g1:content  -> <g1|content|>
 * Returns NULL (without consuming input) when the argument is not compact. */
static node *parse_compact_arg(parser *p)
{
    size_t start = p->i, j;
    int kind, id;
    node *nd;
    cp_t c = peek(p, 0);

    kind = kind_from_letter(c);
    if (kind < 0)
        return NULL;
    j = p->i + 1;
    while (j < p->n && prx_is_digit(p->s[j]))
        j++;
    if (kind == K_GROUP && j < p->n && p->s[j] == ':') {
        p->i++;
        id = parse_id(p);
        if (p->failed)
            return NULL;
        p->i++; /* ':' */
        nd = new_node(p, N_GROUP, start);
        if (!nd)
            return NULL;
        nd->kind = K_GROUP;
        nd->id = id;
        p->repl_group_depth++;
        parse_seq(p, &nd->children, TERM_ARG);
        p->repl_group_depth--;
        trim_trailing_spaces(&nd->children);
        set_default_quant(nd);
        p->nrefs++;
        return nd;
    }
    /* a bare class/group reference must be followed by ',', '>' or '{' */
    {
        size_t k = j;
        while (k < p->n && prx_is_space(p->s[k]))
            k++;
        if (!(k < p->n &&
              (p->s[k] == ',' || p->s[k] == '>' || p->s[k] == '{')))
            return NULL;
        if (p->s[k] == '{' && k != j)
            return NULL;
    }
    p->i++;
    id = parse_id(p);
    if (p->failed)
        return NULL;
    nd = new_node(p, kind == K_GROUP ? N_GROUP : N_CLASS, start);
    if (!nd)
        return NULL;
    nd->kind = kind;
    nd->id = id;
    nd->short_form = kind == K_GROUP;
    parse_quant_opt(p, nd);
    skip_spaces(p);
    p->nrefs++;
    return nd;
}

static node *parse_func(parser *p)
{
    static const struct {
        const char *name;
        func_kind kind;
        int nargs;
    } funcs[] = {
        {"uc", F_UC, 1}, {"lc", F_LC, 1}, {"ar", F_AR, 3},
        {"al", F_AL, 3}, {"map", F_MAP, 3}, {"add", F_ADD, 2},
    };
    size_t start = p->i, k;
    char name[16];
    int nlen = 0, f = -1, i;
    node *nd;
    nodelist args[8];
    int nargs = 0;

    p->i++; /* '@' */
    while (!at_end(p) && p->s[p->i] < 0x80 &&
           ((p->s[p->i] >= 'a' && p->s[p->i] <= 'z') ||
            (p->s[p->i] >= 'A' && p->s[p->i] <= 'Z'))) {
        if (nlen < (int)sizeof(name) - 1)
            name[nlen++] = (char)p->s[p->i];
        p->i++;
    }
    name[nlen] = 0;
    for (k = 0; k < sizeof(funcs) / sizeof(funcs[0]); k++)
        if (strcmp(funcs[k].name, name) == 0)
            f = (int)k;
    if (f < 0) {
        fail(p, start,
             nlen ? "unknown function '@%s' (use \\@ for a literal '@')"
                  : "expected a function name after '@'%s (use \\@ for a "
                    "literal '@')",
             name);
        return NULL;
    }
    if (peek(p, 0) != '<') {
        fail(p, p->i, "expected '<' after function name '@%s'", name);
        return NULL;
    }
    p->i++;
    memset(args, 0, sizeof(args));
    for (;;) {
        node *compact = NULL;
        if (nargs == (int)(sizeof(args) / sizeof(args[0]))) {
            fail(p, p->i, "too many arguments for '@%s'", name);
            return NULL;
        }
        skip_spaces(p);
        if (nargs == 0)
            compact = parse_compact_arg(p);
        if (p->failed)
            return NULL;
        if (compact) {
            list_push(p, &args[nargs], compact);
        } else {
            parse_seq(p, &args[nargs], TERM_ARG);
            trim_trailing_spaces(&args[nargs]);
        }
        if (p->failed)
            return NULL;
        nargs++;
        if (peek(p, 0) == ',') {
            p->i++;
            continue;
        }
        if (peek(p, 0) == '>') {
            p->i++;
            break;
        }
        fail(p, start, "function '@%s' is not closed with '>'", name);
        return NULL;
    }
    if (nargs != funcs[f].nargs) {
        fail(p, start,
             funcs[f].nargs == 1
                 ? "function '@%s' takes exactly 1 argument"
                 : (funcs[f].nargs == 2
                        ? "function '@%s' takes exactly 2 arguments"
                        : "function '@%s' takes exactly 3 arguments"),
             name);
        return NULL;
    }
    nd = new_node(p, N_FUNC, start);
    if (!nd)
        return NULL;
    nd->kind = (int)funcs[f].kind;
    nd->nargs = nargs;
    nd->args = (nodelist *)arena_alloc(p->mem, sizeof(nodelist) * nargs);
    if (!nd->args) {
        fail_oom(p);
        return NULL;
    }
    for (i = 0; i < nargs; i++)
        nd->args[i] = args[i];
    return nd;
}

static void parse_seq(parser *p, nodelist *out, int term)
{
    while (!at_end(p) && !p->failed) {
        size_t pos = p->i;
        cp_t c = p->s[p->i];
        if ((term & TERM_GROUP) && c == '|' && peek(p, 1) == '>')
            return;
        if ((term & TERM_ARG) && (c == ',' || c == '>'))
            return;
        switch (c) {
        case '\\':
            if (p->i + 1 >= p->n) {
                fail(p, pos, "dangling escape character '\\'%s", NULL);
                return;
            }
            literal_add(p, out, p->s[p->i + 1], 1, pos);
            p->i += 2;
            break;
        case '<':
            list_push(p, out, parse_angle(p));
            break;
        case '@':
            if (p->mode == MODE_SEARCH) {
                fail(p, pos,
                     "functions are not allowed in the search pattern (use "
                     "\\@ for a literal '@')%s",
                     NULL);
                return;
            }
            list_push(p, out, parse_func(p));
            break;
        case '{':
            fail(p, pos,
                 "{min,max} must directly follow a class or a group (use \\{ "
                 "for a literal '{')%s",
                 NULL);
            return;
        case '}':
            fail(p, pos, "unexpected '}' (use \\} for a literal '}')%s",
                 NULL);
            return;
        case '>':
            fail(p, pos, "unexpected '>' (use \\> for a literal '>')%s",
                 NULL);
            return;
        default:
            literal_add(p, out, c, 0, pos);
            p->i++;
            break;
        }
    }
}

/* ------------------------------------------------------------------------ */
/* Search tree annotation                                                   */
/* ------------------------------------------------------------------------ */

/* Specificity of an element: when several elements could consume the same
 * character, the more specific one is preferred. */
static int specificity(const node *nd)
{
    if (nd->type == N_LITERAL)
        return 5;
    switch (nd->kind) {
    case K_STRING:
        return 5;
    case K_LETTER:
    case K_DIGIT:
    case K_RANGE:
        return 4;
    case K_CHAR:
        return 3;
    case K_WORD:
    case K_NUMBER:
        return 2;
    case K_NONSPACE:
    case K_PRINTABLE:
        return 1;
    default: /* K_ANY */
        return 0;
    }
}

static int annotate_search(nodelist *l, node *parent, int nest, int *order)
{
    size_t i;
    int slots = 0;
    for (i = 0; i < l->n; i++) {
        node *nd = l->items[i];
        nd->parent = parent;
        nd->nest = nest;
        nd->order = (*order)++;
        if (nd->type == N_LITERAL || nd->type == N_CLASS)
            nd->spec = specificity(nd);
        if (nd->type == N_CLASS || nd->type == N_GROUP)
            nd->slot = slots++;
        if (nd->type == N_GROUP)
            nd->nslots = annotate_search(&nd->children, nd, nest + 1, order);
    }
    return slots;
}

/* ------------------------------------------------------------------------ */
/* Replace pattern resolution                                               */
/* ------------------------------------------------------------------------ */

typedef struct resolver {
    parser *p;
    const nodelist *search_registry;
    const nodelist *search_root;
    int next_ref;
} resolver;

static const node *find_by_id(const resolver *r, int kind, int id)
{
    size_t i;
    for (i = 0; i < r->search_registry->n; i++) {
        const node *nd = r->search_registry->items[i];
        if (nd->kind == kind && nd->id == id)
            return nd;
    }
    return NULL;
}

static void format_ref(char *buf, const node *nd)
{
    char *q = buf;
    *q++ = letter_from_kind(nd->kind);
    if (nd->id >= 0) {
        char digits[8];
        int k = 0, id = nd->id;
        do {
            digits[k++] = (char)('0' + id % 10);
            id /= 10;
        } while (id);
        while (k)
            *q++ = digits[--k];
    }
    *q = 0;
}

static void resolve_list(resolver *r, nodelist *l, const node *ctx);

/* Resolves a reference of the replace pattern to its search node.
 * `ctx` is the search group whose body is being resolved (NULL at the top
 * level): inside a group body only the classes and groups that are direct
 * members of that search group may be referenced. */
static void resolve_node(resolver *r, node *nd, const node *ctx)
{
    parser *p = r->p;
    char ref[16], owner[16];
    const node *t;
    int i;

    if (p->failed)
        return;
    switch (nd->type) {
    case N_LITERAL:
        return;
    case N_FUNC:
        for (i = 0; i < nd->nargs; i++)
            resolve_list(r, &nd->args[i], ctx);
        return;
    case N_CLASS:
    case N_GROUP:
        break;
    }
    format_ref(ref, nd);
    if (nd->id < 0) {
        fail(p, (size_t)nd->pos,
             nd->type == N_GROUP
                 ? "group <%s> needs an identifier: the replace pattern may "
                   "only refer to groups of the search pattern by identifier"
                 : "<%s> needs an identifier: the replace pattern may only "
                   "refer to classes of the search pattern by identifier",
             ref);
        return;
    }
    t = find_by_id(r, nd->kind, nd->id);
    if (!t) {
        fail(p, (size_t)nd->pos, "<%s> is not defined in the search pattern",
             ref);
        return;
    }
    /* an element that lives inside a search group can only be used in the
     * body of that group: not at the top level and not in an enclosing or
     * any other group */
    if (!ctx && t->parent) {
        char msg[80];
        if (t->parent->id >= 0)
            format_ref(owner, t->parent);
        else
            strcpy(owner, "|...|");
        snprintf(msg, sizeof(msg), "%s> belongs to group <%s", ref, owner);
        fail(p, (size_t)nd->pos,
             "<%s> in the search pattern and can only be used inside "
             "that group",
             msg);
        return;
    }
    if (ctx && t->parent != ctx) {
        char msg[80];
        format_ref(owner, ctx);
        snprintf(msg, sizeof(msg), "%s> inside group <%s", ref, owner);
        fail(p, (size_t)nd->pos,
             "<%s>: only classes and groups that belong to this group in the "
             "search pattern may be used here",
             msg);
        return;
    }
    nd->target = t;
    nd->ref_index = r->next_ref++;
    if (nd->type == N_GROUP && !nd->short_form)
        resolve_list(r, &nd->children, t);
}

static void resolve_list(resolver *r, nodelist *l, const node *ctx)
{
    size_t i;
    for (i = 0; i < l->n && !r->p->failed; i++)
        resolve_node(r, l->items[i], ctx);
}

/* ------------------------------------------------------------------------ */
/* Entry point                                                              */
/* ------------------------------------------------------------------------ */

static int decode_pattern(const char *src, cp_t **out, size_t *len,
                          prx_error *err)
{
    *out = prx_utf8_decode(src, len);
    if (!*out) {
        prx_set_error(err, PRX_OUT_OF_MEMORY, PRX_SOURCE_NONE, 0,
                      "out of memory");
        return 0;
    }
    return 1;
}

prx_status prx_parse_program(prx_program *prog, const char *search,
                             const char *replace, prx_error *err)
{
    parser ps, pr;
    cp_t *s_cp = NULL, *r_cp = NULL;
    size_t s_len = 0, r_len = 0;
    prx_status st = PRX_OK;

    if (!decode_pattern(search, &s_cp, &s_len, err))
        return PRX_OUT_OF_MEMORY;
    if (!decode_pattern(replace, &r_cp, &r_len, err)) {
        free(s_cp);
        return PRX_OUT_OF_MEMORY;
    }

    /* search pattern */
    memset(&ps, 0, sizeof(ps));
    ps.s = s_cp;
    ps.n = s_len;
    ps.mode = MODE_SEARCH;
    ps.mem = &prog->mem;
    ps.err = err;
    parse_seq(&ps, &prog->search, 0);
    if (!ps.failed && !at_end(&ps))
        fail(&ps, ps.i,
             "unexpected '|>' outside of a group (use \\| or \\>)%s", NULL);
    if (ps.failed) {
        st = err ? err->status : PRX_SYNTAX_ERROR;
        goto done;
    }
    {
        int order = 0;
        prog->root_slots = annotate_search(&prog->search, NULL, 0, &order);
    }

    /* replace pattern */
    memset(&pr, 0, sizeof(pr));
    pr.s = r_cp;
    pr.n = r_len;
    pr.mode = MODE_REPLACE;
    pr.mem = &prog->mem;
    pr.err = err;
    parse_seq(&pr, &prog->replace, 0);
    if (!pr.failed && !at_end(&pr))
        fail(&pr, pr.i,
             "unexpected '|>' outside of a group (use \\| or \\>)%s", NULL);
    if (!pr.failed) {
        resolver r;
        r.p = &pr;
        r.search_registry = &ps.registry;
        r.search_root = &prog->search;
        r.next_ref = 0;
        resolve_list(&r, &prog->replace, NULL);
        prog->nrefs = r.next_ref;
    }
    if (pr.failed) {
        st = err ? err->status : PRX_SYNTAX_ERROR;
        goto done;
    }
    if (prog->mem.oom) {
        prx_set_error(err, PRX_OUT_OF_MEMORY, PRX_SOURCE_NONE, 0,
                      "out of memory");
        st = PRX_OUT_OF_MEMORY;
    }
done:
    free(s_cp);
    free(r_cp);
    return st;
}
