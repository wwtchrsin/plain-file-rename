/*
 * plain_regex.h - public API of the plain-reg-ex library.
 *
 * plain-reg-ex transforms a string with a pair of patterns:
 *   - a search pattern, which the whole input string must match;
 *   - a replace pattern, which describes the output string and refers to the
 *     values captured by the search pattern through class/group identifiers.
 *
 * All strings passed to and returned from the library are UTF-8.
 * See README.md for the full description of the pattern language.
 */
#ifndef PLAIN_REGEX_H
#define PLAIN_REGEX_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32) && defined(PRX_SHARED)
#  ifdef PRX_BUILDING
#    define PRX_API __declspec(dllexport)
#  else
#    define PRX_API __declspec(dllimport)
#  endif
#elif defined(__GNUC__) && defined(PRX_SHARED)
#  define PRX_API __attribute__((visibility("default")))
#else
#  define PRX_API
#endif

typedef enum prx_status {
    PRX_OK = 0,             /* transformation succeeded                     */
    PRX_NO_MATCH = 1,       /* the patterns do not apply to the input        */
    PRX_SYNTAX_ERROR = 2,   /* a pattern is malformed                        */
    PRX_OUT_OF_MEMORY = 3,  /* memory allocation failed                      */
    PRX_LIMIT_EXCEEDED = 4, /* matching took too many steps / too deep       */
    PRX_INVALID_ARGUMENT = 5
} prx_status;

/* Which piece of text an error refers to. */
typedef enum prx_error_source {
    PRX_SOURCE_NONE = 0,
    PRX_SOURCE_SEARCH = 1,  /* the search pattern  */
    PRX_SOURCE_REPLACE = 2, /* the replace pattern */
    PRX_SOURCE_INPUT = 3    /* the input string    */
} prx_error_source;

#define PRX_ERROR_MESSAGE_SIZE 256

typedef struct prx_error {
    prx_status status;
    prx_error_source source;
    int position; /* 1-based character position in the source, 0 if unknown */
    char message[PRX_ERROR_MESSAGE_SIZE];
} prx_error;

/* A compiled pair of patterns. Immutable after compilation, so it can be
 * applied to many inputs (and shared between threads). */
typedef struct prx_program prx_program;

/* Compiles a search pattern and a replace pattern.
 * On success stores the program in *out and returns PRX_OK.
 * `err` may be NULL. */
PRX_API prx_status prx_compile(const char *search_pattern,
                               const char *replace_pattern,
                               prx_program **out, prx_error *err);

/* Applies a compiled program to `input`.
 * On PRX_OK, *output receives a newly allocated UTF-8 string that must be
 * released with prx_free(). On PRX_NO_MATCH, err->message (if err is not NULL)
 * explains why the patterns did not apply. */
PRX_API prx_status prx_apply(const prx_program *program, const char *input,
                             char **output, prx_error *err);

/* Convenience: compile + apply + free in one call. */
PRX_API prx_status prx_transform(const char *search_pattern,
                                 const char *replace_pattern,
                                 const char *input, char **output,
                                 prx_error *err);

PRX_API void prx_free_program(prx_program *program);

/* Releases a string returned by the library. */
PRX_API void prx_free(void *ptr);

/* Short human readable description of a status code. */
PRX_API const char *prx_status_string(prx_status status);

#ifdef __cplusplus
}
#endif

#endif /* PLAIN_REGEX_H */
