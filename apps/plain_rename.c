/*
 * plain_rename.c - interactive mass file renamer built on plain-regex.
 *
 * The program asks for a folder, a search pattern and a replace pattern,
 * shows the planned renames as "[old name] -> [new name]" and renames the
 * files after confirmation.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "plain_regex.h"
#include "platform.h"

typedef enum plan_state {
    PLAN_RENAME,    /* will be renamed                           */
    PLAN_UNCHANGED, /* matched, but the new name equals the old  */
    PLAN_NO_MATCH,  /* the patterns do not apply                 */
    PLAN_CONFLICT   /* matched, but cannot be renamed safely     */
} plan_state;

typedef struct plan_entry {
    char *old_name;
    char *new_name;     /* NULL unless matched                      */
    plan_state state;
    const char *reason; /* why the entry is a conflict              */
    char *temp_name;    /* intermediate name during renaming        */
    int done;           /* renamed successfully                     */
} plan_entry;

/* ------------------------------------------------------------------------ */
/* Input helpers                                                            */
/* ------------------------------------------------------------------------ */

static char *prompt(const char *text)
{
    char *line;
    plat_printf("%s", text);
    line = plat_read_line();
    if (!line) {
        plat_printf("\n");
        return NULL;
    }
    return line;
}

/* Trims spaces and a pair of surrounding quotes (as left by copying a path
 * from a file manager). */
static void trim_path(char *s)
{
    size_t n = strlen(s), start = 0;
    while (start < n && (s[start] == ' ' || s[start] == '\t'))
        start++;
    while (n > start && (s[n - 1] == ' ' || s[n - 1] == '\t'))
        n--;
    if (n - start >= 2 && s[start] == '"' && s[n - 1] == '"') {
        start++;
        n--;
    }
    memmove(s, s + start, n - start);
    s[n - start] = 0;
}

static int ask_yes_no(const char *question)
{
    char *answer = prompt(question);
    int yes;
    if (!answer)
        return 0;
    trim_path(answer);
    yes = strcmp(answer, "y") == 0 || strcmp(answer, "Y") == 0 ||
          strcmp(answer, "yes") == 0 || strcmp(answer, "Yes") == 0 ||
          strcmp(answer, "YES") == 0;
    free(answer);
    return yes;
}

static void print_pattern_error(const prx_error *err, const char *search,
                                const char *replace)
{
    const char *which = err->source == PRX_SOURCE_SEARCH    ? "search"
                        : err->source == PRX_SOURCE_REPLACE ? "replace"
                                                            : NULL;
    if (which && err->position > 0) {
        const char *pattern =
            err->source == PRX_SOURCE_SEARCH ? search : replace;
        plat_printf("Error in the %s pattern at position %d: %s\n", which,
                    err->position, err->message);
        plat_printf("  %s\n", pattern);
    } else if (which) {
        plat_printf("Error in the %s pattern: %s\n", which, err->message);
    } else {
        plat_printf("Error: %s\n", err->message);
    }
}

/* ------------------------------------------------------------------------ */
/* Planning                                                                 */
/* ------------------------------------------------------------------------ */

static const char duplicate_reason[] = "another file gets the same new name";

/* Is `name` the current name of a file that keeps its name? */
static int occupied_by_staying_file(const plan_entry *plan, size_t n,
                                    size_t self, const char *name)
{
    size_t i;
    for (i = 0; i < n; i++) {
        if (i == self || plan[i].state == PLAN_RENAME)
            continue;
        if (plat_same_name(plan[i].old_name, name))
            return 1;
    }
    return 0;
}

/* Marks renames that would overwrite a file or clash with each other.
 * Repeats until stable because cancelling one rename keeps its old name
 * occupied, which may block another rename. */
static void detect_conflicts(plan_entry *plan, size_t n, const char *dir)
{
    int changed = 1;
    size_t i, j;

    /* several files mapped to one name: none of them is renamed */
    for (i = 0; i < n; i++) {
        if (plan[i].state != PLAN_RENAME)
            continue;
        for (j = 0; j < n; j++) {
            if (j != i && plan[j].new_name &&
                (plan[j].state == PLAN_RENAME ||
                 plan[j].reason == duplicate_reason) &&
                plat_same_name(plan[i].new_name, plan[j].new_name)) {
                plan[i].state = PLAN_CONFLICT;
                plan[i].reason = duplicate_reason;
                break;
            }
        }
    }

    while (changed) {
        changed = 0;
        for (i = 0; i < n; i++) {
            if (plan[i].state != PLAN_RENAME)
                continue;
            /* renaming to a different case of its own name is fine */
            if (plat_same_name(plan[i].old_name, plan[i].new_name))
                continue;
            if (occupied_by_staying_file(plan, n, i, plan[i].new_name)) {
                plan[i].state = PLAN_CONFLICT;
                plan[i].reason = "a file with the new name already exists";
                changed = 1;
                continue;
            }
            {
                /* a directory or another entry that is not in the list */
                int listed = 0;
                for (j = 0; j < n; j++)
                    if (plat_same_name(plan[j].old_name, plan[i].new_name))
                        listed = 1;
                if (!listed && plat_exists(dir, plan[i].new_name)) {
                    plan[i].state = PLAN_CONFLICT;
                    plan[i].reason =
                        "an entry with the new name already exists";
                    changed = 1;
                }
            }
        }
    }
}

