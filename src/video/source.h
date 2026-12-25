#ifndef XRD_VIDEO_SOURCE_H
#define XRD_VIDEO_SOURCE_H

/* A picture source: what main.c needs from whatever supplies the picture
 * (spec 5.1 of docs/superpowers/specs/2026-12-25-window-capture-design.md).
 * What only a film has (pause, seek, subtitles, and the like) stays on the
 * player. Every op is set; all need the GL context current. */

#include <stdbool.h>

typedef struct xrd_player xrd_player;

typedef struct {
    int (*update)(void *self);              /* once per loop; <0 is fatal, text via error */
    bool (*finished)(const void *self);
    void (*after_swap)(void *self);
    unsigned (*texture)(const void *self);  /* 0 until the first picture; renderer_gl.h's contract */
    void (*texture_size)(const void *self, int *w, int *h);
    int (*texture_bits)(const void *self);  /* 8 or 10; 0 before the texture exists */
    void (*picture_size)(const void *self, int *w, int *h);
    unsigned long (*frame_serial)(const void *self);
    bool (*shown)(const void *self);        /* the texture holds the current picture */
    void (*set_mipmaps)(void *self, bool want);
    bool (*mipmapped)(const void *self);
    const char *(*error)(const void *self);
} xrd_source_ops;

typedef struct {
    const xrd_source_ops *ops;
    void *self;
} xrd_source;

xrd_source xrd_source_mpv(xrd_player *p); /* borrows p; the caller still frees it */

#endif
