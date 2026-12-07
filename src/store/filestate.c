#define _POSIX_C_SOURCE 200809L
#define _FILE_OFFSET_BITS 64

#include "store/filestate.h"

#include "platform/paths.h"
#include "util/printf_attr.h"
#include "values.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#ifdef _WIN32
#include <io.h> /* _commit */
#endif

#define FNV1A64_PRIME 0x100000001b3ULL

uint64_t xrd_fnv1a64(uint64_t h, const void *data, size_t len)
{
    const unsigned char *p = data;
    for (size_t i = 0; i < len; i++) {
        h ^= p[i];
        h *= FNV1A64_PRIME;
    }
    return h;
}

/* Reads up to len bytes of fd at off without moving its offset: pread, or on
 * Windows (no pread in the C runtime) a seek and read with the offset put back. */
static ssize_t read_at(int fd, void *buf, size_t len, off_t off)
{
#ifdef _WIN32
    __int64 cur = _lseeki64(fd, 0, SEEK_CUR);
    if (cur < 0 || _lseeki64(fd, (__int64)off, SEEK_SET) < 0)
        return -1;
    int k = _read(fd, buf, (unsigned)len);
    int e = errno;
    if (_lseeki64(fd, cur, SEEK_SET) < 0)
        return -1;
    errno = e;
    return k;
#else
    return pread(fd, buf, len, off);
#endif
}

/* Hashes len bytes of fd starting at off; false on a read error or a short file. */
static bool hash_range(int fd, off_t off, off_t len, uint64_t *h)
{
    unsigned char buf[8192];
    while (len > 0) {
        size_t want = len < (off_t)sizeof buf ? (size_t)len : sizeof buf;
        ssize_t k = read_at(fd, buf, want, off);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0)
            return false;
        *h = xrd_fnv1a64(*h, buf, (size_t)k);
        off += (off_t)k;
        len -= (off_t)k;
    }
    return true;
}

int xrd_filestate_key_fd(int fd, char *key, size_t keylen)
{
    struct stat st;
    /* The size comes from the open file: Windows' stat() describes a symbolic link
     * itself (size 0), not its target, so a path-based size gave every symlinked
     * video the same key. */
    if (fd < 0 || !key || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode))
        return -1;

    off_t size = st.st_size;
    off_t n = size < XRD_FILESTATE_CHUNK ? size : XRD_FILESTATE_CHUNK;
    uint64_t h = XRD_FNV1A64_INIT;
    if (!hash_range(fd, 0, n, &h) || !hash_range(fd, size - n, n, &h))
        return -1;

    char tmp[XRD_FILESTATE_KEY_MAX];
    int w = snprintf(tmp, sizeof tmp, "%jd-%016" PRIx64, (intmax_t)size, h);
    if (w < 0 || (size_t)w >= sizeof tmp || (size_t)w >= keylen)
        return -1;
    memcpy(key, tmp, (size_t)w + 1);
    return 0;
}

int xrd_filestate_key(const char *path, char *key, size_t keylen)
{
    struct stat st;
    /* stat first: opening a FIFO or a device to find out what it is could block. */
    if (!path || !key || stat(path, &st) != 0 || !S_ISREG(st.st_mode))
        return -1;
#ifdef _WIN32
    int fd = open(path, _O_RDONLY | _O_BINARY);
#else
    int fd = open(path, O_RDONLY | O_CLOEXEC);
#endif
    if (fd < 0)
        return -1;
    int r = xrd_filestate_key_fd(fd, key, keylen);
    close(fd);
    return r;
}

int xrd_filestate_dir(char *buf, size_t len)
{
    return xrd_user_path(XRD_USER_STATE, buf, len);
}

/* ---- record parse and format ------------------------------------------ */

typedef enum { KEY_ZOOM, KEY_LAYOUT, KEY_SWAP, KEY_CONTENT_FOV, KEY_CONVERGENCE,
               KEY_PROJ, KEY_FLAT_ZOOM, KEY_PACKING, KEY_ZOOM_MODE, KEY_DEPTH_STRENGTH,
               KEY_DEPTH_PLANE, KEY_POSITION } setting_key;

