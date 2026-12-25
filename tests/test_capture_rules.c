/* The pure decisions of --capture (src/capture/rules.c). */
#include <stdarg.h>
#include <stddef.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <cmocka.h>

#include "capture/rules.h"

#define S(x) ((uint64_t)((x) * 1000.0 + 0.5) * 1000000ull) /* seconds to ns */

static void parse(void **state)
{
    (void)state;
    char err[256] = "";
    xrd_cap_spec s;
    assert_int_equal(xrd_cap_parse("pick", &s, err, sizeof err), 0);
    assert_int_equal(s.kind, XRD_CAP_PICK);
    assert_int_equal(xrd_cap_parse("0x3a00007", &s, err, sizeof err), 0);
    assert_int_equal(s.kind, XRD_CAP_ID);
    assert_int_equal(s.id, 0x3a00007);
    assert_int_equal(xrd_cap_parse("0XFFFFFFFF", &s, err, sizeof err), 0);
    assert_true(s.id == 0xffffffffu);
    assert_int_equal(xrd_cap_parse("Doom", &s, err, sizeof err), 0);
    assert_int_equal(s.kind, XRD_CAP_TITLE);
    assert_string_equal(s.title, "Doom");

    char longest[257];
    memset(longest, 'a', sizeof longest);
    longest[256] = '\0';
    const char *bad[] = {"", "0x", "0xzz", "0x1ffffffff", "0x3a00007 ", "0x0",
                         "0x10000000000000001", longest};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        err[0] = '\0';
        assert_int_equal(xrd_cap_parse(bad[i], &s, err, sizeof err), -1);
        assert_non_null(strstr(err, "--capture"));
    }
    longest[255] = '\0';
    assert_int_equal(xrd_cap_parse(longest, &s, err, sizeof err), 0);
    assert_string_equal(s.title, longest);
}

static void title_matches(void **state)
{
    (void)state;
    assert_true(xrd_cap_title_matches("Super Doom 3", "doom"));
    assert_true(xrd_cap_title_matches("aab", "AB"));
    assert_true(xrd_cap_title_matches("Doom", "Doom"));
    assert_false(xrd_cap_title_matches("Doom", "doom 3"));
    assert_false(xrd_cap_title_matches("", "doom"));
}

static void title_clean(void **state)
{
    (void)state;
    const char *t[][2] = {
        {"a\x1b[31mb\n", "a?[31mb?"},
        {"\x7f", "?"},
        {"caf\xc3\xa9 \xe2\x82\xac \xf0\x9f\x8e\xae", "caf\xc3\xa9 \xe2\x82\xac \xf0\x9f\x8e\xae"},
        {"a\xc2\x9b" "31mb", "a??31mb"}, /* U+009B, the one-character ESC [ */
        {"a\x9b" "31mb", "a?31mb"},      /* the same as a bare byte */
        {"cut \xe2\x82", "cut ??"},      /* a character cut at the end */
        {"", ""},
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) {
        char buf[64];
        snprintf(buf, sizeof buf, "%s", t[i][0]);
        xrd_cap_title_clean(buf);
        assert_string_equal(buf, t[i][1]);
    }
}

static xrd_cap_win win(uint32_t pid, const char *cls, double opened_s)
{
    xrd_cap_win w = {.id = 1, .pid = pid, .w = 640, .h = 480, .normal = true, .visible = true,
                     .opened_ns = S(opened_s)};
    snprintf(w.wm_class, sizeof w.wm_class, "%s", cls);
    return w;
}

static bool followed(xrd_cap_win w, xrd_cap_win gone)
{
    return xrd_cap_follow(&w, 1, &gone, S(10)) == 0;
}

static void follow_time(void **state)
{
    (void)state;
    const xrd_cap_win gone = win(42, "game.Game", 0);
    assert_true(followed(win(42, "", 9), gone));
    assert_true(followed(win(42, "", 12), gone));
    assert_true(followed(win(42, "", 13), gone));
    assert_false(followed(win(42, "", 6.9), gone));
    assert_false(followed(win(42, "", 13.1), gone));
    assert_false(followed(win(42, "", 0), gone)); /* open since before the start */
    assert_int_equal(xrd_cap_follow(NULL, 0, &gone, S(10)), -1);

    /* closed within 3 s of the start: 0 still means "already open" */
    xrd_cap_win w = win(42, "", 0);
    assert_int_equal(xrd_cap_follow(&w, 1, &gone, S(1)), -1);
}

static void follow_same_application(void **state)
{
    (void)state;
    assert_true(followed(win(43, "game.Game", 11), win(42, "game.Game", 0)));
    assert_false(followed(win(43, "other.Other", 11), win(42, "game.Game", 0)));
    assert_false(followed(win(0, "other.Other", 11), win(0, "game.Game", 0)));
    assert_false(followed(win(0, "", 11), win(0, "", 0)));
    assert_false(followed(win(43, "", 11), win(42, "", 0)));
}

static void follow_ordinary_and_largest(void **state)
{
    (void)state;
    const xrd_cap_win gone = win(42, "", 0);
    xrd_cap_win w[4];
    for (int i = 0; i < 4; i++)
        w[i] = win(42, "", 11);
    w[0].visible = false;
    w[0].w = 4000;
    w[1].normal = false;
    w[1].w = 4000;
    assert_int_equal(xrd_cap_follow(w, 2, &gone, S(10)), -1);
    w[3].w = 1920;
    w[3].h = 1080;
    assert_int_equal(xrd_cap_follow(w, 4, &gone, S(10)), 3);
    w[2].w = 65535; /* larger than an int holds */
    w[2].h = 65535;
    assert_int_equal(xrd_cap_follow(w, 4, &gone, S(10)), 2);
}

