/* --capture's X side: choosing the window, watching it, and following the one
 * that replaces it. Pixels are capture_gl.c's, decisions rules.c's.
 *
 * Any window may vanish between two requests. So every request either has a
 * reply that may be missing, or is checked, or fails into the event queue,
 * where errors are dropped. */
#include "capture/capture.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <xcb/composite.h>
#include <xcb/damage.h>
#include <xcb/xfixes.h>
#include <xcb/xcb.h>
#include <xcb/xcbext.h> /* xcb_poll_for_reply */

#include "capture/capture_gl.h"
#include "util/printf_attr.h"
#include "util/timing.h"

#define RESIZE_WAIT_NS 100000000ull /* a new pixmap with no damage is copied after this */
#define RETRY_NS 250000000ull       /* between tries when a visible window has no pixmap */
#define SCAN_NS 100000000ull        /* between looks for a replacement */
#define GRAB_TRY_NS 1000000000ull   /* pick: how long another program's grab is waited for */
#define MIN_SIZE 2                  /* a smaller window counts as hidden */
#define MAX_WINDOWS 4096
#define KEYS_MAX 64                 /* shortcuts pressed and not yet acted on */

enum {
    A_CLIENT_LIST, A_NET_NAME, A_PID, A_TYPE, A_TYPE_NORMAL, A_TYPE_DESKTOP, A_TYPE_DOCK,
    A_TYPE_OTHER_FIRST, A_TYPE_OTHER_LAST = A_TYPE_OTHER_FIRST + 10, A_WM_STATE,
    A_ACTIVE_WINDOW, A_COUNT
};
static const char *const atom_names[A_COUNT] = {
    "_NET_CLIENT_LIST", "_NET_WM_NAME", "_NET_WM_PID", "_NET_WM_WINDOW_TYPE",
    "_NET_WM_WINDOW_TYPE_NORMAL", "_NET_WM_WINDOW_TYPE_DESKTOP", "_NET_WM_WINDOW_TYPE_DOCK",
    "_NET_WM_WINDOW_TYPE_TOOLBAR", "_NET_WM_WINDOW_TYPE_MENU", "_NET_WM_WINDOW_TYPE_UTILITY",
    "_NET_WM_WINDOW_TYPE_SPLASH", "_NET_WM_WINDOW_TYPE_DIALOG",
    "_NET_WM_WINDOW_TYPE_DROPDOWN_MENU", "_NET_WM_WINDOW_TYPE_POPUP_MENU",
    "_NET_WM_WINDOW_TYPE_TOOLTIP", "_NET_WM_WINDOW_TYPE_NOTIFICATION",
    "_NET_WM_WINDOW_TYPE_COMBO", "_NET_WM_WINDOW_TYPE_DND", "WM_STATE",
    "_NET_ACTIVE_WINDOW",
};

typedef struct {
    xrd_cap_win w;
    bool exists;
    bool refused; /* the desktop, a panel, or xrdome's own */
    bool input_only;
    int border;
} win_info;

typedef struct {
    uint32_t id;
    uint64_t opened_ns; /* 0: already there when xrdome started */
} seen_win;

struct xrd_capture {
    xcb_connection_t *x;
    xcb_window_t root;
    uint8_t damage_event;
    xcb_atom_t atom[A_COUNT];

    /* the windows open now, to know which one is new */
    seen_win *seen;
    size_t seen_n;
    bool have_wm;       /* the last scan found _NET_CLIENT_LIST */
    bool list_dirty;    /* the list has changed since */
    uint64_t scan_ns;

    /* the captured window; after it has closed, what it was */
    xrd_cap_win win;
    int border;
    bool mapped;
    xcb_damage_damage_t damage;
    xrd_cap_state state;
    uint64_t gone_ns;

    /* its pixels */
    xrd_cap_gl *gl;     /* NULL until xrd_capture_start */
    bool need_attach;   /* its pixmap is not, or no longer, the one attached */
    uint64_t retry_ns;  /* no new try to attach before this */
    bool attached;
    bool copied_once;
    bool damaged;       /* changed since the last copy */
    uint64_t wait_ns;   /* a new pixmap has waited for damage since then; 0: none waits */
    bool confirming;    /* direct import: confirm answers once the server has seen the last
                           damage subtract */
    xcb_get_input_focus_cookie_t confirm;

    xrd_cap_settle settle;
    unsigned long serial;

    /* The pointer. Nothing here waits for the server: a request is sent, and
     * its reply taken in a later loop, once it is there. */
    uint8_t cursor_event;   /* 0: no XFixes, so no pointer in the picture */
    xcb_window_t parent;    /* of the captured window */
    bool place_asked;
    xcb_query_pointer_cookie_t place_parent, place_win; /* asked in this order */
    bool over;              /* the captured window is the one under the pointer */
    int px, py;             /* where on it */
    bool image_stale, image_asked;
    xcb_xfixes_get_cursor_image_cookie_t image;
    bool visible;           /* the image has something to see */
    int hot_x, hot_y;
    bool redraw;            /* the image changed since the last draw */
    xrd_cap_spot drawn;     /* in the picture now */

    /* the shortcuts (Ctrl+Super+key, grabbed on the root window) */
    uint8_t key_of[256];    /* by key code: 1 + its place in xrd_cap_shortcuts; 0: none */
    bool keymap_dirty;      /* the keyboard layout may have changed */
    bool no_key[XRD_CAP_SHORTCUTS], taken[XRD_CAP_SHORTCUTS]; /* said already */
    uint8_t rel_key;        /* the last release, to know a repeat */
    uint32_t rel_time;
    struct {
        int32_t key;
        bool repeat;
    } keys[KEYS_MAX];
    size_t keys_at, keys_n;

    xcb_window_t clock;     /* server_time's own window, while it asks */
    xcb_timestamp_t time;

    char err[256];
};

/* ---- asking the server ---------------------------------------------------------- */

static bool ok_void(xcb_connection_t *x, xcb_void_cookie_t ck)
{
    xcb_generic_error_t *e = xcb_request_check(x, ck);
    bool ok = !e && !xcb_connection_has_error(x);
    free(e);
    return ok;
}

static bool intern_atoms(xrd_capture *c)
{
    xcb_intern_atom_cookie_t ck[A_COUNT];
    for (int i = 0; i < A_COUNT; i++)
        ck[i] = xcb_intern_atom(c->x, 0, (uint16_t)strlen(atom_names[i]), atom_names[i]);
    bool ok = true;
    for (int i = 0; i < A_COUNT; i++) {
        xcb_intern_atom_reply_t *r = xcb_intern_atom_reply(c->x, ck[i], NULL);
        c->atom[i] = r ? r->atom : XCB_ATOM_NONE;
        ok = ok && r;
        free(r);
    }
    return ok;
}

static xcb_get_property_cookie_t ask_prop(xrd_capture *c, xcb_window_t w, xcb_atom_t a,
                                          uint32_t longs)
{
    return xcb_get_property(c->x, 0, w, a, XCB_GET_PROPERTY_TYPE_ANY, 0, longs);
}

/* A text property as a string: n < size bytes, always ended with a 0. */
static size_t prop_text(const xcb_get_property_reply_t *r, char *buf, size_t size)
{
    size_t n = 0;
    if (r && r->format == 8) {
        n = (size_t)xcb_get_property_value_length(r);
        if (n > size - 1)
            n = size - 1;
        memcpy(buf, xcb_get_property_value(r), n);
    }
    buf[n] = '\0';
    return n;
}

