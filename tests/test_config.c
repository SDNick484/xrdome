#define _POSIX_C_SOURCE 200809L /* mkstemp */

#include <stdarg.h>
#include <stddef.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <cmocka.h>

#include "test_compat.h"

#include "config.h"

#define TOL 1e-4

static const char SPEC_INI[] =
    "# xrdome config\n"
    "[general]\n"
    "pose = udp-opentrack:port=4242\n"
    "output = auto\n"
    "\n"
    "[device.viture-pro]\n"
    "fov_diag = 43.0\n"
    "zoom = 1.0\n"
    "\n"
    "[device.xreal-air2pro]\n"
    "fov_diag = 45.0\n"
    "zoom = 1.0\n";

/* Writes text to a fresh temp file; path must hold 64 bytes. */
static void write_tmp(char *path, const char *text)
{
    strcpy(path, "/tmp/xrd_cfg_XXXXXX");
    int fd = mkstemp(path);
    assert_true(fd >= 0);
    assert_int_equal((int)write(fd, text, strlen(text)), (int)strlen(text));
    close(fd);
}

static void defaults_match_spec(void **state)
{
    (void)state;
    xrd_config c;
    memset(&c, 0xAA, sizeof c);
    xrd_config_defaults(&c);
    assert_string_equal(c.file, "");
    assert_string_equal(c.pose, "udp-opentrack:port=4242");
    assert_string_equal(c.output, "auto");
    assert_string_equal(c.device, "viture-pro");
    assert_float_equal(c.fov_diag, 43.0f, TOL);
    assert_float_equal(c.zoom, 1.0f, TOL);
    assert_int_equal(c.layout, XRD_LAYOUT_SBS_LR);
    assert_float_equal(c.content_hfov, 180.0f, TOL);
    assert_float_equal(c.content_vfov, 180.0f, TOL);
    assert_false(c.require_hwdec);
    assert_false(c.windowed);
    assert_false(c.sync_after_swap);
    assert_string_equal(c.timing_log, "");
    assert_int_equal(c.frames, 0);
    assert_string_equal(c.dump_frame, "");
    assert_float_equal(c.convergence, 0.0f, TOL);
    assert_int_equal(c.filter, XRD_FILTER_BICUBIC);
    assert_string_equal(c.mpv_log, "warn");
    assert_int_equal(c.fbo_format, XRD_FBO_RGB10);
    assert_true(c.dither);
    assert_true(c.sharpen == 0.f);
    assert_int_equal(c.explicit_flags, 0);
    assert_false(c.no_memory);
    assert_false(c.forget);
    assert_false(c.resume);
}

static void ini_absent_is_ok(void **state)
{
    (void)state;
    xrd_config c;
    char err[256] = "";
    xrd_config_defaults(&c);
    assert_int_equal(xrd_config_load_ini(&c, "/nonexistent/xrdome.ini", err, sizeof err), 0);
    assert_float_equal(c.fov_diag, 43.0f, TOL);
}

static void ini_spec_xreal_via_load(void **state)
{
    (void)state;
    char path[64], err[256] = "";
    write_tmp(path, SPEC_INI);
    char *argv[] = {"xrdome", "--device", "xreal-air2pro", "movie.mp4", NULL};
    xrd_config c;
    int rc = xrd_config_load(&c, path, 4, argv, err, sizeof err);
    unlink(path);
    assert_int_equal(rc, 0);
    assert_float_equal(c.fov_diag, 45.0f, TOL);
    assert_string_equal(c.device, "xreal-air2pro");
    assert_string_equal(c.pose, "udp-opentrack:port=4242");
    assert_string_equal(c.file, "movie.mp4");
}

static void ini_reads_only_selected_device_section(void **state)
{
    (void)state;
    char path[64], err[256] = "";
    write_tmp(path, "[device.viture-pro]\nfov_diag = 40\n[device.xreal-air2pro]\nfov_diag = 50\n");
    xrd_config c;
    xrd_config_defaults(&c);
    int rc = xrd_config_load_ini(&c, path, err, sizeof err);
    unlink(path);
    assert_int_equal(rc, 0);
    assert_float_equal(c.fov_diag, 40.0f, TOL);
}

static void ini_comments_and_blank_lines(void **state)
{
    (void)state;
    char path[64], err[256] = "";
    write_tmp(path, "# top\n\n  [general]  \n  # c\n  output=HDMI-1  \n\tpose\t=\tudp-opentrack:port=5000\n");
    xrd_config c;
    xrd_config_defaults(&c);
    int rc = xrd_config_load_ini(&c, path, err, sizeof err);
    unlink(path);
    assert_int_equal(rc, 0);
    assert_string_equal(c.output, "HDMI-1");
    assert_string_equal(c.pose, "udp-opentrack:port=5000");
}

static void ini_zoom_out_of_range(void **state)
{
    (void)state;
    char path[64], err[256] = "";
    write_tmp(path, "[device.viture-pro]\nzoom = 9\n");
    xrd_config c;
    xrd_config_defaults(&c);
    int rc = xrd_config_load_ini(&c, path, err, sizeof err);
    unlink(path);
    assert_int_equal(rc, -1);
    assert_non_null(strstr(err, "zoom"));
}

static void ini_fov_out_of_range(void **state)
{
    (void)state;
    char path[64], err[256] = "";
    write_tmp(path, "[device.viture-pro]\nfov_diag = 5\n");
    xrd_config c;
    xrd_config_defaults(&c);
    int rc = xrd_config_load_ini(&c, path, err, sizeof err);
    unlink(path);
    assert_int_equal(rc, -1);
    assert_non_null(strstr(err, "fov_diag"));
}

static void ini_non_numeric_and_unknown_key(void **state)
{
    (void)state;
    char path[64], err[256] = "";
    xrd_config c;

    write_tmp(path, "[device.viture-pro]\nzoom = fast\n");
    xrd_config_defaults(&c);
    int rc = xrd_config_load_ini(&c, path, err, sizeof err);
    unlink(path);
    assert_int_equal(rc, -1);
    assert_non_null(strstr(err, "zoom"));

    write_tmp(path, "[general]\nbogus = 1\n");
    xrd_config_defaults(&c);
    rc = xrd_config_load_ini(&c, path, err, sizeof err);
    unlink(path);
    assert_int_equal(rc, -1);
    assert_non_null(strstr(err, "bogus"));
}

static void ini_key_outside_section(void **state)
{
    (void)state;
    char path[64], err[256];
    memset(err, 'Z', sizeof err - 1);
    err[sizeof err - 1] = '\0';
    write_tmp(path, "zoom = 2\n");
    xrd_config c;
    xrd_config_defaults(&c);
    int rc = xrd_config_load_ini(&c, path, err, sizeof err);
    unlink(path);
    assert_int_equal(rc, -1);
    assert_non_null(strstr(err, "outside"));
    assert_non_null(strstr(err, "zoom"));
}

static void ini_path_is_directory(void **state)
{
    (void)state;
    char err[256] = "";
    xrd_config c;
    xrd_config_defaults(&c);
    assert_int_equal(xrd_config_load_ini(&c, "/tmp", err, sizeof err), -1);
    assert_true(strlen(err) > 0);
}

static void args_layout_mono(void **state)
{
    (void)state;
    char err[256] = "";
    char *argv[] = {"xrdome", "--layout", "mono", "a.mp4", NULL};
    xrd_config c;
    xrd_config_defaults(&c);
    assert_int_equal(xrd_config_parse_args(&c, 4, argv, err, sizeof err), 0);
    assert_int_equal(c.layout, XRD_LAYOUT_MONO);
    char *argv2[] = {"xrdome", "--layout", "sbs-rl", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, argv2, err, sizeof err), 0);
    assert_int_equal(c.layout, XRD_LAYOUT_SBS_RL);
}

static void args_cli_overrides_ini(void **state)
{
    (void)state;
    char path[64], err[256] = "";
    write_tmp(path, SPEC_INI);
    char *argv[] = {"xrdome", "--zoom", "2.5", "--pose", "udp-opentrack:port=9999",
                    "--output", "DP-2", "--layout", "mono", "a.mp4", NULL};
    xrd_config c;
    int rc = xrd_config_load(&c, path, 10, argv, err, sizeof err);
    unlink(path);
    assert_int_equal(rc, 0);
    assert_float_equal(c.zoom, 2.5f, TOL);
    assert_string_equal(c.pose, "udp-opentrack:port=9999");
    assert_string_equal(c.output, "DP-2");
    assert_int_equal(c.layout, XRD_LAYOUT_MONO);
    assert_float_equal(c.fov_diag, 43.0f, TOL);
}

static void args_bad_layout(void **state)
{
    (void)state;
    char err[256] = "";
    char *argv[] = {"xrdome", "--layout", "tb", "a.mp4", NULL};
    xrd_config c;
    xrd_config_defaults(&c);
    assert_int_equal(xrd_config_parse_args(&c, 4, argv, err, sizeof err), -1);
    assert_non_null(strstr(err, "tb"));
}

static void args_bad_proj(void **state)
{
    (void)state;
    char err[256] = "";
    char *argv[] = {"xrdome", "--proj", "fisheye", "a.mp4", NULL};
    xrd_config c;
    xrd_config_defaults(&c);
    assert_int_equal(xrd_config_parse_args(&c, 4, argv, err, sizeof err), -1);
    assert_non_null(strstr(err, "hequirect"));

    char *ok[] = {"xrdome", "--proj", "hequirect", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, ok, err, sizeof err), 0);
}

static int parse_flags(xrd_config *c, char *err, size_t errlen, const char *a, const char *b)
{
    char *argv[] = {"xrdome", (char *)a, (char *)b, "a.mp4", NULL};
    xrd_config_defaults(c);
    return xrd_config_parse_args(c, 4, argv, err, errlen);
}

