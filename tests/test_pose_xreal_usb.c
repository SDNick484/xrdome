#define _POSIX_C_SOURCE 200809L /* pthread */

#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <setjmp.h>
#include <stdint.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cmocka.h>

#include "pose/pose.h"
#include "pose/pose_internal.h"
#include "pose/xreal_proto.h"
#include "track/tracker.h"
#include "util/timing.h"

#define DEADLINE_NS 3000000000ull /* 3 s */
#define RING 32
#define MAX_WRITES 64
#define D2R (3.14159265358979323846 / 180.0)

/* The glasses' config as the fake serves it: biases 0, padded so that it
 * takes several 0x15 parts. */
static const char CONFIG[] =
    "{\"display\": {\"resolution\": [1920, 1080]}, \"IMU\": {\"device_1\": "
    "{\"accel_bias\": [0.0, 0.0, 0.0], \"gyro_bias\": [0.0, 0.0, 0.0]}}, \"pad\": "
    "\"................................................................................\"}";

/* One fake interface: a ring of reports to read, the reports written, and
 * the glasses' side of the protocol. Shared with the backend's reader
 * thread, so everything goes through the mutex. */
typedef struct {
    pthread_mutex_t mu;
    uint8_t ring[RING][64];
    uint64_t ring_ready[RING];
    int head, tail;
    bool fail;
    uint8_t writes[MAX_WRITES][64];
    int nwrites;
    bool answer; /* reply to commands */
    int drop_replies;
    uint64_t reply_delay_ns;
    /* IMU side */
    bool no_config;       /* 0x14 answers length 0 */
    size_t config_pos;
    bool corrupt_next_reply; /* one reply with a bad CRC before the good one */
    int gen_left;         /* data packets still to make up */
    uint64_t gen_ts;
    float gen_rate;       /* deg/s about the crate's +y (left) */
    bool gen_zero_div;    /* the next made-up packet has a zero divisor */
    /* MCU side */
    uint8_t mode;
    uint8_t set_status;
    const uint8_t *reply_frame; /* when set, every command's reply is these 64 bytes */
    bool watch;
    pthread_t owner;
    int foreign_reads;
} fake_ep;

static void fake_init(fake_ep *f)
{
    memset(f, 0, sizeof *f);
    pthread_mutex_init(&f->mu, NULL);
    f->answer = true;
    f->mode = XRD_XREAL_MODE_MIRROR_60;
    f->gen_ts = 5000000000ull;
}

static void push_locked(fake_ep *f, const uint8_t *buf, uint64_t ready)
{
    if ((f->tail + 1) % RING == f->head)
        fail_msg("fake ring full");
    memcpy(f->ring[f->tail], buf, 64);
    f->ring_ready[f->tail] = ready;
    f->tail = (f->tail + 1) % RING;
}

static void put_i24(uint8_t *p, int32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
}

/* A data packet: 1 g up (raw z), gyro raw z = rate deg/s. */
static void make_sample(uint8_t out[64], uint64_t ts, float rate, bool zero_div)
{
    memset(out, 0, 64);
    out[0] = 0x01;
    out[1] = 0x02;
    for (int i = 0; i < 8; i++)
        out[4 + i] = (uint8_t)((ts >> (8 * i)) & 0xFF);
    const uint32_t div = 1u << 24;
    out[12] = 4000 & 0xFF;
    out[13] = 4000 >> 8;
    if (!zero_div)
        out[17] = 0x01; /* div = 2^24, LE at 14 */
    put_i24(out + 24, (int32_t)lround(rate * (double)div / 4000.0));
    out[27] = 32;
    out[32] = 0x01;
    put_i24(out + 39, (int32_t)(div / 32)); /* 1 g on raw z */
}