/* One table of key names, shared by parse and format. */
static const struct { const char *name; unsigned bit; } k_settings[] = {
    [KEY_ZOOM] = { "zoom", XRD_SET_ZOOM },
    [KEY_LAYOUT] = { "layout", XRD_SET_LAYOUT },
    [KEY_SWAP] = { "swap", XRD_SET_SWAP },
    [KEY_CONTENT_FOV] = { "content_fov", XRD_SET_CONTENT_FOV },
    [KEY_CONVERGENCE] = { "convergence", XRD_SET_CONVERGENCE },
    [KEY_PROJ] = { "proj", XRD_SET_PROJ },
    [KEY_FLAT_ZOOM] = { "flat_zoom", XRD_SET_FLAT_ZOOM },
    [KEY_PACKING] = { "packing", XRD_SET_PACKING },
    [KEY_ZOOM_MODE] = { "zoom_mode", XRD_SET_ZOOM_MODE },
    [KEY_DEPTH_STRENGTH] = { "depth_strength", XRD_SET_DEPTH_STRENGTH },
    [KEY_DEPTH_PLANE] = { "depth_plane", XRD_SET_DEPTH_PLANE },
    [KEY_POSITION] = { "position", XRD_SET_POSITION },
};
/* Parse and format walk the whole table. apply, collect and equal walk the view
 * settings only: the position is last in the table and is handled by hand. */
#define N_KEYS (sizeof k_settings / sizeof k_settings[0])
#define N_SETTINGS ((size_t)KEY_POSITION)

static void set_err(char *err, size_t errlen, const char *fmt, ...)
    XRD_PRINTF(3, 4);

static void set_err(char *err, size_t errlen, const char *fmt, ...)
{
    if (!err || errlen == 0)
        return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, errlen, fmt, ap);
    va_end(ap);
}

/* Applies one settings key to st; false if the value is not acceptable. */
static bool apply_setting(setting_key k, const char *val, xrd_filestate *st)
{
    switch (k) {
    case KEY_ZOOM:
        if (xrd_value_ranged(val, XRD_ZOOM_MIN, XRD_ZOOM_MAX, &st->v.zoom) != XRD_VALUE_OK)
            return false;
        break;
    case KEY_LAYOUT:
        if (!xrd_value_layout(val, &st->v.layout))
            return false;
        break;
    case KEY_SWAP:
        if (!xrd_value_yesno(val, &st->v.swap))
            return false;
        break;
    case KEY_CONTENT_FOV:
        if (xrd_value_content_fov(val, &st->v.content_hfov, &st->v.content_vfov) != XRD_VALUE_OK)
            return false;
        break;
    case KEY_CONVERGENCE:
        if (xrd_value_ranged(val, -XRD_CONVERGENCE_MAX, XRD_CONVERGENCE_MAX,
                             &st->v.convergence) != XRD_VALUE_OK)
            return false;
        break;
    case KEY_PROJ:
        if (!xrd_value_proj(val, &st->v.proj))
            return false;
        break;
    case KEY_FLAT_ZOOM:
        if (xrd_value_ranged(val, XRD_ZOOM_MIN, XRD_ZOOM_MAX, &st->v.flat_zoom) != XRD_VALUE_OK)
            return false;
        break;
    case KEY_PACKING: /* "auto" is not a record value */
        if (!xrd_value_packing(val, &st->v.packing))
            return false;
        break;
    case KEY_ZOOM_MODE:
        if (!xrd_value_zoom_mode(val, &st->v.zoom_mode))
            return false;
        break;
    case KEY_DEPTH_STRENGTH:
        if (xrd_value_ranged(val, 0.0f, XRD_DEPTH_STRENGTH_MAX, &st->v.depth_strength) !=
            XRD_VALUE_OK)
            return false;
        break;
    case KEY_DEPTH_PLANE:
        if (xrd_value_ranged(val, 0.0f, 1.0f, &st->v.depth_plane) != XRD_VALUE_OK)
            return false;
        break;
    case KEY_POSITION: {
        char *end;
        errno = 0;
        double v = strtod(val, &end);
        if (end == val || *end != '\0' || errno != 0 || !isfinite(v) || v < 0.0 ||
            v > XRD_POSITION_MAX)
            return false;
        st->v.position = v;
        break;
    }
    }
    st->set |= k_settings[k].bit;
    return true;
}

/* Trims blanks, tabs and CR from both ends of [*b, *e). */
static void trim(const char **b, const char **e)
{
    while (*b < *e && isspace((unsigned char)**b))
        (*b)++;
    while (*e > *b && isspace((unsigned char)(*e)[-1]))
        (*e)--;
}

