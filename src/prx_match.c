/*
 * prx_match.c - backtracking matcher for search patterns.
 *
 * Every class tries the largest possible number of repetitions first and
 * every group tries one more repetition before giving up, and the first
 * complete match is accepted. Enumerating choices in that order explores all
 * ways the pattern can consume the input and yields the match in which the
 * leftmost class consumes as many characters as possible, then the second
 * one, and so on.
 *
 * During matching the chosen path is recorded on a trace stack; when the
 * whole input has been matched the trace is turned into scopes holding the
 * values of every class and the repetitions of every group.
 */
#include <stdlib.h>
#include <string.h>

#include "prx_internal.h"

typedef enum event_type { EV_CLASS, EV_REP_BEGIN, EV_REP_END } event_type;

typedef struct event {
    event_type type;
    const node *nd;
    int a, b;
} event;

/* Continuation: the rest of a sequence that still has to be matched. */
typedef struct frame {
    const nodelist *seq;
    size_t idx;
    const node *group;      /* group whose repetition `seq` is, NULL at top */
    int reps_done;          /* repetitions finished before this one         */
    int rep_start;          /* input position where this repetition began   */
    const struct frame *up; /* what follows the group                       */
} frame;

typedef struct mctx {
    const cp_t *in;
    int n;
    event *trace;
    size_t tlen, tcap;
    long long steps;
    int depth;
    int aborted; /* step/depth budget exhausted */
    int oom;
} mctx;

static int push_event(mctx *m, event_type type, const node *nd, int a, int b)
{
    if (m->tlen == m->tcap) {
        size_t cap = m->tcap ? m->tcap * 2 : 64;
        event *t = (event *)realloc(m->trace, cap * sizeof(event));
        if (!t) {
            m->oom = 1;
            return 0;
        }
        m->trace = t;
        m->tcap = cap;
    }
    m->trace[m->tlen].type = type;
    m->trace[m->tlen].nd = nd;
    m->trace[m->tlen].a = a;
    m->trace[m->tlen].b = b;
    m->tlen++;
    return 1;
}

static int match(mctx *m, const frame *f, int pos);
static int try_group(mctx *m, const node *g, int reps, int pos,
                     const frame *after);

static int char_fits(const node *nd, cp_t c)
{
    size_t i;
    switch (nd->kind) {
    case K_LETTER:
    case K_WORD:
        return prx_is_letter(c);
    case K_DIGIT:
    case K_NUMBER:
        return prx_is_digit(c);
    case K_ANY:
        return 1;
    case K_PRINTABLE:
        return prx_is_printable(c);
    case K_NONSPACE:
        return !prx_is_whitespace(c);
    case K_RANGE:
        for (i = 0; i < nd->text_len; i++)
            if (nd->text[i] == c)
                return 1;
        return 0;
    default:
        return 0;
    }
}

static int match_class(mctx *m, const node *nd, const frame *next, int pos)
{
    int unit = nd->kind == K_STRING ? (int)nd->text_len : 1;
    int avail = 0, k;
    size_t mark;

    /* count how many consecutive units fit, up to the maximum */
    while (nd->qmax == PRX_INF || avail < nd->qmax) {
        int p = pos + avail * unit;
        if (p + unit > m->n)
            break;
        if (nd->kind == K_STRING) {
            if (memcmp(m->in + p, nd->text, (size_t)unit * sizeof(cp_t)) != 0)
                break;
        } else if (!char_fits(nd, m->in[p])) {
            break;
        }
        avail++;
    }
    mark = m->tlen;
    for (k = avail; k >= nd->qmin; k--) {
        int end = pos + k * unit;
        if (!push_event(m, EV_CLASS, nd, pos, end))
            return 0;
        if (match(m, next, end))
            return 1;
        m->tlen = mark;
        if (m->aborted || m->oom)
            return 0;
    }
    return 0;
}

static int try_group(mctx *m, const node *g, int reps, int pos,
                     const frame *after)
{
    size_t mark = m->tlen;
    if (g->qmax == PRX_INF || reps < g->qmax) {
        frame f;
        f.seq = &g->children;
        f.idx = 0;
        f.group = g;
        f.reps_done = reps;
        f.rep_start = pos;
        f.up = after;
        if (!push_event(m, EV_REP_BEGIN, g, pos, pos))
            return 0;
        if (match(m, &f, pos))
            return 1;
        m->tlen = mark;
        if (m->aborted || m->oom)
            return 0;
    }
    if (reps >= g->qmin)
        return match(m, after, pos);
    return 0;
}

