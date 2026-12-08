#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <setjmp.h>
#include <stdint.h>
#include <math.h>
#include <string.h>
#include <cmocka.h>

#include "pose/viture_proto.h"

#define TOL 1e-5

/* An IMU frame as the glasses send it (FF FC, the command layout), with a
 * device timestamp and the given data. */
static void make_imu(uint8_t out[64], uint32_t ts, const uint8_t *data, uint16_t len)
{
    assert_int_equal(xrd_viture_cmd(0, data, len, out), 64);
    out[1] = 0xFC;
    out[6] = (uint8_t)(ts & 0xFF);
    out[7] = (uint8_t)((ts >> 8) & 0xFF);
    out[8] = (uint8_t)((ts >> 16) & 0xFF);
    out[9] = (uint8_t)(ts >> 24);
    uint16_t field = (uint16_t)(out[4] | (out[5] << 8));
    uint16_t crc = xrd_viture_crc(out + 4, (size_t)field + 2);
    out[2] = (uint8_t)(crc & 0xFF);
    out[3] = (uint8_t)(crc >> 8);
}

static void crc_ccitt_check(void **state)
{
    (void)state;
    /* The CRC-16/XMODEM check value (poly 0x1021, init 0). */
    assert_int_equal(xrd_viture_crc((const uint8_t *)"123456789", 9), 0x31C3);
    assert_int_equal(xrd_viture_crc(NULL, 0), 0);
}

static void cmd_imu_on_layout(void **state)
{
    (void)state;
    uint8_t out[64];
    memset(out, 0xAA, sizeof out);
    const uint8_t on = 1;
    assert_int_equal(xrd_viture_cmd(XRD_VITURE_CMD_IMU, &on, 1, out), 64);
    assert_int_equal(out[0], 0xFF);
    assert_int_equal(out[1], 0xFE);
    assert_int_equal(out[4], 13);
    assert_int_equal(out[5], 0);
    for (int i = 6; i < 0x0E; i++)
        assert_int_equal(out[i], 0);
    assert_int_equal(out[0x0E], 0x15);
    assert_int_equal(out[0x0F], 0x00);
    assert_int_equal(out[0x10], 0);
    assert_int_equal(out[0x11], 0);
    assert_int_equal(out[0x12], 0x01);
    for (int i = 0x13; i < 64; i++)
        assert_int_equal(out[i], 0);
    uint16_t crc = xrd_viture_crc(out + 4, 2 + 13);
    assert_int_equal(out[2], crc & 0xFF);
    assert_int_equal(out[3], crc >> 8);
}

static void cmd_too_long(void **state)
{
    (void)state;
    uint8_t data[47] = {0}, out[64];
    assert_int_equal(xrd_viture_cmd(1, data, 47, out), 0);
    assert_int_equal(xrd_viture_cmd(1, data, 46, out), 64);
    assert_int_equal(xrd_viture_cmd(1, NULL, 0, out), 64);
    assert_int_equal(out[4], 12);
}

/* Display mode: read (0x07, no data) and set (0x08, the mode byte), whole
 * frames with their CRC, as computed independently of xrd_viture_crc. */
static void get_mode_frame(void **state)
{
    (void)state;
    static const uint8_t want[0x12] = {
        0xff, 0xfe, 0xe3, 0x47, 0x0c, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00,
    };
    uint8_t out[64];
    memset(out, 0xAA, sizeof out);
    assert_int_equal(xrd_viture_cmd(XRD_VITURE_CMD_GET_MODE, NULL, 0, out), 64);
    assert_memory_equal(out, want, sizeof want);
    for (int i = 0x12; i < 64; i++)
        assert_int_equal(out[i], 0);
}

static void set_mode_frame(void **state)
{
    (void)state;
    static const uint8_t want_sbs[0x13] = {
        0xff, 0xfe, 0x37, 0x06, 0x0d, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x32,
    };
    static const uint8_t want_1080[0x13] = {
        0xff, 0xfe, 0x54, 0x36, 0x0d, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x31,
    };
    uint8_t out[64];
    const uint8_t sbs = XRD_VITURE_MODE_SBS_3840, flat = XRD_VITURE_MODE_1080;
    memset(out, 0xAA, sizeof out);
    assert_int_equal(xrd_viture_cmd(XRD_VITURE_CMD_SET_MODE, &sbs, 1, out), 64);
    assert_memory_equal(out, want_sbs, sizeof want_sbs);
    for (int i = 0x13; i < 64; i++)
        assert_int_equal(out[i], 0);
    assert_int_equal(xrd_viture_cmd(XRD_VITURE_CMD_SET_MODE, &flat, 1, out), 64);
    assert_memory_equal(out, want_1080, sizeof want_1080);
}