static bool span_is(const char *b, const char *e, const char *word)
{
    size_t n = strlen(word);
    return (size_t)(e - b) == n && !memcmp(b, word, n);
}

xrd_fs_status xrd_filestate_parse(const char *text, xrd_filestate *out, char *err, size_t errlen)
{
    xrd_filestate st;
    memset(&st, 0, sizeof st);
    memset(out, 0, sizeof *out);

    bool have_version = false, unsupported = false;
    int bad_line = 0;
    char bad_msg[96] = "";
    int lineno = 0;

    for (const char *p = text; *p;) {
        const char *nl = strchr(p, '\n');
        const char *b = p, *e = nl ? nl : p + strlen(p);
        p = nl ? nl + 1 : e;
        lineno++;
        trim(&b, &e);
        if (b == e || *b == '#')
            continue;

        const char *eq = memchr(b, '=', (size_t)(e - b));
        if (!eq) {
            if (!bad_line) {
                bad_line = lineno;
                snprintf(bad_msg, sizeof bad_msg, "not a 'key = value' line");
            }
            continue;
        }
        const char *kb = b, *ke = eq, *vb = eq + 1, *ve = e;
        trim(&kb, &ke);
        trim(&vb, &ve);

        char val[64];
        bool val_fits = (size_t)(ve - vb) < sizeof val;
        if (val_fits) {
            memcpy(val, vb, (size_t)(ve - vb));
            val[ve - vb] = '\0';
        }

        if (kb == ke) {
            if (!bad_line) {
                bad_line = lineno;
                snprintf(bad_msg, sizeof bad_msg, "missing key before '='");
            }
        } else if (span_is(kb, ke, "version")) {
            char *end;
            long v = 0;
            bool ok = val_fits && isdigit((unsigned char)val[0]);
            if (ok) {
                errno = 0;
                v = strtol(val, &end, 10);
                ok = *end == '\0' && errno != ERANGE && v >= 1;
            }
            if (!ok) {
                if (!bad_line) {
                    bad_line = lineno;
                    snprintf(bad_msg, sizeof bad_msg, "version is not a positive integer");
                }
            } else {
                have_version = true;
                if (v > XRD_FILESTATE_VERSION)
                    unsupported = true;
            }
        } else if (span_is(kb, ke, "proj")) {
            /* any other projection is a newer record: leave it alone */
            if (!(val_fits && apply_setting(KEY_PROJ, val, &st)))
                unsupported = true;
        } else if (span_is(kb, ke, "path") || span_is(kb, ke, "saved")) {
            /* labels for people; never used */
        } else {
            for (size_t k = 0; k < N_KEYS; k++) {
                if (!span_is(kb, ke, k_settings[k].name))
                    continue;
                if (!(val_fits && apply_setting((setting_key)k, val, &st)) && !bad_line) {
                    bad_line = lineno;
                    snprintf(bad_msg, sizeof bad_msg, "bad value for %s", k_settings[k].name);
                }
                break;
            }
            /* unknown keys are ignored */
        }
    }

    if (unsupported)
        return XRD_FS_UNSUPPORTED;
    if (bad_line) {
        set_err(err, errlen, "line %d: %s", bad_line, bad_msg);
        return XRD_FS_BAD;
    }
    if (!have_version) {
        set_err(err, errlen, "no version line");
        return XRD_FS_BAD;
    }
    *out = st;
    return XRD_FS_OK;
}

/* Bounded appender: pos keeps counting past the end so overflow is detectable. */
typedef struct { char *buf; size_t len, pos; } sink;

static void put(sink *s, const char *fmt, ...) XRD_PRINTF(2, 3);

static void put(sink *s, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char *at = s->pos < s->len ? s->buf + s->pos : NULL;
    int n = vsnprintf(at, at ? s->len - s->pos : 0, fmt, ap);
    va_end(ap);
    s->pos += n > 0 ? (size_t)n : 0;
}