static int fake_read(void *ctx, uint8_t *buf, size_t len, int timeout_ms)
{
    fake_ep *f = ctx;
    pthread_mutex_lock(&f->mu);
    if (f->fail) {
        pthread_mutex_unlock(&f->mu);
        return -1;
    }
    if (f->watch && !pthread_equal(pthread_self(), f->owner))
        f->foreign_reads++;
    if (f->head != f->tail && xrd_now_ns() >= f->ring_ready[f->head]) {
        memcpy(buf, f->ring[f->head], len < 64 ? len : 64);
        f->head = (f->head + 1) % RING;
        pthread_mutex_unlock(&f->mu);
        return (int)(len < 64 ? len : 64);
    }
    if (f->head == f->tail && f->gen_left > 0 && len >= 64) {
        make_sample(buf, f->gen_ts, f->gen_rate, f->gen_zero_div);
        f->gen_zero_div = false;
        f->gen_ts += 1000000ull;
        f->gen_left--;
        pthread_mutex_unlock(&f->mu);
        return 64;
    }
    pthread_mutex_unlock(&f->mu);
    xrd_sleep_ns((uint64_t)(timeout_ms < 2 ? timeout_ms : 2) * 1000000ull);
    return 0;
}

/* Caller holds the mutex: queue a reply unless it is to be dropped. */
static void reply_locked(fake_ep *f, const uint8_t *frame)
{
    if (f->drop_replies > 0) {
        f->drop_replies--;
        return;
    }
    push_locked(f, frame, xrd_now_ns() + f->reply_delay_ns);
}

static int fake_imu_write(void *ctx, const uint8_t *buf, size_t len, int timeout_ms)
{
    (void)timeout_ms;
    fake_ep *f = ctx;
    pthread_mutex_lock(&f->mu);
    if (f->nwrites < MAX_WRITES && len <= 64)
        memcpy(f->writes[f->nwrites++], buf, len);
    xrd_xreal_imu_reply cmd;
    if (f->answer && xrd_xreal_parse_imu_reply(buf, len, &cmd)) {
        uint8_t r[64], data[56];
        uint16_t n = 0;
        if (cmd.cmd_id == XRD_XREAL_CMD_STREAM) {
            data[0] = 0;
            n = 1;
        } else if (cmd.cmd_id == XRD_XREAL_CMD_CONFIG_LEN) {
            uint32_t total = f->no_config ? 0 : (uint32_t)strlen(CONFIG);
            for (int i = 0; i < 4; i++)
                data[i] = (uint8_t)(total >> (8 * i));
            n = 4;
            f->config_pos = 0;
        } else if (cmd.cmd_id == XRD_XREAL_CMD_CONFIG_PART) {
            size_t left = strlen(CONFIG) - f->config_pos;
            n = (uint16_t)(left < 56 ? left : 56);
            memcpy(data, CONFIG + f->config_pos, n);
            f->config_pos += n;
        }
        xrd_xreal_imu_cmd(cmd.cmd_id, data, n, r);
        if (f->corrupt_next_reply) {
            uint8_t bad[64];
            memcpy(bad, r, 64);
            bad[2] ^= 0x5A;
            push_locked(f, bad, 0);
            f->corrupt_next_reply = false;
        }
        reply_locked(f, r);
    }
    pthread_mutex_unlock(&f->mu);
    return (int)len;
}

static int fake_mcu_write(void *ctx, const uint8_t *buf, size_t len, int timeout_ms)
{
    (void)timeout_ms;
    fake_ep *f = ctx;
    pthread_mutex_lock(&f->mu);
    if (f->nwrites < MAX_WRITES && len <= 64)
        memcpy(f->writes[f->nwrites++], buf, len);
    xrd_xreal_mcu_msg m;
    if (f->reply_frame) {
        reply_locked(f, f->reply_frame);
    } else if (f->answer && xrd_xreal_parse_mcu(buf, len, &m)) {
        uint8_t r[64];
        if (m.cmd_id == XRD_XREAL_MCU_GET_MODE) {
            const uint8_t d[5] = {0, f->mode, 0, 0, 0};
            xrd_xreal_mcu_cmd(m.cmd_id, m.request_id, d, 5, r);
            reply_locked(f, r);
        } else if (m.cmd_id == XRD_XREAL_MCU_SET_MODE && m.len == 1) {
            if (f->set_status == 0)
                f->mode = m.data[0];
            xrd_xreal_mcu_cmd(m.cmd_id, m.request_id, &f->set_status, 1, r);
            reply_locked(f, r);
        }
    }
    pthread_mutex_unlock(&f->mu);
    return (int)len;
}

