/*
 * prx_match.c - backtracking matcher for search patterns.
 *
 * The matcher explores every way the search pattern can match the whole
 * input and chooses one of them. In a match every input character is
 * consumed by an element (plain text or a class) that has a specificity
 * (plain text, <s> 5; <l>, <d>, <r> 4; <c> 3; <w>, <n> 2; <v>, <p> 1;
 * <a> 0), a
 * nesting level (number of enclosing groups) and a position in the pattern.
 * Two matches are compared in three stages, each going through the input
 * characters from left to right and stopping at the first difference:
 *
 *   1. the consumer with the higher specificity wins;
 *   2. if all specificities are equal: the more deeply nested consumer wins;
 *   3. if all nesting levels are equal too: the consumer that stands further
 *      left in the pattern wins.
 *
 * Matches that are equal in all three stages are taken in the order of the
 * search: every class tries the largest number of repetitions first and
 * every group tries one more repetition first, so the first of them is the
 * one in which the leftmost class consumes the most characters.
 *
 * A branch is abandoned as soon as it cannot produce a better match than
 * the best one found so far: when the specificities of the characters it has
 * consumed are already worse (stage 1), or when the best match already has
 * the best possible consumer for every remaining character and the branch is
 * not better on the characters consumed so far.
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

    /* consumer of every input position on the current path */
    int *cur_spec, *cur_nest, *cur_order;

    /* the best complete match found so far */
    int has_best;
    int *best_spec, *best_nest, *best_order;
    event *best_trace;
    size_t best_tlen;

    /* c1/c2/c3[i]: comparison of the current path with the best match over
     * the positions [0, i) in stage 1 (specificity), 2 (nesting) and 3
     * (pattern order): 1 better, 0 equal, -1 worse. Valid when
     * cmp_ver[i] == ver. */
    signed char *c1, *c2, *c3;
    unsigned *cmp_ver;
    unsigned ver;

    /* the best consumer any element of the pattern could give a position */
    int *opt_spec, *opt_nest, *opt_order;
    /* settled[i]: the best match has the best possible consumer at every
     * position from i on */
    unsigned char *settled;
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
    case K_CHAR:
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

/* ------------------------------------------------------------------------ */
/* Choosing between matches                                                 */
/* ------------------------------------------------------------------------ */

static void assign(mctx *m, const node *nd, int from, int to)
{
    int i;
    for (i = from; i < to; i++) {
        m->cur_spec[i] = nd->spec;
        m->cur_nest[i] = nd->nest;
        m->cur_order[i] = nd->order;
    }
}

static int sign(int v)
{
    return (v > 0) - (v < 0);
}

/* Computes the comparison over [0, i + 1) from the one over [0, i). */
static void cmp_step(mctx *m, int i)
{
    m->c1[i + 1] = m->c1[i] ? m->c1[i]
                            : (signed char)sign(m->cur_spec[i] -
                                                m->best_spec[i]);
    m->c2[i + 1] = m->c2[i] ? m->c2[i]
                            : (signed char)sign(m->cur_nest[i] -
                                                m->best_nest[i]);
    m->c3[i + 1] = m->c3[i] ? m->c3[i]
                            : (signed char)sign(m->best_order[i] -
                                                m->cur_order[i]);
    m->cmp_ver[i + 1] = m->ver;
}

/* Makes the comparison at `pos` valid for the current path and best match.
 * Positions are consumed in order and a branch only rewrites positions after
 * the point where it started, so a cached value is valid unless the best
 * match changed since it was computed. */
static void cmp_refresh(mctx *m, int pos)
{
    int i;
    if (m->cmp_ver[pos] == m->ver)
        return;
    m->c1[0] = m->c2[0] = m->c3[0] = 0;
    m->cmp_ver[0] = m->ver;
    for (i = 0; i < pos; i++)
        cmp_step(m, i);
}

/* The three stages combined, over the positions [0, pos). */
static int staged(const mctx *m, int pos)
{
    if (m->c1[pos])
        return m->c1[pos];
    return m->c2[pos] ? m->c2[pos] : m->c3[pos];
}

/* Can no completion of the current path, consumed up to `pos`, beat the
 * best match? Requires a valid comparison at `pos`. */
static int hopeless_at(const mctx *m, int pos)
{
    if (m->c1[pos] < 0)
        return 1;
    return m->c1[pos] == 0 && m->settled[pos] && staged(m, pos) <= 0;
}