/* The title: _NET_WM_NAME (UTF-8), else WM_NAME, whose STRING type is Latin-1. */
static void read_title(const xcb_get_property_reply_t *net, const xcb_get_property_reply_t *old,
                       char out[256])
{
    char raw[256];
    if (prop_text(net, out, 256) == 0 && prop_text(old, raw, sizeof raw) > 0) {
        size_t n = 0;
        for (const unsigned char *s = (unsigned char *)raw; *s && n + 2 < 256; s++) {
            if (*s >= 0x80 && old->type == XCB_ATOM_STRING) {
                out[n++] = (char)(0xc0 | *s >> 6);
                out[n++] = (char)(0x80 | (*s & 0x3f));
            } else {
                out[n++] = (char)*s;
            }
        }
        out[n] = '\0';
    }
    xrd_cap_title_clean(out);
}

/* WM_CLASS is two strings, each ended with a 0: "instance.class". */
static void read_class(const xcb_get_property_reply_t *r, char out[128])
{
    size_t n = prop_text(r, out, 128);
    while (n > 0 && out[n - 1] == '\0')
        n--;
    for (size_t i = 0; i < n; i++)
        if (out[i] == '\0')
            out[i] = '.';
}

static uint32_t prop_u32(const xcb_get_property_reply_t *r)
{
    if (!r || r->format != 32 || xcb_get_property_value_length(r) < 4)
        return 0;
    uint32_t v;
    memcpy(&v, xcb_get_property_value(r), sizeof v);
    return v;
}

/* What the windows are, asked in one go. A window that has gone meanwhile has
 * exists false. */
static bool read_windows(xrd_capture *c, const uint32_t *ids, size_t n, win_info *out)
{
    typedef struct {
        xcb_get_window_attributes_cookie_t attr;
        xcb_get_geometry_cookie_t geom;
        xcb_get_property_cookie_t name, old_name, cls, pid, type, transient;
    } asked;
    memset(out, 0, n * sizeof *out);
    asked *q = malloc((n ? n : 1) * sizeof *q);
    if (!q)
        return false;
    for (size_t i = 0; i < n; i++) {
        q[i].attr = xcb_get_window_attributes(c->x, ids[i]);
        q[i].geom = xcb_get_geometry(c->x, ids[i]);
        q[i].name = ask_prop(c, ids[i], c->atom[A_NET_NAME], 64);
        q[i].old_name = ask_prop(c, ids[i], XCB_ATOM_WM_NAME, 64);
        q[i].cls = ask_prop(c, ids[i], XCB_ATOM_WM_CLASS, 64);
        q[i].pid = ask_prop(c, ids[i], c->atom[A_PID], 1);
        q[i].type = ask_prop(c, ids[i], c->atom[A_TYPE], 16);
        q[i].transient = ask_prop(c, ids[i], XCB_ATOM_WM_TRANSIENT_FOR, 1);
    }
    for (size_t i = 0; i < n; i++) {
        win_info *o = &out[i];
        xcb_get_window_attributes_reply_t *a = xcb_get_window_attributes_reply(c->x, q[i].attr, NULL);
        xcb_get_geometry_reply_t *g = xcb_get_geometry_reply(c->x, q[i].geom, NULL);
        xcb_get_property_reply_t *name = xcb_get_property_reply(c->x, q[i].name, NULL);
        xcb_get_property_reply_t *old = xcb_get_property_reply(c->x, q[i].old_name, NULL);
        xcb_get_property_reply_t *cls = xcb_get_property_reply(c->x, q[i].cls, NULL);
        xcb_get_property_reply_t *pid = xcb_get_property_reply(c->x, q[i].pid, NULL);
        xcb_get_property_reply_t *type = xcb_get_property_reply(c->x, q[i].type, NULL);
        xcb_get_property_reply_t *tr = xcb_get_property_reply(c->x, q[i].transient, NULL);
        o->w.id = ids[i];
        o->exists = a && g;
        if (o->exists) {
            o->w.w = g->width;
            o->w.h = g->height;
            o->border = g->border_width;
            o->input_only = a->_class == XCB_WINDOW_CLASS_INPUT_ONLY;
            o->w.visible = a->map_state == XCB_MAP_STATE_VIEWABLE;
            o->w.pid = prop_u32(pid);
            read_title(name, old, o->w.title);
            read_class(cls, o->w.wm_class);
            /* the first type known decides; none: normal, or a dialog when it
             * belongs to another window */
            bool normal = prop_u32(tr) == 0;
            const xcb_atom_t *t = type && type->format == 32 ? xcb_get_property_value(type) : NULL;
            int tn = t ? xcb_get_property_value_length(type) / 4 : 0;
            for (int k = 0; k < tn; k++) {
                int at = A_TYPE_NORMAL;
                while (at <= A_TYPE_OTHER_LAST && c->atom[at] != t[k])
                    at++;
                if (at > A_TYPE_OTHER_LAST)
                    continue;
                normal = at == A_TYPE_NORMAL;
                o->refused = at == A_TYPE_DESKTOP || at == A_TYPE_DOCK;
                break;
            }
            if (o->w.id == c->root || (o->w.pid != 0 && o->w.pid == (uint32_t)getpid()))
                o->refused = true;
            o->w.normal = normal && !o->refused && !o->input_only && !a->override_redirect;
        }
        free(a);
        free(g);
        free(name);
        free(old);
        free(cls);
        free(pid);
        free(type);
        free(tr);
    }
    free(q);
    return true;
}

/* ---- the windows that are open -------------------------------------------------- */

static uint32_t *copy_ids(const void *ids, size_t n, size_t *out_n)
{
    if (n > MAX_WINDOWS)
        n = MAX_WINDOWS;
    uint32_t *v = malloc((n ? n : 1) * sizeof *v);
    if (v && n)
        memcpy(v, ids, n * sizeof *v);
    *out_n = v ? n : 0;
    return v;
}

static uint32_t *children(xrd_capture *c, xcb_window_t w, size_t *n)
{
    xcb_query_tree_reply_t *t = xcb_query_tree_reply(c->x, xcb_query_tree(c->x, w), NULL);
    uint32_t *v = copy_ids(t ? xcb_query_tree_children(t) : NULL,
                           t ? (size_t)xcb_query_tree_children_length(t) : 0, n);
    free(t);
    return v;
}

/* The windows the window manager lists, or without one the root's mapped
 * children that have a name. NULL without memory. */
static uint32_t *list_windows(xrd_capture *c, size_t *n)
{
    xcb_get_property_reply_t *r = xcb_get_property_reply(
        c->x, ask_prop(c, c->root, c->atom[A_CLIENT_LIST], MAX_WINDOWS), NULL);
    c->have_wm = r && r->type == XCB_ATOM_WINDOW && r->format == 32;
    if (c->have_wm) {
        uint32_t *v = copy_ids(xcb_get_property_value(r),
                               (size_t)xcb_get_property_value_length(r) / 4, n);
        free(r);
        return v;
    }
    free(r);
    uint32_t *v = children(c, c->root, n);
    win_info *info = malloc((*n ? *n : 1) * sizeof *info);
    if (!v || !info || !read_windows(c, v, *n, info)) {
        free(v);
        free(info);
        *n = 0;
        return NULL;
    }
    size_t kept = 0;
    for (size_t i = 0; i < *n; i++)
        if (info[i].exists && info[i].w.visible && info[i].w.title[0])
            v[kept++] = v[i];
    free(info);
    *n = kept;
    return v;
}

/* Brings c->seen up to date. A window that was not there before opened now;
 * one that has left the list is forgotten, because X gives ids out again. */