static int fake_nwrites(fake_ep *f)
{
    pthread_mutex_lock(&f->mu);
    int n = f->nwrites;
    pthread_mutex_unlock(&f->mu);
    return n;
}

static void fake_gen(fake_ep *f, int count, float rate)
{
    pthread_mutex_lock(&f->mu);
    f->gen_left = count;
    f->gen_rate = rate;
    pthread_mutex_unlock(&f->mu);
}

typedef struct {
    fake_ep imu, mcu;
} fakes;

static int setup(void **state)
{
    fakes *f = calloc(1, sizeof *f);
    assert_non_null(f);
    fake_init(&f->imu);
    fake_init(&f->mcu);
    *state = f;
    return 0;
}

static int teardown(void **state)
{
    fakes *f = *state;
    pthread_mutex_destroy(&f->imu.mu);
    pthread_mutex_destroy(&f->mcu.mu);
    free(f);
    return 0;
}

static xrd_pose_source *make_src(fakes *f)
{
    xrd_usb_io imu = {.read = fake_read, .write = fake_imu_write, .ctx = &f->imu};
    xrd_usb_io mcu = {.read = fake_read, .write = fake_mcu_write, .ctx = &f->mcu};
    xrd_pose_source *s = xrd_pose_xreal_usb_alloc_io(&imu, &mcu);
    assert_non_null(s);
    return s;
}

static xrd_pose_source *open_src(fakes *f, const char *args)
{
    xrd_pose_source *s = make_src(f);
    if (s->open(s, args) != 0)
        fail_msg("open failed: %s", xrd_pose_xreal_open_error(s));
    return s;
}

static bool wait_pose(xrd_pose_source *s, uint32_t min_seq, xrd_pose *out)
{
    uint64_t end = xrd_now_ns() + DEADLINE_NS;
    do {
        if (s->latest(s, out) == 0 && out->seq >= min_seq)
            return true;
        xrd_sleep_ns(500000);
    } while (xrd_now_ns() < end);
    return false;
}

static bool wait_calibrated(xrd_pose_source *s)
{
    uint64_t end = xrd_now_ns() + DEADLINE_NS;
    do {
        if (!xrd_pose_calibrating(s))
            return true;
        xrd_sleep_ns(1000000);
    } while (xrd_now_ns() < end);
    return false;
}

/* Calibrated: 5.2 s of still packets (device time), all read. */
static xrd_pose_source *open_calibrated(fakes *f, const char *args, xrd_pose *p)
{
    xrd_pose_source *s = open_src(f, args);
    fake_gen(&f->imu, 5200, 0);
    assert_true(wait_pose(s, 5200, p));
    assert_false(xrd_pose_calibrating(s));
    return s;
}

static double heading_deg(xrd_quat q)
{
    const float fwd[3] = {0, 0, -1};
    float v[3];
    xrd_quat_rotate(q, fwd, v);
    return atan2(-(double)v[0], -(double)v[2]) / D2R;
}

static void quiet_log(const char *msg, void *user)
{
    (void)msg;
    (void)user;
}

static uint8_t written_cmd(fake_ep *f, int i)
{
    pthread_mutex_lock(&f->mu);
    uint8_t c = f->writes[i][7];
    pthread_mutex_unlock(&f->mu);
    return c;
}

/* Open: stream off, the config length, its parts, stream on, as the crate
 * does; nothing on the MCU interface. */
