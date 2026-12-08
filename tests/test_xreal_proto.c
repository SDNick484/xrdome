#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <setjmp.h>
#include <stdint.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cmocka.h>

#include "pose/pose.h"
#include "pose/xreal_proto.h"

/* Fixtures (tests/fixtures/xreal), 64-byte reports back to back:
 * - imu_at_rest.bin: an Air 2 Pro's IMU interface for 0.5 s on a desk,
 *   captured through Windows HID on 2026-12-07 (H6) with the report-id byte
 *   removed: the stream-on reply, then 497 data packets.
 * - mcu_get_mode_reply.bin: the same glasses' reply to GET display mode
 *   (status 0, mode 1, mirror 60 Hz).
 * - imu_yaw_left_synth.bin: synthesized, not captured (nobody wore the
 *   glasses): 1800 data packets 1 ms apart, built on a real packet with only
 *   the timestamp, gyro and accelerometer replaced: 1 g on raw z (up), still
 *   for 1 s, turning left at 180 deg/s (raw z of the gyro, the crate's +y)
 *   for 0.5 s, then still for 0.3 s: 90 degrees left. */

#define D2R (3.14159265358979323846 / 180.0)

static uint8_t *load(const char *name, size_t *n)
{
    char path[512];
    snprintf(path, sizeof path, "%s/fixtures/xreal/%s", XRD_TESTS_DIR, name);
    FILE *f = fopen(path, "rb");
    if (!f)
        fail_msg("cannot open %s", path);
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    assert_true(len > 0 && len % 64 == 0);
    uint8_t *buf = malloc((size_t)len);
    assert_non_null(buf);
    assert_int_equal(fread(buf, 1, (size_t)len, f), (size_t)len);
    fclose(f);
    *n = (size_t)len / 64;
    return buf;
}

static void expect_fwd(xrd_quat q, float x, float y, float z, float tol)
{
    const float fwd[3] = {0, 0, -1};
    float v[3];
    xrd_quat_rotate(q, fwd, v);
    assert_float_equal(v[0], x, tol);
    assert_float_equal(v[1], y, tol);
    assert_float_equal(v[2], z, tol);
}

/* Heading of q in degrees, positive to the left. */
static double heading_deg(xrd_quat q)
{
    const float fwd[3] = {0, 0, -1};
    float v[3];
    xrd_quat_rotate(q, fwd, v);
    return atan2(-(double)v[0], -(double)v[2]) / D2R;
}

static void crc32_check(void **state)
{
    (void)state;
    assert_int_equal(xrd_xreal_crc32((const uint8_t *)"123456789", 9), 0xCBF43926u);
    assert_int_equal(xrd_xreal_crc32(NULL, 0), 0);
}

/* Stream off is byte for byte what the glasses send back for it (the reply
 * echoes the command with data 0), and that report opens the capture. */
static void imu_cmd_matches_capture(void **state)
{
    (void)state;
    size_t n;
    uint8_t *cap = load("imu_at_rest.bin", &n);
    uint8_t out[64];
    memset(out, 0x55, sizeof out);
    const uint8_t off = 0;
    assert_int_equal(xrd_xreal_imu_cmd(XRD_XREAL_CMD_STREAM, &off, 1, out), 64);
    assert_int_equal(out[0], 0xAA);
    assert_int_equal(out[5], 4);
    assert_int_equal(out[6], 0);
    assert_int_equal(out[7], 0x19);
    assert_memory_equal(out, cap, 64);
    xrd_xreal_imu_reply r;
    assert_true(xrd_xreal_parse_imu_reply(cap, 64, &r));
    assert_int_equal(r.cmd_id, XRD_XREAL_CMD_STREAM);
    assert_int_equal(r.len, 1);
    assert_int_equal(r.data[0], 0);
    free(cap);
}