static void is_reply_matches(void **state)
{
    (void)state;
    uint8_t buf[64];
    const uint8_t d[2] = {0, XRD_VITURE_MODE_1080};
    xrd_viture_msg m;
    xrd_viture_cmd(XRD_VITURE_CMD_GET_MODE, d, 2, buf);
    buf[1] = XRD_VITURE_KIND_REPLY;
    assert_true(xrd_viture_parse(buf, sizeof buf, &m));
    assert_true(xrd_viture_is_reply(&m, XRD_VITURE_CMD_GET_MODE));
    assert_false(xrd_viture_is_reply(&m, XRD_VITURE_CMD_SET_MODE)); /* another command's */
    buf[1] = XRD_VITURE_KIND_MCU;
    assert_true(xrd_viture_parse(buf, sizeof buf, &m));
    assert_true(xrd_viture_is_reply(&m, XRD_VITURE_CMD_GET_MODE));
    buf[1] = XRD_VITURE_KIND_IMU;
    assert_true(xrd_viture_parse(buf, sizeof buf, &m));
    assert_false(xrd_viture_is_reply(&m, XRD_VITURE_CMD_GET_MODE));

    xrd_viture_cmd(0, d, 1, buf); /* header id 0: the reply to whatever is pending */
    assert_true(xrd_viture_parse(buf, sizeof buf, &m));
    assert_true(xrd_viture_is_reply(&m, XRD_VITURE_CMD_SET_MODE));
    xrd_viture_cmd(XRD_VITURE_CMD_GET_MODE, NULL, 0, buf); /* no status byte */
    assert_true(xrd_viture_parse(buf, sizeof buf, &m));
    assert_false(xrd_viture_is_reply(&m, XRD_VITURE_CMD_GET_MODE));
    assert_false(xrd_viture_is_reply(NULL, XRD_VITURE_CMD_GET_MODE));
}