static void open_sequence(void **state)
{
    fakes *f = *state;
    xrd_pose_source *s = open_src(f, "");
    assert_string_equal(s->name, "xreal-usb");
    int n = fake_nwrites(&f->imu);
    size_t parts = (strlen(CONFIG) + 55) / 56;
    assert_int_equal(n, 2 + 1 + (int)parts);
    uint8_t want[64];
    const uint8_t off = 0, on = 1;
    xrd_xreal_imu_cmd(XRD_XREAL_CMD_STREAM, &off, 1, want);
    pthread_mutex_lock(&f->imu.mu);
    assert_memory_equal(f->imu.writes[0], want, 64);
    xrd_xreal_imu_cmd(XRD_XREAL_CMD_STREAM, &on, 1, want);
    assert_memory_equal(f->imu.writes[n - 1], want, 64);
    pthread_mutex_unlock(&f->imu.mu);
    assert_int_equal(written_cmd(&f->imu, 1), XRD_XREAL_CMD_CONFIG_LEN);
    for (int i = 2; i < n - 1; i++)
        assert_int_equal(written_cmd(&f->imu, i), XRD_XREAL_CMD_CONFIG_PART);
    assert_true(xrd_pose_xreal_has_config_bias(s));
    assert_int_equal(fake_nwrites(&f->mcu), 0);
    xrd_pose p;
    assert_int_equal(s->latest(s, &p), 1); /* no sample yet */
    assert_true(xrd_pose_calibrating(s));
    xrd_pose_source_destroy(s);
}

/* Without a config the backend runs with biases 0. */
static void open_without_config(void **state)
{
    fakes *f = *state;
    f->imu.no_config = true;
    xrd_pose_source *s = open_src(f, "");
    assert_false(xrd_pose_xreal_has_config_bias(s));
    assert_int_equal(fake_nwrites(&f->imu), 3);
    xrd_pose_source_destroy(s);
}

static void open_fails_without_reply(void **state)
{
    fakes *f = *state;
    f->imu.answer = false;
    xrd_pose_source *s = make_src(f);
    uint64_t t0 = xrd_now_ns();
    assert_int_equal(s->open(s, ""), -1);
    uint64_t took = xrd_now_ns() - t0;
    assert_true(took >= 900000000ull);
    assert_true(took < 3000000000ull);
    assert_non_null(strstr(xrd_pose_xreal_open_error(s),
                           "xreal-usb: the glasses did not answer on the IMU interface"));
    assert_false(xrd_pose_calibrating(s));
    xrd_pose_source_destroy(s); /* close after a failed open is safe */
}

/* Calibrating from open until 5 s of still samples have been seen (device
 * time); the view holds its heading meanwhile. */
static void calibrating_until_done(void **state)
{
    fakes *f = *state;
    xrd_pose_source *s = open_src(f, "");
    assert_true(xrd_pose_calibrating(s));
    fake_gen(&f->imu, 4000, 0); /* 4 s: not enough */
    xrd_pose p;
    assert_true(wait_pose(s, 4000, &p));
    assert_true(xrd_pose_calibrating(s));
    fake_gen(&f->imu, 1200, 0);
    assert_true(wait_pose(s, 5200, &p));
    assert_true(wait_calibrated(s));
    assert_true(fabs(heading_deg(p.q)) < 0.01);
    assert_int_equal(xrd_pose_xreal_dropped(s), 0);
    xrd_pose_source_destroy(s);
}

/* Motion during calibration restarts it. */
static void motion_restarts_calibration(void **state)
{
    fakes *f = *state;
    xrd_pose_source *s = open_src(f, "");
    xrd_pose p;
    fake_gen(&f->imu, 3000, 0);
    assert_true(wait_pose(s, 3000, &p));
    fake_gen(&f->imu, 300, 40); /* a turn */
    assert_true(wait_pose(s, 3300, &p));
    fake_gen(&f->imu, 3000, 0);
    assert_true(wait_pose(s, 6300, &p));
    assert_true(xrd_pose_calibrating(s)); /* 3 s still since the turn */
    fake_gen(&f->imu, 2400, 0);
    assert_true(wait_pose(s, 8700, &p));
    assert_true(wait_calibrated(s));
    xrd_pose_source_destroy(s);
}