static void imu_cmd_limits(void **state)
{
    (void)state;
    uint8_t out[64], data[57] = {0};
    assert_int_equal(xrd_xreal_imu_cmd(0x15, data, 56, out), 64);
    assert_int_equal(out[5], 59);
    xrd_xreal_imu_reply r;
    assert_true(xrd_xreal_parse_imu_reply(out, 64, &r));
    assert_int_equal(r.len, 56);
    assert_int_equal(xrd_xreal_imu_cmd(0x15, data, 57, out), 0);
    assert_int_equal(xrd_xreal_imu_cmd(0x15, NULL, 1, out), 0);
    assert_int_equal(xrd_xreal_imu_cmd(0x14, NULL, 0, out), 64);
    assert_int_equal(out[5], 3);
}

static void imu_reply_rejects(void **state)
{
    (void)state;
    uint8_t f[64];
    const uint8_t on = 1;
    xrd_xreal_imu_cmd(XRD_XREAL_CMD_STREAM, &on, 1, f);
    assert_true(xrd_xreal_parse_imu_reply(f, 64, NULL));
    uint8_t bad[64];
    memcpy(bad, f, 64);
    bad[8] ^= 1; /* data: CRC fails */
    assert_false(xrd_xreal_parse_imu_reply(bad, 64, NULL));
    memcpy(bad, f, 64);
    bad[2] ^= 0x80; /* the CRC itself */
    assert_false(xrd_xreal_parse_imu_reply(bad, 64, NULL));
    memcpy(bad, f, 64);
    bad[0] = 0xAB;
    assert_false(xrd_xreal_parse_imu_reply(bad, 64, NULL));
    memcpy(bad, f, 64);
    bad[5] = 60; /* reaches past the report */
    assert_false(xrd_xreal_parse_imu_reply(bad, 64, NULL));
    memcpy(bad, f, 64);
    bad[5] = 2; /* below the minimum */
    assert_false(xrd_xreal_parse_imu_reply(bad, 64, NULL));
    assert_false(xrd_xreal_parse_imu_reply(f, 7, NULL));
    assert_false(xrd_xreal_parse_imu_reply(NULL, 64, NULL));
}

/* GET mode as the probe sent it (request id 0x1337), and the glasses'
 * reply: status 0, mode 1, its CRC good. */
static void mcu_get_mode_real_reply(void **state)
{
    (void)state;
    uint8_t out[64];
    assert_int_equal(xrd_xreal_mcu_cmd(XRD_XREAL_MCU_GET_MODE, 0x1337, NULL, 0, out), 64);
    static const uint8_t head[22] = {0xFD, 0, 0, 0, 0, 17, 0, 0x37, 0x13, 0, 0,
                                     0,    0, 0, 0, 0x07, 0, 0, 0,    0,    0, 0};
    assert_memory_equal(out + 5, head + 5, 17);
    assert_int_equal(out[0], 0xFD);
    uint32_t crc = xrd_xreal_crc32(out + 5, 17);
    assert_int_equal(out[1] | (out[2] << 8) | (out[3] << 16) | ((uint32_t)out[4] << 24), crc);

    size_t n;
    uint8_t *rep = load("mcu_get_mode_reply.bin", &n);
    assert_int_equal(n, 1);
    xrd_xreal_mcu_msg m;
    assert_true(xrd_xreal_parse_mcu(rep, 64, &m));
    assert_int_equal(m.cmd_id, XRD_XREAL_MCU_GET_MODE);
    assert_int_equal(m.request_id, 0x1337);
    assert_int_equal(m.len, 5);
    assert_int_equal(m.data[0], 0);
    assert_int_equal(m.data[1], XRD_XREAL_MODE_MIRROR_60);
    rep[23] ^= 1;
    assert_false(xrd_xreal_parse_mcu(rep, 64, &m));
    free(rep);
}