static void scan(xrd_capture *c, uint64_t opened_ns)
{
    c->list_dirty = false;
    c->scan_ns = xrd_now_ns();
    size_t n;
    uint32_t *ids = list_windows(c, &n);
    seen_win *now = malloc((n ? n : 1) * sizeof *now);
    if (ids && now) {
        for (size_t i = 0; i < n; i++) {
            now[i] = (seen_win){.id = ids[i], .opened_ns = opened_ns};
            for (size_t k = 0; k < c->seen_n; k++)
                if (c->seen[k].id == ids[i])
                    now[i].opened_ns = c->seen[k].opened_ns;
        }
        free(c->seen);
        c->seen = now;
        c->seen_n = n;
        now = NULL;
    }
    free(now);
    free(ids);
}

static void forget(xrd_capture *c, uint32_t id)
{
    for (size_t i = 0; i < c->seen_n; i++)
        if (c->seen[i].id == id)
            c->seen[i--] = c->seen[--c->seen_n];
}

/* What the seen windows are, or with only_new those that opened since the
 * start; *n of them. NULL without memory. */
static win_info *read_seen(xrd_capture *c, bool only_new, size_t *n)
{
    seen_win *pick = malloc((c->seen_n ? c->seen_n : 1) * sizeof *pick);
    uint32_t *ids = malloc((c->seen_n ? c->seen_n : 1) * sizeof *ids);
    win_info *info = malloc((c->seen_n ? c->seen_n : 1) * sizeof *info);
    *n = 0;
    bool ok = pick && ids && info;
    for (size_t i = 0; ok && i < c->seen_n; i++) {
        if (only_new && c->seen[i].opened_ns == 0)
            continue;
        pick[*n] = c->seen[i];
        ids[(*n)++] = c->seen[i].id;
    }
    ok = ok && read_windows(c, ids, *n, info);
    for (size_t i = 0; ok && i < *n; i++)
        info[i].w.opened_ns = pick[i].opened_ns;
    free(pick);
    free(ids);
    if (!ok) {
        free(info);
        return NULL;
    }
    return info;
}

/* ---- choosing ------------------------------------------------------------------- */

typedef struct {
    char *buf;
    size_t len, at;
    bool full;
} text;

XRD_PRINTF(2, 3)
static void put(text *t, const char *fmt, ...) /* all of it, or nothing and full */
{
    if (t->full || t->at >= t->len)
        return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(t->buf + t->at, t->len - t->at, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= t->len - t->at) {
        t->buf[t->at] = '\0';
        t->full = true;
        return;
    }
    t->at += (size_t)n;
}

/* The one window whose title contains want. */
static bool choose_title(xrd_capture *c, const char *want, win_info *out, char *err, size_t errlen)
{
    size_t n;
    win_info *info = read_seen(c, false, &n);
    if (!info) {
        snprintf(err, errlen, "out of memory");
        return false;
    }
    size_t open = 0, matches = 0;
    for (size_t i = 0; i < n; i++) {
        if (!info[i].exists || info[i].refused || info[i].input_only)
            continue;
        info[open++] = info[i];
        if (xrd_cap_title_matches(info[i].w.title, want)) {
            *out = info[i];
            matches++;
        }
    }
    if (matches != 1) {
        char shown[256];
        snprintf(shown, sizeof shown, "%s", want);
        xrd_cap_title_clean(shown);
        text t = {.buf = err, .len = errlen};
        if (matches == 0)
            put(&t, "--capture: no window has \"%s\" in its title%s", shown,
                open ? "; these are open:" : ", and no other is open");
        else
            put(&t, "--capture: %zu windows have \"%s\" in their titles; give one of these ids:",
                matches, shown);
        for (size_t i = 0; i < open; i++)
            if (matches == 0 || xrd_cap_title_matches(info[i].w.title, want))
                put(&t, "\n  0x%x \"%s\"", (unsigned)info[i].w.id, info[i].w.title);
    }
    free(info);
    return matches == 1;
}

/* The application's window under a top-level one, which with a window manager
 * is its frame: the nearest that carries WM_STATE, else top itself. */
static xcb_window_t client_of(xrd_capture *c, xcb_window_t top)
{
    size_t n = 1;
    uint32_t *level = copy_ids(&top, 1, &n);
    xcb_window_t found = XCB_NONE;
    for (int depth = 0; depth < 5 && level && n > 0 && !found; depth++) {
        size_t next_n = 0;
        uint32_t *next = NULL;
        for (size_t i = 0; i < n && !found; i++) {
            xcb_get_property_reply_t *r =
                xcb_get_property_reply(c->x, ask_prop(c, level[i], c->atom[A_WM_STATE], 1), NULL);
            if (r && r->type != XCB_ATOM_NONE)
                found = level[i];
            free(r);
        }
        for (size_t i = 0; i < n && !found && next_n < MAX_WINDOWS; i++) {
            size_t kn;
            uint32_t *kids = children(c, level[i], &kn);
            uint32_t *more = kids ? realloc(next, (next_n + kn + 1) * sizeof *next) : NULL;
            if (more) {
                next = more;
                memcpy(next + next_n, kids, kn * sizeof *kids);
                next_n += kn;
            }
            free(kids);
        }
        free(level);
        level = next;
        n = next_n;
    }
    free(level);
    return found ? found : top;
}

/* What every key gives: free it. NULL when the server did not say. */
static xcb_get_keyboard_mapping_reply_t *read_keymap(xrd_capture *c)
{
    const xcb_setup_t *s = xcb_get_setup(c->x);
    return xcb_get_keyboard_mapping_reply(
        c->x,
        xcb_get_keyboard_mapping(c->x, s->min_keycode,
                                 (uint8_t)(s->max_keycode - s->min_keycode + 1)),
        NULL);
}

/* The symbol in a column of a key: 0 is the key alone, 2 the same in the
 * keyboard's second layout. 0 when it has none. */
static xcb_keysym_t key_symbol(const xrd_capture *c, const xcb_get_keyboard_mapping_reply_t *m,
                               int code, int column)
{
    int i = (code - xcb_get_setup(c->x)->min_keycode) * m->keysyms_per_keycode + column;
    int n = xcb_get_keyboard_mapping_keysyms_length(m);
    if (column >= m->keysyms_per_keycode || i < 0 || i >= n)
        return 0;
    return xcb_get_keyboard_mapping_keysyms(m)[i];
}

/* The key codes that give Escape, at most max. */
static int escape_codes(xrd_capture *c, xcb_keycode_t *out, int max)
{
    xcb_get_keyboard_mapping_reply_t *m = read_keymap(c);
    int n = 0;
    for (int code = 0; m && code < 256 && n < max; code++)
        if (key_symbol(c, m, code, 0) == 0xff1b)
            out[n++] = (xcb_keycode_t)code;
    free(m);
    return n;
}

static xcb_cursor_t crosshair(xrd_capture *c)
{
    xcb_font_t font = xcb_generate_id(c->x);
    if (!ok_void(c->x, xcb_open_font_checked(c->x, font, 6, "cursor")))
        return XCB_NONE;
    xcb_cursor_t cur = xcb_generate_id(c->x);
    if (!ok_void(c->x, xcb_create_glyph_cursor_checked(c->x, cur, font, font, 34, 35, 0, 0, 0,
                                                       0xffff, 0xffff, 0xffff)))
        cur = XCB_NONE;
    xcb_close_font(c->x, font);
    return cur;
}