static void flat_defaults(void **state)
{
    (void)state;
    xrd_config c;
    xrd_config_defaults(&c);
    assert_true(c.proj_auto);
    assert_true(c.layout_auto);
    assert_int_equal(c.packing, XRD_PACKING_AUTO);
    assert_int_equal(c.zoom_mode, XRD_ZOOM_SCREEN);
    assert_float_equal(c.flat_zoom, 1.5f, TOL);
    assert_float_equal(c.zoom_default, 1.0f, TOL);
    assert_false(c.screen_locked);
    assert_true(c.screen_curve == 0.f);
    assert_true(c.mipmap);
    assert_false(c.deband);
    assert_string_equal(c.ffprobe, "ffprobe");
    assert_int_equal((int)c.explicit_flags, 0);
}

static void sbs_switch_flag(void **state)
{
    (void)state;
    xrd_config c;
    char err[256] = "";
    xrd_config_defaults(&c);
    assert_true(c.sbs_switch); /* default auto */
    assert_int_equal(parse_flags(&c, err, sizeof err, "--sbs-switch", "off"), 0);
    assert_false(c.sbs_switch);
    assert_int_equal(parse_flags(&c, err, sizeof err, "--sbs-switch", "auto"), 0);
    assert_true(c.sbs_switch);
    assert_int_equal(parse_flags(&c, err, sizeof err, "--sbs-switch", "on"), -1);
    assert_non_null(strstr(err, "--sbs-switch"));
    assert_non_null(strstr(err, "expected auto or off"));
    assert_int_equal((int)c.explicit_flags, 0); /* not a per-file setting */
}

static void sbs_switch_ini(void **state)
{
    (void)state;
    char path[64], err[256] = "";
    write_tmp(path, "[general]\nsbs_switch = off\n");
    char *argv[] = {"xrdome", "movie.mp4", NULL};
    xrd_config c;
    int rc = xrd_config_load(&c, path, 2, argv, err, sizeof err);
    assert_int_equal(rc, 0);
    assert_false(c.sbs_switch);
    /* The flag wins over the ini. */
    char *argv2[] = {"xrdome", "--sbs-switch", "auto", "movie.mp4", NULL};
    rc = xrd_config_load(&c, path, 4, argv2, err, sizeof err);
    unlink(path);
    assert_int_equal(rc, 0);
    assert_true(c.sbs_switch);

    write_tmp(path, "[general]\nsbs_switch = sometimes\n");
    xrd_config_defaults(&c);
    assert_int_equal(xrd_config_load_ini(&c, path, err, sizeof err), -1);
    char want[80];
    snprintf(want, sizeof want, "%s:2:", path);
    assert_non_null(strstr(err, want));
    assert_non_null(strstr(err, "sbs_switch"));
    unlink(path);
    /* Only in [general]. */
    write_tmp(path, "[device.viture-pro]\nsbs_switch = off\n");
    xrd_config_defaults(&c);
    assert_int_equal(xrd_config_load_ini(&c, path, err, sizeof err), -1);
    assert_non_null(strstr(err, "unknown key"));
    unlink(path);
}

static void hwdec_flag_and_ini(void **state)
{
    (void)state;
    xrd_config c;
    char path[64], err[256] = "";
    xrd_config_defaults(&c);
    assert_string_equal(c.hwdec, ""); /* "" = the platform's default */
    assert_int_equal(parse_flags(&c, err, sizeof err, "--hwdec", "nvdec"), 0);
    assert_string_equal(c.hwdec, "nvdec");
    assert_int_equal(parse_flags(&c, err, sizeof err, "--hwdec", "auto-safe"), 0);
    assert_string_equal(c.hwdec, "auto-safe");
    assert_int_equal(parse_flags(&c, err, sizeof err, "--hwdec", "Vaapi"), -1);
    assert_non_null(strstr(err, "--hwdec"));
    assert_int_equal((int)c.explicit_flags, 0); /* not a per-file setting */

    write_tmp(path, "[general]\nhwdec = videotoolbox\n");
    char *argv[] = {"xrdome", "movie.mp4", NULL};
    assert_int_equal(xrd_config_load(&c, path, 2, argv, err, sizeof err), 0);
    assert_string_equal(c.hwdec, "videotoolbox");
    /* The flag wins over the ini. */
    char *argv2[] = {"xrdome", "--hwdec", "vaapi", "movie.mp4", NULL};
    assert_int_equal(xrd_config_load(&c, path, 4, argv2, err, sizeof err), 0);
    assert_string_equal(c.hwdec, "vaapi");
    unlink(path);

    write_tmp(path, "[general]\nhwdec = vaapi copy\n");
    xrd_config_defaults(&c);
    assert_int_equal(xrd_config_load_ini(&c, path, err, sizeof err), -1);
    assert_non_null(strstr(err, "hwdec"));
    unlink(path);
}

static void flat_flag_proj(void **state)
{
    (void)state;
    xrd_config c;
    char err[256] = "";
    assert_int_equal(parse_flags(&c, err, sizeof err, "--proj", "flat"), 0);
    assert_false(c.proj_auto);
    assert_int_equal(c.proj, XRD_PROJ_FLAT);
    assert_true(c.explicit_flags & XRD_SET_PROJ);
    assert_int_equal(parse_flags(&c, err, sizeof err, "--proj", "hequirect"), 0);
    assert_false(c.proj_auto);
    assert_int_equal(c.proj, XRD_PROJ_HEQUIRECT);
    assert_true(c.explicit_flags & XRD_SET_PROJ);
    assert_int_equal(parse_flags(&c, err, sizeof err, "--proj", "auto"), 0);
    assert_true(c.proj_auto);
    assert_false(c.explicit_flags & XRD_SET_PROJ);
    assert_int_equal(parse_flags(&c, err, sizeof err, "--proj", "Flat"), -1);
    assert_non_null(strstr(err, "--proj"));
}

static void flat_flag_layout_auto_and_tb(void **state)
{
    (void)state;
    xrd_config c;
    char err[256] = "";
    assert_int_equal(parse_flags(&c, err, sizeof err, "--layout", "mono"), 0);
    assert_false(c.layout_auto);
    assert_int_equal(c.layout, XRD_LAYOUT_MONO);
    assert_true(c.explicit_flags & XRD_SET_LAYOUT);
    assert_int_equal(parse_flags(&c, err, sizeof err, "--layout", "tb-lr"), 0);
    assert_int_equal(c.layout, XRD_LAYOUT_TB_LR);
    assert_int_equal(parse_flags(&c, err, sizeof err, "--layout", "tb-rl"), 0);
    assert_int_equal(c.layout, XRD_LAYOUT_TB_RL);
    assert_int_equal(parse_flags(&c, err, sizeof err, "--layout", "auto"), 0);
    assert_true(c.layout_auto);
    assert_false(c.explicit_flags & XRD_SET_LAYOUT);
}

static void flat_flag_packing(void **state)
{
    (void)state;
    xrd_config c;
    char err[256] = "";
    assert_int_equal(parse_flags(&c, err, sizeof err, "--packing", "half"), 0);
    assert_int_equal(c.packing, XRD_PACKING_HALF);
    assert_true(c.explicit_flags & XRD_SET_PACKING);
    assert_int_equal(parse_flags(&c, err, sizeof err, "--packing", "full"), 0);
    assert_int_equal(c.packing, XRD_PACKING_FULL);
    assert_int_equal(parse_flags(&c, err, sizeof err, "--packing", "auto"), 0);
    assert_int_equal(c.packing, XRD_PACKING_AUTO);
    assert_false(c.explicit_flags & XRD_SET_PACKING);
    assert_int_equal(parse_flags(&c, err, sizeof err, "--packing", "double"), -1);
    assert_non_null(strstr(err, "--packing"));
}

static void flat_flag_zoom_mode_screen_mipmap(void **state)
{
    (void)state;
    xrd_config c;
    char err[256] = "";
    assert_int_equal(parse_flags(&c, err, sizeof err, "--zoom-mode", "magnify"), 0);
    assert_int_equal(c.zoom_mode, XRD_ZOOM_MAGNIFY);
    assert_true(c.explicit_flags & XRD_SET_ZOOM_MODE);
    assert_int_equal(parse_flags(&c, err, sizeof err, "--zoom-mode", "screen"), 0);
    assert_int_equal(c.zoom_mode, XRD_ZOOM_SCREEN);
    assert_true(c.explicit_flags & XRD_SET_ZOOM_MODE);
    assert_int_equal(parse_flags(&c, err, sizeof err, "--zoom-mode", "auto"), -1);
    assert_non_null(strstr(err, "--zoom-mode"));

    assert_int_equal(parse_flags(&c, err, sizeof err, "--screen", "locked"), 0);
    assert_true(c.screen_locked);
    assert_int_equal(parse_flags(&c, err, sizeof err, "--screen", "fixed"), 0);
    assert_false(c.screen_locked);
    assert_int_equal(parse_flags(&c, err, sizeof err, "--screen", "free"), -1);
    assert_non_null(strstr(err, "--screen"));

    assert_int_equal(parse_flags(&c, err, sizeof err, "--mipmap", "off"), 0);
    assert_false(c.mipmap);
    assert_int_equal(parse_flags(&c, err, sizeof err, "--mipmap", "on"), 0);
    assert_true(c.mipmap);
    assert_int_equal(parse_flags(&c, err, sizeof err, "--mipmap", "yes"), -1);
    assert_non_null(strstr(err, "--mipmap"));
}

