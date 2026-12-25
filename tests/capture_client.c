/* A scripted X client for tests/smoke_capture.sh: a window of four quadrants
 * (red, green, blue, white, by rows from the top left), painted every 16 ms.
 *
 *   capture_client [--title T] [--class C] [--size WxH] [--border N] [--static]
 *                  [--go FILE] [--grab-key NAME] [ACTION@MS ...]
 *
 * --border gives the window a yellow X border of N pixels (default none).
 * --static paints once. Prints "window 0xID" for each window it opens, once
 * that window is painted, and "closed SECONDS" (the wall clock, just before)
 * when it has destroyed one. --grab-key takes Ctrl+Super+NAME before the window
 * opens. "got SYMBOL" reports each key pressed in the window. ACTIONs run
 * at MS milliseconds after the start, or after FILE appears with --go:
 *
 *   resize=WxH  move=X,Y  unmap  map  close
 *   cover       an opaque black window over the whole of this one
 *   replace     destroy the window, and open a new one 200 ms later
 *   stop        stop painting
 *   flip        paint the quadrants in the opposite order from now on
 *   click=B     move the pointer to the window's middle and click button B
 *   escape      press Escape
 *   pointer=X,Y move the pointer there, from the window's top left corner, and
 *               give the window its own: magenta, 8x16, its hotspot at 2,3
 *   hide-pointer  give the window an empty one, as games do
 *   wander      keep the pointer moving over the window from now on
 *   key=NAME    press Ctrl+Super+NAME; NAME is a symbol such as d or minus
 *   hold-key=NAME,MS  the same, and let go after MS milliseconds
 *   tap=NAME    press NAME alone
 *   locks       press Caps Lock and Num Lock
 *   swap-keys=A,B  exchange what two keys give, as another layout does
 *   print-focus print "focus 0xID"
 *
 * It runs until it is killed; after close it stays, without a window. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <xcb/xcb.h>
#include <xcb/xtest.h>

#include "util/timing.h"

#define FRAME_NS 16000000ull

typedef struct {
    char name[32], arg[32];
    int a, b;
    uint64_t at_ns;
    bool done;
} action;

static xcb_connection_t *x;
static xcb_screen_t *scr;
static xcb_window_t win;
static xcb_gcontext_t gc;
static int width = 640, height = 360, border;
static const char *title = "capture client", *cls = "CaptureClient";
static bool flipped;

static void die(const char *what)
{
    fprintf(stderr, "capture_client: %s\n", what);
    exit(1);
}

static void sync_x(void)
{
    free(xcb_get_input_focus_reply(x, xcb_get_input_focus(x), NULL));
    if (xcb_connection_has_error(x))
        exit(0); /* the test's X server has ended */
}

static xcb_atom_t atom(const char *name)
{
    xcb_intern_atom_reply_t *r =
        xcb_intern_atom_reply(x, xcb_intern_atom(x, 0, (uint16_t)strlen(name), name), NULL);
    if (!r)
        die("no atom");
    xcb_atom_t a = r->atom;
    free(r);
    return a;
}

static void paint(void)
{
    static const uint32_t rgb[4] = {0xff0000, 0x00ff00, 0x0000ff, 0xffffff};
    int hw = width / 2, hh = height / 2;
    for (int i = 0; i < 4 && hw > 0 && hh > 0; i++) {
        xcb_rectangle_t r = {(int16_t)(i % 2 * hw), (int16_t)(i / 2 * hh),
                             (uint16_t)(i % 2 ? width - hw : hw),
                             (uint16_t)(i / 2 ? height - hh : hh)};
        xcb_change_gc(x, gc, XCB_GC_FOREGROUND, &rgb[flipped ? 3 - i : i]);
        xcb_poly_fill_rectangle(x, win, gc, 1, &r);
    }
    xcb_flush(x);
}

static xcb_window_t make_window(int x0, int y0, bool cover)
{
    xcb_window_t w = xcb_generate_id(x);
    uint32_t v[] = {scr->black_pixel, 0xffff00, cover,
                    XCB_EVENT_MASK_EXPOSURE | XCB_EVENT_MASK_KEY_PRESS};
    xcb_create_window(x, scr->root_depth, w, scr->root, (int16_t)x0, (int16_t)y0,
                      (uint16_t)width, (uint16_t)height, (uint16_t)border,
                      XCB_WINDOW_CLASS_INPUT_OUTPUT, scr->root_visual,
                      XCB_CW_BACK_PIXEL | XCB_CW_BORDER_PIXEL | XCB_CW_OVERRIDE_REDIRECT |
                          XCB_CW_EVENT_MASK, v);
    return w;
}