static bool grab_pointer(xrd_capture *c, xcb_cursor_t cur)
{
    uint64_t t0 = xrd_now_ns();
    for (;;) {
        xcb_grab_pointer_reply_t *r = xcb_grab_pointer_reply(
            c->x,
            xcb_grab_pointer(c->x, 0, c->root,
                             XCB_EVENT_MASK_BUTTON_PRESS | XCB_EVENT_MASK_BUTTON_RELEASE,
                             XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC, XCB_NONE, cur,
                             XCB_CURRENT_TIME),
            NULL);
        bool ok = r && r->status == XCB_GRAB_STATUS_SUCCESS;
        free(r);
        if (ok || xcb_connection_has_error(c->x) || xrd_now_ns() - t0 > GRAB_TRY_NS)
            return ok;
        xrd_sleep_ns(50000000ull); /* a menu or a shortcut may hold it for a moment */
    }
}

/* Waits for a click. The keyboard is not grabbed, only Escape, so that Ctrl+C
 * in the terminal still works. Whatever the way out, both grabs are given
 * back; when xrdome dies here the X server does that. */
static bool choose_click(xrd_capture *c, xcb_window_t *out, char *err, size_t errlen)
{
    xcb_cursor_t cur = crosshair(c);
    if (!grab_pointer(c, cur)) {
        snprintf(err, errlen, "--capture pick: another program holds the pointer");
        return false;
    }
    xcb_keycode_t esc[4];
    int esc_n = escape_codes(c, esc, 4);
    for (int i = 0; i < esc_n; i++)
        xcb_grab_key(c->x, 0, c->root, XCB_MOD_MASK_ANY, esc[i], XCB_GRAB_MODE_ASYNC,
                     XCB_GRAB_MODE_ASYNC);
    fprintf(stderr, "capture: click the window to show (right button or Escape cancels)\n");
    xcb_flush(c->x);

    xcb_window_t top = XCB_NONE;
    bool pressed = false, chosen = false, cancelled = false;
    while (!chosen && !cancelled) {
        xcb_generic_event_t *ev = xcb_wait_for_event(c->x);
        if (!ev)
            break; /* the connection is lost */
        const xcb_button_press_event_t *b = (const xcb_button_press_event_t *)ev;
        switch (ev->response_type) { /* events sent by programs have bit 7 set */
        case XCB_BUTTON_PRESS:
            if (b->detail == XCB_BUTTON_INDEX_1 && !pressed) {
                pressed = true;
                top = b->child;
            } else if (b->detail == XCB_BUTTON_INDEX_3) {
                cancelled = true;
            }
            break;
        case XCB_BUTTON_RELEASE: /* waited for, so that the window does not get it */
            chosen = pressed && b->detail == XCB_BUTTON_INDEX_1;
            break;
        case XCB_KEY_PRESS:
            cancelled = true;
            break;
        case XCB_PROPERTY_NOTIFY:
        case XCB_CREATE_NOTIFY:
        case XCB_DESTROY_NOTIFY:
        case XCB_MAP_NOTIFY:
        case XCB_UNMAP_NOTIFY:
            c->list_dirty = true;
            break;
        default:
            break;
        }
        free(ev);
    }
    for (int i = 0; i < esc_n; i++)
        xcb_ungrab_key(c->x, esc[i], c->root, XCB_MOD_MASK_ANY);
    xcb_ungrab_keyboard(c->x, XCB_CURRENT_TIME); /* a held Escape still has its grab */
    xcb_ungrab_pointer(c->x, XCB_CURRENT_TIME);
    if (cur)
        xcb_free_cursor(c->x, cur);
    xcb_flush(c->x);
    if (!chosen) {
        snprintf(err, errlen, cancelled ? "--capture pick: cancelled"
                                        : "--capture pick: lost the connection to the X server");
        return false;
    }
    *out = top ? client_of(c, top) : c->root;
    return true;
}

static bool choose(xrd_capture *c, const xrd_cap_spec *spec, win_info *out, char *err,
                   size_t errlen)
{
    if (spec->kind == XRD_CAP_TITLE)
        return choose_title(c, spec->title, out, err, errlen);
    xcb_window_t id = spec->id;
    if (spec->kind == XRD_CAP_PICK && !choose_click(c, &id, err, errlen))
        return false;
    if (!read_windows(c, &id, 1, out)) {
        snprintf(err, errlen, "out of memory");
        return false;
    }
    if (!out->exists)
        snprintf(err, errlen, "--capture: there is no window 0x%x", (unsigned)id);
    else if (out->refused)
        snprintf(err, errlen, "--capture: 0x%x is the desktop, a panel, or xrdome itself; choose an "
                              "application's window", (unsigned)id);
    else if (out->input_only)
        snprintf(err, errlen, "--capture: window 0x%x has no picture", (unsigned)id);
    else
        return true;
    return false;
}

/* ---- the pointer ---------------------------------------------------------------- */

/* What is known or asked about the pointer's place no longer holds: the window
 * is hidden, or gone. */
static void pointer_forget(xrd_capture *c)
{
    if (c->place_asked) {
        xcb_discard_reply(c->x, c->place_parent.sequence);
        xcb_discard_reply(c->x, c->place_win.sequence);
    }
    c->place_asked = false;
    c->over = false;
}

/* The reply to a request once it is there: false while it is not. NULL in
 * *reply when the server answered with an error. */
static bool answered(xrd_capture *c, unsigned sequence, void **reply)
{
    xcb_generic_error_t *e = NULL;
    *reply = NULL;
    if (!xcb_poll_for_reply(c->x, sequence, reply, &e))
        return false;
    free(e);
    return true;
}

/* r: NULL when no pointer is shown at all, which the server calls an error. */
static void take_image(xrd_capture *c, const xcb_xfixes_get_cursor_image_reply_t *r)
{
    size_t n = r ? (size_t)r->width * r->height : 0;
    const uint32_t *px = r ? xcb_xfixes_get_cursor_image_cursor_image(r) : NULL;
    /* Programs hide the pointer with an empty image. */
    bool visible = false;
    for (size_t i = 0; i < n && n <= r->length && !visible; i++)
        visible = px[i] >> 24 != 0;
    c->redraw = c->redraw || visible || c->visible;
    c->visible = visible && xrd_cap_gl_set_cursor(c->gl, px, r->width, r->height);
    c->hot_x = visible ? r->xhot : 0;
    c->hot_y = visible ? r->yhot : 0;
}

/* Once per loop: takes the answers that have arrived, and asks again. So the
 * pointer in the picture is about one frame behind, and no loop waits. */
static void pointer_step(xrd_capture *c)
{
    if (!c->cursor_event)
        return;
    void *reply;
    if (c->image_asked && answered(c, c->image.sequence, &reply)) {
        c->image_asked = false;
        take_image(c, reply);
        free(reply);
    }
    if (c->image_stale && !c->image_asked) {
        c->image = xcb_xfixes_get_cursor_image(c->x);
        c->image_asked = true;
        c->image_stale = false;
    }
    if (c->place_asked && answered(c, c->place_win.sequence, &reply)) {
        /* Asked before the other one, so this answer is here too. The parent's
         * child under the pointer is the captured window only when no other
         * window covers it there. */
        xcb_query_pointer_reply_t *p = xcb_query_pointer_reply(c->x, c->place_parent, NULL);
        const xcb_query_pointer_reply_t *w = reply;
        c->place_asked = false;
        c->over = p && w && w->same_screen && p->child == c->win.id;
        c->px = w ? w->win_x : 0;
        c->py = w ? w->win_y : 0;
        free(p);
        free(reply);
    }
    if (!c->place_asked && c->state == XRD_CAP_LIVE) {
        c->place_parent = xcb_query_pointer(c->x, c->parent);
        c->place_win = xcb_query_pointer(c->x, c->win.id);
        c->place_asked = true;
    }
}

