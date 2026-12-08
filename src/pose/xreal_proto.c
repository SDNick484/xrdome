/* The XREAL Air family's USB protocol: frames, CRC, IMU samples, the config
 * biases, display modes; then xrdome's own gyro calibration and orientation
 * filter.
 *
 * The protocol facts (interfaces, the 0xAA and 0xFD frames and their CRC-32,
 * the stream, config and display-mode commands, the mode bytes, the IMU data
 * layout with its scaling, the axis order and signs, and where the config
 * keeps the biases) are from src/nreal_air.rs and src/util.rs of
 * badicsalex/ar-drivers-rs, https://github.com/badicsalex/ar-drivers-rs
 * (commit 56bfa48), whose file says it is based on thejackimonster's
 * nrealAirLinuxDriver, https://gitlab.com/TheJackiMonster/nrealAirLinuxDriver.
 * Written for xrdome in C from those facts: a bitwise CRC instead of the
 * table, explicit little-endian access, parsers that check the CRC and the
 * lengths, which the crate leaves as a TODO. They were checked on an Air 2 Pro
 * through Windows HID on 2026-12-07 (docs/STATUS.md, H6). The calibration
 * and the filter below are not from the crate (it stops at raw samples). See
 * docs/licence.md.
 *
 * The protocol reading this file follows is under the MIT licence:
 *
 * MIT License
 *
 * Copyright (c) 2023 Alex Badics
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#include "pose/xreal_proto.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "pose/pose.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* IMU-interface frame. */
#define IMU_OFF_LEN 5
#define IMU_OFF_CMD 7
#define IMU_OFF_DATA 8
#define IMU_LEN_MIN 3 /* the length field: command id, the length itself, data */
/* MCU frame. */
#define MCU_OFF_LEN 5
#define MCU_OFF_REQ 7
#define MCU_OFF_TS 11
#define MCU_OFF_CMD 15
#define MCU_OFF_DATA 22
#define MCU_LEN_MIN 17
/* IMU data packet. */
#define SAMPLE_OFF_TS 4
#define SAMPLE_OFF_GYRO 12
#define SAMPLE_OFF_ACC 27
#define SAMPLE_LEN 42 /* through the accelerometer's z */
#define STANDARD_G 9.81 /* the crate's g */

/* The display modes beyond pose.h's two, as the VITURE bytes name them
 * (1920x1080 at 90 and 120 Hz, 3840x1080 at 90 Hz). */
#define DISPLAY_1080_90 0x33
#define DISPLAY_1080_120 0x34
#define DISPLAY_SBS_90 0x35

static uint16_t get_le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t get_le64(const uint8_t *p)
{
    return (uint64_t)get_le32(p) | ((uint64_t)get_le32(p + 4) << 32);
}

static int32_t get_le24s(const uint8_t *p)
{
    uint32_t v = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
    return (v & 0x800000u) ? (int32_t)(v | 0xFF000000u) : (int32_t)v;
}

static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static void put_le32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)((v >> (8 * i)) & 0xFFu);
}

uint32_t xrd_xreal_crc32(const uint8_t *p, size_t n)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int b = 0; b < 8; b++)
            crc = (crc & 1u) ? (crc >> 1) ^ 0xEDB88320u : crc >> 1;
    }
    return crc ^ 0xFFFFFFFFu;
}

size_t xrd_xreal_imu_cmd(uint8_t cmd_id, const uint8_t *data, uint16_t len, uint8_t out[64])
{
    if (len > XRD_XREAL_IMU_MAX_DATA || (len > 0 && !data))
        return 0;
    memset(out, 0, XRD_XREAL_REPORT);
    out[0] = XRD_XREAL_IMU_HEAD;
    uint16_t field = (uint16_t)(len + IMU_LEN_MIN);
    put_le16(out + IMU_OFF_LEN, field);
    out[IMU_OFF_CMD] = cmd_id;
    if (len > 0)
        memcpy(out + IMU_OFF_DATA, data, len);
    put_le32(out + 1, xrd_xreal_crc32(out + IMU_OFF_LEN, field));
    return XRD_XREAL_REPORT;
}

