#define _DEFAULT_SOURCE /* shmget and friends */

#include "capture/capture_gl.h"

/* epoxy/egl.h needs no Xlib: a pixmap is passed as its number. */
#define EGL_NO_X11
#include <epoxy/egl.h>
#include <epoxy/gl.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <xcb/shm.h>

#include "capture_gen.h"
#include "video/player_mpv.h" /* xrd_mip_state, xrd_video_size_fits */

struct xrd_cap_gl {
    xcb_connection_t *x;
    bool direct;
    GLint max_tex;

    /* the window's pixels */
    xrd_cap_pixmap pix; /* id 0: none attached */
    EGLDisplay dpy;
    EGLImageKHR image;  /* direct */
    GLuint src;
    int src_w, src_h;   /* of src's storage on the copy path */
    xcb_shm_seg_t seg;  /* copy path; 0: none */
    void *shm;
    size_t shm_size;

    GLuint cursor;      /* the pointer's image; 0: none yet */
    int cursor_w, cursor_h;

    /* the picture */
    GLuint tex, fbo, vao, prog;
    GLint u_origin, u_height, u_alpha;
    int w, h;           /* 0 x 0 until the first copy */
    xrd_mip_state mip;
};

static void drop_gl_errors(void)
{
    /* bounded: a lost context may report errors for ever */
    for (int i = 0; i < 32 && glGetError() != GL_NO_ERROR; i++) {
    }
}

/* ---- the direct import ---------------------------------------------------------- */

static bool can_import(EGLDisplay dpy)
{
    return dpy != EGL_NO_DISPLAY && epoxy_has_egl_extension(dpy, "EGL_KHR_image_base") &&
           epoxy_has_egl_extension(dpy, "EGL_KHR_image_pixmap") &&
           epoxy_has_gl_extension("GL_EXT_EGL_image_storage");
}

/* The one place that knows how a pixmap becomes a texture without a copy: on
 * success *tex samples the pixmap's current contents each time it is drawn
 * from, until the caller deletes *tex and destroys *image. If the tearing test
 * on the laptop (Task 1 of the plan) shows that this needs an X sync fence or
 * a copy made by the X server first, this function is what changes. */
static bool import_pixmap(EGLDisplay dpy, xcb_pixmap_t pixmap, EGLImageKHR *image, GLuint *tex)
{
    /* preserved: without it EGL may leave the pixmap's contents undefined */
    static const EGLint attribs[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
    *image = eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_NATIVE_PIXMAP_KHR,
                               (EGLClientBuffer)(uintptr_t)pixmap, attribs);
    if (*image == EGL_NO_IMAGE_KHR)
        return false;
    drop_gl_errors();
    glGenTextures(1, tex);
    glBindTexture(GL_TEXTURE_2D, *tex);
    glEGLImageTargetTexStorageEXT(GL_TEXTURE_2D, (GLeglImageOES)*image, NULL);
    bool ok = glGetError() == GL_NO_ERROR;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glBindTexture(GL_TEXTURE_2D, 0);
    if (!ok) {
        glDeleteTextures(1, tex);
        *tex = 0;
        eglDestroyImageKHR(dpy, *image);
        *image = EGL_NO_IMAGE_KHR;
        drop_gl_errors();
    }
    return ok;
}

/* ---- the copy through MIT-SHM --------------------------------------------------- */

static void shm_drop(xrd_cap_gl *g)
{
    if (g->seg)
        xcb_shm_detach(g->x, g->seg);
    if (g->shm)
        shmdt(g->shm);
    g->seg = 0;
    g->shm = NULL;
    g->shm_size = 0;
}