static void deband_flag_ini_and_precedence(void **state)
{
    (void)state;
    xrd_config c;
    char err[256] = "";
    assert_int_equal(parse_flags(&c, err, sizeof err, "--deband", "on"), 0);
    assert_true(c.deband);
    assert_int_equal(parse_flags(&c, err, sizeof err, "--deband", "off"), 0);
    assert_false(c.deband);
    assert_int_equal(parse_flags(&c, err, sizeof err, "--deband", "yes"), -1); /* ini only */
    assert_non_null(strstr(err, "--deband"));
    assert_int_equal(parse_flags(&c, err, sizeof err, "--deband", ""), -1);

    const char *ini_on[] = {"yes", "on"}, *ini_off[] = {"no", "off"};
    for (int i = 0; i < 2; i++) {
        char path[64], text[64];
        snprintf(text, sizeof text, "[general]\ndeband = %s\n", ini_on[i]);
        write_tmp(path, text);
        xrd_config_defaults(&c);
        assert_int_equal(xrd_config_load_ini(&c, path, err, sizeof err), 0);
        assert_true(c.deband);
        unlink(path);
        snprintf(text, sizeof text, "[general]\ndeband = %s\n", ini_off[i]);
        write_tmp(path, text);
        c.deband = true;
        assert_int_equal(xrd_config_load_ini(&c, path, err, sizeof err), 0);
        assert_false(c.deband);
        unlink(path);
    }

    /* flags win over the ini, in both directions */
    char path[64];
    write_tmp(path, "[general]\ndeband = yes\n");
    char *off[] = {"xrdome", "--deband", "off", "movie.mp4", NULL};
    assert_int_equal(xrd_config_load(&c, path, 4, off, err, sizeof err), 0);
    assert_false(c.deband);
    char *none[] = {"xrdome", "movie.mp4", NULL};
    assert_int_equal(xrd_config_load(&c, path, 2, none, err, sizeof err), 0);
    assert_true(c.deband);
    write_tmp(path, "[general]\ndeband = no\n");
    char *on[] = {"xrdome", "--deband", "on", "movie.mp4", NULL};
    assert_int_equal(xrd_config_load(&c, path, 4, on, err, sizeof err), 0);
    assert_true(c.deband);
    unlink(path);

    /* a bad ini value names the file, line and key */
    write_tmp(path, "[general]\ndeband = maybe\n");
    xrd_config_defaults(&c);
    assert_int_equal(xrd_config_load_ini(&c, path, err, sizeof err), -1);
    assert_non_null(strstr(err, ":2:"));
    assert_non_null(strstr(err, "deband"));
    unlink(path);
}

static void flag_screen_curve(void **state)
{
    (void)state;
    xrd_config c;
    char err[256] = "";
    assert_int_equal(parse_flags(&c, err, sizeof err, "--screen-curve", "1.0"), 0);
    assert_float_equal(c.screen_curve, 1.0f, TOL);
    assert_int_equal(parse_flags(&c, err, sizeof err, "--screen-curve", "2.5"), 0);
    assert_float_equal(c.screen_curve, 2.5f, TOL);
    assert_int_equal(parse_flags(&c, err, sizeof err, "--screen-curve", "10"), 0);
    assert_float_equal(c.screen_curve, 10.0f, TOL);
    assert_int_equal(parse_flags(&c, err, sizeof err, "--screen-curve", "off"), 0);
    assert_true(c.screen_curve == 0.f);
    /* not part of the per-file record */
    assert_int_equal((int)c.explicit_flags, 0);

    const char *bad[] = {"0.99", "0", "-1", "10.5", "nan", "inf"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        err[0] = '\0';
        assert_int_equal(parse_flags(&c, err, sizeof err, "--screen-curve", bad[i]), -1);
        assert_non_null(strstr(err, "--screen-curve"));
        assert_non_null(strstr(err, "out of range") ? strstr(err, "1 to 10") : strstr(err, "neither"));
    }
    assert_int_equal(parse_flags(&c, err, sizeof err, "--screen-curve", "on"), -1);
    assert_non_null(strstr(err, "neither off nor a number"));
    assert_int_equal(parse_flags(&c, err, sizeof err, "--screen-curve", "OFF"), -1);
    assert_int_equal(parse_flags(&c, err, sizeof err, "--screen-curve", ""), -1);

    /* the last one wins, and a failed one leaves the value alone */
    char *argv[] = {"xrdome", "--screen-curve", "3", "--screen-curve", "1.5", "a.mp4", NULL};
    xrd_config_defaults(&c);
    assert_int_equal(xrd_config_parse_args(&c, 6, argv, err, sizeof err), 0);
    assert_float_equal(c.screen_curve, 1.5f, TOL);
    char *argv2[] = {"xrdome", "--screen-curve", "x", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, argv2, err, sizeof err), -1);
    assert_float_equal(c.screen_curve, 1.5f, TOL);
}

/* --sharpen and [general] sharpen: 0 to 1, the flag wins over the ini, and a
 * bad value names the flag or the file, line and key. */
static void sharpen_flag_and_ini(void **state)
{
    (void)state;
    xrd_config c;
    char err[256] = "";
    assert_int_equal(parse_flags(&c, err, sizeof err, "--sharpen", "0.5"), 0);
    assert_float_equal(c.sharpen, 0.5f, TOL);
    assert_int_equal(parse_flags(&c, err, sizeof err, "--sharpen", "1"), 0);
    assert_float_equal(c.sharpen, 1.0f, TOL);
    assert_int_equal(parse_flags(&c, err, sizeof err, "--sharpen", "0"), 0);
    assert_true(c.sharpen == 0.f);
    const char *bad[] = {"1.5", "-0.1", "off", ""};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        err[0] = '\0';
        assert_int_equal(parse_flags(&c, err, sizeof err, "--sharpen", bad[i]), -1);
        assert_non_null(strstr(err, "--sharpen"));
    }
    assert_int_equal(parse_flags(&c, err, sizeof err, "--sharpen", "1.5"), -1);
    assert_string_equal(err, "--sharpen: 1.5 is out of range (0 to 1)");

    char path[64];
    write_tmp(path, "[general]\nsharpen = 0.25\n");
    char *none[] = {"xrdome", "movie.mp4", NULL};
    assert_int_equal(xrd_config_load(&c, path, 2, none, err, sizeof err), 0);
    assert_float_equal(c.sharpen, 0.25f, TOL);
    char *flag[] = {"xrdome", "--sharpen", "0", "movie.mp4", NULL};
    assert_int_equal(xrd_config_load(&c, path, 4, flag, err, sizeof err), 0);
    assert_true(c.sharpen == 0.f);
    unlink(path);

    const char *texts[] = {"[general]\nsharpen = 2\n", "[general]\nsharpen = yes\n",
                           "[device.viture-pro]\nsharpen = 0.5\n"};
    for (int i = 0; i < 3; i++) {
        char want[80];
        write_tmp(path, texts[i]);
        xrd_config_defaults(&c);
        assert_int_equal(xrd_config_load_ini(&c, path, err, sizeof err), -1);
        snprintf(want, sizeof want, "%s:2:", path);
        assert_non_null(strstr(err, want));
        assert_non_null(strstr(err, "sharpen"));
        assert_true(c.sharpen == 0.f);
        unlink(path);
    }
}

/* --depth-helper and [general] depth_helper: a program, or off (""); the flag
 * wins over the ini. */
static void depth_helper_flag_and_ini(void **state)
{
    (void)state;
    xrd_config c;
    char err[256] = "";
    xrd_config_defaults(&c);
    assert_string_equal(c.depth_helper, "xrdome-tools");
    assert_int_equal(parse_flags(&c, err, sizeof err, "--depth-helper", "/opt/x/xrdome-tools"), 0);
    assert_string_equal(c.depth_helper, "/opt/x/xrdome-tools");
    assert_int_equal(parse_flags(&c, err, sizeof err, "--depth-helper", "off"), 0);
    assert_string_equal(c.depth_helper, "");
    assert_int_equal(parse_flags(&c, err, sizeof err, "--depth-helper", ""), -1);
    assert_string_equal(err, "--depth-helper: expected off or a program");

    char path[64];
    write_tmp(path, "[general]\ndepth_helper = off\n");
    char *none[] = {"xrdome", "photo.jpg", NULL};
    assert_int_equal(xrd_config_load(&c, path, 2, none, err, sizeof err), 0);
    assert_string_equal(c.depth_helper, "");
    char *flag[] = {"xrdome", "--depth-helper", "helper", "photo.jpg", NULL};
    assert_int_equal(xrd_config_load(&c, path, 4, flag, err, sizeof err), 0);
    assert_string_equal(c.depth_helper, "helper");
    unlink(path);
}

static void ini_screen_curve(void **state)
{
    (void)state;
    char path[64], err[256] = "";
    write_tmp(path, "[general]\nscreen_curve = 1.25\n");
    char *argv[] = {"xrdome", "movie.mp4", NULL};
    xrd_config c;
    int rc = xrd_config_load(&c, path, 2, argv, err, sizeof err);
    assert_int_equal(rc, 0);
    assert_float_equal(c.screen_curve, 1.25f, TOL);
    /* the flag wins over the ini */
    char *argv2[] = {"xrdome", "--screen-curve", "off", "movie.mp4", NULL};
    rc = xrd_config_load(&c, path, 4, argv2, err, sizeof err);
    unlink(path);
    assert_int_equal(rc, 0);
    assert_true(c.screen_curve == 0.f);

    /* only in [general]; a bad value names the file, line and key */
    const char *texts[] = {"[general]\nscreen_curve = 0.5\n", "[general]\nscreen_curve = yes\n",
                           "[device.viture-pro]\nscreen_curve = 1\n"};
    for (int i = 0; i < 3; i++) {
        char want[80];
        write_tmp(path, texts[i]);
        xrd_config_defaults(&c);
        assert_int_equal(xrd_config_load_ini(&c, path, err, sizeof err), -1);
        snprintf(want, sizeof want, "%s:2:", path);
        assert_non_null(strstr(err, want));
        assert_non_null(strstr(err, "screen_curve"));
        unlink(path);
    }
    write_tmp(path, "[general]\nscreen_curve = off\n");
    xrd_config_defaults(&c);
    c.screen_curve = 2.f;
    assert_int_equal(xrd_config_load_ini(&c, path, err, sizeof err), 0);
    unlink(path);
    assert_true(c.screen_curve == 0.f);
}