/* After calibration, half a second at 180 deg/s left: 90 degrees left. */
static void yaw_left_after_calibration(void **state)
{
    fakes *f = *state;
    xrd_pose p;
    xrd_pose_source *s = open_calibrated(f, "", &p);
    uint64_t before = xrd_now_ns();
    fake_gen(&f->imu, 500, 180);
    assert_true(wait_pose(s, 5700, &p));
    assert_float_equal(heading_deg(p.q), 90.0, 0.2);
    assert_true(p.t_mono_ns >= before && p.t_mono_ns <= xrd_now_ns());
    xrd_pose_source_destroy(s);
}

static void sign_options_apply(void **state)
{
    fakes *f = *state;
    xrd_pose p;
    xrd_pose_source *s = open_calibrated(f, "yaw=-1,pitch=1,roll=1", &p);
    fake_gen(&f->imu, 500, 180);
    assert_true(wait_pose(s, 5700, &p));
    assert_float_equal(heading_deg(p.q), -90.0, 0.2);
    xrd_pose_source_destroy(s);
}

/* A command reply with a bad CRC is dropped and counted (the good one after
 * it is taken), and so is a data packet that cannot be used; the IMU data
 * packets carry no checksum the crate knows of. */
static void bad_checksum_dropped(void **state)
{
    fakes *f = *state;
    f->imu.corrupt_next_reply = true; /* before the stream-off reply */
    xrd_pose_source *s = open_src(f, "");
    assert_int_equal(xrd_pose_xreal_dropped(s), 1);
    pthread_mutex_lock(&f->imu.mu);
    f->imu.gen_zero_div = true;
    pthread_mutex_unlock(&f->imu.mu);
    fake_gen(&f->imu, 10, 0);
    xrd_pose p;
    assert_true(wait_pose(s, 9, &p));
    xrd_sleep_ns(20000000ull);
    assert_int_equal(s->latest(s, &p), 0);
    assert_int_equal(p.seq, 9);
    assert_int_equal(xrd_pose_xreal_dropped(s), 2);
    xrd_pose_source_destroy(s);
}

static void read_error_goes_stale(void **state)
{
    fakes *f = *state;
    xrd_pose_source *s = open_src(f, "");
    xrd_tracker *t = xrd_tracker_new(s);
    assert_non_null(t);
    xrd_tracker_set_log(t, quiet_log, NULL);
    fake_gen(&f->imu, 5, 0);
    xrd_pose p;
    assert_true(wait_pose(s, 5, &p));
    xrd_tracker_view(t, p.t_mono_ns);
    assert_false(xrd_tracker_is_stale(t));

    pthread_mutex_lock(&f->imu.mu);
    f->imu.fail = true;
    pthread_mutex_unlock(&f->imu.mu);
    xrd_sleep_ns(60000000);
    xrd_pose q;
    assert_int_equal(s->latest(s, &q), 0);
    assert_int_equal(q.seq, p.seq);
    assert_int_equal(q.t_mono_ns, p.t_mono_ns);
    xrd_tracker_view(t, p.t_mono_ns + XRD_STALE_NS + 1);
    assert_true(xrd_tracker_is_stale(t));

    pthread_mutex_lock(&f->imu.mu);
    f->imu.fail = false;
    pthread_mutex_unlock(&f->imu.mu);
    fake_gen(&f->imu, 1, 0);
    assert_true(wait_pose(s, 6, &q));
    xrd_tracker_view(t, q.t_mono_ns);
    assert_false(xrd_tracker_is_stale(t));
    xrd_tracker_free(t);
    xrd_pose_source_destroy(s);
}

static void close_sends_stream_off(void **state)
{
    fakes *f = *state;
    xrd_pose_source *s = open_src(f, "");
    int before = fake_nwrites(&f->imu);
    xrd_pose_source_destroy(s);
    int n = fake_nwrites(&f->imu);
    assert_int_equal(n, before + 1);
    uint8_t want[64];
    const uint8_t off = 0;
    xrd_xreal_imu_cmd(XRD_XREAL_CMD_STREAM, &off, 1, want);
    assert_memory_equal(f->imu.writes[n - 1], want, 64);
}