bool xrd_xreal_parse_imu_reply(const uint8_t *buf, size_t len, xrd_xreal_imu_reply *out)
{
    if (!buf || len < IMU_OFF_DATA || buf[0] != XRD_XREAL_IMU_HEAD)
        return false;
    uint16_t field = get_le16(buf + IMU_OFF_LEN);
    if (field < IMU_LEN_MIN || (size_t)IMU_OFF_LEN + field > len)
        return false;
    if (xrd_xreal_crc32(buf + IMU_OFF_LEN, field) != get_le32(buf + 1))
        return false;
    if (out) {
        out->cmd_id = buf[IMU_OFF_CMD];
        out->len = (uint16_t)(field - IMU_LEN_MIN);
        out->data = buf + IMU_OFF_DATA;
    }
    return true;
}

size_t xrd_xreal_mcu_cmd(uint16_t cmd_id, uint32_t request_id, const uint8_t *data, uint16_t len,
                         uint8_t out[64])
{
    if (len > XRD_XREAL_MCU_MAX_DATA || (len > 0 && !data))
        return 0;
    memset(out, 0, XRD_XREAL_REPORT);
    out[0] = XRD_XREAL_MCU_HEAD;
    uint16_t field = (uint16_t)(len + MCU_LEN_MIN);
    put_le16(out + MCU_OFF_LEN, field);
    put_le32(out + MCU_OFF_REQ, request_id);
    put_le16(out + MCU_OFF_CMD, cmd_id);
    if (len > 0)
        memcpy(out + MCU_OFF_DATA, data, len);
    put_le32(out + 1, xrd_xreal_crc32(out + MCU_OFF_LEN, field));
    return XRD_XREAL_REPORT;
}

bool xrd_xreal_parse_mcu(const uint8_t *buf, size_t len, xrd_xreal_mcu_msg *out)
{
    if (!buf || len < MCU_OFF_DATA || buf[0] != XRD_XREAL_MCU_HEAD)
        return false;
    uint16_t field = get_le16(buf + MCU_OFF_LEN);
    if (field < MCU_LEN_MIN || (size_t)MCU_OFF_LEN + field > len)
        return false;
    if (xrd_xreal_crc32(buf + MCU_OFF_LEN, field) != get_le32(buf + 1))
        return false;
    if (out) {
        out->request_id = get_le32(buf + MCU_OFF_REQ);
        out->timestamp = get_le32(buf + MCU_OFF_TS);
        out->cmd_id = get_le16(buf + MCU_OFF_CMD);
        out->len = (uint16_t)(field - MCU_LEN_MIN);
        out->data = buf + MCU_OFF_DATA;
    }
    return true;
}

/* ---- The config JSON: just enough of a reader to find two arrays. ---- */

typedef struct {
    const char *p, *end;
    int depth;
} json_rd;

#define JSON_MAX_DEPTH 32

static void json_ws(json_rd *j)
{
    while (j->p < j->end && (*j->p == ' ' || *j->p == '\t' || *j->p == '\n' || *j->p == '\r'))
        j->p++;
}

/* At '"': moves past the closing quote. *s and *n give the raw contents
 * (escapes left as they are). */
static bool json_string(json_rd *j, const char **s, size_t *n)
{
    if (j->p >= j->end || *j->p != '"')
        return false;
    const char *start = ++j->p;
    while (j->p < j->end && *j->p != '"') {
        if (*j->p == '\\') {
            if (++j->p >= j->end)
                return false;
        }
        j->p++;
    }
    if (j->p >= j->end)
        return false;
    if (s)
        *s = start;
    if (n)
        *n = (size_t)(j->p - start);
    j->p++;
    return true;
}

static bool json_number(json_rd *j, double *out)
{
    char tmp[64];
    size_t n = 0;
    while (j->p + n < j->end && n < sizeof tmp - 1 &&
           strchr("+-0123456789.eE", j->p[n]) != NULL && j->p[n] != '\0')
        n++;
    if (n == 0 || n >= sizeof tmp - 1)
        return false;
    memcpy(tmp, j->p, n);
    tmp[n] = '\0';
    char *endp;
    double v = strtod(tmp, &endp);
    if (endp != tmp + n || !isfinite(v))
        return false;
    j->p += n;
    if (out)
        *out = v;
    return true;
}