int xrd_filestate_format(const xrd_filestate *st, const char *path_label, const char *date,
                         char *buf, size_t len)
{
    sink s = { buf, len, 0 };
    put(&s, "# xrdome per-file settings\nversion = %d\npath = ", XRD_FILESTATE_VERSION);
    for (const unsigned char *c = (const unsigned char *)path_label; *c; c++)
        put(&s, "%c", (*c < 0x20 || *c == 0x7f) ? '?' : *c);
    put(&s, "\nsaved = %s\nproj = %s\n", date,
        xrd_value_proj_name(st->v.proj) ? xrd_value_proj_name(st->v.proj) : "hequirect");

    if (st->set & k_settings[KEY_ZOOM].bit)
        put(&s, "%s = %.4f\n", k_settings[KEY_ZOOM].name, (double)st->v.zoom);
    if (st->set & k_settings[KEY_LAYOUT].bit)
        put(&s, "%s = %s\n", k_settings[KEY_LAYOUT].name,
            xrd_value_layout_name(st->v.layout) ? xrd_value_layout_name(st->v.layout) : "sbs-lr");
    if (st->set & k_settings[KEY_SWAP].bit)
        put(&s, "%s = %s\n", k_settings[KEY_SWAP].name, st->v.swap ? "yes" : "no");
    if (st->set & k_settings[KEY_CONTENT_FOV].bit)
        put(&s, "%s = %gx%g\n", k_settings[KEY_CONTENT_FOV].name, (double)st->v.content_hfov,
            (double)st->v.content_vfov);
    if (st->set & k_settings[KEY_CONVERGENCE].bit)
        put(&s, "%s = %.3f\n", k_settings[KEY_CONVERGENCE].name, (double)st->v.convergence);
    if (st->set & k_settings[KEY_FLAT_ZOOM].bit)
        put(&s, "%s = %.4f\n", k_settings[KEY_FLAT_ZOOM].name, (double)st->v.flat_zoom);
    /* AUTO is not a record value: an unset packing is simply not written. */
    if ((st->set & k_settings[KEY_PACKING].bit) && xrd_value_packing_name(st->v.packing) &&
        st->v.packing != XRD_PACKING_AUTO)
        put(&s, "%s = %s\n", k_settings[KEY_PACKING].name, xrd_value_packing_name(st->v.packing));
    if ((st->set & k_settings[KEY_ZOOM_MODE].bit) && xrd_value_zoom_mode_name(st->v.zoom_mode))
        put(&s, "%s = %s\n", k_settings[KEY_ZOOM_MODE].name,
            xrd_value_zoom_mode_name(st->v.zoom_mode));
    if (st->set & k_settings[KEY_DEPTH_STRENGTH].bit)
        put(&s, "%s = %.4f\n", k_settings[KEY_DEPTH_STRENGTH].name, (double)st->v.depth_strength);
    if (st->set & k_settings[KEY_DEPTH_PLANE].bit)
        put(&s, "%s = %.4f\n", k_settings[KEY_DEPTH_PLANE].name, (double)st->v.depth_plane);
    if ((st->set & XRD_SET_POSITION) && isfinite(st->v.position) && st->v.position >= 0.0 &&
        st->v.position <= XRD_POSITION_MAX)
        put(&s, "%s = %.3f\n", k_settings[KEY_POSITION].name, st->v.position);

    if (s.pos >= len || s.pos > (size_t)INT_MAX)
        return -1;
    return (int)s.pos;
}

/* ---- resume ------------------------------------------------------------- */

xrd_resume_verdict xrd_resume_check(double position, double duration)
{
    if (duration > 0.0 && position > duration)
        return XRD_RESUME_PAST_END;
    if (!(position >= XRD_RESUME_MIN_SECONDS))
        return XRD_RESUME_TOO_EARLY;
    if (duration > 0.0) {
        double zone = duration * XRD_RESUME_END_FRACTION;
        if (zone > XRD_RESUME_END_MAX_SECONDS)
            zone = XRD_RESUME_END_MAX_SECONDS;
        if (position >= duration - zone)
            return XRD_RESUME_TOO_LATE;
    }
    return XRD_RESUME_OK;
}

int xrd_format_position(double seconds, char *buf, size_t len)
{
    if (!(seconds >= 0.0) || seconds > XRD_POSITION_MAX)
        seconds = 0.0;
    long long t = (long long)seconds;
    int n = snprintf(buf, len, "%lld:%02lld:%02lld", t / 3600, t / 60 % 60, t % 60);
    return (n < 0 || (size_t)n >= len) ? -1 : n;
}

/* ---- files -------------------------------------------------------------- */

int xrd_filestate_record_path(const char *dir, const char *key, char *buf, size_t len)
{
    int w = snprintf(buf, len, "%s/%s.ini", dir, key);
    return (w < 0 || (size_t)w >= len) ? -1 : 0;
}