/* A shared segment of at least need bytes. */
static int shm_ensure(xrd_cap_gl *g, size_t need, char *err, size_t errlen)
{
    if (g->shm && g->shm_size >= need)
        return 0;
    shm_drop(g);
    int id = shmget(IPC_PRIVATE, need, IPC_CREAT | 0600);
    if (id < 0) {
        snprintf(err, errlen, "capture: cannot share %zu bytes with the X server: %s", need,
                 strerror(errno));
        return -1;
    }
    void *mem = shmat(id, NULL, 0);
    int e = errno;
    if (mem == (void *)-1) {
        shmctl(id, IPC_RMID, NULL);
        snprintf(err, errlen, "capture: cannot map %zu shared bytes: %s", need, strerror(e));
        return -1;
    }
    xcb_shm_seg_t seg = xcb_generate_id(g->x);
    xcb_generic_error_t *xe =
        xcb_request_check(g->x, xcb_shm_attach_checked(g->x, seg, (uint32_t)id, 0));
    /* Attached on both sides or given up: marked now, the segment goes with the
     * last of the two, even after a crash. */
    shmctl(id, IPC_RMID, NULL);
    if (xe || xcb_connection_has_error(g->x)) {
        free(xe);
        shmdt(mem);
        snprintf(err, errlen, "capture: the X server cannot share memory with xrdome (MIT-SHM); "
                              "is it on another machine?");
        return -1;
    }
    g->seg = seg;
    g->shm = mem;
    g->shm_size = need;
    return 0;
}

/* The copy path's preparations for g->pix: a depth it can read, shared memory,
 * and a texture to upload to. */
static int copy_prepare(xrd_cap_gl *g, char *err, size_t errlen)
{
    const xrd_cap_pixmap *p = &g->pix;
    int bpp = 0;
    const xcb_setup_t *setup = xcb_get_setup(g->x);
    for (xcb_format_iterator_t it = xcb_setup_pixmap_formats_iterator(setup); it.rem;
         xcb_format_next(&it))
        if (it.data->depth == p->depth)
            bpp = it.data->bits_per_pixel;
    if ((p->depth != 24 && p->depth != 32) || bpp != 32) {
        snprintf(err, errlen, "capture: the window has a colour depth of %d bits; copying through "
                              "the CPU works with 24 and 32 only", p->depth);
        return -1;
    }
    const xcb_query_extension_reply_t *ext = xcb_get_extension_data(g->x, &xcb_shm_id);
    if (!ext || !ext->present) {
        snprintf(err, errlen, "capture: the X server has no MIT-SHM extension");
        return -1;
    }
    /* w and h are at most the GPU's texture size, and ShmGetImage counts in 32 bits */
    uint64_t need = (uint64_t)p->w * 4u * (uint64_t)p->h;
    if (need > INT32_MAX) {
        snprintf(err, errlen, "capture: a window of %dx%d is too large to copy", p->w, p->h);
        return -1;
    }
    if (shm_ensure(g, (size_t)need, err, errlen) != 0)
        return -1;
    if (g->src && g->src_w == p->w && g->src_h == p->h)
        return 0;
    if (!g->src)
        glGenTextures(1, &g->src);
    glBindTexture(GL_TEXTURE_2D, g->src);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, p->w, p->h, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV,
                 NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glBindTexture(GL_TEXTURE_2D, 0);
    g->src_w = p->w;
    g->src_h = p->h;
    return 0;
}

/* The pixmap's contents into g->src. Waits for the X server: this path needs
 * the pixels before it can draw them. */
static bool copy_fetch(xrd_cap_gl *g)
{
    const xrd_cap_pixmap *p = &g->pix;
    xcb_shm_get_image_reply_t *r = xcb_shm_get_image_reply(
        g->x,
        xcb_shm_get_image(g->x, p->id, (int16_t)p->x, (int16_t)p->y, (uint16_t)p->w,
                          (uint16_t)p->h, ~0u, XCB_IMAGE_FORMAT_Z_PIXMAP, g->seg, 0),
        NULL);
    if (!r)
        return false;
    free(r);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    glBindTexture(GL_TEXTURE_2D, g->src);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, p->w, p->h, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV,
                    g->shm);
    glBindTexture(GL_TEXTURE_2D, 0);
    return true;
}

/* ---- the window's pixmap -------------------------------------------------------- */

void xrd_cap_gl_detach(xrd_cap_gl *g)
{
    if (g->image != EGL_NO_IMAGE_KHR) {
        glDeleteTextures(1, &g->src); /* the image's texture goes with it */
        g->src = 0;
        eglDestroyImageKHR(g->dpy, g->image);
        g->image = EGL_NO_IMAGE_KHR;
    }
    if (g->pix.id)
        xcb_free_pixmap(g->x, g->pix.id);
    g->pix.id = 0;
}

