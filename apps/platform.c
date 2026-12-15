/*
 * platform.c - Windows / POSIX implementation of platform.h.
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "platform.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0601
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0601 /* Windows 7+: CompareStringOrdinal */
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#ifdef _MSC_VER
#pragma comment(lib, "shell32.lib")
#endif
#else
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

/* ------------------------------------------------------------------------ */
/* Common helpers                                                           */
/* ------------------------------------------------------------------------ */

static char *dup_string(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = (char *)malloc(n);
    if (d)
        memcpy(d, s, n);
    return d;
}

static int compare_names(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/* Generic line reader for files and pipes. */
static char *read_line_stdio(void)
{
    size_t cap = 256, len = 0;
    char *buf = (char *)malloc(cap);
    int c;
    if (!buf)
        return NULL;
    while ((c = fgetc(stdin)) != EOF) {
        if (c == '\n')
            break;
        if (len + 1 >= cap) {
            char *t = (char *)realloc(buf, cap * 2);
            if (!t) {
                free(buf);
                return NULL;
            }
            buf = t;
            cap *= 2;
        }
        buf[len++] = (char)c;
    }
    if (c == EOF && len == 0) {
        free(buf);
        return NULL;
    }
    if (len && buf[len - 1] == '\r')
        len--;
    buf[len] = 0;
    return buf;
}

static int alloc_list_push(char ***names, size_t *count, size_t *cap,
                           const char *name)
{
    if (*count == *cap) {
        size_t nc = *cap ? *cap * 2 : 64;
        char **t = (char **)realloc(*names, nc * sizeof(char *));
        if (!t)
            return -1;
        *names = t;
        *cap = nc;
    }
    (*names)[*count] = dup_string(name);
    if (!(*names)[*count])
        return -1;
    (*count)++;
    return 0;
}

void plat_free_list(char **names, size_t count)
{
    size_t i;
    for (i = 0; i < count; i++)
        free(names[i]);
    free(names);
}

#ifdef _WIN32
/* ======================================================================== */
/* Windows                                                                  */
/* ======================================================================== */

/* Formats a message into a malloc'ed string. */
static char *vformat(const char *fmt, va_list ap)
{
    va_list cp;
    int n;
    char *buf;
    va_copy(cp, ap);
    n = vsnprintf(NULL, 0, fmt, cp);
    va_end(cp);
    if (n < 0)
        return NULL;
    buf = (char *)malloc((size_t)n + 1);
    if (buf)
        vsnprintf(buf, (size_t)n + 1, fmt, ap);
    return buf;
}

static wchar_t *to_wide(const char *s)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t *w;
    if (n <= 0)
        return NULL;
    w = (wchar_t *)malloc(sizeof(wchar_t) * (size_t)n);
    if (w)
        MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}

static char *from_wide(const wchar_t *w)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *s;
    if (n <= 0)
        return NULL;
    s = (char *)malloc((size_t)n);
    if (s)
        WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL);
    return s;
}

void plat_init(void)
{
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
}

char **plat_args(int argc, char **argv, int *out_argc)
{
    int n = 0, i;
    LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &n);
    char **res;
    if (!wargv) {
        *out_argc = argc;
        return argv;
    }
    res = (char **)calloc((size_t)n + 1, sizeof(char *));
    if (!res) {
        LocalFree(wargv);
        *out_argc = argc;
        return argv;
    }
    for (i = 0; i < n; i++) {
        res[i] = from_wide(wargv[i]);
        if (!res[i])
            res[i] = dup_string("");
    }
    LocalFree(wargv);
    *out_argc = n;
    return res;
}

char *plat_read_line(void)
{
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode;
    wchar_t *buf;
    size_t len = 0, cap = 256;
    char *res;

    if (h == INVALID_HANDLE_VALUE || !GetConsoleMode(h, &mode))
        return read_line_stdio();

    /* interactive console: read UTF-16 to get correct non-ASCII input */
    buf = (wchar_t *)malloc(sizeof(wchar_t) * cap);
    if (!buf)
        return NULL;
    for (;;) {
        DWORD got = 0;
        if (len + 64 >= cap) {
            wchar_t *t = (wchar_t *)realloc(buf, sizeof(wchar_t) * cap * 2);
            if (!t) {
                free(buf);
                return NULL;
            }
            buf = t;
            cap *= 2;
        }
        if (!ReadConsoleW(h, buf + len, 63, &got, NULL) || got == 0) {
            if (len == 0) {
                free(buf);
                return NULL;
            }
            break;
        }
        len += got;
        if (buf[len - 1] == L'\n')
            break;
    }
    while (len && (buf[len - 1] == L'\n' || buf[len - 1] == L'\r'))
        len--;
    if (len && buf[0] == 0x1A) { /* Ctrl+Z */
        free(buf);
        return NULL;
    }
    buf[len] = 0;
    res = from_wide(buf);
    free(buf);
    return res;
}

