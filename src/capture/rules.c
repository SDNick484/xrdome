#include "capture/rules.h"

#include <stdio.h>
#include <string.h>

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

int xrd_cap_parse(const char *arg, xrd_cap_spec *out, char *err, size_t errlen)
{
    memset(out, 0, sizeof *out);
    if (arg[0] == '\0') {
        snprintf(err, errlen, "--capture: expected pick, part of a window's title, or a window id "
                              "such as 0x3a00007");
        return -1;
    }
    if (strcmp(arg, "pick") == 0) {
        out->kind = XRD_CAP_PICK;
        return 0;
    }
    if (arg[0] == '0' && (arg[1] == 'x' || arg[1] == 'X')) {
        uint64_t id = 0;
        const char *p = arg + 2;
        bool ok = *p != '\0';
        for (; ok && *p; p++) {
            int d = hex_digit(*p);
            id = id * 16 + (uint64_t)(d < 0 ? 0 : d);
            ok = d >= 0 && id <= UINT32_MAX;
        }
        if (!ok || id == 0) {
            snprintf(err, errlen, "--capture: '%s' is not a window id (0x and up to 8 hex digits)",
                     arg);
            return -1;
        }
        out->kind = XRD_CAP_ID;
        out->id = (uint32_t)id;
        return 0;
    }
    if (strlen(arg) >= sizeof out->title) {
        snprintf(err, errlen, "--capture: title too long (max %d bytes)", (int)sizeof out->title - 1);
        return -1;
    }
    out->kind = XRD_CAP_TITLE;
    memcpy(out->title, arg, strlen(arg) + 1);
    return 0;
}

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

bool xrd_cap_title_matches(const char *title, const char *want)
{
    for (;; title++) {
        size_t i = 0;
        while (want[i] && lower(title[i]) == lower(want[i]))
            i++;
        if (!want[i])
            return true;
        if (!*title)
            return false;
    }
}

/* The length of the UTF-8 character at s, or 0 when there is none. */
static size_t utf8_len(const unsigned char *s)
{
    size_t n = s[0] < 0x80                      ? 1
               : s[0] >= 0xc2 && s[0] <= 0xdf ? 2
               : s[0] >= 0xe0 && s[0] <= 0xef ? 3
               : s[0] >= 0xf0 && s[0] <= 0xf4 ? 4
                                              : 0;
    for (size_t i = 1; i < n; i++)
        if ((s[i] & 0xc0) != 0x80) /* the terminating 0 too */
            return 0;
    return n;
}

void xrd_cap_title_clean(char *title)
{
    unsigned char *s = (unsigned char *)title;
    while (*s) {
        size_t n = utf8_len(s);
        bool control = n == 1 ? *s < 0x20 || *s == 0x7f : n == 2 && s[0] == 0xc2 && s[1] < 0xa0;
        if (n == 0) {
            n = 1;
            control = true;
        }
        if (control)
            memset(s, '?', n);
        s += n;
    }
}

static bool same_app(const xrd_cap_win *a, const xrd_cap_win *b)
{
    return (a->pid != 0 && a->pid == b->pid) ||
           (a->wm_class[0] && strcmp(a->wm_class, b->wm_class) == 0);
}

int xrd_cap_follow(const xrd_cap_win *w, size_t n, const xrd_cap_win *gone, uint64_t gone_ns)
{
    int best = -1;
    int64_t best_area = -1;
    for (size_t i = 0; i < n; i++) {
        if (!w[i].normal || !w[i].visible || w[i].opened_ns == 0 || !same_app(&w[i], gone))
            continue;
        uint64_t o = w[i].opened_ns;
        if ((o > gone_ns ? o - gone_ns : gone_ns - o) > XRD_CAP_FOLLOW_NS)
            continue;
        int64_t area = (int64_t)w[i].w * w[i].h;
        if (area > best_area) {
            best_area = area;
            best = (int)i;
        }
    }
    return best;
}

bool xrd_cap_settle_step(xrd_cap_settle *s, bool changed, uint64_t now_ns)
{
    if (changed) {
        s->last_ns = now_ns;
        s->active = true;
    } else if (s->active && now_ns - s->last_ns > XRD_CAP_SETTLE_NS) {
        s->active = false;
    }
    return s->active;
}

xrd_cap_state xrd_cap_next(xrd_cap_state s, xrd_cap_event ev, uint64_t gone_ns, uint64_t now_ns)
{
    switch (s) {
    case XRD_CAP_LIVE:
    case XRD_CAP_HIDDEN:
        if (ev == XRD_CAP_EV_CLOSED)
            return XRD_CAP_GONE;
        if (ev == XRD_CAP_EV_SHOWN)
            return XRD_CAP_LIVE;
        if (ev == XRD_CAP_EV_HIDDEN)
            return XRD_CAP_HIDDEN;
        return s;
    case XRD_CAP_GONE:
        if (ev == XRD_CAP_EV_FOLLOWED)
            return XRD_CAP_LIVE;
        if (ev == XRD_CAP_EV_TICK && now_ns - gone_ns >= XRD_CAP_FOLLOW_NS)
            return XRD_CAP_DONE;
        return s;
    case XRD_CAP_DONE:
        break;
    }
    return s;
}

const xrd_cap_shortcut xrd_cap_shortcuts[XRD_CAP_SHORTCUTS] = {
    {'d', "Ctrl+Super+D"}, {'-', "Ctrl+Super+-"}, {'=', "Ctrl+Super+="}, {'r', "Ctrl+Super+R"},
    {'[', "Ctrl+Super+["}, {']', "Ctrl+Super+]"}, {'l', "Ctrl+Super+L"}, {'q', "Ctrl+Super+Q"},
};
const size_t xrd_cap_shortcuts_len = XRD_CAP_SHORTCUTS;

bool xrd_cap_key_is_repeat(uint8_t rel_key, uint32_t rel_time, uint8_t key, uint32_t time)
{
    return rel_key == key && rel_time == time;
}