static void parse_roundtrip(void **state)
{
    (void)state;
    uint8_t buf[64];
    const uint8_t on = 1;
    xrd_viture_cmd(XRD_VITURE_CMD_IMU, &on, 1, buf);
    xrd_viture_msg m;
    assert_true(xrd_viture_parse(buf, sizeof buf, &m));
    assert_int_equal(m.kind, 0xFE);
    assert_int_equal(m.cmd_id, 0x15);
    assert_int_equal(m.len, 1);
    assert_int_equal(m.data[0], 1);
    assert_ptr_equal(m.data, buf + 0x12);
    assert_int_equal(m.ts, 0);

    const uint8_t d[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    make_imu(buf, 0x12345678u, d, sizeof d);
    assert_true(xrd_viture_parse(buf, sizeof buf, &m));
    assert_int_equal(m.kind, 0xFC);
    assert_int_equal(m.ts, 0x12345678u);
    assert_int_equal(m.len, 12);
    assert_memory_equal(m.data, d, 12);

    /* A buffer exactly as long as the frame is enough. */
    assert_true(xrd_viture_parse(buf, 0x12 + 12, &m));
}

static void parse_bad_crc(void **state)
{
    (void)state;
    uint8_t buf[64];
    const uint8_t on = 1;
    xrd_viture_cmd(XRD_VITURE_CMD_IMU, &on, 1, buf);
    xrd_viture_msg m;
    buf[0x12] ^= 0x01; /* data */
    assert_false(xrd_viture_parse(buf, sizeof buf, &m));
    buf[0x12] ^= 0x01;
    buf[2] ^= 0x80; /* the CRC itself */
    assert_false(xrd_viture_parse(buf, sizeof buf, &m));
    buf[2] ^= 0x80;
    assert_true(xrd_viture_parse(buf, sizeof buf, &m));
    /* Bytes past the frame are not covered: padding may differ. */
    buf[40] = 0x5A;
    assert_true(xrd_viture_parse(buf, sizeof buf, &m));
}

static void parse_bad_header(void **state)
{
    (void)state;
    uint8_t buf[64];
    xrd_viture_cmd(1, NULL, 0, buf);
    xrd_viture_msg m;
    buf[0] = 0xFE;
    assert_false(xrd_viture_parse(buf, sizeof buf, &m));
    buf[0] = 0xFF;
    buf[1] = 0xFB;
    assert_false(xrd_viture_parse(buf, sizeof buf, &m));
    buf[1] = 0xFD; /* a reply: the kind byte is outside the CRC */
    assert_true(xrd_viture_parse(buf, sizeof buf, &m));
    assert_int_equal(m.kind, XRD_VITURE_KIND_REPLY);
    buf[1] = 0xFE;
    assert_true(xrd_viture_parse(buf, sizeof buf, &m));
}

/* Frames read from a VITURE Pro XR (35ca:101d) on 2026-12-07, through Windows
 * HID (the report id byte removed), the rest of each 64-byte report zero. */
static const uint8_t k_real_imu_on_reply[] = {
    0xff, 0xfd, 0x98, 0xcc, 0x0e, 0x00, 0x00, 0x00, 0x00, 0x00, 0x92, 0x3f,
    0x7e, 0x01, 0x15, 0x00, 0x00, 0x00, 0x00, 0x01,
};
/* The reply to the display-mode read (0x07): status 0, mode 0x32 (the
 * glasses were in SBS). */
static const uint8_t k_real_mode_reply[] = {
    0xff, 0xfd, 0x77, 0x14, 0x0e, 0x00, 0x00, 0x00, 0x00, 0x00, 0xa6, 0xfc,
    0x24, 0x02, 0x07, 0x00, 0x00, 0x00, 0x00, 0x32,
};
/* Frames from the SET run on the same glasses, 2026-12-07 (Windows HID): the
 * reply to SET 0x31 (status 0, the byte echoed), the read after it (0x34:
 * 1920x1080 at 120 Hz, not 0x31), and an unsolicited frame that came with it
 * (id 0x0301, one data byte). */
static const uint8_t k_real_set_1080_reply[] = {
    0xff, 0xfd, 0xd3, 0x42, 0x0e, 0x00, 0x00, 0x00, 0x00, 0x00, 0x71, 0x39,
    0x9e, 0x02, 0x08, 0x00, 0x00, 0x00, 0x00, 0x31,
};
static const uint8_t k_real_mode_120_reply[] = {
    0xff, 0xfd, 0xca, 0xb0, 0x0e, 0x00, 0x00, 0x00, 0x00, 0x00, 0x42, 0x6c,
    0x9e, 0x02, 0x07, 0x00, 0x00, 0x00, 0x00, 0x34,
};
static const uint8_t k_real_event_0301[] = {
    0xff, 0xfd, 0x84, 0xf6, 0x0d, 0x00, 0x00, 0x00, 0x00, 0x00, 0x73, 0x71,
    0x9e, 0x02, 0x01, 0x03, 0x00, 0x00, 0x08,
};
static const uint8_t k_real_imu[] = {
    0xff, 0xfc, 0x85, 0x5b, 0x30, 0x00, 0x00, 0x00, 0x00, 0x00, 0xa1, 0x3f,
    0x7e, 0x01, 0x08, 0x03, 0x00, 0x00, 0x3f, 0xc0, 0x65, 0x38, 0x42, 0xa6,
    0xdc, 0x67, 0x42, 0x27, 0x41, 0xe0, 0x00, 0x00, 0x00, 0x00, 0x01, 0x0a,
    0xf6, 0x00, 0x3f, 0x31, 0xb3, 0x20, 0xbe, 0x69, 0xc6, 0x18, 0x3f, 0x20,
    0x03, 0xc4, 0x3e, 0x8c, 0x8c, 0x6c, 0x00, 0x00,
};

static void parse_real_reply(void **state)
{
    (void)state;
    uint8_t buf[64] = {0};
    memcpy(buf, k_real_imu_on_reply, sizeof k_real_imu_on_reply);
    xrd_viture_msg m;
    assert_true(xrd_viture_parse(buf, sizeof buf, &m)); /* our CRC matches the glasses' */
    assert_int_equal(m.kind, XRD_VITURE_KIND_REPLY);
    assert_int_equal(m.cmd_id, XRD_VITURE_CMD_IMU);
    assert_int_equal(m.len, 2);
    assert_int_equal(m.data[0], 0); /* status */
    assert_int_equal(m.data[1], 1); /* IMU on */
}

static void parse_real_mode_reply(void **state)
{
    (void)state;
    uint8_t buf[64] = {0};
    memcpy(buf, k_real_mode_reply, sizeof k_real_mode_reply);
    xrd_viture_msg m;
    assert_true(xrd_viture_parse(buf, sizeof buf, &m));
    assert_int_equal(m.kind, XRD_VITURE_KIND_REPLY);
    assert_int_equal(m.cmd_id, XRD_VITURE_CMD_GET_MODE);
    assert_int_equal(m.len, 2);
    assert_true(xrd_viture_is_reply(&m, XRD_VITURE_CMD_GET_MODE));
    assert_int_equal(m.data[0], 0);                         /* status */
    assert_int_equal(m.data[1], XRD_VITURE_MODE_SBS_3840); /* 3840x1080 SBS */
}

static void parse_real_set_reply(void **state)
{
    (void)state;
    uint8_t buf[64] = {0};
    memcpy(buf, k_real_set_1080_reply, sizeof k_real_set_1080_reply);
    xrd_viture_msg m;
    assert_true(xrd_viture_parse(buf, sizeof buf, &m));
    assert_int_equal(m.cmd_id, XRD_VITURE_CMD_SET_MODE);
    assert_true(xrd_viture_is_reply(&m, XRD_VITURE_CMD_SET_MODE));
    assert_false(xrd_viture_is_reply(&m, XRD_VITURE_CMD_GET_MODE));
    assert_int_equal(m.len, 2);
    assert_int_equal(m.data[0], 0);                    /* status */
    assert_int_equal(m.data[1], XRD_VITURE_MODE_1080); /* the byte echoed */
}

static void parse_real_mode_120_reply(void **state)
{
    (void)state;
    uint8_t buf[64] = {0};
    memcpy(buf, k_real_mode_120_reply, sizeof k_real_mode_120_reply);
    xrd_viture_msg m;
    assert_true(xrd_viture_parse(buf, sizeof buf, &m));
    assert_true(xrd_viture_is_reply(&m, XRD_VITURE_CMD_GET_MODE));
    assert_int_equal(m.data[0], 0);
    assert_int_equal(m.data[1], XRD_VITURE_MODE_1080_120);
}

static void parse_real_event(void **state)
{
    (void)state;
    uint8_t buf[64] = {0};
    memcpy(buf, k_real_event_0301, sizeof k_real_event_0301);
    xrd_viture_msg m;
    assert_true(xrd_viture_parse(buf, sizeof buf, &m));
    assert_int_equal(m.kind, XRD_VITURE_KIND_REPLY);
    assert_int_equal(m.cmd_id, 0x0301);
    assert_int_equal(m.len, 1);
    assert_int_equal(m.data[0], 0x08);
    /* Not a reply to any mode or IMU command: skipped while one waits. */
    assert_false(xrd_viture_is_reply(&m, XRD_VITURE_CMD_GET_MODE));
    assert_false(xrd_viture_is_reply(&m, XRD_VITURE_CMD_SET_MODE));
    assert_false(xrd_viture_is_reply(&m, XRD_VITURE_CMD_IMU));
}

static void parse_real_imu(void **state)
{
    (void)state;
    uint8_t buf[64] = {0};
    memcpy(buf, k_real_imu, sizeof k_real_imu);
    xrd_viture_msg m;
    assert_true(xrd_viture_parse(buf, sizeof buf, &m));
    assert_int_equal(m.kind, XRD_VITURE_KIND_IMU);
    float roll, pitch, yaw;
    assert_true(xrd_viture_imu_ypr(&m, &roll, &pitch, &yaw));
    assert_true(fabsf(roll - 1.503f) < 1e-3f);
    assert_true(fabsf(pitch - 83.430f) < 1e-3f);
    assert_true(fabsf(yaw - 41.814f) < 1e-3f);
}

static void parse_truncated(void **state)
{
    (void)state;
    uint8_t buf[64];
    const uint8_t d[12] = {0};
    make_imu(buf, 0, d, sizeof d);
    xrd_viture_msg m;
    assert_false(xrd_viture_parse(buf, 0, &m));
    assert_false(xrd_viture_parse(buf, 17, &m));
    assert_false(xrd_viture_parse(buf, 0x12 + 11, &m)); /* frame reaches past the buffer */
    assert_false(xrd_viture_parse(NULL, 64, &m));

    /* A length field below 12, with a CRC that matches it. */
    xrd_viture_cmd(1, NULL, 0, buf);
    buf[4] = 11;
    uint16_t crc = xrd_viture_crc(buf + 4, 11 + 2);
    buf[2] = (uint8_t)(crc & 0xFF);
    buf[3] = (uint8_t)(crc >> 8);
    assert_false(xrd_viture_parse(buf, sizeof buf, &m));

    /* A length field past the 64-byte report. */
    buf[4] = 59;
    assert_false(xrd_viture_parse(buf, sizeof buf, &m));
}

static void imu_big_endian(void **state)
{
    (void)state;
    const uint8_t d[12] = {0x3F, 0x80, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00,
                           0xC0, 0x40, 0x00, 0x00};
    uint8_t buf[64];
    make_imu(buf, 7, d, sizeof d);
    xrd_viture_msg m;
    assert_true(xrd_viture_parse(buf, sizeof buf, &m));
    float r, p, y;
    assert_true(xrd_viture_imu_ypr(&m, &r, &p, &y));
    assert_float_equal(r, 1.0f, TOL);
    assert_float_equal(p, 2.0f, TOL);
    assert_float_equal(y, -3.0f, TOL);

    m.len = 11;
    assert_false(xrd_viture_imu_ypr(&m, &r, &p, &y));
}

static void rotate_fwd(xrd_quat q, float out[3])
{
    const float fwd[3] = {0, 0, -1};
    xrd_quat_rotate(q, fwd, out);
}

static void to_gl_level_forward(void **state)
{
    (void)state;
    xrd_quat q = xrd_viture_to_gl(0, 0, 0);
    assert_float_equal(q.w, 1.0f, 1e-6);
    assert_float_equal(q.x, 0.0f, 1e-6);
    assert_float_equal(q.y, 0.0f, 1e-6);
    assert_float_equal(q.z, 0.0f, 1e-6);
}

static void to_gl_yaw_left(void **state)
{
    (void)state;
    float v[3];
    rotate_fwd(xrd_viture_to_gl(0, 0, 30), v);
    assert_float_equal(v[0], -0.5f, 1e-5);       /* toward -x: looking left */
    assert_float_equal(v[1], 0.0f, 1e-5);
    assert_float_equal(v[2], -0.8660254f, 1e-5);
}

static void to_gl_pitch_nwu(void **state)
{
    (void)state;
    float v[3];
    rotate_fwd(xrd_viture_to_gl(0, 20, 0), v);
    const double r = 20.0 * 3.14159265358979323846 / 180.0;
    assert_float_equal(v[0], 0.0f, 1e-5);
    assert_float_equal(v[1], (float)-sin(r), 1e-5); /* toward -y: nose down */
    assert_float_equal(v[2], (float)-cos(r), 1e-5);
}

static void to_gl_roll_nwu(void **state)
{
    (void)state;
    /* Roll +90 about NWU forward: the head's up goes to the right (+x). */
    const float up[3] = {0, 1, 0};
    float v[3];
    xrd_quat_rotate(xrd_viture_to_gl(90, 0, 0), up, v);
    assert_float_equal(v[0], 1.0f, 1e-5);
    assert_float_equal(v[1], 0.0f, 1e-5);
    assert_float_equal(v[2], 0.0f, 1e-5);
}

int main(void)
{
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(crc_ccitt_check),
        cmocka_unit_test(cmd_imu_on_layout),
        cmocka_unit_test(cmd_too_long),
        cmocka_unit_test(get_mode_frame),
        cmocka_unit_test(set_mode_frame),
        cmocka_unit_test(is_reply_matches),
        cmocka_unit_test(parse_roundtrip),
        cmocka_unit_test(parse_bad_crc),
        cmocka_unit_test(parse_bad_header),
        cmocka_unit_test(parse_real_reply),
        cmocka_unit_test(parse_real_mode_reply),
        cmocka_unit_test(parse_real_set_reply),
        cmocka_unit_test(parse_real_mode_120_reply),
        cmocka_unit_test(parse_real_event),
        cmocka_unit_test(parse_real_imu),
        cmocka_unit_test(parse_truncated),
        cmocka_unit_test(imu_big_endian),
        cmocka_unit_test(to_gl_level_forward),
        cmocka_unit_test(to_gl_yaw_left),
        cmocka_unit_test(to_gl_pitch_nwu),
        cmocka_unit_test(to_gl_roll_nwu),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