static void flat_ini_keys(void **state)
{
    (void)state;
    char path[64], err[256] = "";
    write_tmp(path, "[general]\nscreen = locked\nffprobe = /opt/ff/ffprobe\n"
                    "[device.viture-pro]\nzoom = 1.2\nflat_zoom = 2.0\n");
    char *argv[] = {"xrdome", "movie.mp4", NULL};
    xrd_config c;
    int rc = xrd_config_load(&c, path, 2, argv, err, sizeof err);
    unlink(path);
    assert_int_equal(rc, 0);
    assert_float_equal(c.flat_zoom, 2.0f, TOL);
    assert_true(c.screen_locked);
    assert_string_equal(c.ffprobe, "/opt/ff/ffprobe");
    assert_float_equal(c.zoom, 1.2f, TOL);
    assert_float_equal(c.zoom_default, 1.2f, TOL);
}

static void flat_zoom_default_survives_zoom_flag(void **state)
{
    (void)state;
    char path[64], err[256] = "";
    write_tmp(path, "[device.viture-pro]\nzoom = 1.2\n");
    char *argv[] = {"xrdome", "--zoom", "3", "movie.mp4", NULL};
    xrd_config c;
    int rc = xrd_config_load(&c, path, 4, argv, err, sizeof err);
    unlink(path);
    assert_int_equal(rc, 0);
    assert_float_equal(c.zoom, 3.0f, TOL);
    assert_float_equal(c.zoom_default, 1.2f, TOL);
    assert_true(c.explicit_flags & XRD_SET_ZOOM);
}

static void flat_ini_bad_values_name_file_and_line(void **state)
{
    (void)state;
    const char *texts[] = {"[general]\nscreen = sideways\n", "[device.viture-pro]\nflat_zoom = 9\n",
                           "[device.viture-pro]\nflat_zoom = abc\n"};
    const char *keys[] = {"screen", "flat_zoom", "flat_zoom"};
    for (int i = 0; i < 3; i++) {
        char path[64], err[256] = "", want[80];
        write_tmp(path, texts[i]);
        xrd_config c;
        xrd_config_defaults(&c);
        assert_int_equal(xrd_config_load_ini(&c, path, err, sizeof err), -1);
        snprintf(want, sizeof want, "%s:2:", path);
        assert_non_null(strstr(err, want));
        assert_non_null(strstr(err, keys[i]));
        unlink(path);
    }
}

static void mpv_scale_flag(void **state)
{
    (void)state;
    char err[256] = "";
    xrd_config c;
    xrd_config_defaults(&c);
    assert_string_equal(c.mpv_scale, ""); /* off by default */

    assert_int_equal(parse_flags(&c, err, sizeof err, "--mpv-scale", "spline36"), 0);
    assert_string_equal(c.mpv_scale, "spline36");
    assert_int_equal(parse_flags(&c, err, sizeof err, "--mpv-scale", "ewa_lanczossharp"), 0);
    assert_string_equal(c.mpv_scale, "ewa_lanczossharp");
    assert_int_equal(parse_flags(&c, err, sizeof err, "--mpv-scale", "off"), 0);
    assert_string_equal(c.mpv_scale, "");

    /* the last one wins, and off turns an earlier one off */
    char *a[] = {"xrdome", "--mpv-scale", "spline36", "--mpv-scale", "off", "a.mp4", NULL};
    xrd_config_defaults(&c);
    assert_int_equal(xrd_config_parse_args(&c, 6, a, err, sizeof err), 0);
    assert_string_equal(c.mpv_scale, "");

    /* names are mpv's to check; xrdome only refuses empty and too long ones */
    assert_int_equal(parse_flags(&c, err, sizeof err, "--mpv-scale", ""), -1);
    assert_non_null(strstr(err, "--mpv-scale"));
    char long_name[64];
    memset(long_name, 's', sizeof long_name - 1);
    long_name[sizeof long_name - 1] = '\0';
    assert_int_equal(parse_flags(&c, err, sizeof err, "--mpv-scale", long_name), -1);
    assert_non_null(strstr(err, "--mpv-scale"));
    assert_string_equal(c.mpv_scale, "");
}

static void mpv_scale_ini_key_and_flag(void **state)
{
    (void)state;
    char path[64], err[256] = "";
    write_tmp(path, "[general]\nmpv_scale = ewa_lanczossharp\n");
    char *argv[] = {"xrdome", "movie.mp4", NULL};
    xrd_config c;
    assert_int_equal(xrd_config_load(&c, path, 2, argv, err, sizeof err), 0);
    assert_string_equal(c.mpv_scale, "ewa_lanczossharp");
    /* the flag wins, off included */
    char *off[] = {"xrdome", "--mpv-scale", "off", "movie.mp4", NULL};
    assert_int_equal(xrd_config_load(&c, path, 4, off, err, sizeof err), 0);
    assert_string_equal(c.mpv_scale, "");
    char *spl[] = {"xrdome", "--mpv-scale", "spline36", "movie.mp4", NULL};
    assert_int_equal(xrd_config_load(&c, path, 4, spl, err, sizeof err), 0);
    assert_string_equal(c.mpv_scale, "spline36");
    unlink(path);

    write_tmp(path, "[general]\nmpv_scale = off\n");
    assert_int_equal(xrd_config_load(&c, path, 2, argv, err, sizeof err), 0);
    assert_string_equal(c.mpv_scale, "");
    unlink(path);

    /* an empty value is an error naming the file, line and key; so is the key
     * in a device section */
    const char *bad[] = {"[general]\nmpv_scale =\n", "[device.viture-pro]\nmpv_scale = spline36\n"};
    for (int i = 0; i < 2; i++) {
        char want[80];
        write_tmp(path, bad[i]);
        xrd_config_defaults(&c);
        assert_int_equal(xrd_config_load_ini(&c, path, err, sizeof err), -1);
        snprintf(want, sizeof want, "%s:2:", path);
        assert_non_null(strstr(err, want));
        assert_non_null(strstr(err, "mpv_scale"));
        unlink(path);
    }
}

static void args_sync_after_swap_flag(void **state)
{
    (void)state;
    char err[256] = "";
    xrd_config c;
    xrd_config_defaults(&c);
    char *a1[] = {"xrdome", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 2, a1, err, sizeof err), 0);
    assert_false(c.sync_after_swap);
    char *a2[] = {"xrdome", "--sync-after-swap", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 3, a2, err, sizeof err), 0);
    assert_true(c.sync_after_swap);
    /* the flag survives a full load and takes no argument */
    xrd_config c2;
    assert_int_equal(xrd_config_load(&c2, NULL, 3, a2, err, sizeof err), 0);
    assert_true(c2.sync_after_swap);
    assert_string_equal(c2.file, "a.mp4");
}

static void args_missing_file(void **state)
{
    (void)state;
    char err[256] = "";
    char *argv[] = {"xrdome", "--windowed", NULL};
    xrd_config c;
    xrd_config_defaults(&c);
    assert_int_equal(xrd_config_parse_args(&c, 2, argv, err, sizeof err), -1);
    assert_true(strlen(err) > 0);
}

static void args_extra_positional(void **state)
{
    (void)state;
    char err[256] = "";
    char *argv[] = {"xrdome", "a.mp4", "b.mp4", NULL};
    xrd_config c;
    xrd_config_defaults(&c);
    assert_int_equal(xrd_config_parse_args(&c, 3, argv, err, sizeof err), -1);
    assert_non_null(strstr(err, "b.mp4"));
}

static void args_path_with_spaces(void **state)
{
    (void)state;
    char err[256] = "";
    char *argv[] = {"xrdome", "--timing-log", "/tmp/my logs/t.csv", "/home/me/My Videos/clip 180.mp4", NULL};
    xrd_config c;
    xrd_config_defaults(&c);
    assert_int_equal(xrd_config_parse_args(&c, 4, argv, err, sizeof err), 0);
    assert_string_equal(c.file, "/home/me/My Videos/clip 180.mp4");
    assert_string_equal(c.timing_log, "/tmp/my logs/t.csv");
}

static void args_flags_and_repeat_calls(void **state)
{
    (void)state;
    char err[256] = "";
    xrd_config c;
    xrd_config_defaults(&c);
    char *a1[] = {"xrdome", "a.mp4", "--require-hwdec", "--windowed", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, a1, err, sizeof err), 0);
    assert_true(c.require_hwdec);
    assert_true(c.windowed);
    assert_string_equal(c.file, "a.mp4");
    /* a second call in the same process must start from a clean getopt state */
    char *a2[] = {"xrdome", "--zoom", "1.5", "b.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, a2, err, sizeof err), 0);
    assert_float_equal(c.zoom, 1.5f, TOL);
    assert_string_equal(c.file, "b.mp4");
}

static void args_bad_values_and_unknown_option(void **state)
{
    (void)state;
    char err[256] = "";
    xrd_config c;
    xrd_config_defaults(&c);

    char *z[] = {"xrdome", "--zoom", "0.1", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, z, err, sizeof err), -1);
    assert_non_null(strstr(err, "zoom"));

    char *zn[] = {"xrdome", "--zoom", "abc", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, zn, err, sizeof err), -1);
    assert_non_null(strstr(err, "zoom"));

    char *u[] = {"xrdome", "--frobnicate", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 3, u, err, sizeof err), -1);
    assert_non_null(strstr(err, "frobnicate"));

    char *m[] = {"xrdome", "a.mp4", "--pose", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 3, m, err, sizeof err), -1);
    assert_non_null(strstr(err, "pose"));

    char *long_pose[] = {"xrdome", "--pose", "udp-opentrack:port=4242,"
        "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx",
        "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, long_pose, err, sizeof err), -1);
    assert_non_null(strstr(err, "pose"));
}

static void args_content_fov(void **state)
{
    (void)state;
    char err[256] = "";
    xrd_config c;
    xrd_config_defaults(&c);

    char *ok[] = {"xrdome", "--content-fov", "120x90", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, ok, err, sizeof err), 0);
    assert_float_equal(c.content_hfov, 120.0f, TOL);
    assert_float_equal(c.content_vfov, 90.0f, TOL);

    char *edge[] = {"xrdome", "--content-fov", "10x180", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, edge, err, sizeof err), 0);
    assert_float_equal(c.content_hfov, 10.0f, TOL);
    assert_float_equal(c.content_vfov, 180.0f, TOL);
}

