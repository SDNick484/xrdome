/* xreal-usb: head pose from the XREAL Air 2 Pro's own USB protocol.
 *
 * Spec strings: xreal-usb:fd=N,imu_in=0xNN,mcu_in=0xNN,mcu_out=0xNN (Android:
 * a usbfs descriptor the app opened through UsbManager, interfaces 3 and 4
 * already claimed on it, and the endpoints it found) or the same with
 * dev=/dev/bus/usb/BBB/DDD instead of fd (Linux: opened, detached and claimed
 * here); imu_out=0xNN when the IMU interface has an interrupt OUT endpoint
 * (without it, IMU commands go as HID SET_REPORT control transfers); and yaw,
 * pitch, roll (1 or -1). The endpoints have no defaults.
 *
 * Open turns the IMU stream off, reads the glasses' config for the factory
 * biases (best effort: without them the biases are 0), turns the stream on
 * and waits for its reply. A reader thread then turns the IMU samples (about
 * 1000 a second) into a pose (pose/xreal_proto.c: a gyro calibration while
 * the glasses lie still, then the gyro integrated with the accelerometer's
 * pull on tilt) and keeps the newest; latest() never blocks, and
 * xrd_pose_calibrating is true until the calibration completes.
 * display_mode and set_display_mode read and switch the display mode on the
 * MCU interface.
 *
 * The protocol is from badicsalex/ar-drivers-rs (MIT; see xreal_proto.c for
 * its notice and credit, and docs/licence.md). The structure of this file
 * follows pose_viture_usb.c; nothing else in xrdome depends on it.
 */

#define _POSIX_C_SOURCE 200809L /* pthread, strtok_r, close */

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __linux__
#include <unistd.h>

#include "pose/usbfs.h"
#endif

#include "pose/pose_internal.h"
#include "pose/usb_io.h"
#include "pose/xreal_proto.h"
#include "util/timing.h"

#define NAME "xreal-usb"
#define STREAM_WAIT_MS 1000    /* open: the stream off and on replies */
#define STREAM_OFF_WAIT_MS 200 /* close: best effort */
#define CONFIG_STEP_MS 250     /* one config request (the crate's IMU timeout) */
#define CONFIG_BUDGET_NS 4000000000ull /* the whole config, then go on without */
#define CONFIG_MAX (256u * 1024u)
#define WRITE_TIMEOUT_MS 1000
#define IMU_READ_MS 100        /* the reader's poll; bounds close()'s join */
#define ERROR_BACKOFF_NS 20000000ull
#define MCU_DRAIN_EVERY_NS 100000000ull
#define MCU_DRAIN_MS 1
#define MODE_GET_WAIT_MS 500
#define MODE_GET_TRIES 2
#define MODE_SET_WAIT_MS 1000
#define CALIB_NS 5000000000ull /* 5 s of device time lying still */

typedef struct {
    atomic_uint_least32_t seq;   /* odd while a write is in progress */
    atomic_uint_least32_t q[4];  /* w, x, y, z as float bits */
    atomic_uint_least64_t t_ns;
    atomic_uint_least32_t count; /* accepted samples; 0 = no sample yet */
} seqlock_pose;

typedef struct {
    xrd_pose_source base; /* must be first */
    xrd_usb_io imu;       /* IMU interface: samples, stream and config commands */
    xrd_usb_io mcu;       /* MCU interface: display mode */
    bool injected;        /* alloc_io (tests): the pairs came from the caller */
    int fd;
    bool own_fd;          /* dev= form */
    bool claimed[2];      /* IMU, MCU; dev= form only */
    pthread_t thread;
    bool thread_started;
    atomic_bool stop;
    float sign[3];        /* yaw, pitch, roll */
    seqlock_pose pub;
    atomic_uint_least32_t dropped;
    atomic_bool calibrating;
    xrd_xreal_bias bias;
    bool have_bias;
    xrd_xreal_fusion fusion; /* the reader thread's */
    /* One MCU exchange at a time (see pose_viture_usb.c). */
    pthread_mutex_t mcu_mu;
    bool mcu_mu_ready;
    uint32_t request_id;  /* mcu_mu */
    int requested_mode;   /* XRD_DISPLAY_MODE value set, not yet read back; -1 (mcu_mu) */
    char errmsg[200];
} xreal_backend;

