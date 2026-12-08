#ifndef XRD_POSE_XREAL_PROTO_H
#define XRD_POSE_XREAL_PROTO_H

/* The XREAL Air family's USB protocol (checked on the Air 2 Pro, 3318:0432),
 * as badicsalex/ar-drivers-rs src/nreal_air.rs has it (MIT; it credits
 * thejackimonster's nrealAirLinuxDriver), plus xrdome's own gyro calibration
 * and orientation filter. See xreal_proto.c for the notice and credit and
 * docs/licence.md. Pure functions: no I/O here. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "math/quat.h"

/* The glasses: vendor and product ids, interfaces (64-byte HID reports; on
 * usbfs the interrupt endpoints, no report-id byte). The endpoints are not
 * fixed here: the app (or the spec string) names them. */
#define XRD_XREAL_VID 0x3318
#define XRD_XREAL_PID_AIR2PRO 0x0432
#define XRD_XREAL_IF_IMU 3
#define XRD_XREAL_IF_MCU 4
#define XRD_XREAL_REPORT 64

/* IMU interface commands: head 0xAA, CRC-32 (LE) at 1, length (LE) at 5
 * (data length + 3), command id at 7, data from 8. */
#define XRD_XREAL_IMU_HEAD 0xAA
#define XRD_XREAL_CMD_STREAM 0x19     /* data [1] on, [0] off */
#define XRD_XREAL_CMD_CONFIG_LEN 0x14 /* reply data: u32 LE, the config's length */
#define XRD_XREAL_CMD_CONFIG_PART 0x15 /* reply data: the next part of the JSON */
#define XRD_XREAL_IMU_MAX_DATA (XRD_XREAL_REPORT - 8) /* 56 */

/* MCU interface commands: head 0xFD, CRC-32 (LE) at 1, length (LE) at 5
 * (data length + 17), request id u32 at 7, timestamp u32 at 11, command id
 * u16 at 15, 5 reserved bytes, data from 22. */
#define XRD_XREAL_MCU_HEAD 0xFD
#define XRD_XREAL_MCU_GET_MODE 0x07 /* reply data: status, mode */
#define XRD_XREAL_MCU_SET_MODE 0x08 /* data [mode]; reply data[0] 0 = success */
#define XRD_XREAL_MCU_MAX_DATA (XRD_XREAL_REPORT - 22) /* 42 */

/* The glasses' display modes (the byte of GET and SET). */
#define XRD_XREAL_MODE_MIRROR_60 1
#define XRD_XREAL_MODE_SBS_60 3
#define XRD_XREAL_MODE_SBS_72 4
#define XRD_XREAL_MODE_MIRROR_72 5
#define XRD_XREAL_MODE_HALF_SBS_60 8
#define XRD_XREAL_MODE_SBS_90 9
#define XRD_XREAL_MODE_MIRROR_90 10
#define XRD_XREAL_MODE_MIRROR_120 11

/* A mode with no XRD_DISPLAY_MODE_* value (SBS 72 Hz, mirror 72 Hz,
 * half-SBS 60 Hz) is reported as this, outside the VITURE byte range, so
 * that the app can still restore it after playback. */
#define XRD_XREAL_DISPLAY_MODE_OTHER(m) (0x100 | (m))

/* CRC-32 as zlib computes it (IEEE, reflected, polynomial 0xEDB88320,
 * initial value and final xor 0xFFFFFFFF). */
uint32_t xrd_xreal_crc32(const uint8_t *p, size_t n);

/* Builds an IMU-interface command in out (always 64 bytes, zero-padded).
 * Returns 64, or 0 if len > 56. data may be NULL when len is 0. */
size_t xrd_xreal_imu_cmd(uint8_t cmd_id, const uint8_t *data, uint16_t len, uint8_t out[64]);

/* An IMU-interface reply (head 0xAA). data points into the parsed buffer. */
typedef struct {
    uint8_t cmd_id;
    uint16_t len; /* data bytes: the length field minus 3 */
    const uint8_t *data;
} xrd_xreal_imu_reply;

/* false for a head other than 0xAA, a buffer shorter than 8 bytes, a length
 * field below 3 or reaching past the buffer, or a CRC mismatch. */
bool xrd_xreal_parse_imu_reply(const uint8_t *buf, size_t len, xrd_xreal_imu_reply *out);

/* Builds an MCU command in out (64 bytes, zero-padded), timestamp 0. Returns
 * 64, or 0 if len > 42. */
size_t xrd_xreal_mcu_cmd(uint16_t cmd_id, uint32_t request_id, const uint8_t *data, uint16_t len,
                         uint8_t out[64]);

/* An MCU frame (head 0xFD): a reply or an event (key press 0x6C05, ...). */
typedef struct {
    uint32_t request_id;
    uint32_t timestamp;
    uint16_t cmd_id;
    uint16_t len; /* data bytes: the length field minus 17 */
    const uint8_t *data;
} xrd_xreal_mcu_msg;

/* false for a head other than 0xFD, a buffer shorter than 22 bytes, a length
 * field below 17 or reaching past the buffer, or a CRC mismatch. */