static void args_content_fov_bad_values(void **state)
{
    (void)state;
    const char *bad[] = {"120", "0x90", "200x90", "axb", "120x", "x90", "120x90x1", "9.9x90",
                         "120x180.1", "120 x90", ""};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        char err[256] = "";
        xrd_config c;
        xrd_config_defaults(&c);
        char *a[] = {"xrdome", "--content-fov", (char *)bad[i], "a.mp4", NULL};
        assert_int_equal(xrd_config_parse_args(&c, 4, a, err, sizeof err), -1);
        assert_non_null(strstr(err, "content-fov"));
        assert_non_null(strstr(err, bad[i]));
        /* a failed parse leaves the previous value alone */
        assert_float_equal(c.content_hfov, 180.0f, TOL);
        assert_float_equal(c.content_vfov, 180.0f, TOL);
    }
}

static void args_mpv_profile_default_and_value(void **state)
{
    (void)state;
    char err[256] = "";
    xrd_config c;
    xrd_config_defaults(&c);
    assert_string_equal(c.mpv_profile, "fast");
    assert_int_equal(c.mpv_opt_count, 0);
    char *a[] = {"xrdome", "--mpv-profile", "default", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, a, err, sizeof err), 0);
    assert_string_equal(c.mpv_profile, "default");
    char long_name[64];
    memset(long_name, 'p', sizeof long_name - 1);
    long_name[sizeof long_name - 1] = '\0';
    char *b[] = {"xrdome", "--mpv-profile", long_name, "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, b, err, sizeof err), -1);
    assert_non_null(strstr(err, "mpv-profile"));
}

static void args_mpv_opt_stored_in_order(void **state)
{
    (void)state;
    char err[256] = "";
    xrd_config c;
    xrd_config_defaults(&c);
    char *a[] = {"xrdome", "--mpv-opt", "a=b", "--mpv-opt", "c=d=e", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 6, a, err, sizeof err), 0);
    assert_int_equal(c.mpv_opt_count, 2);
    assert_string_equal(c.mpv_opts[0], "a=b");
    assert_string_equal(c.mpv_opts[1], "c=d=e");
}

static void args_mpv_opt_bad_forms(void **state)
{
    (void)state;
    const char *bad[] = {"novalue", "=x", ""};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        char err[256] = "";
        xrd_config c;
        xrd_config_defaults(&c);
        char *a[] = {"xrdome", "--mpv-opt", (char *)bad[i], "a.mp4", NULL};
        assert_int_equal(xrd_config_parse_args(&c, 4, a, err, sizeof err), -1);
        assert_non_null(strstr(err, "mpv-opt"));
        assert_non_null(strstr(err, bad[i]));
        assert_int_equal(c.mpv_opt_count, 0);
    }
}

static void args_mpv_opt_limits(void **state)
{
    (void)state;
    char err[256] = "";
    xrd_config c;
    xrd_config_defaults(&c);
    char *argv[2 + 17 * 2 + 1];
    int n = 0;
    argv[n++] = "xrdome";
    for (int i = 0; i < 17; i++) {
        argv[n++] = "--mpv-opt";
        argv[n++] = "k=v";
    }
    argv[n++] = "a.mp4";
    argv[n] = NULL;
    /* 16 are fine, the 17th is an error */
    char *sixteen[2 + 16 * 2 + 1];
    memcpy(sixteen, argv, (size_t)(1 + 16 * 2) * sizeof *argv);
    sixteen[1 + 16 * 2] = "a.mp4";
    sixteen[2 + 16 * 2] = NULL;
    assert_int_equal(xrd_config_parse_args(&c, 2 + 16 * 2, sixteen, err, sizeof err), 0);
    assert_int_equal(c.mpv_opt_count, 16);
    xrd_config_defaults(&c);
    assert_int_equal(xrd_config_parse_args(&c, n, argv, err, sizeof err), -1);
    assert_non_null(strstr(err, "mpv-opt"));
    assert_non_null(strstr(err, "16"));

    /* 255 characters fit, 256 do not */
    char ok[256], toolong[257];
    memset(ok, 'v', sizeof ok - 1);
    memcpy(ok, "k=", 2);
    ok[255] = '\0';
    memset(toolong, 'v', sizeof toolong - 1);
    memcpy(toolong, "k=", 2);
    toolong[256] = '\0';
    xrd_config_defaults(&c);
    char *g[] = {"xrdome", "--mpv-opt", ok, "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, g, err, sizeof err), 0);
    assert_string_equal(c.mpv_opts[0], ok);
    xrd_config_defaults(&c);
    char *b[] = {"xrdome", "--mpv-opt", toolong, "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, b, err, sizeof err), -1);
    assert_non_null(strstr(err, "mpv-opt"));
}

static void args_convergence(void **state)
{
    (void)state;
    const char *ok[] = {"2", "-5", "5", "0.3", "-1.25"};
    const float want[] = {2.f, -5.f, 5.f, 0.3f, -1.25f};
    for (size_t i = 0; i < sizeof ok / sizeof ok[0]; i++) {
        char err[256] = "";
        xrd_config c;
        xrd_config_defaults(&c);
        char *a[] = {"xrdome", "--convergence", (char *)ok[i], "a.mp4", NULL};
        assert_int_equal(xrd_config_parse_args(&c, 4, a, err, sizeof err), 0);
        assert_float_equal(c.convergence, want[i], TOL);
    }
}

static void args_convergence_bad_values(void **state)
{
    (void)state;
    const char *bad[] = {"5.1", "-5.01", "10", "abc", "", "2deg", "nan", "inf"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        char err[256] = "";
        xrd_config c;
        xrd_config_defaults(&c);
        char *a[] = {"xrdome", "--convergence", (char *)bad[i], "a.mp4", NULL};
        assert_int_equal(xrd_config_parse_args(&c, 4, a, err, sizeof err), -1);
        assert_non_null(strstr(err, "convergence"));
        assert_non_null(strstr(err, bad[i]));
        assert_float_equal(c.convergence, 0.0f, TOL);
    }
}

static void args_filter(void **state)
{
    (void)state;
    char err[256] = "";
    xrd_config c;
    xrd_config_defaults(&c);
    char *a[] = {"xrdome", "--filter", "bilinear", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, a, err, sizeof err), 0);
    assert_int_equal(c.filter, XRD_FILTER_BILINEAR);
    char *b[] = {"xrdome", "--filter", "bicubic", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, b, err, sizeof err), 0);
    assert_int_equal(c.filter, XRD_FILTER_BICUBIC);
    char *d[] = {"xrdome", "--filter", "bicubic-ar", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, d, err, sizeof err), 0);
    assert_int_equal(c.filter, XRD_FILTER_BICUBIC_AR);
    char *e[] = {"xrdome", "--filter", "mitchell", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, e, err, sizeof err), 0);
    assert_int_equal(c.filter, XRD_FILTER_MITCHELL);

    const char *bad[] = {"lanczos", "lanczos2", "Bicubic", "", "nearest", "bicubic_ar"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        xrd_config_defaults(&c);
        char *x[] = {"xrdome", "--filter", (char *)bad[i], "a.mp4", NULL};
        assert_int_equal(xrd_config_parse_args(&c, 4, x, err, sizeof err), -1);
        assert_non_null(strstr(err, "filter"));
        assert_non_null(strstr(err, bad[i]));
        assert_non_null(strstr(err, "bicubic-ar"));
        assert_non_null(strstr(err, "mitchell"));
        assert_int_equal(c.filter, XRD_FILTER_BICUBIC);
    }
}

static void args_fbo_format(void **state)
{
    (void)state;
    char err[256] = "";
    xrd_config c;
    xrd_config_defaults(&c);
    char *a[] = {"xrdome", "--fbo-format", "rgba8", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, a, err, sizeof err), 0);
    assert_int_equal(c.fbo_format, XRD_FBO_RGBA8);
    char *b[] = {"xrdome", "--fbo-format", "rgb10", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, b, err, sizeof err), 0);
    assert_int_equal(c.fbo_format, XRD_FBO_RGB10);

    const char *bad[] = {"rgb10_a2", "RGB10", "", "rgba16f", "8"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        xrd_config_defaults(&c);
        c.fbo_format = XRD_FBO_RGBA8;
        char *x[] = {"xrdome", "--fbo-format", (char *)bad[i], "a.mp4", NULL};
        assert_int_equal(xrd_config_parse_args(&c, 4, x, err, sizeof err), -1);
        assert_non_null(strstr(err, "fbo-format"));
        if (bad[i][0])
            assert_non_null(strstr(err, bad[i]));
        else
            assert_non_null(strstr(err, "''"));
        assert_int_equal(c.fbo_format, XRD_FBO_RGBA8);
    }
}

static void args_dither(void **state)
{
    (void)state;
    char err[256] = "";
    xrd_config c;
    xrd_config_defaults(&c);
    char *a[] = {"xrdome", "--dither", "off", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, a, err, sizeof err), 0);
    assert_false(c.dither);
    char *b[] = {"xrdome", "--dither", "on", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, b, err, sizeof err), 0);
    assert_true(c.dither);

    const char *bad[] = {"yes", "ON", "", "1", "true"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        xrd_config_defaults(&c);
        char *x[] = {"xrdome", "--dither", (char *)bad[i], "a.mp4", NULL};
        assert_int_equal(xrd_config_parse_args(&c, 4, x, err, sizeof err), -1);
        assert_non_null(strstr(err, "dither"));
        if (bad[i][0])
            assert_non_null(strstr(err, bad[i]));
        else
            assert_non_null(strstr(err, "''"));
        assert_true(c.dither);
    }
}

