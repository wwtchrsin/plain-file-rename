/*
 * prx_util.c - arena allocator, code point buffers, UTF-8 conversion,
 * character classification and error helpers.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "prx_internal.h"

/* ------------------------------------------------------------------------ */
/* Arena                                                                    */
/* ------------------------------------------------------------------------ */

#define ARENA_ALIGN 16
#define ARENA_BLOCK_SIZE 8192

static size_t align_up(size_t v)
{
    return (v + (ARENA_ALIGN - 1)) & ~(size_t)(ARENA_ALIGN - 1);
}

static size_t header_size(void)
{
    return align_up(sizeof(arena_block));
}

void *arena_alloc(arena *a, size_t size)
{
    arena_block *b = a->head;
    size = align_up(size ? size : 1);
    if (!b || b->cap - b->used < size) {
        size_t cap = size > ARENA_BLOCK_SIZE ? size : ARENA_BLOCK_SIZE;
        b = (arena_block *)malloc(header_size() + cap);
        if (!b) {
            a->oom = 1;
            return NULL;
        }
        b->next = a->head;
        b->used = 0;
        b->cap = cap;
        a->head = b;
    }
    {
        unsigned char *p = (unsigned char *)b + header_size() + b->used;
        b->used += size;
        memset(p, 0, size);
        return p;
    }
}

void *arena_grow(arena *a, void *old, size_t old_size, size_t new_size)
{
    void *p = arena_alloc(a, new_size);
    if (p && old && old_size)
        memcpy(p, old, old_size < new_size ? old_size : new_size);
    return p;
}

void arena_release(arena *a)
{
    arena_block *b = a->head;
    while (b) {
        arena_block *next = b->next;
        free(b);
        b = next;
    }
    a->head = NULL;
    a->oom = 0;
}

/* ------------------------------------------------------------------------ */
/* Code point buffer                                                        */
/* ------------------------------------------------------------------------ */

static int cpbuf_reserve(cpbuf *b, size_t extra)
{
    if (b->oom)
        return 0;
    if (b->len + extra + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 32;
        cp_t *d;
        while (cap < b->len + extra + 1)
            cap *= 2;
        d = (cp_t *)realloc(b->data, cap * sizeof(cp_t));
        if (!d) {
            b->oom = 1;
            return 0;
        }
        b->data = d;
        b->cap = cap;
    }
    return 1;
}

void cpbuf_push(cpbuf *b, cp_t c)
{
    if (!cpbuf_reserve(b, 1))
        return;
    b->data[b->len++] = c;
    b->data[b->len] = 0;
}

void cpbuf_append(cpbuf *b, const cp_t *s, size_t n)
{
    if (!n || !cpbuf_reserve(b, n))
        return;
    memcpy(b->data + b->len, s, n * sizeof(cp_t));
    b->len += n;
    b->data[b->len] = 0;
}

void cpbuf_free(cpbuf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = b->cap = 0;
    b->oom = 0;
}

/* ------------------------------------------------------------------------ */
/* UTF-8                                                                    */
/* ------------------------------------------------------------------------ */

cp_t *prx_utf8_decode(const char *str, size_t *out_len)
{
    const unsigned char *s = (const unsigned char *)str;
    size_t n = strlen(str), i = 0, k = 0;
    cp_t *out = (cp_t *)malloc((n + 1) * sizeof(cp_t));
    if (!out)
        return NULL;
    while (i < n) {
        unsigned char c = s[i];
        cp_t cp;
        int len, j;
        if (c < 0x80) {
            out[k++] = c;
            i++;
            continue;
        } else if ((c & 0xE0) == 0xC0) {
            len = 2;
            cp = c & 0x1F;
        } else if ((c & 0xF0) == 0xE0) {
            len = 3;
            cp = c & 0x0F;
        } else if ((c & 0xF8) == 0xF0) {
            len = 4;
            cp = c & 0x07;
        } else {
            goto invalid;
        }
        if (i + (size_t)len > n)
            goto invalid;
        for (j = 1; j < len; j++) {
            if ((s[i + j] & 0xC0) != 0x80)
                goto invalid;
            cp = (cp << 6) | (s[i + j] & 0x3F);
        }
        /* reject overlong forms, surrogates and out of range values */
        if ((len == 2 && cp < 0x80) || (len == 3 && cp < 0x800) ||
            (len == 4 && cp < 0x10000) || cp > 0x10FFFF ||
            (cp >= 0xD800 && cp <= 0xDFFF))
            goto invalid;
        out[k++] = cp;
        i += (size_t)len;
        continue;
    invalid:
        out[k++] = 0xDC00 + c; /* keep the raw byte (surrogate escape) */
        i++;
    }
    out[k] = 0;
    if (out_len)
        *out_len = k;
    return out;
}