bool xrd_xreal_parse_mcu(const uint8_t *buf, size_t len, xrd_xreal_mcu_msg *out);

/* Factory biases from the glasses' config JSON (IMU.device_1.accel_bias,
 * m/s^2, and gyro_bias, rad/s), applied as ar-drivers-rs applies them. */
typedef struct {
    float accel[3];
    float gyro[3];
} xrd_xreal_bias;

/* Finds IMU.device_1.accel_bias and gyro_bias (arrays of 3 numbers) in the
 * config JSON. false (and *out untouched) if either is missing or the text
 * is not well-formed where it is read. Bounded: never reads past len, nests
 * at most 32 deep. */
bool xrd_xreal_config_bias(const char *json, size_t len, xrd_xreal_bias *out);

/* One IMU sample in xrdome's GL axes (+x right, +y up, +z back), the axes
 * ar-drivers-rs gives (its parse_report: x = -raw x, y = raw z, z = raw y;
 * up reads (0, +9.81, 0) at rest, turning left is +y). */
typedef struct {
    uint64_t ts_ns;  /* the device's timestamp (u64 LE at 4) */
    float gyro[3];   /* rad/s */
    float accel[3];  /* m/s^2 */
} xrd_xreal_sample;

/* Parses an IMU data packet (starting 01 02): gyro multiplier u16 at 12,
 * divisor u32 at 14, x y z i24 LE at 18; accelerometer the same at 27, 29
 * and 33; units deg/s and g before scaling. bias may be NULL. Returns 1 for a
 * sample, 0 for a report that is not a data packet (a command reply), -1 for
 * a data packet that cannot be used (too short, a zero divisor). */
int xrd_xreal_parse_sample(const uint8_t *buf, size_t len, const xrd_xreal_bias *bias,
                           xrd_xreal_sample *out);

/* XREAL mode byte to an XRD_DISPLAY_MODE_* value (pose.h): mirror 60, 90
 * and 120 Hz to the 1920x1080 values, SBS 60 and 90 Hz to the 3840x1080 ones;
 * any other byte to XRD_XREAL_DISPLAY_MODE_OTHER(m). */
int xrd_xreal_mode_to_display(int xreal_mode);
/* The inverse: the XREAL byte to send, or -1 for a value that names no known
 * XREAL mode (nothing may be sent then). */
int xrd_xreal_mode_from_display(int display_mode);

/* Gyro calibration and orientation, xrdome's own (not from ar-drivers-rs,
 * which stops at the raw samples).
 *
 * Calibration: the gyro's offset is the mean over calib_ns of device time
 * during which the glasses lie still. The window is cut into blocks of
 * calib_ns / 10 (10 to 250 ms); a block whose mean rate is over 5 deg/s (a
 * turn, not an offset) or differs from the window's mean so far by more than
 * 4 deg/s on an axis, whose gravity direction turned by more than 2 degrees
 * from the first block's, whose |accel| is off 1 g by more than 0.1 g, or
 * holding one sample more than 20 deg/s from the window's mean, restarts the
 * window. (On a desk the Air 2 Pro's 40 ms means wandered by up to 4 deg/s,
 * H6's capture.) Until it completes the pose is the tilt of the
 * smoothed accelerometer, heading 0.
 *
 * Then: the gyro (less its offset) is integrated over the device's
 * timestamps (a step under 0 or over 50 ms is not integrated), with a
 * proportional pull of the estimated gravity toward the accelerometer
 * (gain 0.5 rad/s per unit error) while |accel| is within 0.1 g of 1 g. The
 * heading starts at 0 and drifts with what is left of the offset: there is
 * no magnetometer here. */
typedef struct {
    uint64_t calib_ns, block_ns;
    bool calibrating;
    bool have_ts;
    uint64_t last_ts;
    float acc_lp[3];  /* smoothed accelerometer */
    bool have_acc_lp;
    /* calibration window */
    bool in_window;
    uint64_t win_start, block_start;
    int nblocks;
    double win_g[3], win_a[3];
    uint32_t win_n;
    double blk_g[3], blk_a[3];
    uint32_t blk_n;
    bool blk_moved;
    float ref_g[3], ref_a[3]; /* the window's mean rate, its first block's accel */
    float gyro_offset[3];
    xrd_quat q;
} xrd_xreal_fusion;

void xrd_xreal_fusion_init(xrd_xreal_fusion *f, uint64_t calib_ns);
void xrd_xreal_fusion_update(xrd_xreal_fusion *f, const xrd_xreal_sample *s);
bool xrd_xreal_fusion_calibrating(const xrd_xreal_fusion *f);
/* World-from-head, GL axes; identity before the first sample. */
xrd_quat xrd_xreal_fusion_pose(const xrd_xreal_fusion *f);

/* The spec string's yaw, pitch and roll signs (each 1 or -1) applied to q's
 * angles in xrd_quat_from_ypr_deg's order (q = Ry(yaw) Rx(pitch) Rz(roll)).
 * All +1 returns q unchanged. */
xrd_quat xrd_xreal_apply_signs(xrd_quat q, float yaw, float pitch, float roll);

#endif