static void injected_rejects_transport_and_bad_args(void **state)
{
    fakes *f = *state;
    const char *bad[] = {"fd=3", "dev=/dev/null", "imu_in=0x83", "mcu_out=0x04", "yaw=2",
                         "pitch=", "bogus=1", "roll"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        xrd_pose_source *s = make_src(f);
        assert_int_equal(s->open(s, bad[i]), -1);
        assert_true(xrd_pose_xreal_open_error(s)[0] != '\0');
        free(s);
    }
    assert_int_equal(fake_nwrites(&f->imu), 0);
    assert_int_equal(fake_nwrites(&f->mcu), 0);
}

static void spec_strings(void **state)
{
    (void)state;
    char err[256] = "";
#ifdef __linux__
    assert_null(xrd_pose_source_create("xreal-usb:imu_in=0x83,mcu_in=0x84,mcu_out=0x04", err,
                                       sizeof err));
    assert_non_null(strstr(err, "fd=N or dev="));
    assert_null(xrd_pose_source_create("xreal-usb:fd=3", err, sizeof err));
    assert_non_null(strstr(err, "needs imu_in, mcu_in and mcu_out"));
    assert_null(xrd_pose_source_create("xreal-usb:fd=3,imu_in=0x83,mcu_in=0x84", err, sizeof err));
    assert_non_null(strstr(err, "needs imu_in"));
    assert_null(xrd_pose_source_create("xreal-usb:fd=3,dev=/x,imu_in=0x83,mcu_in=0x84,mcu_out=4",
                                       err, sizeof err));
    assert_non_null(strstr(err, "not both"));
    assert_null(xrd_pose_source_create(
        "xreal-usb:dev=/nonexistent/usb/001/002,imu_in=0x83,mcu_in=0x84,mcu_out=0x04", err,
        sizeof err));
    assert_non_null(strstr(err, "cannot open"));
#else
    assert_null(xrd_pose_source_create("xreal-usb:fd=3,imu_in=0x83,mcu_in=0x84,mcu_out=0x04", err,
                                       sizeof err));
    assert_string_equal(err, "xreal-usb: Linux and Android only");
#endif
    /* Endpoints of the wrong direction or out of range: refused everywhere
     * (on other systems the platform message comes first). */
    const char *bad[] = {"imu_in=0x03", "mcu_out=0x84", "mcu_in=0", "imu_out=256",
                         "imu_in=x", "mcu_in=0xF4"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        char spec[96];
        snprintf(spec, sizeof spec, "xreal-usb:fd=3,%s", bad[i]);
        assert_null(xrd_pose_source_create(spec, err, sizeof err));
#ifdef __linux__
        assert_non_null(strstr(err, "invalid"));
#endif
    }
}

static void dropped_and_calibrating_other_backends(void **state)
{
    (void)state;
    char err[64];
    assert_int_equal(xrd_pose_xreal_dropped(NULL), 0);
    assert_false(xrd_pose_calibrating(NULL));
    xrd_pose_source *s = xrd_pose_source_create("null", err, sizeof err);
    assert_non_null(s);
    assert_int_equal(xrd_pose_xreal_dropped(s), 0);
    assert_false(xrd_pose_calibrating(s));
    assert_false(xrd_pose_xreal_has_config_bias(s));
    xrd_pose_source_destroy(s);
}

/* The GET reply an Air 2 Pro sent on 2026-12-07 (mode 1, mirror 60 Hz)
 * reads as XRD_DISPLAY_MODE_1080. */
static void display_mode_real_reply(void **state)
{
    fakes *f = *state;
    char path[512];
    snprintf(path, sizeof path, "%s/fixtures/xreal/mcu_get_mode_reply.bin", XRD_TESTS_DIR);
    FILE *fp = fopen(path, "rb");
    assert_non_null(fp);
    uint8_t real[64];
    assert_int_equal(fread(real, 1, 64, fp), 64);
    fclose(fp);
    xrd_pose_source *s = open_src(f, "");
    pthread_mutex_lock(&f->mcu.mu);
    f->mcu.reply_frame = real;
    pthread_mutex_unlock(&f->mcu.mu);
    int mode = 0;
    assert_int_equal(xrd_pose_display_mode(s, &mode), 0);
    assert_int_equal(mode, XRD_DISPLAY_MODE_1080);
    pthread_mutex_lock(&f->mcu.mu);
    f->mcu.reply_frame = NULL;
    pthread_mutex_unlock(&f->mcu.mu);
    uint8_t want[64];
    xrd_xreal_mcu_cmd(XRD_XREAL_MCU_GET_MODE, 0x1337, NULL, 0, want);
    assert_memory_equal(f->mcu.writes[0], want, 64);
    xrd_pose_source_destroy(s);
}

