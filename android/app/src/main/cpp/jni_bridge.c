/* The JNI surface of libxrdome_jni.so (NativeBridge.kt). */
#include <errno.h>
#include <jni.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "devices.h"
#include "gl_info.h"
#include "pose/pose.h"
#include "render_loop.h"
#include "store/filestate.h"

JNIEXPORT jstring JNICALL
Java_io_github_sdnick484_xrdome_NativeBridge_version(JNIEnv *env, jobject thiz)
{
    (void)thiz;
    return (*env)->NewStringUTF(env, XRD_VERSION);
}

/* The device report's [gl] section: see gl_info.c. Runs on the calling thread and leaves no
 * EGL context current there. */
JNIEXPORT jstring JNICALL
Java_io_github_sdnick484_xrdome_NativeBridge_glInfo(JNIEnv *env, jobject thiz)
{
    (void)thiz;
    char buf[1024];
    xrd_gl_info(buf, sizeof buf);
    return (*env)->NewStringUTF(env, buf);
}

/* The core's FOV table (xrd_device_builtin), so the app and the Linux player agree. 0 for a name
 * the core does not know. */
JNIEXPORT jfloat JNICALL
Java_io_github_sdnick484_xrdome_NativeBridge_deviceFov(JNIEnv *env, jobject thiz, jstring name)
{
    (void)thiz;
    const char *s = name ? (*env)->GetStringUTFChars(env, name, NULL) : NULL;
    float fov = 0.0f;
    if (s) {
        if (!xrd_device_builtin(s, &fov))
            fov = 0.0f;
        (*env)->ReleaseStringUTFChars(env, name, s);
    }
    return fov;
}

/* --- The render loop (render_loop.c). Every call below runs on the render thread
 * (RenderThread.kt); the handle is a pointer to this struct. --- */

/* Per-file memory (spec 5.7) for the file open in this loop: what loadRecord found. */
typedef struct {
    bool have_key;
    char key[XRD_FILESTATE_KEY_MAX];
    bool have_loaded;        /* a record was read and applied */
    bool block_save;         /* a record from a newer xrdome, or unreadable: never overwritten */
    xrd_filestate loaded;
    xrd_file_settings start; /* every field of the record over the defaults, at open */
} xrd_jni_memory;

typedef struct {
    xrd_render_loop *rl;
    ANativeWindow *win; /* released after the loop, which draws into it */
    xrd_jni_memory mem;
} xrd_jni_loop;

/* The last error of create or draw, per thread: lastError() is read on the render thread. */
static _Thread_local char g_err[512];

static xrd_jni_loop *loop_of(jlong h)
{
    return (xrd_jni_loop *)(intptr_t)h;
}

JNIEXPORT jstring JNICALL
Java_io_github_sdnick484_xrdome_NativeBridge_lastError(JNIEnv *env, jobject thiz)
{
    (void)thiz;
    return (*env)->NewStringUTF(env, g_err);
}

JNIEXPORT jlong JNICALL
Java_io_github_sdnick484_xrdome_NativeBridge_create(JNIEnv *env, jobject thiz, jobject surface,
                                                    jint w, jint h, jfloat fov_diag)
{
    (void)thiz;
    g_err[0] = '\0';
    ANativeWindow *win = surface ? ANativeWindow_fromSurface(env, surface) : NULL;
    if (!win) {
        snprintf(g_err, sizeof g_err, "no native window for the glasses' surface");
        return 0;
    }
    xrd_jni_loop *l = calloc(1, sizeof *l);
    if (!l) {
        ANativeWindow_release(win);
        snprintf(g_err, sizeof g_err, "out of memory");
        return 0;
    }
    l->win = win;
    l->rl = xrd_render_loop_new(win, w, h, fov_diag, g_err, sizeof g_err);
    if (!l->rl) {
        ANativeWindow_release(win);
        free(l);
        return 0;
    }
    return (jlong)(intptr_t)l;
}

JNIEXPORT jint JNICALL
Java_io_github_sdnick484_xrdome_NativeBridge_oesTexture(JNIEnv *env, jobject thiz, jlong h)
{
    (void)env;
    (void)thiz;
    return h ? (jint)xrd_render_loop_oes_texture(loop_of(h)->rl) : 0;
}