static int path_hopeless(mctx *m, int pos)
{
    if (!m->has_best)
        return 0;
    cmp_refresh(m, pos);
    return hopeless_at(m, pos);
}

/* Extends the comparison over the positions [from, to) just assigned.
 * Returns the first position whose consumer makes the path worse than the
 * best match in stage 1, or `to`. */
static int extend_cmp(mctx *m, int from, int to)
{
    int i;
    if (!m->has_best)
        return to;
    cmp_refresh(m, from);
    for (i = from; i < to; i++) {
        cmp_step(m, i);
        if (m->c1[i + 1] < 0)
            return i;
    }
    return to;
}

/* Compares the complete current match with the best one: > 0 if better. */
static int compare_with_best(mctx *m)
{
    if (!m->has_best)
        return 1;
    cmp_refresh(m, m->n);
    return staged(m, m->n); /* 0: equal, keep the one found first */
}

static void record_match(mctx *m)
{
    size_t sz = (size_t)m->n * sizeof(int);
    if (compare_with_best(m) <= 0)
        return;
    if (m->tlen > m->best_tlen || !m->best_trace) {
        event *t = (event *)realloc(m->best_trace,
                                    (m->tlen + 1) * sizeof(event));
        if (!t) {
            m->oom = 1;
            return;
        }
        m->best_trace = t;
    }
    memcpy(m->best_trace, m->trace, m->tlen * sizeof(event));
    m->best_tlen = m->tlen;
    memcpy(m->best_spec, m->cur_spec, sz);
    memcpy(m->best_nest, m->cur_nest, sz);
    memcpy(m->best_order, m->cur_order, sz);
    m->has_best = 1;
    m->ver++; /* cached comparisons refer to the old best match */
    {
        int i;
        m->settled[m->n] = 1;
        for (i = m->n - 1; i >= 0; i--)
            m->settled[i] = m->settled[i + 1] &&
                            m->best_spec[i] == m->opt_spec[i] &&
                            m->best_nest[i] == m->opt_nest[i] &&
                            m->best_order[i] == m->opt_order[i];
    }
}

/* ------------------------------------------------------------------------ */
/* Search                                                                   */
/* ------------------------------------------------------------------------ */

static int match_class(mctx *m, const node *nd, const frame *next, int pos)
{
    int unit = nd->kind == K_STRING ? (int)nd->text_len : 1;
    int avail = 0, k;
    size_t mark;

    if (path_hopeless(m, pos))
        return 0;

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
        int end = pos + k * unit, bad;
        assign(m, nd, pos, end);
        bad = extend_cmp(m, pos, end);
        if (bad < end) {
            /* every k that still covers position `bad` is worse as well */
            k = (bad - pos) / unit + 1;
            continue;
        }
        if (m->has_best && hopeless_at(m, end))
            continue;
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
                       nd->text_len * sizeof(cp_t)) == 0 &&
                !path_hopeless(m, pos)) {
                int end = pos + (int)nd->text_len;
                assign(m, nd, pos, end);
                if (extend_cmp(m, pos, end) == end &&
                    !(m->has_best && hopeless_at(m, end)))
                    ok = match(m, &next, end);
            }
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
        /* the whole input must be consumed; keep searching for a better
         * match, so this never reports success to the caller */
        if (pos == m->n)
            record_match(m);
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

