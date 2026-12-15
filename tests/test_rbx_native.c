// Host test for src/rbx_native.c: native first, the arm64 library when it fails, natively again later.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "rbx_native.h"

static int failures, forced;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)
unsigned long droid_frames_shown;
void droid_log(const char *fmt, ...) { (void)fmt; }
int droid_tool(const char *name) { return forced && !strcmp(name, "ForceArm64"); }
int game_split_fetch(const char *p, long long v, const char *s, const char *c, const char *dest, void (*show)(const char *)) {
    (void)p, (void)s, (void)c, (void)dest, (void)show;
    return v == 404 ? -1 : 0;
}
int apk_extract_from(const char *apk, const char *entry, const char *dest, int force) {
    (void)apk, (void)entry, (void)force;
    FILE *f = fopen(dest, "w");
    if (!f) return -1;
    const int r = ftruncate(fileno(f), 11 << 20);
    fclose(f);
    return r;
}

enum { GOOD, NO_FRAME, CRASH, EXIT_EARLY_CRASH };
// one start in a process of its own: 1 native, 0 arm64
static int start(long long version, int how) {
    fflush(NULL);
    const pid_t p = fork();
    if (p == 0) {
        const char *lib = rbx_native_begin(version);
        if (lib && how != NO_FRAME && how != EXIT_EARLY_CRASH) {
            droid_frames_shown = 1000;
            usleep(400000);
        }
        if (how == CRASH || how == EXIT_EARLY_CRASH) rbx_native_crashed();
        _exit(lib != NULL);
    }
    int st = 0;
    waitpid(p, &st, 0);
    return WEXITSTATUS(st);
}

int main(void) {
    CHECK(rbx_native_wanted("com.roblox.client", 22294) && rbx_native_wanted("com.roblox.client", 25104));
    CHECK(!rbx_native_wanted("com.example.game", 5) && !rbx_native_wanted("com.roblox.client", 0));
    forced = 1;
    CHECK(!rbx_native_wanted("com.roblox.client", 22294));
    forced = 0;
    CHECK(!rbx_native_ready(22294) && start(22294, GOOD) == 0);         // nothing here: arm64
    CHECK(rbx_native_get(404, NULL) == -1 && !rbx_native_ready(404));   // no such release
    CHECK(rbx_native_get(22294, NULL) == 0 && rbx_native_ready(22294));
    for (int i = 0; i < 4; i++) CHECK(start(22294, GOOD) == 1);
    for (int kind = NO_FRAME; kind <= EXIT_EARLY_CRASH; kind++) {
        CHECK(start(22294, kind) == 1 && start(22294, GOOD) == 1);      // one failure alone: still native
        CHECK(start(22294, GOOD) == 1);
        CHECK(start(22294, kind) == 1 && start(22294, kind) == 1);      // two in a row:
        for (int i = 0; i < 5; i++) CHECK(start(22294, GOOD) == 0);     // arm64
        CHECK(start(22294, kind) == 1);                                 // natively once more, fails again:
        for (int i = 0; i < 5; i++) CHECK(start(22294, GOOD) == 0);     // arm64 at once
        CHECK(start(22294, GOOD) == 1 && start(22294, GOOD) == 1);      // works again: stays native
    }
    start(22294, CRASH), start(22294, CRASH);
    CHECK(rbx_native_get(25104, NULL) == 0 && start(25104, GOOD) == 1); // a new version: from zero
    CHECK(!rbx_native_ready(22294) && access(NATIVE_DIR "/libroblox-22294.so", F_OK) != 0);
    if (failures) fprintf(stderr, "%d check(s) failed\n", failures);
    else printf("test_rbx_native: all checks passed\n");
    return failures != 0;
}