JNIEXPORT void JNICALL
Java_io_github_sdnick484_xrdome_NativeBridge_setVideoSize(JNIEnv *env, jobject thiz, jlong h,
                                                          jint w, jint height)
{
    (void)env;
    (void)thiz;
    if (h)
        xrd_render_loop_set_video_size(loop_of(h)->rl, w, height);
}

JNIEXPORT void JNICALL
Java_io_github_sdnick484_xrdome_NativeBridge_showPattern(JNIEnv *env, jobject thiz, jlong h)
{
    (void)env;
    (void)thiz;
    if (h)
        xrd_render_loop_show_pattern(loop_of(h)->rl);
}

JNIEXPORT jboolean JNICALL
Java_io_github_sdnick484_xrdome_NativeBridge_draw(JNIEnv *env, jobject thiz, jlong h,
                                                  jboolean new_frame, jfloatArray st_matrix,
                                                  jlong frame_time_ns)
{
    (void)thiz;
    if (!h) {
        snprintf(g_err, sizeof g_err, "draw without a render loop");
        return JNI_FALSE;
    }
    /* Identity unless a full 4x4 came: the pattern needs no transform. */
    float st[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    if (st_matrix && (*env)->GetArrayLength(env, st_matrix) >= 16)
        (*env)->GetFloatArrayRegion(env, st_matrix, 0, 16, st);
    return xrd_render_loop_draw(loop_of(h)->rl, new_frame == JNI_TRUE, st, (int64_t)frame_time_ns,
                                g_err, sizeof g_err)
               ? JNI_TRUE
               : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_io_github_sdnick484_xrdome_NativeBridge_destroy(JNIEnv *env, jobject thiz, jlong h)
{
    (void)env;
    (void)thiz;
    xrd_jni_loop *l = loop_of(h);
    if (!l)
        return;
    xrd_render_loop_free(l->rl);
    ANativeWindow_release(l->win);
    free(l);
}

/* --- Per-file memory (spec 5.7): the filestate record of the open file, in dir (the app's
 * filesDir/files), keyed by the file's bytes read through fd (the picker's descriptor, whose
 * offset is left alone). What applies to VR180 here is restored: zoom, swap-eyes and content
 * FOV. Any other field a record holds is written back as it was. Both run on the render
 * thread, like every call on the handle. --- */

#define XRD_JNI_MEMORY_BITS (XRD_SET_ZOOM | XRD_SET_SWAP | XRD_SET_CONTENT_FOV)

/* What a file starts with before its record: the render loop's view, Linux defaults for the
 * fields the app does not use. */
static void memory_reset(xrd_jni_memory *m)
{
    xrd_loop_view v;
    xrd_render_loop_default_view(&v);
    memset(m, 0, sizeof *m);
    m->start.zoom = v.zoom;
    m->start.swap = v.swap;
    m->start.content_hfov = v.content_hfov;
    m->start.content_vfov = v.content_vfov;
    m->start.layout = XRD_LAYOUT_SBS_LR;
    m->start.proj = XRD_PROJ_HEQUIRECT;
    m->start.flat_zoom = 1.5f;
    m->start.packing = XRD_PACKING_AUTO;
    m->start.zoom_mode = XRD_ZOOM_SCREEN;
}

static const char *jstr(JNIEnv *env, jstring s)
{
    return s ? (*env)->GetStringUTFChars(env, s, NULL) : NULL;
}

static void jstr_release(JNIEnv *env, jstring s, const char *c)
{
    if (c)
        (*env)->ReleaseStringUTFChars(env, s, c);
}

/* Reads the record of the file behind fd and applies its zoom, swap and content FOV to the loop.
 * Returns the restored settings line ("zoom=0.75 swap=yes content-fov=120x90"), "" when nothing
 * was restored. A record from a newer xrdome or one that does not parse is ignored and never
 * overwritten (the Linux player's rule); the reason goes to the log. */
JNIEXPORT jstring JNICALL
Java_io_github_sdnick484_xrdome_NativeBridge_loadRecord(JNIEnv *env, jobject thiz, jlong h,
                                                        jint fd, jstring dir, jstring label)
{
    (void)thiz;
    char line[256] = "";
    xrd_jni_loop *l = loop_of(h);
    if (!l)
        return (*env)->NewStringUTF(env, line);
    xrd_jni_memory *m = &l->mem;
    memory_reset(m);
    if (xrd_filestate_key_fd(fd, m->key, sizeof m->key) != 0)
        return (*env)->NewStringUTF(env, line);
    m->have_key = true;

    const char *d = jstr(env, dir), *lb = jstr(env, label);
    char path[4200], err[256] = "";
    if (d && xrd_filestate_record_path(d, m->key, path, sizeof path) == 0) {
        switch (xrd_filestate_load(path, &m->loaded, err, sizeof err)) {
        case XRD_FS_OK:
            m->have_loaded = true;
            break;
        case XRD_FS_UNSUPPORTED:
            m->block_save = true;
            __android_log_print(ANDROID_LOG_WARN, "xrdome",
                                "settings record %s (%s) is from a newer xrdome; ignoring it",
                                path, lb ? lb : "");
            break;
        case XRD_FS_BAD:
            m->block_save = true;
            __android_log_print(ANDROID_LOG_WARN, "xrdome", "settings record %s (%s): %s; "
                                "ignoring it", path, lb ? lb : "", err);
            break;
        case XRD_FS_NONE:
            break;
        }
    }
    jstr_release(env, dir, d);
    jstr_release(env, label, lb);

    if (m->have_loaded) {
        xrd_filestate_apply(&m->loaded, 0, &m->start);
        xrd_loop_view v = {
            .zoom = m->start.zoom,
            .swap = m->start.swap,
            .content_hfov = m->start.content_hfov,
            .content_vfov = m->start.content_vfov,
        };
        xrd_render_loop_set_view(l->rl, &v);
        xrd_render_loop_get_view(l->rl, &v); /* what the loop accepted */
        m->start.zoom = v.zoom;
        m->start.swap = v.swap;
        m->start.content_hfov = v.content_hfov;
        m->start.content_vfov = v.content_vfov;
        if (xrd_filestate_describe(&m->loaded, XRD_JNI_MEMORY_BITS, line, sizeof line) < 0)
            line[0] = '\0';
    }
    return (*env)->NewStringUTF(env, line);
}

/* Saves the record of the file behind fd when something is set and it differs from what
 * loadRecord read (the Linux player's rule). The record's path label is label, the picker's
 * display name, written as it is. A failure goes to the log only. */
JNIEXPORT void JNICALL
Java_io_github_sdnick484_xrdome_NativeBridge_saveRecord(JNIEnv *env, jobject thiz, jlong h,
                                                        jint fd, jstring dir, jstring label)
{
    (void)thiz;
    xrd_jni_loop *l = loop_of(h);
    if (!l)
        return;
    xrd_jni_memory *m = &l->mem;
    char key[XRD_FILESTATE_KEY_MAX];
    if (m->block_save || xrd_filestate_key_fd(fd, key, sizeof key) != 0)
        return;
    if (!m->have_key || strcmp(key, m->key) != 0) {
        /* Not the file loadRecord read: nothing it loaded belongs to this one. */
        memory_reset(m);
        memcpy(m->key, key, sizeof key);
        m->have_key = true;
    }

    xrd_loop_view v;
    xrd_render_loop_get_view(l->rl, &v);
    xrd_file_settings end = m->start;
    end.zoom = v.zoom;
    end.swap = v.swap;
    end.content_hfov = v.content_hfov;
    end.content_vfov = v.content_vfov;

    xrd_filestate out; /* distinct from m->loaded: collect clears it first */
    xrd_filestate_collect(m->have_loaded ? &m->loaded : NULL, 0, &m->start, &end, &out);
    if (m->have_loaded && (m->loaded.set & XRD_SET_POSITION)) {
        out.set |= XRD_SET_POSITION; /* no resume on Android: a position is kept as it was */
        out.v.position = m->loaded.v.position;
    }
    if (out.set == 0 && !m->have_loaded)
        return;
    out.set |= XRD_SET_PROJ; /* every record states its projection (spec 5.9) */
    out.v.proj = end.proj;
    if (m->have_loaded && xrd_filestate_equal(&m->loaded, &out))
        return;

    const char *d = jstr(env, dir), *lb = jstr(env, label);
    char err[256] = "";
    if (!d) {
        __android_log_print(ANDROID_LOG_WARN, "xrdome", "cannot save settings: no directory");
    } else if (xrd_filestate_save_labeled(d, m->key, &out, lb ? lb : "", err, sizeof err) != 0) {
        __android_log_print(ANDROID_LOG_WARN, "xrdome", "cannot save settings for %s: %s",
                            lb ? lb : "", err);
    } else {
        m->loaded = out; /* a second save of the same view writes nothing */
        m->have_loaded = true;
        m->start = end;
    }
    jstr_release(env, dir, d);
    jstr_release(env, label, lb);
}

/* --- The glasses' USB control channel (plan Task 9, spec 5.5): a pose source of its own, opened
 * before the Presentation, since the display-mode switch is what makes the 3840x1080 display
 * appear. The handle is the xrd_pose_source. Every call below blocks (USB transfers with
 * timeouts of up to about 1 s each): call them on a worker thread, never the main or the render
 * thread, and never at the same time as poseClose on the same handle. --- */

static xrd_pose_source *pose_of(jlong p)
{
    return (xrd_pose_source *)(intptr_t)p;
}

/* Opens a pose source from a spec ("viture-usb:fd=N": the descriptor the app got from
 * UsbManager, interfaces 0 and 1 claimed). 0 on failure, the reason in lastError(). */
JNIEXPORT jlong JNICALL
Java_io_github_sdnick484_xrdome_NativeBridge_poseOpen(JNIEnv *env, jobject thiz, jstring spec)
{
    (void)thiz;
    g_err[0] = '\0';
    const char *s = jstr(env, spec);
    if (!s) {
        snprintf(g_err, sizeof g_err, "no pose spec");
        return 0;
    }
    xrd_pose_source *src = xrd_pose_source_create(s, g_err, sizeof g_err);
    jstr_release(env, spec, s);
    return (jlong)(intptr_t)src;
}

/* Closes the source (the IMU off, the reader stopped). The descriptor stays the app's. 0 is
 * accepted. */
JNIEXPORT void JNICALL
Java_io_github_sdnick484_xrdome_NativeBridge_poseClose(JNIEnv *env, jobject thiz, jlong p)
{
    (void)env;
    (void)thiz;
    xrd_pose_source_destroy(pose_of(p));
}

/* The glasses' display mode (XRD_DISPLAY_MODE_*), -1 on an error, -2 when the source has no
 * display-mode command (NativeBridge.MODE_ERROR and MODE_UNSUPPORTED). */
JNIEXPORT jint JNICALL
Java_io_github_sdnick484_xrdome_NativeBridge_displayMode(JNIEnv *env, jobject thiz, jlong p)
{
    (void)env;
    (void)thiz;
    if (!p)
        return -1;
    int mode = 0;
    int rc = xrd_pose_display_mode(pose_of(p), &mode);
    if (rc > 0)
        return -2;
    if (rc < 0) {
        __android_log_print(ANDROID_LOG_WARN, "xrdome", "display mode read failed: %s",
                            strerror(errno));
        return -1;
    }
    return mode;
}

/* xrd_pose_set_display_mode: 0 sent (a missing reply is tolerated), -1 an error, 1 not supported
 * by the source. */
JNIEXPORT jint JNICALL
Java_io_github_sdnick484_xrdome_NativeBridge_setDisplayMode(JNIEnv *env, jobject thiz, jlong p,
                                                            jint mode)
{
    (void)env;
    (void)thiz;
    if (!p)
        return -1;
    int rc = xrd_pose_set_display_mode(pose_of(p), (int)mode);
    if (rc < 0)
        __android_log_print(ANDROID_LOG_WARN, "xrdome", "display mode switch to 0x%x failed: %s",
                            (unsigned)mode, strerror(errno));
    return rc;
}