/* Where the pointer's image belongs in the picture now. */
static xrd_cap_spot pointer_spot(const xrd_capture *c)
{
    /* the window's X border is not in the picture */
    if (!c->over || !c->visible || c->px < 0 || c->py < 0 || c->px >= c->win.w ||
        c->py >= c->win.h)
        return (xrd_cap_spot){.shown = false};
    return (xrd_cap_spot){.shown = true, .x = c->px - c->hot_x, .y = c->py - c->hot_y};
}

/* The picture shows the pointer in another place or shape than at. */
static bool pointer_moved(const xrd_capture *c, xrd_cap_spot at)
{
    return at.shown != c->drawn.shown ||
           (at.shown && (c->redraw || at.x != c->drawn.x || at.y != c->drawn.y));
}

/* ---- the shortcuts -------------------------------------------------------------- */

/* A grab matches the modifiers exactly, so Caps Lock and Num Lock (Mod2) each
 * need their own. */
static const uint16_t grab_mods[] = {
    XCB_MOD_MASK_CONTROL | XCB_MOD_MASK_4,
    XCB_MOD_MASK_CONTROL | XCB_MOD_MASK_4 | XCB_MOD_MASK_LOCK,
    XCB_MOD_MASK_CONTROL | XCB_MOD_MASK_4 | XCB_MOD_MASK_2,
    XCB_MOD_MASK_CONTROL | XCB_MOD_MASK_4 | XCB_MOD_MASK_LOCK | XCB_MOD_MASK_2,
};
#define GRAB_MODS (sizeof grab_mods / sizeof grab_mods[0])

static void ungrab_key(xrd_capture *c, int code)
{
    for (size_t k = 0; k < GRAB_MODS; k++)
        xcb_ungrab_key(c->x, (xcb_keycode_t)code, c->root, grab_mods[k]);
}

/* Which key each shortcut is on: those that give it alone, else those that do
 * in the keyboard's second layout ("ru,us"). Not those that need Shift or
 * AltGr for it, because that would be another combination. */
static void find_keys(const xrd_capture *c, const xcb_get_keyboard_mapping_reply_t *m,
                      uint8_t key_of[256], bool found[XRD_CAP_SHORTCUTS])
{
    memset(key_of, 0, 256);
    memset(found, 0, XRD_CAP_SHORTCUTS * sizeof *found);
    for (int column = 0; column <= 2; column += 2) {
        bool before[XRD_CAP_SHORTCUTS];
        memcpy(before, found, sizeof before);
        for (int code = 0; code < 256; code++) {
            xcb_keysym_t sym = key_symbol(c, m, code, column);
            for (size_t i = 0; i < XRD_CAP_SHORTCUTS && sym; i++) {
                if (sym != xrd_cap_shortcuts[i].keysym || before[i] || key_of[code])
                    continue;
                key_of[code] = (uint8_t)(i + 1);
                found[i] = true;
            }
        }
    }
}

/* Grabs the shortcuts' keys, at the start and when the keyboard layout has
 * changed. This waits for the server, twice at most, and only then. One that
 * another program holds is left to it whole. The server gives every grab back
 * when the connection ends, however that happens. */
static void grab_shortcuts(xrd_capture *c)
{
    c->keymap_dirty = false;
    xcb_get_keyboard_mapping_reply_t *m = read_keymap(c);
    if (!m)
        return;
    uint8_t key_of[256];
    bool found[XRD_CAP_SHORTCUTS], taken[XRD_CAP_SHORTCUTS] = {false};
    find_keys(c, m, key_of, found);
    free(m);
    if (memcmp(key_of, c->key_of, sizeof key_of) == 0)
        return; /* another part of the keyboard changed */
    for (int code = 0; code < 256; code++)
        if (c->key_of[code])
            ungrab_key(c, code);
    memcpy(c->key_of, key_of, sizeof key_of);

    xcb_void_cookie_t ck[256][GRAB_MODS];
    for (int code = 0; code < 256; code++)
        for (size_t k = 0; key_of[code] && k < GRAB_MODS; k++)
            ck[code][k] = xcb_grab_key_checked(c->x, 0, c->root, grab_mods[k],
                                               (xcb_keycode_t)code, XCB_GRAB_MODE_ASYNC,
                                               XCB_GRAB_MODE_ASYNC);
    for (int code = 0; code < 256; code++)
        for (size_t k = 0; key_of[code] && k < GRAB_MODS; k++)
            if (!ok_void(c->x, ck[code][k]))
                taken[key_of[code] - 1] = true;
    if (xcb_connection_has_error(c->x))
        return; /* src_update says so */
    for (int code = 0; code < 256; code++)
        if (key_of[code] && taken[key_of[code] - 1])
            ungrab_key(c, code);
    for (size_t i = 0; i < XRD_CAP_SHORTCUTS; i++) {
        if (taken[i] && !c->taken[i])
            fprintf(stderr, "xrdome: note: capture: %s is taken by another program\n",
                    xrd_cap_shortcuts[i].label);
        if (!found[i] && !c->no_key[i])
            fprintf(stderr, "xrdome: note: capture: %s is not on this keyboard layout\n",
                    xrd_cap_shortcuts[i].label);
        c->taken[i] = taken[i];
        c->no_key[i] = !found[i];
    }
}

/* ---- the captured window -------------------------------------------------------- */

/* Starts to watch w, which becomes the captured window. False, with nothing
 * changed but requests that failed, when it has gone or cannot be captured. */
static bool watch(xrd_capture *c, const xrd_cap_win *w)
{
    /* Events first: what changes from here on is noticed, and what is read
     * after them cannot be older. */
    uint32_t mask = XCB_EVENT_MASK_STRUCTURE_NOTIFY | XCB_EVENT_MASK_VISIBILITY_CHANGE;
    xcb_damage_damage_t damage = xcb_generate_id(c->x);
    xcb_void_cookie_t ev =
        xcb_change_window_attributes_checked(c->x, w->id, XCB_CW_EVENT_MASK, &mask);
    xcb_void_cookie_t red =
        xcb_composite_redirect_window_checked(c->x, w->id, XCB_COMPOSITE_REDIRECT_AUTOMATIC);
    xcb_void_cookie_t dmg =
        xcb_damage_create_checked(c->x, damage, w->id, XCB_DAMAGE_REPORT_LEVEL_NON_EMPTY);
    xcb_get_window_attributes_cookie_t ac = xcb_get_window_attributes(c->x, w->id);
    xcb_get_geometry_cookie_t gc = xcb_get_geometry(c->x, w->id);
    xcb_query_tree_cookie_t tc = xcb_query_tree(c->x, w->id);
    bool ev_ok = ok_void(c->x, ev), red_ok = ok_void(c->x, red), dmg_ok = ok_void(c->x, dmg);
    xcb_get_window_attributes_reply_t *a = xcb_get_window_attributes_reply(c->x, ac, NULL);
    xcb_get_geometry_reply_t *g = xcb_get_geometry_reply(c->x, gc, NULL);
    xcb_query_tree_reply_t *t = xcb_query_tree_reply(c->x, tc, NULL);
    bool ok = ev_ok && red_ok && dmg_ok && a && g && t;
    if (ok) {
        c->win = *w;
        c->win.w = g->width;
        c->win.h = g->height;
        c->border = g->border_width;
        c->mapped = a->map_state == XCB_MAP_STATE_VIEWABLE;
        c->damage = damage;
        c->damaged = false;
        c->parent = t->parent;
    } else {
        uint32_t none = 0;
        if (dmg_ok)
            xcb_damage_destroy(c->x, damage);
        if (red_ok)
            xcb_composite_unredirect_window(c->x, w->id, XCB_COMPOSITE_REDIRECT_AUTOMATIC);
        if (ev_ok)
            xcb_change_window_attributes(c->x, w->id, XCB_CW_EVENT_MASK, &none);
    }
    free(a);
    free(g);
    free(t);
    return ok;
}