static void args_mpv_log(void **state)
{
    (void)state;
    const char *ok[] = {"no", "fatal", "error", "warn", "info", "v", "debug"};
    for (size_t i = 0; i < sizeof ok / sizeof ok[0]; i++) {
        char err[256] = "";
        xrd_config c;
        xrd_config_defaults(&c);
        char *a[] = {"xrdome", "--mpv-log", (char *)ok[i], "a.mp4", NULL};
        assert_int_equal(xrd_config_parse_args(&c, 4, a, err, sizeof err), 0);
        assert_string_equal(c.mpv_log, ok[i]);
    }
    const char *bad[] = {"trace", "warning", "WARN", "", "debugx"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        char err[256] = "";
        xrd_config c;
        xrd_config_defaults(&c);
        char *a[] = {"xrdome", "--mpv-log", (char *)bad[i], "a.mp4", NULL};
        assert_int_equal(xrd_config_parse_args(&c, 4, a, err, sizeof err), -1);
        assert_non_null(strstr(err, "mpv-log"));
        assert_non_null(strstr(err, bad[i]));
        assert_string_equal(c.mpv_log, "warn");
    }
}

static void ini_new_flags_are_not_keys(void **state)
{
    (void)state;
    const char *keys[] = {"convergence = 1", "filter = bilinear", "mpv_log = info",
                          "fbo_format = rgba8", "dither = off"};
    for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++) {
        char path[64], err[256] = "", text[128];
        snprintf(text, sizeof text, "[device.viture-pro]\n%s\n", keys[i]);
        write_tmp(path, text);
        xrd_config c;
        xrd_config_defaults(&c);
        assert_int_equal(xrd_config_load_ini(&c, path, err, sizeof err), -1);
        assert_non_null(strstr(err, "unknown key"));
        unlink(path);
    }
}

static void ini_content_fov_is_not_a_key(void **state)
{
    (void)state;
    char path[64], err[256] = "";
    write_tmp(path, "[device.viture-pro]\ncontent_fov = 120x90\n");
    xrd_config c;
    xrd_config_defaults(&c);
    assert_int_equal(xrd_config_load_ini(&c, path, err, sizeof err), -1);
    assert_non_null(strstr(err, "content_fov"));
    unlink(path);
}

static void load_unknown_device_names_it(void **state)
{
    (void)state;
    char path[64], err[256] = "";
    write_tmp(path, SPEC_INI);
    char *argv[] = {"xrdome", "--device", "rokid-max", "a.mp4", NULL};
    xrd_config c;
    int rc = xrd_config_load(&c, path, 4, argv, err, sizeof err);
    unlink(path);
    assert_int_equal(rc, -1);
    assert_non_null(strstr(err, "rokid-max"));

    rc = xrd_config_load(&c, NULL, 4, argv, err, sizeof err);
    assert_int_equal(rc, -1);
    assert_non_null(strstr(err, "rokid-max"));
}

static void load_ini_defined_device_ok(void **state)
{
    (void)state;
    char path[64], err[256] = "";
    write_tmp(path, "[device.rokid-max]\nfov_diag = 50\n");
    char *argv[] = {"xrdome", "--device", "rokid-max", "a.mp4", NULL};
    xrd_config c;
    int rc = xrd_config_load(&c, path, 4, argv, err, sizeof err);
    unlink(path);
    assert_int_equal(rc, 0);
    assert_float_equal(c.fov_diag, 50.0f, TOL);
}

static void load_ini_device_without_fov_is_error(void **state)
{
    (void)state;
    char path[64], err[256] = "";
    write_tmp(path, "[device.rokid-max]\nzoom = 1.5\n");
    char *argv[] = {"xrdome", "--device", "rokid-max", "a.mp4", NULL};
    xrd_config c;
    int rc = xrd_config_load(&c, path, 4, argv, err, sizeof err);
    unlink(path);
    assert_int_equal(rc, -1);
    assert_non_null(strstr(err, "rokid-max"));
    assert_non_null(strstr(err, "fov_diag"));
}

static void load_builtin_keeps_fov_when_ini_omits_it(void **state)
{
    (void)state;
    char path[64], err[256] = "";
    write_tmp(path, "[device.xreal-air2pro]\nzoom = 1.5\n");
    char *argv[] = {"xrdome", "--device", "xreal-air2pro", "a.mp4", NULL};
    xrd_config c;
    int rc = xrd_config_load(&c, path, 4, argv, err, sizeof err);
    unlink(path);
    assert_int_equal(rc, 0);
    assert_float_equal(c.fov_diag, 45.0f, TOL);
    assert_float_equal(c.zoom, 1.5f, TOL);
}

static void load_null_ini_and_builtin_fov(void **state)
{
    (void)state;
    char err[256] = "";
    xrd_config c;
    char *a[] = {"xrdome", "--device", "xreal-air2pro", "a.mp4", NULL};
    assert_int_equal(xrd_config_load(&c, NULL, 4, a, err, sizeof err), 0);
    assert_float_equal(c.fov_diag, 45.0f, TOL);
    char *b[] = {"xrdome", "a.mp4", NULL};
    assert_int_equal(xrd_config_load(&c, NULL, 2, b, err, sizeof err), 0);
    assert_string_equal(c.device, "viture-pro");
    assert_float_equal(c.fov_diag, 43.0f, TOL);
}

static void load_bad_ini_reports_key(void **state)
{
    (void)state;
    char path[64], err[256] = "";
    write_tmp(path, "[device.viture-pro]\nzoom = 9\n");
    char *argv[] = {"xrdome", "a.mp4", NULL};
    xrd_config c;
    int rc = xrd_config_load(&c, path, 2, argv, err, sizeof err);
    unlink(path);
    assert_int_equal(rc, -1);
    assert_non_null(strstr(err, "zoom"));
}

/* The default-path tests change HOME and XDG_CONFIG_HOME; these put them back. */
typedef struct {
    bool set;
    char value[4096];
} saved_var;

static saved_var saved_home, saved_xdg;

static void save_var(saved_var *v, const char *name)
{
    const char *s = getenv(name);
    v->set = s != NULL;
    snprintf(v->value, sizeof v->value, "%s", s ? s : "");
}

static void restore_var(const saved_var *v, const char *name)
{
    if (v->set)
        setenv(name, v->value, 1);
    else
        unsetenv(name);
}

static int save_env(void **state)
{
    (void)state;
    save_var(&saved_home, "HOME");
    save_var(&saved_xdg, "XDG_CONFIG_HOME");
    return 0;
}

static int restore_env(void **state)
{
    (void)state;
    restore_var(&saved_home, "HOME");
    restore_var(&saved_xdg, "XDG_CONFIG_HOME");
    return 0;
}

static void default_path_prefers_xdg(void **state)
{
    (void)state;
    char buf[256];
    setenv("XDG_CONFIG_HOME", "/xdg/conf", 1);
    setenv("HOME", "/home/nick", 1);
    assert_int_equal(xrd_config_default_path(buf, sizeof buf), 0);
    assert_string_equal(buf, "/xdg/conf/xrdome/config.ini");
}

static void default_path_falls_back_to_home(void **state)
{
    (void)state;
    char buf[256];
#ifdef _WIN32
    /* Windows: %APPDATA% (the known folder), never HOME. Every platform's
     * choice is tested in test_platform.c. */
    setenv("HOME", "/home/nick", 1);
    unsetenv("XDG_CONFIG_HOME");
    assert_int_equal(xrd_config_default_path(buf, sizeof buf), 0);
    assert_null(strstr(buf, "/home/nick"));
    size_t n = strlen(buf), k = strlen("\\xrdome\\config.ini");
    assert_true(n > k && strcmp(buf + n - k, "\\xrdome\\config.ini") == 0);
    setenv("XDG_CONFIG_HOME", "rel/conf", 1);
    assert_int_equal(xrd_config_default_path(buf, sizeof buf), 0);
    assert_null(strstr(buf, "rel/conf"));
    return;
#endif
    setenv("HOME", "/home/nick", 1);
    unsetenv("XDG_CONFIG_HOME");
    assert_int_equal(xrd_config_default_path(buf, sizeof buf), 0);
    assert_string_equal(buf, "/home/nick/.config/xrdome/config.ini");

    /* empty or relative XDG_CONFIG_HOME is ignored (XDG base dir spec) */
    setenv("XDG_CONFIG_HOME", "", 1);
    assert_int_equal(xrd_config_default_path(buf, sizeof buf), 0);
    assert_string_equal(buf, "/home/nick/.config/xrdome/config.ini");
    setenv("XDG_CONFIG_HOME", "rel/conf", 1);
    assert_int_equal(xrd_config_default_path(buf, sizeof buf), 0);
    assert_string_equal(buf, "/home/nick/.config/xrdome/config.ini");
}

static void default_path_fails_without_env_or_space(void **state)
{
    (void)state;
    char buf[256];
#ifdef _WIN32
    /* The known folder is always there; only a short buffer fails. */
    unsetenv("XDG_CONFIG_HOME");
    char tiny[8];
    assert_int_equal(xrd_config_default_path(tiny, sizeof tiny), -1);
    (void)buf;
    return;
#endif
    unsetenv("XDG_CONFIG_HOME");
    unsetenv("HOME");
    assert_int_equal(xrd_config_default_path(buf, sizeof buf), -1);
    setenv("HOME", "", 1);
    assert_int_equal(xrd_config_default_path(buf, sizeof buf), -1);

    setenv("HOME", "/home/nick", 1);
    char small[16];
    assert_int_equal(xrd_config_default_path(small, sizeof small), -1);
    /* exactly fits: strlen("/home/nick/.config/xrdome/config.ini") == 36 */
    char exact[37];
    assert_int_equal(xrd_config_default_path(exact, sizeof exact), 0);
    assert_string_equal(exact, "/home/nick/.config/xrdome/config.ini");
    char one_short[36];
    assert_int_equal(xrd_config_default_path(one_short, sizeof one_short), -1);
}