static void mcu_set_mode_frame(void **state)
{
    (void)state;
    uint8_t out[64];
    const uint8_t sbs = XRD_XREAL_MODE_SBS_60;
    assert_int_equal(xrd_xreal_mcu_cmd(XRD_XREAL_MCU_SET_MODE, 7, &sbs, 1, out), 64);
    assert_int_equal(out[5], 18);
    assert_int_equal(out[7], 7);
    assert_int_equal(out[15], 0x08);
    assert_int_equal(out[22], 3);
    for (int i = 23; i < 64; i++)
        assert_int_equal(out[i], 0);
    xrd_xreal_mcu_msg m;
    assert_true(xrd_xreal_parse_mcu(out, 64, &m));
    assert_int_equal(m.len, 1);
    uint8_t big[43] = {0};
    assert_int_equal(xrd_xreal_mcu_cmd(1, 1, big, 43, out), 0);
    assert_false(xrd_xreal_parse_mcu(out, 21, &m));
}

/* The second report of the capture, decoded independently (Python, from
 * the crate's layout): raw gyro (0.5188, 0.6180, 0.9460) deg/s, raw accel
 * (-0.000732, 0.46912, 0.90772) g. */
static void parse_real_sample(void **state)
{
    (void)state;
    size_t n;
    uint8_t *cap = load("imu_at_rest.bin", &n);
    xrd_xreal_sample s;
    assert_int_equal(xrd_xreal_parse_sample(cap, 64, NULL, &s), 0); /* the reply */
    assert_int_equal(xrd_xreal_parse_sample(cap + 64, 64, NULL, &s), 1);
    assert_true(s.ts_ns == 194196403000ull);
    assert_float_equal(s.gyro[0], -0.518798828 * D2R, 1e-6);
    assert_float_equal(s.gyro[1], 0.946044922 * D2R, 1e-6);
    assert_float_equal(s.gyro[2], 0.617980957 * D2R, 1e-6);
    assert_float_equal(s.accel[0], 0.000732421875 * 9.81, 1e-5);
    assert_float_equal(s.accel[1], 0.90771484375 * 9.81, 1e-4);
    assert_float_equal(s.accel[2], 0.4691162109375 * 9.81, 1e-4);
    free(cap);
}

/* H6's numbers from the whole capture: |accel| about 1.02 g, the gyro under
 * 1.3 deg/s on average on each axis, packets 1 ms apart. */
static void parse_capture_at_rest(void **state)
{
    (void)state;
    size_t n;
    uint8_t *cap = load("imu_at_rest.bin", &n);
    double sum_a = 0, sum_g[3] = {0};
    uint64_t prev = 0;
    int count = 0;
    for (size_t i = 0; i < n; i++) {
        xrd_xreal_sample s;
        int rc = xrd_xreal_parse_sample(cap + 64 * i, 64, NULL, &s);
        assert_true(rc >= 0);
        if (rc == 0)
            continue;
        sum_a += sqrt((double)s.accel[0] * s.accel[0] + (double)s.accel[1] * s.accel[1] +
                      (double)s.accel[2] * s.accel[2]);
        for (int k = 0; k < 3; k++)
            sum_g[k] += s.gyro[k];
        if (count > 0) {
            assert_true(s.ts_ns > prev);
            assert_true(s.ts_ns - prev <= 1010000);
        }
        prev = s.ts_ns;
        count++;
    }
    assert_int_equal(count, 497);
    assert_float_equal(sum_a / count / 9.81, 1.02, 0.02);
    for (int k = 0; k < 3; k++)
        assert_true(fabs(sum_g[k] / count) < 1.3 * D2R);
    free(cap);
}

static void parse_sample_rejects(void **state)
{
    (void)state;
    size_t n;
    uint8_t *cap = load("imu_at_rest.bin", &n);
    uint8_t p[64];
    xrd_xreal_sample s;
    memcpy(p, cap + 64, 64);
    memset(p + 14, 0, 4); /* gyro divisor 0 */
    assert_int_equal(xrd_xreal_parse_sample(p, 64, NULL, &s), -1);
    memcpy(p, cap + 64, 64);
    memset(p + 29, 0, 4); /* accel divisor 0 */
    assert_int_equal(xrd_xreal_parse_sample(p, 64, NULL, &s), -1);
    assert_int_equal(xrd_xreal_parse_sample(cap + 64, 41, NULL, &s), -1);
    memcpy(p, cap + 64, 64);
    p[1] = 0x03;
    assert_int_equal(xrd_xreal_parse_sample(p, 64, NULL, &s), 0);
    assert_int_equal(xrd_xreal_parse_sample(NULL, 64, NULL, &s), 0);
    free(cap);
}