static prx_status build_scopes(const prx_program *prog, const event *trace,
                               size_t tlen, arena *mem, scope **out)
{
    scope **stack;
    int top = 0;
    size_t i;
    scope *root = (scope *)arena_alloc(mem, sizeof(scope));
    stack = (scope **)malloc(sizeof(scope *) * (tlen + 1));
    if (!root || !stack ||
        !init_scope(mem, root, NULL, NULL, prog->root_slots)) {
        free(stack);
        return PRX_OUT_OF_MEMORY;
    }
    stack[0] = root;
    for (i = 0; i < tlen; i++) {
        const event *e = &trace[i];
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

/* Element that consumed a character, for computing the best possible
 * consumer of every position. */
static int can_consume(const node *nd, cp_t c)
{
    size_t i;
    if (nd->type == N_LITERAL || nd->kind == K_STRING) {
        for (i = 0; i < nd->text_len; i++)
            if (nd->text[i] == c)
                return 1;
        return 0;
    }
    return char_fits(nd, c);
}

static void compute_optimum(mctx *m, const nodelist *l)
{
    size_t k;
    int i;
    for (k = 0; k < l->n; k++) {
        const node *nd = l->items[k];
        if (nd->type == N_GROUP) {
            compute_optimum(m, &nd->children);
            continue;
        }
        if (nd->type != N_LITERAL && nd->type != N_CLASS)
            continue;
        for (i = 0; i < m->n; i++) {
            int better;
            if (!can_consume(nd, m->in[i]))
                continue;
            if (nd->spec != m->opt_spec[i])
                better = nd->spec > m->opt_spec[i];
            else if (nd->nest != m->opt_nest[i])
                better = nd->nest > m->opt_nest[i];
            else
                better = nd->order < m->opt_order[i];
            if (better) {
                m->opt_spec[i] = nd->spec;
                m->opt_nest[i] = nd->nest;
                m->opt_order[i] = nd->order;
            }
        }
    }
}

static void free_ctx(mctx *m)
{
    free(m->trace);
    free(m->best_trace);
    free(m->cur_spec);
    free(m->cur_nest);
    free(m->cur_order);
    free(m->best_spec);
    free(m->best_nest);
    free(m->best_order);
    free(m->c1);
    free(m->c2);
    free(m->c3);
    free(m->cmp_ver);
    free(m->opt_spec);
    free(m->opt_nest);
    free(m->opt_order);
    free(m->settled);
}

prx_status prx_match(const prx_program *prog, const cp_t *in, int n,
                     arena *mem, scope **root, prx_error *err)
{
    mctx m;
    frame f;
    prx_status st;
    size_t cnt = (size_t)n + 1;

    memset(&m, 0, sizeof(m));
    m.in = in;
    m.n = n;
    m.ver = 1;
    m.cur_spec = (int *)calloc(cnt, sizeof(int));
    m.cur_nest = (int *)calloc(cnt, sizeof(int));
    m.cur_order = (int *)calloc(cnt, sizeof(int));
    m.best_spec = (int *)calloc(cnt, sizeof(int));
    m.best_nest = (int *)calloc(cnt, sizeof(int));
    m.best_order = (int *)calloc(cnt, sizeof(int));
    m.c1 = (signed char *)calloc(cnt, sizeof(signed char));
    m.c2 = (signed char *)calloc(cnt, sizeof(signed char));
    m.c3 = (signed char *)calloc(cnt, sizeof(signed char));
    m.cmp_ver = (unsigned *)calloc(cnt, sizeof(unsigned));
    m.opt_spec = (int *)malloc(cnt * sizeof(int));
    m.opt_nest = (int *)calloc(cnt, sizeof(int));
    m.opt_order = (int *)calloc(cnt, sizeof(int));
    m.settled = (unsigned char *)calloc(cnt, 1);
    if (!m.cur_spec || !m.cur_nest || !m.cur_order || !m.best_spec ||
        !m.best_nest || !m.best_order || !m.c1 || !m.c2 || !m.c3 ||
        !m.cmp_ver || !m.opt_spec || !m.opt_nest || !m.opt_order ||
        !m.settled) {
        m.oom = 1;
    } else {
        size_t i;
        for (i = 0; i < cnt; i++)
            m.opt_spec[i] = -1; /* no element can consume the character */
        compute_optimum(&m, &prog->search);
    }

    f.seq = &prog->search;
    f.idx = 0;
    f.group = NULL;
    f.reps_done = 0;
    f.rep_start = 0;
    f.up = NULL;

    if (!m.oom)
        match(&m, &f, 0);
    if (m.oom) {
        free_ctx(&m);
        prx_set_error(err, PRX_OUT_OF_MEMORY, PRX_SOURCE_NONE, 0,
                      "out of memory");
        return PRX_OUT_OF_MEMORY;
    }
    if (m.aborted) {
        free_ctx(&m);
        prx_set_error(err, PRX_LIMIT_EXCEEDED, PRX_SOURCE_SEARCH, 0,
                      "matching was aborted: the search pattern is too "
                      "ambiguous for this input");
        return PRX_LIMIT_EXCEEDED;
    }
    if (!m.has_best) {
        free_ctx(&m);
        prx_set_error(err, PRX_NO_MATCH, PRX_SOURCE_SEARCH, 0,
                      "the input does not match the search pattern");
        return PRX_NO_MATCH;
    }
    st = build_scopes(prog, m.best_trace, m.best_tlen, mem, root);
    free_ctx(&m);
    if (st != PRX_OK)
        prx_set_error(err, st, PRX_SOURCE_NONE, 0, "out of memory");
    return st;
}