char *prx_utf8_encode(const cp_t *s, size_t len)
{
    size_t i, k = 0;
    char *out = (char *)malloc(len * 4 + 1);
    if (!out)
        return NULL;
    for (i = 0; i < len; i++) {
        cp_t c = s[i];
        if (c >= 0xDC80 && c <= 0xDCFF) {
            out[k++] = (char)(c - 0xDC00); /* raw byte from decoding */
        } else if (c < 0x80) {
            out[k++] = (char)c;
        } else if (c < 0x800) {
            out[k++] = (char)(0xC0 | (c >> 6));
            out[k++] = (char)(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            out[k++] = (char)(0xE0 | (c >> 12));
            out[k++] = (char)(0x80 | ((c >> 6) & 0x3F));
            out[k++] = (char)(0x80 | (c & 0x3F));
        } else {
            out[k++] = (char)(0xF0 | (c >> 18));
            out[k++] = (char)(0x80 | ((c >> 12) & 0x3F));
            out[k++] = (char)(0x80 | ((c >> 6) & 0x3F));
            out[k++] = (char)(0x80 | (c & 0x3F));
        }
    }
    out[k] = 0;
    return out;
}

/* ------------------------------------------------------------------------ */
/* Character classification                                                 */
/* ------------------------------------------------------------------------ */

typedef struct cp_range {
    cp_t lo, hi;
} cp_range;

/* Letter ranges beyond ASCII (an approximation that covers the common
 * alphabets; no dependency on the C locale). */
static const cp_range letter_ranges[] = {
    {0x00AA, 0x00AA}, {0x00B5, 0x00B5}, {0x00BA, 0x00BA}, {0x00C0, 0x00D6},
    {0x00D8, 0x00F6}, {0x00F8, 0x02AF}, {0x0370, 0x0373}, {0x0376, 0x0377},
    {0x037B, 0x037D}, {0x037F, 0x037F}, {0x0386, 0x0386}, {0x0388, 0x03FF},
    {0x0400, 0x0481}, {0x048A, 0x052F}, {0x0531, 0x0556}, {0x0561, 0x0587},
    {0x05D0, 0x05EA}, {0x0620, 0x064A}, {0x0671, 0x06D3}, {0x0904, 0x0939},
    {0x0E01, 0x0E30}, {0x10A0, 0x10FF}, {0x1E00, 0x1FBC}, {0x1FC2, 0x1FCC},
    {0x1FD0, 0x1FDB}, {0x1FE0, 0x1FEC}, {0x1FF2, 0x1FFC}, {0x3041, 0x3096},
    {0x30A1, 0x30FA}, {0x3400, 0x4DBF}, {0x4E00, 0x9FFF}, {0xAC00, 0xD7A3},
    {0xF900, 0xFAFF}, {0xFF21, 0xFF3A}, {0xFF41, 0xFF5A},
};

int prx_is_letter(cp_t c)
{
    size_t i;
    if (c < 0x80)
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    for (i = 0; i < sizeof(letter_ranges) / sizeof(letter_ranges[0]); i++)
        if (c >= letter_ranges[i].lo && c <= letter_ranges[i].hi)
            return 1;
    return 0;
}

int prx_is_digit(cp_t c)
{
    return c >= '0' && c <= '9';
}

int prx_is_printable(cp_t c)
{
    if (c < 0x20 || c == 0x7F)
        return 0;
    if (c >= 0x80 && c <= 0x9F)
        return 0;
    if (c >= 0xD800 && c <= 0xDFFF) /* includes escaped invalid bytes */
        return 0;
    return 1;
}

int prx_is_space(cp_t c)
{
    return c == ' ' || c == '\t';
}

int prx_is_whitespace(cp_t c)
{
    if (c == ' ' || (c >= 0x09 && c <= 0x0D))
        return 1;
    return c == 0x85 || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 ||
           c == 0x202F || c == 0x205F || c == 0x3000;
}

/* Case mapping for ASCII, Latin-1, Latin Extended-A, Greek and Cyrillic. */
cp_t prx_to_upper(cp_t c)
{
    if (c >= 'a' && c <= 'z')
        return c - 32;
    if (c < 0x80)
        return c;
    if (c >= 0xE0 && c <= 0xFE && c != 0xF7)
        return c - 32;
    if (c == 0xFF)
        return 0x178;
    if ((c >= 0x100 && c <= 0x137) || (c >= 0x14A && c <= 0x177))
        return (c & 1) ? c - 1 : c;
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E))
        return (c & 1) ? c : c - 1;
    if (c == 0x3C2)
        return 0x3A3; /* final sigma */
    if (c >= 0x3B1 && c <= 0x3C9)
        return c - 32;
    if (c == 0x3AC)
        return 0x386;
    if (c >= 0x3AD && c <= 0x3AF)
        return c - 37;
    if (c == 0x3CC)
        return 0x38C;
    if (c == 0x3CD || c == 0x3CE)
        return c - 63;
    if (c >= 0x430 && c <= 0x44F)
        return c - 32;
    if (c >= 0x450 && c <= 0x45F)
        return c - 80;
    if ((c >= 0x460 && c <= 0x481) || (c >= 0x48A && c <= 0x4BF) ||
        (c >= 0x4D0 && c <= 0x52F))
        return (c & 1) ? c - 1 : c;
    return c;
}