int xrd_cap_gl_attach(xrd_cap_gl *g, const xrd_cap_pixmap *p, char *err, size_t errlen)
{
    xrd_cap_gl_detach(g);
    g->pix = *p;
    int rc = xrd_video_size_fits(p->w, p->h, g->max_tex, err, errlen) ? 0 : -1;
    if (rc == 0 && g->direct && !import_pixmap(g->dpy, p->id, &g->image, &g->src)) {
        fprintf(stderr, "xrdome: warning: capture: copying through the CPU\n");
        g->direct = false;
    }
    if (rc == 0 && !g->direct)
        rc = copy_prepare(g, err, errlen);
    if (rc != 0)
        xrd_cap_gl_detach(g);
    return rc;
}

/* ---- the picture ---------------------------------------------------------------- */

/* The picture's texture at w x h, set up as attach_texture in player_mpv.c
 * does. A new size loses the old contents: the caller draws at once. */
static int picture_ensure(xrd_cap_gl *g, int w, int h, char *err, size_t errlen)
{
    if (g->w == w && g->h == h)
        return 0;
    if (!g->tex)
        glGenTextures(1, &g->tex);
    if (!g->fbo)
        glGenFramebuffers(1, &g->fbo);
    glBindTexture(GL_TEXTURE_2D, g->tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    /* GL_LINEAR until a chain of this size exists: with levels of the old size
     * a mipmapped filter would leave the texture incomplete */
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, XRD_MIP_MAX_LEVEL);
    glBindTexture(GL_TEXTURE_2D, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, g->fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g->tex, 0);
    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    xrd_mip_on_resize(&g->mip);
    g->w = g->h = 0;
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        snprintf(err, errlen, "capture: cannot make a %dx%d texture (status 0x%x)", w, h,
                 (unsigned)status);
        return -1;
    }
    g->w = w;
    g->h = h;
    return 0;
}

static void generate_mipmaps(xrd_cap_gl *g)
{
    glBindTexture(GL_TEXTURE_2D, g->tex);
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glBindTexture(GL_TEXTURE_2D, 0);
}

bool xrd_cap_gl_set_cursor(xrd_cap_gl *g, const uint32_t *argb, int w, int h)
{
    g->cursor_w = g->cursor_h = 0;
    if (w <= 0 || h <= 0 || w > g->max_tex || h > g->max_tex)
        return false;
    if (!g->cursor)
        glGenTextures(1, &g->cursor);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    glBindTexture(GL_TEXTURE_2D, g->cursor);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, argb);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glBindTexture(GL_TEXTURE_2D, 0);
    g->cursor_w = w;
    g->cursor_h = h;
    return true;
}