static uint32_t f2u(float f)
{
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

static float u2f(uint32_t u)
{
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

static void publish(seqlock_pose *p, xrd_quat q, uint64_t t_ns)
{
    uint32_t s = atomic_load(&p->seq);
    atomic_store(&p->seq, s + 1);
    atomic_store(&p->q[0], f2u(q.w));
    atomic_store(&p->q[1], f2u(q.x));
    atomic_store(&p->q[2], f2u(q.y));
    atomic_store(&p->q[3], f2u(q.z));
    atomic_store(&p->t_ns, t_ns);
    atomic_store(&p->count, atomic_load(&p->count) + 1);
    atomic_store(&p->seq, s + 2);
}

static int xreal_latest(xrd_pose_source *src, xrd_pose *out)
{
    xreal_backend *b = (xreal_backend *)src;
    for (;;) {
        uint32_t s1 = atomic_load(&b->pub.seq);
        if (s1 & 1u)
            continue;
        xrd_pose p;
        p.q.w = u2f((uint32_t)atomic_load(&b->pub.q[0]));
        p.q.x = u2f((uint32_t)atomic_load(&b->pub.q[1]));
        p.q.y = u2f((uint32_t)atomic_load(&b->pub.q[2]));
        p.q.z = u2f((uint32_t)atomic_load(&b->pub.q[3]));
        p.t_mono_ns = atomic_load(&b->pub.t_ns);
        p.seq = (uint32_t)atomic_load(&b->pub.count);
        if (atomic_load(&b->pub.seq) != s1)
            continue;
        if (p.seq == 0)
            return 1;
        *out = p;
        return 0;
    }
}

/* Sends an IMU-interface command and waits up to wait_ms for the 0xAA reply
 * with the same command id; data packets and other replies on the way are
 * skipped, a reply with a bad CRC is counted as dropped. 0 with up to cap
 * data bytes copied to reply (*n set), -1 on a USB error (errno), 1 if no
 * reply came in time. Only while the reader thread is not running. */
static int imu_command(xreal_backend *b, uint8_t cmd_id, const uint8_t *data, uint16_t len,
                       int wait_ms, uint8_t *reply, size_t cap, size_t *n)
{
    uint8_t frame[XRD_XREAL_REPORT];
    if (xrd_xreal_imu_cmd(cmd_id, data, len, frame) != sizeof frame || !b->imu.write) {
        errno = EINVAL;
        return -1;
    }
    if (b->imu.write(b->imu.ctx, frame, sizeof frame, WRITE_TIMEOUT_MS) != (int)sizeof frame)
        return -1;
    uint64_t end = xrd_now_ns() + (uint64_t)wait_ms * 1000000ull;
    for (;;) {
        uint64_t now = xrd_now_ns();
        if (now >= end)
            return 1;
        int left_ms = (int)((end - now + 999999ull) / 1000000ull);
        uint8_t buf[XRD_XREAL_REPORT];
        int got = b->imu.read(b->imu.ctx, buf, sizeof buf, left_ms);
        if (got < 0)
            return -1;
        if (got == 0 || buf[0] != XRD_XREAL_IMU_HEAD)
            continue;
        xrd_xreal_imu_reply r;
        if (!xrd_xreal_parse_imu_reply(buf, (size_t)got, &r)) {
            atomic_fetch_add(&b->dropped, 1);
            continue;
        }
        if (r.cmd_id != cmd_id)
            continue;
        size_t k = r.len < cap ? r.len : cap;
        if (k > 0)
            memcpy(reply, r.data, k);
        if (n)
            *n = k;
        return 0;
    }
}

/* The config JSON's factory biases (commands 0x14, then 0x15 until the
 * length is read). Best effort: false leaves the biases at 0. */
static bool read_config(xreal_backend *b)
{
    uint8_t r[XRD_XREAL_IMU_MAX_DATA];
    size_t n = 0;
    if (imu_command(b, XRD_XREAL_CMD_CONFIG_LEN, NULL, 0, CONFIG_STEP_MS, r, sizeof r, &n) != 0 ||
        n < 4)
        return false;
    uint32_t total = (uint32_t)r[0] | ((uint32_t)r[1] << 8) | ((uint32_t)r[2] << 16) |
                     ((uint32_t)r[3] << 24);
    if (total == 0 || total > CONFIG_MAX)
        return false;
    char *json = malloc(total);
    if (!json)
        return false;
    size_t have = 0;
    bool ok = true;
    uint64_t end = xrd_now_ns() + CONFIG_BUDGET_NS;
    while (have < total) {
        if (xrd_now_ns() >= end ||
            imu_command(b, XRD_XREAL_CMD_CONFIG_PART, NULL, 0, CONFIG_STEP_MS, r, sizeof r, &n) !=
                0 ||
            n == 0) {
            ok = false;
            break;
        }
        size_t k = n < total - have ? n : total - have;
        memcpy(json + have, r, k);
        have += k;
    }
    if (ok)
        ok = xrd_xreal_config_bias(json, have, &b->bias);
    free(json);
    return ok;
}

/* Sends an MCU command and waits up to wait_ms for the 0xFD frame with the
 * same command id. 0 with *status (data[0]) and *value (data[1], -1 if
 * none), -1 on a USB error, 1 if no reply came. Caller holds mcu_mu. */
static int mcu_command(xreal_backend *b, uint16_t cmd_id, const uint8_t *data, uint16_t len,
                       int wait_ms, uint8_t *status, int *value)
{
    uint8_t frame[XRD_XREAL_REPORT];
    b->request_id++;
    if (xrd_xreal_mcu_cmd(cmd_id, b->request_id, data, len, frame) != sizeof frame ||
        !b->mcu.write) {
        errno = EINVAL;
        return -1;
    }
    if (b->mcu.write(b->mcu.ctx, frame, sizeof frame, WRITE_TIMEOUT_MS) != (int)sizeof frame)
        return -1;
    if (!b->mcu.read)
        return 1;
    uint64_t end = xrd_now_ns() + (uint64_t)wait_ms * 1000000ull;
    for (;;) {
        uint64_t now = xrd_now_ns();
        if (now >= end)
            return 1;
        int left_ms = (int)((end - now + 999999ull) / 1000000ull);
        uint8_t buf[XRD_XREAL_REPORT];
        int n = b->mcu.read(b->mcu.ctx, buf, sizeof buf, left_ms);
        if (n < 0)
            return -1;
        if (n == 0)
            continue;
        xrd_xreal_mcu_msg m;
        if (!xrd_xreal_parse_mcu(buf, (size_t)n, &m)) {
            atomic_fetch_add(&b->dropped, 1);
            continue;
        }
        if (m.cmd_id != cmd_id || m.len < 1)
            continue; /* an event (key press, ...) or another reply */
        *status = m.data[0];
        if (value)
            *value = m.len >= 2 ? m.data[1] : -1;
        return 0;
    }
}

/* The MCU interface also carries events (key presses, errors); reading them
 * now and then keeps them from queueing. Skips its turn while a command
 * waits for its reply. */
static void drain_mcu(xreal_backend *b)
{
    if (!b->mcu.read)
        return;
    if (pthread_mutex_trylock(&b->mcu_mu) != 0)
        return;
    uint8_t buf[XRD_XREAL_REPORT];
    (void)b->mcu.read(b->mcu.ctx, buf, sizeof buf, MCU_DRAIN_MS);
    pthread_mutex_unlock(&b->mcu_mu);
}

static void *reader_thread(void *arg)
{
    xreal_backend *b = arg;
    uint8_t buf[XRD_XREAL_REPORT];
    uint64_t next_drain = xrd_now_ns() + MCU_DRAIN_EVERY_NS;
    while (!atomic_load(&b->stop)) {
        int n = b->imu.read(b->imu.ctx, buf, sizeof buf, IMU_READ_MS);
        uint64_t t = xrd_now_ns();
        if (t >= next_drain) {
            drain_mcu(b);
            next_drain = t + MCU_DRAIN_EVERY_NS;
        }
        if (n < 0) {
            /* Stall, permission revoked, glasses unplugged: keep the last
             * pose (the tracker turns it stale) and try again shortly. */
            xrd_sleep_ns(ERROR_BACKOFF_NS);
            continue;
        }
        if (n == 0)
            continue;
        xrd_xreal_sample s;
        int rc = xrd_xreal_parse_sample(buf, (size_t)n, b->have_bias ? &b->bias : NULL, &s);
        if (rc < 0) {
            atomic_fetch_add(&b->dropped, 1);
            continue;
        }
        if (rc == 0) {
            /* A late command reply: only its CRC is worth checking. */
            if (buf[0] == XRD_XREAL_IMU_HEAD && !xrd_xreal_parse_imu_reply(buf, (size_t)n, NULL))
                atomic_fetch_add(&b->dropped, 1);
            continue;
        }
        xrd_xreal_fusion_update(&b->fusion, &s);
        if (!xrd_xreal_fusion_calibrating(&b->fusion))
            atomic_store(&b->calibrating, false);
        xrd_quat q = xrd_xreal_apply_signs(xrd_xreal_fusion_pose(&b->fusion), b->sign[0],
                                           b->sign[1], b->sign[2]);
        publish(&b->pub, q, t);
    }
    return NULL;
}

static int parse_sign(const char *val, float *out)
{
    if (strcmp(val, "1") == 0)
        *out = 1.0f;
    else if (strcmp(val, "-1") == 0)
        *out = -1.0f;
    else
        return -1;
    return 0;
}

typedef struct {
    int fd;
    char dev[160];
    int ep[4]; /* imu_in, imu_out, mcu_in, mcu_out; -1 absent */
} xreal_args;

static const char *const EP_KEYS[4] = {"imu_in", "imu_out", "mcu_in", "mcu_out"};

static int parse_args(xreal_backend *b, const char *args, xreal_args *a)
{
    char copy[256];
    if (strlen(args) >= sizeof copy) {
        snprintf(b->errmsg, sizeof b->errmsg, NAME ": argument string too long");
        return -1;
    }
    strcpy(copy, args);

    char *save = NULL;
    for (char *tok = strtok_r(copy, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        char *eq = strchr(tok, '=');
        if (!eq) {
            snprintf(b->errmsg, sizeof b->errmsg, NAME ": expected key=val, got '%.60s'", tok);
            return -1;
        }
        *eq = '\0';
        const char *key = tok, *val = eq + 1;
        int ep = -1;
        for (int i = 0; i < 4; i++)
            if (strcmp(key, EP_KEYS[i]) == 0)
                ep = i;
        if (strcmp(key, "fd") == 0) {
            char *end;
            errno = 0;
            long v = strtol(val, &end, 10);
            if (errno || *val == '\0' || *end != '\0' || v < 0 || v > 0x7FFFFFFF) {
                snprintf(b->errmsg, sizeof b->errmsg, NAME ": invalid fd '%.40s'", val);
                return -1;
            }
            a->fd = (int)v;
        } else if (strcmp(key, "dev") == 0) {
            if (*val == '\0' || strlen(val) >= sizeof a->dev) {
                snprintf(b->errmsg, sizeof b->errmsg, NAME ": invalid dev '%.60s'", val);
                return -1;
            }
            strcpy(a->dev, val);
        } else if (ep >= 0) {
            char *end;
            errno = 0;
            long v = strtol(val, &end, 0);
            bool in = ep == 0 || ep == 2;
            /* An IN endpoint has bit 7 set, an OUT one not; 0 is the control
             * endpoint, never one of these. */
            if (errno || *val == '\0' || *end != '\0' || v <= 0 || v > 0xFF ||
                (in ? !(v & 0x80) : (v & 0x80) != 0) || (v & 0x70) != 0) {
                snprintf(b->errmsg, sizeof b->errmsg, NAME ": invalid %s '%.40s'", key, val);
                return -1;
            }
            a->ep[ep] = (int)v;
        } else {
            int idx = strcmp(key, "yaw") == 0 ? 0
                    : strcmp(key, "pitch") == 0 ? 1
                    : strcmp(key, "roll") == 0 ? 2 : -1;
            if (idx < 0) {
                snprintf(b->errmsg, sizeof b->errmsg, NAME ": unknown key '%.40s'", key);
                return -1;
            }
            if (parse_sign(val, &b->sign[idx]) != 0) {
                snprintf(b->errmsg, sizeof b->errmsg, NAME ": %s must be 1 or -1, got '%.40s'",
                         key, val);
                return -1;
            }
        }
    }
    return 0;
}

static void release_transport(xreal_backend *b)
{
#ifdef __linux__
    if (b->own_fd && b->fd >= 0) {
        const int ifs[2] = {XRD_XREAL_IF_IMU, XRD_XREAL_IF_MCU};
        for (int i = 1; i >= 0; i--) {
            if (b->claimed[i])
                xrd_usbfs_release(b->fd, ifs[i]);
            b->claimed[i] = false;
        }
        close(b->fd);
    }
#endif
    b->fd = -1;
    b->own_fd = false;
    if (!b->injected) {
        memset(&b->imu, 0, sizeof b->imu);
        memset(&b->mcu, 0, sizeof b->mcu);
    }
}

#ifdef __linux__
static int open_usbfs(xreal_backend *b, const xreal_args *a)
{
    if (a->fd >= 0 && a->dev[0]) {
        snprintf(b->errmsg, sizeof b->errmsg, NAME ": give fd or dev, not both");
        return -1;
    }
    if (a->fd < 0 && !a->dev[0]) {
        snprintf(b->errmsg, sizeof b->errmsg, NAME ": needs fd=N or dev=/dev/bus/usb/BBB/DDD");
        return -1;
    }
    if (a->ep[0] < 0 || a->ep[2] < 0 || a->ep[3] < 0) {
        snprintf(b->errmsg, sizeof b->errmsg, NAME ": needs imu_in, mcu_in and mcu_out");
        return -1;
    }
    if (a->dev[0]) {
        b->fd = xrd_usbfs_open(a->dev);
        if (b->fd < 0) {
            snprintf(b->errmsg, sizeof b->errmsg, NAME ": cannot open %.80s: %s", a->dev,
                     strerror(errno));
            return -1;
        }
        b->own_fd = true;
        const int ifs[2] = {XRD_XREAL_IF_IMU, XRD_XREAL_IF_MCU};
        for (int i = 0; i < 2; i++) {
            if (xrd_usbfs_claim(b->fd, ifs[i]) != 0) {
                snprintf(b->errmsg, sizeof b->errmsg,
                         NAME ": cannot claim interface %d of %.60s: %s (is another driver, "
                         "such as XRLinuxDriver, using the glasses?)",
                         ifs[i], a->dev, strerror(errno));
                return -1;
            }
            b->claimed[i] = true;
        }
    } else {
        b->fd = a->fd;
    }
    int irc = a->ep[1] > 0
                  ? xrd_usbfs_io(b->fd, (uint8_t)a->ep[0], (uint8_t)a->ep[1], &b->imu)
                  : xrd_usbfs_hid_io(b->fd, (uint8_t)a->ep[0], XRD_XREAL_IF_IMU, &b->imu);
    if (irc != 0 ||
        xrd_usbfs_io(b->fd, (uint8_t)a->ep[2], (uint8_t)a->ep[3], &b->mcu) != 0) {
        snprintf(b->errmsg, sizeof b->errmsg, NAME ": bad usbfs descriptor %d", b->fd);
        return -1;
    }
    return 0;
}
#endif

static void mcu_lock_fini(xreal_backend *b)
{
    if (b->mcu_mu_ready)
        pthread_mutex_destroy(&b->mcu_mu);
    b->mcu_mu_ready = false;
}

/* Stream on or off; the reply waited for up to wait_ms. */
static int stream_command(xreal_backend *b, uint8_t on, int wait_ms)
{
    uint8_t r[XRD_XREAL_IMU_MAX_DATA];
    size_t n = 0;
    return imu_command(b, XRD_XREAL_CMD_STREAM, &on, 1, wait_ms, r, sizeof r, &n);
}

static int xreal_open(xrd_pose_source *src, const char *args)
{
    xreal_backend *b = (xreal_backend *)src;
    b->errmsg[0] = '\0';
    atomic_store(&b->stop, false);
    atomic_store(&b->calibrating, true);
    b->requested_mode = -1;
    b->have_bias = false;
    memset(&b->bias, 0, sizeof b->bias);
    xrd_xreal_fusion_init(&b->fusion, CALIB_NS);

#ifndef __linux__
    if (!b->injected) {
        snprintf(b->errmsg, sizeof b->errmsg, NAME ": Linux and Android only");
        return -1;
    }
#endif

    xreal_args a = {.fd = -1, .dev = "", .ep = {-1, -1, -1, -1}};
    if (parse_args(b, args ? args : "", &a) != 0)
        return -1;

    if (b->injected) {
        if (a.fd >= 0 || a.dev[0] || a.ep[0] >= 0 || a.ep[1] >= 0 || a.ep[2] >= 0 ||
            a.ep[3] >= 0) {
            snprintf(b->errmsg, sizeof b->errmsg, NAME ": fd, dev and endpoints do not apply here");
            return -1;
        }
    } else {
#ifdef __linux__
        if (open_usbfs(b, &a) != 0)
            goto fail;
#endif
    }
    if (!b->imu.read || !b->imu.write || !b->mcu.write) {
        snprintf(b->errmsg, sizeof b->errmsg, NAME ": no IMU or MCU transport");
        goto fail;
    }

    if (!b->mcu_mu_ready) {
        int mrc = pthread_mutex_init(&b->mcu_mu, NULL);
        if (mrc != 0) {
            snprintf(b->errmsg, sizeof b->errmsg, NAME ": pthread_mutex_init failed: %s",
                     strerror(mrc));
            goto fail;
        }
        b->mcu_mu_ready = true;
    }

    /* As ar-drivers-rs: stream off while the config is read, then on. */
    int rc = stream_command(b, 0, STREAM_WAIT_MS);
    if (rc != 0) {
        snprintf(b->errmsg, sizeof b->errmsg,
                 NAME ": the glasses did not answer on the IMU interface (%s)",
                 rc < 0 ? strerror(errno) : "no reply within 1 s");
        goto fail;
    }
    b->have_bias = read_config(b);
    rc = stream_command(b, 1, STREAM_WAIT_MS);
    if (rc != 0) {
        snprintf(b->errmsg, sizeof b->errmsg, NAME ": the glasses did not start the IMU (%s)",
                 rc < 0 ? strerror(errno) : "no reply within 1 s");
        goto fail;
    }

    int prc = pthread_create(&b->thread, NULL, reader_thread, b);
    if (prc != 0) {
        snprintf(b->errmsg, sizeof b->errmsg, NAME ": pthread_create failed: %s",
                 strerror(prc));
        (void)stream_command(b, 0, STREAM_OFF_WAIT_MS);
        goto fail;
    }
    b->thread_started = true;
    return 0;

fail:
    release_transport(b);
    mcu_lock_fini(b);
    return -1;
}

static void xreal_close(xrd_pose_source *src)
{
    xreal_backend *b = (xreal_backend *)src;
    if (b->thread_started) {
        atomic_store(&b->stop, true);
        pthread_join(b->thread, NULL);
        b->thread_started = false;
        (void)stream_command(b, 0, STREAM_OFF_WAIT_MS);
    }
    release_transport(b);
    mcu_lock_fini(b);
}

/* GET (0x07); as in pose_viture_usb.c, tried twice, and the mode last set is
 * reported while the glasses answer no read after a switch. */
static int xreal_display_mode(xrd_pose_source *src, int *mode)
{
    xreal_backend *b = (xreal_backend *)src;
    if (!b->thread_started) {
        errno = EBADF;
        return -1;
    }
    pthread_mutex_lock(&b->mcu_mu);
    uint8_t status = 0xFF;
    int value = -1, rc = 1;
    for (int i = 0; i < MODE_GET_TRIES && rc > 0; i++)
        rc = mcu_command(b, XRD_XREAL_MCU_GET_MODE, NULL, 0, MODE_GET_WAIT_MS, &status, &value);
    int out = -1, err = errno;
    if (rc == 0 && status == 0 && value >= 0) {
        *mode = xrd_xreal_mode_to_display(value);
        b->requested_mode = -1;
        out = 0;
    } else if (rc > 0 && b->requested_mode >= 0) {
        *mode = b->requested_mode;
        out = 0;
    } else if (rc > 0) {
        err = ETIMEDOUT;
    } else if (rc == 0) {
        err = EIO;
    }
    pthread_mutex_unlock(&b->mcu_mu);
    errno = err;
    return out;
}

/* SET (0x08, the XREAL byte for mode). A refused switch is an error; no
 * reply is not (the display re-clocks). */
static int xreal_set_display_mode(xrd_pose_source *src, int mode)
{
    xreal_backend *b = (xreal_backend *)src;
    int byte = xrd_xreal_mode_from_display(mode);
    if (byte < 0) {
        errno = EINVAL;
        return -1;
    }
    if (!b->thread_started) {
        errno = EBADF;
        return -1;
    }
    pthread_mutex_lock(&b->mcu_mu);
    const uint8_t d = (uint8_t)byte;
    uint8_t status = 0xFF;
    int rc = mcu_command(b, XRD_XREAL_MCU_SET_MODE, &d, 1, MODE_SET_WAIT_MS, &status, NULL);
    int out = -1, err = errno;
    if (rc == 0 && status != 0) {
        err = EIO;
    } else if (rc >= 0) {
        b->requested_mode = mode;
        out = 0;
    }
    pthread_mutex_unlock(&b->mcu_mu);
    errno = err;
    return out;
}

static bool xreal_calibrating(const xrd_pose_source *src)
{
    const xreal_backend *b = (const xreal_backend *)src;
    return b->thread_started && atomic_load(&b->calibrating);
}

static xreal_backend *alloc_backend(void)
{
    xreal_backend *b = calloc(1, sizeof *b);
    if (!b)
        return NULL;
    b->base.name = NAME;
    b->base.open = xreal_open;
    b->base.latest = xreal_latest;
    b->base.close = xreal_close;
    b->base.display_mode = xreal_display_mode;
    b->base.set_display_mode = xreal_set_display_mode;
    b->base.calibrating = xreal_calibrating;
    b->fd = -1;
    b->requested_mode = -1;
    b->request_id = 0x1336; /* the first request is the crate's 0x1337 */
    b->sign[0] = b->sign[1] = b->sign[2] = 1.0f;
    return b;
}

xrd_pose_source *xrd_pose_xreal_usb_alloc(void)
{
    xreal_backend *b = alloc_backend();
    return b ? &b->base : NULL;
}

xrd_pose_source *xrd_pose_xreal_usb_alloc_io(const xrd_usb_io *imu, const xrd_usb_io *mcu)
{
    if (!imu || !mcu)
        return NULL;
    xreal_backend *b = alloc_backend();
    if (!b)
        return NULL;
    b->imu = *imu;
    b->mcu = *mcu;
    b->injected = true;
    return &b->base;
}

const char *xrd_pose_xreal_open_error(const xrd_pose_source *s)
{
    return ((const xreal_backend *)s)->errmsg;
}

uint32_t xrd_pose_xreal_dropped(const xrd_pose_source *s)
{
    if (!s || strcmp(s->name, NAME) != 0)
        return 0;
    return (uint32_t)atomic_load(&((const xreal_backend *)s)->dropped);
}

bool xrd_pose_xreal_has_config_bias(const xrd_pose_source *s)
{
    if (!s || strcmp(s->name, NAME) != 0)
        return false;
    return ((const xreal_backend *)s)->have_bias;
}