static void write_text(DWORD which, FILE *fallback, const char *text)
{
    HANDLE h = GetStdHandle(which);
    DWORD mode;
    if (h != INVALID_HANDLE_VALUE && GetConsoleMode(h, &mode)) {
        wchar_t *w = to_wide(text);
        if (w) {
            DWORD written;
            fflush(fallback);
            WriteConsoleW(h, w, (DWORD)wcslen(w), &written, NULL);
            free(w);
            return;
        }
    }
    fputs(text, fallback);
    fflush(fallback);
}

void plat_write(const char *text)
{
    write_text(STD_OUTPUT_HANDLE, stdout, text);
}

void plat_printf(const char *fmt, ...)
{
    va_list ap;
    char *s;
    va_start(ap, fmt);
    s = vformat(fmt, ap);
    va_end(ap);
    if (s) {
        write_text(STD_OUTPUT_HANDLE, stdout, s);
        free(s);
    }
}

void plat_eprintf(const char *fmt, ...)
{
    va_list ap;
    char *s;
    va_start(ap, fmt);
    s = vformat(fmt, ap);
    va_end(ap);
    if (s) {
        write_text(STD_ERROR_HANDLE, stderr, s);
        free(s);
    }
}

char *plat_getcwd(void)
{
    DWORD n = GetCurrentDirectoryW(0, NULL);
    wchar_t *w;
    char *s;
    if (!n)
        return NULL;
    w = (wchar_t *)malloc(sizeof(wchar_t) * n);
    if (!w)
        return NULL;
    GetCurrentDirectoryW(n, w);
    s = from_wide(w);
    free(w);
    return s;
}

int plat_is_dir(const char *path)
{
    wchar_t *w = to_wide(path);
    DWORD a;
    if (!w)
        return 0;
    a = GetFileAttributesW(w);
    free(w);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

char *plat_join(const char *dir, const char *name)
{
    size_t dl = strlen(dir), nl = strlen(name);
    int sep = dl > 0 && dir[dl - 1] != '\\' && dir[dl - 1] != '/';
    char *s = (char *)malloc(dl + nl + 2);
    if (!s)
        return NULL;
    memcpy(s, dir, dl);
    if (sep)
        s[dl++] = '\\';
    memcpy(s + dl, name, nl + 1);
    return s;
}

int plat_list_files(const char *dir, char ***names, size_t *count)
{
    char *pattern = plat_join(dir, "*");
    wchar_t *wpattern = pattern ? to_wide(pattern) : NULL;
    WIN32_FIND_DATAW fd;
    HANDLE h;
    size_t cap = 0;

    *names = NULL;
    *count = 0;
    free(pattern);
    if (!wpattern)
        return -1;
    h = FindFirstFileW(wpattern, &fd);
    free(wpattern);
    if (h == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_FILE_NOT_FOUND ? 0 : -1;
    do {
        char *name;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            continue;
        name = from_wide(fd.cFileName);
        if (!name || alloc_list_push(names, count, &cap, name) != 0) {
            free(name);
            FindClose(h);
            plat_free_list(*names, *count);
            *names = NULL;
            *count = 0;
            return -1;
        }
        free(name);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (*count)
        qsort(*names, *count, sizeof(char *), compare_names);
    return 0;
}

int plat_exists(const char *dir, const char *name)
{
    char *path = plat_join(dir, name);
    wchar_t *w = path ? to_wide(path) : NULL;
    DWORD a;
    free(path);
    if (!w)
        return 0;
    a = GetFileAttributesW(w);
    free(w);
    return a != INVALID_FILE_ATTRIBUTES;
}

int plat_rename(const char *dir, const char *from, const char *to,
                char *errbuf, size_t errsize)
{
    char *pf = plat_join(dir, from), *pt = plat_join(dir, to);
    wchar_t *wf = pf ? to_wide(pf) : NULL, *wt = pt ? to_wide(pt) : NULL;
    int rc = -1;
    free(pf);
    free(pt);
    if (!wf || !wt) {
        snprintf(errbuf, errsize, "out of memory");
    } else if (MoveFileExW(wf, wt, 0)) { /* fails if the target exists */
        rc = 0;
    } else {
        DWORD e = GetLastError();
        wchar_t wmsg[256];
        char *msg;
        if (FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM |
                               FORMAT_MESSAGE_IGNORE_INSERTS,
                           NULL, e, 0, wmsg, 256, NULL) &&
            (msg = from_wide(wmsg)) != NULL) {
            size_t n = strlen(msg);
            while (n && (msg[n - 1] == '\n' || msg[n - 1] == '\r' ||
                         msg[n - 1] == ' ' || msg[n - 1] == '.'))
                msg[--n] = 0;
            snprintf(errbuf, errsize, "%s (error %lu)", msg,
                     (unsigned long)e);
            free(msg);
        } else {
            snprintf(errbuf, errsize, "error %lu", (unsigned long)e);
        }
    }
    free(wf);
    free(wt);
    return rc;
}

int plat_same_name(const char *a, const char *b)
{
    wchar_t *wa = to_wide(a), *wb = to_wide(b);
    int same = 0;
    if (wa && wb)
        same = CompareStringOrdinal(wa, -1, wb, -1, TRUE) == CSTR_EQUAL;
    free(wa);
    free(wb);
    return same;
}

const char *plat_check_name(const char *name)
{
    static const char *reserved[] = {
        "CON",  "PRN",  "AUX",  "NUL",  "COM1", "COM2", "COM3", "COM4",
        "COM5", "COM6", "COM7", "COM8", "COM9", "LPT1", "LPT2", "LPT3",
        "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"};
    size_t n = strlen(name), i, base = 0;
    if (n == 0)
        return "the new name is empty";
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
        return "'.' and '..' are not valid file names";
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c < 32 || strchr("<>:\"/\\|?*", c))
            return "the new name contains a character not allowed in file "
                   "names (< > : \" / \\ | ? * or a control character)";
    }
    if (name[n - 1] == ' ' || name[n - 1] == '.')
        return "file names cannot end with a space or a dot on Windows";
    while (base < n && name[base] != '.')
        base++;
    for (i = 0; i < sizeof(reserved) / sizeof(reserved[0]); i++) {
        size_t rl = strlen(reserved[i]);
        if (base == rl && _strnicmp(name, reserved[i], rl) == 0)
            return "the new name is a reserved device name on Windows";
    }
    {
        wchar_t *w = to_wide(name);
        size_t wl = w ? wcslen(w) : 0;
        free(w);
        if (wl > 255)
            return "the new name is too long";
    }
    return NULL;
}