static void args_dev_frames_and_dump(void **state)
{
    (void)state;
    char err[256] = "";
    xrd_config c;
    xrd_config_defaults(&c);
    assert_int_equal(c.frames, 0);
    assert_string_equal(c.dump_frame, "");

    char *a[] = {"xrdome", "--frames", "30", "--dump-frame", "/tmp/out dir/f.ppm", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 6, a, err, sizeof err), 0);
    assert_int_equal(c.frames, 30);
    assert_string_equal(c.dump_frame, "/tmp/out dir/f.ppm");

    xrd_config_defaults(&c);
    char *f[] = {"xrdome", "--frames", "1", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, f, err, sizeof err), 0);
    assert_int_equal(c.frames, 1);
}

static void args_dev_frames_bad_values(void **state)
{
    (void)state;
    char err[256] = "";
    xrd_config c;
    const char *bad[] = {"0", "-3", "abc", "12x", "", "99999999999"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        xrd_config_defaults(&c);
        err[0] = '\0';
        char *a[] = {"xrdome", "--frames", (char *)bad[i], "a.mp4", NULL};
        assert_int_equal(xrd_config_parse_args(&c, 4, a, err, sizeof err), -1);
        assert_non_null(strstr(err, "--frames"));
    }
}

static void args_dev_dump_requires_frames(void **state)
{
    (void)state;
    char err[256] = "";
    xrd_config c;
    xrd_config_defaults(&c);
    char *a[] = {"xrdome", "--dump-frame", "out.ppm", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, a, err, sizeof err), -1);
    assert_non_null(strstr(err, "--dump-frame"));
    assert_non_null(strstr(err, "--frames"));
}

static void args_dev_press(void **state)
{
    (void)state;
    char err[256] = "";
    xrd_config c;
    xrd_config_defaults(&c);
    assert_string_equal(c.press, "");

    char *a[] = {"xrdome", "--frames", "5", "--press", "PageDown,PageUp", "a.jpg", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 6, a, err, sizeof err), 0);
    assert_string_equal(c.press, "PageDown,PageUp");

    xrd_config_defaults(&c);
    char *n[] = {"xrdome", "--press", "PageDown", "a.jpg", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, n, err, sizeof err), -1);
    assert_non_null(strstr(err, "--press"));
    assert_non_null(strstr(err, "--frames"));

    xrd_config_defaults(&c);
    char *e[] = {"xrdome", "--frames", "5", "--press", "", "a.jpg", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 6, e, err, sizeof err), -1);
    assert_non_null(strstr(err, "--press"));
}

static void args_dev_mipmap_flags(void **state)
{
    (void)state;
    char err[256] = "";
    xrd_config c;
    xrd_config_defaults(&c);
    assert_false(c.mipmap_force);
    assert_false(c.mipmap_check);

    char *a[] = {"xrdome", "--mipmap-force", "--mipmap-check", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, a, err, sizeof err), 0);
    assert_true(c.mipmap_force);
    assert_true(c.mipmap_check);
    assert_int_equal(c.explicit_flags, 0u);

    xrd_config_defaults(&c);
    char *f[] = {"xrdome", "--mipmap-force", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 3, f, err, sizeof err), 0);
    assert_true(c.mipmap_force);
    assert_false(c.mipmap_check);

    /* development flags take no value */
    xrd_config_defaults(&c);
    char *v[] = {"xrdome", "--mipmap-force=on", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 3, v, err, sizeof err), -1);
}

static unsigned load_flags(int argc, char **argv)
{
    char err[256] = "";
    xrd_config c;
    assert_int_equal(xrd_config_load(&c, NULL, argc, argv, err, sizeof err), 0);
    return c.explicit_flags;
}

static void args_explicit_flags(void **state)
{
    (void)state;
    char *none[] = {"xrdome", "a.mp4", NULL};
    assert_int_equal(load_flags(2, none), 0);
    char *zoom[] = {"xrdome", "--zoom", "0.5", "a.mp4", NULL};
    assert_int_equal(load_flags(4, zoom), XRD_SET_ZOOM);
    char *layout[] = {"xrdome", "--layout", "mono", "a.mp4", NULL};
    assert_int_equal(load_flags(4, layout), XRD_SET_LAYOUT);
    char *fov[] = {"xrdome", "--content-fov", "120x90", "a.mp4", NULL};
    assert_int_equal(load_flags(4, fov), XRD_SET_CONTENT_FOV);
    char *conv[] = {"xrdome", "--convergence", "1", "a.mp4", NULL};
    assert_int_equal(load_flags(4, conv), XRD_SET_CONVERGENCE);
    char *all[] = {"xrdome", "--zoom", "0.5", "--layout", "mono", "--content-fov", "120x90",
                   "--convergence", "1", "a.mp4", NULL};
    assert_int_equal(load_flags(10, all),
                     XRD_SET_ZOOM | XRD_SET_LAYOUT | XRD_SET_CONTENT_FOV | XRD_SET_CONVERGENCE);
}

static void explicit_default_value_counts(void **state)
{
    (void)state;
    char *argv[] = {"xrdome", "--zoom", "1.0", "a.mp4", NULL};
    assert_int_equal(load_flags(4, argv), XRD_SET_ZOOM);
}

static void ini_zoom_is_not_explicit(void **state)
{
    (void)state;
    char path[64], err[256] = "";
    write_tmp(path, "[device.viture-pro]\nzoom = 0.8\n");
    char *argv[] = {"xrdome", "a.mp4", NULL};
    xrd_config c;
    int rc = xrd_config_load(&c, path, 2, argv, err, sizeof err);
    unlink(path);
    assert_int_equal(rc, 0);
    assert_float_equal(c.zoom, 0.8f, TOL);
    assert_int_equal(c.explicit_flags, 0);
}

static void resume_flags_and_ini(void **state)
{
    (void)state;
    char err[256] = "", path[64];
    xrd_config c;
    /* off by default */
    char *a0[] = {"xrdome", "a.mp4", NULL};
    xrd_config_defaults(&c);
    assert_int_equal(xrd_config_parse_args(&c, 2, a0, err, sizeof err), 0);
    assert_false(c.resume);
    char *a1[] = {"xrdome", "--resume", "a.mp4", NULL};
    xrd_config_defaults(&c);
    assert_int_equal(xrd_config_parse_args(&c, 3, a1, err, sizeof err), 0);
    assert_true(c.resume);
    /* the last of the two wins */
    char *a2[] = {"xrdome", "--resume", "--no-resume", "a.mp4", NULL};
    xrd_config_defaults(&c);
    assert_int_equal(xrd_config_parse_args(&c, 4, a2, err, sizeof err), 0);
    assert_false(c.resume);
    char *a3[] = {"xrdome", "--no-resume", "--resume", "a.mp4", NULL};
    xrd_config_defaults(&c);
    assert_int_equal(xrd_config_parse_args(&c, 4, a3, err, sizeof err), 0);
    assert_true(c.resume);

    /* ini: resume = yes, and a flag beats it */
    write_tmp(path, "[general]\nresume = yes\n");
    xrd_config_defaults(&c);
    assert_int_equal(xrd_config_load_ini(&c, path, err, sizeof err), 0);
    assert_true(c.resume);
    char *b1[] = {"xrdome", "--windowed", "a.mp4", NULL};
    assert_int_equal(xrd_config_load(&c, path, 3, b1, err, sizeof err), 0);
    assert_true(c.resume);
    char *b2[] = {"xrdome", "--no-resume", "a.mp4", NULL};
    assert_int_equal(xrd_config_load(&c, path, 3, b2, err, sizeof err), 0);
    assert_false(c.resume);
    write_tmp(path, "[general]\nresume = no\n");
    char *b3[] = {"xrdome", "--resume", "a.mp4", NULL};
    assert_int_equal(xrd_config_load(&c, path, 3, b3, err, sizeof err), 0);
    assert_true(c.resume);
    write_tmp(path, "[general]\nresume = maybe\n");
    assert_int_equal(xrd_config_load(&c, path, 3, b3, err, sizeof err), -1);
    assert_non_null(strstr(err, "resume"));
    unlink(path);
}

static void args_memory_flags(void **state)
{
    (void)state;
    char err[256] = "";
    xrd_config c;
    char *a1[] = {"xrdome", "--no-memory", "a.mp4", NULL};
    xrd_config_defaults(&c);
    assert_int_equal(xrd_config_parse_args(&c, 3, a1, err, sizeof err), 0);
    assert_true(c.no_memory);
    assert_false(c.forget);
    char *a2[] = {"xrdome", "--forget", "a.mp4", NULL};
    xrd_config_defaults(&c);
    assert_int_equal(xrd_config_parse_args(&c, 3, a2, err, sizeof err), 0);
    assert_false(c.no_memory);
    assert_true(c.forget);
    char *a3[] = {"xrdome", "--no-memory", "--forget", "a.mp4", NULL};
    xrd_config_defaults(&c);
    assert_int_equal(xrd_config_parse_args(&c, 4, a3, err, sizeof err), 0);
    assert_true(c.no_memory);
    assert_true(c.forget);
}

static void ini_rejects_new_keys(void **state)
{
    (void)state;
    const char *keys[] = {"no_memory = 1", "forget = 1"};
    for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++) {
        char path[64], err[256] = "", text[128];
        snprintf(text, sizeof text, "[general]\n%s\n", keys[i]);
        write_tmp(path, text);
        xrd_config c;
        xrd_config_defaults(&c);
        assert_int_equal(xrd_config_load_ini(&c, path, err, sizeof err), -1);
        assert_non_null(strstr(err, "unknown key"));
        unlink(path);
    }
}

