# plain-file-rename

Mass file renaming utility using **plain-regex**, a custom regular expression language with a simpler syntax than standard regular expressions. The tool is written in C99 for Windows and Linux.

# Components
* `plainregex`: a library for transforming strings using **plain-regex** patterns, process one string at a time
* `prx`: command-line utility for transforming strings using **plain-regex** patterns, processes a string or multiple newline-terminated strings from stdin and outputs the result to stdout
* `plain-rename`: interactive command-line utility for mass file renaming using **plain-regex** patterns

## Building

CMake (Linux, MinGW, MSVC):

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build
```

Make (gcc/clang on Linux, MinGW on Windows):

```sh
make
make test
```

The binary files will be located in the `build` directory.
Make sure you have a C compiler installed on your system.


## Using the `prx` utility

```sh
echo ab.mp3| prx -i "<l1><l2>.mp3" -o "<l2><l1>.mp3"    # -> ba.mp3
```

| Exit status | Details |
| --- | --- |
| 0 | all lines transformed |
| 1 | some lines did not match (reported on stderr; `-k` prints them unchanged) |
| 2 | usage or pattern error |


## Using the `plain-rename` utility
The utility will prompt you for the folder containing the files to rename, a search pattern, and a replace pattern. You will be asked to confirm the changes before they are applied. Only regular files are considered and the pattern is matched against the whole base name. Renames that would overwrite an existing file, or that map several files to the same name, are listed as skipped. Renaming happens in two phases (through temporary names), so swaps such as `a -> b, b -> a` work.

## The plain-regex language

There are two types of patterns: a search pattern, which is matched against the input string (the file name), and a replace pattern, which describes the form of the output string (the new file name). Numeric identifiers are used to link the search pattern to the replace pattern.

### Search pattern

The whole input string must match the search pattern.

| Construct | Meaning | Default quantifiers |
|---|---|---|
| `<l#>` | one letter | `{1}` |
| `<w#>` | one or more letters (`<w>{n}` = `<l>{n}`) | `{1,}` |
| `<d#>` | one digit | `{1}` |
| `<n#>` | number, one or more digits (`<n>{n}` = `<d>{n}`) | `{1,}` |
| `<a#>` | any characters | `{0,}` |
| `<p#>` | printable characters | `{1,}` |
| `<v#>` | non-whitespace characters | `{1,}` |
| `<c#>` | one non-whitespace character | `{1}` |
| `<r#:SEQ>` | matches any single character from SEQ | `{1}` |
| `<s#:STR>` | the string STR, quantifiers count copies of STR | `{1}` |
| `<g#\|...\|>` | groups elements so that you can apply quantifier to the whole group, groups can be nested | `{1,}` |
| `<\|...\|>` | group, short form, allowed only in the search pattern | `{1,}` |

