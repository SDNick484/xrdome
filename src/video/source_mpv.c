/* mpv behind the picture-source interface: each op is one xrd_player call. */
#include "video/source.h"

#include "video/player_mpv.h"

static int update(void *self)
{
    return xrd_player_update(self);
}

static bool finished(const void *self)
{
    return xrd_player_finished(self);
}

static void after_swap(void *self)
{
    xrd_player_report_swap(self);
}

static unsigned texture(const void *self)
{
    return xrd_player_texture(self);
}

static void texture_size(const void *self, int *w, int *h)
{
    xrd_player_texture_size(self, w, h);
}

static int texture_bits(const void *self)
{
    return xrd_player_texture_bits(self);
}

static void picture_size(const void *self, int *w, int *h)
{
    xrd_player_video_size(self, w, h);
}

static unsigned long frame_serial(const void *self)
{
    return xrd_player_frame_serial(self);
}

static bool shown(const void *self)
{
    return xrd_player_file_shown(self);
}

static void set_mipmaps(void *self, bool want)
{
    xrd_player_set_mipmaps(self, want);
}

static bool mipmapped(const void *self)
{
    return xrd_player_mipmapped(self);
}

static const char *error(const void *self)
{
    return xrd_player_error(self);
}

xrd_source xrd_source_mpv(xrd_player *p)
{
    static const xrd_source_ops ops = {
        .update = update,
        .finished = finished,
        .after_swap = after_swap,
        .texture = texture,
        .texture_size = texture_size,
        .texture_bits = texture_bits,
        .picture_size = picture_size,
        .frame_serial = frame_serial,
        .shown = shown,
        .set_mipmaps = set_mipmaps,
        .mipmapped = mipmapped,
        .error = error,
    };
    return (xrd_source){.ops = &ops, .self = p};
}