unsigned long plat_pid(void)
{
    return (unsigned long)GetCurrentProcessId();
}

#else
/* ======================================================================== */
/* POSIX                                                                    */
/* ======================================================================== */

void plat_init(void)
{
}

char **plat_args(int argc, char **argv, int *out_argc)
{
    *out_argc = argc;
    return argv;
}

char *plat_read_line(void)
{
    return read_line_stdio();
}

void plat_write(const char *text)
{
    fputs(text, stdout);
    fflush(stdout);
}

void plat_printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stdout, fmt, ap);
    va_end(ap);
    fflush(stdout);
}

void plat_eprintf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fflush(stderr);
}

char *plat_getcwd(void)
{
    size_t cap = 256;
    for (;;) {
        char *buf = (char *)malloc(cap);
        if (!buf)
            return NULL;
        if (getcwd(buf, cap))
            return buf;
        free(buf);
        if (errno != ERANGE)
            return NULL;
        cap *= 2;
    }
}

int plat_is_dir(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

char *plat_join(const char *dir, const char *name)
{
    size_t dl = strlen(dir), nl = strlen(name);
    int sep = dl > 0 && dir[dl - 1] != '/';
    char *s = (char *)malloc(dl + nl + 2);
    if (!s)
        return NULL;
    memcpy(s, dir, dl);
    if (sep)
        s[dl++] = '/';
    memcpy(s + dl, name, nl + 1);
    return s;
}

int plat_list_files(const char *dir, char ***names, size_t *count)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    size_t cap = 0;
    *names = NULL;
    *count = 0;
    if (!d)
        return -1;
    while ((e = readdir(d)) != NULL) {
        struct stat st;
        char *path;
        int regular;
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        path = plat_join(dir, e->d_name);
        if (!path)
            goto oom;
        regular = stat(path, &st) == 0 && S_ISREG(st.st_mode);
        free(path);
        if (!regular)
            continue;
        if (alloc_list_push(names, count, &cap, e->d_name) != 0)
            goto oom;
    }
    closedir(d);
    if (*count)
        qsort(*names, *count, sizeof(char *), compare_names);
    return 0;
oom:
    closedir(d);
    plat_free_list(*names, *count);
    *names = NULL;
    *count = 0;
    return -1;
}

int plat_exists(const char *dir, const char *name)
{
    struct stat st;
    char *path = plat_join(dir, name);
    int rc;
    if (!path)
        return 0;
    rc = lstat(path, &st) == 0;
    free(path);
    return rc;
}

int plat_rename(const char *dir, const char *from, const char *to,
                char *errbuf, size_t errsize)
{
    char *pf = plat_join(dir, from), *pt = plat_join(dir, to);
    int rc = -1;
    if (!pf || !pt) {
        snprintf(errbuf, errsize, "out of memory");
    } else if (plat_exists(dir, to)) {
        snprintf(errbuf, errsize, "the target already exists");
    } else if (rename(pf, pt) != 0) {
        snprintf(errbuf, errsize, "%s", strerror(errno));
    } else {
        rc = 0;
    }
    free(pf);
    free(pt);
    return rc;
}

int plat_same_name(const char *a, const char *b)
{
    return strcmp(a, b) == 0;
}

const char *plat_check_name(const char *name)
{
    size_t n = strlen(name);
    if (n == 0)
        return "the new name is empty";
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
        return "'.' and '..' are not valid file names";
    if (strchr(name, '/'))
        return "the new name contains '/'";
    if (n > 255)
        return "the new name is too long";
    return NULL;
}

unsigned long plat_pid(void)
{
    return (unsigned long)getpid();
}

#endif
