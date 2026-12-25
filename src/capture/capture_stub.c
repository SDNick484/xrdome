/* --capture where window capture is not built: opening fails with the reason,
 * and nothing else is ever reached. */
#include "capture/capture.h"

#include <stdio.h>

xrd_capture *xrd_capture_open(const xrd_cap_spec *spec, char *err, size_t errlen)
{
    (void)spec;
#ifdef __linux__
    snprintf(err, errlen, "this xrdome was built without window capture");
#else
    snprintf(err, errlen, "window capture needs Linux with X11");
#endif
    return NULL;
}

int xrd_capture_start(xrd_capture *c, bool force_copy, char *err, size_t errlen)
{
    (void)c;
    (void)force_copy;
    snprintf(err, errlen, "no window capture");
    return -1;
}

bool xrd_capture_next_key(xrd_capture *c, int32_t *sdl_key, bool *repeat)
{
    (void)c;
    (void)sdl_key;
    (void)repeat;
    return false;
}

void xrd_capture_give_focus(xrd_capture *c)
{
    (void)c;
}

void xrd_capture_window_size(const xrd_capture *c, int *w, int *h)
{
    (void)c;
    *w = *h = 0;
}

const char *xrd_capture_title(const xrd_capture *c)
{
    (void)c;
    return "";
}

const char *xrd_capture_path(const xrd_capture *c)
{
    (void)c;
    return "";
}

xrd_source xrd_capture_source(xrd_capture *c)
{
    (void)c;
    return (xrd_source){.ops = NULL, .self = NULL};
}

void xrd_capture_free(xrd_capture *c)
{
    (void)c;
}
