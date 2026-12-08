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
#include "pose/viture_proto.h"
#include "track/tracker.h"
#include "util/timing.h"

#define TOL 1e-4
#define DEADLINE_NS 500000000ull /* 500 ms */
#define RING 32
#define MAX_WRITES 16

/* One fake endpoint pair: a ring of reports to read, the reports written,
 * and, for the MCU, an automatic reply to each command. Shared with the
 * backend's reader thread, so everything goes through the mutex. */
typedef struct {
    pthread_mutex_t mu;
    uint8_t ring[RING][64];
    int ring_len[RING];
    int head, tail; /* read at head, written at tail */
    bool fail;      /* read returns -1 */
    uint8_t writes[MAX_WRITES][64];
    int nwrites;
    bool auto_reply;
    uint16_t reply_id;
    uint8_t reply_status;
    const uint8_t *reply_frame; /* when set, the auto reply is these 64 bytes */
    const uint8_t *pre_reply;   /* when set, pushed (64 bytes) before each auto reply */
    /* Display mode, the glasses' side: with emulate_mode, a read (0x07) is
     * answered FF FD [0, mode] and a set (0x08) stores the mode and is
     * answered FF FD [set_status]. */
    bool emulate_mode;
    uint8_t mode;
    uint8_t set_status;
    int drop_replies;        /* the next n auto replies are never sent */
    uint64_t reply_delay_ns; /* an auto reply becomes readable this long after the write */
    uint64_t ring_ready[RING];
    /* Reads from a thread other than owner while watch is set. */
    bool watch;
    pthread_t owner;
    int foreign_reads;
} fake_ep;

static void fake_init(fake_ep *f)
{
    memset(f, 0, sizeof *f);
    pthread_mutex_init(&f->mu, NULL);
}

static void fake_destroy(fake_ep *f)
{
    pthread_mutex_destroy(&f->mu);
}

/* Caller holds the mutex. */
static void push_locked(fake_ep *f, const uint8_t *buf, int len)
{
    if ((f->tail + 1) % RING == f->head)
        fail_msg("fake ring full");
    memcpy(f->ring[f->tail], buf, (size_t)len);
    f->ring_len[f->tail] = len;
    f->ring_ready[f->tail] = 0;
    f->tail = (f->tail + 1) % RING;
}

static void fake_push(fake_ep *f, const uint8_t *buf, int len)
{
    pthread_mutex_lock(&f->mu);
    push_locked(f, buf, len);
    pthread_mutex_unlock(&f->mu);
}

static void fake_set_fail(fake_ep *f, bool on)
{
    pthread_mutex_lock(&f->mu);
    f->fail = on;
    pthread_mutex_unlock(&f->mu);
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
        int n = f->ring_len[f->head];
        if ((size_t)n > len)
            n = (int)len;
        memcpy(buf, f->ring[f->head], (size_t)n);
        f->head = (f->head + 1) % RING;
        pthread_mutex_unlock(&f->mu);
        return n;
    }
    pthread_mutex_unlock(&f->mu);
    xrd_sleep_ns((uint64_t)(timeout_ms < 2 ? timeout_ms : 2) * 1000000ull);
    return 0;
}