static void detach(xrd_capture *c)
{
    if (c->gl)
        xrd_cap_gl_detach(c->gl);
    c->attached = c->need_attach = false;
    c->wait_ns = 0;
    pointer_forget(c);
}

/* The window has another pixmap: it is attached before the next copy. What was
 * drawn into the old one no longer counts; its damage is cleared, so that the
 * first drawing into the new one is reported. */
static void new_pixmap(xrd_capture *c, uint64_t now)
{
    c->need_attach = true;
    c->retry_ns = 0;
    if (!c->wait_ns)
        c->wait_ns = now;
    if (c->damaged)
        xcb_damage_subtract(c->x, c->damage, XCB_NONE, XCB_NONE);
    c->damaged = false;
}

/* After the window's size or mapping changed. */
static void update_state(xrd_capture *c, bool pixmap_changed, uint64_t now)
{
    bool visible = c->mapped && c->win.w >= MIN_SIZE && c->win.h >= MIN_SIZE;
    xrd_cap_state was = c->state;
    c->state = xrd_cap_next(was, visible ? XRD_CAP_EV_SHOWN : XRD_CAP_EV_HIDDEN, c->gone_ns, now);
    if (c->state == XRD_CAP_LIVE && (was != XRD_CAP_LIVE || pixmap_changed))
        new_pixmap(c, now);
    else if (c->state == XRD_CAP_HIDDEN && was != XRD_CAP_HIDDEN)
        detach(c);
}

static void handle_event(xrd_capture *c, const xcb_generic_event_t *ev, uint64_t now)
{
    /* 0 is an error of a request whose window went away; bit 7 marks an event
     * that a program sent, not the server */
    if (ev->response_type == 0 || (ev->response_type & 0x80))
        return;
    const bool live = c->state == XRD_CAP_LIVE || c->state == XRD_CAP_HIDDEN;
    if (ev->response_type == c->damage_event) {
        const xcb_damage_notify_event_t *d = (const void *)ev;
        if (live && d->damage == c->damage)
            c->damaged = true;
        return;
    }
    if (c->cursor_event && ev->response_type == c->cursor_event) {
        c->image_stale = true;
        return;
    }
    switch (ev->response_type) {
    case XCB_CONFIGURE_NOTIFY: {
        const xcb_configure_notify_event_t *e = (const void *)ev;
        if (!live || e->event != c->win.id || e->window != c->win.id)
            break;
        if (e->width == c->win.w && e->height == c->win.h && e->border_width == c->border)
            break; /* only moved */
        c->win.w = e->width;
        c->win.h = e->height;
        c->border = e->border_width;
        update_state(c, true, now);
        break;
    }
    case XCB_MAP_NOTIFY: {
        const xcb_map_notify_event_t *e = (const void *)ev;
        c->list_dirty = c->list_dirty || (e->event == c->root && !c->have_wm);
        if (live && e->event == c->win.id && e->window == c->win.id) {
            c->mapped = true;
            update_state(c, true, now);
        }
        break;
    }
    case XCB_REPARENT_NOTIFY: { /* a window manager came or went */
        const xcb_reparent_notify_event_t *e = (const void *)ev;
        if (live && e->event == c->win.id && e->window == c->win.id)
            c->parent = e->parent;
        break;
    }
    case XCB_VISIBILITY_NOTIFY: {
        /* Also when only the window manager's frame was mapped again, which
         * gives this window no MapNotify but a new pixmap. */
        const xcb_visibility_notify_event_t *e = (const void *)ev;
        if (live && e->window == c->win.id) {
            c->mapped = true;
            update_state(c, true, now);
        }
        break;
    }
    case XCB_UNMAP_NOTIFY: {
        const xcb_unmap_notify_event_t *e = (const void *)ev;
        c->list_dirty = c->list_dirty || (e->event == c->root && !c->have_wm);
        if (live && e->event == c->win.id && e->window == c->win.id) {
            c->mapped = false;
            update_state(c, true, now);
        }
        break;
    }
    case XCB_DESTROY_NOTIFY: {
        const xcb_destroy_notify_event_t *e = (const void *)ev;
        c->list_dirty = c->list_dirty || (e->event == c->root && !c->have_wm);
        if (live && e->event == c->win.id && e->window == c->win.id) {
            c->state = xrd_cap_next(c->state, XRD_CAP_EV_CLOSED, now, now);
            c->gone_ns = now;
            forget(c, c->win.id); /* a new window may get the same id */
            detach(c);
            c->list_dirty = true;
            c->damaged = false;
            fprintf(stderr, "capture: the window closed; waiting for the application to open "
                            "another\n");
        }
        break;
    }
    case XCB_KEY_PRESS: { /* only of the grabbed keys: no other is ever asked for */
        const xcb_key_press_event_t *e = (const void *)ev;
        if (!c->key_of[e->detail] || c->keys_n == KEYS_MAX)
            break;
        size_t at = (c->keys_at + c->keys_n++) % KEYS_MAX;
        c->keys[at].key = (int32_t)xrd_cap_shortcuts[c->key_of[e->detail] - 1].keysym;
        c->keys[at].repeat = xrd_cap_key_is_repeat(c->rel_key, c->rel_time, e->detail, e->time);
        break;
    }
    case XCB_KEY_RELEASE: {
        const xcb_key_release_event_t *e = (const void *)ev;
        c->rel_key = e->detail;
        c->rel_time = e->time;
        break;
    }
    case XCB_MAPPING_NOTIFY:
        c->keymap_dirty = true;
        break;
    case XCB_PROPERTY_NOTIFY: {
        const xcb_property_notify_event_t *e = (const void *)ev;
        if (e->window == c->root && e->atom == c->atom[A_CLIENT_LIST])
            c->list_dirty = true;
        else if (c->clock && e->window == c->clock)
            c->time = e->time;
        break;
    }
    default:
        break;
    }
}

static void handle_events(xrd_capture *c)
{
    uint64_t now = xrd_now_ns();
    for (xcb_generic_event_t *ev; (ev = xcb_poll_for_event(c->x)); free(ev))
        handle_event(c, ev, now);
}

/* The captured window has closed: takes the one that replaces it, if any. */
static void look_for_replacement(xrd_capture *c, uint64_t now)
{
    size_t n;
    win_info *info = read_seen(c, true, &n); /* the head tracking goes on: ask little */
    xrd_cap_win *w = malloc((n ? n : 1) * sizeof *w);
    int i = -1;
    if (info && w) {
        for (size_t k = 0; k < n; k++) {
            w[k] = info[k].w;
            w[k].visible = w[k].visible && w[k].w >= MIN_SIZE && w[k].h >= MIN_SIZE;
        }
        i = xrd_cap_follow(w, n, &c->win, c->gone_ns);
    }
    if (i >= 0 && watch(c, &w[i])) {
        c->state = xrd_cap_next(c->state, XRD_CAP_EV_FOLLOWED, c->gone_ns, now);
        new_pixmap(c, now);
        update_state(c, false, now); /* it may have been hidden since */
        fprintf(stderr, "capture: the window was replaced; now 0x%x \"%s\" %dx%d\n",
                (unsigned)c->win.id, c->win.title, c->win.w, c->win.h);
    }
    free(w);
    free(info);
}

