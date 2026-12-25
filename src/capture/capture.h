#ifndef XRD_CAPTURE_CAPTURE_H
#define XRD_CAPTURE_CAPTURE_H

/* A live X11 window as a picture source (--capture; sections 4 and 5.2 of
 * docs/superpowers/specs/2026-12-25-window-capture-design.md). It talks to the
 * X server over its own XCB connection, so SDL never sees its events or its
 * errors, and an error is a value here, never the end of the program. Built
 * without the feature (capture_stub.c), xrd_capture_open always fails. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "capture/rules.h"
#include "video/source.h"

typedef struct xrd_capture xrd_capture;

/* Chooses the window (XRD_CAP_PICK waits for a click) and starts to watch it.
 * Needs no GL. NULL with a message in err, which for a title lists the
 * candidates one per line: give it a few kilobytes. */
xrd_capture *xrd_capture_open(const xrd_cap_spec *spec, char *err, size_t errlen);

/* Prepares the pixels. The GL context must be current, here and in the calls
 * through the source. force_copy: through the CPU even where the direct import
 * works. A window that is hidden now is waited for. The shortcuts work from
 * here until xrd_capture_free; one that another program holds gets a note.
 * Returns 0, or -1 with a message in err, also when the window has closed since
 * xrd_capture_open. */
int xrd_capture_start(xrd_capture *c, bool force_copy, char *err, size_t errlen);

void xrd_capture_window_size(const xrd_capture *c, int *w, int *h);
const char *xrd_capture_title(const xrd_capture *c);  /* cleaned */
const char *xrd_capture_path(const xrd_capture *c);   /* "egl" or "copy" */
/* The next shortcut pressed (rules.h's xrd_cap_shortcuts), as SDL's code of the
 * key that does the same in xrdome's own window; repeat: it is being held.
 * False when there is none. Call it until then, once per loop. */
bool xrd_capture_next_key(xrd_capture *c, int32_t *sdl_key, bool *repeat);
/* Gives the captured window the focus that xrdome's own window may have got by
 * opening. For once at the start: later the focus is the user's. */
void xrd_capture_give_focus(xrd_capture *c);
/* Borrows c. It finishes once the window has closed and none replaced it. */
xrd_source xrd_capture_source(xrd_capture *c);
void xrd_capture_free(xrd_capture *c);                /* GL context current if started; NULL is fine */

#endif