/* g->src into the picture, which has its size, and the pointer over it. */
static void draw(xrd_cap_gl *g, xrd_cap_spot cursor)
{
    const xrd_cap_pixmap *p = &g->pix;
    glBindFramebuffer(GL_FRAMEBUFFER, g->fbo);
    glViewport(0, 0, p->w, p->h);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_FRAMEBUFFER_SRGB);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glUseProgram(g->prog);
    /* the copy path has already left the border out */
    glUniform2i(g->u_origin, g->direct ? p->x : 0, g->direct ? p->y : 0);
    glUniform1i(g->u_height, p->h);
    glUniform1i(g->u_alpha, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, g->src);
    glBindVertexArray(g->vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    if (cursor.shown && g->cursor_w > 0) {
        /* the viewport is the image's place, so it cuts off nothing but what is
         * outside the picture; the picture's own alpha stays 1 */
        glViewport(cursor.x, p->h - cursor.y - g->cursor_h, g->cursor_w, g->cursor_h);
        glUniform2i(g->u_origin, -cursor.x, -cursor.y);
        glUniform1i(g->u_alpha, 1);
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
        glBindTexture(GL_TEXTURE_2D, g->cursor);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glDisable(GL_BLEND);
    }
    glBindVertexArray(0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glUseProgram(0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (xrd_mip_on_frame(&g->mip))
        generate_mipmaps(g);
}

int xrd_cap_gl_copy(xrd_cap_gl *g, xrd_cap_spot cursor, char *err, size_t errlen)
{
    const xrd_cap_pixmap *p = &g->pix;
    if (!p->id || (!g->direct && !copy_fetch(g)))
        return 0;
    if (picture_ensure(g, p->w, p->h, err, errlen) != 0)
        return -1;
    draw(g, cursor);
    return 1;
}

void xrd_cap_gl_redraw(xrd_cap_gl *g, xrd_cap_spot cursor)
{
    if (g->pix.id && g->w == g->pix.w && g->h == g->pix.h)
        draw(g, cursor);
}

static GLuint compile(GLenum type, const char *const *lines, int n, char *err, size_t errlen)
{
    GLuint s = glCreateShader(type);
    glShaderSource(s, n, lines, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (ok)
        return s;
    char log[256] = "";
    glGetShaderInfoLog(s, sizeof log, NULL, log);
    snprintf(err, errlen, "capture: shader: %s", log);
    glDeleteShader(s);
    return 0;
}

static bool make_program(xrd_cap_gl *g, char *err, size_t errlen)
{
    GLuint vs = compile(GL_VERTEX_SHADER, XRD_SHADER_CAPTURE_VERT,
                        XRD_SHADER_LINES(XRD_SHADER_CAPTURE_VERT), err, errlen);
    if (!vs)
        return false;
    GLuint fs = compile(GL_FRAGMENT_SHADER, XRD_SHADER_CAPTURE_FRAG,
                        XRD_SHADER_LINES(XRD_SHADER_CAPTURE_FRAG), err, errlen);
    if (!fs) {
        glDeleteShader(vs);
        return false;
    }
    g->prog = glCreateProgram();
    glAttachShader(g->prog, vs);
    glAttachShader(g->prog, fs);
    glLinkProgram(g->prog);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(g->prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[256] = "";
        glGetProgramInfoLog(g->prog, sizeof log, NULL, log);
        snprintf(err, errlen, "capture: shader link: %s", log);
        return false;
    }
    glUseProgram(g->prog);
    glUniform1i(glGetUniformLocation(g->prog, "u_src"), 0);
    glUseProgram(0);
    g->u_origin = glGetUniformLocation(g->prog, "u_origin");
    g->u_height = glGetUniformLocation(g->prog, "u_height");
    g->u_alpha = glGetUniformLocation(g->prog, "u_alpha");
    glGenVertexArrays(1, &g->vao);
    return true;
}

xrd_cap_gl *xrd_cap_gl_new(xcb_connection_t *x, bool force_copy, char *err, size_t errlen)
{
    xrd_cap_gl *g = calloc(1, sizeof *g);
    if (!g) {
        snprintf(err, errlen, "out of memory");
        return NULL;
    }
    g->x = x;
    g->image = EGL_NO_IMAGE_KHR;
    g->dpy = eglGetCurrentDisplay();
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &g->max_tex);
    if (!make_program(g, err, errlen)) {
        xrd_cap_gl_free(g);
        return NULL;
    }
    g->direct = !force_copy && can_import(g->dpy);
    if (!g->direct && !force_copy)
        fprintf(stderr, "xrdome: warning: capture: copying through the CPU\n");
    return g;
}

void xrd_cap_gl_free(xrd_cap_gl *g)
{
    if (!g)
        return;
    xrd_cap_gl_detach(g);
    shm_drop(g);
    if (g->src)
        glDeleteTextures(1, &g->src);
    if (g->cursor)
        glDeleteTextures(1, &g->cursor);
    if (g->fbo)
        glDeleteFramebuffers(1, &g->fbo);
    if (g->tex)
        glDeleteTextures(1, &g->tex);
    if (g->vao)
        glDeleteVertexArrays(1, &g->vao);
    if (g->prog)
        glDeleteProgram(g->prog);
    free(g);
}

bool xrd_cap_gl_direct(const xrd_cap_gl *g)
{
    return g->direct;
}

unsigned xrd_cap_gl_texture(const xrd_cap_gl *g)
{
    return g->w > 0 ? g->tex : 0;
}

void xrd_cap_gl_size(const xrd_cap_gl *g, int *w, int *h)
{
    *w = g->w;
    *h = g->h;
}

void xrd_cap_gl_set_mipmaps(xrd_cap_gl *g, bool want)
{
    if (xrd_mip_on_want(&g->mip, want, g->w > 0)) {
        generate_mipmaps(g);
    } else if (!want && g->tex) {
        glBindTexture(GL_TEXTURE_2D, g->tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glBindTexture(GL_TEXTURE_2D, 0);
    }
}

bool xrd_cap_gl_mipmapped(const xrd_cap_gl *g)
{
    return g->mip.want && g->mip.valid && g->w > 0;
}
