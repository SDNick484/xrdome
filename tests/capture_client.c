/* A scripted X client for tests/smoke_capture.sh: a window of four quadrants
 * (red, green, blue, white, by rows from the top left), painted every 16 ms.
 *
 *   capture_client [--title T] [--class C] [--size WxH] [--border N] [--static]
 *                  [--go FILE] [ACTION@MS ...]
 *
 * --border gives the window a yellow X border of N pixels (default none).
 * --static paints once. Prints "window 0xID" for each window it opens, once
 * that window is painted, and "closed SECONDS" (the wall clock, just before)
 * when it has destroyed one. ACTIONs run
 * at MS milliseconds after the start, or after FILE appears with --go:
 *
 *   resize=WxH  move=X,Y  unmap  map  close
 *   cover       an opaque black window over the whole of this one
 *   replace     destroy the window, and open a new one 200 ms later
 *   stop        stop painting
 *   flip        paint the quadrants in the opposite order from now on
 *   click=B     move the pointer to the window's middle and click button B
 *   escape      press Escape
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
    char name[32];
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
    uint32_t v[] = {scr->black_pixel, 0xffff00, cover, XCB_EVENT_MASK_EXPOSURE};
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

static uint8_t escape_code(void)
{
    const xcb_setup_t *s = xcb_get_setup(x);
    xcb_get_keyboard_mapping_reply_t *m = xcb_get_keyboard_mapping_reply(
        x, xcb_get_keyboard_mapping(x, s->min_keycode,
                                    (uint8_t)(s->max_keycode - s->min_keycode + 1)), NULL);
    if (!m)
        die("no keyboard mapping");
    const xcb_keysym_t *sym = xcb_get_keyboard_mapping_keysyms(m);
    int n = xcb_get_keyboard_mapping_keysyms_length(m), code = 0;
    for (int i = 0; i < n && !code; i++)
        if (sym[i] == 0xff1b)
            code = s->min_keycode + i / m->keysyms_per_keycode;
    free(m);
    if (!code)
        die("no Escape key");
    return (uint8_t)code;
}

int main(int argc, char **argv)
{
    action act[16];
    int acts = 0;
    bool painting = true;
    const char *go = NULL;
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
    open_window();

    uint64_t t0 = go ? 0 : xrd_now_ns(), reopen = 0;
    for (;;) {
        for (xcb_generic_event_t *e; (e = xcb_poll_for_event(x));)
            free(e);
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
                fake(XCB_KEY_PRESS, escape_code());
                fake(XCB_KEY_RELEASE, escape_code());
            } else {
                die("unknown action");
            }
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