static bool json_skip(json_rd *j);

/* At '{' or '[': skips the whole container. */
static bool json_skip_container(json_rd *j)
{
    char close = *j->p == '{' ? '}' : ']';
    bool object = close == '}';
    if (++j->depth > JSON_MAX_DEPTH)
        return false;
    j->p++;
    json_ws(j);
    if (j->p < j->end && *j->p == close) {
        j->p++;
        j->depth--;
        return true;
    }
    for (;;) {
        if (object) {
            json_ws(j);
            if (!json_string(j, NULL, NULL))
                return false;
            json_ws(j);
            if (j->p >= j->end || *j->p != ':')
                return false;
            j->p++;
        }
        if (!json_skip(j))
            return false;
        json_ws(j);
        if (j->p >= j->end)
            return false;
        if (*j->p == ',') {
            j->p++;
            continue;
        }
        if (*j->p != close)
            return false;
        j->p++;
        j->depth--;
        return true;
    }
}

static bool json_skip(json_rd *j)
{
    json_ws(j);
    if (j->p >= j->end)
        return false;
    char c = *j->p;
    if (c == '{' || c == '[')
        return json_skip_container(j);
    if (c == '"')
        return json_string(j, NULL, NULL);
    static const char *const lits[] = {"true", "false", "null"};
    for (size_t i = 0; i < 3; i++) {
        size_t n = strlen(lits[i]);
        if ((size_t)(j->end - j->p) >= n && memcmp(j->p, lits[i], n) == 0) {
            j->p += n;
            return true;
        }
    }
    return json_number(j, NULL);
}

/* At an object: leaves j at the value of key and returns true, or false if
 * the object has no such key (or is malformed). */
static bool json_find(json_rd *j, const char *key)
{
    json_ws(j);
    if (j->p >= j->end || *j->p != '{')
        return false;
    j->p++;
    size_t klen = strlen(key);
    for (;;) {
        json_ws(j);
        if (j->p < j->end && *j->p == '}')
            return false;
        const char *s;
        size_t n;
        if (!json_string(j, &s, &n))
            return false;
        json_ws(j);
        if (j->p >= j->end || *j->p != ':')
            return false;
        j->p++;
        json_ws(j);
        if (n == klen && memcmp(s, key, n) == 0)
            return true;
        if (!json_skip(j))
            return false;
        json_ws(j);
        if (j->p >= j->end || *j->p != ',')
            return false;
        j->p++;
    }
}

static bool json_vec3(json_rd *j, float out[3])
{
    json_ws(j);
    if (j->p >= j->end || *j->p != '[')
        return false;
    j->p++;
    for (int i = 0; i < 3; i++) {
        json_ws(j);
        double v;
        if (!json_number(j, &v))
            return false;
        out[i] = (float)v;
        json_ws(j);
        if (j->p >= j->end || *j->p != (i < 2 ? ',' : ']'))
            return false;
        j->p++;
    }
    return true;
}

static bool device_vec3(const char *json, size_t len, const char *key, float out[3])
{
    json_rd j = {json, json + len, 0};
    return json_find(&j, "IMU") && json_find(&j, "device_1") && json_find(&j, key) &&
           json_vec3(&j, out);
}

bool xrd_xreal_config_bias(const char *json, size_t len, xrd_xreal_bias *out)
{
    if (!json || !out)
        return false;
    xrd_xreal_bias b;
    if (!device_vec3(json, len, "accel_bias", b.accel) ||
        !device_vec3(json, len, "gyro_bias", b.gyro))
        return false;
    *out = b;
    return true;
}

/* ---- Samples ---- */