static void open_window(void)
{
    win = make_window(100, 80, false);
    uint32_t pid = (uint32_t)getpid();
    char wm_class[256];
    int n = snprintf(wm_class, sizeof wm_class, "client%c%s", 0, cls);
    xcb_change_property(x, XCB_PROP_MODE_REPLACE, win, atom("_NET_WM_NAME"), atom("UTF8_STRING"),
                        8, (uint32_t)strlen(title), title);
    xcb_change_property(x, XCB_PROP_MODE_REPLACE, win, XCB_ATOM_WM_CLASS, XCB_ATOM_STRING, 8,
                        (uint32_t)n + 1, wm_class);
    xcb_change_property(x, XCB_PROP_MODE_REPLACE, win, atom("_NET_WM_PID"), XCB_ATOM_CARDINAL, 32,
                        1, &pid);
    xcb_map_window(x, win);
    paint();
    sync_x();
    printf("window 0x%x\n", (unsigned)win);
    fflush(stdout);
}

static void fake(uint8_t type, uint8_t detail)
{
    xcb_test_fake_input(x, type, detail, XCB_CURRENT_TIME, XCB_NONE, 0, 0, 0);
}

static const struct {
    const char *name;
    xcb_keysym_t sym;
} symbols[] = {
    {"Escape", 0xff1b}, {"Control_L", 0xffe3}, {"Super_L", 0xffeb}, {"Caps_Lock", 0xffe5},
    {"Num_Lock", 0xff7f}, {"minus", '-'}, {"equal", '='}, {"bracketleft", '['},
    {"bracketright", ']'},
};

/* The symbol called name: one of the above, or a letter. */
static xcb_keysym_t symbol(const char *name)
{
    for (size_t i = 0; i < sizeof symbols / sizeof symbols[0]; i++)
        if (!strcmp(name, symbols[i].name))
            return symbols[i].sym;
    if (!name[0] || name[1])
        die("unknown key");
    return (xcb_keysym_t)name[0];
}

static xcb_get_keyboard_mapping_reply_t *keymap(void)
{
    const xcb_setup_t *s = xcb_get_setup(x);
    xcb_get_keyboard_mapping_reply_t *m = xcb_get_keyboard_mapping_reply(
        x, xcb_get_keyboard_mapping(x, s->min_keycode,
                                    (uint8_t)(s->max_keycode - s->min_keycode + 1)), NULL);
    if (!m)
        die("no keyboard mapping");
    return m;
}

/* The key that gives sym now. */
static uint8_t key_code(xcb_keysym_t want)
{
    xcb_get_keyboard_mapping_reply_t *m = keymap();
    const xcb_keysym_t *sym = xcb_get_keyboard_mapping_keysyms(m);
    int n = xcb_get_keyboard_mapping_keysyms_length(m), code = 0;
    for (int i = 0; i < n && !code; i++)
        if (sym[i] == want)
            code = xcb_get_setup(x)->min_keycode + i / m->keysyms_per_keycode;
    free(m);
    if (!code)
        die("no such key");
    return (uint8_t)code;
}

static void print_key(uint8_t code)
{
    xcb_get_keyboard_mapping_reply_t *m = keymap();
    printf("got 0x%x\n", (unsigned)xcb_get_keyboard_mapping_keysyms(
                             m)[(code - xcb_get_setup(x)->min_keycode) * m->keysyms_per_keycode]);
    fflush(stdout);
    free(m);
}

/* Ctrl+Super+name down, or up. */
static void shortcut(const char *name, bool down)
{
    uint8_t keys[3] = {key_code(symbol("Control_L")), key_code(symbol("Super_L")),
                       key_code(symbol(name))};
    for (int i = 0; i < 3; i++)
        fake(down ? XCB_KEY_PRESS : XCB_KEY_RELEASE, keys[down ? i : 2 - i]);
}

static void tap(const char *name)
{
    fake(XCB_KEY_PRESS, key_code(symbol(name)));
    fake(XCB_KEY_RELEASE, key_code(symbol(name)));
}

