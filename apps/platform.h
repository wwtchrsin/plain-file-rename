/*
 * platform.h - small portability layer (Windows / POSIX) used by the
 * applications. All strings are UTF-8.
 */
#ifndef PRX_PLATFORM_H
#define PRX_PLATFORM_H

#include <stddef.h>

/* Prepares the console for UTF-8 input/output. */
void plat_init(void);

/* Command line arguments as UTF-8 (on Windows taken from the wide command
 * line). The returned array stays valid until the program exits. */
char **plat_args(int argc, char **argv, int *out_argc);

/* Reads one line from standard input without the line terminator.
 * Returns a malloc'ed string or NULL at end of input. */
char *plat_read_line(void);

/* printf-style output to stdout / stderr that handles UTF-8 on consoles. */
void plat_printf(const char *fmt, ...);
void plat_eprintf(const char *fmt, ...);

/* Writes raw UTF-8 text to stdout. */
void plat_write(const char *text);

/* Current working directory (malloc'ed) or NULL. */
char *plat_getcwd(void);

int plat_is_dir(const char *path);

/* Joins a directory and a file name (malloc'ed). */
char *plat_join(const char *dir, const char *name);

/* Lists the regular files (not directories) of `dir`, sorted by name.
 * Returns 0 on success; *names is a malloc'ed array of malloc'ed strings. */
int plat_list_files(const char *dir, char ***names, size_t *count);
void plat_free_list(char **names, size_t count);

/* Does `dir`/`name` exist (any kind of entry)? */
int plat_exists(const char *dir, const char *name);

/* Renames `dir`/`from` to `dir`/`to`; never overwrites an existing entry.
 * Returns 0 on success, otherwise fills `errbuf`. */
int plat_rename(const char *dir, const char *from, const char *to,
                char *errbuf, size_t errsize);

/* Compares file names the way the file system does (case-insensitively on
 * Windows). Returns 1 when they denote the same name. */
int plat_same_name(const char *a, const char *b);

/* Checks whether `name` is acceptable as a file name on this platform.
 * Returns NULL when valid, otherwise a description of the problem. */
const char *plat_check_name(const char *name);

/* Process id, used to build unique temporary names. */
unsigned long plat_pid(void);

#endif /* PRX_PLATFORM_H */