static void window_size_and_eye_flags(void **state)
{
    (void)state;
    char err[256] = "";
    xrd_config c;

    xrd_config_defaults(&c);
    assert_int_equal(c.window_w, 0);
    assert_int_equal(c.window_h, 0);
    assert_int_equal(c.window_eye, XRD_WINDOW_EYE_BOTH);

    /* each flag implies --windowed */
    char *a1[] = {"xrdome", "--window-size", "1920x540", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, a1, err, sizeof err), 0);
    assert_int_equal(c.window_w, 1920);
    assert_int_equal(c.window_h, 540);
    assert_true(c.windowed);
    assert_int_equal(c.window_eye, XRD_WINDOW_EYE_BOTH);

    xrd_config_defaults(&c);
    char *a2[] = {"xrdome", "--window-eye", "right", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, a2, err, sizeof err), 0);
    assert_int_equal(c.window_eye, XRD_WINDOW_EYE_RIGHT);
    assert_true(c.windowed);
    assert_int_equal(c.window_w, 0);

    xrd_config_defaults(&c);
    char *a3[] = {"xrdome", "--window-eye", "left", "--window-size", "1920x1080", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 6, a3, err, sizeof err), 0);
    assert_int_equal(c.window_eye, XRD_WINDOW_EYE_LEFT);
    assert_int_equal(c.window_w, 1920);
    assert_int_equal(c.window_h, 1080);

    /* both is the default and does not by itself ask for a window */
    xrd_config_defaults(&c);
    char *a4[] = {"xrdome", "--window-eye", "both", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 4, a4, err, sizeof err), 0);
    assert_false(c.windowed);

    static const char *const bad[] = {"1920", "1920x", "x540", "1920x540x2", "1920X540",
                                      "8x540", "1920x8", "8193x540", "1920x8193", "-1x540",
                                      "1920x540 ", "wide"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        char v[32];
        snprintf(v, sizeof v, "%s", bad[i]);
        char *b[] = {"xrdome", "--window-size", v, "a.mp4", NULL};
        xrd_config_defaults(&c);
        err[0] = '\0';
        assert_int_equal(xrd_config_parse_args(&c, 4, b, err, sizeof err), -1);
        assert_non_null(strstr(err, "--window-size"));
        assert_false(c.windowed);
    }

    char *b2[] = {"xrdome", "--window-eye", "middle", "a.mp4", NULL};
    xrd_config_defaults(&c);
    assert_int_equal(xrd_config_parse_args(&c, 4, b2, err, sizeof err), -1);
    assert_non_null(strstr(err, "--window-eye"));
}

static void capture_flag(void **state)
{
    (void)state;
    char err[256] = "";
    xrd_config c;
    xrd_config_defaults(&c);
    assert_string_equal(c.capture, "");
    assert_false(c.capture_copy);

    /* no file is needed, before and after a full load */
    char *a1[] = {"xrdome", "--capture", "pick", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 3, a1, err, sizeof err), 0);
    assert_string_equal(c.capture, "pick");
    assert_string_equal(c.file, "");
    assert_false(c.windowed);
    assert_false(c.capture_copy);
    assert_int_equal(xrd_config_load(&c, NULL, 3, a1, err, sizeof err), 0);
    assert_string_equal(c.capture, "pick");
    assert_string_equal(c.file, "");

    /* a file as well is an error, on either side of the flag */
    char *a2[] = {"xrdome", "--capture", "pick", "film.mp4", NULL};
    char *a3[] = {"xrdome", "film.mp4", "--capture", "pick", NULL};
    char **both[] = {a2, a3};
    for (size_t i = 0; i < 2; i++) {
        xrd_config_defaults(&c);
        err[0] = '\0';
        assert_int_equal(xrd_config_parse_args(&c, 4, both[i], err, sizeof err), -1);
        assert_non_null(strstr(err, "--capture takes no input file"));
    }

    /* --windowed and --window-size are not --capture, and go with it */
    xrd_config_defaults(&c);
    char *a4[] = {"xrdome", "--windowed", "--window-size", "800x300", "a.mp4", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 5, a4, err, sizeof err), 0);
    assert_true(c.windowed);
    assert_int_equal(c.window_w, 800);
    assert_int_equal(c.window_h, 300);
    assert_string_equal(c.capture, "");
    assert_string_equal(c.file, "a.mp4");
    xrd_config_defaults(&c);
    char *a5[] = {"xrdome", "--windowed", "--capture-copy", "--capture", "0x3a00007", NULL};
    assert_int_equal(xrd_config_parse_args(&c, 5, a5, err, sizeof err), 0);
    assert_true(c.windowed);
    assert_true(c.capture_copy);
    assert_string_equal(c.capture, "0x3a00007");

    /* values that name no window */
    char longest[400];
    memset(longest, 'a', sizeof longest);
    longest[sizeof longest - 1] = '\0';
    char *bad[] = {"", "0xzz", longest};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        xrd_config_defaults(&c);
        char *b[] = {"xrdome", "--capture", bad[i], NULL};
        err[0] = '\0';
        assert_int_equal(xrd_config_parse_args(&c, 3, b, err, sizeof err), -1);
        assert_non_null(strstr(err, "--capture"));
    }
}

int main(void)
{
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(defaults_match_spec),
        cmocka_unit_test(ini_absent_is_ok),
        cmocka_unit_test(ini_spec_xreal_via_load),
        cmocka_unit_test(ini_reads_only_selected_device_section),
        cmocka_unit_test(ini_comments_and_blank_lines),
        cmocka_unit_test(ini_zoom_out_of_range),
        cmocka_unit_test(ini_fov_out_of_range),
        cmocka_unit_test(ini_non_numeric_and_unknown_key),
        cmocka_unit_test(ini_key_outside_section),
        cmocka_unit_test(ini_path_is_directory),
        cmocka_unit_test(args_layout_mono),
        cmocka_unit_test(args_cli_overrides_ini),
        cmocka_unit_test(args_bad_layout),
        cmocka_unit_test(args_bad_proj),
        cmocka_unit_test(args_missing_file),
        cmocka_unit_test(args_extra_positional),
        cmocka_unit_test(args_path_with_spaces),
        cmocka_unit_test(args_flags_and_repeat_calls),
        cmocka_unit_test(args_bad_values_and_unknown_option),
        cmocka_unit_test(args_content_fov),
        cmocka_unit_test(args_content_fov_bad_values),
        cmocka_unit_test(args_mpv_profile_default_and_value),
        cmocka_unit_test(args_mpv_opt_stored_in_order),
        cmocka_unit_test(args_mpv_opt_bad_forms),
        cmocka_unit_test(args_mpv_opt_limits),
        cmocka_unit_test(args_convergence),
        cmocka_unit_test(args_convergence_bad_values),
        cmocka_unit_test(args_filter),
        cmocka_unit_test(args_fbo_format),
        cmocka_unit_test(args_dither),
        cmocka_unit_test(args_mpv_log),
        cmocka_unit_test(ini_new_flags_are_not_keys),
        cmocka_unit_test(flat_defaults),
        cmocka_unit_test(flat_flag_proj),
        cmocka_unit_test(flat_flag_layout_auto_and_tb),
        cmocka_unit_test(flat_flag_packing),
        cmocka_unit_test(flat_flag_zoom_mode_screen_mipmap),
        cmocka_unit_test(deband_flag_ini_and_precedence),
        cmocka_unit_test(flag_screen_curve),
        cmocka_unit_test(ini_screen_curve),
        cmocka_unit_test(sharpen_flag_and_ini),
        cmocka_unit_test(depth_helper_flag_and_ini),
        cmocka_unit_test(flat_ini_keys),
        cmocka_unit_test(flat_zoom_default_survives_zoom_flag),
        cmocka_unit_test(flat_ini_bad_values_name_file_and_line),
        cmocka_unit_test(mpv_scale_flag),
        cmocka_unit_test(mpv_scale_ini_key_and_flag),
        cmocka_unit_test(ini_content_fov_is_not_a_key),
        cmocka_unit_test(load_unknown_device_names_it),
        cmocka_unit_test(load_ini_defined_device_ok),
        cmocka_unit_test(load_ini_device_without_fov_is_error),
        cmocka_unit_test(load_builtin_keeps_fov_when_ini_omits_it),
        cmocka_unit_test(load_null_ini_and_builtin_fov),
        cmocka_unit_test(load_bad_ini_reports_key),
        cmocka_unit_test_setup_teardown(default_path_prefers_xdg, save_env, restore_env),
        cmocka_unit_test_setup_teardown(default_path_falls_back_to_home, save_env, restore_env),
        cmocka_unit_test_setup_teardown(default_path_fails_without_env_or_space, save_env, restore_env),
        cmocka_unit_test(args_dev_frames_and_dump),
        cmocka_unit_test(args_dev_press),
        cmocka_unit_test(args_dev_frames_bad_values),
        cmocka_unit_test(args_dev_dump_requires_frames),
        cmocka_unit_test(args_dev_mipmap_flags),
        cmocka_unit_test(args_sync_after_swap_flag),
        cmocka_unit_test(args_explicit_flags),
        cmocka_unit_test(explicit_default_value_counts),
        cmocka_unit_test(ini_zoom_is_not_explicit),
        cmocka_unit_test(args_memory_flags),
        cmocka_unit_test(resume_flags_and_ini),
        cmocka_unit_test(ini_rejects_new_keys),
        cmocka_unit_test(sbs_switch_flag),
        cmocka_unit_test(sbs_switch_ini),
        cmocka_unit_test(hwdec_flag_and_ini),
        cmocka_unit_test(window_size_and_eye_flags),
        cmocka_unit_test(capture_flag),
    };
    save_env(NULL);
    int failed = cmocka_run_group_tests(tests, NULL, NULL);
    /* Guard against a test that changes the environment without restoring it. */
    const char *home = getenv("HOME"), *xdg = getenv("XDG_CONFIG_HOME");
    if ((home != NULL) != saved_home.set || (home && strcmp(home, saved_home.value) != 0) ||
        (xdg != NULL) != saved_xdg.set || (xdg && strcmp(xdg, saved_xdg.value) != 0)) {
        fprintf(stderr, "test_config: HOME or XDG_CONFIG_HOME not restored\n");
        return 1;
    }
    return failed;
}