/* The biases go in with the crate's signs: subtracted on x, added on y
 * and z (after the axis swap). */
static void bias_applies_as_crate(void **state)
{
    (void)state;
    size_t n;
    uint8_t *cap = load("imu_at_rest.bin", &n);
    xrd_xreal_sample a, b;
    const xrd_xreal_bias bias = {{0.1f, 0.2f, 0.3f}, {0.01f, 0.02f, 0.03f}};
    assert_int_equal(xrd_xreal_parse_sample(cap + 64, 64, NULL, &a), 1);
    assert_int_equal(xrd_xreal_parse_sample(cap + 64, 64, &bias, &b), 1);
    assert_float_equal(b.gyro[0], a.gyro[0] - 0.01f, 1e-6);
    assert_float_equal(b.gyro[1], a.gyro[1] + 0.02f, 1e-6);
    assert_float_equal(b.gyro[2], a.gyro[2] + 0.03f, 1e-6);
    assert_float_equal(b.accel[0], a.accel[0] - 0.1f, 1e-5);
    assert_float_equal(b.accel[1], a.accel[1] + 0.2f, 1e-5);
    assert_float_equal(b.accel[2], a.accel[2] + 0.3f, 1e-5);
    free(cap);
}

static void config_bias_found(void **state)
{
    (void)state;
    const char *json =
        "{ \"display\": {\"resolution\": [1920, 1080], \"k\": [1.0, 2e3, -3.5E-2]},\n"
        "  \"name\": \"a \\\"quoted\\\" }{ string\", \"flag\": true, \"none\": null,\n"
        "  \"IMU\": { \"device_0\": {\"gyro_bias\": [9, 9, 9]},\n"
        "    \"device_1\": { \"scale\": [[1,0,0],[0,1,0],[0,0,1]],\n"
        "      \"accel_bias\": [0.125, -0.25, 0.5], \"gyro_bias\" : [ 1e-3 , -2E-3, 0.003 ] } } }";
    xrd_xreal_bias b;
    memset(&b, 0, sizeof b);
    assert_true(xrd_xreal_config_bias(json, strlen(json), &b));
    assert_float_equal(b.accel[0], 0.125f, 0);
    assert_float_equal(b.accel[1], -0.25f, 0);
    assert_float_equal(b.accel[2], 0.5f, 0);
    assert_float_equal(b.gyro[0], 0.001f, 1e-9);
    assert_float_equal(b.gyro[1], -0.002f, 1e-9);
    assert_float_equal(b.gyro[2], 0.003f, 1e-9);
}

