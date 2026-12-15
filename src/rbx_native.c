// Roblox's x86-64 library, got and kept by the app itself (rbx_native.h).
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "apk.h"
#include "game_update.h"
#include "rbx_native.h"

#ifndef NATIVE_DIR
#define NATIVE_DIR "/data/hydroid/native"
#endif
#define STATE NATIVE_DIR "/starts.txt"
#define CRASHED NATIVE_DIR "/crashed.txt"
#define MAX_FAILED 2       // native starts in a row that failed, then
#define ARM_STARTS 5       // this many with the arm64 library
#define EARLY_SECONDS 600  // a crash later than this is the experience's, not the library's
#define DRAWN_FRAMES 300ul // about 5 s of frames: it started

void droid_log(const char *fmt, ...);
int droid_tool(const char *name);
extern unsigned long droid_frames_shown; // vulkan_bridge.c

long long rbx_native_version;

static void lib_path(long long version, char *out, size_t n) {
    snprintf(out, n, NATIVE_DIR "/libroblox-%lld.so", version);
}
// "<version> <bytes>", written once the library is on the disk
static const char done_file[] = NATIVE_DIR "/ready.txt";

int rbx_native_wanted(const char *pkg, long long version) {
    return !strcmp(pkg, "com.roblox.client") && version > 0 && !droid_tool("ForceArm64");
}

int rbx_native_ready(long long version) {
    char path[200];
    struct stat st;
    long long v = 0, size = 0;
    FILE *f = fopen(done_file, "r");
    if (!f) return 0;
    const int n = fscanf(f, "%lld %lld", &v, &size);
    fclose(f);
    lib_path(version, path, sizeof(path));
    return n == 2 && v == version && size > (10 << 20) && stat(path, &st) == 0 && st.st_size == size;
}

int rbx_native_get(long long version, void (*show)(const char *)) {
    char lib[200], apk[200];
    struct stat st;
    mkdir("/data/hydroid", 0777);
    mkdir(NATIVE_DIR, 0777);
    lib_path(version, lib, sizeof(lib));
    snprintf(apk, sizeof(apk), NATIVE_DIR "/split-%lld.apk", version);
    unlink(done_file);
    if (game_split_fetch("com.roblox.client", version, "x86_64", NULL, apk, show) != 0) return -1;
    if (show) show("Preparing the PS5 version of Roblox...");
    int rc = apk_extract_from(apk, "lib/x86_64/libroblox.so", lib, 1);
    unlink(apk);
    if (rc == 0) { // on the disk before it is said to be whole (a power cut)
        const int fd = open(lib, O_RDONLY);
        if (fd < 0 || fsync(fd) != 0) rc = -20;
        if (fd >= 0) close(fd);
    }
    FILE *f = rc == 0 && stat(lib, &st) == 0 ? fopen(done_file, "w") : NULL;
    if (f) {
        fprintf(f, "%lld %lld\n", version, (long long)st.st_size);
        if (fclose(f) != 0) unlink(done_file);
    }
    const int ok = rbx_native_ready(version);
    DIR *d = ok ? opendir(NATIVE_DIR) : NULL; // another version's library: 118 MB not needed any more
    for (struct dirent *e; d && (e = readdir(d));) {
        char other[400];
        if (strncmp(e->d_name, "libroblox-", 10) || !strcmp(e->d_name, strrchr(lib, '/') + 1)) continue;
        snprintf(other, sizeof(other), NATIVE_DIR "/%s", e->d_name);
        unlink(other);
    }
    if (d) closedir(d);
    droid_log("native: library for %lld %s (extract %d, errno %d)", version, ok ? "ready" : "not ready", rc, ok ? 0 : errno);
    return ok ? 0 : -1;
}

// What the last native starts of this version did
typedef struct {
    long long version;
    int no_frames; // starts in a row that ended before the game drew
    int crashes;   // starts in a row that crashed early
    int arm_left;  // starts still to make with the arm64 library; -1: the last one was the last of them
} starts;
static starts state;

static void state_load(long long version) {
    memset(&state, 0, sizeof(state));
    FILE *f = fopen(STATE, "r");
    if (f) {
        if (fscanf(f, "%lld %d %d %d", &state.version, &state.no_frames, &state.crashes, &state.arm_left) != 4) state.version = 0;
        fclose(f);
    }
    if (state.version != version) { // another version: from zero
        memset(&state, 0, sizeof(state));
        state.version = version;
        unlink(CRASHED);
    }
}
static void state_save(void) {
    FILE *f = fopen(STATE, "w");
    if (!f) return;
    fprintf(f, "%lld %d %d %d\n", state.version, state.no_frames, state.crashes, state.arm_left);
    fclose(f);
}
static void *wait_drawn(void *arg) {
    (void)arg;
    while (__atomic_load_n(&droid_frames_shown, __ATOMIC_RELAXED) < DRAWN_FRAMES) usleep(100000);
    state.no_frames = 0;
    state_save();
    droid_log("native: started well");
    return NULL;
}

static struct timespec began;
static volatile int running;
void rbx_native_crashed(void) {
    struct timespec now;
    if (!running || clock_gettime(CLOCK_MONOTONIC, &now) != 0 || now.tv_sec - began.tv_sec > EARLY_SECONDS) return;
    running = 0;
    const int fd = open(CRASHED, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) close(fd);
}

const char *rbx_native_begin(long long version) {
    static char path[200];
    struct stat st;
    if (!version || !rbx_native_ready(version)) return NULL;
    state_load(version);
    if (state.arm_left < 0) state.arm_left = 0; // (no native start to judge)
    else if (state.arm_left == 0) {
        if (stat(CRASHED, &st) == 0) state.crashes++;
        else if (state.no_frames == 0) state.crashes = 0; // (the last one drew and did not crash)
        unlink(CRASHED);
        if (state.no_frames >= MAX_FAILED || state.crashes >= MAX_FAILED) {
            droid_log("native: failed (%d without a frame, %d crashed): the arm64 library for %d starts", state.no_frames, state.crashes, ARM_STARTS);
            state.arm_left = ARM_STARTS;
        }
    }
    if (state.arm_left > 0) {
        if (--state.arm_left == 0) { // the next start tries once more: one more failure is enough
            state.no_frames = state.no_frames >= MAX_FAILED ? MAX_FAILED - 1 : 0;
            state.crashes = state.crashes >= MAX_FAILED ? MAX_FAILED - 1 : 0;
            state.arm_left = -1;
        }
        state_save();
        droid_log("native: the arm64 library this time (%d more)", state.arm_left > 0 ? state.arm_left : 0);
        return NULL;
    }
    state.no_frames++;
    state_save();
    clock_gettime(CLOCK_MONOTONIC, &began);
    running = 1;
    pthread_t t;
    if (pthread_create(&t, NULL, wait_drawn, NULL) == 0) pthread_detach(t);
    lib_path(version, path, sizeof(path));
    return path;
}