static plan_entry *build_plan(const prx_program *prog, const char *dir,
                              char **files, size_t n)
{
    plan_entry *plan = (plan_entry *)calloc(n ? n : 1, sizeof(plan_entry));
    size_t i;
    if (!plan)
        return NULL;
    for (i = 0; i < n; i++) {
        char *out = NULL;
        prx_error err;
        prx_status st = prx_apply(prog, files[i], &out, &err);
        plan[i].old_name = files[i];
        if (st != PRX_OK) {
            plan[i].state = PLAN_NO_MATCH;
            continue;
        }
        plan[i].new_name = out;
        if (strcmp(out, files[i]) == 0) {
            plan[i].state = PLAN_UNCHANGED;
        } else {
            const char *problem = plat_check_name(out);
            plan[i].state = problem ? PLAN_CONFLICT : PLAN_RENAME;
            plan[i].reason = problem;
        }
    }
    detect_conflicts(plan, n, dir);
    return plan;
}

static void free_plan(plan_entry *plan, size_t n)
{
    size_t i;
    if (!plan)
        return;
    for (i = 0; i < n; i++) {
        prx_free(plan[i].new_name);
        free(plan[i].temp_name);
    }
    free(plan);
}

/* ------------------------------------------------------------------------ */
/* Renaming                                                                 */
/* ------------------------------------------------------------------------ */

/* Renames in two phases (old -> temporary -> new) so that swaps and chains
 * such as a->b, b->a work. Returns the number of files renamed. */
static size_t execute_plan(plan_entry *plan, size_t n, const char *dir)
{
    size_t i, renamed = 0, failed = 0;
    unsigned long pid = plat_pid();
    char errbuf[512];

    /* phase 1: move every file out of the way */
    for (i = 0; i < n; i++) {
        char tmp[96];
        unsigned long k = 0;
        if (plan[i].state != PLAN_RENAME)
            continue;
        do {
            snprintf(tmp, sizeof(tmp), ".plain-rename-%lu-%lu-%lu.tmp", pid,
                     (unsigned long)i, k++);
        } while (plat_exists(dir, tmp));
        if (plat_rename(dir, plan[i].old_name, tmp, errbuf,
                        sizeof(errbuf)) != 0) {
            plat_printf("Failed: [%s] -> [%s]: %s\n", plan[i].old_name,
                        plan[i].new_name, errbuf);
            plan[i].state = PLAN_CONFLICT;
            failed++;
            continue;
        }
        plan[i].temp_name = (char *)malloc(strlen(tmp) + 1);
        if (plan[i].temp_name) {
            strcpy(plan[i].temp_name, tmp);
        } else { /* cannot remember the temporary name: undo at once */
            plat_rename(dir, tmp, plan[i].old_name, errbuf, sizeof(errbuf));
            plan[i].state = PLAN_CONFLICT;
            failed++;
        }
    }

    /* phase 2: give every file its new name */
    for (i = 0; i < n; i++) {
        if (plan[i].state != PLAN_RENAME)
            continue;
        if (plat_rename(dir, plan[i].temp_name, plan[i].new_name, errbuf,
                        sizeof(errbuf)) == 0) {
            plan[i].done = 1;
            renamed++;
            continue;
        }
        plat_printf("Failed: [%s] -> [%s]: %s\n", plan[i].old_name,
                    plan[i].new_name, errbuf);
        failed++;
        /* try to restore the original name */
        if (plat_rename(dir, plan[i].temp_name, plan[i].old_name, errbuf,
                        sizeof(errbuf)) != 0)
            plat_printf("  The file was left as [%s]: %s\n",
                        plan[i].temp_name, errbuf);
    }
    if (failed)
        plat_printf("%lu file(s) could not be renamed.\n",
                    (unsigned long)failed);
    return renamed;
}

/* ------------------------------------------------------------------------ */
/* Main dialog                                                              */
/* ------------------------------------------------------------------------ */

static char *ask_folder(void)
{
    for (;;) {
        char *dir = prompt("Folder (leave empty for the current working "
                           "directory):\n");
        if (!dir)
            return NULL;
        trim_path(dir);
        if (dir[0] == 0) {
            free(dir);
            dir = plat_getcwd();
            if (!dir) {
                plat_printf("Cannot determine the current working "
                            "directory.\n");
                return NULL;
            }
            plat_printf("No folder entered, using the current working "
                        "directory: %s\n",
                        dir);
        }
        if (plat_is_dir(dir))
            return dir;
        plat_printf("'%s' is not a folder, please try again.\n", dir);
        free(dir);
    }
}

