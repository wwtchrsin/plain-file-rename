/*
 * prx_match.c - matcher for search patterns.
 *
 * The matcher decides, unit by unit, which element of the pattern consumes
 * the next part of the input. The candidates are the element currently
 * consuming (once it has its minimum number of repetitions) and every
 * element that can follow it. Among the candidates that fit the input only
 * the most specific ones are kept:
 *
 *   plain text, <s>    4      <w>, <n>    2      <a>   0
 *   <l>, <d>, <r>      3      <v>, <p>    1
 *
 * A less specific candidate is never tried. When several equally specific
 * candidates remain, all of them are explored by backtracking in this order:
 * the current element continues, then the followers nested in the most
 * groups, then the followers in pattern order.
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
    struct cand *cands; /* stack of candidates of pending decisions */
    size_t clen, ccap;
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

/* ------------------------------------------------------------------------ */
/* Elements                                                                 */
/* ------------------------------------------------------------------------ */

/* Specificity of an element: the more specific element wins a character. */
static int specificity(const node *nd)
{
    if (nd->type == N_LITERAL)
        return 4;
    switch (nd->kind) {
    case K_STRING:
        return 4;
    case K_LETTER:
    case K_DIGIT:
    case K_RANGE:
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

#define SPEC_END 5 /* the end of the pattern at the end of the input */

/* Number of groups the element is nested in. */
static int nesting(const node *nd)
{
    int d = 0;
    const node *p;
    for (p = nd->parent; p; p = p->parent)
        d++;
    return d;
}

/* An element consumes the input in units: one character for most classes,
 * the whole text for plain text and one copy of STR for <s:STR>. */
static int unit_len(const node *nd)
{
    if (nd->type == N_LITERAL || nd->kind == K_STRING)
        return (int)nd->text_len;
    return 1;
}

static int elem_min(const node *nd)
{
    return nd->type == N_LITERAL ? 1 : nd->qmin;
}

static int elem_max(const node *nd)
{
    return nd->type == N_LITERAL ? 1 : nd->qmax;
}

static int below_max(const node *nd, int k)
{
    int mx = elem_max(nd);
    return mx == PRX_INF || k < mx;
}

static int unit_fits(const mctx *m, const node *nd, int pos)
{
    int u = unit_len(nd);
    if (pos + u > m->n)
        return 0;
    if (nd->type == N_LITERAL || nd->kind == K_STRING)
        return memcmp(m->in + pos, nd->text, (size_t)u * sizeof(cp_t)) == 0;
    return char_fits(nd, m->in[pos]);
}

/* ------------------------------------------------------------------------ */
/* Candidates                                                               */
/* ------------------------------------------------------------------------ */

/* A way to continue matching at the current position: one of the elements
 * that can follow (identified by its number in the walk order) starts by
 * consuming the next unit, or the pattern ends at the end of the input. */
typedef struct cand {
    int spec;
    int depth;
    int index;
} cand;

static int push_cand(mctx *m, int spec, int depth, int index)
{
    if (m->clen == m->ccap) {
        size_t cap = m->ccap ? m->ccap * 2 : 64;
        cand *c = (cand *)realloc(m->cands, cap * sizeof(cand));
        if (!c) {
            m->oom = 1;
            return 0;
        }
        m->cands = c;
        m->ccap = cap;
    }
    m->cands[m->clen].spec = spec;
    m->cands[m->clen].depth = depth;
    m->cands[m->clen].index = index;
    m->clen++;
    return 1;
}

/* Walk over the elements that can start at `pos`.
 * collect mode: records a candidate for every element whose first unit fits
 *               (and for the end of the pattern when pos is the end).
 * go mode:      follows the path to candidate number `target`, recording the
 *               group repetitions on the way, and continues matching there. */
typedef struct walk {
    int go;
    int target;
    int counter;
    int done; /* go mode: the target was reached */
} walk;

static int consume(mctx *m, const frame *f, int start);

static int follow(mctx *m, const frame *f, int pos, walk *w)
{
    int r;
    size_t mark;

    if (m->aborted || m->oom)
        return 0;
    if (++m->steps > PRX_MAX_STEPS || m->depth >= PRX_MAX_DEPTH) {
        m->aborted = 1;
        return 0;
    }
    m->depth++;
    r = 0;

    if (f->idx < f->seq->n) {
        const node *x = f->seq->items[f->idx];
        frame next = *f;
        next.idx++;
        if (x->type == N_GROUP) {
            if (x->qmax == PRX_INF || x->qmax > 0) {
                frame in;
                in.seq = &x->children;
                in.idx = 0;
                in.group = x;
                in.reps_done = 0;
                in.rep_start = pos;
                in.up = &next;
                mark = m->tlen;
                if (!w->go || push_event(m, EV_REP_BEGIN, x, pos, pos))
                    r = follow(m, &in, pos, w);
                if (w->done) {
                    if (!r)
                        m->tlen = mark;
                    goto out;
                }
                m->tlen = mark;
            }
            if (x->qmin == 0)
                r = follow(m, &next, pos, w);
            goto out;
        }
        if (elem_max(x) != 0 && unit_fits(m, x, pos)) {
            int idx = w->counter++;
            if (!w->go) {
                push_cand(m, specificity(x), nesting(x), idx);
            } else if (idx == w->target) {
                w->done = 1;
                r = consume(m, f, pos);
                goto out;
            }
        }
        if (elem_min(x) == 0)
            r = follow(m, &next, pos, w);
        goto out;
    }

    if (!f->group) {
        if (pos == m->n) {
            int idx = w->counter++;
            if (!w->go) {
                push_cand(m, SPEC_END, 0, idx);
            } else if (idx == w->target) {
                w->done = 1;
                r = 1;
            }
        }
        goto out;
    }

    /* end of a repetition of f->group */
    {
        const node *g = f->group;
        int reps = f->reps_done + 1;
        /* an empty repetition beyond the minimum cannot change anything */
        if (pos == f->rep_start && reps > g->qmin)
            goto out;
        mark = m->tlen;
        if (w->go && !push_event(m, EV_REP_END, g, f->rep_start, pos))
            goto out;
        if (g->qmax == PRX_INF || reps < g->qmax) {
            frame in;
            size_t mark2 = m->tlen;
            in.seq = &g->children;
            in.idx = 0;
            in.group = g;
            in.reps_done = reps;
            in.rep_start = pos;
            in.up = f->up;
            if (!w->go || push_event(m, EV_REP_BEGIN, g, pos, pos))
                r = follow(m, &in, pos, w);
            if (w->done) {
                if (!r)
                    m->tlen = mark;
                goto out;
            }
            m->tlen = mark2;
        }
        if (reps >= g->qmin) {
            r = follow(m, f->up, pos, w);
            if (w->done) {
                if (!r)
                    m->tlen = mark;
                goto out;
            }
        }
        m->tlen = mark;
    }
out:
    m->depth--;
    return r;
}

/* Orders the candidates kept for a decision: deeper nesting first, then the
 * order of the pattern. */
static int cand_cmp(const void *a, const void *b)
{
    const cand *x = (const cand *)a, *y = (const cand *)b;
    if (x->depth != y->depth)
        return y->depth - x->depth;
    return x->index - y->index;
}

/* Matching continues at `pos`. `x` (the element `f` points at) has consumed
 * `k` units starting at `start`; x is NULL at the start of the pattern.
 *
 * The candidates for the next unit are: x itself (once it has its minimum
 * and while below its maximum) and every element that can follow it. Only
 * candidates that fit the input are considered and of those only the ones
 * with the highest specificity; they are tried in this order: x continues,
 * then the followers by deeper nesting and pattern order. */
static int decide(mctx *m, const frame *f, const node *x, int start, int k,
                  int pos)
{
    int result = 0;
    size_t base = m->clen;

    if (m->depth >= PRX_MAX_DEPTH) {
        m->aborted = 1;
        return 0;
    }
    m->depth++;

    for (;;) {
        int cont, best = -1, nkeep = 0, i;
        size_t c;
        frame next;
        walk w;

        if (m->aborted || m->oom || ++m->steps > PRX_MAX_STEPS) {
            m->aborted = !m->oom;
            break;
        }
        if (x && k < elem_min(x)) {
            /* the minimum comes first, whatever follows */
            if (!unit_fits(m, x, pos))
                break;
            k++;
            pos += unit_len(x);
            continue;
        }

        cont = x && below_max(x, k) && unit_fits(m, x, pos);
        if (cont)
            best = specificity(x);
        memset(&w, 0, sizeof(w));
        if (x) {
            next = *f;
            next.idx++;
            follow(m, &next, pos, &w);
        } else {
            follow(m, f, pos, &w);
        }
        if (m->aborted || m->oom)
            break;
        for (c = base; c < m->clen; c++)
            if (m->cands[c].spec > best)
                best = m->cands[c].spec;
        if (best < 0)
            break; /* nothing fits */

        /* keep the followers with the highest specificity */
        for (c = base; c < m->clen; c++)
            if (m->cands[c].spec == best)
                m->cands[base + (size_t)nkeep++] = m->cands[c];
        m->clen = base + (size_t)nkeep;

        if (cont && specificity(x) < best)
            cont = 0; /* a more specific follower takes over */
        if (cont && nkeep == 0) {
            /* x is the only choice: keep consuming */
            k++;
            pos += unit_len(x);
            continue;
        }
        if (nkeep > 1)
            qsort(m->cands + base, (size_t)nkeep, sizeof(cand), cand_cmp);

        /* several equally specific choices: try them in order */
        if (cont) {
            if (decide(m, f, x, start, k + 1, pos + unit_len(x))) {
                result = 1;
                break;
            }
            if (m->aborted || m->oom)
                break;
        }
        for (i = 0; i < nkeep; i++) {
            size_t mark = m->tlen;
            int ok = 1;
            if (x && x->type == N_CLASS)
                ok = push_event(m, EV_CLASS, x, start, pos);
            memset(&w, 0, sizeof(w));
            w.go = 1;
            w.target = m->cands[base + (size_t)i].index;
            if (ok && follow(m, x ? &next : f, pos, &w)) {
                result = 1;
                break;
            }
            m->tlen = mark;
            if (m->aborted || m->oom)
                break;
        }
        break;
    }
    m->clen = base;
    m->depth--;
    return result;
}

/* Element `f` points at starts at `start`; its first unit is known to fit. */
static int consume(mctx *m, const frame *f, int start)
{
    const node *x = f->seq->items[f->idx];
    return decide(m, f, x, start, 1, start + unit_len(x));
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

    ok = decide(&m, &f, NULL, 0, 0, 0);
    free(m.cands);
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
