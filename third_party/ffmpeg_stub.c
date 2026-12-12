// ffmpeg_stub.c — stub implementations for mediandk.c and video_player.c
// when FFmpeg is disabled (SKIP_FFMPEG / HYDROID_NO_FFMPEG).
// The real files are not compiled in that case; these stubs keep the
// symbols that other source files reference (mediandk_resolve,
// mediandk_video_window, video_player_start, video_player_active,
// video_player_input, video_player_swap) available as no-ops.
#include "android_shim.h"
#include <string.h>

// The AMEDIAFORMAT_KEY_* names are data, not calls: each one is a global pointer to its
// string (mediandk.c defines them when FFmpeg is on). Roblox's dyninit constructor reads
// the pointer through the GOT and dereferences it ("mime", "width", ...); leaving the
// imports NULL there is a null read that stops the whole init_array (the RSL panic came
// afterwards). The keys are just strings, so they need no decoder and stay available in
// the FFmpeg-less build.
#define KEY(name, text) const char *AMEDIAFORMAT_KEY_##name = text;
KEY(MIME, "mime") KEY(WIDTH, "width") KEY(HEIGHT, "height") KEY(DURATION, "durationUs")
KEY(CHANNEL_COUNT, "channel-count") KEY(SAMPLE_RATE, "sample-rate") KEY(COLOR_FORMAT, "color-format")
KEY(COLOR_STANDARD, "color-standard") KEY(COLOR_RANGE, "color-range") KEY(COLOR_TRANSFER, "color-transfer")
KEY(FRAME_RATE, "frame-rate") KEY(MAX_INPUT_SIZE, "max-input-size") KEY(STRIDE, "stride")
KEY(SLICE_HEIGHT, "slice-height") KEY(DISPLAY_WIDTH, "display-width") KEY(DISPLAY_HEIGHT, "display-height")
KEY(ROTATION, "rotation-degrees") KEY(BIT_RATE, "bitrate") KEY(LANGUAGE, "language") KEY(IS_ADTS, "is-adts")
KEY(PCM_ENCODING, "pcm-encoding") KEY(CSD_0, "csd-0") KEY(CSD_1, "csd-1") KEY(CSD_2, "csd-2")
KEY(PROFILE, "profile") KEY(LEVEL, "level") KEY(AAC_PROFILE, "aac-profile") KEY(TRACK_ID, "track-id")
KEY(I_FRAME_INTERVAL, "i-frame-interval") KEY(MAX_WIDTH, "max-width") KEY(MAX_HEIGHT, "max-height")
KEY(HDR_STATIC_INFO, "hdr-static-info") KEY(DISPLAY_CROP, "crop")
#undef KEY
#define D(name) { "AMEDIAFORMAT_KEY_" #name, (void *)&AMEDIAFORMAT_KEY_##name }
static const struct { const char *name; void *addr; } media_keys[] = {
    D(MIME), D(WIDTH), D(HEIGHT), D(DURATION), D(CHANNEL_COUNT), D(SAMPLE_RATE), D(COLOR_FORMAT),
    D(COLOR_STANDARD), D(COLOR_RANGE), D(COLOR_TRANSFER), D(FRAME_RATE), D(MAX_INPUT_SIZE), D(STRIDE),
    D(SLICE_HEIGHT), D(DISPLAY_WIDTH), D(DISPLAY_HEIGHT), D(ROTATION), D(BIT_RATE), D(LANGUAGE), D(IS_ADTS),
    D(PCM_ENCODING), D(CSD_0), D(CSD_1), D(CSD_2), D(PROFILE), D(LEVEL), D(AAC_PROFILE), D(TRACK_ID),
    D(I_FRAME_INTERVAL), D(MAX_WIDTH), D(MAX_HEIGHT), D(HDR_STATIC_INFO), D(DISPLAY_CROP),
};

void *mediandk_resolve(const char *name) {
    for (size_t i = 0; i < sizeof(media_keys) / sizeof(media_keys[0]); i++)
        if (strcmp(media_keys[i].name, name) == 0) return media_keys[i].addr;
    return NULL;
}

void *mediandk_video_window(void *surface) {
    (void)surface;
    return NULL;
}

int video_player_start(const char *file, int bg, int control, int scaling,
                       int is_url, int offset, int length) {
    (void)file;
    (void)bg;
    (void)control;
    (void)scaling;
    (void)is_url;
    (void)offset;
    (void)length;
    return 0;
}

int video_player_active(void) {
    return 0;
}

void video_player_input(const droid_input_event *e) {
    (void)e;
}

int video_player_swap(void *dpy, void *surf, unsigned (*swap)(void *, void *)) {
    (void)dpy;
    (void)surf;
    (void)swap;
    return 0;
}