/* Asks for both patterns until they compile. */
static prx_program *ask_patterns(void)
{
    for (;;) {
        prx_program *prog = NULL;
        prx_error err;
        char *search, *replace;

        search = prompt("Search pattern (source file name):\n");
        if (!search)
            return NULL;
        if (search[0] == 0) {
            free(search);
            plat_printf("The search pattern must not be empty.\n");
            continue;
        }
        replace = prompt("\nReplace pattern (new file name):\n");
        if (!replace) {
            free(search);
            return NULL;
        }
        if (prx_compile(search, replace, &prog, &err) == PRX_OK) {
            free(search);
            free(replace);
            return prog;
        }
        print_pattern_error(&err, search, replace);
        plat_printf("Please enter the patterns again.\n\n");
        free(search);
        free(replace);
    }
}

static void print_help(void)
{
    plat_printf(
        "plain-rename - mass file renaming\n"
        "You need to specify search and replace patterns,\n"
        "link them by using identifiers\n"
        "\n"
        "Pattern syntax:\n"
        "Classes:   <l#> letter, <w#> letters, <d#> digit, <n#> number,\n"
        "           <a#> any characters, <p#> printable characters,\n"
        "           <v#> non-whitespace characters,\n"
        "           <c#> one non-whitespace character,\n"
        "           <r#:abc> one of the characters, <s#:abc> the string.\n"
        "           # here is an identifier\n"
        "Repeats:   {n}, {min,max}, {min,}   Groups: <|...|>, <g#|...|>\n"
        "Replace:   refer to classes/groups by identifier\n"
        "Functions: @uc<STR>: convert STR to uppercase\n"
        "           @lc<STR>: convert STR to lowercase\n"
        "           @ar<STR, LEN, PLACEHOLDER>: align STR to the right\n"
        "           @al<STR, LEN, PLACEHOLDER>: align STR to the left\n"
        "           @map<STR, FROM, TO>: replace FROM characters with TO\n"
        "           @add<STR, NUM>: add NUM to the number in STR\n"
        "\n"
        "Example:\n"
        "Input: 02_na_na_na.mp3\n"
        "Search pattern: <n1><g1|_<l1><w1>|>.mp3\n"
        "Replace pattern: <n1>.<g1| @uc<l1><w1>|>.mp3\n"
        "Result: 02. Na Na Na.mp3\n\n");
}

int main(void)
{
    char *dir = NULL, **files = NULL;
    size_t nfiles = 0, i;
    prx_program *prog = NULL;
    plan_entry *plan = NULL;
    int exit_code = 1;

    plat_init();
    print_help();

    dir = ask_folder();
    if (!dir)
        return 1;
    if (plat_list_files(dir, &files, &nfiles) != 0) {
        plat_printf("Cannot read the folder '%s'.\n", dir);
        free(dir);
        return 1;
    }
    plat_printf("Found %lu file(s).\n\n", (unsigned long)nfiles);
    if (nfiles == 0) {
        free(dir);
        plat_free_list(files, nfiles);
        return 0;
    }

    for (;;) {
        size_t n_rename = 0, n_same = 0, n_nomatch = 0, n_conflict = 0;

        prog = ask_patterns();
        if (!prog)
            goto done;
        plan = build_plan(prog, dir, files, nfiles);
        prx_free_program(prog);
        prog = NULL;
        if (!plan) {
            plat_printf("Out of memory.\n");
            goto done;
        }

        plat_printf("\n");
        for (i = 0; i < nfiles; i++) {
            switch (plan[i].state) {
            case PLAN_RENAME:
                n_rename++;
                plat_printf("[%s] -> [%s]\n", plan[i].old_name,
                            plan[i].new_name);
                break;
            case PLAN_UNCHANGED:
                n_same++;
                break;
            case PLAN_NO_MATCH:
                n_nomatch++;
                break;
            case PLAN_CONFLICT:
                n_conflict++;
                break;
            }
        }
        if (n_conflict) {
            plat_printf("\nSkipped because of problems:\n");
            for (i = 0; i < nfiles; i++)
                if (plan[i].state == PLAN_CONFLICT)
                    plat_printf("[%s] -> [%s]: %s\n", plan[i].old_name,
                                plan[i].new_name, plan[i].reason);
        }
        plat_printf("\n%lu to rename, %lu already named so, %lu not "
                    "matching, %lu skipped.\n",
                    (unsigned long)n_rename, (unsigned long)n_same,
                    (unsigned long)n_nomatch, (unsigned long)n_conflict);

        if (n_rename == 0) {
            free_plan(plan, nfiles);
            plan = NULL;
            if (ask_yes_no("Nothing to rename. Try other patterns? [y/N]: "))
                continue;
            exit_code = 0;
            goto done;
        }
        if (ask_yes_no("Rename these files? [y/N]: ")) {
            size_t renamed = execute_plan(plan, nfiles, dir);
            plat_printf("Renamed %lu of %lu file(s).\n",
                        (unsigned long)renamed, (unsigned long)n_rename);
            exit_code = renamed == n_rename ? 0 : 1;
        } else {
            plat_printf("Cancelled, nothing was renamed.\n");
            exit_code = 0;
        }
        goto done;
    }

done:
    free_plan(plan, nfiles);
    plat_free_list(files, nfiles);
    free(dir);
    return exit_code;
}
