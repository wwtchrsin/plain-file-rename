/*
 * prx_replace.c - evaluation of replace patterns and the public API.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "prx_internal.h"

/* A value captured by the search pattern: one unit of a class (a character,
 * or one copy of the <s:STR> string) or one repetition of a group. */
typedef struct item {
    span sp;
    const rep *r; /* group repetition, NULL for class units */
} item;

typedef struct itemvec {
    item *v;
    size_t n, cap;
    int oom;
} itemvec;

/* How many values of each referenced class/group have been consumed by
 * quantified references in the current part of the output. A new table is
 * used for the top level and for every evaluated group repetition. */
typedef struct cursor_table {
    const node **keys;
    int *used;
    int n;
} cursor_table;

typedef struct ectx {
    const prx_program *prog;
    const cp_t *in;
    arena *mem;
    prx_error *err;
    int oom;
    int failed;
} ectx;

/* ------------------------------------------------------------------------ */
/* Helpers                                                                  */
/* ------------------------------------------------------------------------ */

static void items_push(itemvec *v, int start, int end, const rep *r)
{
    if (v->oom)
        return;
    if (v->n == v->cap) {
        size_t cap = v->cap ? v->cap * 2 : 16;
        item *t = (item *)realloc(v->v, cap * sizeof(item));
        if (!t) {
            v->oom = 1;
            return;
        }
        v->v = t;
        v->cap = cap;
    }
    v->v[v->n].sp.start = start;
    v->v[v->n].sp.end = end;
    v->v[v->n].r = r;
    v->n++;
}