xrd_fs_status xrd_filestate_load(const char *record_path, xrd_filestate *out,
                                 char *err, size_t errlen)
{
    memset(out, 0, sizeof *out);
    FILE *f = fopen(record_path, "rb");
    if (!f) {
        if (errno == ENOENT || errno == ENOTDIR)
            return XRD_FS_NONE;
        set_err(err, errlen, "cannot open %s: %s", record_path, strerror(errno));
        return XRD_FS_BAD;
    }
    static char text[XRD_FILESTATE_MAX_BYTES + 2];
    size_t n = fread(text, 1, XRD_FILESTATE_MAX_BYTES + 1, f);
    bool failed = ferror(f);
    int saved_errno = errno;
    fclose(f);
    if (failed) {
        set_err(err, errlen, "cannot read %s: %s", record_path, strerror(saved_errno));
        return XRD_FS_BAD;
    }
    if (n > XRD_FILESTATE_MAX_BYTES) {
        set_err(err, errlen, "%s is larger than %d bytes", record_path, XRD_FILESTATE_MAX_BYTES);
        return XRD_FS_BAD;
    }
    text[n] = '\0';
    if (strlen(text) != n) {
        set_err(err, errlen, "%s contains a NUL byte", record_path);
        return XRD_FS_BAD;
    }
    return xrd_filestate_parse(text, out, err, errlen);
}