static void config_bias_missing_or_bad(void **state)
{
    (void)state;
    const char *bad[] = {
        "",
        "[]",
        "{\"IMU\": {\"device_1\": {\"accel_bias\": [1, 2, 3]}}}",   /* no gyro_bias */
        "{\"IMU\": {\"device_1\": {\"accel_bias\": [1, 2], \"gyro_bias\": [1, 2, 3]}}}",
        "{\"IMU\": {\"device_1\": {\"accel_bias\": [1, 2, \"x\"], \"gyro_bias\": [1, 2, 3]}}}",
        "{\"IMU\": {\"device_1\": {\"accel_bias\": [1, 2, 3], \"gyro_bias\": [1, 2, 3",
        "{\"x\": [1, 2, {\"y\": 3}, \"IMU\": {}}",
        "{\"IMU\": {\"device_1\": {\"accel_bias\": [1, 2, 1e999], \"gyro_bias\": [1, 2, 3]}}}",
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        xrd_xreal_bias b = {{7, 7, 7}, {7, 7, 7}};
        assert_false(xrd_xreal_config_bias(bad[i], strlen(bad[i]), &b));
        assert_float_equal(b.accel[0], 7, 0); /* untouched */
    }
    /* Nested deeper than 32 before the key: refused, not recursed into. */
    char deep[256];
    size_t k = 0;
    k += (size_t)snprintf(deep + k, sizeof deep - k, "{\"a\": ");
    for (int i = 0; i < 40; i++)
        deep[k++] = '[';
    for (int i = 0; i < 40; i++)
        deep[k++] = ']';
    k += (size_t)snprintf(deep + k, sizeof deep - k,
                          ", \"IMU\": {\"device_1\": {\"accel_bias\": [1,2,3], "
                          "\"gyro_bias\": [1,2,3]}}}");
    xrd_xreal_bias b;
    assert_false(xrd_xreal_config_bias(deep, k, &b));
    /* The length bounds the read: a valid text cut short fails. */
    const char *ok = "{\"IMU\": {\"device_1\": {\"accel_bias\": [1,2,3], \"gyro_bias\": [4,5,6]}}}";
    assert_true(xrd_xreal_config_bias(ok, strlen(ok), &b));
    assert_false(xrd_xreal_config_bias(ok, strlen(ok) - 8, &b));
}

static void mode_mapping(void **state)
{
    (void)state;
    assert_int_equal(xrd_xreal_mode_to_display(1), XRD_DISPLAY_MODE_1080);
    assert_int_equal(xrd_xreal_mode_to_display(3), XRD_DISPLAY_MODE_SBS_3840);
    assert_int_equal(xrd_xreal_mode_to_display(10), XRD_DISPLAY_MODE_1080_90);
    assert_int_equal(xrd_xreal_mode_to_display(11), XRD_DISPLAY_MODE_1080_120);
    assert_int_equal(xrd_xreal_mode_to_display(9), XRD_DISPLAY_MODE_SBS_3840_90);
    assert_int_equal(xrd_xreal_mode_to_display(4), 0x104);
    assert_int_equal(xrd_xreal_mode_to_display(5), 0x105);
    assert_int_equal(xrd_xreal_mode_to_display(8), 0x108);
    assert_int_equal(xrd_xreal_mode_to_display(2), 0x102); /* unknown: reported */
    const int known[] = {1, 3, 4, 5, 8, 9, 10, 11};
    for (size_t i = 0; i < sizeof known / sizeof known[0]; i++)
        assert_int_equal(xrd_xreal_mode_from_display(xrd_xreal_mode_to_display(known[i])),
                         known[i]);
    const int bad[] = {0x102, 0, 1, 3, 0x30, 0x36, 0x100, 0x10B, -1};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++)
        assert_int_equal(xrd_xreal_mode_from_display(bad[i]), -1);
}

/* Level and forward: the real capture, calibrated over its first 0.4 s.
 * The glasses lay tilted on the desk; after calibration the pose maps the
 * measured gravity to straight up, the heading starts at 0 and holds for
 * the rest of the capture. */