static void swap_keys(const char *a, const char *b)
{
    uint8_t code[2] = {key_code(symbol(a)), key_code(symbol(b))};
    xcb_get_keyboard_mapping_reply_t *m = keymap();
    int per = m->keysyms_per_keycode;
    for (int i = 0; i < 2; i++)
        xcb_change_keyboard_mapping(x, 1, code[i], (uint8_t)per,
                                    xcb_get_keyboard_mapping_keysyms(m) +
                                        (code[1 - i] - xcb_get_setup(x)->min_keycode) * per);
    sync_x();
    free(m);
}

/* Gives the window a w x h pointer with its hotspot at hx, hy: all magenta, or
 * nothing to see. */
static void set_cursor(int w, int h, int hx, int hy, bool shown)
{
    xcb_pixmap_t bits = xcb_generate_id(x);
    xcb_gcontext_t one = xcb_generate_id(x);
    xcb_cursor_t cur = xcb_generate_id(x);
    uint32_t set = shown;
    xcb_rectangle_t all = {0, 0, (uint16_t)w, (uint16_t)h};
    xcb_create_pixmap(x, 1, bits, scr->root, (uint16_t)w, (uint16_t)h);
    xcb_create_gc(x, one, bits, XCB_GC_FOREGROUND, &set);
    xcb_poly_fill_rectangle(x, bits, one, 1, &all);
    xcb_create_cursor(x, cur, bits, bits, 0xffff, 0, 0xffff, 0, 0, 0, (uint16_t)hx, (uint16_t)hy);
    xcb_change_window_attributes(x, win, XCB_CW_CURSOR, &cur);
    xcb_free_cursor(x, cur);
    xcb_free_gc(x, one);
    xcb_free_pixmap(x, bits);
}

