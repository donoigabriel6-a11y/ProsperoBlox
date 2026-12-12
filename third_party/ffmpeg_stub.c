// ffmpeg_stub.c — stub implementations for mediandk.c and video_player.c
// when FFmpeg is disabled (SKIP_FFMPEG / HYDROID_NO_FFMPEG).
// The real files are not compiled in that case; these stubs keep the
// symbols that other source files reference (mediandk_resolve,
// mediandk_video_window, video_player_start, video_player_active,
// video_player_input, video_player_swap) available as no-ops.
#include "android_shim.h"

void *mediandk_resolve(const char *name) {
    (void)name;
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