int xrd_xreal_parse_sample(const uint8_t *buf, size_t len, const xrd_xreal_bias *bias,
                           xrd_xreal_sample *out)
{
    if (!buf || len < 2 || buf[0] != 0x01 || buf[1] != 0x02)
        return 0;
    if (len < SAMPLE_LEN)
        return -1;
    double gmul = get_le16(buf + SAMPLE_OFF_GYRO);
    double gdiv = get_le32(buf + SAMPLE_OFF_GYRO + 2);
    double amul = get_le16(buf + SAMPLE_OFF_ACC);
    double adiv = get_le32(buf + SAMPLE_OFF_ACC + 2);
    if (gdiv == 0 || adiv == 0)
        return -1;
    double g[3], a[3];
    for (int i = 0; i < 3; i++) {
        g[i] = get_le24s(buf + SAMPLE_OFF_GYRO + 6 + 3 * i) * gmul / gdiv * (M_PI / 180.0);
        a[i] = get_le24s(buf + SAMPLE_OFF_ACC + 6 + 3 * i) * amul / adiv * STANDARD_G;
    }
    static const xrd_xreal_bias zero;
    const xrd_xreal_bias *bb = bias ? bias : &zero;
    /* The crate's mapping and its bias signs ("the bias fields do not
     * correspond to the raw fields, but ... this looks like the correct
     * zero"). */
    out->ts_ns = get_le64(buf + SAMPLE_OFF_TS);
    out->gyro[0] = (float)(-g[0] - bb->gyro[0]);
    out->gyro[1] = (float)(g[2] + bb->gyro[1]);
    out->gyro[2] = (float)(g[1] + bb->gyro[2]);
    out->accel[0] = (float)(-a[0] - bb->accel[0]);
    out->accel[1] = (float)(a[2] + bb->accel[1]);
    out->accel[2] = (float)(a[1] + bb->accel[2]);
    for (int i = 0; i < 3; i++)
        if (!isfinite(out->gyro[i]) || !isfinite(out->accel[i]))
            return -1;
    return 1;
}

/* ---- Display modes ---- */

int xrd_xreal_mode_to_display(int m)
{
    switch (m) {
    case XRD_XREAL_MODE_MIRROR_60: return XRD_DISPLAY_MODE_1080;
    case XRD_XREAL_MODE_SBS_60: return XRD_DISPLAY_MODE_SBS_3840;
    case XRD_XREAL_MODE_MIRROR_90: return DISPLAY_1080_90;
    case XRD_XREAL_MODE_MIRROR_120: return DISPLAY_1080_120;
    case XRD_XREAL_MODE_SBS_90: return DISPLAY_SBS_90;
    default: return XRD_XREAL_DISPLAY_MODE_OTHER(m & 0xFF);
    }
}

int xrd_xreal_mode_from_display(int d)
{
    switch (d) {
    case XRD_DISPLAY_MODE_1080: return XRD_XREAL_MODE_MIRROR_60;
    case XRD_DISPLAY_MODE_SBS_3840: return XRD_XREAL_MODE_SBS_60;
    case DISPLAY_1080_90: return XRD_XREAL_MODE_MIRROR_90;
    case DISPLAY_1080_120: return XRD_XREAL_MODE_MIRROR_120;
    case DISPLAY_SBS_90: return XRD_XREAL_MODE_SBS_90;
    case XRD_XREAL_DISPLAY_MODE_OTHER(XRD_XREAL_MODE_SBS_72): return XRD_XREAL_MODE_SBS_72;
    case XRD_XREAL_DISPLAY_MODE_OTHER(XRD_XREAL_MODE_MIRROR_72): return XRD_XREAL_MODE_MIRROR_72;
    case XRD_XREAL_DISPLAY_MODE_OTHER(XRD_XREAL_MODE_HALF_SBS_60):
        return XRD_XREAL_MODE_HALF_SBS_60;
    default: return -1;
    }
}

/* ---- Calibration and orientation (xrdome's own) ---- */

#define BLOCK_MIN_NS 10000000ull   /* 10 ms */
#define BLOCK_MAX_NS 250000000ull  /* 250 ms */
#define STILL_BLOCK_RATE 0.06981317f  /* 4 deg/s */
#define STILL_SAMPLE_RATE 0.34906585f /* 20 deg/s */
#define STILL_MAX_RATE 0.08726646f    /* 5 deg/s: more is a turn, not an offset */
#define SAMPLE_NS 1000000ull          /* the packets' spacing, about 1 ms */
#define STILL_TILT_COS 0.99939083f    /* cos 2 deg */
#define STILL_G_TOL 0.981f            /* 0.1 g */
#define MAX_STEP_NS 50000000ull       /* 50 ms */
#define KP 0.5f                       /* rad/s per unit of gravity error */
#define ACC_LP_ALPHA 0.02f            /* about 50 samples, 50 ms at 1 kHz */