static void fixture_level_forward(void **state)
{
    (void)state;
    size_t n;
    uint8_t *cap = load("imu_at_rest.bin", &n);
    xrd_xreal_fusion f;
    xrd_xreal_fusion_init(&f, 400000000ull);
    assert_true(xrd_xreal_fusion_calibrating(&f));
    double acc[3] = {0};
    int done_at = -1, count = 0;
    for (size_t i = 0; i < n; i++) {
        xrd_xreal_sample s;
        if (xrd_xreal_parse_sample(cap + 64 * i, 64, NULL, &s) != 1)
            continue;
        xrd_xreal_fusion_update(&f, &s);
        for (int k = 0; k < 3; k++)
            acc[k] += s.accel[k];
        count++;
        if (done_at < 0 && !xrd_xreal_fusion_calibrating(&f))
            done_at = count;
    }
    if (!(done_at >= 380 && done_at <= 420))
        fail_msg("calibration done at sample %d", done_at);
    xrd_quat q = xrd_xreal_fusion_pose(&f);
    float a[3] = {(float)acc[0], (float)acc[1], (float)acc[2]}, up[3];
    float an = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
    for (int k = 0; k < 3; k++)
        a[k] /= an;
    xrd_quat_rotate(q, a, up);
    assert_float_equal(up[0], 0, 0.02);
    assert_float_equal(up[1], 1, 0.001);
    assert_float_equal(up[2], 0, 0.02);
    assert_true(fabs(heading_deg(q)) < 0.1);
    free(cap);
}

/* Yaw left (synthesized): after calibration, 90 degrees left. */
static void fixture_yaw_left(void **state)
{
    (void)state;
    size_t n;
    uint8_t *cap = load("imu_yaw_left_synth.bin", &n);
    assert_int_equal(n, 1800);
    xrd_xreal_fusion f;
    xrd_xreal_fusion_init(&f, 1000000000ull);
    for (size_t i = 0; i < n; i++) {
        xrd_xreal_sample s;
        assert_int_equal(xrd_xreal_parse_sample(cap + 64 * i, 64, NULL, &s), 1);
        xrd_xreal_fusion_update(&f, &s);
        if (i == 998)
            assert_true(xrd_xreal_fusion_calibrating(&f));
        if (i == 999) {
            assert_false(xrd_xreal_fusion_calibrating(&f));
            expect_fwd(xrd_xreal_fusion_pose(&f), 0, 0, -1, 1e-4);
        }
    }
    xrd_quat q = xrd_xreal_fusion_pose(&f);
    expect_fwd(q, -1, 0, 0, 2e-3);
    assert_float_equal(heading_deg(q), 90.0, 0.1);
    free(cap);
}

static xrd_xreal_sample still_sample(uint64_t ts, float gyro_y)
{
    xrd_xreal_sample s = {ts, {0.001f, gyro_y + 0.002f, -0.001f}, {0, 9.81f, 0}};
    return s;
}

/* Calibration waits for stillness: motion restarts the window, and it
 * completes calib_ns after the glasses come to rest. The offset is the
 * still gyro's mean, so a still head afterwards does not turn. */
static void calibrating_until_still(void **state)
{
    (void)state;
    xrd_xreal_fusion f;
    xrd_xreal_fusion_init(&f, 1000000000ull);
    uint64_t t = 1000000000ull;
    for (int i = 0; i < 1500; i++, t += 1000000ull) {
        /* Moving for 1.5 s: 30 deg/s, its sign changing every 200 ms. */
        float w = (float)(((i / 200) % 2 ? -30 : 30) * D2R);
        xrd_xreal_sample s = still_sample(t, w);
        xrd_xreal_fusion_update(&f, &s);
    }
    assert_true(xrd_xreal_fusion_calibrating(&f));
    expect_fwd(xrd_xreal_fusion_pose(&f), 0, 0, -1, 1e-4); /* heading held */
    int done = -1;
    for (int i = 0; i < 1500; i++, t += 1000000ull) {
        xrd_xreal_sample s = still_sample(t, 0);
        xrd_xreal_fusion_update(&f, &s);
        if (done < 0 && !xrd_xreal_fusion_calibrating(&f))
            done = i;
    }
    assert_true(done >= 990 && done <= 1260);
    expect_fwd(xrd_xreal_fusion_pose(&f), 0, 0, -1, 1e-4);
    assert_true(fabs(heading_deg(xrd_xreal_fusion_pose(&f))) < 0.01);
}