static void ref_name(char *buf, const node *nd)
{
    static const char letters[] = "lwndaprsg";
    char *q = buf;
    *q++ = letters[nd->kind];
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

/* Copies a code point string into a short UTF-8 string for messages. */
static void short_text(char *buf, size_t size, const cp_t *s, size_t n)
{
    char *u;
    if (n > 40)
        n = 40;
    u = prx_utf8_encode(s, n);
    if (!u) {
        buf[0] = 0;
        return;
    }
    strncpy(buf, u, size - 1);
    buf[size - 1] = 0;
    free(u);
}

/* Records why the replace pattern could not be applied; returns 0. */
static int eval_fail(ectx *e, const char *fmt, ...)
{
    if (!e->failed) {
        va_list ap;
        e->failed = 1;
        e->err->status = PRX_NO_MATCH;
        e->err->source = PRX_SOURCE_REPLACE;
        e->err->position = 0;
        va_start(ap, fmt);
        vsnprintf(e->err->message, sizeof(e->err->message), fmt, ap);
        va_end(ap);
    }
    return 0;
}

static int cursor_init(ectx *e, cursor_table *ct)
{
    int n = e->prog->nrefs ? e->prog->nrefs : 1;
    ct->n = 0;
    ct->keys = (const node **)arena_alloc(e->mem, sizeof(node *) * (size_t)n);
    ct->used = (int *)arena_alloc(e->mem, sizeof(int) * (size_t)n);
    if (!ct->keys || !ct->used) {
        e->oom = 1;
        return 0;
    }
    return 1;
}

static int *cursor_get(cursor_table *ct, const node *key)
{
    int i;
    for (i = 0; i < ct->n; i++)
        if (ct->keys[i] == key)
            return &ct->used[i];
    ct->keys[ct->n] = key;
    ct->used[ct->n] = 0;
    return &ct->used[ct->n++];
}

/* ------------------------------------------------------------------------ */
/* Collecting values                                                        */
/* ------------------------------------------------------------------------ */

static int is_inside(const node *owner, const node *nd)
{
    const node *p;
    if (!owner)
        return 1;
    for (p = nd->parent; p; p = p->parent)
        if (p == owner)
            return 1;
    return 0;
}

static void gather_down(const scope *s, const node *t, itemvec *out)
{
    const slot *sl;
    int i;
    if (t->parent == s->owner) {
        sl = &s->slots[t->slot];
        if (t->type == N_CLASS) {
            int unit = t->kind == K_STRING ? (int)t->text_len : 1, p;
            if (!sl->matched)
                return;
            for (p = sl->sp.start; p < sl->sp.end; p += unit)
                items_push(out, p, p + unit, NULL);
        } else {
            for (i = 0; i < sl->nreps; i++)
                items_push(out, sl->reps[i]->sp.start, sl->reps[i]->sp.end,
                           sl->reps[i]);
        }
        return;
    }
    {
        /* t lives in a nested group: collect it from every repetition */
        const node *c = t;
        while (c->parent != s->owner)
            c = c->parent;
        sl = &s->slots[c->slot];
        for (i = 0; i < sl->nreps; i++)
            gather_down(&sl->reps[i]->sc, t, out);
    }
}

/* All values of the search node `t` visible from scope `sc`: values in the
 * current group repetition when `t` belongs to it, otherwise values from all
 * repetitions of the enclosing scope that contains `t`. */
static void gather(const scope *sc, const node *t, itemvec *out)
{
    const scope *s = sc;
    while (s && !is_inside(s->owner, t))
        s = s->parent;
    if (s)
        gather_down(s, t, out);
}

/* ------------------------------------------------------------------------ */
/* Evaluation                                                               */
/* ------------------------------------------------------------------------ */

static int eval_list(ectx *e, const nodelist *l, const scope *sc,
                     cursor_table *ct, cpbuf *out);

static int eval_ref(ectx *e, const node *nd, const scope *sc,
                    cursor_table *ct, cpbuf *out)
{
    itemvec items;
    size_t first = 0, count, i;
    int ok = 1;
    char name[16];

    memset(&items, 0, sizeof(items));
    gather(sc, nd->target, &items);
    if (items.oom) {
        free(items.v);
        e->oom = 1;
        return 0;
    }
    count = items.n;
    if (nd->has_quant) {
        int *used = cursor_get(ct, nd->target);
        long avail = (long)items.n - *used;
        long take;
        if (avail < nd->qmin) {
            ref_name(name, nd);
            free(items.v);
            if (*used == 0)
                return eval_fail(e,
                                 "<%s> has %ld value(s), but at least %ld "
                                 "are required",
                                 name, (long)items.n, (long)nd->qmin);
            return eval_fail(e,
                             "<%s> has %ld unused value(s) left, but at "
                             "least %ld are required",
                             name, avail, (long)nd->qmin);
        }
        take = (nd->qmax == PRX_INF || avail < nd->qmax) ? avail : nd->qmax;
        first = (size_t)*used;
        count = (size_t)take;
        *used += (int)take;
    }
    for (i = first; i < first + count && ok; i++) {
        const item *it = &items.v[i];
        if (nd->type == N_GROUP && !nd->short_form) {
            cursor_table inner;
            if (!cursor_init(e, &inner)) {
                ok = 0;
                break;
            }
            ok = eval_list(e, &nd->children, &it->r->sc, &inner, out);
        } else {
            cpbuf_append(out, e->in + it->sp.start,
                         (size_t)(it->sp.end - it->sp.start));
        }
    }
    free(items.v);
    return ok;
}

static void trim(const cpbuf *b, size_t *from, size_t *to)
{
    size_t s = 0, t = b->len;
    while (s < t && prx_is_space(b->data[s]))
        s++;
    while (t > s && prx_is_space(b->data[t - 1]))
        t--;
    *from = s;
    *to = t;
}

/* Parses a non-negative integer; returns -1 when invalid. */
static long parse_length(const cpbuf *b)
{
    size_t s, t, i;
    long v = 0;
    trim(b, &s, &t);
    if (s == t)
        return -1;
    for (i = s; i < t; i++) {
        if (!prx_is_digit(b->data[i]) || v > 100000000L)
            return -1;
        v = v * 10 + (long)(b->data[i] - '0');
    }
    return v;
}

static const char *func_name(int kind)
{
    switch (kind) {
    case F_UC: return "$uc";
    case F_LC: return "$lc";
    case F_AR: return "$ar";
    case F_AL: return "$al";
    case F_MAP: return "$map";
    default: return "$add";
    }
}

static int eval_align(ectx *e, const node *nd, cpbuf *a, cpbuf *out)
{
    long len = parse_length(&a[1]);
    size_t slen = a[0].len, i;
    char txt[64];
    if (len < 0) {
        short_text(txt, sizeof(txt), a[1].data, a[1].len);
        return eval_fail(e, "%s: width '%s' is not a non-negative integer",
                         func_name(nd->kind), txt);
    }
    if (a[2].len != 1)
        return eval_fail(e, "%s: the placeholder must be exactly one "
                            "character",
                         func_name(nd->kind));
    if (nd->kind == F_AR) {
        if ((long)slen >= len) {
            cpbuf_append(out, a[0].data + (slen - (size_t)len), (size_t)len);
        } else {
            for (i = 0; i < (size_t)len - slen; i++)
                cpbuf_push(out, a[2].data[0]);
            cpbuf_append(out, a[0].data, slen);
        }
    } else {
        if ((long)slen >= len) {
            cpbuf_append(out, a[0].data, (size_t)len);
        } else {
            cpbuf_append(out, a[0].data, slen);
            for (i = 0; i < (size_t)len - slen; i++)
                cpbuf_push(out, a[2].data[0]);
        }
    }
    return 1;
}

static int eval_add(ectx *e, cpbuf *a, cpbuf *out)
{
    const cpbuf *str = &a[0];
    size_t i = 0, j, start, s, t, k;
    long long value = 0, delta = 0, res;
    int negative, width = 0, neg_delta = 0;
    char digits[32], txt[64];
    int nd = 0;

    while (i < str->len && !prx_is_digit(str->data[i]))
        i++;
    if (i == str->len) {
        short_text(txt, sizeof(txt), str->data, str->len);
        return eval_fail(e, "$add: '%s' does not contain a number", txt);
    }
    j = i;
    while (j < str->len && prx_is_digit(str->data[j]))
        j++;
    if (j - i > 18)
        return eval_fail(e, "$add: the number is too large");
    for (k = i; k < j; k++)
        value = value * 10 + (long long)(str->data[k] - '0');
    negative = i == 1 && str->data[0] == '-';
    start = negative ? 0 : i;
    if (negative)
        value = -value;
    if (j - i > 1 && str->data[i] == '0')
        width = (int)(j - i); /* keep leading zeros */

    trim(&a[1], &s, &t);
    if (s < t && (a[1].data[s] == '+' || a[1].data[s] == '-')) {
        neg_delta = a[1].data[s] == '-';
        s++;
    }
    if (s == t || t - s > 18)
        goto bad_delta;
    for (k = s; k < t; k++) {
        if (!prx_is_digit(a[1].data[k]))
            goto bad_delta;
        delta = delta * 10 + (long long)(a[1].data[k] - '0');
    }
    if (neg_delta)
        delta = -delta;

    res = value + delta;
    cpbuf_append(out, str->data, start);
    if (res < 0) {
        cpbuf_push(out, '-');
        res = -res;
    }
    do {
        digits[nd++] = (char)('0' + (int)(res % 10));
        res /= 10;
    } while (res);
    while (nd < width && nd < (int)sizeof(digits))
        digits[nd++] = '0';
    while (nd)
        cpbuf_push(out, (cp_t)digits[--nd]);
    cpbuf_append(out, str->data + j, str->len - j);
    return 1;

bad_delta:
    short_text(txt, sizeof(txt), a[1].data, a[1].len);
    return eval_fail(e, "$add: '%s' is not an integer", txt);
}

static int eval_func(ectx *e, const node *nd, const scope *sc,
                     cursor_table *ct, cpbuf *out)
{
    cpbuf a[3];
    int i, ok = 1;
    size_t k;

    memset(a, 0, sizeof(a));
    for (i = 0; i < nd->nargs && ok; i++)
        ok = eval_list(e, &nd->args[i], sc, ct, &a[i]);
    for (i = 0; i < nd->nargs; i++)
        if (a[i].oom)
            e->oom = 1;
    if (ok && !e->oom) {
        switch (nd->kind) {
        case F_UC:
            for (k = 0; k < a[0].len; k++)
                cpbuf_push(out, prx_to_upper(a[0].data[k]));
            break;
        case F_LC:
            for (k = 0; k < a[0].len; k++)
                cpbuf_push(out, prx_to_lower(a[0].data[k]));
            break;
        case F_AR:
        case F_AL:
            ok = eval_align(e, nd, a, out);
            break;
        case F_MAP:
            if (a[2].len < a[1].len) {
                ok = eval_fail(e,
                               "$map: the replacement (%ld characters) is "
                               "shorter than the symbol list (%ld)",
                               (long)a[2].len, (long)a[1].len);
                break;
            }
            for (k = 0; k < a[0].len; k++) {
                cp_t c = a[0].data[k];
                size_t m;
                for (m = 0; m < a[1].len; m++)
                    if (a[1].data[m] == c) {
                        c = a[2].data[m];
                        break;
                    }
                cpbuf_push(out, c);
            }
            break;
        case F_ADD:
            ok = eval_add(e, a, out);
            break;
        }
    }
    for (i = 0; i < 3; i++)
        cpbuf_free(&a[i]);
    return ok && !e->oom;
}

static int eval_list(ectx *e, const nodelist *l, const scope *sc,
                     cursor_table *ct, cpbuf *out)
{
    size_t i;
    for (i = 0; i < l->n; i++) {
        const node *nd = l->items[i];
        int ok = 1;
        switch (nd->type) {
        case N_LITERAL:
            cpbuf_append(out, nd->text, nd->text_len);
            break;
        case N_CLASS:
        case N_GROUP:
            ok = eval_ref(e, nd, sc, ct, out);
            break;
        case N_FUNC:
            ok = eval_func(e, nd, sc, ct, out);
            break;
        }
        if (out->oom)
            e->oom = 1;
        if (!ok || e->oom)
            return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------------ */
/* Public API                                                               */
/* ------------------------------------------------------------------------ */

static void clear_error(prx_error *err)
{
    if (err) {
        err->status = PRX_OK;
        err->source = PRX_SOURCE_NONE;
        err->position = 0;
        err->message[0] = 0;
    }
}

prx_status prx_compile(const char *search_pattern,
                       const char *replace_pattern, prx_program **out,
                       prx_error *err)
{
    prx_error local;
    prx_program *prog;
    prx_status st;

    if (!err)
        err = &local;
    clear_error(err);
    if (!search_pattern || !replace_pattern || !out) {
        prx_set_error(err, PRX_INVALID_ARGUMENT, PRX_SOURCE_NONE, 0,
                      "invalid argument");
        return PRX_INVALID_ARGUMENT;
    }
    *out = NULL;
    prog = (prx_program *)calloc(1, sizeof(prx_program));
    if (!prog) {
        prx_set_error(err, PRX_OUT_OF_MEMORY, PRX_SOURCE_NONE, 0,
                      "out of memory");
        return PRX_OUT_OF_MEMORY;
    }
    st = prx_parse_program(prog, search_pattern, replace_pattern, err);
    if (st != PRX_OK) {
        prx_free_program(prog);
        return st;
    }
    *out = prog;
    return PRX_OK;
}

prx_status prx_apply(const prx_program *program, const char *input,
                     char **output, prx_error *err)
{
    prx_error local;
    cp_t *in;
    size_t n;
    arena mem;
    scope *root = NULL;
    prx_status st;
    cpbuf out;

    if (!err)
        err = &local;
    clear_error(err);
    if (!program || !input || !output) {
        prx_set_error(err, PRX_INVALID_ARGUMENT, PRX_SOURCE_NONE, 0,
                      "invalid argument");
        return PRX_INVALID_ARGUMENT;
    }
    *output = NULL;
    in = prx_utf8_decode(input, &n);
    if (!in) {
        prx_set_error(err, PRX_OUT_OF_MEMORY, PRX_SOURCE_NONE, 0,
                      "out of memory");
        return PRX_OUT_OF_MEMORY;
    }
    memset(&mem, 0, sizeof(mem));
    memset(&out, 0, sizeof(out));

    st = prx_match(program, in, (int)n, &mem, &root, err);
    if (st == PRX_OK) {
        ectx e;
        cursor_table ct;
        memset(&e, 0, sizeof(e));
        e.prog = program;
        e.in = in;
        e.mem = &mem;
        e.err = err;
        if (cursor_init(&e, &ct) &&
            eval_list(&e, &program->replace, root, &ct, &out)) {
            *output = prx_utf8_encode(out.data ? out.data : in, out.len);
            if (!*output)
                e.oom = 1;
        }
        if (e.oom || out.oom) {
            prx_set_error(err, PRX_OUT_OF_MEMORY, PRX_SOURCE_NONE, 0,
                          "out of memory");
            st = PRX_OUT_OF_MEMORY;
        } else if (!*output) {
            st = PRX_NO_MATCH; /* message set by eval_fail */
        }
    }
    cpbuf_free(&out);
    arena_release(&mem);
    free(in);
    if (st != PRX_OK) {
        free(*output);
        *output = NULL;
        err->status = st;
    }
    return st;
}

prx_status prx_transform(const char *search_pattern,
                         const char *replace_pattern, const char *input,
                         char **output, prx_error *err)
{
    prx_program *prog = NULL;
    prx_status st = prx_compile(search_pattern, replace_pattern, &prog, err);
    if (st != PRX_OK) {
        if (output)
            *output = NULL;
        return st;
    }
    st = prx_apply(prog, input, output, err);
    prx_free_program(prog);
    return st;
}

void prx_free_program(prx_program *program)
{
    if (!program)
        return;
    arena_release(&program->mem);
    free(program);
}

void prx_free(void *ptr)
{
    free(ptr);
}

const char *prx_status_string(prx_status status)
{
    switch (status) {
    case PRX_OK: return "ok";
    case PRX_NO_MATCH: return "the patterns do not apply to the input";
    case PRX_SYNTAX_ERROR: return "syntax error in a pattern";
    case PRX_OUT_OF_MEMORY: return "out of memory";
    case PRX_LIMIT_EXCEEDED: return "matching limit exceeded";
    case PRX_INVALID_ARGUMENT: return "invalid argument";
    }
    return "unknown status";
}