cp_t prx_to_lower(cp_t c)
{
    if (c >= 'A' && c <= 'Z')
        return c + 32;
    if (c < 0x80)
        return c;
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7)
        return c + 32;
    if (c == 0x178)
        return 0xFF;
    if ((c >= 0x100 && c <= 0x137) || (c >= 0x14A && c <= 0x177))
        return (c & 1) ? c : c + 1;
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E))
        return (c & 1) ? c + 1 : c;
    if (c >= 0x391 && c <= 0x3A9 && c != 0x3A2)
        return c + 32;
    if (c == 0x386)
        return 0x3AC;
    if (c >= 0x388 && c <= 0x38A)
        return c + 37;
    if (c == 0x38C)
        return 0x3CC;
    if (c == 0x38E || c == 0x38F)
        return c + 63;
    if (c >= 0x410 && c <= 0x42F)
        return c + 32;
    if (c >= 0x400 && c <= 0x40F)
        return c + 80;
    if ((c >= 0x460 && c <= 0x481) || (c >= 0x48A && c <= 0x4BF) ||
        (c >= 0x4D0 && c <= 0x52F))
        return (c & 1) ? c : c + 1;
    return c;
}

/* ------------------------------------------------------------------------ */
/* Errors                                                                   */
/* ------------------------------------------------------------------------ */

void prx_set_error(prx_error *err, prx_status st, prx_error_source src,
                   int position, const char *fmt, ...)
{
    va_list ap;
    if (!err)
        return;
    err->status = st;
    err->source = src;
    err->position = position;
    va_start(ap, fmt);
    vsnprintf(err->message, sizeof(err->message), fmt, ap);
    va_end(ap);
}