static void set_display_mode_switches(void **state)
{
    fakes *f = *state;
    xrd_pose_source *s = open_src(f, "");
    assert_int_equal(xrd_pose_set_display_mode(s, XRD_DISPLAY_MODE_SBS_3840), 0);
    pthread_mutex_lock(&f->mcu.mu);
    const uint8_t *w = f->mcu.writes[f->mcu.nwrites - 1];
    assert_int_equal(w[15], XRD_XREAL_MCU_SET_MODE);
    assert_int_equal(w[22], XRD_XREAL_MODE_SBS_60);
    assert_int_equal(f->mcu.mode, XRD_XREAL_MODE_SBS_60);
    pthread_mutex_unlock(&f->mcu.mu);
    int mode = 0;
    assert_int_equal(xrd_pose_display_mode(s, &mode), 0);
    assert_int_equal(mode, XRD_DISPLAY_MODE_SBS_3840);
    assert_int_equal(xrd_pose_set_display_mode(s, XRD_DISPLAY_MODE_1080), 0);
    assert_int_equal(xrd_pose_display_mode(s, &mode), 0);
    assert_int_equal(mode, XRD_DISPLAY_MODE_1080);
    xrd_pose_source_destroy(s);
}

/* An XREAL-only mode (mirror 72 Hz) reads as XRD_XREAL_DISPLAY_MODE_OTHER
 * and can be restored. */
static void other_mode_round_trip(void **state)
{
    fakes *f = *state;
    f->mcu.mode = XRD_XREAL_MODE_MIRROR_72;
    xrd_pose_source *s = open_src(f, "");
    int read = 0;
    assert_int_equal(xrd_pose_display_mode(s, &read), 0);
    assert_int_equal(read, XRD_XREAL_DISPLAY_MODE_OTHER(XRD_XREAL_MODE_MIRROR_72));
    assert_int_equal(xrd_pose_set_display_mode(s, XRD_DISPLAY_MODE_SBS_3840), 0);
    assert_int_equal(xrd_pose_set_display_mode(s, read), 0);
    pthread_mutex_lock(&f->mcu.mu);
    assert_int_equal(f->mcu.mode, XRD_XREAL_MODE_MIRROR_72);
    pthread_mutex_unlock(&f->mcu.mu);
    xrd_pose_source_destroy(s);
}

static void set_rejects_unknown_modes(void **state)
{
    fakes *f = *state;
    xrd_pose_source *s = open_src(f, "");
    const int bad[] = {0, 1, 3, 0x30, 0x36, 0x102, 0x10C, -1};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        assert_int_equal(xrd_pose_set_display_mode(s, bad[i]), -1);
        assert_int_equal(errno, EINVAL);
    }
    assert_int_equal(fake_nwrites(&f->mcu), 0);
    xrd_pose_source_destroy(s);
}

static void set_refused_is_error(void **state)
{
    fakes *f = *state;
    f->mcu.set_status = 1;
    xrd_pose_source *s = open_src(f, "");
    assert_int_equal(xrd_pose_set_display_mode(s, XRD_DISPLAY_MODE_SBS_3840), -1);
    assert_int_equal(errno, EIO);
    int mode = 0;
    assert_int_equal(xrd_pose_display_mode(s, &mode), 0);
    assert_int_equal(mode, XRD_DISPLAY_MODE_1080);
    xrd_pose_source_destroy(s);
}