static void settle(void **state)
{
    (void)state;
    xrd_cap_settle s = {0};
    assert_false(xrd_cap_settle_step(&s, false, S(1)));
    assert_true(xrd_cap_settle_step(&s, true, S(5)));
    assert_true(xrd_cap_settle_step(&s, false, S(5.1)));
    assert_true(xrd_cap_settle_step(&s, false, S(5.5)));
    assert_false(xrd_cap_settle_step(&s, false, S(5.51)));
    assert_false(xrd_cap_settle_step(&s, false, S(5.52)));
    /* a new change starts over */
    assert_true(xrd_cap_settle_step(&s, true, S(6)));
    assert_true(xrd_cap_settle_step(&s, true, S(6.4)));
    assert_true(xrd_cap_settle_step(&s, false, S(6.9)));
    assert_false(xrd_cap_settle_step(&s, false, S(6.91)));
}

static void next_state(void **state)
{
    (void)state;
    assert_int_equal(xrd_cap_next(XRD_CAP_LIVE, XRD_CAP_EV_HIDDEN, 0, S(1)), XRD_CAP_HIDDEN);
    assert_int_equal(xrd_cap_next(XRD_CAP_HIDDEN, XRD_CAP_EV_SHOWN, 0, S(1)), XRD_CAP_LIVE);
    assert_int_equal(xrd_cap_next(XRD_CAP_LIVE, XRD_CAP_EV_CLOSED, S(1), S(1)), XRD_CAP_GONE);
    assert_int_equal(xrd_cap_next(XRD_CAP_HIDDEN, XRD_CAP_EV_CLOSED, S(1), S(1)), XRD_CAP_GONE);
    assert_int_equal(xrd_cap_next(XRD_CAP_LIVE, XRD_CAP_EV_TICK, 0, S(60)), XRD_CAP_LIVE);
    assert_int_equal(xrd_cap_next(XRD_CAP_HIDDEN, XRD_CAP_EV_TICK, 0, S(60)), XRD_CAP_HIDDEN);
    assert_int_equal(xrd_cap_next(XRD_CAP_GONE, XRD_CAP_EV_FOLLOWED, S(1), S(2)), XRD_CAP_LIVE);
    assert_int_equal(xrd_cap_next(XRD_CAP_GONE, XRD_CAP_EV_TICK, S(1), S(3.9)), XRD_CAP_GONE);
    assert_int_equal(xrd_cap_next(XRD_CAP_GONE, XRD_CAP_EV_TICK, S(1), S(4)), XRD_CAP_DONE);
    /* late events of the closed window change nothing */
    assert_int_equal(xrd_cap_next(XRD_CAP_GONE, XRD_CAP_EV_SHOWN, S(1), S(2)), XRD_CAP_GONE);
    assert_int_equal(xrd_cap_next(XRD_CAP_GONE, XRD_CAP_EV_HIDDEN, S(1), S(2)), XRD_CAP_GONE);
    for (int ev = XRD_CAP_EV_SHOWN; ev <= XRD_CAP_EV_TICK; ev++)
        assert_int_equal(xrd_cap_next(XRD_CAP_DONE, (xrd_cap_event)ev, S(1), S(2)), XRD_CAP_DONE);
}

static void shortcuts(void **state)
{
    (void)state;
    static const struct {
        char key;
        const char *label;
    } want[] = {
        {'d', "Ctrl+Super+D"}, {'-', "Ctrl+Super+-"}, {'=', "Ctrl+Super+="},
        {'r', "Ctrl+Super+R"}, {'[', "Ctrl+Super+["}, {']', "Ctrl+Super+]"},
        {'l', "Ctrl+Super+L"}, {'q', "Ctrl+Super+Q"},
    };
    assert_int_equal(xrd_cap_shortcuts_len, sizeof want / sizeof want[0]);
    for (size_t i = 0; i < xrd_cap_shortcuts_len; i++) {
        assert_int_equal(xrd_cap_shortcuts[i].keysym, want[i].key);
        assert_string_equal(xrd_cap_shortcuts[i].label, want[i].label);
    }
}

static void key_is_repeat(void **state)
{
    (void)state;
    assert_true(xrd_cap_key_is_repeat(40, 1000, 40, 1000));
    assert_false(xrd_cap_key_is_repeat(41, 1000, 40, 1000));
    assert_false(xrd_cap_key_is_repeat(40, 999, 40, 1000));
    assert_false(xrd_cap_key_is_repeat(0, 0, 40, 1000)); /* nothing released yet */
}

int main(void)
{
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(parse),
        cmocka_unit_test(title_matches),
        cmocka_unit_test(title_clean),
        cmocka_unit_test(follow_time),
        cmocka_unit_test(follow_same_application),
        cmocka_unit_test(follow_ordinary_and_largest),
        cmocka_unit_test(settle),
        cmocka_unit_test(next_state),
        cmocka_unit_test(shortcuts),
        cmocka_unit_test(key_is_repeat),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