/* A path separator: '/', and on Windows '\\' too. */
static bool is_sep(char c)
{
#ifdef _WIN32
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

/* mkdir -p, mode 0700 (xrd_mkdir). A prefix that cannot be created but is a
 * directory (Windows: "C:", a share's root) is fine. */
static int make_dirs(const char *dir, char *err, size_t errlen)
{
    char tmp[PATH_MAX];
    size_t n = strlen(dir);
    if (n == 0 || n >= sizeof tmp) {
        set_err(err, errlen, "state directory path is empty or too long");
        return -1;
    }
    memcpy(tmp, dir, n + 1);
    struct stat sb;
    for (size_t i = 1; i <= n; i++) {
        if (!is_sep(tmp[i]) && tmp[i] != '\0')
            continue;
        if (is_sep(tmp[i - 1]))
            continue; /* "//", or a "\\\\server" prefix */
        char saved = tmp[i];
        tmp[i] = '\0';
        if (xrd_mkdir(tmp) != 0 && errno != EEXIST &&
            !(stat(tmp, &sb) == 0 && S_ISDIR(sb.st_mode))) {
            set_err(err, errlen, "cannot create %s: %s", tmp, strerror(errno));
            return -1;
        }
        tmp[i] = saved;
    }
    if (stat(dir, &sb) != 0 || !S_ISDIR(sb.st_mode)) {
        set_err(err, errlen, "%s is not a directory", dir);
        return -1;
    }
    return 0;
}

int xrd_filestate_save(const char *dir, const char *key, const xrd_filestate *st,
                       const char *video_path, char *err, size_t errlen)
{
    char label[PATH_MAX * 2];

    if (xrd_platform_path_absolute(xrd_platform_current(), video_path)) {
        snprintf(label, sizeof label, "%s", video_path);
    } else {
        char cwd[PATH_MAX];
        if (!getcwd(cwd, sizeof cwd))
            cwd[0] = '\0';
        snprintf(label, sizeof label, "%s/%s", cwd, video_path);
    }
    return xrd_filestate_save_labeled(dir, key, st, label, err, errlen);
}

int xrd_filestate_save_labeled(const char *dir, const char *key, const xrd_filestate *st,
                               const char *label, char *err, size_t errlen)
{
    char rec[PATH_MAX], tmp[PATH_MAX], date[16], text[PATH_MAX * 2 + 512];

    if (strchr(key, '/')) {
        set_err(err, errlen, "invalid record key '%s'", key);
        return -1;
    }
    time_t now = time(NULL);
    struct tm tm;
    if (!localtime_r(&now, &tm) || strftime(date, sizeof date, "%Y-%m-%d", &tm) == 0)
        snprintf(date, sizeof date, "unknown");

    int n = xrd_filestate_format(st, label, date, text, sizeof text);
    if (n < 0 || xrd_filestate_record_path(dir, key, rec, sizeof rec) != 0) {
        set_err(err, errlen, "record for %s does not fit its buffer", key);
        return -1;
    }
    if (make_dirs(dir, err, errlen) != 0)
        return -1;

    int w = snprintf(tmp, sizeof tmp, "%s/.tmp-XXXXXX", dir);
    if (w < 0 || (size_t)w >= sizeof tmp) {
        set_err(err, errlen, "temporary path in %s is too long", dir);
        return -1;
    }
    int fd = mkstemp(tmp);
    if (fd < 0) {
        set_err(err, errlen, "cannot create a temporary file in %s: %s", dir, strerror(errno));
        return -1;
    }
    const char *p = text;
    size_t left = (size_t)n;
    while (left > 0) {
        ssize_t k = write(fd, p, left);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0) {
            if (k == 0)
                set_err(err, errlen, "cannot write %s: short write", tmp);
            else
                set_err(err, errlen, "cannot write %s: %s", tmp, strerror(errno));
            close(fd);
            unlink(tmp);
            return -1;
        }
        p += k;
        left -= (size_t)k;
    }
#ifdef _WIN32
    if (_commit(fd) != 0 || close(fd) != 0) {
#else
    if (fsync(fd) != 0 || close(fd) != 0) {
#endif
        set_err(err, errlen, "cannot write %s: %s", tmp, strerror(errno));
        unlink(tmp);
        return -1;
    }
    if (xrd_replace_file(tmp, rec) != 0) {
        set_err(err, errlen, "cannot rename %s to %s: %s", tmp, rec, strerror(errno));
        unlink(tmp);
        return -1;
    }
    return 0;
}

int xrd_filestate_delete(const char *dir, const char *key)
{
    char rec[PATH_MAX];
    if (xrd_filestate_record_path(dir, key, rec, sizeof rec) != 0)
        return -1;
    if (unlink(rec) == 0)
        return 1;
    return (errno == ENOENT || errno == ENOTDIR) ? 0 : -1;
}

/* ---- apply, collect, equal, describe ------------------------------------ */

static void copy_field(unsigned bit, const xrd_file_settings *from, xrd_file_settings *to)
{
    switch (bit) {
    case XRD_SET_ZOOM: to->zoom = from->zoom; break;
    case XRD_SET_LAYOUT: to->layout = from->layout; break;
    case XRD_SET_SWAP: to->swap = from->swap; break;
    case XRD_SET_CONTENT_FOV:
        to->content_hfov = from->content_hfov;
        to->content_vfov = from->content_vfov;
        break;
    case XRD_SET_CONVERGENCE: to->convergence = from->convergence; break;
    case XRD_SET_PROJ: to->proj = from->proj; break;
    case XRD_SET_FLAT_ZOOM: to->flat_zoom = from->flat_zoom; break;
    case XRD_SET_PACKING: to->packing = from->packing; break;
    case XRD_SET_ZOOM_MODE: to->zoom_mode = from->zoom_mode; break;
    case XRD_SET_DEPTH_STRENGTH: to->depth_strength = from->depth_strength; break;
    case XRD_SET_DEPTH_PLANE: to->depth_plane = from->depth_plane; break;
    }
}

/* True when field `bit` differs between a and b beyond its tolerance. */
static bool field_differs(unsigned bit, const xrd_file_settings *a, const xrd_file_settings *b)
{
    switch (bit) {
    case XRD_SET_ZOOM: return fabsf(a->zoom - b->zoom) > XRD_FS_TOL_ZOOM;
    case XRD_SET_LAYOUT: return a->layout != b->layout;
    case XRD_SET_SWAP: return a->swap != b->swap;
    case XRD_SET_CONTENT_FOV:
        return fabsf(a->content_hfov - b->content_hfov) > XRD_FS_TOL_FOV
            || fabsf(a->content_vfov - b->content_vfov) > XRD_FS_TOL_FOV;
    case XRD_SET_CONVERGENCE:
        return fabsf(a->convergence - b->convergence) > XRD_FS_TOL_CONVERGENCE;
    case XRD_SET_PROJ: return a->proj != b->proj;
    case XRD_SET_FLAT_ZOOM: return fabsf(a->flat_zoom - b->flat_zoom) > XRD_FS_TOL_ZOOM;
    case XRD_SET_PACKING: return a->packing != b->packing;
    case XRD_SET_ZOOM_MODE: return a->zoom_mode != b->zoom_mode;
    case XRD_SET_DEPTH_STRENGTH:
        return fabsf(a->depth_strength - b->depth_strength) > XRD_FS_TOL_DEPTH;
    case XRD_SET_DEPTH_PLANE: return fabsf(a->depth_plane - b->depth_plane) > XRD_FS_TOL_DEPTH;
    }
    return false;
}

unsigned xrd_filestate_apply(const xrd_filestate *rec, unsigned explicit_flags,
                             xrd_file_settings *s)
{
    unsigned applied = 0;
    for (size_t k = 0; k < N_SETTINGS; k++) {
        unsigned bit = k_settings[k].bit;
        if ((rec->set & bit) && !(explicit_flags & bit)) {
            copy_field(bit, &rec->v, s);
            applied |= bit;
        }
    }
    return applied;
}

void xrd_filestate_collect(const xrd_filestate *loaded, unsigned explicit_flags,
                           const xrd_file_settings *start, const xrd_file_settings *end,
                           xrd_filestate *out)
{
    memset(out, 0, sizeof *out);
    for (size_t k = 0; k < N_SETTINGS; k++) {
        unsigned bit = k_settings[k].bit;
        if ((loaded && (loaded->set & bit)) || (explicit_flags & bit)
            || field_differs(bit, start, end)) {
            out->set |= bit;
            copy_field(bit, end, &out->v);
        }
    }
}

bool xrd_filestate_equal(const xrd_filestate *a, const xrd_filestate *b)
{
    if (a->set != b->set)
        return false;
    for (size_t k = 0; k < N_SETTINGS; k++) {
        unsigned bit = k_settings[k].bit;
        if ((a->set & bit) && field_differs(bit, &a->v, &b->v))
            return false;
    }
    if ((a->set & XRD_SET_POSITION) && fabs(a->v.position - b->v.position) > 0.0005)
        return false;
    return true;
}

int xrd_filestate_describe(const xrd_filestate *st, unsigned mask, char *buf, size_t len)
{
    sink s = { buf, len, 0 };
    unsigned want = st->set & mask;
    const char *sep = "";

    if (len > 0)
        buf[0] = '\0';
    if (want & XRD_SET_ZOOM) {
        put(&s, "%szoom=%.2f", sep, (double)st->v.zoom);
        sep = " ";
    }
    if (want & XRD_SET_LAYOUT) {
        const char *name = xrd_value_layout_name(st->v.layout);
        put(&s, "%slayout=%s", sep, name ? name : "?");
        sep = " ";
    }
    if (want & XRD_SET_SWAP) {
        put(&s, "%sswap=%s", sep, st->v.swap ? "yes" : "no");
        sep = " ";
    }
    if (want & XRD_SET_CONTENT_FOV) {
        put(&s, "%scontent-fov=%gx%g", sep, (double)st->v.content_hfov,
            (double)st->v.content_vfov);
        sep = " ";
    }
    if (want & XRD_SET_CONVERGENCE) {
        put(&s, "%sconvergence=%.1f", sep, (double)st->v.convergence);
        sep = " ";
    }
    if (want & XRD_SET_PROJ) {
        const char *name = xrd_value_proj_name(st->v.proj);
        put(&s, "%sproj=%s", sep, name ? name : "?");
        sep = " ";
    }
    if (want & XRD_SET_FLAT_ZOOM) {
        put(&s, "%sflat-zoom=%.2f", sep, (double)st->v.flat_zoom);
        sep = " ";
    }
    if (want & XRD_SET_PACKING) {
        const char *name = xrd_value_packing_name(st->v.packing);
        put(&s, "%spacking=%s", sep, name ? name : "?");
        sep = " ";
    }
    if (want & XRD_SET_ZOOM_MODE) {
        const char *name = xrd_value_zoom_mode_name(st->v.zoom_mode);
        put(&s, "%szoom-mode=%s", sep, name ? name : "?");
        sep = " ";
    }
    if (want & XRD_SET_DEPTH_STRENGTH) {
        put(&s, "%sdepth-strength=%.1f%%", sep, (double)st->v.depth_strength * 100.0);
        sep = " ";
    }
    if (want & XRD_SET_DEPTH_PLANE) {
        put(&s, "%sdepth-plane=%.2f", sep, (double)st->v.depth_plane);
        sep = " ";
    }
    if (want & XRD_SET_POSITION) {
        char pos[32];
        xrd_format_position(st->v.position, pos, sizeof pos);
        put(&s, "%sposition=%s", sep, pos);
    }

    if (s.pos >= len || s.pos > (size_t)INT_MAX) {
        if (len > 0)
            buf[0] = '\0';
        return -1;
    }
    return (int)s.pos;
}