`#` is an optional identifier `0..32767`. Each character class or group has its own  namespace, so `<l1>` and `<w1>` can coexist, but `<l1>` cannot appear twice in the search pattern. You can also use plain text in pattens, but you cannot apply a quantifier to it. If the text contains special characters (`<`, `>`, `{`, `}`, `@`, `\`, `,`) you must escape them with a backslash (`\`) 

Quantifiers (constructs setting the number of repetitions) follow a class or group directly, you can specify an exact number or a range: `{n}`, `{min,max}`. If the `max` value is omitted (`{min,}`) that means there's no upper limit on repetitions.

Quantifiers are neither strictly lazy nor greedy. Instead, the matcher looks for a way of consuming characters that allows the search pattern to match. If the pattern can match in more than one way, the choice is made by the specificity of the elements that consume the characters:

| Specificity | Elements |
|---|---|
| 5 | plain text, `<s>` |
| 4 | `<l>`, `<d>`, `<r>` |
| 3 | `<c>` |
| 2 | `<w>`, `<n>` |
| 1 | `<v>`, `<p>` |
| 0 | `<a>` |

The matcher tries to resolve ambiguity in three stages:

* Stage 1: If several elements are allowed to consume the current character, the one with the higher specificity is chosen. The matcher tries to make this rule hold for as many elements as possible, starting from the left. If the rule has been applied to all elements in stage 1 and the ambiguity is still unresolved, the matcher moves on to stage 2 with the remaining candidate matches.

* Stage 2: If several elements are allowed to consume the current character, the one with the higher specificity is chosen. If several elements have the same specificity, the one with the greatest nesting level (located inside the largest number of groups) is chosen. Again, the matcher tries to make this rule hold for as many elements as possible, starting from the left. If the rule has been applied to all elements in stage 2 and the ambiguity is still unresolved, the matcher moves on to stage 3 with the remaining candidate matches.

* Stage 3: If several elements are allowed to consume the current character, the one with the higher specificity is chosen. If several elements have the same specificity, the one with the greatest nesting level is chosen. If several elements also have the same nesting level, the leftmost one is chosen. The matcher tries to make this rule hold for as many elements as possible, starting from the left.

Specificity only chooses between matches, it never prevents the pattern from matching. Examples:

| Input | Search pattern | Result |
|---|---|---|
| `a1b2c3` | `<a1><d1><a2>` | `<d1>` = `1`: the digit beats `<a>` |
| `a-b-c` | `<a1>-<a2>` | `<a1>` = `a`: plain text beats `<a>` |
| `ab12cd` | `<a1><n1><a2>` | `<n1>` = `12` |
| `_ab=cd12` | `<g1\|<r1:_=><v1>\|><n1>` | `<v1>` = `ab`, `cd`; `<n1>` = `12` |
| `file.tar.gz` | `<a1>.<w1>` | `<a1>` = `file.tar`: the only way to match |
| `aaaa` | `<a1><a2>` | `<a1>` = `aaaa`: equal elements, the left one wins |

### Replace pattern

The replace pattern uses the same syntax for defining classes and groups as the search pattern. However, you must specify a numeric identifier for each class or group to link it to the search pattern and, consequently, to a specific substring of the source string. A quantifier in the replace pattern sets the number of times an element (class or group) is repeated in the output string. If no quantifier is given, the element is repeated as many times as it was in the input string. If you don't need to change the contents of a group, you can refer to it using the short form without a body: `<g#>`. Inside the body of a group `<g#|...|>` in the replace pattern you may only use the classes and groups that belong directly to the group with the same identifier in the search pattern. Some of them may be omitted and the plain text between them may be changed, but classes or groups defined outside that group cannot be used there. Conversely, a class or group that is defined inside a group in the search pattern can only be used inside the body of that same group: not at the top level of the replace pattern and not in the body of an enclosing group. To transform strings in the replace pattern you can use built-in functions.


### Functions (replace pattern only)

| Function | Result |
|---|---|
| `@uc<str>` | upper case |
| `@lc<str>` | lower case |
| `@ar<str, len, ch>` | right-aligned in `len` characters: padded with `ch` on the left, or cut from the left |
| `@al<str, len, ch>` | left-aligned in `len` characters: padded with `ch` on the right, or cut from the right |
| `@map<str, symbols, replacement>` | every character `symbols[i]` replaced by `replacement[i]` |
| `@add<str, val>` | adds the integer `val` (may be negative) to the first number in `str`; leading zeros keep their width (`007` + 1 = `008`); no number in `str` means no match |

Spaces around arguments are ignored (`\ ` is a literal space).
The first argument has a compact form, for example: 
* `@uc<w1>` = `@uc<<w1>>`
* `@ar<n1, 5, *>` = `@ar<<n1>, 5, *>`
* `@uc<g1:_<w1>>` = `@uc<<g1|_<w1>|>>`

### Examples

|  | Value |
| --- | --- |
| Input | `02_na_na_na.mp3` |
| Search | `<n1><g1\|_<l1><w1>\|>.mp3` |
| Replace | `<n1>.<g1\| @uc<l1><w1>\|>.mp3` |
| Output | `02. Na Na Na.mp3` |

| | Value |
| --- | --- |
| Input | `Shadowsocks-4.4.1.0(1).zip` |
| Search | `<w1>-<d1><g1\|.<d>\|><g\|(<n>)\|>{0,1}.zip` |
| Replace | `<w1>-<d1><g1>{1}.zip` |
| Output | `Shadowsocks-4.4.zip` |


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

To apply the same patterns to many strings, compile them once with `prx_compile` and call `prx_apply` for each string, then release with `prx_free_program`. A compiled program is read-only and can be shared between threads. Statuses: `PRX_OK`, `PRX_NO_MATCH`,`PRX_SYNTAX_ERROR` (with `err.source` and a 1-based `err.position`), `PRX_OUT_OF_MEMORY`, `PRX_LIMIT_EXCEEDED` (matching aborted after too many steps on a very ambiguous pattern).