/* A gap in device time does not integrate: a 2 s jump with a rate set. */
static void gap_not_integrated(void **state)
{
    (void)state;
    xrd_xreal_fusion f;
    xrd_xreal_fusion_init(&f, 100000000ull);
    uint64_t t = 0;
    for (int i = 0; i < 200; i++, t += 1000000ull) {
        xrd_xreal_sample s = still_sample(t, 0);
        xrd_xreal_fusion_update(&f, &s);
    }
    assert_false(xrd_xreal_fusion_calibrating(&f));
    xrd_xreal_sample s = still_sample(t + 2000000000ull, (float)(90 * D2R));
    xrd_xreal_fusion_update(&f, &s);
    assert_true(fabs(heading_deg(xrd_xreal_fusion_pose(&f))) < 0.01);
    s.ts_ns += 10000000ull; /* 10 ms at 90 deg/s: 0.9 degrees */
    xrd_xreal_fusion_update(&f, &s);
    assert_float_equal(heading_deg(xrd_xreal_fusion_pose(&f)), 0.9, 0.01);
}

/* During calibration the pose is the accelerometer's tilt, heading 0: up
 * along the body's +z (back) is the glasses facing straight down. */
static void tilt_while_calibrating(void **state)
{
    (void)state;
    xrd_xreal_fusion f;
    xrd_xreal_fusion_init(&f, 5000000000ull);
    xrd_xreal_sample s = {1, {0, 0, 0}, {0, 0, 9.81f}};
    xrd_xreal_fusion_update(&f, &s);
    assert_true(xrd_xreal_fusion_calibrating(&f));
    expect_fwd(xrd_xreal_fusion_pose(&f), 0, -1, 0, 1e-4);
    /* Gravity along the body's +x: rolled, the right ear up. */
    xrd_xreal_fusion_init(&f, 5000000000ull);
    xrd_xreal_sample r = {1, {0, 0, 0}, {9.81f, 0, 0}};
    xrd_xreal_fusion_update(&f, &r);
    const float right[3] = {1, 0, 0};
    float v[3];
    xrd_quat_rotate(xrd_xreal_fusion_pose(&f), right, v);
    assert_float_equal(v[1], 1, 1e-4);
}

static void signs(void **state)
{
    (void)state;
    xrd_quat q = xrd_quat_from_ypr_deg(30, 20, 10);
    xrd_quat same = xrd_xreal_apply_signs(q, 1, 1, 1);
    assert_memory_equal(&same, &q, sizeof q);
    xrd_quat want = xrd_quat_from_ypr_deg(-30, 20, 10);
    xrd_quat got = xrd_xreal_apply_signs(q, -1, 1, 1);
    float d = fabsf(got.w * want.w + got.x * want.x + got.y * want.y + got.z * want.z);
    assert_float_equal(d, 1, 1e-5);
    want = xrd_quat_from_ypr_deg(30, -20, -10);
    got = xrd_xreal_apply_signs(q, 1, -1, -1);
    d = fabsf(got.w * want.w + got.x * want.x + got.y * want.y + got.z * want.z);
    assert_float_equal(d, 1, 1e-5);
}

int main(void)
{
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(crc32_check),
        cmocka_unit_test(imu_cmd_matches_capture),
        cmocka_unit_test(imu_cmd_limits),
        cmocka_unit_test(imu_reply_rejects),
        cmocka_unit_test(mcu_get_mode_real_reply),
        cmocka_unit_test(mcu_set_mode_frame),
        cmocka_unit_test(parse_real_sample),
        cmocka_unit_test(parse_capture_at_rest),
        cmocka_unit_test(parse_sample_rejects),
        cmocka_unit_test(bias_applies_as_crate),
        cmocka_unit_test(config_bias_found),
        cmocka_unit_test(config_bias_missing_or_bad),
        cmocka_unit_test(mode_mapping),
        cmocka_unit_test(fixture_level_forward),
        cmocka_unit_test(fixture_yaw_left),
        cmocka_unit_test(calibrating_until_still),
        cmocka_unit_test(gap_not_integrated),
        cmocka_unit_test(tilt_while_calibrating),
        cmocka_unit_test(signs),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
