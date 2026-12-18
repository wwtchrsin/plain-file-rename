/*
 * test_plain_regex.c - tests for the plain-regex library.
 */
#include <stdio.h>
#include <string.h>

#include "plain_regex.h"

static int g_failed = 0;
static int g_total = 0;

/* Expects a successful transformation with the given output. */
static void expect_ok(const char *input, const char *search,
                      const char *replace, const char *expected)
{
    char *out = NULL;
    prx_error err;
    prx_status st = prx_transform(search, replace, input, &out, &err);
    g_total++;
    if (st != PRX_OK || strcmp(out, expected) != 0) {
        g_failed++;
        printf("FAIL: \"%s\" | \"%s\" -> \"%s\"\n", input, search, replace);
        if (st == PRX_OK)
            printf("      expected \"%s\", got \"%s\"\n", expected, out);
        else
            printf("      expected \"%s\", got status %d: %s\n", expected,
                   (int)st, err.message);
    } else {
        printf("ok:   \"%s\" -> \"%s\"\n", input, out);
    }
    prx_free(out);
}

/* Expects a specific non-OK status. */
static void expect_status(const char *input, const char *search,
                          const char *replace, prx_status expected)
{
    char *out = NULL;
    prx_error err;
    prx_status st = prx_transform(search, replace, input, &out, &err);
    g_total++;
    if (st != expected) {
        g_failed++;
        printf("FAIL: \"%s\" | \"%s\" -> \"%s\"\n", input, search, replace);
        printf("      expected status %d, got %d (%s) %s\n", (int)expected,
               (int)st, err.message, out ? out : "");
    } else {
        printf("ok:   \"%s\" | \"%s\" -> \"%s\": %s\n", input, search,
               replace, st == PRX_OK ? out : err.message);
    }
    prx_free(out);
}

