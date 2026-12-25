#ifndef XRD_CAPTURE_RULES_H
#define XRD_CAPTURE_RULES_H

/* The decisions of --capture as pure functions: the argument, titles, which
 * window replaces a closed one, settling, the window's states, and the
 * shortcuts (sections 4 and 5.2 of docs/superpowers/specs/2026-12-25-window-capture-design.md). No
 * X11 and no GL, so this builds and is tested on every platform. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A window that opened within this time before or after the captured one
 * closed may replace it. */
#define XRD_CAP_FOLLOW_NS 3000000000ull
/* How long the frame serial keeps rising after the last change, so that the
 * depth helper finishes on the picture that stays. */
#define XRD_CAP_SETTLE_NS 500000000ull

typedef enum { XRD_CAP_PICK, XRD_CAP_ID, XRD_CAP_TITLE } xrd_cap_kind;
typedef struct {
    xrd_cap_kind kind;
    uint32_t id;     /* XRD_CAP_ID */
    char title[256]; /* XRD_CAP_TITLE */
} xrd_cap_spec;

/* --capture's value: "pick", an X window id ("0x" and hex digits), or part of
 * a title. Returns 0, or -1 with a message naming --capture. */
int xrd_cap_parse(const char *arg, xrd_cap_spec *out, char *err, size_t errlen);

/* True when title contains want; the case of ASCII letters is ignored. */
bool xrd_cap_title_matches(const char *title, const char *want);

/* Makes a title safe to print: bytes < 0x20 and 0x7f become '?', and so do the
 * C1 control characters (U+0080 to U+009F, some terminals act on them) and
 * bytes that are not UTF-8. Other UTF-8 text is kept, and so is the length. */
void xrd_cap_title_clean(char *title);

typedef struct {
    uint32_t id, pid;       /* pid 0: unknown */
    char wm_class[128], title[256];
    int w, h;
    bool normal, visible;   /* an ordinary top-level window; mapped */
    uint64_t opened_ns;     /* 0: already open when xrdome started */
} xrd_cap_win;

/* The window that replaces gone, which closed at gone_ns: the largest of the
 * visible, normal windows of the same pid or WM_CLASS that opened within
 * XRD_CAP_FOLLOW_NS before or after. Its index in w, or -1. */
int xrd_cap_follow(const xrd_cap_win *w, size_t n, const xrd_cap_win *gone, uint64_t gone_ns);

/* A zero struct is ready: nothing has changed yet. */
typedef struct {
    uint64_t last_ns;
    bool active;
} xrd_cap_settle;
/* Once per loop; changed: the picture was drawn again. True: raise the serial. */
bool xrd_cap_settle_step(xrd_cap_settle *s, bool changed, uint64_t now_ns);

typedef enum { XRD_CAP_LIVE, XRD_CAP_HIDDEN, XRD_CAP_GONE, XRD_CAP_DONE } xrd_cap_state;
typedef enum {
    XRD_CAP_EV_SHOWN,
    XRD_CAP_EV_HIDDEN,
    XRD_CAP_EV_CLOSED,
    XRD_CAP_EV_FOLLOWED, /* a window replaced the closed one, and is captured now */
    XRD_CAP_EV_TICK      /* time passes; look for a replacement first */
} xrd_cap_event;
/* The state after ev. gone_ns: when the window closed, used in XRD_CAP_GONE. */
xrd_cap_state xrd_cap_next(xrd_cap_state s, xrd_cap_event ev, uint64_t gone_ns, uint64_t now_ns);

/* The keys that work with Ctrl+Super while another window has the focus. All
 * are ASCII, for which X's keysym and SDL's keycode are the same number. */
typedef struct {
    uint32_t keysym;
    const char *label; /* "Ctrl+Super+D" */
} xrd_cap_shortcut;
#define XRD_CAP_SHORTCUTS 8
extern const xrd_cap_shortcut xrd_cap_shortcuts[XRD_CAP_SHORTCUTS];
extern const size_t xrd_cap_shortcuts_len;

/* X autorepeat arrives as a release and a press with the same key and time.
 * True when the press (key, time) after the release (rel_key, rel_time) is one. */
bool xrd_cap_key_is_repeat(uint8_t rel_key, uint32_t rel_time, uint8_t key, uint32_t time);

#endif
