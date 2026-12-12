// ui_sound.c — the menus' sounds (ui_sound.h): a sound port of its own (48 kHz, 16-bit
// stereo, as android_shim.c's AAudio opens them) and a thread mixing up to 8 voices of the
// built-in sound (ui_sounds_data.h), plus the title's theme music (/app0/assets/theme.mp3,
// decoded with minimp3) in the same mix.

#include "ui_sound.h"

#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "android_shim.h"
#include "ui_sounds_data.h"

#define MINIMP3_IMPLEMENTATION
#define MINIMP3_NO_STDIO // the theme is read into memory: no mmap of /app0, no stdio in minimp3
#include "minimp3_ex.h"

int sceAudioOutInit(void);
int sceAudioOutOpen(int32_t user, int32_t type, int32_t index, uint32_t len, uint32_t freq, uint32_t param);
int sceAudioOutOutput(int32_t handle, const void *buf);
int sceAudioOutClose(int32_t handle);

#define GRAIN 256 // frames a block (~5 ms)
#define VOICES 8
static struct {
    const int16_t *pcm;
    int frames, at;
    float gain;
} voices[VOICES];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t thread;
static int port = -1;
static volatile int running;

// ---- the theme (ui_sound.h): decoded once, on a thread of its own, then looped under the
// menu sounds. 48 kHz stereo, interleaved, the mixer's own rate.
#define MUSIC_RATE 48000
#define MUSIC_GAIN 0.55f
static int16_t *music_pcm; // allocated by the decode thread, freed by the mixer when faded out
static int music_frames, music_at;
static float music_gain, music_target, music_step;
static int64_t music_deadline_ms; // the longest the theme plays if the first-frame hook never comes
static volatile int music_stop; // a fade-out was asked for (the game started, or the app closes)
static int music_thread_started;
static pthread_t music_thread;

static int64_t music_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int16_t *music_decode(const char *path, int *frames_out) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    const long file_size = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *file = file_size > 0 ? malloc((size_t)file_size) : NULL;
    if (!file || fread(file, 1, (size_t)file_size, f) != (size_t)file_size) {
        free(file);
        fclose(f);
        return NULL;
    }
    fclose(f);
    mp3dec_ex_t dec;
    if (mp3dec_ex_open_buf(&dec, file, (size_t)file_size, MP3D_SEEK_TO_SAMPLE) != 0) {
        free(file);
        return NULL;
    }
    const int ch = dec.info.channels >= 1 && dec.info.channels <= 2 ? dec.info.channels : 2;
    const int rate = dec.info.hz >= 8000 ? dec.info.hz : 44100;
    int16_t *raw = NULL;
    size_t got = 0, total = dec.samples; // interleaved samples at the file's own rate
    if (total) raw = malloc(total * sizeof(int16_t));
    if (!raw) {
        // no duration in the file (a stream, no VBR tag): decode into a grown buffer
        size_t cap = (size_t)rate * ch * 30; // 30 s to start
        raw = malloc(cap * sizeof(int16_t));
        while (raw) {
            if (got + (size_t)MINIMP3_MAX_SAMPLES_PER_FRAME > cap) {
                cap *= 2;
                int16_t *n = realloc(raw, cap * sizeof(int16_t));
                if (!n) { free(raw); raw = NULL; break; }
                raw = n;
            }
            size_t n = mp3dec_ex_read(&dec, raw + got, cap - got);
            if (!n) break;
            got += n;
        }
        total = got;
    } else {
        while (got < total) {
            size_t n = mp3dec_ex_read(&dec, raw + got, total - got);
            if (!n) break;
            got += n;
        }
    }
    if (got < (size_t)ch) {
        free(raw);
        free(file);
        mp3dec_ex_close(&dec);
        return NULL;
    }
    const int frames = (int)(got / (size_t)ch);
    const int out_frames = (int)((long long)frames * MUSIC_RATE / rate);
    int16_t *out = malloc((size_t)out_frames * 2 * sizeof(int16_t));
    if (!out) {
        free(raw);
        free(file);
        mp3dec_ex_close(&dec);
        return NULL;
    }
    for (int i = 0; i < out_frames; i++) {
        const double pos = (double)i * rate / MUSIC_RATE;
        int i0 = (int)pos;
        if (i0 >= frames) i0 = frames - 1;
        const int i1 = i0 + 1 < frames ? i0 + 1 : 0;
        const float f = (float)(pos - i0);
        for (int c = 0; c < 2; c++) {
            const int sc = ch == 1 ? 0 : c;
            const float s0 = raw[(size_t)i0 * ch + sc], s1 = raw[(size_t)i1 * ch + sc];
            out[(size_t)i * 2 + c] = (int16_t)lrintf(s0 + (s1 - s0) * f);
        }
    }
    free(raw);
    free(file);
    mp3dec_ex_close(&dec);
    *frames_out = out_frames;
    return out;
}

static void *music_thread_fn(void *arg) {
    char *path = arg;
    usleep(300000); // (the game's own startup first: it is the one that has to reach its first frame)
    int frames = 0;
    int16_t *pcm = music_decode(path, &frames);
    free(path);
    if (!pcm) {
        droid_log("theme: %s could not be decoded", APP0 "/assets/theme.mp3");
        return NULL;
    }
    pthread_mutex_lock(&lock);
    if (music_stop || !running) {
        free(pcm);
        pthread_mutex_unlock(&lock);
        return NULL;
    }
    music_pcm = pcm;
    music_frames = frames;
    music_at = 0;
    music_gain = 0;
    music_target = MUSIC_GAIN;
    music_step = MUSIC_GAIN / (1.5f * MUSIC_RATE / GRAIN); // a 1.5 s fade in
    music_deadline_ms = music_ms() + 120000; // (a game that never presents a Vulkan frame: it still ends)
    pthread_mutex_unlock(&lock);
    droid_log("theme: %d s of music (%d frames)", frames / MUSIC_RATE, frames);
    return NULL;
}

