#ifndef XRD_POSE_POSE_H
#define XRD_POSE_POSE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "math/quat.h"

typedef struct {
    xrd_quat q;
    uint64_t t_mono_ns;   /* CLOCK_MONOTONIC at receipt */
    uint32_t seq;
} xrd_pose;

typedef struct xrd_pose_source {
    const char *name;
    int  (*open)(struct xrd_pose_source *, const char *args);
    int  (*latest)(struct xrd_pose_source *, xrd_pose *out);  /* non-blocking */
    void (*close)(struct xrd_pose_source *);
    /* Optional, NULL when the glasses behind the backend have no display-mode
     * command: see xrd_pose_display_mode and xrd_pose_set_display_mode. */
    int  (*display_mode)(struct xrd_pose_source *, int *mode);
    int  (*set_display_mode)(struct xrd_pose_source *, int mode);
    /* Optional, NULL for a backend without a calibration: see
     * xrd_pose_calibrating. */
    bool (*calibrating)(const struct xrd_pose_source *);
} xrd_pose_source;

/* Display modes of the glasses, as xrd_pose_display_mode reports them and
 * xrd_pose_set_display_mode takes them: size and refresh rate together. The
 * values are the VITURE protocol's mode bytes; a backend whose glasses use
 * others maps them. A read may return a value outside this list (another
 * model's mode): callers leave such a mode alone. */
#define XRD_DISPLAY_MODE_1080 0x31        /* 1920x1080 at 60 Hz, 2D */
#define XRD_DISPLAY_MODE_SBS_3840 0x32    /* 3840x1080 at 60 Hz, side by side, 3D */
#define XRD_DISPLAY_MODE_1080_90 0x33     /* 1920x1080 at 90 Hz, 2D */
#define XRD_DISPLAY_MODE_1080_120 0x34    /* 1920x1080 at 120 Hz, 2D */
#define XRD_DISPLAY_MODE_SBS_3840_90 0x35 /* 3840x1080 at 90 Hz, side by side, 3D */

/* spec = "name" or "name:key=val,key=val". Names: "null", "udp-opentrack",
 * "viture-usb", "xreal-usb".
 * udp-opentrack keys: port (default 4242), yaw, pitch, roll (each 1 or -1,
 * default 1).
 * viture-usb keys: fd=N (a usbfs descriptor with interfaces 0 and 1 claimed,
 * as an Android app gets from UsbManager) or dev=/dev/bus/usb/BBB/DDD
 * (opened and claimed by the backend), and yaw, pitch, roll as above. Linux
 * and Android only; elsewhere it fails with "viture-usb: Linux and Android
 * only".
 * xreal-usb keys (XREAL Air 2 Pro): fd=N (interfaces 3 and 4 claimed) or
 * dev=/dev/bus/usb/BBB/DDD as above, and the endpoints, which have no
 * defaults: imu_in, mcu_in, mcu_out, and imu_out when the IMU interface has
 * an interrupt OUT endpoint (0xNN or decimal); yaw, pitch, roll as above.
 * Linux and Android only, as viture-usb. Open takes 1 to 5 s (it reads the
 * glasses' config). Its display modes map to the values below as
 * pose/xreal_proto.h says.
 * Allocates the backend, calls open(); returns NULL with err set on
 * failure. */
xrd_pose_source *xrd_pose_source_create(const char *spec, char *err, size_t errlen);

/* Calls close() and frees. NULL is accepted. */
void xrd_pose_source_destroy(xrd_pose_source *s);

/* latest(): 0 and *out filled once at least one sample has arrived, 1 if none. */

/* Datagrams rejected by the parser so far; 0 for other backends or NULL. */
uint32_t xrd_pose_udp_dropped(const xrd_pose_source *s);

/* viture-usb packets rejected by xrd_viture_parse (bad header, length or
 * CRC) or carrying no usable angles; 0 for other backends or NULL. */
uint32_t xrd_pose_viture_dropped(const xrd_pose_source *s);

/* xreal-usb reports rejected (a command reply with a bad CRC, an IMU packet
 * that cannot be used); 0 for other backends or NULL. */
uint32_t xrd_pose_xreal_dropped(const xrd_pose_source *s);

/* true while the backend calibrates (xreal-usb: from open until the glasses
 * have lain still for 5 s; the view holds its heading meanwhile), false once
 * done, for a backend without a calibration, or NULL. Non-blocking; not
 * concurrently with destroy. */
bool xrd_pose_calibrating(const xrd_pose_source *s);

/* The glasses' display mode, through the backend's USB control channel.
 * 0 with *mode set, -1 on an error (errno: EBADF when the source is not open,
 * ETIMEDOUT when the glasses did not answer, EIO on an error status), 1 when
 * this backend has no display-mode command (null, udp-opentrack). viture-usb:
 * the glasses may ignore a read right after a switch while their display
 * re-clocks; it then reports the mode last asked for. Blocks up to about 1 s:
 * call it off the UI and render threads, never concurrently with destroy. */
int xrd_pose_display_mode(xrd_pose_source *s, int *mode);

/* Switches the glasses to mode (one of the XRD_DISPLAY_MODE_* values). 0 when
 * the command was sent and not refused (a missing reply is tolerated: the
 * display re-clocks, so whether it took is seen when the new display mode
 * appears), -1 on an error (errno: EINVAL for another mode, nothing sent;
 * EBADF, EIO as above), 1 when this backend has none. Blocks up to about 1 s,
 * with the same threading rule as xrd_pose_display_mode. */
int xrd_pose_set_display_mode(xrd_pose_source *s, int mode);

#endif