static int fake_write(void *ctx, const uint8_t *buf, size_t len, int timeout_ms)
{
    (void)timeout_ms;
    fake_ep *f = ctx;
    pthread_mutex_lock(&f->mu);
    if (f->nwrites < MAX_WRITES && len <= 64)
        memcpy(f->writes[f->nwrites++], buf, len);
    if (f->auto_reply) {
        uint8_t reply[64];
        uint16_t cmd = len >= 0x10 ? (uint16_t)(buf[0x0E] | (buf[0x0F] << 8)) : 0;
        if (f->emulate_mode && cmd == XRD_VITURE_CMD_GET_MODE) {
            const uint8_t d[2] = {0, f->mode};
            xrd_viture_cmd(cmd, d, 2, reply);
            reply[1] = XRD_VITURE_KIND_REPLY;
        } else if (f->emulate_mode && cmd == XRD_VITURE_CMD_SET_MODE) {
            if (f->set_status == 0)
                f->mode = buf[0x12];
            xrd_viture_cmd(cmd, &f->set_status, 1, reply);
            reply[1] = XRD_VITURE_KIND_REPLY;
        } else if (f->reply_frame) {
            memcpy(reply, f->reply_frame, 64);
        } else {
            xrd_viture_cmd(f->reply_id, &f->reply_status, 1, reply);
        }
        if (f->pre_reply)
            push_locked(f, f->pre_reply, 64);
        if (f->drop_replies > 0) {
            f->drop_replies--;
        } else {
            push_locked(f, reply, 64);
            f->ring_ready[(f->tail + RING - 1) % RING] = xrd_now_ns() + f->reply_delay_ns;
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

typedef struct {
    fake_ep imu, mcu;
} fakes;

static int setup(void **state)
{
    fakes *f = calloc(1, sizeof *f);
    assert_non_null(f);
    fake_init(&f->imu);
    fake_init(&f->mcu);
    f->mcu.auto_reply = true; /* reply id 0, status 0: success */
    *state = f;
    return 0;
}

static int teardown(void **state)
{
    fakes *f = *state;
    fake_destroy(&f->imu);
    fake_destroy(&f->mcu);
    free(f);
    return 0;
}

static xrd_pose_source *make_src(fakes *f)
{
    xrd_usb_io imu = {.read = fake_read, .write = NULL, .ctx = &f->imu};
    xrd_usb_io mcu = {.read = fake_read, .write = fake_write, .ctx = &f->mcu};
    xrd_pose_source *s = xrd_pose_viture_usb_alloc_io(&imu, &mcu);
    assert_non_null(s);
    return s;
}

static xrd_pose_source *open_src(fakes *f, const char *args)
{
    xrd_pose_source *s = make_src(f);
    if (s->open(s, args) != 0)
        fail_msg("open failed: %s", xrd_pose_viture_open_error(s));
    return s;
}

/* An IMU report with roll, pitch, yaw as big-endian floats. */
static void imu_packet(uint8_t out[64], float roll, float pitch, float yaw)
{
    const float a[3] = {roll, pitch, yaw};
    uint8_t d[12];
    for (int i = 0; i < 3; i++) {
        uint32_t u;
        memcpy(&u, &a[i], sizeof u);
        d[4 * i] = (uint8_t)(u >> 24);
        d[4 * i + 1] = (uint8_t)(u >> 16);
        d[4 * i + 2] = (uint8_t)(u >> 8);
        d[4 * i + 3] = (uint8_t)u;
    }
    assert_int_equal(xrd_viture_cmd(0, d, sizeof d, out), 64);
    out[1] = 0xFC;
    uint16_t crc = xrd_viture_crc(out + 4, 12 + 12 + 2);
    out[2] = (uint8_t)(crc & 0xFF);
    out[3] = (uint8_t)(crc >> 8);
}

static void push_ypr(fakes *f, float roll, float pitch, float yaw)
{
    uint8_t p[64];
    imu_packet(p, roll, pitch, yaw);
    fake_push(&f->imu, p, 64);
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

static void expect_fwd(xrd_quat q, float x, float y, float z)
{
    const float fwd[3] = {0, 0, -1};
    float v[3];
    xrd_quat_rotate(q, fwd, v);
    assert_float_equal(v[0], x, TOL);
    assert_float_equal(v[1], y, TOL);
    assert_float_equal(v[2], z, TOL);
}

static void quiet_log(const char *msg, void *user)
{
    (void)msg;
    (void)user;
}

static void open_sends_imu_on(void **state)
{
    fakes *f = *state;
    xrd_pose_source *s = open_src(f, "");
    assert_string_equal(s->name, "viture-usb");
    assert_true(fake_nwrites(&f->mcu) >= 1);
    uint8_t want[64];
    const uint8_t on = 1;
    xrd_viture_cmd(XRD_VITURE_CMD_IMU, &on, 1, want);
    pthread_mutex_lock(&f->mcu.mu);
    assert_memory_equal(f->mcu.writes[0], want, 64);
    pthread_mutex_unlock(&f->mcu.mu);
    xrd_pose p;
    assert_int_equal(s->latest(s, &p), 1); /* no IMU packet yet */
    xrd_pose_source_destroy(s);
}

static void open_accepts_reply_with_cmd_id(void **state)
{
    fakes *f = *state;
    f->mcu.reply_id = XRD_VITURE_CMD_IMU; /* the decompiled SDK's reading */
    xrd_pose_source *s = open_src(f, "");
    xrd_pose_source_destroy(s);
}

/* The IMU-on reply a VITURE Pro XR sent on 2026-12-07: FF FD, id 0x15, data
 * status 0 and 1. The parser used to drop FD frames and open timed out. */
static void open_accepts_real_fd_reply(void **state)
{
    fakes *f = *state;
    static const uint8_t real[64] = {
        0xff, 0xfd, 0x98, 0xcc, 0x0e, 0x00, 0x00, 0x00, 0x00, 0x00, 0x92, 0x3f,
        0x7e, 0x01, 0x15, 0x00, 0x00, 0x00, 0x00, 0x01,
    };
    f->mcu.reply_frame = real;
    xrd_pose_source *s = open_src(f, "");
    xrd_pose_source_destroy(s);
}

static void open_fails_without_reply(void **state)
{
    fakes *f = *state;
    f->mcu.auto_reply = false;
    xrd_pose_source *s = make_src(f);
    uint64_t t0 = xrd_now_ns();
    assert_int_equal(s->open(s, ""), -1);
    uint64_t took = xrd_now_ns() - t0;
    assert_true(took >= 900000000ull);  /* waited about 1 s */
    assert_true(took < 3000000000ull);
    assert_non_null(strstr(xrd_pose_viture_open_error(s),
                           "viture-usb: the glasses did not start the IMU"));
    xrd_pose_source_destroy(s); /* close after a failed open is safe */
}

static void open_fails_on_error_status(void **state)
{
    fakes *f = *state;
    f->mcu.reply_status = 3;
    xrd_pose_source *s = make_src(f);
    assert_int_equal(s->open(s, ""), -1);
    assert_non_null(strstr(xrd_pose_viture_open_error(s), "did not start the IMU"));
    free(s);
}

static void open_skips_events_and_other_replies(void **state)
{
    fakes *f = *state;
    /* An event (id 0x40) and a reply to another command arrive first. */
    uint8_t ev[64];
    const uint8_t zero = 0;
    xrd_viture_cmd(0x40, &zero, 1, ev);
    fake_push(&f->mcu, ev, 64);
    xrd_viture_cmd(0x99, &zero, 1, ev);
    fake_push(&f->mcu, ev, 64);
    f->mcu.reply_status = 0;
    xrd_pose_source *s = open_src(f, "");
    xrd_pose_source_destroy(s);
}

static void latest_returns_newest(void **state)
{
    fakes *f = *state;
    xrd_pose_source *s = open_src(f, "");
    uint64_t before = xrd_now_ns();
    push_ypr(f, 0, 0, 10);
    push_ypr(f, 0, 0, 90);
    xrd_pose p;
    assert_true(wait_pose(s, 2, &p));
    assert_int_equal(p.seq, 2);
    expect_fwd(p.q, -1, 0, 0); /* yaw +90 NWU: looking left */
    assert_true(p.t_mono_ns >= before);
    assert_true(p.t_mono_ns <= xrd_now_ns());
    assert_int_equal(xrd_pose_viture_dropped(s), 0);
    xrd_pose_source_destroy(s);
}

static void sign_options_apply(void **state)
{
    fakes *f = *state;
    xrd_pose_source *s = open_src(f, "yaw=-1,pitch=-1,roll=1");
    push_ypr(f, 0, 0, 90);
    xrd_pose p;
    assert_true(wait_pose(s, 1, &p));
    expect_fwd(p.q, 1, 0, 0);
    push_ypr(f, 0, 30, 0); /* NWU nose down, flipped: up */
    assert_true(wait_pose(s, 2, &p));
    expect_fwd(p.q, 0, 0.5f, -0.8660254f);
    xrd_pose_source_destroy(s);
}

static void bad_checksum_dropped(void **state)
{
    fakes *f = *state;
    xrd_pose_source *s = open_src(f, "");
    uint8_t bad[64];
    imu_packet(bad, 0, 0, 45);
    bad[0x12] ^= 0x01;
    fake_push(&f->imu, bad, 64);
    push_ypr(f, 0, 0, 90);
    xrd_pose p;
    assert_true(wait_pose(s, 1, &p));
    assert_int_equal(p.seq, 1);
    expect_fwd(p.q, -1, 0, 0);
    assert_int_equal(xrd_pose_viture_dropped(s), 1);
    xrd_pose_source_destroy(s);
}

static void read_error_goes_stale(void **state)
{
    fakes *f = *state;
    xrd_pose_source *s = open_src(f, "");
    xrd_tracker *t = xrd_tracker_new(s);
    assert_non_null(t);
    xrd_tracker_set_log(t, quiet_log, NULL);

    push_ypr(f, 0, 0, 30);
    xrd_pose p;
    assert_true(wait_pose(s, 1, &p));
    xrd_tracker_view(t, p.t_mono_ns);
    assert_false(xrd_tracker_is_stale(t));

    fake_set_fail(&f->imu, true);
    xrd_sleep_ns(60000000); /* the reader meets a few errors */
    xrd_pose q;
    assert_int_equal(s->latest(s, &q), 0);
    assert_int_equal(q.seq, p.seq);
    assert_int_equal(q.t_mono_ns, p.t_mono_ns);
    assert_float_equal(q.q.w, p.q.w, 0);
    assert_float_equal(q.q.y, p.q.y, 0);

    xrd_tracker_view(t, p.t_mono_ns + XRD_STALE_NS + 1);
    assert_true(xrd_tracker_is_stale(t));

    /* The stream comes back: fresh again. */
    fake_set_fail(&f->imu, false);
    push_ypr(f, 0, 0, 31);
    assert_true(wait_pose(s, 2, &q));
    xrd_tracker_view(t, q.t_mono_ns);
    assert_false(xrd_tracker_is_stale(t));

    xrd_tracker_free(t);
    xrd_pose_source_destroy(s); /* joins promptly despite the errors */
}

static void close_sends_imu_off(void **state)
{
    fakes *f = *state;
    xrd_pose_source *s = open_src(f, "");
    int before = fake_nwrites(&f->mcu);
    xrd_pose_source_destroy(s);
    int n = fake_nwrites(&f->mcu);
    assert_int_equal(n, before + 1);
    uint8_t want[64];
    const uint8_t off = 0;
    xrd_viture_cmd(XRD_VITURE_CMD_IMU, &off, 1, want);
    assert_memory_equal(f->mcu.writes[n - 1], want, 64);
}

static void injected_rejects_fd_and_bad_args(void **state)
{
    fakes *f = *state;
    const char *bad[] = {"fd=3", "dev=/dev/null", "yaw=2", "pitch=", "bogus=1", "roll"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        xrd_pose_source *s = make_src(f);
        assert_int_equal(s->open(s, bad[i]), -1);
        assert_true(xrd_pose_viture_open_error(s)[0] != '\0');
        free(s);
    }
    assert_int_equal(fake_nwrites(&f->mcu), 0); /* nothing sent */
}

static void spec_strings(void **state)
{
    (void)state;
    char err[256] = "";
#ifdef __linux__
    assert_null(xrd_pose_source_create("viture-usb", err, sizeof err));
    assert_non_null(strstr(err, "fd=N or dev="));
    assert_null(xrd_pose_source_create("viture-usb:dev=/nonexistent/usb/001/002", err, sizeof err));
    assert_non_null(strstr(err, "cannot open"));
    assert_null(xrd_pose_source_create("viture-usb:fd=3,dev=/x", err, sizeof err));
    assert_non_null(strstr(err, "not both"));
    assert_null(xrd_pose_source_create("viture-usb:fd=-1", err, sizeof err));
    assert_non_null(strstr(err, "invalid fd"));
#else
    assert_null(xrd_pose_source_create("viture-usb:fd=3", err, sizeof err));
    assert_string_equal(err, "viture-usb: Linux and Android only");
    assert_null(xrd_pose_source_create("viture-usb:dev=/dev/bus/usb/001/002", err, sizeof err));
    assert_string_equal(err, "viture-usb: Linux and Android only");
#endif
}

static void dropped_other_backends(void **state)
{
    (void)state;
    char err[64];
    assert_int_equal(xrd_pose_viture_dropped(NULL), 0);
    xrd_pose_source *s = xrd_pose_source_create("null", err, sizeof err);
    assert_non_null(s);
    assert_int_equal(xrd_pose_viture_dropped(s), 0);
    xrd_pose_source_destroy(s);
}

/* The frame written last on the MCU pair. */
static void last_write(fake_ep *f, uint8_t out[64])
{
    pthread_mutex_lock(&f->mu);
    assert_true(f->nwrites >= 1);
    memcpy(out, f->writes[f->nwrites - 1], 64);
    pthread_mutex_unlock(&f->mu);
}

static void display_mode_reads(void **state)
{
    fakes *f = *state;
    f->mcu.emulate_mode = true;
    f->mcu.mode = XRD_DISPLAY_MODE_1080;
    xrd_pose_source *s = open_src(f, "");
    int mode = 0;
    assert_int_equal(xrd_pose_display_mode(s, &mode), 0);
    assert_int_equal(mode, XRD_DISPLAY_MODE_1080);
    uint8_t want[64], got[64];
    xrd_viture_cmd(XRD_VITURE_CMD_GET_MODE, NULL, 0, want);
    last_write(&f->mcu, got);
    assert_memory_equal(got, want, 64);
    xrd_pose_source_destroy(s);
}

/* The read reply a VITURE Pro XR sent on 2026-12-07 (status 0, mode 0x32). */
static void display_mode_real_reply(void **state)
{
    fakes *f = *state;
    static const uint8_t real[64] = {
        0xff, 0xfd, 0x77, 0x14, 0x0e, 0x00, 0x00, 0x00, 0x00, 0x00, 0xa6, 0xfc,
        0x24, 0x02, 0x07, 0x00, 0x00, 0x00, 0x00, 0x32,
    };
    xrd_pose_source *s = open_src(f, ""); /* IMU on answered by the default reply */
    pthread_mutex_lock(&f->mcu.mu);
    f->mcu.reply_frame = real;
    pthread_mutex_unlock(&f->mcu.mu);
    int mode = 0;
    assert_int_equal(xrd_pose_display_mode(s, &mode), 0);
    assert_int_equal(mode, XRD_DISPLAY_MODE_SBS_3840);
    pthread_mutex_lock(&f->mcu.mu);
    f->mcu.reply_frame = NULL;
    pthread_mutex_unlock(&f->mcu.mu);
    xrd_pose_source_destroy(s);
}

static void set_display_mode_switches(void **state)
{
    fakes *f = *state;
    f->mcu.emulate_mode = true;
    f->mcu.mode = XRD_DISPLAY_MODE_1080;
    xrd_pose_source *s = open_src(f, "");
    assert_int_equal(xrd_pose_set_display_mode(s, XRD_DISPLAY_MODE_SBS_3840), 0);
    uint8_t want[64], got[64];
    const uint8_t sbs = XRD_VITURE_MODE_SBS_3840;
    xrd_viture_cmd(XRD_VITURE_CMD_SET_MODE, &sbs, 1, want);
    last_write(&f->mcu, got);
    assert_memory_equal(got, want, 64);
    int mode = 0;
    assert_int_equal(xrd_pose_display_mode(s, &mode), 0);
    assert_int_equal(mode, XRD_DISPLAY_MODE_SBS_3840);
    /* And back, as the app restores the mode it read. */
    assert_int_equal(xrd_pose_set_display_mode(s, XRD_DISPLAY_MODE_1080), 0);
    assert_int_equal(xrd_pose_display_mode(s, &mode), 0);
    assert_int_equal(mode, XRD_DISPLAY_MODE_1080);
    xrd_pose_source_destroy(s);
}

/* After a switch the display re-clocks and the glasses may answer neither
 * the switch nor the next reads: the switch counts as sent and the read
 * reports the mode asked for, until a read is answered again. */
static void set_then_read_without_replies(void **state)
{
    fakes *f = *state;
    f->mcu.emulate_mode = true;
    f->mcu.mode = XRD_DISPLAY_MODE_1080;
    xrd_pose_source *s = open_src(f, "");
    pthread_mutex_lock(&f->mcu.mu);
    f->mcu.drop_replies = 3; /* the switch and both read attempts */
    pthread_mutex_unlock(&f->mcu.mu);
    assert_int_equal(xrd_pose_set_display_mode(s, XRD_DISPLAY_MODE_SBS_3840), 0);
    int before = fake_nwrites(&f->mcu);
    int mode = 0;
    assert_int_equal(xrd_pose_display_mode(s, &mode), 0);
    assert_int_equal(mode, XRD_DISPLAY_MODE_SBS_3840);
    assert_int_equal(fake_nwrites(&f->mcu), before + 2); /* tried twice */
    /* A read that is answered is the glasses' word again. */
    pthread_mutex_lock(&f->mcu.mu);
    f->mcu.mode = XRD_DISPLAY_MODE_1080; /* the switch did not take */
    pthread_mutex_unlock(&f->mcu.mu);
    assert_int_equal(xrd_pose_display_mode(s, &mode), 0);
    assert_int_equal(mode, XRD_DISPLAY_MODE_1080);
    xrd_pose_source_destroy(s);
}

/* The first read is ignored, the retry answered. */
static void read_retries_once(void **state)
{
    fakes *f = *state;
    f->mcu.emulate_mode = true;
    f->mcu.mode = XRD_DISPLAY_MODE_SBS_3840;
    xrd_pose_source *s = open_src(f, "");
    pthread_mutex_lock(&f->mcu.mu);
    f->mcu.drop_replies = 1;
    pthread_mutex_unlock(&f->mcu.mu);
    int mode = 0;
    assert_int_equal(xrd_pose_display_mode(s, &mode), 0);
    assert_int_equal(mode, XRD_DISPLAY_MODE_SBS_3840);
    xrd_pose_source_destroy(s);
}

static void read_without_reply_fails(void **state)
{
    fakes *f = *state;
    f->mcu.emulate_mode = true;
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

static void set_refused_is_error(void **state)
{
    fakes *f = *state;
    f->mcu.emulate_mode = true;
    f->mcu.mode = XRD_DISPLAY_MODE_1080;
    f->mcu.set_status = 2;
    xrd_pose_source *s = open_src(f, "");
    assert_int_equal(xrd_pose_set_display_mode(s, XRD_DISPLAY_MODE_SBS_3840), -1);
    assert_int_equal(errno, EIO);
    int mode = 0;
    assert_int_equal(xrd_pose_display_mode(s, &mode), 0);
    assert_int_equal(mode, XRD_DISPLAY_MODE_1080);
    xrd_pose_source_destroy(s);
}

static void set_rejects_other_modes(void **state)
{
    fakes *f = *state;
    xrd_pose_source *s = open_src(f, "");
    int before = fake_nwrites(&f->mcu);
    const int bad[] = {0, 0x30, 0x36, 0x41, 1080, -1, 0x132};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        assert_int_equal(xrd_pose_set_display_mode(s, bad[i]), -1);
        assert_int_equal(errno, EINVAL);
    }
    assert_int_equal(fake_nwrites(&f->mcu), before); /* nothing sent */
    xrd_pose_source_destroy(s);
}

/* Every mode of the table is sent as its byte, the 90 and 120 Hz ones too. */
static void set_accepts_all_modes(void **state)
{
    fakes *f = *state;
    f->mcu.emulate_mode = true;
    f->mcu.mode = XRD_DISPLAY_MODE_1080;
    xrd_pose_source *s = open_src(f, "");
    const int modes[] = {XRD_DISPLAY_MODE_1080, XRD_DISPLAY_MODE_SBS_3840,
                         XRD_DISPLAY_MODE_1080_90, XRD_DISPLAY_MODE_1080_120,
                         XRD_DISPLAY_MODE_SBS_3840_90};
    for (size_t i = 0; i < sizeof modes / sizeof modes[0]; i++) {
        assert_int_equal(xrd_pose_set_display_mode(s, modes[i]), 0);
        uint8_t want[64], got[64];
        const uint8_t byte = (uint8_t)modes[i];
        xrd_viture_cmd(XRD_VITURE_CMD_SET_MODE, &byte, 1, want);
        last_write(&f->mcu, got);
        assert_memory_equal(got, want, 64);
        int mode = 0;
        assert_int_equal(xrd_pose_display_mode(s, &mode), 0);
        assert_int_equal(mode, modes[i]);
    }
    xrd_pose_source_destroy(s);
}

/* The run on the Pro XR: SET 0x31 answered with the byte echoed, then an
 * unsolicited 0x0301 frame, then the read says 0x34 (1080 at 120 Hz). The
 * event is skipped and the glasses' answer, not the requested mode, wins. */
static void real_set_then_event_then_read(void **state)
{
    fakes *f = *state;
    static const uint8_t set_reply[64] = {
        0xff, 0xfd, 0xd3, 0x42, 0x0e, 0x00, 0x00, 0x00, 0x00, 0x00, 0x71, 0x39,
        0x9e, 0x02, 0x08, 0x00, 0x00, 0x00, 0x00, 0x31,
    };
    static const uint8_t event[64] = {
        0xff, 0xfd, 0x84, 0xf6, 0x0d, 0x00, 0x00, 0x00, 0x00, 0x00, 0x73, 0x71,
        0x9e, 0x02, 0x01, 0x03, 0x00, 0x00, 0x08,
    };
    static const uint8_t read_reply[64] = {
        0xff, 0xfd, 0xca, 0xb0, 0x0e, 0x00, 0x00, 0x00, 0x00, 0x00, 0x42, 0x6c,
        0x9e, 0x02, 0x07, 0x00, 0x00, 0x00, 0x00, 0x34,
    };
    xrd_pose_source *s = open_src(f, "");
    pthread_mutex_lock(&f->mcu.mu);
    f->mcu.reply_frame = set_reply;
    pthread_mutex_unlock(&f->mcu.mu);
    assert_int_equal(xrd_pose_set_display_mode(s, XRD_DISPLAY_MODE_1080), 0);
    /* The read is answered by the event first, then its reply. */
    pthread_mutex_lock(&f->mcu.mu);
    f->mcu.pre_reply = event;
    f->mcu.reply_frame = read_reply;
    pthread_mutex_unlock(&f->mcu.mu);
    int mode = 0;
    assert_int_equal(xrd_pose_display_mode(s, &mode), 0);
    assert_int_equal(mode, XRD_DISPLAY_MODE_1080_120);
    pthread_mutex_lock(&f->mcu.mu);
    f->mcu.reply_frame = NULL;
    f->mcu.pre_reply = NULL;
    pthread_mutex_unlock(&f->mcu.mu);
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
    assert_int_equal(fake_nwrites(&f->mcu), 0);
    free(s);
}

/* The reader drains the MCU interface every 100 ms; while a mode command
 * waits for its reply (here 350 ms late) it must not read there, or it could
 * take the reply. Every MCU read in that window is the caller's. */
static void mode_reply_not_drained(void **state)
{
    fakes *f = *state;
    f->mcu.emulate_mode = true;
    f->mcu.mode = XRD_DISPLAY_MODE_SBS_3840;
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
    f->mcu.watch = false;
    int foreign = f->mcu.foreign_reads;
    f->mcu.reply_delay_ns = 0;
    pthread_mutex_unlock(&f->mcu.mu);
    assert_int_equal(foreign, 0);
    /* The reader still drains once no command is waiting. */
    pthread_mutex_lock(&f->mcu.mu);
    f->mcu.foreign_reads = 0;
    f->mcu.watch = true;
    pthread_mutex_unlock(&f->mcu.mu);
    xrd_sleep_ns(250000000ull);
    pthread_mutex_lock(&f->mcu.mu);
    f->mcu.watch = false;
    foreign = f->mcu.foreign_reads;
    pthread_mutex_unlock(&f->mcu.mu);
    assert_true(foreign >= 1);
    xrd_pose_source_destroy(s);
}

typedef struct {
    xrd_pose_source *s;
    int rc;
    atomic_bool done;
} set_job;

static void *set_sbs(void *arg)
{
    set_job *j = arg;
    j->rc = xrd_pose_set_display_mode(j->s, XRD_DISPLAY_MODE_SBS_3840);
    atomic_store(&j->done, true);
    return NULL;
}

/* Head tracking goes on while a mode command waits for its reply. */
static void pose_flows_during_mode_command(void **state)
{
    fakes *f = *state;
    f->mcu.emulate_mode = true;
    f->mcu.mode = XRD_DISPLAY_MODE_1080;
    xrd_pose_source *s = open_src(f, "");
    pthread_mutex_lock(&f->mcu.mu);
    f->mcu.drop_replies = 1; /* the switch waits its full second */
    pthread_mutex_unlock(&f->mcu.mu);
    set_job j = {.s = s, .rc = 99};
    atomic_init(&j.done, false);
    pthread_t th;
    assert_int_equal(pthread_create(&th, NULL, set_sbs, &j), 0);
    xrd_sleep_ns(50000000ull);
    push_ypr(f, 0, 0, 90);
    xrd_pose p;
    assert_true(wait_pose(s, 1, &p));
    assert_false(atomic_load(&j.done)); /* the switch is still waiting */
    expect_fwd(p.q, -1, 0, 0);
    pthread_join(th, NULL);
    assert_int_equal(j.rc, 0);
    xrd_pose_source_destroy(s);
}

static void display_mode_other_backends(void **state)
{
    (void)state;
    char err[64];
    xrd_pose_source *s = xrd_pose_source_create("null", err, sizeof err);
    assert_non_null(s);
    int mode = 1234;
    assert_int_equal(xrd_pose_display_mode(s, &mode), 1);
    assert_int_equal(mode, 1234);
    assert_int_equal(xrd_pose_set_display_mode(s, XRD_DISPLAY_MODE_SBS_3840), 1);
    xrd_pose_source_destroy(s);
    assert_int_equal(xrd_pose_display_mode(NULL, &mode), -1);
    assert_int_equal(xrd_pose_set_display_mode(NULL, XRD_DISPLAY_MODE_1080), -1);
}

int main(void)
{
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(open_sends_imu_on, setup, teardown),
        cmocka_unit_test_setup_teardown(open_accepts_reply_with_cmd_id, setup, teardown),
        cmocka_unit_test_setup_teardown(open_accepts_real_fd_reply, setup, teardown),
        cmocka_unit_test_setup_teardown(open_fails_without_reply, setup, teardown),
        cmocka_unit_test_setup_teardown(open_fails_on_error_status, setup, teardown),
        cmocka_unit_test_setup_teardown(open_skips_events_and_other_replies, setup, teardown),
        cmocka_unit_test_setup_teardown(latest_returns_newest, setup, teardown),
        cmocka_unit_test_setup_teardown(sign_options_apply, setup, teardown),
        cmocka_unit_test_setup_teardown(bad_checksum_dropped, setup, teardown),
        cmocka_unit_test_setup_teardown(read_error_goes_stale, setup, teardown),
        cmocka_unit_test_setup_teardown(close_sends_imu_off, setup, teardown),
        cmocka_unit_test_setup_teardown(injected_rejects_fd_and_bad_args, setup, teardown),
        cmocka_unit_test(spec_strings),
        cmocka_unit_test(dropped_other_backends),
        cmocka_unit_test_setup_teardown(display_mode_reads, setup, teardown),
        cmocka_unit_test_setup_teardown(display_mode_real_reply, setup, teardown),
        cmocka_unit_test_setup_teardown(set_display_mode_switches, setup, teardown),
        cmocka_unit_test_setup_teardown(set_then_read_without_replies, setup, teardown),
        cmocka_unit_test_setup_teardown(read_retries_once, setup, teardown),
        cmocka_unit_test_setup_teardown(read_without_reply_fails, setup, teardown),
        cmocka_unit_test_setup_teardown(set_refused_is_error, setup, teardown),
        cmocka_unit_test_setup_teardown(set_rejects_other_modes, setup, teardown),
        cmocka_unit_test_setup_teardown(set_accepts_all_modes, setup, teardown),
        cmocka_unit_test_setup_teardown(real_set_then_event_then_read, setup, teardown),
        cmocka_unit_test_setup_teardown(mode_needs_open_source, setup, teardown),
        cmocka_unit_test_setup_teardown(mode_reply_not_drained, setup, teardown),
        cmocka_unit_test_setup_teardown(pose_flows_during_mode_command, setup, teardown),
        cmocka_unit_test(display_mode_other_backends),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
