/*
 * prx_internal.h - internal declarations shared by the library sources.
 */
#ifndef PRX_INTERNAL_H
#define PRX_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

#include "plain_regex.h"

typedef uint32_t cp_t; /* Unicode code point */

/* ------------------------------------------------------------------------ */
/* Limits                                                                   */
/* ------------------------------------------------------------------------ */

#define PRX_MAX_ID 32767          /* largest class/group identifier        */
#define PRX_MAX_REPEAT 1000000    /* largest number inside {min,max}       */
#define PRX_INF (-1)              /* "no upper bound" in a quantifier      */
#define PRX_MAX_STEPS 20000000LL  /* matcher step budget                   */
#define PRX_MAX_DEPTH 4000        /* matcher recursion budget              */

/* ------------------------------------------------------------------------ */
/* Arena allocator: every node of a program / every runtime binding lives    */
/* in an arena and is released at once.                                     */
/* ------------------------------------------------------------------------ */

typedef struct arena_block {
    struct arena_block *next;
    size_t used;
    size_t cap;
    /* data follows */
} arena_block;

typedef struct arena {
    arena_block *head;
    int oom;
} arena;

void *arena_alloc(arena *a, size_t size); /* zero filled, NULL on OOM */
void *arena_grow(arena *a, void *old, size_t old_size, size_t new_size);
void arena_release(arena *a);

/* ------------------------------------------------------------------------ */
/* Growable code point buffer (heap based)                                  */
/* ------------------------------------------------------------------------ */

typedef struct cpbuf {
    cp_t *data;
    size_t len;
    size_t cap;
    int oom;
} cpbuf;

void cpbuf_push(cpbuf *b, cp_t c);
void cpbuf_append(cpbuf *b, const cp_t *s, size_t n);
void cpbuf_free(cpbuf *b);

/* ------------------------------------------------------------------------ */
/* UTF-8 and character classification                                       */
/* ------------------------------------------------------------------------ */

/* Decodes UTF-8 into a heap array of code points. Invalid bytes are mapped to
 * U+DC80..U+DCFF so that they survive a round trip through prx_utf8_encode.
 * Returns NULL on OOM. */
cp_t *prx_utf8_decode(const char *s, size_t *out_len);
char *prx_utf8_encode(const cp_t *s, size_t len);

int prx_is_letter(cp_t c);
int prx_is_digit(cp_t c);
int prx_is_printable(cp_t c);
int prx_is_space(cp_t c);
int prx_is_whitespace(cp_t c); /* any Unicode white space */
cp_t prx_to_upper(cp_t c);
cp_t prx_to_lower(cp_t c);

/* ------------------------------------------------------------------------ */
/* Pattern tree                                                             */
/* ------------------------------------------------------------------------ */

typedef enum node_type {
    N_LITERAL, /* plain text                                   */
    N_CLASS,   /* <l#> <w#> <n#> <d#> <a#> <p#> <v#> <c#> <r#:..> <s#:..> */
    N_GROUP,   /* <|..|> <g#|..|> and, in a replace pattern, <g#> */
    N_FUNC     /* @name<arg, ...> (replace pattern only)        */
} node_type;

typedef enum class_kind {
    K_LETTER,    /* l */
    K_WORD,      /* w */
    K_NUMBER,    /* n */
    K_DIGIT,     /* d */
    K_ANY,       /* a */
    K_PRINTABLE, /* p */
    K_RANGE,     /* r */
    K_STRING,    /* s */
    K_NONSPACE,  /* v: any character except white space */
    K_CHAR,      /* c: one character except white space */
    K_GROUP,     /* g: groups have their own identifier namespace */
    K_COUNT
} class_kind;

typedef enum func_kind { F_UC, F_LC, F_AR, F_AL, F_MAP, F_ADD } func_kind;

typedef struct node node;

typedef struct nodelist {
    node **items;
    size_t n;
    size_t cap;
} nodelist;

struct node {
    node_type type;
    int kind;       /* class_kind for classes/groups, func_kind for functions */
    int id;         /* identifier, -1 when omitted                           */
    int has_quant;  /* an explicit {min,max} was written                     */
    int qmin, qmax; /* effective repetition bounds (qmax may be PRX_INF)     */

    cp_t *text;     /* literal text, <r:SEQ> characters or <s:STR> string    */
    size_t text_len;
    size_t text_cap;
    int trailing_spaces; /* literal: unescaped spaces at the end of text    */

    nodelist children;   /* group content                                    */
    nodelist *args;      /* function arguments                               */
    int nargs;

    int short_form;      /* replace pattern: <g#> without content            */

    /* search pattern bookkeeping */
    node *parent;        /* enclosing group, NULL at top level               */
    int slot;            /* index of this class/group inside its scope       */
    int nslots;          /* group: number of direct class/group children     */
    int spec;            /* specificity 0..4 (classes and plain text)        */
    int nest;            /* number of enclosing groups                       */
    int order;           /* position in the search pattern (pre-order)       */

    /* replace pattern bookkeeping */
    const node *target;  /* the search node a reference resolves to          */
    int ref_index;       /* index of this reference (for consumption cursors) */

    int pos;             /* 0-based position in the pattern text             */
};

struct prx_program {
    arena mem;
    nodelist search;   /* top-level search pattern                           */
    nodelist replace;  /* top-level replace pattern                          */
    int root_slots;    /* number of class/group nodes at search top level    */
    int nrefs;         /* number of references in the replace pattern        */
};

/* Parses both patterns into `prog` (prog->mem must be zeroed).
 * Returns PRX_OK or an error status (err filled). */
prx_status prx_parse_program(prx_program *prog, const char *search,
                             const char *replace, prx_error *err);

/* ------------------------------------------------------------------------ */
/* Match results                                                            */
/* ------------------------------------------------------------------------ */

typedef struct span {
    int start, end; /* code point offsets into the input, [start, end) */
} span;

typedef struct scope scope;
typedef struct rep rep;

typedef struct slot {
    int matched;    /* class: set once the class has matched */
    span sp;        /* class: matched text                    */
    rep **reps;     /* group: repetitions (stable addresses)  */
    int nreps;
    int capreps;
} slot;

/* A scope holds the values captured by the direct children of a group
 * repetition (or of the top level). */
struct scope {
    const node *owner; /* the group, NULL for the top level */
    const scope *parent;
    slot *slots;
    int nslots;
};

struct rep {
    span sp;
    scope sc;
};

/* Matches `in` against the program's search pattern.
 * On PRX_OK *root receives the captured values (allocated in `mem`). */
prx_status prx_match(const prx_program *prog, const cp_t *in, int n,
                     arena *mem, scope **root, prx_error *err);

/* Error helpers */
void prx_set_error(prx_error *err, prx_status st, prx_error_source src,
                   int position, const char *fmt, ...);

#endif /* PRX_INTERNAL_H */
