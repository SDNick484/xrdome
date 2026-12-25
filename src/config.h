#ifndef XRD_CONFIG_H
#define XRD_CONFIG_H

#include <stdbool.h>
#include <stddef.h>

#include "render/projection.h"
#include "render/renderer_gl.h"
#include "store/filestate.h"
#include "video/player_mpv.h"

enum { XRD_WINDOW_EYE_BOTH = 0, XRD_WINDOW_EYE_LEFT, XRD_WINDOW_EYE_RIGHT };
#define XRD_WINDOW_MIN 16
#define XRD_WINDOW_MAX 8192

typedef struct {
    char file[4096];       /* "" with --capture */
    char capture[256];     /* --capture pick|TITLE|0xID: show this live window instead of a file
                              (xrd_cap_parse accepts it); "" = off */
    char pose[128];        /* default "udp-opentrack:port=4242" */
    char output[64];       /* default "auto" */
    char device[32];       /* default "viture-pro" */
    float fov_diag;        /* from [device.<name>], default 43.0 */
    float zoom;            /* default 1.0 */
    xrd_layout layout;     /* default XRD_LAYOUT_SBS_LR; valid when !layout_auto */
    float content_hfov;    /* --content-fov HxV (degrees the video covers), default 180 */
    float content_vfov;    /* default 180 */
    bool require_hwdec;    /* exit 1 unless mpv decodes zero-copy (xrd_hwdec_is_zero_copy) */
    char hwdec[32];        /* --hwdec, [general] hwdec: mpv hwdec; "" = the platform's
                              default (xrd_platform_default_hwdec) */
    bool windowed;         /* development: skip the 3840x1080 check, 1280x360 window */
    int window_w, window_h; /* --window-size WxH: the --windowed window's size; 0 = default.
                               Implies --windowed */
    int window_eye;        /* --window-eye both|left|right: XRD_WINDOW_EYE_*; one eye fills
                              the window instead of both side by side. Implies --windowed */
    bool sbs_switch;       /* --sbs-switch auto|off, [general] sbs_switch; default auto (true):
                              ask XRLinuxDriver to switch 1080p glasses to SBS at start */
    char timing_log[4096]; /* empty = off */
    bool sync_after_swap;  /* diagnostic: glFinish() right after the swap */
    char mpv_profile[32];  /* --mpv-profile; default "fast"; "default" = apply no profile */
    char mpv_opts[16][256]; /* --mpv-opt KEY=VALUE, in order */
    int mpv_opt_count;
    char mpv_log[8];       /* --mpv-log LEVEL; default "warn"; "no" = none */
    char mpv_scale[32];    /* --mpv-scale NAME, [general] mpv_scale: mpv's scaler for an
                              enlarged flat picture; "" = off (default) */
    float convergence;     /* --convergence DEG, -5 .. 5, default 0 */
    xrd_filter filter;     /* --filter (xrd_value_filter names), default bicubic */
    xrd_fbo_format fbo_format; /* --fbo-format rgb10|rgba8, default rgb10 */
    bool dither;           /* --dither on|off, default on */
    bool deband;           /* --deband on|off, [general] deband; default off; set on mpv at open */
    float sharpen;         /* --sharpen S, [general] sharpen: 0 (off, default) to XRD_SHARPEN_MAX */
    unsigned explicit_flags; /* XRD_SET_ZOOM|LAYOUT|CONTENT_FOV|CONVERGENCE|PROJ|PACKING|ZOOM_MODE given on the command line */
    bool no_memory;        /* --no-memory */
    bool forget;           /* --forget */
    bool resume;           /* --resume / --no-resume, [general] resume; default false */
    bool proj_auto;        /* --proj auto (default true) */
    xrd_proj proj;         /* valid when !proj_auto */
    bool layout_auto;      /* --layout auto (default true); layout valid when false */
    xrd_packing packing;   /* --packing auto|half|full, default AUTO */
    xrd_zoom_mode zoom_mode; /* --zoom-mode, default XRD_ZOOM_SCREEN */
    float zoom_default;    /* VR180 zoom from device and ini, before --zoom */
    float flat_zoom;       /* [device.X] flat_zoom, default 1.5 */
    bool screen_locked;    /* --screen fixed|locked, [general] screen */
    float screen_curve;    /* --screen-curve off|R, [general] screen_curve: 0 = off (default),
                              else the radius, XRD_SCREEN_CURVE_MIN..MAX */
    bool mipmap;           /* --mipmap on|off, default on */
    char ffprobe[256];     /* [general] ffprobe, default "ffprobe" */
    char depth_helper[256]; /* --depth-helper, [general] depth_helper: the program started as
                              "<it> depth serve" for photo depth; default "xrdome-tools";
                              "" = off (neither started nor asked) */
    /* development only (smoke test), not documented: */
    int frames;            /* --frames N: exit 0 after N presented frames
                              once a video frame has been rendered; 0 = off */
    bool mipmap_force;     /* --mipmap-force: mipmaps and trilinear sampling always on */
    bool capture_copy;     /* --capture-copy: --capture copies pixels through the CPU even where
                              the direct import works */
    bool mipmap_check;     /* --mipmap-check: exit 1 if a trilinear draw would sample a
                              chain not regenerated for the frame in the texture */
    char dump_frame[4096]; /* --dump-frame PATH: PPM of the last frame; needs --frames */
    char press[256];       /* --press KEYS: SDL key names, comma separated, pressed one by one
                              XRD_PRESS_GAP frames apart; needs --frames */
} xrd_config;

void xrd_config_defaults(xrd_config *c);

/* Writes $XDG_CONFIG_HOME/xrdome/config.ini into buf, or, when
 * XDG_CONFIG_HOME is unset, empty or not absolute,
 * $HOME/.config/xrdome/config.ini (Windows: %APPDATA%\xrdome\config.ini;
 * xrd_platform_user_path). Returns 0, or -1 when HOME (Windows: the known
 * folder) is also unavailable, or the path does not fit in len bytes. */
int xrd_config_default_path(char *buf, size_t len);

/* Reads [general] and [device.<c->device>] from the ini at path.
 * Returns 0 on success or when the file does not exist, -1 on a bad value
 * (message in err, naming the key). */
int xrd_config_load_ini(xrd_config *c, const char *path, char *err, size_t errlen);

/* Applies command-line flags on top of *c. Returns 0, or -1 with a message in
 * err. Safe to call repeatedly in one process. */
int xrd_config_parse_args(xrd_config *c, int argc, char **argv, char *err, size_t errlen);

/* Full load: defaults, built-in device FOV, ini (may be NULL), then flags, so
 * flags win. Fails if the device is neither built in nor in the ini. */
int xrd_config_load(xrd_config *c, const char *ini_path, int argc, char **argv,
                    char *err, size_t errlen);

#endif