static float norm3(const float v[3])
{
    return sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

/* Heading 0, tilted so that the body's measured up (a) maps to world +y:
 * q = Rx(pitch) Rz(roll) with a = (cos p sin r, cos p cos r, -sin p). */
static xrd_quat tilt_from_accel(const float a[3])
{
    float n = norm3(a);
    if (!(n > 0))
        return XRD_QUAT_IDENTITY;
    float u[3] = {a[0] / n, a[1] / n, a[2] / n};
    double pitch = atan2(-(double)u[2], sqrt((double)u[0] * u[0] + (double)u[1] * u[1]));
    double roll = atan2((double)u[0], (double)u[1]);
    return xrd_quat_normalize(xrd_quat_from_ypr_deg(0, pitch * 180.0 / M_PI, roll * 180.0 / M_PI));
}

void xrd_xreal_fusion_init(xrd_xreal_fusion *f, uint64_t calib_ns)
{
    memset(f, 0, sizeof *f);
    f->calib_ns = calib_ns;
    uint64_t blk = calib_ns / 10;
    f->block_ns = blk < BLOCK_MIN_NS ? BLOCK_MIN_NS : blk > BLOCK_MAX_NS ? BLOCK_MAX_NS : blk;
    f->calibrating = true;
    f->q = XRD_QUAT_IDENTITY;
}

bool xrd_xreal_fusion_calibrating(const xrd_xreal_fusion *f)
{
    return f->calibrating;
}

xrd_quat xrd_xreal_fusion_pose(const xrd_xreal_fusion *f)
{
    return f->q;
}

static void window_restart(xrd_xreal_fusion *f)
{
    f->in_window = false;
}

static void window_add_sample(xrd_xreal_fusion *f, const xrd_xreal_sample *s)
{
    if (!f->in_window) {
        f->in_window = true;
        f->win_start = s->ts_ns;
        f->nblocks = 0;
        f->win_n = 0;
        f->blk_n = 0;
        f->blk_moved = false;
        for (int i = 0; i < 3; i++)
            f->win_g[i] = f->win_a[i] = f->blk_g[i] = f->blk_a[i] = 0;
    }
    if (f->nblocks > 0) {
        for (int i = 0; i < 3; i++)
            if (fabsf(s->gyro[i] - f->ref_g[i]) > STILL_SAMPLE_RATE)
                f->blk_moved = true;
    }
    if (f->blk_n == 0)
        f->block_start = s->ts_ns;
    for (int i = 0; i < 3; i++) {
        f->blk_g[i] += s->gyro[i];
        f->blk_a[i] += s->accel[i];
    }
    f->blk_n++;
    /* A block spans block_ns counting its last sample's period. */
    if (s->ts_ns - f->block_start + SAMPLE_NS < f->block_ns)
        return;

    /* A block is complete: is it still, next to the first? */
    float g[3], a[3];
    for (int i = 0; i < 3; i++) {
        g[i] = (float)(f->blk_g[i] / f->blk_n);
        a[i] = (float)(f->blk_a[i] / f->blk_n);
    }
    float an = norm3(a);
    bool still = !f->blk_moved && fabsf(an - (float)STANDARD_G) <= STILL_G_TOL &&
                 norm3(g) <= STILL_MAX_RATE;
    if (still && f->nblocks == 0) {
        memcpy(f->ref_a, a, sizeof a);
    } else if (still) {
        float rn = norm3(f->ref_a);
        float c = (a[0] * f->ref_a[0] + a[1] * f->ref_a[1] + a[2] * f->ref_a[2]) / (an * rn);
        for (int i = 0; i < 3; i++)
            if (fabsf(g[i] - f->ref_g[i]) > STILL_BLOCK_RATE)
                still = false;
        if (!(c >= STILL_TILT_COS))
            still = false;
    }
    if (!still) {
        window_restart(f);
        return;
    }
    for (int i = 0; i < 3; i++) {
        f->win_g[i] += f->blk_g[i];
        f->win_a[i] += f->blk_a[i];
        f->blk_g[i] = f->blk_a[i] = 0;
    }
    f->win_n += f->blk_n;
    for (int i = 0; i < 3; i++)
        f->ref_g[i] = (float)(f->win_g[i] / f->win_n);
    f->blk_n = 0;
    f->blk_moved = false;
    f->nblocks++;

    if (s->ts_ns - f->win_start + SAMPLE_NS >= f->calib_ns) {
        float mean_a[3];
        for (int i = 0; i < 3; i++) {
            f->gyro_offset[i] = (float)(f->win_g[i] / f->win_n);
            mean_a[i] = (float)(f->win_a[i] / f->win_n);
        }
        f->q = tilt_from_accel(mean_a);
        f->calibrating = false;
    }
}

/* Rotates world vector v into the body frame: q^-1 v q. */
static void to_body(xrd_quat q, const float v[3], float out[3])
{
    xrd_quat_rotate(xrd_quat_conj(q), v, out);
}

static void integrate(xrd_xreal_fusion *f, const xrd_xreal_sample *s, double dt)
{
    float w[3];
    for (int i = 0; i < 3; i++)
        w[i] = s->gyro[i] - f->gyro_offset[i];

    float an = norm3(s->accel);
    if (fabsf(an - (float)STANDARD_G) <= STILL_G_TOL) {
        const float up[3] = {0, 1, 0};
        float v[3];
        to_body(f->q, up, v);
        float a[3] = {s->accel[0] / an, s->accel[1] / an, s->accel[2] / an};
        /* e = a x v pulls the estimate's up toward the measured one. */
        float e[3] = {a[1] * v[2] - a[2] * v[1], a[2] * v[0] - a[0] * v[2],
                      a[0] * v[1] - a[1] * v[0]};
        for (int i = 0; i < 3; i++)
            w[i] += KP * e[i];
    }

    /* q <- q * exp(w dt / 2): body rates multiply on the right. */
    double wx = w[0], wy = w[1], wz = w[2];
    double angle = sqrt(wx * wx + wy * wy + wz * wz) * dt;
    if (angle <= 0)
        return;
    double half = angle / 2, k = sin(half) / (angle / dt);
    xrd_quat dq = {(float)cos(half), (float)(wx * k), (float)(wy * k), (float)(wz * k)};
    f->q = xrd_quat_normalize(xrd_quat_mul(f->q, dq));
}

void xrd_xreal_fusion_update(xrd_xreal_fusion *f, const xrd_xreal_sample *s)
{
    double dt = 0;
    if (f->have_ts && s->ts_ns > f->last_ts && s->ts_ns - f->last_ts <= MAX_STEP_NS)
        dt = (double)(s->ts_ns - f->last_ts) * 1e-9;
    f->have_ts = true;
    f->last_ts = s->ts_ns;

    if (f->calibrating) {
        if (!f->have_acc_lp) {
            memcpy(f->acc_lp, s->accel, sizeof f->acc_lp);
            f->have_acc_lp = true;
        } else {
            for (int i = 0; i < 3; i++)
                f->acc_lp[i] += ACC_LP_ALPHA * (s->accel[i] - f->acc_lp[i]);
        }
        f->q = tilt_from_accel(f->acc_lp);
        if (dt == 0 && f->in_window && f->win_n + f->blk_n > 0)
            window_restart(f); /* a gap or a jump back in device time */
        window_add_sample(f, s);
        return;
    }
    if (dt > 0)
        integrate(f, s, dt);
}

xrd_quat xrd_xreal_apply_signs(xrd_quat q, float yaw, float pitch, float roll)
{
    if (yaw == 1.0f && pitch == 1.0f && roll == 1.0f)
        return q;
    float m[9];
    xrd_quat_to_mat3(q, m); /* column-major: m[col * 3 + row] */
#define R(r, c) ((double)m[(c) * 3 + (r)])
    double s = -R(1, 2);
    if (s > 1)
        s = 1;
    if (s < -1)
        s = -1;
    double b = asin(s);
    double a = atan2(R(0, 2), R(2, 2));
    double c = atan2(R(1, 0), R(1, 1));
#undef R
    const double k = 180.0 / M_PI;
    return xrd_quat_normalize(xrd_quat_from_ypr_deg(yaw * a * k, pitch * b * k, roll * c * k));
}