static void *mix_thread(void *arg) {
    (void)arg;
    int16_t out[GRAIN * 2];
    float acc[GRAIN * 2];
    while (running) {
        memset(acc, 0, sizeof(acc));
        pthread_mutex_lock(&lock);
        for (int v = 0; v < VOICES; v++) {
            if (!voices[v].pcm) continue;
            int n = voices[v].frames - voices[v].at;
            if (n > GRAIN) n = GRAIN;
            const int16_t *p = voices[v].pcm + voices[v].at;
            for (int i = 0; i < n; i++) {
                float s = p[i] * voices[v].gain;
                acc[2 * i] += s, acc[2 * i + 1] += s;
            }
            voices[v].at += n;
            if (voices[v].at >= voices[v].frames) voices[v].pcm = NULL;
        }
        if (music_pcm && music_frames > 0) {
            if (music_deadline_ms && music_ms() >= music_deadline_ms && music_target > 0) { // the safety fade
                music_deadline_ms = 0;
                music_target = 0;
                music_step = music_gain > 0 ? -music_gain / (3.0f * MUSIC_RATE / GRAIN) : 0;
            }
            const float g0 = music_gain;
            const float dg = music_gain + music_step > music_target && music_step > 0 ? music_target - music_gain
                             : music_gain + music_step < music_target && music_step < 0 ? music_target - music_gain
                                                                                         : music_step;
            const float per = dg / GRAIN;
            int pos = music_at;
            for (int i = 0; i < GRAIN; i++) {
                const float g = g0 + per * (i + 1);
                const float s = music_pcm[(size_t)pos * 2] * g;
                acc[2 * i] += s;
                acc[2 * i + 1] += music_pcm[(size_t)pos * 2 + 1] * g;
                if (++pos >= music_frames) pos = 0;
            }
            music_at = pos;
            music_gain += dg;
            if ((music_step > 0 && music_gain >= music_target) || (music_step < 0 && music_gain <= music_target)) {
                music_gain = music_target;
                music_step = 0;
            }
            if (music_target <= 0 && music_gain <= 0.0001f) { // faded out: its memory goes
                free(music_pcm);
                music_pcm = NULL;
                music_frames = music_at = 0;
                music_gain = 0;
            }
        }
        pthread_mutex_unlock(&lock);
        for (int i = 0; i < GRAIN * 2; i++) {
            float s = acc[i];
            out[i] = (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
        }
        sceAudioOutOutput(port, out); // blocks for one block: the clock
    }
    return NULL;
}

int ui_sound_open(void) {
    if (port >= 0) return 0;
    sceAudioOutInit(); // (again if the games' audio did already: harmless)
    port = sceAudioOutOpen(0xff, 0, 0, GRAIN, 48000, 1);
    if (port < 0) {
        droid_log("ui: no sound port (%#x)", port);
        return -1;
    }
    running = 1;
    if (pthread_create(&thread, NULL, mix_thread, NULL) != 0) {
        running = 0;
        sceAudioOutClose(port);
        port = -1;
        return -1;
    }
    // the title's theme, when it has one (/app0/assets/theme.mp3): decoded on its own thread so
    // the game's startup isn't held back (the mixer plays it when it is ready)
    music_stop = 0;
    music_thread_started = 0;
    if (access(APP0 "/assets/theme.mp3", R_OK) == 0) {
        char *path = strdup(APP0 "/assets/theme.mp3");
        if (!path || pthread_create(&music_thread, NULL, music_thread_fn, path) != 0) {
            free(path);
            droid_log("theme: no thread for " APP0 "/assets/theme.mp3");
        } else {
            music_thread_started = 1;
        }
    }
    return 0;
}

void ui_sound_close(void) {
    if (port < 0) return;
    music_stop = 1;
    running = 0;
    pthread_join(thread, NULL);
    if (music_thread_started) pthread_join(music_thread, NULL); // (its 30 s of music may still be decoding)
    sceAudioOutClose(port);
    port = -1;
    memset(voices, 0, sizeof(voices));
    pthread_mutex_lock(&lock);
    free(music_pcm);
    music_pcm = NULL;
    music_frames = music_at = 0;
    pthread_mutex_unlock(&lock);
}

// the game's first frame (vulkan_bridge.c): the theme gives way to it
void ui_sound_music_fade_out(float seconds) {
    if (port < 0) return;
    pthread_mutex_lock(&lock);
    music_stop = 1;
    music_target = 0;
    if (music_pcm && music_gain > 0) {
        const float blocks = seconds * MUSIC_RATE / GRAIN;
        music_step = blocks > 0 ? -music_gain / blocks : -music_gain;
    }
    pthread_mutex_unlock(&lock);
}

void ui_sound_play(int id, float gain) {
    if (port < 0 || id < 0 || id >= (int)(sizeof(ui_sounds) / sizeof(ui_sounds[0]))) return;
    pthread_mutex_lock(&lock);
    int v = 0, oldest = 0;
    for (; v < VOICES && voices[v].pcm; v++)
        if (voices[v].at > voices[oldest].at) oldest = v;
    if (v == VOICES) v = oldest; // all busy: the one furthest along makes room
    voices[v].pcm = ui_sounds[id].pcm;
    voices[v].frames = ui_sounds[id].frames;
    voices[v].at = 0;
    voices[v].gain = gain;
    pthread_mutex_unlock(&lock);
}