static void set_then_read_without_replies(void **state)
{
    fakes *f = *state;
    xrd_pose_source *s = open_src(f, "");
    pthread_mutex_lock(&f->mcu.mu);
    f->mcu.drop_replies = 3;
    pthread_mutex_unlock(&f->mcu.mu);
    assert_int_equal(xrd_pose_set_display_mode(s, XRD_DISPLAY_MODE_SBS_3840), 0);
    int mode = 0;
    assert_int_equal(xrd_pose_display_mode(s, &mode), 0);
    assert_int_equal(mode, XRD_DISPLAY_MODE_SBS_3840);
    xrd_pose_source_destroy(s);
}

static void read_without_reply_fails(void **state)
{
    fakes *f = *state;
    xrd_pose_source *s = open_src(f, "");
    pthread_mutex_lock(&f->mcu.mu);
    f->mcu.drop_replies = 2;
    pthread_mutex_unlock(&f->mcu.mu);
    int mode = 1234;
    assert_int_equal(xrd_pose_display_mode(s, &mode), -1);
    assert_int_equal(errno, ETIMEDOUT);
    assert_int_equal(mode, 1234);
    xrd_pose_source_destroy(s);
}

static void mode_needs_open_source(void **state)
{
    fakes *f = *state;
    xrd_pose_source *s = make_src(f);
    int mode = 0;
    assert_int_equal(xrd_pose_display_mode(s, &mode), -1);
    assert_int_equal(errno, EBADF);
    assert_int_equal(xrd_pose_set_display_mode(s, XRD_DISPLAY_MODE_SBS_3840), -1);
    assert_int_equal(errno, EBADF);
    assert_false(xrd_pose_calibrating(s));
    free(s);
}

/* While a mode command waits for its (late) reply the reader does not read
 * the MCU interface; once none waits, it drains it again. */
static void mode_reply_not_drained(void **state)
{
    fakes *f = *state;
    f->mcu.mode = XRD_XREAL_MODE_SBS_60;
    xrd_pose_source *s = open_src(f, "");
    pthread_mutex_lock(&f->mcu.mu);
    f->mcu.reply_delay_ns = 350000000ull;
    f->mcu.owner = pthread_self();
    f->mcu.foreign_reads = 0;
    f->mcu.watch = true;
    pthread_mutex_unlock(&f->mcu.mu);
    int mode = 0;
    assert_int_equal(xrd_pose_display_mode(s, &mode), 0);
    assert_int_equal(mode, XRD_DISPLAY_MODE_SBS_3840);
    pthread_mutex_lock(&f->mcu.mu);
    int foreign = f->mcu.foreign_reads;
    f->mcu.reply_delay_ns = 0;
    f->mcu.foreign_reads = 0;
    pthread_mutex_unlock(&f->mcu.mu);
    assert_int_equal(foreign, 0);
    xrd_sleep_ns(250000000ull);
    pthread_mutex_lock(&f->mcu.mu);
    f->mcu.watch = false;
    foreign = f->mcu.foreign_reads;
    pthread_mutex_unlock(&f->mcu.mu);
    assert_true(foreign >= 1);
    xrd_pose_source_destroy(s);
}

int main(void)
{
#define T(fn) cmocka_unit_test_setup_teardown(fn, setup, teardown)
    const struct CMUnitTest tests[] = {
        T(open_sequence),
        T(open_without_config),
        T(open_fails_without_reply),
        T(calibrating_until_done),
        T(motion_restarts_calibration),
        T(yaw_left_after_calibration),
        T(sign_options_apply),
        T(bad_checksum_dropped),
        T(read_error_goes_stale),
        T(close_sends_stream_off),
        T(injected_rejects_transport_and_bad_args),
        cmocka_unit_test(spec_strings),
        cmocka_unit_test(dropped_and_calibrating_other_backends),
        T(display_mode_real_reply),
        T(set_display_mode_switches),
        T(other_mode_round_trip),
        T(set_rejects_unknown_modes),
        T(set_refused_is_error),
        T(set_then_read_without_replies),
        T(read_without_reply_fails),
        T(mode_needs_open_source),
        T(mode_reply_not_drained),
    };
#undef T
    return cmocka_run_group_tests(tests, NULL, NULL);
}