/* Names the window's pixmap and attaches it. Returns 1, or 0 when the window
 * is not there to be named right now, or -1 with the reason in c->err. */
static int attach(xrd_capture *c)
{
    xcb_pixmap_t id = xcb_generate_id(c->x);
    xcb_void_cookie_t name = xcb_composite_name_window_pixmap_checked(c->x, c->win.id, id);
    xcb_get_geometry_cookie_t gc = xcb_get_geometry(c->x, id);
    bool named = ok_void(c->x, name);
    /* The size is the pixmap's own: the window may already have another. */
    xcb_get_geometry_reply_t *g = xcb_get_geometry_reply(c->x, gc, NULL);
    int rc = 0;
    if (named && g) {
        xrd_cap_pixmap p = {.id = id, .x = c->border, .y = c->border,
                            .w = g->width - 2 * c->border, .h = g->height - 2 * c->border,
                            .depth = g->depth};
        if (p.w >= MIN_SIZE && p.h >= MIN_SIZE) {
            rc = xrd_cap_gl_attach(c->gl, &p, c->err, sizeof c->err) == 0 ? 1 : -1;
            named = false; /* its own now */
        }
    }
    if (named)
        xcb_free_pixmap(c->x, id);
    free(g);
    return rc;
}

/* attach, when it is due. Returns -1 with the reason in c->err, else 0. */
static int attach_if_needed(xrd_capture *c, uint64_t now)
{
    if (!c->need_attach || now < c->retry_ns)
        return 0;
    int rc = attach(c);
    c->attached = rc > 0;
    c->need_attach = rc <= 0;
    c->retry_ns = now + RETRY_NS;
    return rc < 0 ? -1 : 0;
}

/* Draws the window into the picture when it or the pointer changed. Returns 1
 * when the window did, 0 when at most the pointer did, -1 with the reason in
 * c->err. */
static int refresh(xrd_capture *c, uint64_t now)
{
    if (attach_if_needed(c, now) != 0)
        return -1;
    /* The direct import draws what the pixmap holds when the GPU gets there,
     * which may be before the server has seen the subtract below. A change in
     * between is then neither in the picture nor reported. So once the server
     * answers, the picture is drawn once more; nothing waits for that. */
    bool again = false;
    if (c->confirming) {
        void *reply = NULL;
        xcb_generic_error_t *e = NULL;
        if (xcb_poll_for_reply(c->x, c->confirm.sequence, &reply, &e)) {
            free(reply);
            free(e);
            c->confirming = false;
            again = true;
        }
    }
    if (!c->attached || c->need_attach)
        return 0;
    /* A new pixmap is mostly empty until the application has drawn: the old
     * picture stays for a moment. At the start there is none to keep. */
    bool waited = c->wait_ns && now - c->wait_ns >= RESIZE_WAIT_NS;
    bool changed = c->damaged || waited || !c->copied_once;
    const xrd_cap_spot at = pointer_spot(c);
    if (!changed && ((!again && !pointer_moved(c, at)) || c->wait_ns))
        return 0;
    c->drawn = at;
    c->redraw = false;
    if (!changed && !again) {
        xrd_cap_gl_redraw(c->gl, at);
        return 0;
    }
    if (changed) {
        /* before the copy, so that a change during it is reported again */
        xcb_damage_subtract(c->x, c->damage, XCB_NONE, XCB_NONE);
        if (xrd_cap_gl_direct(c->gl)) {
            if (c->confirming)
                xcb_discard_reply(c->x, c->confirm.sequence);
            c->confirm = xcb_get_input_focus(c->x);
            c->confirming = true;
        }
        xcb_flush(c->x);
        c->damaged = false;
        c->wait_ns = 0;
    }
    int rc = xrd_cap_gl_copy(c->gl, at, c->err, sizeof c->err);
    if (rc > 0) {
        c->copied_once = true;
    } else if (rc == 0) {
        new_pixmap(c, now);
        c->retry_ns = now + RETRY_NS;
    }
    return rc;
}

/* ---- the source ----------------------------------------------------------------- */

static int src_update(void *self)
{
    xrd_capture *c = self;
    handle_events(c);
    if (xcb_connection_has_error(c->x)) {
        snprintf(c->err, sizeof c->err, "capture: lost the connection to the X server");
        return -1;
    }
    if (c->keymap_dirty)
        grab_shortcuts(c);
    uint64_t now = xrd_now_ns();
    if (c->list_dirty || (c->state == XRD_CAP_GONE && now - c->scan_ns >= SCAN_NS)) {
        scan(c, now);
        if (c->state == XRD_CAP_GONE)
            look_for_replacement(c, now);
    }
    c->state = xrd_cap_next(c->state, XRD_CAP_EV_TICK, c->gone_ns, now);
    pointer_step(c);
    int drawn = c->state == XRD_CAP_LIVE ? refresh(c, now) : 0;
    if (drawn < 0)
        return -1;
    if (xrd_cap_settle_step(&c->settle, drawn > 0, now))
        c->serial++;
    xcb_flush(c->x);
    return 0;
}

static bool src_finished(const void *self)
{
    return ((const xrd_capture *)self)->state == XRD_CAP_DONE;
}

static void src_after_swap(void *self)
{
    (void)self;
}

static unsigned src_texture(const void *self)
{
    return xrd_cap_gl_texture(((const xrd_capture *)self)->gl);
}

static void src_size(const void *self, int *w, int *h)
{
    xrd_cap_gl_size(((const xrd_capture *)self)->gl, w, h);
}

static int src_texture_bits(const void *self)
{
    return src_texture(self) ? 8 : 0;
}

static unsigned long src_frame_serial(const void *self)
{
    return ((const xrd_capture *)self)->serial;
}

static bool src_shown(const void *self)
{
    return src_texture(self) != 0;
}

static void src_set_mipmaps(void *self, bool want)
{
    xrd_cap_gl_set_mipmaps(((xrd_capture *)self)->gl, want);
}

static bool src_mipmapped(const void *self)
{
    return xrd_cap_gl_mipmapped(((const xrd_capture *)self)->gl);
}

static const char *src_error(const void *self)
{
    return ((const xrd_capture *)self)->err;
}

xrd_source xrd_capture_source(xrd_capture *c)
{
    static const xrd_source_ops ops = {
        .update = src_update,
        .finished = src_finished,
        .after_swap = src_after_swap,
        .texture = src_texture,
        .texture_size = src_size,
        .texture_bits = src_texture_bits,
        .picture_size = src_size,
        .frame_serial = src_frame_serial,
        .shown = src_shown,
        .set_mipmaps = src_set_mipmaps,
        .mipmapped = src_mipmapped,
        .error = src_error,
    };
    return (xrd_source){.ops = &ops, .self = c};
}

/* ---- opening and closing -------------------------------------------------------- */

static bool have_extensions(xrd_capture *c, char *err, size_t errlen)
{
    const xcb_query_extension_reply_t *comp = xcb_get_extension_data(c->x, &xcb_composite_id);
    const xcb_query_extension_reply_t *dmg = xcb_get_extension_data(c->x, &xcb_damage_id);
    if (!comp || !comp->present || !dmg || !dmg->present) {
        snprintf(err, errlen, "window capture needs the X server's Composite and DAMAGE extensions");
        return false;
    }
    c->damage_event = (uint8_t)(dmg->first_event + XCB_DAMAGE_NOTIFY);
    /* the server refuses other requests of an extension before its version */
    xcb_composite_query_version_reply_t *cv = xcb_composite_query_version_reply(
        c->x, xcb_composite_query_version(c->x, 0, 4), NULL);
    xcb_damage_query_version_reply_t *dv =
        xcb_damage_query_version_reply(c->x, xcb_damage_query_version(c->x, 1, 1), NULL);
    bool ok = cv && dv && (cv->major_version > 0 || cv->minor_version >= 2); /* named pixmaps */
    free(cv);
    free(dv);
    if (!ok)
        snprintf(err, errlen, "window capture needs version 0.2 of the X server's Composite "
                              "extension");
    return ok;
}