int main(void)
{
    printf("== tests from the specification ==\n");
    expect_ok("05_planetary_go_.mp3",
              "<d1>{2}<g1|_<l1><w1>|><s:_>{0,1}.mp3",
              "<d1><g1| @uc<l1><w1>|>.mp3", "05 Planetary Go.mp3");
    expect_ok("Shadowsocks-4.4.1.0(1).zip",
              "Shadowsocks-<d1><g1|.<d>|>(<n>).zip",
              "Shadowsocks-<d1><g1>{1}.zip", "Shadowsocks-4.4.zip");
    /* Test 3 exactly as given: the literal '_' of the replace pattern is
     * copied to the output. */
    expect_ok("foobar2000-x64_v2.24.3.exe", "<w1><n1>-<w2><n2>_<a>.exe",
              "@uc<w1><n1>_@map<w2, xyz, XYZ><n2>.exe",
              "FOOBAR2000_X64.exe");
    /* Test 3 with '-' in the replace pattern gives the expected output. */
    expect_ok("foobar2000-x64_v2.24.3.exe", "<w1><n1>-<w2><n2>_<a>.exe",
              "@uc<w1><n1>-@map<w2, xyz, XYZ><n2>.exe",
              "FOOBAR2000-X64.exe");

    printf("== example from the description ==\n");
    expect_ok("ab.mp3", "<l1><l2>.mp3", "<l2><l1>.mp3", "ba.mp3");
    expect_ok("cd.mp3", "<l1><l2>.mp3", "<l2><l1>.mp3", "dc.mp3");
    expect_status("efg.mp3", "<l1><l2>.mp3", "<l2><l1>.mp3", PRX_NO_MATCH);

    printf("== classes and quantifiers ==\n");
    expect_ok("abc123", "<w1><n1>", "<n1><w1>", "123abc");
    expect_ok("abc123", "<l1>{2}<a1>", "<a1>-<l1>", "c123-ab");
    expect_ok("abc", "<l1>{1,}<l2>", "<l2>", "c");
    expect_ok("a-b_c", "<l1><r1:-_><l2><r2:-_><l3>", "<l1><l2><l3><r1><r2>",
              "abc-_");
    expect_ok("xxabab.txt", "xx<s1:ab>{1,}.txt", "<s1>{1}", "ab");
    expect_ok("2024", "<d1>{2,3}<d2>{1,}", "<d1>|<d2>", "202|4");
    expect_ok("track7.ogg", "track<n1>.<w1>", "<w1>:<n1>", "ogg:7");
    expect_ok("a b", "<p1>", "[<p1>]", "[a b]");
    expect_status("ab", "<l>{3}", "x", PRX_NO_MATCH);
    expect_ok("The.Movie.2019.mkv", "<a1>.<n1>{4}.<w1>", "<a1> (<n1>).<w1>",
              "The.Movie (2019).mkv");

    printf("== stage 1: the more specific consumer wins a character ==\n");
    /* <d> (4) beats <a> (0) for the first digit */
    expect_ok("a1b2c3", "<a1><d1><a2>", "<a1>|<d1>|<a2>", "a|1|b2c3");
    /* plain text (5) beats <a> (0) */
    expect_ok("a-b-c", "<a1>-<a2>", "<a1>|<a2>", "a|b-c");
    expect_ok("my.file.txt", "<a1>.<a2>", "<a1>|<a2>", "my|file.txt");
    /* <n> (2) keeps the digits from <a> (0) */
    expect_ok("ab12cd", "<a1><n1><a2>", "<a1>|<n1>|<a2>", "ab|12|cd");
    /* <v> (1) beats <a> (0), so <a> stays empty */
    expect_ok("12ab", "<a1><v1>", "<a1>|<v1>", "|12ab");
    /* <w> (2) beats <a> (0) while there are letters */
    expect_ok("abc123", "<w1><a1>", "<w1>|<a1>", "abc|123");
    /* <r> (4) beats <v> (1), <n> (2) beats <v> (1) */
    expect_ok("_ab=cd12", "<g1|<r1:_=><v1>|><n1>",
              "<g1|[<r1>|<v1>]|>(<n1>)", "[_|ab][=|cd](12)");
    /* specificity only chooses between matches: the pattern still has to
     * match, so a less specific class consumes what it must */
    expect_ok("The.Movie.2019.mkv", "<a1>.<n1>{4}.<w1>", "<a1>|<n1>|<w1>",
              "The.Movie|2019|mkv");
    expect_ok("file.tar.gz", "<a1>.<w1>", "<a1>|<w1>", "file.tar|gz");
    expect_ok("x5", "<p1><d1>", "<p1>|<d1>", "x|5");

    printf("== stage 2: the more deeply nested consumer wins ==\n");
    expect_ok("12", "<g1|<d1>|>{0,}<d2>{0,}", "<g1|(<d1>)|>-<d2>", "(1)(2)-");
    expect_ok("12", "<d2>{0,}<g1|<d1>|>{0,}", "<d2>-<g1|(<d1>)|>", "-(1)(2)");
    expect_ok("a1b2", "<g1|<l1><d1>{0,1}|><d2>", "<g1|(<l1><d1>)|>-<d2>",
              "(a1)(b)-2");

    printf("== stage 3: the consumer further left wins ==\n");
    expect_ok("aaaa", "<a1><a2>", "<a1>|<a2>", "aaaa|");
    expect_ok("abc", "<w1><w2>", "<w1>|<w2>", "ab|c");
    expect_ok("abcdef", "<l1>{1,3}<a1>", "<l1>|<a1>", "abc|def");
    expect_ok("2024", "<d1>{2,3}<d2>{1,}", "<d1>|<d2>", "202|4");

    printf("== groups ==\n");
    expect_status("1.2.3", "<d1><g1|.<d1>|>", "<g1>", PRX_SYNTAX_ERROR);
    expect_ok("1.2.3", "<d1><g1|.<d2>|>", "<d1><g1|-<d2>|>", "1-2-3");
    /* a class inside a group cannot be used outside that group */
    expect_status("1.2.3", "<d1><g1|.<d2>|>", "<d2>", PRX_SYNTAX_ERROR);
    /* every reference has its own counter of used values */
    expect_ok("1.2.3", "<d1><g1|.<d2>|>", "<g1>{1}<g1>{1}", ".2.2");
    expect_ok("1.2.3", "<d1><g1|.<d2>|>", "<g1>{1}<g1>{2}<g1>", ".2.2.3.2.3");
    expect_ok("05", "<d1>{2}", "<d1>{1}-<d1>{1}", "0-0");
    expect_ok("05", "<d1>{2}", "<d1>{1}-<d1>{2}-<d1>", "0-05-05");
    expect_ok("abc", "<w1>", "@uc<w1{1}><w1>{2}", "Aab");
    expect_status("05", "<d1>{2}", "<d1>{1}<d1>{3}", PRX_NO_MATCH);
    /* counters restart in every repetition of a group */
    expect_ok("a12b34", "<g1|<l1><d1>{2}|>", "<g1|<l1>:<d1>|>", "a:12b:34");
    expect_ok("ab12cd34", "<g1|<w1><n1>|>{2}", "<g1|<n1><w1>|>", "12ab34cd");
    expect_ok("a1b22c333", "<g1|<l1><g2|<d1>|>|>",
              "<g1|<l1>:<g2>|>", "a:1b:22c:333");
    expect_status("a1b22", "<g1|<l1><g2|<d1>|>|>", "<g2>{1,}",
                  PRX_SYNTAX_ERROR);
    expect_status("a1b22", "<g1|<l1><g2|<d1>|>|>", "<d1>", PRX_SYNTAX_ERROR);
    expect_status("a1b22", "<g1|<l1><g2|<d1>|>|>", "@uc<l1>",
                  PRX_SYNTAX_ERROR);
    expect_status("ab", "<|<l1>|>", "<l1>", PRX_SYNTAX_ERROR);
    expect_ok("a1b22", "<g1|<l1><g2|<d1>|>|>", "<g1|<g2|<d1>|>|>", "122");
    expect_ok("x-y-z", "<|<l1>-|>{2}<l2>", "<l2>", "z");
    expect_status("1.2.3", "<d1><g1|.<d2>|>", "<g1>{3}", PRX_NO_MATCH);
    expect_ok("ab", "<g1|<l1>{2}|>{1}", "<g1| <l1>|>", " ab");
    /* a group body may omit classes and change the plain text */
    expect_ok("a-1_b-2_", "<g1|<l1>-<d1>_|>", "<g1|<d1>|>", "12");
    expect_ok("a1b22", "<g1|<l1><g2|<d1>|>|>", "<g1|<l1><g2|=<d1>|>;|>",
              "a=1;b=2=2;");

    printf("== <w> and <n> need at least one character ==\n");
    expect_status("ab", "<l1><l2><w1>", "x", PRX_NO_MATCH);
    expect_status("ab", "ab<n1>", "x", PRX_NO_MATCH);
    expect_ok("ab", "<l1><w1>", "<w1>", "b");
    expect_ok("x1", "<w1><n1>", "<n1><w1>", "1x");
    expect_ok("x", "<w1>{0,}", "[<w1>]", "[x]");
    expect_ok("", "<w1>{0,}<n1>{0,}", "[<w1><n1>]", "[]");

    printf("== <p>, <v> and groups need at least one repetition ==\n");
    expect_status("ab", "ab<p1>", "x", PRX_NO_MATCH);
    expect_ok("ab", "ab<p1>{0,}", "[<p1>]", "[]");
    expect_ok("ab", "ab<a1>", "[<a1>]", "[]"); /* <a> keeps {0,} */
    expect_status("ab", "ab<g1|<l1>|>", "x", PRX_NO_MATCH);
    expect_ok("ab", "ab<g1|<l1>|>{0,}", "[<g1>]", "[]");
    expect_ok("abc", "<g1|<l1>|>", "<g1|<l1>.|>", "a.b.c.");
    expect_status("ab", "ab<|x|>", "x", PRX_NO_MATCH);

    printf("== <v>: non-whitespace characters ==\n");
    expect_ok("my song.mp3", "<v1> <v2>.mp3", "<v2>_<v1>.mp3",
              "song_my.mp3");
    expect_ok("a-1_b.c d", "<v1> <v2>", "[<v1>][<v2>]", "[a-1_b.c][d]");
    expect_status("a b", "<v1>", "<v1>", PRX_NO_MATCH);
    expect_status("a\tb", "<v1>", "<v1>", PRX_NO_MATCH);
    expect_status("a\xc2\xa0" "b", "<v1>", "<v1>", PRX_NO_MATCH); /* NBSP */
    expect_status(" x", "<v1>x", "<v1>", PRX_NO_MATCH);
    expect_ok("x", "<v1>{0,}x", "[<v1>]", "[]");
    expect_ok("abcd", "<v1>{2}<v2>", "<v2><v1>", "cdab");
    expect_ok("\xd1\x84\xd0\xb0\xd0\xb9\xd0\xbb 1", "<v1> <n1>",
              "<n1>-<v1>", "1-\xd1\x84\xd0\xb0\xd0\xb9\xd0\xbb");
    expect_status("x", "<v1>", "<v2>", PRX_SYNTAX_ERROR);
    expect_status("x", "<v1><v1>", "<v1>", PRX_SYNTAX_ERROR);
    expect_ok("ab cd", "<v1> <w1>", "@uc<v1>-<w1>", "AB-cd");

    printf("== <c>: one non-whitespace character ==\n");
    expect_ok("a", "<c1>", "[<c1>]", "[a]");
    expect_ok("-", "<c1>", "[<c1>]", "[-]");
    expect_status("ab", "<c1>", "<c1>", PRX_NO_MATCH);
    expect_status(" ", "<c1>", "<c1>", PRX_NO_MATCH);
    expect_status("\t", "<c1>", "<c1>", PRX_NO_MATCH);
    expect_ok("x-y_1", "<c1><c2><c3><c4><c5>", "<c5><c4><c3><c2><c1>",
              "1_y-x");
    expect_ok("abc", "<c1>{3}", "<c1>{2}", "ab");
    expect_ok("\xd1\x84!", "<c1><c2>", "<c2><c1>", "!\xd1\x84");
    expect_ok("ab", "<c><c1>", "<c1>", "b");
    expect_status("x", "<c1><c1>", "<c1>", PRX_SYNTAX_ERROR);
    expect_status("x", "<c1>", "<c2>", PRX_SYNTAX_ERROR);
    expect_ok("ab", "<c1><g1|<c2>|>", "<c1><g1|(<c2>)|>", "a(b)");
    /* specificity 3: <c> beats <w> (2), <v> (1) and <a> (0), loses to
     * <l>, <d>, <r> (4) and plain text (5) */
    expect_ok("abcd", "<v1><c1><v2>", "<v1>|<c1>|<v2>", "a|b|cd");
    expect_ok("abcd", "<a1><c1><a2>", "<a1>|<c1>|<a2>", "|a|bcd");
    expect_ok("ab", "<c1>{0,1}<l1>{0,}", "<c1>|<l1>", "|ab");
    expect_ok("a1", "<c1>{0,1}<d1>{0,1}<a1>", "<c1>|<d1>|<a1>", "a|1|");
    expect_ok("12", "<c1>{0,1}<d1>{0,}", "<c1>|<d1>", "|12");
    expect_ok("x-", "<c1>{0,}<r1:->{0,1}", "<c1>|<r1>", "x|-");
    expect_ok("ab-", "<c1>{0,}-<a1>", "<c1>|<a1>", "ab|");
    expect_ok("ab", "<w1><c1>{0,1}", "<w1>|<c1>", "a|b");

    printf("== functions ==\n");
    expect_ok("hello", "<w1>", "@uc<w1>", "HELLO");
    expect_ok("HeLLo", "<w1>", "@lc<<w1>>", "hello");
    expect_ok("7.mp3", "<n1>.mp3", "@ar<n1, 3, 0>.mp3", "007.mp3");
    expect_ok("12345.mp3", "<n1>.mp3", "@ar<n1, 3, 0>.mp3", "345.mp3");
    expect_ok("ab", "<w1>", "[@al<w1, 4, .>]", "[ab..]");
    expect_ok("abcdef", "<w1>", "[@al<w1, 4, .>]", "[abcd]");
    expect_ok("ab", "<w1>", "[@ar<w1, 4, \\ >]", "[  ab]");
    expect_ok("a_b c", "<a1>", "@map<a1, _\\ , -_>", "a-b_c");
    expect_ok("file9.txt", "file<n1>.txt", "file@add<n1, 1>.txt",
              "file10.txt");
    expect_ok("file09.txt", "file<n1>.txt", "file@add<n1, 1>.txt",
              "file10.txt");
    expect_ok("file007.txt", "file<n1>.txt", "file@add<n1, -2>.txt",
              "file005.txt");
    expect_ok("ep 05", "<a1>", "@add<a1, +10>", "ep 15");
    expect_status("abc", "<w1>", "@add<w1, 1>", PRX_NO_MATCH);
    expect_status("1", "<n1>", "@add<n1, x>", PRX_NO_MATCH);
    expect_ok("the_song_name", "<w1><g1|_<l1><w2>|>",
              "@uc<w1>@uc<g1: <l1><w2>>", "THE SONG NAME");
    expect_ok("the_song_name", "<w1><g1|_<l1><w2>|>",
              "<w1><g1| @uc<l1><w2>|>", "the Song Name");
    expect_ok("ab", "<w1>", "@uc<@lc<w1>X>", "ABX");
    expect_ok("abc", "<w1>", "@ar<@uc<w1>, 5, *>", "**ABC");

    printf("== escaping ==\n");
    expect_ok("a<b>{c}@", "a\\<<l1>\\>\\{<l2>\\}\\@", "\\<<l2><l1>\\>\\@",
              "<cb>@");
    /* '$' is not special: no escaping needed in either pattern */
    expect_ok("$5.txt", "$<d1>.txt", "<d1>$.txt", "5$.txt");
    expect_ok("ab", "<w1>", "$uc<w1>", "$ucab");
    expect_ok("me@host", "me\\@<w1>", "<w1>\\@me", "host@me");
    /* an unescaped '@' starts a function */
    expect_status("a@b", "a@b", "x", PRX_SYNTAX_ERROR);
    expect_status("ab", "<w1>", "<w1>@b", PRX_SYNTAX_ERROR);
    expect_ok("a,b", "<l1>,<l2>", "<l2>,<l1>", "b,a");

    printf("== unicode ==\n");
    expect_ok("\xd0\xbf\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82_1.txt",
              "<w1>_<n1>.txt", "@uc<w1> <n1>.txt",
              "\xd0\x9f\xd0\xa0\xd0\x98\xd0\x92\xd0\x95\xd0\xa2 1.txt");

    printf("== syntax errors ==\n");
    expect_status("x", "<l1><l1>", "<l1>", PRX_SYNTAX_ERROR);
    expect_status("x", "<l1>", "<l2>", PRX_SYNTAX_ERROR);
    expect_status("x", "<l1>", "<w1>", PRX_SYNTAX_ERROR);
    expect_status("x", "<l>", "<l>", PRX_SYNTAX_ERROR);
    expect_status("x", "<x1>", "a", PRX_SYNTAX_ERROR);
    expect_status("x", "<l1>{2,1}", "a", PRX_SYNTAX_ERROR);
    expect_status("x", "a{2}", "a", PRX_SYNTAX_ERROR);
    expect_status("x", "<g1|<l1>", "a", PRX_SYNTAX_ERROR);
    expect_status("x", "<l1>", "@foo<l1>", PRX_SYNTAX_ERROR);
    expect_status("x", "<l1>", "@uc<l1, 2>", PRX_SYNTAX_ERROR);
    expect_status("x", "@uc<l1>", "a", PRX_SYNTAX_ERROR);
    expect_status("x", "<l40000>", "a", PRX_SYNTAX_ERROR);
    expect_status("x", "<s1:>", "a", PRX_SYNTAX_ERROR);
    expect_status("x", "<g1|<l1>|>", "<g1|<l1>{1}|>", PRX_SYNTAX_ERROR);
    expect_status("x", "a\\", "a", PRX_SYNTAX_ERROR);
    expect_status("x", "a>", "a", PRX_SYNTAX_ERROR);
    expect_status("x", "<l1><w1><l2>", "<l1><w1><l2>", PRX_NO_MATCH);

    printf("== replace pattern: identifiers and group bodies ==\n");
    /* classes and groups without identifiers are not allowed */
    expect_status("ab", "<g1|<l>|>", "<g1|<l>|>", PRX_SYNTAX_ERROR);
    expect_status("ab", "<|<l1>|>", "<|<l1>|>", PRX_SYNTAX_ERROR);
    expect_status("ab", "<|<l1>|>", "<g>", PRX_SYNTAX_ERROR);
    /* a group body may only use the classes of that group */
    expect_status("1.2", "<d1><g1|.<d2>|>", "<g1|<d1><d2>|>",
                  PRX_SYNTAX_ERROR);
    expect_status("a1", "<l1><g1|<d1>|><g2|<d2>|>", "<g1|<d2>|>",
                  PRX_SYNTAX_ERROR);
    expect_status("a1", "<g1|<l1>|><g2|<d1>|>", "<g1|<g2>|>",
                  PRX_SYNTAX_ERROR);
    /* also for nested groups: classes of the outer group are not visible */
    expect_status("a1", "<g1|<l1><g2|<d1>|>|>", "<g1|<g2|<l1><d1>|>|>",
                  PRX_SYNTAX_ERROR);
    /* nor are classes of a nested group visible in the outer group body */
    expect_status("a1", "<g1|<l1><g2|<d1>|>|>", "<g1|<l1><d1>|>",
                  PRX_SYNTAX_ERROR);
    /* nor may a nested group appear in the body of a different group */
    expect_status("a1", "<g1|<l1><g2|<d1>|>|><g3|<l2>|>", "<g3|<g2>|>",
                  PRX_SYNTAX_ERROR);
    /* the same holds for the compact form in functions */
    expect_status("1.2", "<d1><g1|.<d2>|>", "@uc<g1:<d1>>",
                  PRX_SYNTAX_ERROR);

    printf("\n%d of %d tests passed\n", g_total - g_failed, g_total);
    return g_failed ? 1 : 0;
}