int main(int argc, char **argv)
{
    action act[16];
    int acts = 0;
    bool painting = true, wander = false;
    const char *go = NULL, *grab = NULL, *held = NULL;
    uint64_t let_go = 0;
    for (int i = 1; i < argc; i++) {
        const char *s = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(s, "--static")) {
            painting = false;
        } else if (!strncmp(s, "--", 2)) {
            if (!v)
                die("missing value");
            i++;
            if (!strcmp(s, "--title"))
                title = v;
            else if (!strcmp(s, "--class"))
                cls = v;
            else if (!strcmp(s, "--go"))
                go = v;
            else if (!strcmp(s, "--grab-key"))
                grab = v;
            else if (!strcmp(s, "--border"))
                border = atoi(v);
            else if (strcmp(s, "--size") || sscanf(v, "%dx%d", &width, &height) != 2)
                die("bad option");
        } else {
            const char *at = strrchr(s, '@'), *eq = strchr(s, '=');
            action *a = &act[acts++];
            if (!at || acts == 16)
                die("bad action");
            memset(a, 0, sizeof *a);
            size_t n = (size_t)((eq ? eq : at) - s);
            if (n >= sizeof a->name)
                die("bad action");
            memcpy(a->name, s, n);
            if (eq && (size_t)(at - eq) <= sizeof a->arg)
                memcpy(a->arg, eq + 1, (size_t)(at - eq) - 1);
            if (eq)
                sscanf(eq + 1, "%d%*[x,]%d", &a->a, &a->b);
            a->at_ns = strtoull(at + 1, NULL, 10) * 1000000ull;
        }
    }
    x = xcb_connect(NULL, NULL);
    if (xcb_connection_has_error(x))
        die("no X server");
    scr = xcb_setup_roots_iterator(xcb_get_setup(x)).data;
    gc = xcb_generate_id(x);
    xcb_create_gc(x, gc, scr->root, 0, NULL);
    if (grab)
        xcb_grab_key(x, 0, scr->root, XCB_MOD_MASK_CONTROL | XCB_MOD_MASK_4,
                     key_code(symbol(grab)), XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
    open_window();

    uint64_t t0 = go ? 0 : xrd_now_ns(), reopen = 0;
    for (;;) {
        for (xcb_generic_event_t *e; (e = xcb_poll_for_event(x));) {
            const xcb_key_press_event_t *k = (const xcb_key_press_event_t *)e;
            if (e->response_type == XCB_KEY_PRESS && k->event == win)
                print_key(k->detail);
            free(e);
        }
        uint64_t now = xrd_now_ns();
        if (!t0 && access(go, F_OK) == 0)
            t0 = now;
        for (int i = 0; i < acts; i++) {
            action *a = &act[i];
            if (!t0 || a->done || now - t0 < a->at_ns)
                continue;
            a->done = true;
            if (!strcmp(a->name, "resize")) {
                uint32_t wh[] = {(uint32_t)a->a, (uint32_t)a->b};
                width = a->a;
                height = a->b;
                xcb_configure_window(x, win, XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT,
                                     wh);
            } else if (!strcmp(a->name, "move")) {
                uint32_t xy[] = {(uint32_t)a->a, (uint32_t)a->b};
                xcb_configure_window(x, win, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y, xy);
            } else if (!strcmp(a->name, "unmap")) {
                xcb_unmap_window(x, win);
            } else if (!strcmp(a->name, "map")) {
                xcb_map_window(x, win);
            } else if (!strcmp(a->name, "cover")) {
                xcb_map_window(x, make_window(100, 80, true));
            } else if (!strcmp(a->name, "close") || !strcmp(a->name, "replace")) {
                struct timespec ts;
                timespec_get(&ts, TIME_UTC);
                xcb_destroy_window(x, win);
                win = XCB_NONE;
                sync_x();
                printf("closed %lld.%03ld\n", (long long)ts.tv_sec, ts.tv_nsec / 1000000);
                fflush(stdout);
                reopen = a->name[0] == 'r' ? now + 200000000ull : 0;
            } else if (!strcmp(a->name, "stop")) {
                painting = false;
            } else if (!strcmp(a->name, "flip")) {
                flipped = true;
            } else if (!strcmp(a->name, "click")) {
                xcb_warp_pointer(x, XCB_NONE, win, 0, 0, 0, 0, (int16_t)(width / 2),
                                 (int16_t)(height / 2));
                fake(XCB_BUTTON_PRESS, (uint8_t)a->a);
                fake(XCB_BUTTON_RELEASE, (uint8_t)a->a);
            } else if (!strcmp(a->name, "escape")) {
                tap("Escape");
            } else if (!strcmp(a->name, "pointer")) {
                sync_x(); /* after a click: the server has seen it */
                set_cursor(8, 16, 2, 3, true);
                xcb_warp_pointer(x, XCB_NONE, win, 0, 0, 0, 0, (int16_t)a->a, (int16_t)a->b);
            } else if (!strcmp(a->name, "hide-pointer")) {
                set_cursor(1, 1, 0, 0, false);
            } else if (!strcmp(a->name, "wander")) {
                wander = true;
            } else if (!strcmp(a->name, "key")) {
                shortcut(a->arg, true);
                shortcut(a->arg, false);
            } else if (!strcmp(a->name, "hold-key")) {
                char *ms = strchr(a->arg, ',');
                if (!ms || held)
                    die("bad hold-key");
                *ms = '\0';
                held = a->arg;
                let_go = now + strtoull(ms + 1, NULL, 10) * 1000000ull;
                shortcut(held, true);
            } else if (!strcmp(a->name, "tap")) {
                tap(a->arg);
            } else if (!strcmp(a->name, "locks")) {
                tap("Caps_Lock");
                tap("Num_Lock");
            } else if (!strcmp(a->name, "swap-keys")) {
                char *b = strchr(a->arg, ',');
                if (!b)
                    die("bad swap-keys");
                *b = '\0';
                swap_keys(a->arg, b + 1);
            } else if (!strcmp(a->name, "print-focus")) {
                xcb_get_input_focus_reply_t *f =
                    xcb_get_input_focus_reply(x, xcb_get_input_focus(x), NULL);
                printf("focus 0x%x\n", f ? (unsigned)f->focus : 0u);
                fflush(stdout);
                free(f);
            } else {
                die("unknown action");
            }
        }
        if (held && now >= let_go) {
            shortcut(held, false);
            held = NULL;
        }
        if (wander && win) {
            static int step;
            step = (step + 7) % 300;
            xcb_warp_pointer(x, XCB_NONE, win, 0, 0, 0, 0, (int16_t)(20 + step), 50);
        }
        if (reopen && now >= reopen) {
            reopen = 0;
            open_window();
        }
        if (painting && win)
            paint();
        sync_x();
        xrd_sleep_ns(FRAME_NS);
    }
}