/* Asks to be told when the pointer's shape changes. DAMAGE needs XFixes, so a
 * server without it is not expected. */
static void watch_cursor(xrd_capture *c)
{
    const xcb_query_extension_reply_t *fix = xcb_get_extension_data(c->x, &xcb_xfixes_id);
    xcb_xfixes_query_version_reply_t *v =
        fix && fix->present
            ? xcb_xfixes_query_version_reply(c->x, xcb_xfixes_query_version(c->x, 4, 0), NULL)
            : NULL;
    if (v) {
        c->cursor_event = (uint8_t)(fix->first_event + XCB_XFIXES_CURSOR_NOTIFY);
        xcb_xfixes_select_cursor_input(c->x, c->root,
                                       XCB_XFIXES_CURSOR_NOTIFY_MASK_DISPLAY_CURSOR);
        c->image_stale = true;
    } else {
        fprintf(stderr, "xrdome: note: capture: the X server has no XFIXES extension; the pointer "
                        "is not shown\n");
    }
    free(v);
}

xrd_capture *xrd_capture_open(const xrd_cap_spec *spec, char *err, size_t errlen)
{
    xrd_capture *c = calloc(1, sizeof *c);
    if (!c) {
        snprintf(err, errlen, "out of memory");
        return NULL;
    }
    int screen = 0;
    c->x = xcb_connect(NULL, &screen); /* never NULL */
    if (xcb_connection_has_error(c->x)) {
        snprintf(err, errlen, "--capture: cannot connect to the X server (is DISPLAY set?)");
        goto fail;
    }
    xcb_screen_iterator_t it = xcb_setup_roots_iterator(xcb_get_setup(c->x));
    while (screen-- > 0 && it.rem > 1)
        xcb_screen_next(&it);
    c->root = it.data->root;
    if (!have_extensions(c, err, errlen))
        goto fail;
    uint32_t mask = XCB_EVENT_MASK_PROPERTY_CHANGE | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY;
    if (!intern_atoms(c) ||
        !ok_void(c->x, xcb_change_window_attributes_checked(c->x, c->root, XCB_CW_EVENT_MASK,
                                                            &mask))) {
        snprintf(err, errlen, "--capture: the X server refused to say which windows are open");
        goto fail;
    }
    scan(c, 0); /* the windows open now are never followed */
    win_info chosen;
    if (!choose(c, spec, &chosen, err, errlen))
        goto fail;
    if (!watch(c, &chosen.w)) {
        snprintf(err, errlen, "--capture: window 0x%x has closed, or cannot be captured",
                 (unsigned)chosen.w.id);
        goto fail;
    }
    c->state = XRD_CAP_LIVE;
    update_state(c, true, xrd_now_ns());
    return c;
fail:
    xrd_capture_free(c);
    return NULL;
}

int xrd_capture_start(xrd_capture *c, bool force_copy, char *err, size_t errlen)
{
    c->gl = xrd_cap_gl_new(c->x, force_copy, err, errlen);
    if (!c->gl)
        return -1;
    watch_cursor(c);
    grab_shortcuts(c);
    handle_events(c);
    if (c->state == XRD_CAP_LIVE) { /* so that the path is known */
        if (attach_if_needed(c, xrd_now_ns()) != 0) {
            snprintf(err, errlen, "%s", c->err);
            return -1;
        }
        handle_events(c); /* attaching waited for the server: a closed window is known now */
    }
    if (c->state == XRD_CAP_GONE) {
        snprintf(err, errlen, "capture: window 0x%x closed before it was shown",
                 (unsigned)c->win.id);
        return -1;
    }
    if (c->state == XRD_CAP_HIDDEN)
        fprintf(stderr, "xrdome: note: capture: the window is hidden; it appears once it is shown\n");
    return 0;
}

bool xrd_capture_next_key(xrd_capture *c, int32_t *sdl_key, bool *repeat)
{
    if (c->keys_n == 0)
        handle_events(c);
    if (c->keys_n == 0)
        return false;
    *sdl_key = c->keys[c->keys_at].key;
    *repeat = c->keys[c->keys_at].repeat;
    c->keys_at = (c->keys_at + 1) % KEYS_MAX;
    c->keys_n--;
    return true;
}

/* The server's time now, which it tells only in events: here in that of a
 * property changed on a window made for it. Waits for the server. 0, which
 * means "now" in requests, when it did not say. */
static xcb_timestamp_t server_time(xrd_capture *c)
{
    uint32_t mask = XCB_EVENT_MASK_PROPERTY_CHANGE;
    c->time = XCB_CURRENT_TIME;
    c->clock = xcb_generate_id(c->x);
    xcb_create_window(c->x, 0, c->clock, c->root, -1, -1, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_ONLY,
                      XCB_COPY_FROM_PARENT, XCB_CW_EVENT_MASK, &mask);
    xcb_change_property(c->x, XCB_PROP_MODE_REPLACE, c->clock, XCB_ATOM_WM_NAME, XCB_ATOM_STRING,
                        8, 0, "");
    xcb_destroy_window(c->x, c->clock);
    free(xcb_get_input_focus_reply(c->x, xcb_get_input_focus(c->x), NULL));
    handle_events(c); /* all before that reply are here */
    c->clock = XCB_NONE;
    return c->time;
}

void xrd_capture_give_focus(xrd_capture *c)
{
    /* marco warns of a request without a time, and a window manager may take
     * it for an old one. */
    xcb_timestamp_t now = c->have_wm ? server_time(c) : XCB_CURRENT_TIME;
    /* A hidden window stays hidden: activating it would open it. */
    if (c->state != XRD_CAP_LIVE)
        return;
    if (c->have_wm) {
        /* 2: the user's own doing, as a pager would say, or a window manager
         * may only flash the window in its task bar */
        xcb_client_message_event_t ev = {.response_type = XCB_CLIENT_MESSAGE, .format = 32,
                                         .window = c->win.id,
                                         .type = c->atom[A_ACTIVE_WINDOW],
                                         .data.data32 = {2, now}};
        xcb_send_event(c->x, 0, c->root,
                       XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY | XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT,
                       (const char *)&ev);
    } else {
        xcb_set_input_focus(c->x, XCB_INPUT_FOCUS_POINTER_ROOT, c->win.id, now);
    }
    xcb_flush(c->x);
}

void xrd_capture_window_size(const xrd_capture *c, int *w, int *h)
{
    *w = c->win.w;
    *h = c->win.h;
}

const char *xrd_capture_title(const xrd_capture *c)
{
    return c->win.title;
}

const char *xrd_capture_path(const xrd_capture *c)
{
    return c->gl && xrd_cap_gl_direct(c->gl) ? "egl" : "copy";
}

void xrd_capture_free(xrd_capture *c)
{
    if (!c)
        return;
    xrd_cap_gl_free(c->gl);
    xcb_disconnect(c->x); /* the server ends the redirect, the damage, and any grab */
    free(c->seen);
    free(c);
}
