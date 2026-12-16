# plain-file-rename

Mass file renaming with **plain-regex** patterns, written in C99 for Windows and Linux.

| Component | Files | Description |
|---|---|---|
| `plainregex` library | `include/plain_regex.h`, `src/*.c` | Pattern parsing, matching and string transformation |
| `prx` | `apps/prx_cli.c` | Filter: `prx -i "search" -o "replace"` transforms each line of stdin to stdout |
| `plain-rename` | `apps/plain_rename.c` | Interactive renamer for the files of one folder |
| tests | `tests/test_plain_regex.c` | Library tests (includes the three tests from the task) |

## Building

CMake (Linux, MinGW, MSVC):

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build
```

Make (gcc/clang on Linux, MinGW on Windows):

```sh
make            # library, prx, plain-rename, test_plain_regex in ./build
make test
```

All text is UTF-8. On Windows the programs read and write the console in UTF-16 and use the
wide file APIs, so non-ASCII file names work.

## Using the programs

```sh
echo ab.mp3 | prx -i "<l1><l2>.mp3" -o "<l2><l1>.mp3"      # -> ba.mp3
```

`prx` exit status: 0 all lines transformed, 1 some lines did not match (reported on stderr;
`-k` prints them unchanged), 2 usage or pattern error.

`plain-rename` asks for a folder (empty input = current working directory), a search pattern
and a replace pattern, prints every planned change as `[old name] -> [new name]` and renames
only after confirmation. Only regular files are considered and the pattern is matched against
the whole base name. Renames that would overwrite an existing file, or that map several files
to the same name, are listed as skipped. Renaming happens in two phases (through temporary
names), so swaps such as `a -> b, b -> a` work.

## The plain-regex language

### Search pattern

The whole input string must match the search pattern.

| Construct | Meaning | Default repetitions |
|---|---|---|
| `<l#>` | one letter | `{1}` |
| `<w#>` | letters (`<w>{n}` = `<l>{n}`) | `{0,}` |
| `<d#>` | one digit | `{1}` |
| `<n#>` | number (`<n>{n}` = `<d>{n}`) | `{0,}` |
| `<a#>` | any characters | `{0,}` |
| `<p#>` | printable characters | `{0,}` |
| `<r#:SEQ>` | one character from SEQ | `{1}` |
| `<s#:STR>` | the string STR (repetitions count copies of STR) | `{1}` |
| `<\|...\|>`, `<g#\|...\|>` | group | `{0,}` |
| plain text | itself (cannot take repetitions; use `<s:...>`) | |

`#` is an optional identifier `0..32767`. Each class letter (and `g` for groups) has its own
namespace, so `<l1>` and `<w1>` can coexist, but `<l1>` cannot appear twice.

Repetitions follow a class or group directly: `{n}`, `{min,max}`, `{min,}`.
For a group, the repetitions inside its content restart in every repetition of the group.
Groups can be nested.

Escape `<`, `>`, `{`, `}`, `$` (and `\`, `,`) with a backslash: `\<`.

**Which match is chosen.** All ways of matching are explored. Among them the one is chosen
in which the leftmost class consumes the most characters, then the second one, and so on.
Groups prefer one more repetition.

### Replace pattern

Classes and groups refer to the values captured by the search pattern by identifier, e.g.
`<l1>`. A reference to an identifier that is not in the search pattern is a syntax error.
The same identifier may be used several times.

* Without `{...}`, a reference outputs all of its values, i.e. the text it matched.
* With `{min,max}`, it outputs at most `max` (and at least `min`) first values. Values are
  counted per character (per copy of STR for `<s>`, per repetition for groups). Every
  occurrence of a reference has its own counter: with `d1 = "05"`, `<d1>{1}-<d1>{1}` gives
  `0-0`. If the class has fewer than `min` values, the patterns do not apply to the input.
  Inside a group the counters restart in every repetition of the group.
* `<g#|...|>` repeats the content for each repetition of the group; inside it, references
  refer to the values of that repetition. Repetition counts cannot be changed inside a group.
  Classes without identifier are allowed only inside a group: the n-th `<w>` without
  identifier refers to the n-th `<w>` without identifier inside the corresponding search group.
* `<g#>` outputs the repetitions of a group unchanged.
* A class inside a group referenced from outside the group yields the values from all
  repetitions (e.g. `<d2>` for `<g1|.<d2>|>` on `.2.3` gives `23`).

### Functions (replace pattern only)

| Function | Result |
|---|---|
| `$uc<str>` | upper case |
| `$lc<str>` | lower case |
| `$ar<str, len, ch>` | right-aligned in `len` characters: padded with `ch` on the left, or cut from the left |
| `$al<str, len, ch>` | left-aligned in `len` characters: padded with `ch` on the right, or cut from the right |
| `$map<str, symbols, replacement>` | every character `symbols[i]` replaced by `replacement[i]` |
| `$add<str, val>` | adds the integer `val` (may be negative) to the first number in `str`; leading zeros keep their width (`007` + 1 = `008`); no number in `str` means no match |

Arguments are separated by commas and may contain any replace-pattern elements, including
other functions. Spaces around arguments are ignored (`\ ` is a literal space).
The first argument has a compact form: `$uc<w1>` = `$uc<<w1>>`,
`$uc<g1:_<w1>>` = `$uc<<g1|_<w1>|>>`.

### Examples

| Input | Search | Replace | Output |
|---|---|---|---|
| `05_planetary_go_.mp3` | `<d1>{2}<g1\|_<l1><w>\|><s:_>{0,1}.mp3` | `<d1><g1\| $uc<l1><w>\|>.mp3` | `05 Planetary Go.mp3` |
| `Shadowsocks-4.4.1.0(1).zip` | `Shadowsocks-<d1><g1\|.<d>\|>(<n>).zip` | `Shadowsocks-<d1><g1>{1}.zip` | `Shadowsocks-4.4.zip` |
| `foobar2000-x64_v2.24.3.exe` | `<w1><n1>-<w2><n2>_<a>.exe` | `$uc<w1><n1>-$map<w2, xyz, XYZ><n2>.exe` | `FOOBAR2000-X64.exe` |
| `7.mp3` | `<n1>.mp3` | `$ar<n1, 3, 0>.mp3` | `007.mp3` |

## Library API

```c
#include "plain_regex.h"

char *out = NULL;
prx_error err;
if (prx_transform("<l1><l2>.mp3", "<l2><l1>.mp3", "ab.mp3", &out, &err) == PRX_OK)
    puts(out);                        /* ba.mp3 */
else
    fprintf(stderr, "%s\n", err.message);
prx_free(out);
```

To apply the same patterns to many strings, compile them once with `prx_compile` and call
`prx_apply` for each string, then release with `prx_free_program`. A compiled program is
read-only and can be shared between threads. Statuses: `PRX_OK`, `PRX_NO_MATCH`,
`PRX_SYNTAX_ERROR` (with `err.source` and a 1-based `err.position`), `PRX_OUT_OF_MEMORY`,
`PRX_LIMIT_EXCEEDED` (matching aborted after too many steps on a very ambiguous pattern).
