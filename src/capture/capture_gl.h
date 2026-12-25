#ifndef XRD_CAPTURE_CAPTURE_GL_H
#define XRD_CAPTURE_CAPTURE_GL_H

/* The pixels of a captured window: its pixmap, imported as an EGLImage or
 * copied through MIT-SHM, drawn with the pointer over it into a texture that
 * meets renderer_gl.h's contract. Private to src/capture/. Every call needs the GL context current;
 * errors are values, with their text in err. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <xcb/xcb.h>

typedef struct xrd_cap_gl xrd_cap_gl;

/* A window's named pixmap. It covers the window's border too: the contents
 * are the w x h pixels whose top left corner is at x, y. */
typedef struct {
    xcb_pixmap_t id;
    int x, y, w, h;
    int depth;
} xrd_cap_pixmap;

/* x: the capture's connection, which must outlive this. force_copy: never try
 * the direct import. */
xrd_cap_gl *xrd_cap_gl_new(xcb_connection_t *x, bool force_copy, char *err, size_t errlen);
void xrd_cap_gl_free(xrd_cap_gl *g); /* NULL is fine */

/* From now on copies come from p. Takes p->id over in every case and frees it.
 * The server must have processed the naming (a finished round trip): EGL uses
 * another connection. The picture stays as it is until the next copy. When
 * the direct import does not work, warns once and copies through the CPU from
 * then on. Returns -1 when the window cannot be shown at all. */
int xrd_cap_gl_attach(xrd_cap_gl *g, const xrd_cap_pixmap *p, char *err, size_t errlen);
void xrd_cap_gl_detach(xrd_cap_gl *g); /* lets go of the pixmap; the picture stays */

/* The pointer's image, w x h premultiplied ARGB pixels from the top row.
 * False, with no image left, when the GPU cannot hold it or it has no size. */
bool xrd_cap_gl_set_cursor(xrd_cap_gl *g, const uint32_t *argb, int w, int h);

/* Where the pointer's image goes: its top left corner, from the picture's top
 * left. It may be partly outside. */
typedef struct {
    bool shown;
    int x, y;
} xrd_cap_spot;

/* Draws the attached pixmap's contents now into the picture, and the pointer
 * over them. Returns 1, or 0 when the X server did not hand them over (attach
 * again), or -1. */
int xrd_cap_gl_copy(xrd_cap_gl *g, xrd_cap_spot cursor, char *err, size_t errlen);
/* The same for a pointer that changed over a window that did not: without the
 * X server. Only while the pixmap of the last copy is still attached. */
void xrd_cap_gl_redraw(xrd_cap_gl *g, xrd_cap_spot cursor);

bool xrd_cap_gl_direct(const xrd_cap_gl *g);      /* importing, not copying through the CPU */
unsigned xrd_cap_gl_texture(const xrd_cap_gl *g); /* 0 until the first copy */
void xrd_cap_gl_size(const xrd_cap_gl *g, int *w, int *h); /* the picture's; 0 x 0 before it */
void xrd_cap_gl_set_mipmaps(xrd_cap_gl *g, bool want);
bool xrd_cap_gl_mipmapped(const xrd_cap_gl *g);

#endif