static int match(mctx *m, const frame *f, int pos)
{
    int ok = 0;
    if (m->aborted || m->oom)
        return 0;
    if (++m->steps > PRX_MAX_STEPS || m->depth >= PRX_MAX_DEPTH) {
        m->aborted = 1;
        return 0;
    }
    m->depth++;

    if (f->idx < f->seq->n) {
        const node *nd = f->seq->items[f->idx];
        frame next = *f;
        next.idx++;
        switch (nd->type) {
        case N_LITERAL:
            if (pos + (int)nd->text_len <= m->n &&
                memcmp(m->in + pos, nd->text,
                       nd->text_len * sizeof(cp_t)) == 0)
                ok = match(m, &next, pos + (int)nd->text_len);
            break;
        case N_CLASS:
            ok = match_class(m, nd, &next, pos);
            break;
        case N_GROUP:
            ok = try_group(m, nd, 0, pos, &next);
            break;
        case N_FUNC:
            break;
        }
    } else if (!f->group) {
        ok = pos == m->n; /* the whole input must be consumed */
    } else {
        /* end of one repetition of f->group */
        int reps = f->reps_done + 1;
        /* an empty repetition beyond the minimum cannot change anything */
        if (!(pos == f->rep_start && reps > f->group->qmin)) {
            size_t mark = m->tlen;
            if (push_event(m, EV_REP_END, f->group, f->rep_start, pos)) {
                ok = try_group(m, f->group, reps, pos, f->up);
                if (!ok)
                    m->tlen = mark;
            }
        }
    }
    m->depth--;
    return ok;
}

/* ------------------------------------------------------------------------ */
/* Trace -> scopes                                                          */
/* ------------------------------------------------------------------------ */

static int init_scope(arena *mem, scope *sc, const node *owner,
                      const scope *parent, int nslots)
{
    sc->owner = owner;
    sc->parent = parent;
    sc->nslots = nslots;
    sc->slots = NULL;
    if (nslots) {
        sc->slots = (slot *)arena_alloc(mem, sizeof(slot) * (size_t)nslots);
        if (!sc->slots)
            return 0;
    }
    return 1;
}

static prx_status build_scopes(const prx_program *prog, const mctx *m,
                               arena *mem, scope **out)
{
    scope **stack;
    int top = 0;
    size_t i;
    scope *root = (scope *)arena_alloc(mem, sizeof(scope));
    stack = (scope **)malloc(sizeof(scope *) * (m->tlen + 1));
    if (!root || !stack ||
        !init_scope(mem, root, NULL, NULL, prog->root_slots)) {
        free(stack);
        return PRX_OUT_OF_MEMORY;
    }
    stack[0] = root;
    for (i = 0; i < m->tlen; i++) {
        const event *e = &m->trace[i];
        scope *cur = stack[top];
        slot *sl;
        switch (e->type) {
        case EV_CLASS:
            sl = &cur->slots[e->nd->slot];
            sl->matched = 1;
            sl->sp.start = e->a;
            sl->sp.end = e->b;
            break;
        case EV_REP_BEGIN:
            sl = &cur->slots[e->nd->slot];
            if (sl->nreps == sl->capreps) {
                int cap = sl->capreps ? sl->capreps * 2 : 4;
                rep **r = (rep **)arena_grow(
                    mem, sl->reps, sizeof(rep *) * (size_t)sl->nreps,
                    sizeof(rep *) * (size_t)cap);
                if (!r) {
                    free(stack);
                    return PRX_OUT_OF_MEMORY;
                }
                sl->reps = r;
                sl->capreps = cap;
            }
            {
                rep *r = (rep *)arena_alloc(mem, sizeof(rep));
                if (!r || !init_scope(mem, &r->sc, e->nd, cur,
                                      e->nd->nslots)) {
                    free(stack);
                    return PRX_OUT_OF_MEMORY;
                }
                r->sp.start = e->a;
                r->sp.end = e->a;
                sl->reps[sl->nreps++] = r;
                stack[++top] = &r->sc;
            }
            break;
        case EV_REP_END:
            {
                slot *psl = &stack[top - 1]->slots[e->nd->slot];
                psl->reps[psl->nreps - 1]->sp.end = e->b;
                top--;
            }
            break;
        }
    }
    free(stack);
    *out = root;
    return PRX_OK;
}

prx_status prx_match(const prx_program *prog, const cp_t *in, int n,
                     arena *mem, scope **root, prx_error *err)
{
    mctx m;
    frame f;
    int ok;
    prx_status st;

    memset(&m, 0, sizeof(m));
    m.in = in;
    m.n = n;
    f.seq = &prog->search;
    f.idx = 0;
    f.group = NULL;
    f.reps_done = 0;
    f.rep_start = 0;
    f.up = NULL;

    ok = match(&m, &f, 0);
    if (m.oom) {
        free(m.trace);
        prx_set_error(err, PRX_OUT_OF_MEMORY, PRX_SOURCE_NONE, 0,
                      "out of memory");
        return PRX_OUT_OF_MEMORY;
    }
    if (m.aborted) {
        free(m.trace);
        prx_set_error(err, PRX_LIMIT_EXCEEDED, PRX_SOURCE_SEARCH, 0,
                      "matching was aborted: the search pattern is too "
                      "ambiguous for this input");
        return PRX_LIMIT_EXCEEDED;
    }
    if (!ok) {
        free(m.trace);
        prx_set_error(err, PRX_NO_MATCH, PRX_SOURCE_SEARCH, 0,
                      "the input does not match the search pattern");
        return PRX_NO_MATCH;
    }
    st = build_scopes(prog, &m, mem, root);
    free(m.trace);
    if (st != PRX_OK)
        prx_set_error(err, st, PRX_SOURCE_NONE, 0, "out of memory");
    return st;
}
