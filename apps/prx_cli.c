/*
 * prx_cli.c - command line filter built on the plain-reg-ex library.
 *
 *   prx -i "search pattern" -o "replace pattern" < input.txt
 *
 * Every line of standard input is transformed and written to standard
 * output. Lines the patterns do not apply to are reported on stderr.
 * Exit status: 0 - all lines transformed, 1 - some lines did not match,
 * 2 - usage or pattern error.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "plain_regex.h"
#include "platform.h"

static void usage(const char *prog)
{
    plat_eprintf(
        "Usage: %s -i \"search pattern\" -o \"replace pattern\"\n"
        "\n"
        "Reads strings from standard input (one per line), transforms each\n"
        "with the plain-reg-ex patterns and writes the result to standard\n"
        "output.\n"
        "\n"
        "Options:\n"
        "  -i PATTERN   search pattern the whole input line must match\n"
        "  -o PATTERN   replace pattern describing the output line\n"
        "  -k           keep lines that do not match (print them unchanged)\n"
        "  -h           show this help\n"
        "\n"
        "Example:\n"
        "  echo ab.mp3 | %s -i \"<l1><l2>.mp3\" -o \"<l2><l1>.mp3\"\n",
        prog, prog);
}

static void print_pattern_error(const prx_error *err, const char *search,
                                const char *replace)
{
    const char *which = err->source == PRX_SOURCE_SEARCH    ? "search"
                        : err->source == PRX_SOURCE_REPLACE ? "replace"
                                                            : NULL;
    if (which && err->position > 0) {
        plat_eprintf("error in %s pattern at position %d: %s\n", which,
                     err->position, err->message);
        plat_eprintf("  %s\n",
                     err->source == PRX_SOURCE_SEARCH ? search : replace);
    } else if (which) {
        plat_eprintf("error in %s pattern: %s\n", which, err->message);
    } else {
        plat_eprintf("error: %s\n", err->message);
    }
}

int main(int argc, char **argv)
{
    const char *search = NULL, *replace = NULL;
    int keep = 0, i, nargs, status = 0;
    long line_no = 0;
    char **args, *line;
    prx_program *prog = NULL;
    prx_error err;

    plat_init();
    args = plat_args(argc, argv, &nargs);

    for (i = 1; i < nargs; i++) {
        if (strcmp(args[i], "-i") == 0 && i + 1 < nargs) {
            search = args[++i];
        } else if (strcmp(args[i], "-o") == 0 && i + 1 < nargs) {
            replace = args[++i];
        } else if (strcmp(args[i], "-k") == 0) {
            keep = 1;
        } else if (strcmp(args[i], "-h") == 0 ||
                   strcmp(args[i], "--help") == 0) {
            usage(args[0]);
            return 0;
        } else {
            plat_eprintf("unknown or incomplete option: %s\n\n", args[i]);
            usage(args[0]);
            return 2;
        }
    }
    if (!search || !replace) {
        usage(args[0]);
        return 2;
    }

    if (prx_compile(search, replace, &prog, &err) != PRX_OK) {
        print_pattern_error(&err, search, replace);
        return 2;
    }

    while ((line = plat_read_line()) != NULL) {
        char *out = NULL;
        prx_status st = prx_apply(prog, line, &out, &err);
        line_no++;
        if (st == PRX_OK) {
            plat_write(out);
            plat_write("\n");
        } else {
            plat_eprintf("line %ld: \"%s\": %s\n", line_no, line,
                         err.message);
            if (keep) {
                plat_write(line);
                plat_write("\n");
            }
            if (st != PRX_NO_MATCH && st != PRX_LIMIT_EXCEEDED) {
                prx_free(out);
                free(line);
                prx_free_program(prog);
                return 2;
            }
            status = 1;
        }
        prx_free(out);
        free(line);
    }
    prx_free_program(prog);
    return status;
}
