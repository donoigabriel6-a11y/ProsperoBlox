// gameactivity_host.c — the Java side of a GameActivity game (Google's Android Game SDK), played
// by us: what the game's Activity and com.google.androidgamesdk.GameActivity do on a phone.
// GameActivity keeps its setup in the game's library: Java calls initializeNativeCode (it makes
// the activity and starts the game's own android_main thread) and then the lifecycle natives
// it registered (onStart, onResume, the surface, focus); the game draws on its thread.
// King's engine (Candy Crush Saga) first makes its own native side: PlatformProxy
// .createNativeInstance(activity), then NativeApplication.create(that, options, version, assets),
// as CandyCrushSagaActivity / EngineActivity.onCreate do before GameActivity.onCreate.
// Games in GAMEACTIVITY_GAMES only (a new engine path).
#include <math.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "FalsoJNI.h"
#include "android_shim.h"
#include "arm_cpu.h"
#include "game_settings.h"
#include "gameactivity_host.h"
#include "dpad_grid.h"
#include "keymap.h"
#include "java_layer.h"
#include "jni_impl.h"
#include "native_activity.h"
#include "ps5_input.h"

#define GAMEACTIVITY_GAMES "com.king.candycrushsaga"
#define GA "Java_com_google_androidgamesdk_GameActivity_"

int sceKernelUsleep(uint32_t us);
extern char game_dir[];

static so_module *game;
static void *env;

#define RBX "Java_com_roblox_client_startup_MainGameActivity_"
#include "apk.h"
#include "https.h"
int gameactivity_detect(so_module *mod) {
    if (!so_sym(mod, GA "initializeNativeCode")) return 0;
    return droid_game_in(GAMEACTIVITY_GAMES) || so_sym(mod, RBX "nativeSetAssetPath") != NULL; // (Roblox: by its own native)
}

// Roblox: the APK's assets/ unpacked into a folder (its Activity does: uk.c, getDir("assets")), once
static char rbx_assets[400];
// what the app gives the library as its asset path: getDir("assets")/content (uk.c: path.resolve("content").toRealPath()).
// The library takes its parent as the folder of the whole unpacked assets/ (it looks for <parent>/android)
static char rbx_content[420];
static int rbx_files, rbx_failed;
const char *gameactivity_rbx_assets(void) { return rbx_content; } // java_layer.c: PlatformParams.assetFolderPath
// ---- ETC1 KTX -> BC1 KTX (the sky) -----------------------------------------------------------------------------
static void rbx_etc1_block(const uint8_t *b, uint8_t px[16][3]) {
    static const int mod[8][4] = { { 2, 8, -2, -8 }, { 5, 17, -5, -17 }, { 9, 29, -9, -29 }, { 13, 42, -13, -42 },
                                   { 18, 60, -18, -60 }, { 24, 80, -24, -80 }, { 33, 106, -33, -106 }, { 47, 183, -47, -183 } };
    const int flip = b[3] & 1, diff = (b[3] >> 1) & 1, t1 = (b[3] >> 5) & 7, t2 = (b[3] >> 2) & 7;
    int c1[3], c2[3];
    if (diff) {
        for (int k = 0; k < 3; k++) {
            int base = b[k] >> 3, d = b[k] & 7;
            if (d > 3) d -= 8;
            int other = base + d;
            if (other < 0) other = 0;
            if (other > 31) other = 31;
            c1[k] = (base << 3) | (base >> 2);
            c2[k] = (other << 3) | (other >> 2);
        }
    } else {
        for (int k = 0; k < 3; k++) {
            c1[k] = (b[k] >> 4) * 17;
            c2[k] = (b[k] & 15) * 17;
        }
    }
    const unsigned msb = (unsigned)(b[4] << 8 | b[5]), lsb = (unsigned)(b[6] << 8 | b[7]);
    for (int x = 0; x < 4; x++)
        for (int y = 0; y < 4; y++) {
            const int i = x * 4 + y, idx = (int)((((msb >> i) & 1) << 1) | ((lsb >> i) & 1));
            const int sub = flip ? (y >= 2) : (x >= 2);
            const int *c = sub ? c2 : c1;
            const int m = mod[sub ? t2 : t1][idx];
            for (int k = 0; k < 3; k++) {
                int v = c[k] + m;
                px[y * 4 + x][k] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
            }
        }
}
static uint16_t rbx_rgb565(const int c[3]) { return (uint16_t)(((c[0] >> 3) << 11) | ((c[1] >> 2) << 5) | (c[2] >> 3)); }
static void rbx_bc1_block(const uint8_t px[16][3], uint8_t *out) {
    int mn[3] = { 255, 255, 255 }, mx[3] = { 0, 0, 0 };
    for (int p = 0; p < 16; p++)
        for (int k = 0; k < 3; k++) {
            if (px[p][k] < mn[k]) mn[k] = px[p][k];
            if (px[p][k] > mx[k]) mx[k] = px[p][k];
        }
    for (int k = 0; k < 3; k++) {
        const int in = (mx[k] - mn[k]) >> 4;
        mn[k] += in;
        mx[k] -= in;
    }
    uint16_t c0 = rbx_rgb565(mx), c1 = rbx_rgb565(mn);
    if (c0 < c1) { uint16_t t = c0; c0 = c1; c1 = t; }
    if (c0 == c1) { if (c0 < 0xFFFF) c0++; else c1--; }
    int pal[4][3];
    const int e0[3] = { ((c0 >> 11) << 3) | (c0 >> 13), (((c0 >> 5) & 63) << 2) | ((c0 >> 9) & 3), ((c0 & 31) << 3) | ((c0 >> 2) & 7) };
    const int e1[3] = { ((c1 >> 11) << 3) | (c1 >> 13), (((c1 >> 5) & 63) << 2) | ((c1 >> 9) & 3), ((c1 & 31) << 3) | ((c1 >> 2) & 7) };
    for (int k = 0; k < 3; k++) {
        pal[0][k] = e0[k];
        pal[1][k] = e1[k];
        pal[2][k] = (2 * e0[k] + e1[k]) / 3;
        pal[3][k] = (e0[k] + 2 * e1[k]) / 3;
    }
    out[0] = (uint8_t)(c0 & 255), out[1] = (uint8_t)(c0 >> 8), out[2] = (uint8_t)(c1 & 255), out[3] = (uint8_t)(c1 >> 8);
    for (int y = 0; y < 4; y++) {
        uint8_t row = 0;
        for (int x = 0; x < 4; x++) {
            int best = 0, bd = 1 << 30;
            for (int q = 0; q < 4; q++) {
                int d = 0;
                for (int k = 0; k < 3; k++) d += (px[y * 4 + x][k] - pal[q][k]) * (px[y * 4 + x][k] - pal[q][k]);
                if (d < bd) bd = d, best = q;
            }
            row |= (uint8_t)(best << (2 * x));
        }
        out[4 + y] = row;
    }
}
static void rbx_ktx_etc1_to_bc1(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = n > 80 && n < (64L << 20) ? malloc((size_t)n) : NULL;
    if (!d || fread(d, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(d); return; }
    fclose(f);
    static const uint8_t magic[8] = { 0xAB, 'K', 'T', 'X', ' ', '1', '1', 0xBB };
    uint32_t hdr[16];
    memcpy(hdr, d + 12, sizeof(hdr[0]) * 13);
    // hdr[0] endianness, [1] glType, [2] glTypeSize, [3] glFormat, [4] glInternalFormat, [5] glBaseInternalFormat, [6] w, [7] h,
    // [8] depth, [9] array elements, [10] faces, [11] mip levels, [12] bytes of key/value data
    if (memcmp(d, magic, 8) != 0 || hdr[0] != 0x04030201u || hdr[4] != 0x8D64u || hdr[3] != 0) { free(d); return; }
    long at = 64 + (long)hdr[12];
    const uint32_t faces = hdr[10] ? hdr[10] : 1;
    uint32_t levels = hdr[11] ? hdr[11] : 1;
    long blocks_done = 0;
    for (uint32_t m = 0; m < levels; m++) {
        if (at + 4 > n) break;
        uint32_t size;
        memcpy(&size, d + at, 4);
        at += 4;
        for (uint32_t fc = 0; fc < faces; fc++) {
            if (at + (long)size > n) { levels = 0; break; }
            for (uint32_t o = 0; o + 8 <= size; o += 8) {
                uint8_t px[16][3];
                rbx_etc1_block(d + at + o, px);
                rbx_bc1_block((const uint8_t(*)[3])px, d + at + o);
                blocks_done++;
            }
            at += (long)((size + 3) & ~3u);
        }
    }
    const uint32_t bc1 = 0x83F0u;
    memcpy(d + 28, &bc1, 4); // glInternalFormat
    f = fopen(path, "wb");
    if (f) {
        fwrite(d, 1, (size_t)n, f);
        fclose(f);
        static int told;
        if (told++ < 3) droid_log("roblox: %s: ETC1 -> BC1 (%ld blocks): the console's GPU has no ETC1", strrchr(path, '/') ? strrchr(path, '/') + 1 : path, blocks_done);
    }
    free(d);
}
static void rbx_unpack_one(const char *name, void *ctx) {
    (void)ctx;
    const size_t n = strlen(name);
    if (n < 8 || name[n - 1] == '/') return; // (a folder's own entry)
    char dest[900];
    snprintf(dest, sizeof(dest), "%s/%s", rbx_assets, name + 7); // after "assets/"
    for (char *p = dest + strlen(rbx_assets) + 1; *p; p++)
        if (*p == '/') { *p = 0; mkdir(dest, 0777); *p = '/'; }
    if (apk_extract_stream(name, dest) == 0) {
        rbx_files++;
        const size_t dl = strlen(dest);
        extern int droid_tool(const char *name); // game_settings.c
        if (dl > 4 && (!strcmp(dest + dl - 4, ".tex") || !strcmp(dest + dl - 4, ".ktx")) && strstr(dest, "/android/textures/") &&
            !droid_tool("NoSkyBc1"))
            rbx_ktx_etc1_to_bc1(dest);
    } else {
        rbx_failed++;
    }
}

// an exported native (Java_...), callable from here
static void *exported(const char *name) {
    void *p = so_sym(game, name);
    if (!p) droid_log("gameactivity: %s not exported", name);
    return p && game->arm64 ? arm_callback((uint64_t)p) : p;
}
// a native the library registered (RegisterNatives), by its method name
static void *registered(const char *name) {
    void *p = jni_find_native(name);
    if (!p) droid_log("gameactivity: native %s was not registered", name);
    return p;
}

// the ARM address behind a registered native (our trampoline: mov r10, <guest>; mov r11, ...)
static uint64_t guest_of(void *tramp) {
    const uint8_t *p = tramp;
    if (p && p[0] == 0x49 && p[1] == 0xBA) {
        uint64_t g;
        memcpy(&g, p + 2, 8);
        return g;
    }
    return (uint64_t)(uintptr_t)tramp;
}

// ---- touches: the touchpad / the PC's mouse as the touchscreen (as unity_host.c) ----------------
#define SLOTS (4 + KEYMAP_FINGERS) // 0-3 the touchpad / the cursor, then the keymap's (keymap.c)
#define SCREEN_W ((float)droid_game_w) // the game's screen: 1920x1080, a phone's 1080x1920 in the phone view
#define SCREEN_H ((float)droid_game_h)
static struct { int down; float x, y; } slot[SLOTS];
static int64_t touch_down_ms;
static uint64_t touch_fn; // onTouchEventNative's ARM address
// Roblox: NativeInputInterface natives (guest addresses; 0 until rbx_boot found them)
static uint64_t rbx_in_touch_fn, rbx_in_mmove_fn, rbx_in_mbtn_fn, rbx_in_wheel_fn, rbx_in_key_fn;
static uint64_t ga_key_down_fn, ga_key_up_fn; // GameActivity's onKeyDownNative / onKeyUpNative (guest addresses)
static void *rbx_in_cls, *rbx_in_key_cls;
static float rbx_mx = -1, rbx_my = -1;
static void rbx_call(uint64_t fn, const uint64_t *x, int nx, const float *f, int nf) {
    int ok = 0;
    arm_call_full(fn, x, nx, f, nf, NULL, 0, &ok);
}
// nativePassInput(int pointerId, float x, float y, int state (0 began, 1 moved, 2 ended), int viewW, int viewH):
// uk/f.onTouch's call, with the screen's density 1 (x, y, w, h all in pixels)
static void rbx_pass_touch(int id, float x, float y, int state) {
    if (!rbx_in_touch_fn) return;
    const uint64_t xr[6] = { (uint64_t)(uintptr_t)env, (uint64_t)(uintptr_t)rbx_in_cls, (uint64_t)id, (uint64_t)state,
                             (uint64_t)(int)((float)droid_game_w), (uint64_t)(int)((float)droid_game_h) };
    const float fr[2] = { x, y };
    rbx_call(rbx_in_touch_fn, xr, 6, fr, 2);
    static int told;
    if (told++ < 12) droid_log("roblox: nativePassInput(%d, %.0f, %.0f, state %d)", id, x, y, state);
}
// nativePassMouseMove(float x, float y, float dx, float dy): the cursor as a mouse (it keeps Roblox drawing frames)
static void rbx_mouse_move(float x, float y, float dx, float dy) {
    if (!rbx_in_mmove_fn) return;
    const uint64_t xr[2] = { (uint64_t)(uintptr_t)env, (uint64_t)(uintptr_t)rbx_in_cls };
    const float fr[4] = { x, y, dx, dy };
    rbx_call(rbx_in_mmove_fn, xr, 2, fr, 4);
    static int told;
    if (told++ < 6) droid_log("roblox: nativePassMouseMove(%.0f, %.0f, %.0f, %.0f)", x, y, dx, dy);
}
static int rbx_gp_mode; // 1: the pad is a gamepad for Roblox, 0: the cursor / touchpad as touchscreen
static volatile int rbx_lua_returned; // Roblox logged onLuaAppDidReturn(): its input was reset (android_shim.c)
void rbx_lua_app_returned(void) { __atomic_store_n(&rbx_lua_returned, 1, __ATOMIC_RELEASE); }
static void rbx_gp_tick(void);
static void rbx_gp_button(int key, int down);
static void rbx_gp_axis(int idx, int axis, float x, float y, float z);
static void rbx_gp_motion(const droid_input_event *e);
static void rbx_gp_switch(int to_gamepad);
static void rbx_cursor_release(void);
static void rbx_kb_pad(unsigned usage, int down);
static void rbx_kb_pad_release(void);
static void rbx_kb_game(unsigned usage, int down);
static void rbx_kb_game_release(void);
static void rbx_gp_home_returned(void); // (below: connect the pad again once the Lua app's input is made)
static void rbx_gp_game_started(void);
static void rbx_gp_reconnect(int force);
static void rbx_home_returned(void); // (below: restart the returned app's frame limiter if it stalls)
// The engine's stage (its own log lines): 1 = the Lua app (Home), 2 = a game. Every key is also
// the engine's keyboard (GameActivity's key events); Roblox's Android client has no key bindings
// for moving or for Home's selection, so on top of that the keys drive the pad there
// (rbx_kb_pad / rbx_kb_game), which is the app's only other control.
static volatile int rbx_stage;
static int rbx_home_phase; // 1: the post-game checks are armed, 2: paused, the resume is due
void rbx_stage_changed(int stage) {
    if (stage == rbx_stage) return;
    const int was = rbx_stage;
    rbx_stage = stage;
    if (stage == 2) rbx_kb_pad_release();  // a game: its own keys, not the Home's pad presses
    if (stage == 2) rbx_home_phase = 0;    // (a game started: the returned Home's check is off)
    if (stage == 2) rbx_gp_game_started();
    rbx_cursor_release();                  // (a finger held on the old screen lets go)
    if (was == 2) rbx_kb_game_release();   // Home: the keys of the game let the stick go first
    if (stage == 1 && was == 2) {          // left a game: its input was reset
        // (the engine's new InputManager has no pad: rbx_gp_home_returned marks ours gone and
        // the main loop connects it again after the reset - not inside it, which was followed
        // by the returned app drawing a frame a second)
        rbx_gp_home_returned();
        rbx_home_returned();
    }
    droid_log("roblox: the app's stage is now %s", stage == 2 ? "a game" : stage == 1 ? "the Lua app (Home)" : "unknown");
}
// A text box has the engine's keyboard open: every key is the text box's (never a pad press).
static volatile int rbx_text_focus;
static volatile int rbx_text_edit; // the host's physical-keyboard editor below owns the box
static volatile int rbx_text_keys_go; // a box just opened: the main loop lets the pad's keys go
static int rbx_text_key(int keycode, int repeat); // (below: the physical keyboard in a text box)
static uint8_t rbx_key_text[256]; // this key's down went to the text box, not the engine
static void *ga_activity;
static int64_t ga_handle;
// GameActivity's lifecycle entry points, kept for the stalled-Home restart (rbx_home_tick below).
static void (*ga_pause_fn)(void *, void *, int64_t);
static void (*ga_resume_fn)(void *, void *, int64_t);
static void (*ga_focus_fn)(void *, void *, int64_t, int32_t);
static void (*ga_surface_changed_fn)(void *, void *, int64_t, void *, int32_t, int32_t, int32_t);
static void (*ga_redraw_fn)(void *, void *, int64_t, void *);
static void *ga_surface; // the Surface GameActivity was given
static int32_t ga_surface_w = 1920, ga_surface_h = 1080, ga_surface_format = 1;
static int64_t now_ms_i(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static void touch(int s, int down, float x, float y) {
    const int was = slot[s].down;
    if (!was && !down) return;
    if (was && down && slot[s].x == x && slot[s].y == y) return;
    const int64_t t = now_ms_i();
    int others = 0;
    for (int i = 0; i < SLOTS; i++) others += i != s && slot[i].down;
    if (!was && !others) touch_down_ms = t;
    slot[s].x = x;
    slot[s].y = y;
    slot[s].down = 1; // an UP event still lists the finger
    int ids[SLOTS], index = 0, n = 0;
    float xs[SLOTS], ys[SLOTS];
    for (int i = 0; i < SLOTS; i++) {
        if (!slot[i].down) continue;
        if (i == s) index = n;
        ids[n] = i;
        xs[n] = slot[i].x;
        ys[n] = slot[i].y;
        n++;
    }
    int action;
    if (!was) action = others ? 5 | (index << 8) : 0;       // POINTER_DOWN / DOWN
    else if (!down) action = others ? 6 | (index << 8) : 1; // POINTER_UP / UP
    else action = 2;                                         // MOVE
    slot[s].down = down;
    if (!touch_fn) return;
    jobject ev = java_motion_event(action, 0x1002, 1, n, ids, xs, ys, NULL, t * 1000000, touch_down_ms * 1000000);
    // onTouchEventNative(env, this, handle, event, pointerCount, historySize, deviceId, source | action,
    // eventTime, downTime, flags, metaState, actionButton, buttonState, classification, edgeFlags | xPrecision, yPrecision)
    const uint64_t x8[8] = { (uint64_t)(uintptr_t)env, (uint64_t)(uintptr_t)ga_activity, (uint64_t)ga_handle,
                             (uint64_t)(uintptr_t)ev, (uint64_t)n, 0, 1, 0x1002 };
    const uint64_t stk[9] = { (uint64_t)action, (uint64_t)t, (uint64_t)touch_down_ms, 0, 0, 0, 0, 0, 0 };
    const float prec[2] = { 1.0f, 1.0f };
    int ok = 0;
    arm_call_full(touch_fn, x8, 8, prec, 2, stk, 9, &ok);
    rbx_pass_touch(s, x, y, !was ? 0 : (!down ? 2 : 1));
    static int told;
    if (told++ < 6) droid_log("gameactivity: touch %d at %.0f,%.0f (action %#x, %d finger(s))", s, x, y, action, n);
}
// ---- the cursor (as unity_host.c's): a stick glides it, R2 touches there (held: drags); drawn
// by gles_bridge.c from these while it's in use. The touchpad's fingers: slots 0-2, the cursor 3
// the cursor's touch: finger 0, as a phone's first finger (on slot 3 the game saw a pointer id 3
// with no 0-2: the console closed at its Play button; the PC's mouse, finger 0, played)
#define CURSOR_SLOT 0
extern float droid_cursor_x, droid_cursor_y; // unity_host.c
extern volatile int droid_cursor_shown;
static float cursor_sx, cursor_sy;
static int cursor_pressing;
static int64_t cursor_last_ms, cursor_used_ms;
// ---- the D-pad: the cursor one tile that way (a candy), gliding onto its centre; with a finger
// down (Cross held), a swipe of one tile (a swap). The tiles are found in the picture
// (dpad_grid.c); none found: a step of DPAD_STEP. Held: again every DPAD_REPEAT.
#define DPAD_STEP 80.0f
#define DPAD_GLIDE_MS 90
#define DPAD_REPEAT_MS 170
static int dpad_dir_x, dpad_dir_y;     // the direction held
static int64_t dpad_next_ms;           // its next step (held)
static int dpad_pending;               // a step waiting for the board's answer
static int64_t dpad_asked_ms;
static float glide_from_x, glide_from_y, glide_to_x, glide_to_y;
static int64_t glide_start_ms = -1;
// the board finder's answer in the game's points (it reads the TV's picture: in the phone view the
// game is smaller there, and in the middle)
static int grid_get(dpad_grid *g) {
    if (!dpad_grid_get(g)) return 0;
    if (phone_view()) {
        const float k = (float)droid_game_h / 1080; // TV pixels -> the game's
        view_from_tv(g->cx, g->cy, &g->cx, &g->cy);
        view_from_tv(g->x0, g->y0, &g->x0, &g->y0);
        view_from_tv(g->x1, g->y1, &g->x1, &g->y1);
        g->pitch_x *= k, g->pitch_y *= k;
    }
    return 1;
}
static void grid_request(float gx, float gy) { // around a point of the game's
    float tx, ty;
    view_to_tv(gx, gy, &tx, &ty);
    dpad_grid_request(tx, ty);
}
static void dpad_step(int dx, int dy) {
    dpad_grid g;
    float step_x = DPAD_STEP, step_y = DPAD_STEP, x = droid_cursor_x, y = droid_cursor_y;
    if (grid_get(&g) && g.ok) { // from the nearest tile's centre, one tile over
        step_x = g.pitch_x, step_y = g.pitch_y;
        x = g.cx + roundf((x - g.cx) / g.pitch_x) * g.pitch_x;
        y = g.cy + roundf((y - g.cy) / g.pitch_y) * g.pitch_y;
    }
    glide_from_x = droid_cursor_x, glide_from_y = droid_cursor_y;
    glide_to_x = x + dx * step_x, glide_to_y = y + dy * step_y;
    if (glide_to_x < 0) glide_to_x = 0;
    if (glide_to_y < 0) glide_to_y = 0;
    if (glide_to_x > SCREEN_W - 1) glide_to_x = SCREEN_W - 1;
    if (glide_to_y > SCREEN_H - 1) glide_to_y = SCREEN_H - 1;
    glide_start_ms = now_ms_i();
    static int told;
    if (told++ < 20) droid_log("dpad: the cursor %.0f,%.0f -> %.0f,%.0f (a step %.0f x %.0f)", glide_from_x, glide_from_y,
                               glide_to_x, glide_to_y, step_x, step_y);
}
static void dpad_press(int dx, int dy) {
    dpad_dir_x = dx, dpad_dir_y = dy;
    dpad_next_ms = now_ms_i() + 350;
    dpad_grid g;
    const int fresh = grid_get(&g) && g.ok && now_ms_i() / 1000.0 - g.at < 1.5 && droid_cursor_x > g.x0 + 60 &&
                      droid_cursor_x < g.x1 - 60 && droid_cursor_y > g.y0 + 60 && droid_cursor_y < g.y1 - 60;
    if (fresh) {
        dpad_step(dx, dy);
    } else { // the board first: at the next frame (or a plain step if none comes)
        grid_request(droid_cursor_x, droid_cursor_y);
        dpad_pending = 1;
        dpad_asked_ms = now_ms_i();
    }
    cursor_used_ms = now_ms_i();
}
static void dpad_tick(int64_t t) {
    if (dpad_pending) {
        dpad_grid g;
        if ((grid_get(&g) && g.at * 1000 >= dpad_asked_ms - 1) || t - dpad_asked_ms > 120) {
            dpad_pending = 0;
            dpad_step(dpad_dir_x, dpad_dir_y);
        }
    }
    if ((dpad_dir_x || dpad_dir_y) && !dpad_pending && t >= dpad_next_ms) { // held: again
        dpad_next_ms = t + DPAD_REPEAT_MS;
        grid_request(droid_cursor_x + dpad_dir_x * 100, droid_cursor_y + dpad_dir_y * 100);
        dpad_step(dpad_dir_x, dpad_dir_y);
    }
    if (glide_start_ms >= 0) {
        float k = (float)(t - glide_start_ms) / DPAD_GLIDE_MS;
        if (k >= 1) k = 1, glide_start_ms = -1;
        k = k * k * (3 - 2 * k);
        droid_cursor_x = glide_from_x + (glide_to_x - glide_from_x) * k;
        droid_cursor_y = glide_from_y + (glide_to_y - glide_from_y) * k;
        cursor_used_ms = t;
        if (cursor_pressing) touch(CURSOR_SLOT, 1, droid_cursor_x, droid_cursor_y); // a swipe
    }
}

static void ga_km_finger(int id, int down, float x, float y);
static void rbx_remote_tick(void); // (below: RemoteInput)
static void cursor_tick(void) {
    if (rbx_in_touch_fn) rbx_remote_tick();
    if (rbx_in_touch_fn) rbx_gp_tick();
    if (!settings.cursor || rbx_gp_mode) {
        droid_cursor_shown = 0;
        return;
    }
    const int64_t t = now_ms_i();
    double dt = cursor_last_ms ? (t - cursor_last_ms) / 1000.0 : 0;
    if (dt > 0.05) dt = 0.05;
    cursor_last_ms = t;
    double m = sqrt(cursor_sx * cursor_sx + cursor_sy * cursor_sy);
    if (m > 1) m = 1;
    if (m > 0.14) {
        const double speed = 1700.0 * pow((m - 0.14) / 0.86, 2.2) * dt; // px/s at full tilt, a curve
        droid_cursor_x += (float)(cursor_sx / m * speed);
        droid_cursor_y += (float)(cursor_sy / m * speed);
        if (droid_cursor_x < 0) droid_cursor_x = 0;
        if (droid_cursor_y < 0) droid_cursor_y = 0;
        if (droid_cursor_x > SCREEN_W - 1) droid_cursor_x = SCREEN_W - 1;
        if (droid_cursor_y > SCREEN_H - 1) droid_cursor_y = SCREEN_H - 1;
        cursor_used_ms = t;
        if (cursor_pressing) touch(CURSOR_SLOT, 1, droid_cursor_x, droid_cursor_y);
    }
    dpad_tick(t);
    keymap_tick(ga_km_finger);
    if (cursor_pressing) cursor_used_ms = t;
    if (rbx_in_mmove_fn) {
        if (cursor_pressing || rbx_mx < 0) {
            rbx_mx = droid_cursor_x, rbx_my = droid_cursor_y;
        } else if (droid_cursor_x != rbx_mx || droid_cursor_y != rbx_my) {
            rbx_mouse_move(droid_cursor_x, droid_cursor_y, droid_cursor_x - rbx_mx, droid_cursor_y - rbx_my);
            rbx_mx = droid_cursor_x, rbx_my = droid_cursor_y;
        }
    }
    droid_cursor_shown = cursor_used_ms && t - cursor_used_ms < 3000;
}
static int ga_r2, ga_click, ga_cross; // what holds the cursor's finger: R2, the touchpad's click, Cross
static void ga_cursor_hold(void) {
    const int down = ga_r2 || ga_click || ga_cross;
    if (settings.cursor && down != cursor_pressing) {
        cursor_pressing = down;
        cursor_used_ms = now_ms_i();
        touch(CURSOR_SLOT, down, droid_cursor_x, droid_cursor_y);
    }
}
static void ga_km_finger(int id, int down, float x, float y) { touch(4 + id, down, x, y); } // the keymap's
// The cursor's finger lets go: the pad's buttons are another screen's now, and a finger left
// pressed (launching a game with Cross, or the pad's click) dragged the returned Home - every
// move a touch, the feed loaded thumbnails for each one. Called when the stage changes.
static void rbx_cursor_release(void) {
    ga_r2 = ga_click = ga_cross = 0;
    if (cursor_pressing) {
        cursor_pressing = 0;
        touch(CURSOR_SLOT, 0, droid_cursor_x, droid_cursor_y);
    }
}

// ---- the console's own keyboard and mouse (ps5_input.c): Roblox's NativeInputInterface /
// NativeGLInterface take them as Android's do - a key's HID usage becomes a KeyEvent
// keycode, a mouse's counts become its x, y and deltas. The pad keeps its own path.
static int rbx_android_key(unsigned u) {
    if (u >= 0x04 && u <= 0x1d) return 29 + (int)(u - 0x04); // A..Z: KEYCODE_A (29)
    if (u >= 0x1e && u <= 0x26) return 8 + (int)(u - 0x1e);  // 1..9: KEYCODE_1 (8)
    if (u >= 0x3a && u <= 0x45) return 131 + (int)(u - 0x3a); // F1..F12
    if (u >= 0x59 && u <= 0x61) return 145 + (int)(u - 0x59); // keypad 1..9
    if (u >= 0x68 && u <= 0x73) return 183 + (int)(u - 0x68); // F13..F24
    if (u >= 0xe0 && u <= 0xe7) { // the modifiers: left/right ctrl, shift, alt, meta
        static const int mods[8] = { 113, 59, 57, 117, 114, 60, 58, 118 };
        return mods[u - 0xe0];
    }
    switch (u) {
    case 0x27: return 7;   // 0
    case 0x28: return 66;  // Enter
    case 0x29: return 111; // Escape
    case 0x2a: return 67;  // Backspace
    case 0x2b: return 61;  // Tab
    case 0x2c: return 62;  // Space
    case 0x2d: return 69;  // -
    case 0x2e: return 70;  // =
    case 0x2f: return 71;  // [
    case 0x30: return 72;  // ]
    case 0x31: return 73;  // backslash
    case 0x32: return 18;  // # (UK keyboards)
    case 0x33: return 74;  // ;
    case 0x34: return 75;  // '
    case 0x35: return 68;  // `
    case 0x36: return 55;  // ,
    case 0x37: return 56;  // .
    case 0x38: return 76;  // /
    case 0x39: return 115; // Caps Lock
    case 0x46: return 120; // Print Screen
    case 0x47: return 116; // Scroll Lock
    case 0x48: return 121; // Pause
    case 0x49: return 124; // Insert
    case 0x4a: return 122; // Home
    case 0x4b: return 92;  // Page Up
    case 0x4c: return 112; // Delete
    case 0x4d: return 123; // End
    case 0x4e: return 93;  // Page Down
    case 0x4f: return 22;  // Right
    case 0x50: return 21;  // Left
    case 0x51: return 20;  // Down
    case 0x52: return 19;  // Up
    case 0x53: return 143; // Num Lock
    case 0x54: return 154; // keypad /
    case 0x55: return 155; // keypad *
    case 0x56: return 156; // keypad -
    case 0x57: return 157; // keypad +
    case 0x58: return 160; // keypad Enter
    case 0x62: return 144; // keypad 0
    case 0x63: return 158; // keypad .
    case 0x64: return 73;  // the other backslash
    case 0x65: return 82;  // Menu
    case 0x66: return 26;  // Power
    case 0x67: return 161; // keypad =
    case 0x74: return 0;   // Execute: no Android key
    case 0x76: return 82;  // Menu
    case 0x7f: return 164; // Mute
    case 0x80: return 24;  // Volume Up
    case 0x81: return 25;  // Volume Down
    case 0x82: return 115; // Caps Lock (locking)
    case 0x83: return 143; // Num Lock (locking)
    case 0x84: return 116; // Scroll Lock (locking)
    case 0x85: return 159; // keypad ,
    default: return 0;
    }
}

// A key goes the way Android's Activity gets it: GameActivity's own onKeyDownNative /
// onKeyUpNative, with a KeyEvent as its Java class sees one (source KEYBOARD, the keyboard's
// InputDevice, the meta state and getUnicodeChar). That is the path Roblox's GamepadService and
// text boxes listen on; nativePassKeyEvent (below) is only the stand-in if it is not there.
static uint64_t rbx_key_down_ns[256]; // each key's first down, for KeyEvent.getDownTime
static int rbx_shift, rbx_ctrl, rbx_alt, rbx_meta, rbx_caps;
static int rbx_key_meta(void) {
    return (rbx_shift ? 0x01 : 0) | (rbx_alt ? 0x02 : 0) | (rbx_ctrl ? 0x1000 : 0) |
           (rbx_meta ? 0x10000 : 0) | (rbx_caps ? 0x100000 : 0);
}
static int rbx_ga_key(int down, int keycode, int repeat, int meta) {
    const uint64_t fn = down ? ga_key_down_fn : ga_key_up_fn;
    if (!fn) return -1;
    const int64_t t = now_ms_i();
    if (down && !repeat) rbx_key_down_ns[keycode & 0xff] = (uint64_t)t * 1000000;
    const uint64_t down_ns = rbx_key_down_ns[keycode & 0xff];
    jobject ev = java_key_event_meta(down ? 0 : 1, keycode, 0x101, 3, repeat, meta, (int64_t)t * 1000000,
                                     (int64_t)down_ns);
    const uint64_t xr[4] = { (uint64_t)(uintptr_t)env, (uint64_t)(uintptr_t)ga_activity, (uint64_t)ga_handle,
                             (uint64_t)(uintptr_t)ev };
    int ok = 0;
    const uint64_t r = arm_call_full(fn, xr, 4, NULL, 0, NULL, 0, &ok);
    java_free_event(ev);
    if (!down) rbx_key_down_ns[keycode & 0xff] = 0;
    static int told;
    if (told++ < 16)
        droid_log("roblox: GameActivity %s keycode %d%s -> %s", down ? "key down" : "key up", keycode,
                  repeat ? " (repeat)" : "", ok ? ((r & 1) ? "handled" : "not handled") : "no answer");
    return ok ? (int)(r & 1) : 0;
}
// nativePassKeyEvent(boolean down, int scanCode, int keyCode, boolean repeat): native, on
// NativeGLInterface. Kept for a build whose GameActivity natives are not registered.
static void rbx_native_key(int down, int keycode, int repeat) {
    if (!rbx_in_key_fn) return;
    const uint64_t xr[6] = { (uint64_t)(uintptr_t)env, (uint64_t)(uintptr_t)rbx_in_key_cls, (uint64_t)(down != 0), 0,
                             (uint64_t)keycode, (uint64_t)(repeat != 0) };
    rbx_call(rbx_in_key_fn, xr, 6, NULL, 0);
    static int told;
    if (told++ < 8) droid_log("roblox: nativePassKeyEvent(%s, keycode %d%s)", down ? "down" : "up", keycode, repeat ? ", repeat" : "");
}
static void rbx_key_pass(int down, int keycode, int repeat) {
    if (rbx_ga_key(down, keycode, repeat, rbx_key_meta()) < 0) rbx_native_key(down, keycode, repeat);
}
static struct { uint8_t down; int64_t next_ms; } rbx_key_state[256];
static void rbx_key_modifiers(unsigned usage, int down) { // the keyboard's own modifiers, held
    switch (usage) {
    case 0xe1: case 0xe5: rbx_shift = down; break;
    case 0xe0: case 0xe4: rbx_ctrl = down; break;
    case 0xe2: case 0xe6: rbx_alt = down; break;
    case 0xe3: case 0xe7: rbx_meta = down; break;
    case 0x39: case 0x82: if (down) rbx_caps ^= 1; break; // Caps Lock (locking)
    }
}
static void rbx_phys_key(unsigned usage, int down) {
    const int keycode = rbx_android_key(usage);
    if (!keycode) return;
    rbx_key_modifiers(usage, down);
    const int modifier = usage >= 0xe0 && usage <= 0xe7;
    if (down) {
        // A text box the physical keyboard edits (no console IME): its keys are the text's. The
        // modifiers still go on, so Shift / Caps Lock make the right character.
        if (rbx_text_edit && !modifier && rbx_text_key(keycode, 0)) {
            rbx_key_text[usage] = 1;
            rbx_key_state[usage].down = 1;
            rbx_key_state[usage].next_ms = now_ms_i() + 500;
            return;
        }
        // In a game, a key that plays it (movement, jump) takes the pad out of cursor mode: no
        // pad is connected while it is the cursor, and the movement is the pad's stick (below).
        if (rbx_stage == 2 && !rbx_gp_mode && !rbx_text_focus &&
            (usage == 0x1a || usage == 0x16 || usage == 0x04 || usage == 0x07 || usage == 0x52 ||
             usage == 0x51 || usage == 0x50 || usage == 0x4f || usage == 0x2c))
            rbx_gp_switch(1);
        // In a game Escape is Start (Roblox's own menu): a key Escape would toggle that menu a
        // second time from the app's own key handler, so the engine does not get this one.
        if (rbx_gp_mode && rbx_stage == 2 && usage == 0x29) {
            rbx_key_text[usage] = 1;
            rbx_kb_game(usage, 1);
            rbx_key_state[usage].down = 1;
            rbx_key_state[usage].next_ms = 0;
            return;
        }
        rbx_key_pass(1, keycode, 0); // the engine's own keyboard, always (text, chat, shortcuts)
        rbx_key_state[usage].down = 1;
        // Android's framework repeats a held key (500 ms, then every 40): Roblox's onKeyDown
        // sees the same, and text fields backspace / navigate while the key is held.
        rbx_key_state[usage].next_ms = usage >= 0xe0 && usage <= 0xe7 ? 0 : now_ms_i() + 500;
        // Roblox's Android client has no key bindings for moving (its pad's stick is the only
        // way) and none for its Home's selection either, so those keys also drive the pad.
        if (rbx_gp_mode && !rbx_text_focus && !rbx_text_edit) {
            if (rbx_stage == 2) rbx_kb_game(usage, 1);
            else if (rbx_stage == 1) rbx_kb_pad(usage, 1);
        }
    } else if (rbx_key_state[usage].down) {
        rbx_key_state[usage].down = 0;
        rbx_key_state[usage].next_ms = 0;
        const int to_box = rbx_key_text[usage]; // this key's down never reached the engine
        rbx_key_text[usage] = 0;
        if (!to_box) {
            rbx_key_pass(0, keycode, 0);
            if (rbx_gp_mode && !rbx_text_focus && !rbx_text_edit) {
                if (rbx_stage == 2) rbx_kb_game(usage, 0);
                else if (rbx_stage == 1) rbx_kb_pad(usage, 0);
            }
        }
    }
}
static void rbx_key_tick(void) {
    const int64_t t = now_ms_i();
    for (unsigned usage = 4; usage < 0xe8; usage++) {
        if (!rbx_key_state[usage].down || !rbx_key_state[usage].next_ms || t < rbx_key_state[usage].next_ms) continue;
        const int keycode = rbx_android_key(usage);
        if (!keycode) continue;
        rbx_key_state[usage].next_ms = t + 40;
        if (rbx_key_text[usage]) rbx_text_key(keycode, 1); // backspace / arrows / a held letter
        else rbx_key_pass(1, keycode, 1);
    }
}

// the mouse: its counts move a pointer of ours over the game's screen; the engine gets both
// the absolute point and the delta, as the app's Java does.
static float rbx_phys_x = -1, rbx_phys_y = -1;
static void rbx_phys_mouse_move(int dx, int dy) {
    if (rbx_phys_x < 0) rbx_phys_x = SCREEN_W / 2, rbx_phys_y = SCREEN_H / 2;
    rbx_phys_x += dx;
    rbx_phys_y += dy;
    if (rbx_phys_x < 0) rbx_phys_x = 0;
    if (rbx_phys_y < 0) rbx_phys_y = 0;
    if (rbx_phys_x > SCREEN_W - 1) rbx_phys_x = SCREEN_W - 1;
    if (rbx_phys_y > SCREEN_H - 1) rbx_phys_y = SCREEN_H - 1;
    rbx_mouse_move(rbx_phys_x, rbx_phys_y, (float)dx, (float)dy);
    // the pad's cursor and ours are one pointer: the next cursor_tick doesn't send it again
    droid_cursor_x = rbx_phys_x, droid_cursor_y = rbx_phys_y;
    rbx_mx = rbx_phys_x, rbx_my = rbx_phys_y;
    cursor_used_ms = now_ms_i();
}
static void rbx_phys_mouse_button(int button, int down) {
    if (rbx_phys_x < 0) rbx_phys_x = SCREEN_W / 2, rbx_phys_y = SCREEN_H / 2;
    if (!rbx_in_mbtn_fn) return;
    // nativePassMouseButton(float x, float y, boolean down, int button): the app passes
    // MotionEvent.getActionButton() - 1 (left 0, right 1, middle 3, back 7, forward 15)
    const uint64_t xr[4] = { (uint64_t)(uintptr_t)env, (uint64_t)(uintptr_t)rbx_in_cls, (uint64_t)(down != 0),
                             (uint64_t)(button - 1) };
    const float fr[2] = { rbx_phys_x, rbx_phys_y };
    rbx_call(rbx_in_mbtn_fn, xr, 4, fr, 2);
    droid_log("roblox: nativePassMouseButton(%s, button %d)", down ? "down" : "up", button - 1);
}
static void rbx_phys_mouse_wheel(int delta) {
    if (rbx_phys_x < 0) rbx_phys_x = SCREEN_W / 2, rbx_phys_y = SCREEN_H / 2;
    if (!rbx_in_wheel_fn) return;
    // nativePassMouseWheel(float x, float y, float axisValue): MotionEvent's AXIS_VSCROLL, and the
    // console's mouse counts run the same way. They were flipped here, so the wheel scrolled the
    // other way from the console's own apps.
    const float fr[3] = { rbx_phys_x, rbx_phys_y, (float)delta };
    const uint64_t xr[2] = { (uint64_t)(uintptr_t)env, (uint64_t)(uintptr_t)rbx_in_cls };
    rbx_call(rbx_in_wheel_fn, xr, 2, fr, 3);
}
static void rbx_phys_poll(void) {
    static const ps5_input_handlers handlers = { rbx_phys_key, rbx_phys_mouse_move, rbx_phys_mouse_button,
                                                 rbx_phys_mouse_wheel };
    ps5_input_poll(&handlers);
    rbx_key_tick();
}


// ---- Roblox's gamepad (see patch58): the same natives the app's Java calls for a real pad
extern void droid_notice(const char *text); // app_main.c: a message on the console's screen
#define RBX_GP_DEV 5
#define RBX_GP_TYPE 2 // uk/f.x(name): "DualSense" / "PS5" -> 2
static uint64_t rbx_gp_fn[6]; // 0 connect, 1 key supported, 2 motion supported, 3 button, 4 axis, 5 disconnect
static int rbx_gp_up, rbx_gp_bad;
static int rbx_gp_late; // the reconnect attempts are done: the next pad button connects once more first
static int rbx_gp_wait; // the Lua app returned and its input is being rebuilt: no connects until then
static unsigned char rbx_gp_down[128];
static float rbx_gp_last[8][3];
static droid_input_event rbx_last_motion; // the last stick / trigger state seen in cursor mode
static float rbx_stick_m;                 // the biggest stick tilt of it (0..1)
static int64_t rbx_stick_since;           // since when a stick is at full tilt (0: not)
static int rbx_l2_prev;
static void rbx_gp_connect(void) {
    if (rbx_gp_up || rbx_gp_bad || rbx_gp_wait) return;
    static const char *names[6] = { "nativeGamepadConnectEventWithGamepadType", "nativeSetGamepadSupportedKeyWithGamepadType",
        "nativeSetGamepadSupportedMotionWithGamepadType", "nativeGamepadButtonEvent", "nativeGamepadAxisEvent", "nativeGamepadDisconnectEvent" };
    for (int i = 0; i < 6; i++) {
        char sym[160];
        snprintf(sym, sizeof(sym), "Java_com_roblox_engine_jni_NativeInputInterface_%s", names[i]);
        rbx_gp_fn[i] = (uint64_t)(uintptr_t)so_sym(game, sym);
        if (!rbx_gp_fn[i]) {
            droid_log("roblox: gamepad native %s MISSING: the pad stays a cursor", names[i]);
            rbx_gp_bad = 1;
            rbx_gp_mode = 0;
            return;
        }
    }
    static const int keys[14] = { 96, 97, 99, 100, 19, 20, 21, 22, 103, 102, 106, 107, 109, 108 }; // uk/f.F: A B X Y, D-pad, R1 L1, L3 R3, Select Start
    static const int axes[8] = { 0, 1, 11, 14, 17, 18, 15, 16 };                                      // X Y Z RZ LTRIGGER RTRIGGER HAT_X HAT_Y
    for (int i = 0; i < 14; i++) {
        const uint64_t xr[6] = { (uint64_t)(uintptr_t)env, (uint64_t)(uintptr_t)rbx_in_cls, RBX_GP_DEV, (uint64_t)keys[i], 1, RBX_GP_TYPE };
        rbx_call(rbx_gp_fn[1], xr, 6, NULL, 0);
    }
    for (int i = 0; i < 8; i++) {
        const uint64_t xr[7] = { (uint64_t)(uintptr_t)env, (uint64_t)(uintptr_t)rbx_in_cls, RBX_GP_DEV, (uint64_t)axes[i], (uint64_t)(uint32_t)-1, 1,
                                 RBX_GP_TYPE };
        rbx_call(rbx_gp_fn[2], xr, 7, NULL, 0);
    }
    const uint64_t xr[4] = { (uint64_t)(uintptr_t)env, (uint64_t)(uintptr_t)rbx_in_cls, RBX_GP_DEV, RBX_GP_TYPE };
    rbx_call(rbx_gp_fn[0], xr, 4, NULL, 0);
    memset(rbx_gp_last, 0, sizeof(rbx_gp_last));
    rbx_gp_up = 1;
    droid_log("roblox: gamepad connected (id %d, type %d): 14 keys, 8 axes", RBX_GP_DEV, RBX_GP_TYPE);
}
static void rbx_gp_button(int key, int down) {
    if (down && rbx_gp_late) { // a game's input was reset: this first press connects the pad again
        rbx_gp_late = 0;
        rbx_gp_reconnect(1);
    }
    if (!rbx_gp_up || key < 0 || key > 127 || rbx_gp_down[key] == down) return;
    rbx_gp_down[key] = (unsigned char)down;
    const uint64_t xr[5] = { (uint64_t)(uintptr_t)env, (uint64_t)(uintptr_t)rbx_in_cls, RBX_GP_DEV, (uint64_t)key, (uint64_t)down };
    rbx_call(rbx_gp_fn[3], xr, 5, NULL, 0);
    static int told;
    if (told++ < 24) droid_log("roblox: gamepad button %d %s", key, down ? "down" : "up");
}
static void rbx_gp_axis(int idx, int axis, float x, float y, float z) {
    float *l = rbx_gp_last[idx];
    if (l[0] == x && l[1] == y && l[2] == z) return;
    l[0] = x, l[1] = y, l[2] = z;
    const uint64_t xr[4] = { (uint64_t)(uintptr_t)env, (uint64_t)(uintptr_t)rbx_in_cls, RBX_GP_DEV, (uint64_t)axis };
    const float fr[3] = { x, y, z };
    rbx_call(rbx_gp_fn[4], xr, 4, fr, 3);
    static int told;
    if (told++ < 12) droid_log("roblox: gamepad axis %d (%.2f, %.2f, %.2f)", axis, x, y, z);
}
// ---- the keyboard's movement, as the pad -------------------------------------------------------
// Roblox's Android client plays as a phone does: with a pad connected, movement comes from that
// pad's stick, and a KeyEvent alone does not move the character (nor move Home's selection).
// Every key still goes to the engine as a real key event (rbx_phys_key); these functions only
// add the pad events the app answers to, so the console's keyboard plays a game and moves Home.
// A text box's keys never come here (rbx_text_focus / rbx_text_edit).

// Home: its D-pad is the hat axes 15 / 16, Cross picks, Circle goes back.
static int rbx_kb_held[256], rbx_kb_hat_x, rbx_kb_hat_y;
static void rbx_kb_pad_send_hat(void) {
    if (!rbx_gp_up) return;
    rbx_gp_axis(6, 15, 0, 0, (float)rbx_kb_hat_x);
    rbx_gp_axis(7, 16, 0, 0, (float)rbx_kb_hat_y);
}
static void rbx_kb_pad(unsigned usage, int down) {
    if (usage < 256) {
        if (rbx_kb_held[usage] == down) return;
        rbx_kb_held[usage] = down;
    }
    switch (usage) {
    case 0x4f: rbx_kb_hat_x = down ? 1 : (rbx_kb_hat_x > 0 ? 0 : rbx_kb_hat_x); rbx_kb_pad_send_hat(); break;  // Right
    case 0x50: rbx_kb_hat_x = down ? -1 : (rbx_kb_hat_x < 0 ? 0 : rbx_kb_hat_x); rbx_kb_pad_send_hat(); break; // Left
    case 0x51: rbx_kb_hat_y = down ? -1 : (rbx_kb_hat_y < 0 ? 0 : rbx_kb_hat_y); rbx_kb_pad_send_hat(); break; // Down
    case 0x52: rbx_kb_hat_y = down ? 1 : (rbx_kb_hat_y > 0 ? 0 : rbx_kb_hat_y); rbx_kb_pad_send_hat(); break;  // Up
    case 0x28: case 0x58: rbx_gp_button(96, down); break; // Enter / keypad Enter: Cross
    case 0x29: rbx_gp_button(97, down); break;            // Escape: Circle (Back)
    default: break;
    }
}
static void rbx_kb_pad_release(void) {
    if (!rbx_gp_up) {
        memset(rbx_kb_held, 0, sizeof(rbx_kb_held));
        rbx_kb_hat_x = rbx_kb_hat_y = 0;
        return;
    }
    for (unsigned u = 0; u < 256; u++)
        if (rbx_kb_held[u]) rbx_kb_pad(u, 0);
    rbx_kb_hat_x = rbx_kb_hat_y = 0;
    rbx_kb_pad_send_hat();
}
// In a game: W A S D / the arrows tilt the left stick, Space is Cross (jump), Escape is Start.
static int rbx_kb_move_x, rbx_kb_move_y;
static uint8_t rbx_kb_game_held[256];
static void rbx_kb_stick_send(void) {
    if (!rbx_gp_up) return;
    if (!rbx_kb_move_x && !rbx_kb_move_y) { // the keys let go: the pad's own stick, as it was
        rbx_gp_motion(&rbx_last_motion);
        return;
    }
    // the native's axis event (x, y, z), y up: the same pair rbx_gp_motion sends for the stick
    rbx_gp_axis(0, 0, (float)rbx_kb_move_x, (float)rbx_kb_move_y, 0);
    rbx_gp_axis(1, 1, (float)rbx_kb_move_x, (float)rbx_kb_move_y, 0);
}
static void rbx_kb_game(unsigned usage, int down) {
    if (usage < 256) {
        if (rbx_kb_game_held[usage] == down) return;
        rbx_kb_game_held[usage] = (uint8_t)down;
    }
    switch (usage) {
    case 0x1a: case 0x52: case 0x16: case 0x51: // W / Up, S / Down
    case 0x04: case 0x50: case 0x07: case 0x4f: // A / Left, D / Right
        // (from what is held: letting go of one of two keys that push the same way keeps the other)
        rbx_kb_move_x = (rbx_kb_game_held[0x07] || rbx_kb_game_held[0x4f]) -
                        (rbx_kb_game_held[0x04] || rbx_kb_game_held[0x50]);
        rbx_kb_move_y = (rbx_kb_game_held[0x1a] || rbx_kb_game_held[0x52]) -
                        (rbx_kb_game_held[0x16] || rbx_kb_game_held[0x51]);
        rbx_kb_stick_send();
        return;
    case 0x2c: rbx_gp_button(96, down); return;  // Space: Cross (jump)
    case 0x29: rbx_gp_button(108, down); return; // Escape: Start (the Roblox menu)
    default: return;
    }
}
static void rbx_kb_game_release(void) {
    if (rbx_kb_game_held[0x2c]) rbx_gp_button(96, 0);  // Space's Cross
    if (rbx_kb_game_held[0x29]) rbx_gp_button(108, 0); // Escape's Start
    memset(rbx_kb_game_held, 0, sizeof(rbx_kb_game_held));
    rbx_kb_move_x = rbx_kb_move_y = 0;
    if (rbx_gp_up) rbx_gp_motion(&rbx_last_motion); // the pad's own stick, as it was
}
// uk/f$e.onGenericMotion: the left stick as axes 0 and 1 (x, -y), the right one (Z, RZ) as 11 and 14, the triggers 17 / 18, the hat 15 / 16
static void rbx_gp_motion(const droid_input_event *e) {
    // A keyboard's stick tilt (W A S D in a game) outranks the pad's own left stick while its
    // keys are held, so a nudge of the pad does not cancel it.
    const int kb_move = rbx_kb_move_x || rbx_kb_move_y;
    const float a0 = kb_move ? (float)rbx_kb_move_x : e->axes[0];
    const float a1 = kb_move ? -(float)rbx_kb_move_y : e->axes[1];
    const float a2 = e->axes[11], a3 = e->axes[14];
    const float lt = e->axes[17] > e->axes[23] ? e->axes[17] : e->axes[23];
    const float rt = e->axes[18] > e->axes[22] ? e->axes[18] : e->axes[22];
    rbx_gp_axis(0, 0, a0, -a1, 0);
    rbx_gp_axis(1, 1, a0, -a1, 0);
    rbx_gp_axis(2, 11, a2, -a3, 0);
    rbx_gp_axis(3, 14, a2, -a3, 0);
    rbx_gp_axis(4, 17, 0, 0, lt);
    rbx_gp_axis(5, 18, 0, 0, rt);
    rbx_gp_axis(6, 15, 0, 0, e->axes[15]);
    rbx_gp_axis(7, 16, 0, 0, -e->axes[16]);
}
static void rbx_gp_release_all(void) {
    if (!rbx_gp_up) return;
    for (int k = 0; k < 128; k++)
        if (rbx_gp_down[k]) rbx_gp_button(k, 0);
    droid_input_event z;
    memset(&z, 0, sizeof(z));
    rbx_gp_motion(&z);
}
static void rbx_gp_switch(int to_gamepad) {
    if (to_gamepad) {
        ga_click = ga_cross = ga_r2 = 0; // the cursor's finger lets go
        ga_cursor_hold();
        cursor_sx = cursor_sy = 0;
        rbx_gp_mode = 1;
        rbx_gp_connect();
        rbx_stick_m = 0;
        rbx_stick_since = 0;
        droid_notice("Roblox: gamepad mode. Click the touchpad for the mouse cursor.");
    } else {
        rbx_l2_prev = rbx_gp_last[4][2] > 0.5f; // (L2 held now: not a press in cursor mode)
        rbx_stick_m = 0;
        rbx_stick_since = 0;
        rbx_gp_release_all();
        if (rbx_gp_up) {
            const uint64_t xr[3] = { (uint64_t)(uintptr_t)env, (uint64_t)(uintptr_t)rbx_in_cls, RBX_GP_DEV };
            rbx_call(rbx_gp_fn[5], xr, 3, NULL, 0);
            rbx_gp_up = 0;
        }
        rbx_gp_mode = 0;
        ga_r2 = ga_click = ga_cross = 0; // (the buttons that held the cursor then are the game's)
        ga_cursor_hold();                // a finger still down (a game launched with Cross) lets go
        cursor_used_ms = now_ms_i();
        droid_notice("Roblox: mouse cursor mode. Press any other button for the gamepad.");
    }
    droid_log("roblox: the pad is now a %s", to_gamepad ? "gamepad" : "cursor");
}
// Leaving a game resets Roblox's input: the game's InputManager goes with its DataModel, and the
// returned Lua app's has no pad. rbx_gp_home_returned (below) marks the pad gone; the main loop
// connects it again once the reset has finished, rather than from inside the engine's thread.
// The returned app can also stay in its start-up throttle - about 1 frame a second, where every
// input looks frozen because the app draws once a second - which a real phone clears with a trip
// to the background. 4 s after the game, if the Home is still under 5 fps, the host sends the
// window events Android sends on a return to the foreground; if it is still stopped 4 s later,
// it does the background trip, and once more at about 12 s before it logs the thread report.
unsigned long droid_frames_shown(void); // vulkan_bridge.c: the game's frames presented so far
int droid_frames_known(void);           // vulkan_bridge.c: the game draws through Vulkan
void arm_threads_report(void);          // arm_cpu.cpp: one line per thread, for a stalled app
static int64_t rbx_home_check_at, rbx_home_resume_at, rbx_home_last_at, rbx_home_at;
static unsigned long rbx_home_frames0;
static int rbx_home_tries;
static void rbx_home_returned(void) {
    rbx_home_phase = 1;
    rbx_home_tries = 0;
    rbx_home_at = rbx_home_last_at = now_ms_i();
    rbx_home_check_at = rbx_home_at + 4000;
    rbx_home_frames0 = droid_frames_shown();
}
// The calls a real return to the foreground makes (RbxResend's, all known safe): the surface's
// size again, focus, resume, and the redraw it then needs.
static void rbx_home_window_events(void) {
    if (ga_surface_changed_fn)
        ga_surface_changed_fn(env, ga_activity, ga_handle, ga_surface, ga_surface_format, ga_surface_w, ga_surface_h);
    if (ga_focus_fn) ga_focus_fn(env, ga_activity, ga_handle, 1);
    if (ga_resume_fn) ga_resume_fn(env, ga_activity, ga_handle);
    if (ga_redraw_fn) ga_redraw_fn(env, ga_activity, ga_handle, ga_surface);
}
static void rbx_home_tick(int64_t now) {
    if (rbx_home_phase == 1 && now >= rbx_home_check_at) {
        const unsigned long frames = droid_frames_shown() - rbx_home_frames0;
        const double secs = (now - rbx_home_last_at) / 1000.0;
        const double fps = secs > 0 ? frames / secs : 0;
        rbx_home_frames0 = droid_frames_shown();
        rbx_home_last_at = now;
        rbx_home_phase = 0;
        droid_log("roblox: Home: %.1f fps %d s after the game", fps, (int)((now - rbx_home_at) / 1000));
        if (!droid_frames_known() || fps >= 5.0) return; // (drawing: this machine's own pace)
        rbx_home_tries++;
        if (rbx_home_tries == 1) { // (the returned app's own throttle: the return's window events)
            rbx_home_window_events();
            droid_log("roblox: Home: its window events sent again");
            rbx_home_phase = 1;
            rbx_home_check_at = now + 4000;
            return;
        }
        // Still stopped: the trip to the background a phone makes, which clears the app's limiter.
        if (ga_focus_fn) ga_focus_fn(env, ga_activity, ga_handle, 0);
        if (ga_pause_fn) ga_pause_fn(env, ga_activity, ga_handle);
        rbx_home_phase = 2;
        rbx_home_resume_at = now + 500;
        droid_log("roblox: Home: paused, to restart the app's frame limiter");
    } else if (rbx_home_phase == 2 && now >= rbx_home_resume_at) {
        rbx_home_window_events();
        droid_log("roblox: Home: resumed, its window events sent again");
        if (rbx_home_tries >= 3) {
            rbx_home_phase = 0;
            arm_threads_report(); // (once, after both restarts: what every thread was doing)
            return;
        }
        rbx_home_phase = 1;
        rbx_home_frames0 = droid_frames_shown();
        rbx_home_last_at = now;
        rbx_home_check_at = now + 4000;
    }
}
// Leaving a game resets Roblox's input: the game's InputManager went with its DataModel, and the
// returned Lua app works through another one, with no pad. rbx_gp_home_returned is called from
// the engine's own setStage line, while that reset is still running: touching the natives there
// was reentrant and disconnected the pad into the teardown, and the app afterwards drew a frame
// a second. So the host only marks the pad as gone, and reconnects from its main loop, once the
// reset has finished. A real phone's app also takes a moment to make its input, so the first
// connect is 2 s in; the game's threads end at about 4 s, and an early connect can then be
// dropped with them, so the later attempts unplug and plug the pad again: connecting twice onto
// one live manager would duplicate its device.
static int64_t rbx_gp_reconnect_at;
static int rbx_gp_reconnect_tries;
static void rbx_gp_home_returned(void) {
    rbx_gp_reconnect_tries = 0;
    rbx_gp_late = 0;
    rbx_gp_wait = 1; // (pad events during the reset do not connect early)
    rbx_gp_up = 0;
    memset(rbx_gp_down, 0, sizeof(rbx_gp_down));
    memset(rbx_gp_last, 0, sizeof(rbx_gp_last));
    rbx_gp_reconnect_at = now_ms_i() + 2000; // (the Lua app is still building its input)
}
static void rbx_gp_game_started(void) {
    rbx_gp_wait = 0; // (a game started before the returned Home's attempts ran)
    rbx_gp_reconnect_at = 0;
    rbx_gp_reconnect_tries = 0;
    rbx_gp_late = 0;
}
// force: tell the engine the old device went away first, so the connect makes a new one
static void rbx_gp_disconnect(void) {
    if (!rbx_gp_up) return;
    rbx_gp_release_all();
    const uint64_t xr[3] = { (uint64_t)(uintptr_t)env, (uint64_t)(uintptr_t)rbx_in_cls, RBX_GP_DEV };
    rbx_call(rbx_gp_fn[5], xr, 3, NULL, 0);
    rbx_gp_up = 0;
}
static void rbx_gp_reconnect(int force) {
    if (!rbx_gp_mode) return;
    if (force) rbx_gp_disconnect();
    if (rbx_gp_up) return; // (connected already: nothing to repeat)
    rbx_gp_connect();
    if (rbx_gp_up) rbx_gp_motion(&rbx_last_motion);
}
static void rbx_lua_app_tick(void) {
    const int64_t now = now_ms_i();
    if (__atomic_exchange_n(&rbx_lua_returned, 0, __ATOMIC_ACQ_REL)) {
        rbx_gp_home_returned();
        droid_log("roblox: the Lua app returned: the gamepad reconnects when its input is ready");
    }
    if (rbx_gp_reconnect_at && now >= rbx_gp_reconnect_at) {
        rbx_gp_reconnect_at = 0;
        rbx_gp_wait = 0;
        const int tries = ++rbx_gp_reconnect_tries;
        if (rbx_gp_mode) {
            droid_log("roblox: connecting the gamepad to the returned Lua app (attempt %d)", tries);
            rbx_gp_reconnect(tries > 1); // (2 s, 6 s, 12 s in)
        }
        if (tries < 3)
            rbx_gp_reconnect_at = now + (tries == 1 ? 4000 : 6000);
        else
            rbx_gp_late = rbx_gp_mode && !rbx_gp_up; // still nothing? the first button pressed later connects once more
    }
    rbx_home_tick(now);
}
// ---- RemoteInput (the debug tool, tools.txt "RemoteInput"): Roblox's pad driven from the PC -----
// TCP port 9027, one line a command (each answered "ok"): "btn <Android keycode> <ms held>" (96 A,
// 97 B, 99 X, 100 Y, 19-22 D-pad up/down/left/right, 102 L1, 103 R1, 108 Start, 109 Select),
// "wait <ms>", "pad" (gamepad mode on). To measure inside games with nobody at the console. The
// presses queue up here and are made on the game's input thread, as a real pad's are.
#include <netinet/in.h>
#include <sys/socket.h>
#define RI_PORT 9027
#define RI_MAX 512
static struct { int key, down; float x, y; int64_t at; } ri_q[RI_MAX];
static int ri_n;
static int64_t ri_base; // when the next queued command starts
static pthread_mutex_t ri_lock = PTHREAD_MUTEX_INITIALIZER;
static void ri_push(int key, int down, int64_t at) { // (ri_lock held)
    if (ri_n < RI_MAX) ri_q[ri_n].key = key, ri_q[ri_n].down = down, ri_q[ri_n].x = ri_q[ri_n].y = 0, ri_q[ri_n].at = at, ri_n++;
}
static void ri_command(const char *line) {
    int key = 0, ms = 0;
    float hx = 0, hy = 0;
    pthread_mutex_lock(&ri_lock);
    const int64_t t = now_ms_i();
    if (ri_base < t) ri_base = t;
    // "hat <x> <y> <ms>": the D-pad as a DualSense gives it on Android (the hat axes 15 / 16, as
    // rbx_gp_motion sends them; down is y +1). Roblox's menus move on these, not on keys 19-22.
    if (sscanf(line, "hat %f %f %d", &hx, &hy, &ms) == 3 && ms > 0 && ms < 10000 && ri_n + 2 <= RI_MAX) {
        ri_push(-2, 1, ri_base);
        ri_q[ri_n - 1].x = hx, ri_q[ri_n - 1].y = hy;
        ri_push(-2, 0, ri_base + ms);
        ri_base += ms + 150;
    } else if (sscanf(line, "btn %d %d", &key, &ms) == 2 && key > 0 && key < 128 && ms > 0 && ms < 10000) {
        ri_push(key, 1, ri_base);
        ri_push(key, 0, ri_base + ms);
        ri_base += ms + 150; // (a gap between two presses, as fingers leave one)
    } else if (sscanf(line, "wait %d", &ms) == 1 && ms > 0 && ms < 600000) {
        ri_base += ms;
    } else if (!strncmp(line, "pad", 3)) {
        ri_push(-1, 1, ri_base);
    }
    pthread_mutex_unlock(&ri_lock);
}
static void *ri_server(void *arg) {
    (void)arg;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    if (s >= 0) setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(RI_PORT);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(s, 1) != 0) {
        droid_log("RemoteInput: port %d not open", RI_PORT);
        if (s >= 0) close(s);
        return NULL;
    }
    droid_log("RemoteInput: port %d open (btn <keycode> <ms> | wait <ms> | pad)", RI_PORT);
    for (;;) {
        int c = accept(s, NULL, NULL);
        if (c < 0) {
            usleep(200 * 1000);
            continue;
        }
        char buf[512], line[128];
        size_t ln = 0;
        ssize_t r;
        while ((r = recv(c, buf, sizeof(buf), 0)) > 0) {
            for (ssize_t i = 0; i < r; i++) {
                if (buf[i] == '\n' || buf[i] == '\r') {
                    if (ln) {
                        line[ln] = 0;
                        ri_command(line);
                        droid_log("RemoteInput: %s", line);
                        (void)!send(c, "ok\n", 3, 0);
                    }
                    ln = 0;
                } else if (ln < sizeof(line) - 1) {
                    line[ln++] = buf[i];
                }
            }
        }
        close(c);
    }
    return NULL;
}
static void rbx_remote_tick(void) {
    static int on = -1;
    if (on < 0) {
        extern int droid_tool(const char *name); // game_settings.c
        on = droid_tool("RemoteInput") != 0;
        if (on) {
            pthread_t t;
            if (pthread_create(&t, NULL, ri_server, NULL) == 0) pthread_detach(t);
        }
    }
    if (!on) return;
    struct { int key, down; float x, y; } due[RI_MAX];
    int n = 0;
    pthread_mutex_lock(&ri_lock);
    const int64_t t = now_ms_i();
    // (pushed in time order - ri_base only grows - so the due ones are at the front, in order:
    // a press is always made before its release)
    while (n < ri_n && ri_q[n].at <= t) {
        due[n].key = ri_q[n].key, due[n].down = ri_q[n].down, due[n].x = ri_q[n].x, due[n].y = ri_q[n].y;
        n++;
    }
    if (n) {
        memmove(ri_q, ri_q + n, (size_t)(ri_n - n) * sizeof(ri_q[0]));
        ri_n -= n;
    }
    pthread_mutex_unlock(&ri_lock);
    for (int i = 0; i < n; i++) {
        if (due[i].key == -1) {
            rbx_gp_mode = 1;
            rbx_gp_connect();
        } else if (due[i].key == -2) { // the hat: set, or back to the middle
            rbx_gp_axis(6, 15, 0, 0, due[i].down ? due[i].x : 0);
            rbx_gp_axis(7, 16, 0, 0, due[i].down ? -due[i].y : 0);
        } else {
            rbx_gp_button(due[i].key, due[i].down);
        }
    }
}

static void rbx_gp_tick(void) {
    static int off = -1;
    if (off < 0) {
        extern int droid_tool(const char *name); // game_settings.c
        off = droid_tool("RbxNoStickSwitch");
    }
    if (rbx_gp_mode || off || rbx_gp_bad || rbx_stick_m < 0.95f) {
        rbx_stick_since = 0;
        return;
    }
    const int64_t t = now_ms_i();
    if (!rbx_stick_since) {
        rbx_stick_since = t;
        return;
    }
    if (t - rbx_stick_since >= 1200) {
        rbx_stick_since = 0;
        rbx_gp_switch(1);
        if (rbx_gp_mode) rbx_gp_motion(&rbx_last_motion);
    }
}
// in gamepad mode: 1 = the event was Roblox's gamepad's
static int rbx_gp_input(const droid_input_event *e) {
    if (e->type == DROID_EVENT_TOUCH) return 1; // the touchpad's fingers are not a touchscreen while the pad is a gamepad
    rbx_gp_connect();
    if (!rbx_gp_mode) return 0; // (a missing native: back to the cursor)
    if (e->type == 1) {
        switch (e->keycode) {
        case 96: case 97: case 99: case 100: case 102: case 103: case 106: case 107: case 108: case 19: case 20: case 21: case 22:
            rbx_gp_button(e->keycode, e->action == 0);
            break;
        default:
            break;
        }
        return 1;
    }
    if (e->type == 2) {
        memcpy(&rbx_last_motion, e, sizeof(rbx_last_motion)); // (the reconnect replays the newest state)
        rbx_gp_motion(e);
        return 1;
    }
    return 0;
}
static void rbx_open_signin_browser(void);
static void ga_input(const droid_input_event *e) {
    if (rbx_in_touch_fn) {
        if (rbx_gp_mode) {
            if (e->type == 1 && e->keycode == 109) { // the touchpad's click: the mouse cursor
                if (e->action == 0) rbx_gp_switch(0);
                return; // (its up too)
            }
        } else if (!rbx_gp_bad) { // cursor mode: any other button (not Cross: it clicks; not Triangle: the browser) or L2: the gamepad
            int back = 0;
            if (e->type == 1 && e->action == 0 && e->keycode != 109 && e->keycode != 96 && e->keycode != 100) back = 1;
            if (e->type == 2) {
                memcpy(&rbx_last_motion, e, sizeof(rbx_last_motion));
                const float lm = hypotf(e->axes[0], e->axes[1]), rm = hypotf(e->axes[11], e->axes[14]);
                rbx_stick_m = lm > rm ? lm : rm;
                const int l2 = e->axes[17] > 0.5f;
                if (l2 && !rbx_l2_prev) back = 1;
                rbx_l2_prev = l2;
            }
            if (back) {
                rbx_gp_switch(1);
                if (rbx_gp_mode) {
                    rbx_gp_input(e); // that press is the gamepad's
                    return;
                }
            }
        }
    }
    if (rbx_in_touch_fn && rbx_gp_mode && rbx_gp_input(e)) return;
    if (rbx_in_touch_fn && e->type == 1 && e->keycode == 100 && e->action == 0) { // Triangle: Roblox's code page in the browser
        rbx_open_signin_browser();
        return;
    }
    keymap_sync(); // (the Quick menu's editor may have changed it)
    if (e->type == 1 && keymap_key(e->keycode, e->action == 0, ga_km_finger)) return; // a mapped button: its spot
    if (e->type == 1 && e->keycode == 109) { // the touchpad's click: a tap at the cursor (two quick ones: a double tap)
        ga_click = e->action == 0;
        ga_cursor_hold();
        return;
    }
    if (e->type == 1 && e->keycode == 96 && settings.cursor) { // Cross: a tap at the cursor (held + the D-pad: a swipe)
        ga_cross = e->action == 0;
        ga_cursor_hold();
        return;
    }
    if (e->type == 1 && e->keycode >= 19 && e->keycode <= 22 && settings.cursor) { // the D-pad: one tile
        const int dx = e->keycode == 21 ? -1 : e->keycode == 22 ? 1 : 0, dy = e->keycode == 19 ? -1 : e->keycode == 20 ? 1 : 0;
        if (e->action == 0) dpad_press(dx, dy);
        else if (dx == dpad_dir_x && dy == dpad_dir_y) dpad_dir_x = dpad_dir_y = 0;
        return;
    }
    if (e->type == DROID_EVENT_TOUCH) { // the touchpad is the touchscreen
        const int n = (int)e->axes[0];
        for (int f = 0; f < SLOTS; f++) {
            if (f == CURSOR_SLOT && cursor_pressing) continue; // (the cursor holds it)
            if (f < n) touch(f, 1, e->axes[1 + f * 3] * SCREEN_W, e->axes[2 + f * 3] * SCREEN_H);
            else touch(f, 0, slot[f].x, slot[f].y);
        }
        return;
    }
    if (e->type == 2) { // the sticks (either one) glide the cursor, R2 touches at it
        float lx = e->axes[0], ly = e->axes[1], rx = e->axes[11], ry = e->axes[14];
        keymap_stick(lx, ly); // a keymap's joysticks: the left stick's, the right one's
        keymap_stick2(rx, ry);
        keymap_triggers(e->axes[17], e->axes[18], ga_km_finger); // L2 / R2 on their spots, if mapped
        // the cursor: a stick no joystick took (the left one first, unless it has one)
        const int left_used = !keymap_has_stick() && (keymap_has_stick2() || lx * lx + ly * ly >= rx * rx + ry * ry);
        if (keymap_has_stick() && keymap_has_stick2()) rx = ry = 0;
        cursor_sx = left_used ? lx : rx;
        cursor_sy = left_used ? ly : ry;
        ga_r2 = !keymap_has_key(KEY_R2) && e->axes[18] > 0.5f; // (R2 mapped: its spot, not the cursor)
        ga_cursor_hold();
    }
}

// ---- tap.txt (a test tool): "x y [ms]" lines put into the app folder over FTP are tapped one by
// one as finger 0 (1920x1080, held ms, default 120), then the file goes; looked for 4 times a second.
// A 4th number 1: every host call goes to the log from that tap's press to 2.5 s after it lets go
// (the console's silent deaths)
extern int droid_host_trace; // arm_cpu.cpp
static int tap_x[16], tap_y[16], tap_ms[16], tap_tr[16], tap_n, tap_i;
static int64_t tap_up_ms;    // when the held tap lets go (0: none down)
static int64_t tap_trace_ms; // when the trace goes off
static void tap_tick(int look) {
    const int64_t t = now_ms_i();
    if (tap_trace_ms && t >= tap_trace_ms) {
        droid_host_trace = 0;
        tap_trace_ms = 0;
    }
    if (tap_up_ms) {
        if (t < tap_up_ms) return;
        touch(0, 0, tap_x[tap_i], tap_y[tap_i]);
        if (tap_tr[tap_i]) tap_trace_ms = t + 2500;
        droid_log("tap.txt: up at %d,%d", tap_x[tap_i], tap_y[tap_i]);
        tap_up_ms = 0;
        tap_i++;
        return;
    }
    if (tap_i < tap_n) {
        if (tap_tr[tap_i]) droid_host_trace = 1;
        touch(0, 1, tap_x[tap_i], tap_y[tap_i]);
        droid_log("tap.txt: down at %d,%d for %d ms", tap_x[tap_i], tap_y[tap_i], tap_ms[tap_i]);
        tap_up_ms = t + tap_ms[tap_i];
        return;
    }
    if (!look) return;
    FILE *f = fopen(APP0 "/tap.txt", "r");
    if (!f) return;
    char line[64];
    tap_n = tap_i = 0;
    while (tap_n < 16 && fgets(line, sizeof line, f)) {
        int x, y, ms = 120, tr = 0;
        if (sscanf(line, "%d %d %d %d", &x, &y, &ms, &tr) >= 2) {
            tap_x[tap_n] = x, tap_y[tap_n] = y, tap_ms[tap_n] = ms > 0 ? ms : 120, tap_tr[tap_n] = tr;
            tap_n++;
        }
    }
    fclose(f);
    unlink(APP0 "/tap.txt");
    droid_log("tap.txt: %d tap(s)", tap_n);
}


// Roblox: what its Java side does after the activity is up (ei/f, "ASMA": the app shell), in the order it does it:
// the client settings (the flags the app downloads: AndroidApp), nativeGameGlobalInit, the data model, then the
// Lua app that is the home screen. Without these the library only polls its looper and draws nothing.
static void *ga_surface_obj;
void *gameactivity_surface_object(void) { return ga_surface_obj; } // java_layer.c: StartAppParams.surface()

// A fast flag in the client settings JSON: the engine's flags arrive from this object (the app
// downloads AndroidApp). An existing value is replaced, a missing one added at the front of
// "applicationSettings". Returns the new string (the old one is freed), or the old one on failure.
static char *rbx_setting_set(char *json, const char *key, const char *value) {
    if (!json || !key || !value) return json;
    char pat[160];
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    char *at = strstr(json, pat);
    if (at) {
        char *v = at + strlen(pat);
        while (*v == ' ' || *v == '\t' || *v == '\n' || *v == '\r') v++;
        if (*v == '"') { // a string value: put ours in its place
            char *end = strchr(v + 1, '"');
            if (!end) return json;
            const size_t head = (size_t)(v + 1 - json), tail = strlen(end), n = strlen(value);
            char *out = malloc(head + n + tail + 1);
            if (!out) return json;
            memcpy(out, json, head);
            memcpy(out + head, value, n);
            memcpy(out + head + n, end, tail + 1);
            free(json);
            return out;
        }
        return json; // (not a string: the engine would not read it as a flag)
    }
    static const char anchor[] = "\"applicationSettings\":{";
    char *brace = strstr(json, anchor);
    if (!brace) return json;
    brace += sizeof(anchor) - 1;
    const size_t head = (size_t)(brace - json), tail = strlen(brace), n = strlen(key), m = strlen(value);
    char *out = malloc(head + n + m + tail + 8); // "key":"value", + the brace's text and its NUL
    if (!out) return json;
    memcpy(out, json, head);
    char *o = out + head;
    *o++ = '"';
    memcpy(o, key, n), o += n;
    memcpy(o, "\":\"", 3), o += 3;
    memcpy(o, value, m), o += m;
    memcpy(o, "\",", 2), o += 2;
    memcpy(o, brace, tail + 1);
    free(json);
    return out;
}

static char *rbx_client_settings(void) {
    char cache[500];
    snprintf(cache, sizeof(cache), "%s/client_settings.json", game_dir);
    https_req rq;
    memset(&rq, 0, sizeof(rq));
    rq.method = "GET";
    rq.url = "https://clientsettingscdn.roblox.com/v2/settings/application/AndroidApp";
    rq.headers = "Accept: application/json\r\nUser-Agent: Roblox/AndroidApp\r\n";
    https_resp rs;
    memset(&rs, 0, sizeof(rs));
    char *json = NULL;
    if (https_request(&rq, &rs) && rs.status == 200 && rs.body && rs.len > 100) {
        json = strdup(rs.body);
        FILE *f = fopen(cache, "wb");
        if (f) { fwrite(rs.body, 1, rs.len, f); fclose(f); }
        droid_log("roblox: client settings downloaded (%zu bytes)", rs.len);
    } else {
        droid_log("roblox: client settings download failed (status %d)", rs.status);
        FILE *f = fopen(cache, "rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            long n = ftell(f);
            fseek(f, 0, SEEK_SET);
            json = n > 0 ? malloc((size_t)n + 1) : NULL;
            if (json && fread(json, 1, (size_t)n, f) == (size_t)n) { json[n] = 0; droid_log("roblox: client settings from the cache (%ld bytes)", n); }
            else { free(json); json = NULL; }
            fclose(f);
        }
    }
    https_resp_free(&rs);
    // Roblox has a real Vulkan backend; its launcher only needs to be told to prefer it. The
    // engine's renderer picks Vulkan when this flag is set (an engine-level flag, not the Java
    // hasSystemFeature answer). settings.txt renderer=gles, or tools.txt "NoRbxVulkan", leaves
    // it on GLES.
    {
        extern int droid_vulkan_wanted; // app_main.c (choose_renderer)
        if (json && droid_vulkan_wanted && !renderer_gles()) {
            json = rbx_setting_set(json, "FFlagDebugGraphicsPreferVulkan", "True");
            json = rbx_setting_set(json, "FFlagDebugGraphicsDisableVulkan", "False");
            const int ok = strstr(json, "\"FFlagDebugGraphicsPreferVulkan\":\"True\"") != NULL;
            droid_log("roblox: client settings: %s", ok ? "Vulkan preferred (FFlagDebugGraphicsPreferVulkan)"
                                                        : "could not add the Vulkan flag");
        }
    }
    // Roblox's frame scheduler: the app's FPS cap (30 / 60 / 120). Left alone, the engine picks a
    // cap for the phone it thinks it is on (often 30). "off" (0) leaves its own limiter in charge:
    // a 240 target would simulate four frames for each one a 60 Hz screen shows.
    if (json && app_fps_cap_hz() != 0) {
        const int cap = app_fps_cap_hz();
        const char *hz = cap == 30 ? "30" : cap == 120 ? "120" : "60";
        json = rbx_setting_set(json, "DFIntTaskSchedulerTargetFps", hz);
        char want[80];
        snprintf(want, sizeof(want), "\"DFIntTaskSchedulerTargetFps\":\"%s\"", hz);
        droid_log("roblox: client settings: frame target %s fps (%s)", hz,
                  strstr(json, want) ? "set" : "could not add");
    }
    // The look, on the TV: a phone-class GPU drawing 1080p needs Roblox's low quality to hold a
    // heavy place's frame rate. app_settings.txt graphics=2 gives the game its own choices back.
    if (json && app_settings.graphics < 2) {
        const int perf = app_settings.graphics == 0;
        json = rbx_setting_set(json, "DFIntDebugFRMQualityLevelOverride", perf ? "1" : "5");
        json = rbx_setting_set(json, "FIntRomarkStartWithGraphicQualityLevel", perf ? "1" : "5");
        // the picture's pixels: 1280x720 in performance (921 kilopixels, the present upscales
        // the whole frame to the TV), 1920x1080 balanced
        json = rbx_setting_set(json, "DFIntDebugDynamicRenderKiloPixels", perf ? "921" : "2073");
        json = rbx_setting_set(json, "FIntDebugForceMSAASamples", "1"); // one sample: no MSAA
        json = rbx_setting_set(json, "DFFlagTextureQualityOverrideEnabled", "True");
        json = rbx_setting_set(json, "DFIntTextureQualityOverride", perf ? "0" : "1");
        json = rbx_setting_set(json, "FIntFRMMaxGrassDistance", perf ? "0" : "300");
        json = rbx_setting_set(json, "FIntFRMMinGrassDistance", perf ? "0" : "100");
        if (perf) { // no post effects, shadows or the future lighting: the voxel one is a phone's
            json = rbx_setting_set(json, "FFlagDisablePostFx", "True");
            json = rbx_setting_set(json, "DFFlagDebugRenderForceTechnologyVoxel", "True");
            json = rbx_setting_set(json, "FIntRenderShadowIntensity", "0");
        }
        droid_log("roblox: client settings: graphics %s", perf ? "performance (low quality, 720p, no MSAA, no shadows)"
                                                               : "balanced (quality 5, no MSAA)");
    }
    // tools.txt "RbxFLog": Roblox's own log categories on (FLog levels are fast flags: put them in the settings it gets)
    extern int droid_tool(const char *name); // game_settings.c
    if (json && droid_tool("RbxFLog")) {
        static const char add[] = "\"FLogNativeDM\":\"7\",\"FLogAppBridge\":\"7\",\"FLogGraphics\":\"7\",\"FLogVulkan\":\"7\","
                                  "\"FLogRender\":\"7\",\"FLogTaskScheduler\":\"7\",\"FLogAppShell\":\"7\",\"FLogNative\":\"7\","
                                  "\"FLogLuaApp\":\"7\",\"FLogGameActivity\":\"7\",\"FLogSurface\":\"7\",\"FLogWindow\":\"7\","
                                  "\"DFLogLargeReplicatorTrace\":\"6\",\"DFLogIntegrityCheckedProcessor\":\"6\",\"DFLogRbxStorage\":\"6\","
                                  "\"DFLogRbxmFileManager\":\"6\",\"DFLogNetworkJoin\":\"6\",\"FLogNetwork\":\"7\",\"FLogNetworkJoin\":\"7\",";
        const char *at = strstr(json, "\"applicationSettings\":{");
        if (at) {
            at += strlen("\"applicationSettings\":{");
            const size_t head = (size_t)(at - json), n = strlen(json);
            char *out = malloc(n + sizeof(add) + 1);
            memcpy(out, json, head);
            memcpy(out + head, add, sizeof(add) - 1);
            memcpy(out + head + sizeof(add) - 1, json + head, n - head + 1);
            free(json);
            json = out;
            // the flags that are in the settings already (a later duplicate wins in most parsers; replace the value in place too)
            char *h = strstr(json, "\"DFLogHttpTraceLight\":\"0\"");
            if (h) h[strlen("\"DFLogHttpTraceLight\":\"")] = '6';
            h = strstr(json, "\"DFLogHttpTrace_PlaceFilter\":\"6;1341906631\"");
            if (h) memcpy(h, "\"DFLogHttpTrace_PlaceFilter\":\"6;0000000000\"", 0); // (left as it is)
            droid_log("roblox: FLog categories forced on (RbxFLog)");
        }
    }
    return json;
}
// ---- Roblox's text boxes: the console's keyboard (ps5_keyboard.c) instead of Android's IME. The text is never logged
// (a password): only its length.
int droid_keyboard_ask(const char *title, const char *initial, int max_chars, char *out, size_t out_room);
int droid_keyboard_available(void); // ps5_keyboard.c: 0 when this firmware's IME module has no code
typedef struct { int64_t handle; char initial[512]; } rbx_kb_job;
static volatile int rbx_kb_busy, rbx_kb_ready, rbx_kb_stale, rbx_kb_k;
static int64_t rbx_kb_handle;
static volatile long long rbx_kb_cur, rbx_kb_pend;
static char rbx_kb_text[512], rbx_kb_pend_init[512];
static void *rbx_kb_run(void *arg) {
    rbx_kb_job *j = arg;
    usleep(150000); // (the game has finished its show call)
    char typed[512] = "";
    int k;
    extern int droid_tool(const char *); // game_settings.c
    if (droid_tool("RbxKbTest")) {
        snprintf(typed, sizeof(typed), "test");
        k = 1;
    } else {
        k = droid_keyboard_ask("Roblox", j->initial, 0, typed, sizeof(typed));
    }
    droid_log("keyboard: the dialog answered %d", k);
    memcpy(rbx_kb_text, typed, sizeof(rbx_kb_text));
    rbx_kb_handle = j->handle;
    rbx_kb_k = k;
    memset(typed, 0, sizeof(typed));
    memset(j, 0, sizeof(*j));
    free(j);
    __sync_synchronize();
    rbx_kb_ready = 1; // (rbx_kb_poll, on the main loop's thread, gives it to Roblox)
    return NULL;
}
void rbx_keyboard_open(long long handle, const char *initial);
// ---- a text box edited by the physical keyboard ----------------------------------------------
// The console's IME dialog is a pad-driven on-screen keyboard; a real keyboard attached to the
// console should type straight into Roblox's text box instead (and some firmware's IME module has
// empty slots, where the box used to close 150 ms after it was shown). Then the host keeps the box
// and edits its text, and every change goes to the engine through the same natives RbxKeyboard's
// EditText uses: syncTextboxTextAndCursorPosition2, nativePassText (isFinal 0),
// nativeReturnPressedFromOnScreenKeyboard (Enter) and nativePassText (isFinal 1).
static char rbx_text_buf[512];
static int rbx_text_caret, rbx_text_dirty, rbx_text_enter, rbx_text_esc;
static int64_t rbx_text_handle;

static int rbx_text_len(void) { return (int)strlen(rbx_text_buf); }
static int rbx_utf8_prev(int at) {
    if (at <= 0) return 0;
    at--;
    while (at > 0 && ((unsigned char)rbx_text_buf[at] & 0xc0) == 0x80) at--;
    return at;
}
static int rbx_utf8_next(int at) {
    const int n = rbx_text_len();
    if (at >= n) return n;
    at++;
    while (at < n && ((unsigned char)rbx_text_buf[at] & 0xc0) == 0x80) at++;
    return at;
}
static void rbx_text_insert(int cp) {
    char enc[4];
    int n;
    if (cp < 0x80) enc[0] = (char)cp, n = 1;
    else if (cp < 0x800) enc[0] = (char)(0xc0 | (cp >> 6)), enc[1] = (char)(0x80 | (cp & 0x3f)), n = 2;
    else if (cp < 0x10000)
        enc[0] = (char)(0xe0 | (cp >> 12)), enc[1] = (char)(0x80 | ((cp >> 6) & 0x3f)),
        enc[2] = (char)(0x80 | (cp & 0x3f)), n = 3;
    else
        enc[0] = (char)(0xf0 | (cp >> 18)), enc[1] = (char)(0x80 | ((cp >> 12) & 0x3f)),
        enc[2] = (char)(0x80 | ((cp >> 6) & 0x3f)), enc[3] = (char)(0x80 | (cp & 0x3f)), n = 4;
    const int len = rbx_text_len();
    if (len + n >= (int)sizeof(rbx_text_buf)) return; // (the box's limit)
    memmove(rbx_text_buf + rbx_text_caret + n, rbx_text_buf + rbx_text_caret,
            (size_t)(len - rbx_text_caret + 1));
    memcpy(rbx_text_buf + rbx_text_caret, enc, (size_t)n);
    rbx_text_caret += n;
    rbx_text_dirty = 1;
}
// 1: the text box took this key (so the engine's key input does not see it too)
static int rbx_text_key(int keycode, int repeat) {
    (void)repeat;
    if (!rbx_text_edit) return 0;
    if (rbx_text_enter || rbx_text_esc) return 1; // it is closing: no more edits
    const int len = rbx_text_len();
    switch (keycode) {
    case 67: // DEL (backspace)
        if (rbx_text_caret > 0) {
            const int p = rbx_utf8_prev(rbx_text_caret);
            memmove(rbx_text_buf + p, rbx_text_buf + rbx_text_caret, (size_t)(len - rbx_text_caret + 1));
            rbx_text_caret = p;
            rbx_text_dirty = 1;
        }
        return 1;
    case 112: { // FORWARD_DEL
        const int next = rbx_utf8_next(rbx_text_caret);
        if (next > rbx_text_caret) {
            memmove(rbx_text_buf + rbx_text_caret, rbx_text_buf + next, (size_t)(len - next + 1));
            rbx_text_dirty = 1;
        }
        return 1;
    }
    case 21: rbx_text_caret = rbx_utf8_prev(rbx_text_caret); return 1; // DPAD_LEFT
    case 22: rbx_text_caret = rbx_utf8_next(rbx_text_caret); return 1; // DPAD_RIGHT
    case 122: rbx_text_caret = 0; return 1;                            // MOVE_HOME
    case 123: rbx_text_caret = len; return 1;                          // MOVE_END
    case 19: case 20: case 92: case 93: return 1;                      // up / down / page up / page down: one line
    case 66: case 160: rbx_text_enter = 1; return 1;                   // Enter: the final text
    case 111: rbx_text_esc = 1; return 1;                              // Escape: closed without it
    default: break;
    }
    if (rbx_key_meta() & (0x02 | 0x1000 | 0x10000)) return 0; // Alt / Ctrl / Meta: the app's shortcut
    const int cp = java_key_unicode(keycode, rbx_key_meta());
    if (cp >= 32 && cp != 127) { // printable (a held key repeats too: Android's framework does)
        rbx_text_insert(cp);
        return 1;
    }
    return 0;
}
static void rbx_text_open(long long handle, const char *initial) {
    rbx_text_handle = handle;
    snprintf(rbx_text_buf, sizeof(rbx_text_buf), "%s", initial ? initial : "");
    rbx_text_caret = rbx_text_len();
    rbx_text_dirty = rbx_text_enter = rbx_text_esc = 0;
    rbx_text_edit = 1;
    // a movement key held as the box opened is the text's now: the main loop lets the stick go
    __atomic_store_n(&rbx_text_keys_go, 1, __ATOMIC_RELEASE);
    droid_log("keyboard: the physical keyboard edits the text box (%d character(s))", rbx_text_caret);
}
static void rbx_text_close(void) {
    rbx_text_edit = 0;
    // (the buffer and the caret stay: the main loop may still be sending them; rbx_text_open
    // resets them for the next box)
    memset(rbx_key_text, 0, sizeof(rbx_key_text));
}
static void rbx_text_send(int final) { // 0: as typed, 1: Enter (final), 2: Escape (cancelled)
    typedef void (*pass_fn)(void *, void *, int64_t, void *, int32_t, int32_t);
    typedef void (*one_fn)(void *, void *, int64_t);
    typedef void (*sync_fn)(void *, void *, void *, int32_t);
    // (a copy: hideKeyboard may close the box on the engine's thread while this runs)
    char text[sizeof(rbx_text_buf)];
    memcpy(text, rbx_text_buf, sizeof(text));
    const int caret = rbx_text_caret;
    pass_fn pass = (pass_fn)exported("Java_com_roblox_engine_jni_NativeGLInterface_nativePassText");
    one_fn ret = (one_fn)exported("Java_com_roblox_engine_jni_NativeGLInterface_nativeReturnPressedFromOnScreenKeyboard");
    one_fn rel = (one_fn)exported("Java_com_roblox_engine_jni_NativeGLInterface_nativeReleaseFocus");
    sync_fn sync = (sync_fn)exported("Java_com_roblox_engine_jni_NativeGLInterface_syncTextboxTextAndCursorPosition2");
    void *cenv = env;
    void *cls = strdup("com/roblox/engine/jni/NativeGLInterface");
    int chars = 0;
    for (int i = 0; i < caret && text[i]; i++) chars += ((unsigned char)text[i] & 0xc0) != 0x80;
    if (final == 2) {
        if (rel) rel(cenv, cls, rbx_text_handle);
        droid_log("keyboard: closed without text (Escape)");
        return;
    }
    if (!pass) return;
    void *s = jni->NewStringUTF(&jni, text);
    if (sync) sync(cenv, cls, s, chars);
    pass(cenv, cls, rbx_text_handle, s, 0, chars); // as the user typed it
    if (final) {
        if (ret) ret(cenv, cls, rbx_text_handle);             // Enter (RbxKeyboard$b.onEditorAction)
        pass(cenv, cls, rbx_text_handle, s, 1, chars);        // the final text
        droid_log("keyboard: the text box got its %d character(s)", chars);
    }
    memset(text, 0, sizeof(text));
}
static void rbx_kb_open_pending(void) {
    if (!rbx_kb_pend || rbx_kb_stale) return;
    const long long h = rbx_kb_pend;
    rbx_kb_pend = 0;
    rbx_keyboard_open(h, rbx_kb_pend_init);
}
static void rbx_text_poll(void) {
    if (!rbx_text_edit) return;
    if (rbx_text_esc || rbx_text_enter) {
        rbx_text_send(rbx_text_esc ? 2 : 1);
        rbx_text_close();
        rbx_text_focus = 0;
        rbx_kb_busy = 0;
        rbx_kb_open_pending();
        return;
    }
    if (!rbx_text_dirty) return;
    rbx_text_dirty = 0;
    rbx_text_send(0);
}
// on the host's main loop thread: the answer to Roblox, as its Java keyboard does (RbxKeyboard.k + a + b)
static void rbx_kb_poll(void) {
    if (__atomic_exchange_n(&rbx_text_keys_go, 0, __ATOMIC_ACQ_REL)) { // a text box opened: keys to it
        rbx_kb_game_release();
        rbx_kb_pad_release();
    }
    rbx_text_poll();
    if (!rbx_kb_ready) return;
    rbx_kb_ready = 0;
    typedef void (*pass_fn)(void *, void *, int64_t, void *, int32_t, int32_t);
    typedef void (*one_fn)(void *, void *, int64_t);
    typedef void (*sync_fn)(void *, void *, void *, int32_t);
    void *cenv = env;
    void *cls = strdup("com/roblox/engine/jni/NativeGLInterface");
    pass_fn pass = (pass_fn)exported("Java_com_roblox_engine_jni_NativeGLInterface_nativePassText");
    one_fn ret = (one_fn)exported("Java_com_roblox_engine_jni_NativeGLInterface_nativeReturnPressedFromOnScreenKeyboard");
    one_fn rel = (one_fn)exported("Java_com_roblox_engine_jni_NativeGLInterface_nativeReleaseFocus");
    sync_fn sync = (sync_fn)exported("Java_com_roblox_engine_jni_NativeGLInterface_syncTextboxTextAndCursorPosition2");
    if (rbx_kb_stale) {
        droid_log("keyboard: the text box was gone (hideKeyboard): the answer dropped");
    } else if (rbx_kb_k == 1 && pass) {
        int chars = 0;
        for (const unsigned char *p = (const unsigned char *)rbx_kb_text; *p; p++) chars += (*p & 0xC0) != 0x80;
        void *s = jni->NewStringUTF(&jni, rbx_kb_text);
        if (sync) sync(cenv, cls, s, chars);
        pass(cenv, cls, rbx_kb_handle, s, 0, chars);   // as the user typed it
        if (ret) ret(cenv, cls, rbx_kb_handle);         // Enter (RbxKeyboard$b.onEditorAction)
        pass(cenv, cls, rbx_kb_handle, s, 1, chars);   // the final text
        droid_log("keyboard: %d character(s) given to Roblox's text box", chars);
    } else {
        if (rel) rel(cenv, cls, rbx_kb_handle);         // cancelled: the box loses its focus
        droid_log("keyboard: closed without text (%d)", rbx_kb_k);
    }
    memset(rbx_kb_text, 0, sizeof(rbx_kb_text));
    rbx_kb_busy = 0;
    rbx_kb_open_pending(); // another text box asked while this one was answered: its keyboard now
}
void rbx_keyboard_hidden(void) { // from java_layer.c: NativeGLJavaInterface.hideKeyboard
    if (rbx_text_edit) { // the app closed the box itself (a game script, a new UI): not the keyboard's answer
        rbx_text_close();
        rbx_kb_busy = 0;
    }
    rbx_kb_stale = 1;
    rbx_kb_pend = 0;
    rbx_text_focus = 0; // the keys are the app's again
}
void rbx_keyboard_open(long long handle, const char *initial) { // from java_layer.c: NativeGLJavaInterface.showKeyboard
    if (!rbx_text_focus) {
        rbx_text_focus = 1;
    }
    if (__sync_lock_test_and_set(&rbx_kb_busy, 1)) { // one at a time (the engine shows it again at once)
        if (handle != rbx_kb_cur) { // another text box: after this one
            rbx_kb_pend = handle;
            snprintf(rbx_kb_pend_init, sizeof(rbx_kb_pend_init), "%s", initial ? initial : "");
        }
        return;
    }
    rbx_kb_cur = handle;
    // A physical keyboard edits the box itself (typing works in every text box and every game);
    // without one, the console's IME dialog types it, as before (and if neither, the box stays
    // empty rather than closing at once).
    if (ps5_input_keyboard_count() > 0 || !droid_keyboard_available()) {
        rbx_kb_stale = 0;
        rbx_text_open(handle, initial);
        return;
    }
    rbx_kb_job *j = calloc(1, sizeof(*j));
    pthread_t t;
    if (!j) { rbx_kb_busy = 0; return; }
    rbx_kb_stale = 0;
    j->handle = handle;
    snprintf(j->initial, sizeof(j->initial), "%s", initial ? initial : "");
    droid_log("keyboard: Roblox shows its keyboard for a text box (%zu character(s) of text already there)", strlen(j->initial));
    if (pthread_create(&t, NULL, rbx_kb_run, j) == 0) pthread_detach(t);
    else { free(j); rbx_kb_busy = 0; }
}

// ---- sign-in without Android's WebView: the console's browser confirms Quick Sign-in's code -------------------
static void *rbx_browser_run(void *arg) {
    (void)arg;
#ifndef DROID_PC
    int sceSystemServiceLaunchWebBrowser(const char *uri, void *param);
    extern int droid_import_missing(const char *name); // app_main.c
    if (!droid_import_missing("sceSystemServiceLaunchWebBrowser")) {
        const int rc = sceSystemServiceLaunchWebBrowser("https://www.roblox.com/crossdevicelogin/ConfirmCode", NULL);
        droid_log("roblox: the console's browser opened on Roblox's code-confirmation page -> %#x", (unsigned)rc);
    } else {
        droid_log("roblox: no console browser here");
    }
#endif
    return NULL;
}
static void rbx_open_signin_browser(void) {
    static int64_t last;
    const int64_t t = now_ms_i();
    if (last && t - last < 8000) return; // (a double press)
    last = t;
    pthread_t th;
    if (pthread_create(&th, NULL, rbx_browser_run, NULL) == 0) pthread_detach(th);
}
void rbx_signin_hint(int challenge) { // from android_shim.c: Roblox's own log said which page the app is on
    static int64_t last;
    const int64_t t = now_ms_i();
    if (last && t - last < 25000) return;
    last = t;
    droid_show(challenge
                   ? "Roblox asks for a captcha that this console cannot show here. Go back, choose Quick Sign-in, then press TRIANGLE: the console's browser opens Roblox's code page (password and captcha work there); type the code the TV shows"
                   : "Roblox sign-in: choose Quick Sign-in, then press TRIANGLE to open Roblox's code page in the console's browser (log in there, captcha included) and type the code the TV shows");
}

// ---- the session (cookies) kept between launches ------------------------------------------------------------
void rbx_user_snapshot(long long *id, char *name, size_t nl, char *disp, size_t dl); // java_layer.c
void rbx_user_restore(long long id, const char *name, const char *disp);
static int64_t rbx_session_at, rbx_session_last;
static volatile int rbx_session_state; // 1: save soon, 2: forget
void rbx_session_mark(int logged_in) { rbx_session_state = logged_in ? 1 : 2; }
static void rbx_session_file(char *out, size_t n) { snprintf(out, n, "%s/rbx_session.dat", game_data_dir); }
// the jar in Netscape format (nativeGetCookiesInNetscapeFormat): per cookie its name, domain, path, secure / subdomain flags,
// expiry and the value's LENGTH to the log, never the value
static void rbx_cookie_hosts(const char *when) {
    typedef void *(*get_fn)(void *, void *, void *);
    get_fn get = (get_fn)exported("Java_com_roblox_engine_jni_NativeSettingsInterface_nativeGetCookiesForDomain");
    if (!get) return;
    static const char *const hosts[] = { "users.roblox.com", "apis.roblox.com", "www.roblox.com", "roblox.com", ".roblox.com", "https://users.roblox.com/", NULL };
    for (int h = 0; hosts[h]; h++) {
        void *r = get(env, strdup("com/roblox/engine/jni/NativeSettingsInterface"), jni->NewStringUTF(&jni, hosts[h]));
        const char *c = r ? jni->GetStringUTFChars(&jni, r, NULL) : NULL;
        char names[400] = "";
        int n = 0;
        if (c) {
            char *copy = strdup(c), *save = NULL;
            for (char *line = strtok_r(copy, ";\n\r", &save); line; line = strtok_r(NULL, ";\n\r", &save)) {
                while (*line == ' ') line++;
                char *f[8] = { 0 };
                int k = 0;
                for (char *p = line; k < 7;) { // the name is the 6th column (Netscape entries)
                    f[k++] = p;
                    char *tb = strchr(p, '\t');
                    if (!tb) break;
                    *tb = 0;
                    p = tb + 1;
                }
                const char *nm = k >= 6 ? f[5] : "(?)";
                if (strlen(names) + strlen(nm) + 2 < sizeof(names)) { strcat(names, nm); strcat(names, " "); }
                n++;
            }
            free(copy);
        }
        droid_log("roblox: cookies for %s (%s): %d, %zu characters, names: %s", hosts[h], when, n, c ? strlen(c) : (size_t)0, names);
    }
}
// the jar's lines (domain, flag, path, secure, expiry, name, value) as the Java app hands them to the engine: "name=value; name=value"
static void rbx_netscape_to_header(const char *in, char *out, size_t cap) {
    out[0] = 0;
    size_t len = 0;
    char *copy = strdup(in), *save = NULL;
    for (char *line = strtok_r(copy, ";\n\r", &save); line; line = strtok_r(NULL, ";\n\r", &save)) {
        while (*line == ' ') line++;
        char *f[8] = { 0 };
        int k = 0;
        for (char *p = line; k < 7;) {
            f[k++] = p;
            char *tb = strchr(p, '\t');
            if (!tb) break;
            *tb = 0;
            p = tb + 1;
        }
        if (k < 7 || !f[5][0]) continue;
        const int w = snprintf(out + len, cap - len, "%s%s=%s", len ? "; " : "", f[5], f[6]);
        if (w < 0 || (size_t)w >= cap - len) break;
        len += (size_t)w;
    }
    free(copy);
}
static void rbx_cookie_test(void) {
    typedef void (*set_fn)(void *, void *, void *, void *);
    set_fn set = (set_fn)exported("Java_com_roblox_engine_jni_NativeSettingsInterface_nativeSetMultipleCookies");
    if (!set) return;
    static const char *const forms[] = { "https://www.roblox.com/", "https://www.roblox.com", "https://roblox.com/", ".roblox.com", "www.roblox.com", NULL };
    for (int f = 0; forms[f]; f++) {
        char one[64];
        snprintf(one, sizeof(one), "zdummy%d=v%d; zdummyb%d=w%d", f, f, f, f);
        set(env, strdup("com/roblox/engine/jni/NativeSettingsInterface"), jni->NewStringUTF(&jni, forms[f]), jni->NewStringUTF(&jni, one));
        droid_log("roblox: cookie test: set with the url form %d (%s)", f, forms[f]);
    }
    rbx_cookie_hosts("test");
    typedef void *(*get_fn)(void *, void *, void *);
    get_fn get = (get_fn)exported("Java_com_roblox_engine_jni_NativeSettingsInterface_nativeGetCookiesForDomain");
    void *r = get ? get(env, strdup("com/roblox/engine/jni/NativeSettingsInterface"), jni->NewStringUTF(&jni, ".roblox.com")) : NULL;
    const char *c = r ? jni->GetStringUTFChars(&jni, r, NULL) : NULL;
    if (c) {
        static char hdr[4096];
        rbx_netscape_to_header(c, hdr, sizeof(hdr));
        int pairs = hdr[0] != 0;
        for (const char *q = hdr; *q; q++) pairs += *q == ';';
        droid_log("roblox: cookie test: the jar's %zu characters became a header line of %zu characters, %d cookies", strlen(c), strlen(hdr), pairs);
        for (char *q = hdr; *q; q++) // a renamed copy: zdummy -> ztrip
            if (!strncmp(q, "zdummy", 6)) memcpy(q, "ztrip_", 6);
        set(env, strdup("com/roblox/engine/jni/NativeSettingsInterface"), jni->NewStringUTF(&jni, "https://www.roblox.com/"), jni->NewStringUTF(&jni, hdr));
        rbx_cookie_hosts("after the round trip");
    }
}
static void rbx_cookie_report(const char *when) {
    rbx_cookie_hosts(when);
    typedef void *(*get_fn)(void *, void *, void *);
    get_fn get = (get_fn)exported("Java_com_roblox_engine_jni_NativeSettingsInterface_nativeGetCookiesInNetscapeFormat");
    if (!get) return;
    void *r = get(env, strdup("com/roblox/engine/jni/NativeSettingsInterface"), jni->NewStringUTF(&jni, "https://www.roblox.com"));
    const char *c = r ? jni->GetStringUTFChars(&jni, r, NULL) : NULL;
    droid_log("roblox: cookie jar (%s): %zu characters", when, c ? strlen(c) : (size_t)0);
    if (!c) return;
    char *copy = strdup(c), *save = NULL;
    int n = 0;
    for (char *line = strtok_r(copy, "\n", &save); line && n < 24; line = strtok_r(NULL, "\n", &save), n++) {
        char *f[8] = { 0 };
        int k = 0;
        for (char *p = line; k < 7; k++) {
            f[k] = p;
            char *t = strchr(p, '\t');
            if (!t) break;
            *t = 0;
            p = t + 1;
        }
        if (k >= 6)
            droid_log("roblox: cookie: name %s domain %s subdomains %s path %s secure %s expires %s value %zu chars", f[5], f[0], f[1], f[2], f[3],
                      f[4], f[6] ? strlen(f[6]) : (size_t)0);
        else
            droid_log("roblox: cookie line of %zu characters in %d fields", strlen(line), k + 1);
    }
    free(copy);
}
static void rbx_session_save(void) {
    rbx_cookie_report("before the save");
    typedef void *(*get_fn)(void *, void *, void *);
    get_fn get = (get_fn)exported("Java_com_roblox_engine_jni_NativeSettingsInterface_nativeGetCookiesForDomain");
    if (!get) return;
    void *cls = strdup("com/roblox/engine/jni/NativeSettingsInterface");
    static const char *const doms[] = { ".roblox.com", "roblox.com", "www.roblox.com", "https://www.roblox.com", NULL };
    static char best[12288];
    char lens[96] = "";
    best[0] = 0;
    for (int d = 0; doms[d]; d++) {
        void *r = get(env, cls, jni->NewStringUTF(&jni, doms[d]));
        const char *c = r ? jni->GetStringUTFChars(&jni, r, NULL) : NULL;
        const size_t l = c ? strlen(c) : 0;
        char t[24];
        snprintf(t, sizeof(t), " %zu", l);
        strncat(lens, t, sizeof(lens) - strlen(lens) - 1);
        if (c && l > strlen(best) && l < sizeof(best)) snprintf(best, sizeof(best), "%s", c);
    }
    long long id;
    char name[96], disp[96], path[512];
    rbx_user_snapshot(&id, name, sizeof(name), disp, sizeof(disp));
    rbx_session_file(path, sizeof(path));
    if (!best[0]) {
        droid_log("roblox: session: no cookies to keep (lengths by domain:%s)", lens);
        return;
    }
    static char header[12288];
    rbx_netscape_to_header(best, header, sizeof(header));
    snprintf(best, sizeof(best), "%s", header);
    memset(header, 0, sizeof(header));
    if (!best[0]) {
        droid_log("roblox: session: the jar has no cookie lines to keep");
        return;
    }
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd >= 0) {
        char head[400];
        int hn = snprintf(head, sizeof(head), "%lld\n%s\n%s\n", id, name, disp);
        if (write(fd, head, (size_t)hn) < 0 || write(fd, best, strlen(best)) < 0) droid_log("roblox: session: write failed");
        close(fd);
    }
    droid_log("roblox: session kept: %zu characters of cookies (lengths by domain:%s)", strlen(best), lens);
    memset(best, 0, sizeof(best));
}
static void rbx_session_restore(void) {
    char path[512];
    rbx_session_file(path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (!f) return;
    static char cookies[12288];
    char l1[64] = "", name[96] = "", disp[96] = "";
    if (fgets(l1, sizeof(l1), f) && fgets(name, sizeof(name), f) && fgets(disp, sizeof(disp), f) &&
        fgets(cookies, sizeof(cookies), f)) {
        name[strcspn(name, "\r\n")] = 0;
        disp[strcspn(disp, "\r\n")] = 0;
        cookies[strcspn(cookies, "\r\n")] = 0;
        typedef void (*set_fn)(void *, void *, void *, void *);
        set_fn set = (set_fn)exported("Java_com_roblox_engine_jni_NativeSettingsInterface_nativeSetMultipleCookies");
        if (set && cookies[0]) {
            // as the Java app: bh.b1.g() = "https://" + "www.roblox.com/", the WebView's "name=value; name=value"
            set(env, strdup("com/roblox/engine/jni/NativeSettingsInterface"), jni->NewStringUTF(&jni, "https://www.roblox.com/"),
                jni->NewStringUTF(&jni, cookies));
            rbx_user_restore(strtoll(l1, NULL, 10), name, disp);
            droid_log("roblox: session restored: %zu characters of cookies given to the engine", strlen(cookies));
            rbx_cookie_report("after the restore");
            {   // what the engine's jar holds now (its length only)
                typedef void *(*get_fn)(void *, void *, void *);
                get_fn get = (get_fn)exported("Java_com_roblox_engine_jni_NativeSettingsInterface_nativeGetCookiesForDomain");
                void *r = get ? get(env, strdup("com/roblox/engine/jni/NativeSettingsInterface"), jni->NewStringUTF(&jni, ".roblox.com")) : NULL;
                const char *c = r ? jni->GetStringUTFChars(&jni, r, NULL) : NULL;
                droid_log("roblox: the engine's cookie jar holds %zu characters after the restore", c ? strlen(c) : (size_t)0);
            }
        }
    }
    memset(cookies, 0, sizeof(cookies));
    fclose(f);
}
static void rbx_session_poll(void) {
    const int64_t t = now_ms_i();
    if (rbx_session_state == 1) {
        rbx_session_state = 0;
        rbx_session_at = t + 2500; // (the login's answer has set its cookies by then)
    } else if (rbx_session_state == 2) {
        char path[512];
        rbx_session_state = 0;
        rbx_session_at = rbx_session_last = 0;
        rbx_session_file(path, sizeof(path));
        unlink(path);
        droid_log("roblox: session forgotten");
    }
    if (rbx_session_at && t >= rbx_session_at) {
        rbx_session_at = 0;
        rbx_session_last = t;
        rbx_session_save();
    } else if (rbx_session_last && t - rbx_session_last > 120000) { // (the cookies change: again every 2 minutes)
        rbx_session_last = t;
        rbx_session_save();
    }
}

static void rbx_boot(void *env_, void *surface_, void *(*exp)(const char *)) {
    typedef int32_t (*settings_fn)(void *, void *, void *, void *, void *);
    typedef void (*v0_fn)(void *, void *);
    typedef void (*v1_fn)(void *, void *, void *);
    void *cls = strdup("com/roblox/engine/jni/NativeGLInterface");
    ga_surface_obj = surface_;
    rbx_in_cls = strdup("com/roblox/engine/jni/NativeInputInterface");
    rbx_in_key_cls = strdup("com/roblox/engine/jni/NativeGLInterface");
    rbx_in_touch_fn = (uint64_t)(uintptr_t)so_sym(game, "Java_com_roblox_engine_jni_NativeInputInterface_nativePassInput");
    rbx_in_mmove_fn = (uint64_t)(uintptr_t)so_sym(game, "Java_com_roblox_engine_jni_NativeInputInterface_nativePassMouseMove");
    rbx_in_mbtn_fn = (uint64_t)(uintptr_t)so_sym(game, "Java_com_roblox_engine_jni_NativeInputInterface_nativePassMouseButton");
    rbx_in_wheel_fn = (uint64_t)(uintptr_t)so_sym(game, "Java_com_roblox_engine_jni_NativeInputInterface_nativePassMouseWheel");
    rbx_in_key_fn = (uint64_t)(uintptr_t)so_sym(game, "Java_com_roblox_engine_jni_NativeGLInterface_nativePassKeyEvent");
    droid_log("roblox: input natives nativePassInput %s, nativePassMouseMove %s, nativePassMouseButton %s, "
              "nativePassMouseWheel %s, nativePassKeyEvent %s",
              rbx_in_touch_fn ? "found" : "MISSING", rbx_in_mmove_fn ? "found" : "MISSING",
              rbx_in_mbtn_fn ? "found" : "MISSING", rbx_in_wheel_fn ? "found" : "MISSING",
              rbx_in_key_fn ? "found" : "MISSING");
    char *json = rbx_client_settings();
    settings_fn init_settings = (settings_fn)exp("Java_com_roblox_engine_jni_NativeGLInterface_nativeInitClientSettings");
    if (json && init_settings) {
        int32_t r = init_settings(env_, cls, jni->NewStringUTF(&jni, json), NULL, jni->NewStringUTF(&jni, "GoogleAndroidApp"));
        droid_log("roblox: nativeInitClientSettings -> %d", r);
    }
    free(json);
    {
        void *java_rbx_empty_list(void);
        v1_fn prev_exit = (v1_fn)exp("Java_com_roblox_engine_jni_NativeGLInterface_nativeSetAppPreviousExitReasons");
        v1_fn post_settings = (v1_fn)exp("Java_com_roblox_engine_jni_NativeGLInterface_nativePostClientSettingsLoadedInitialization3");
        if (prev_exit) prev_exit(env_, cls, java_rbx_empty_list());
        droid_log("roblox: nativeSetAppPreviousExitReasons(empty) %s", prev_exit ? "done" : "MISSING");
        if (post_settings) post_settings(env_, cls, java_rbx_empty_list());
        droid_log("roblox: nativePostClientSettingsLoadedInitialization3(empty) %s", post_settings ? "done" : "MISSING");
    }
    v0_fn global_init = (v0_fn)exp("Java_com_roblox_engine_jni_NativeGLInterface_nativeGameGlobalInit");
    v0_fn adapter_init = (v0_fn)exp("Java_com_roblox_engine_jni_NativeGLInterface_nativeUpdateAdapterInit");
    v1_fn init_params = (v1_fn)exp("Java_com_roblox_engine_jni_NativeGLInterface_nativeAppBridgeV2InitWithParams");
    v1_fn start_app = (v1_fn)exp("Java_com_roblox_engine_jni_NativeGLInterface_nativeAppBridgeV2StartAppWithParams");
    v0_fn start_lua = (v0_fn)exp("Java_com_roblox_engine_jni_NativeGLInterface_nativeAppBridgeStartLuaAppDM");
    if (global_init) global_init(env_, cls);
    droid_log("roblox: nativeGameGlobalInit done");
    if (adapter_init) adapter_init(env_, cls);
    droid_log("roblox: nativeUpdateAdapterInit done");
    if (init_params) init_params(env_, cls, strdup("com/roblox/engine/jni/autovalue/InitParams"));
    droid_log("roblox: nativeAppBridgeV2InitWithParams done");
    {   // NativeHelper.t0 / onDisplayChanged: the display's refresh rate (the engine paces its frames by it; 0 = never)
        void *fn = so_sym(game, "Java_com_roblox_engine_jni_NativeGLInterface_nativePassCurrentDisplayRefreshRate");
        if (fn) {
            uint64_t x[2] = { (uint64_t)(uintptr_t)env_, (uint64_t)(uintptr_t)cls };
            float f[1] = { 60.0f };
            int ok = 0;
            arm_call_full((uint64_t)(uintptr_t)fn, x, 2, f, 1, NULL, 0, &ok);
            droid_log("roblox: nativePassCurrentDisplayRefreshRate(60) %s", ok ? "done" : "failed");
        }
    }
    typedef void (*bg_fn)(void *, void *, int32_t, void *);
    bg_fn set_bg = (bg_fn)exp("Java_com_roblox_engine_jni_NativeGLInterface_setTaskSchedulerBackgroundMode");
    if (set_bg) set_bg(env_, cls, 0, jni->NewStringUTF(&jni, "ASMA.start")); // ei/f.z(): the engine's scheduler runs
    droid_log("roblox: task scheduler out of background mode");
    if (start_app) start_app(env_, cls, strdup("com/roblox/engine/jni/autovalue/StartAppParams"));
    droid_log("roblox: nativeAppBridgeV2StartAppWithParams done");
    if (start_lua) start_lua(env_, cls);
    droid_log("roblox: nativeAppBridgeStartLuaAppDM done");
    {   // ei/f.I: the window handle and its size (what GameActivity's surfaceChanged gives the app shell)
        typedef void (*upd_fn)(void *, void *, void *, void *);
        void *java_rbx_platform_params(void);
        upd_fn upd = (upd_fn)exp("Java_com_roblox_engine_jni_NativeGLInterface_nativeAppBridgeV2UpdateSurfaceAppWithPlatformParams");
        if (upd) upd(env_, cls, surface_, java_rbx_platform_params());
        droid_log("roblox: nativeAppBridgeV2UpdateSurfaceAppWithPlatformParams done");
    }
}

void gameactivity_run(so_module *mod, void (*poll)(void (*)(const droid_input_event *))) {
    game = mod;
    env = mod->arm64 ? arm_jni_env() : (void *)&jni;
    void *vm = mod->arm64 ? arm_java_vm() : (void *)&jvm;
    mkdir(APP0 "/data", 0777);
    // System.loadLibrary: JNI_OnLoad first (GameActivity and King register their natives there)
    void *onload = so_sym(mod, "JNI_OnLoad");
    if (onload) {
        typedef jint (*onload_fn)(void *, void *);
        void *fn = mod->arm64 ? arm_callback((uint64_t)onload) : onload;
        droid_log("gameactivity: JNI_OnLoad = %#x", ((onload_fn)fn)(vm, NULL));
    }
    const int roblox = so_sym(mod, RBX "nativeSetAssetPath") != NULL;
    if (roblox) {
        extern int droid_tool(const char *name); // game_settings.c
        rbx_gp_mode = !droid_tool("RbxCursorPad");
        droid_log("roblox: the pad starts as a %s (hold the touchpad click 0.6 s to switch)", rbx_gp_mode ? "gamepad" : "cursor");
    }
    void *activity = strdup(roblox ? "com/roblox/client/startup/MainGameActivity" : "com/king/candycrushsaga/CandyCrushSagaActivity");
    if (roblox) {
        // MainGameActivity before GameActivity.onCreate: the assets' folder, the flag cache switch, the
        // start parameters (InitParams: its getters are answered by the Java layer; unknown ones 0 / null)
        snprintf(rbx_assets, sizeof(rbx_assets), "%s/app_assets", game_dir);
        mkdir(rbx_assets, 0777);
        apk_each("assets/", rbx_unpack_one, NULL);
        droid_log("roblox: assets in %s (%d files, %d failed)", rbx_assets, rbx_files, rbx_failed);
        {   // Application.onCreate's native settings (bh/b1.X0 / U0 / V0 of the app's dex)
            void *scls = strdup("com/roblox/engine/jni/NativeSettingsInterface");
            typedef void (*s1_fn)(void *, void *, void *);
            typedef void (*s2_fn)(void *, void *, void *, void *);
            typedef void (*sl_fn)(void *, void *, void *, int64_t);
            typedef void (*s0_fn)(void *, void *);
            char cdir[420], fdir[420];
            // (the data folder: out of the app's folder, which an update of the app replaces)
            snprintf(cdir, sizeof(cdir), "%s/cache", game_data_dir);
            snprintf(fdir, sizeof(fdir), "%s/files", game_data_dir);
            mkdir(cdir, 0777);
            mkdir(fdir, 0777);
#define NS(name) exported("Java_com_roblox_engine_jni_NativeSettingsInterface_" name)
            s1_fn f1;
            s2_fn f2;
            sl_fn fl;
            s0_fn f0;
            if ((f1 = (s1_fn)NS("nativeSetExceptionReasonFilename"))) f1(env, scls, jni->NewStringUTF(&jni, "exception_reason.txt"));
            if ((f2 = (s2_fn)NS("nativeSetBaseUrl")))
                f2(env, scls, jni->NewStringUTF(&jni, "https://www.roblox.com"), jni->NewStringUTF(&jni, "https://api.roblox.com"));
            if ((f1 = (s1_fn)NS("nativeSetRobloxChannel"))) f1(env, scls, jni->NewStringUTF(&jni, ""));
            if ((f1 = (s1_fn)NS("nativeOverrideChannelPlatformName"))) f1(env, scls, jni->NewStringUTF(&jni, "GoogleAndroidApp"));
            if ((f1 = (s1_fn)NS("nativeSetCacheDirectory"))) f1(env, scls, jni->NewStringUTF(&jni, cdir));
            if ((f1 = (s1_fn)NS("nativeSetFilesDirectory"))) f1(env, scls, jni->NewStringUTF(&jni, fdir));
            if ((f1 = (s1_fn)NS("nativeSetExternalDirectory"))) f1(env, scls, jni->NewStringUTF(&jni, fdir));
            if ((f2 = (s2_fn)NS("nativeSetBaseDataDirectories"))) f2(env, scls, jni->NewStringUTF(&jni, fdir), jni->NewStringUTF(&jni, ""));
            if ((f0 = (s0_fn)NS("nativeInitFastLog"))) f0(env, scls);
            { // the APK's own version (a player's file may be newer than the one this was made with)
                extern const char *droid_version_name; // app_main.c: the APK's versionName
                const char *v = droid_version_name && droid_version_name[0] ? droid_version_name : "2.748.1527";
                if ((f1 = (s1_fn)NS("nativeSetRobloxVersion"))) f1(env, scls, jni->NewStringUTF(&jni, v));
            }
            if ((fl = (sl_fn)NS("nativeSetHttpClientProxy"))) fl(env, scls, jni->NewStringUTF(&jni, ""), 0); // (http.proxyHost "", port 0)
#undef NS
            rbx_session_restore();
            droid_log("roblox: NativeSettingsInterface base url, channel, version, folders set (as Application.onCreate does)");
        }
        void *cls = strdup("com/roblox/client/startup/MainGameActivity");
        typedef void (*str_fn)(void *, void *, void *);
        typedef void (*bool_fn)(void *, void *, int32_t);
        str_fn set_path = (str_fn)exported(RBX "nativeSetAssetPath");
        bool_fn flag_cache = (bool_fn)exported(RBX "nativeEnableVersionBFlagCache");
        str_fn init_params = (str_fn)exported(RBX "nativeAppBridgeSetInitParams");
        snprintf(rbx_content, sizeof(rbx_content), "%s/content", rbx_assets);
        mkdir(rbx_content, 0777);
        if (set_path) set_path(env, cls, jni->NewStringUTF(&jni, rbx_content));
        droid_log("roblox: nativeSetAssetPath done");
        if (flag_cache) flag_cache(env, cls, 0);
        droid_log("roblox: nativeEnableVersionBFlagCache(false) done");
        {   // J2: the device's parameters first (memory, screen, build), then the InitParams
            void *java_rbx_device_params(void);
            void *ncls = strdup("com/roblox/engine/jni/NativeSettingsInterface");
            str_fn set_device = (str_fn)exported("Java_com_roblox_engine_jni_NativeSettingsInterface_nativeSetDeviceInfo");
            if (set_device) set_device(env, ncls, java_rbx_device_params());
            droid_log("roblox: nativeSetDeviceInfo done");
        }
        if (init_params) init_params(env, cls, strdup("com/roblox/engine/jni/autovalue/InitParams"));
        droid_log("roblox: nativeAppBridgeSetInitParams done");
    }
    void *assets = strdup("android/content/res/AssetManager");
    void *options = strdup("com/king/core/GameView$InitializationOptions"); // its fields read as 0: false, false
    void *native_app = strdup("com/king/core/gameactivity/NativeApplication");
    void *config = strdup("android/content/res/Configuration");
    void *surface = strdup("android/view/Surface");

    // CandyCrushSagaActivity.onCreate: PlatformProxy.createNativeInstance(this)
    typedef int64_t (*create_instance_fn)(void *, void *, void *);
    create_instance_fn create_instance = roblox ? NULL : (create_instance_fn)exported("Java_com_king_candycrushsaga_PlatformProxy_createNativeInstance");
    int64_t proxy = 0;
    if (create_instance) {
        proxy = create_instance(env, strdup("com/king/candycrushsaga/PlatformProxy"), activity);
        droid_log("gameactivity: PlatformProxy.createNativeInstance -> %#llx", (unsigned long long)proxy);
    }
    // EngineActivity.onCreateImpl: new NativeApplication().create(proxy, options, version, assets)
    typedef void (*app_create_fn)(void *, void *, int64_t, void *, void *, void *);
    app_create_fn app_create = roblox ? NULL : (app_create_fn)exported("Java_com_king_core_gameactivity_NativeApplication_create");
    if (app_create) {
        extern const char *droid_version_name; // app_main.c: the APK's versionName
        app_create(env, native_app, proxy, options, jni->NewStringUTF(&jni, droid_version_name ? droid_version_name : "1.0"),
                   assets);
        droid_log("gameactivity: NativeApplication.create done");
    }
    // GameActivity.onCreate: initializeNativeCode(filesDir, obbDir, externalFilesDir, assets, state, config)
    typedef int64_t (*init_fn)(void *, void *, void *, void *, void *, void *, void *, void *);
    init_fn init = (init_fn)exported(GA "initializeNativeCode");
    if (!init) return;
    char files[400];
    snprintf(files, sizeof(files), "%s/files", game_data_dir);
    mkdir(files, 0777);
    void *jfiles = jni->NewStringUTF(&jni, files), *jdir = jni->NewStringUTF(&jni, game_dir);
    extern int arm_big_stack_next; // arm_cpu.cpp: the app thread it starts draws (shader compiles)
    arm_big_stack_next = 1;
    const int64_t handle = init(env, activity, jfiles, jdir, jfiles, assets, NULL, config);
    arm_big_stack_next = 0;
    droid_log("gameactivity: initializeNativeCode -> %#llx", (unsigned long long)handle);
    if (!handle) return;
    // the lifecycle, as GameActivity's onStart / onResume / surfaceCreated / surfaceChanged /
    // onWindowFocusChanged pass it on
    typedef void (*h_fn)(void *, void *, int64_t);
    typedef void (*h_obj_fn)(void *, void *, int64_t, void *);
    typedef void (*h_changed_fn)(void *, void *, int64_t, void *, int32_t, int32_t, int32_t);
    typedef void (*h_bool_fn)(void *, void *, int64_t, int32_t);
    h_fn on_start = (h_fn)registered("onStartNative"), on_resume = (h_fn)registered("onResumeNative"),
         on_pause = (h_fn)registered("onPauseNative");
    h_obj_fn on_surface = (h_obj_fn)registered("onSurfaceCreatedNative");
    h_changed_fn on_changed = (h_changed_fn)registered("onSurfaceChangedNative");
    h_bool_fn on_focus = (h_bool_fn)registered("onWindowFocusChangedNative");
    ga_pause_fn = on_pause;
    ga_resume_fn = on_resume;
    ga_focus_fn = on_focus;
    ga_surface_changed_fn = on_changed;
    ga_redraw_fn = (void (*)(void *, void *, int64_t, void *))registered("onSurfaceRedrawNeededNative");
    ga_surface = surface;
    if (on_start) on_start(env, activity, handle);
    if (on_resume) on_resume(env, activity, handle);
    droid_window *w = activity_window();
    if (w && w->width > 0 && w->height > 0) ga_surface_w = w->width, ga_surface_h = w->height;
    if (on_surface) on_surface(env, activity, handle, surface);
    if (on_changed) on_changed(env, activity, handle, surface, 1, w ? w->width : 1920, w ? w->height : 1080); // RGBA_8888
    if (on_focus) on_focus(env, activity, handle, 1);
    droid_log("gameactivity: started, resumed, surface %dx%d, focus: the game's thread runs it",
              w ? w->width : 1920, w ? w->height : 1080);
    if (roblox) rbx_boot(env, surface, exported);
    if (roblox) ps5_input_open(); // the console's keyboard and mouse, beside the pad
    ga_activity = activity;
    ga_handle = handle;
    touch_fn = guest_of(registered("onTouchEventNative"));
    // GameActivity's key entry points: the same ones Roblox's GamepadService and text boxes
    // listen on (its Java MainGameActivity passes every KeyEvent to them).
    ga_key_down_fn = guest_of(registered("onKeyDownNative"));
    ga_key_up_fn = guest_of(registered("onKeyUpNative"));
    // A phone shows its soft keyboard only with a real one attached; InputDevice.getDeviceIds
    // lists the console's keyboard only once its module answered.
    java_input_keyboard_present(ps5_input_keyboard_count() > 0);
    // the touches, 120 times a second; a thread report 20 s in (tools.txt "RbxThreads": all of them)
    for (int s = 1;; s++) {
        sceKernelUsleep(1000000 / 120);
        if (poll) poll(ga_input);
        cursor_tick();
        if (roblox) rbx_phys_poll();
        if (roblox) rbx_lua_app_tick();
        tap_tick(s % 30 == 0);
        if (roblox) rbx_kb_poll();
        if (roblox) rbx_session_poll();
        if (roblox && s > 120 * 20 && s < 120 * 30 && s % 4 == 0 && droid_tool("RbxJiggle")) { // does input make it draw?
            static int ph;
            ph ^= 1;
            rbx_mouse_move(700.0f + 3 * ph, 700.0f, ph ? 3.0f : -3.0f, 0);
        }
        if (roblox && s == 120 * 14 && droid_tool("RbxCookieTest")) rbx_cookie_test();
        if (roblox && droid_tool("RbxPadTest") && s >= 120 * 20 && s <= 120 * 30 + 1) {
            droid_input_event t;
            memset(&t, 0, sizeof(t));
            if (s == 120 * 20) { t.type = 1; t.keycode = 96; t.action = 0; ga_input(&t); }
            if (s == 120 * 20 + 24) { t.type = 1; t.keycode = 96; t.action = 1; ga_input(&t); }
            if (s == 120 * 22) { t.type = 2; t.axes[0] = 0.8f; t.axes[1] = -0.5f; t.axes[18] = 1.0f; ga_input(&t); }
            if (s == 120 * 24) { t.type = 2; ga_input(&t); }
            if (s == 120 * 26) { t.type = 1; t.keycode = 109; t.action = 0; ga_input(&t); }
            if (s == 120 * 26 + 12) { t.type = 1; t.keycode = 109; t.action = 1; ga_input(&t); }
            if (s == 120 * 28) { t.type = 1; t.keycode = 97; t.action = 0; ga_input(&t); }
            if (s == 120 * 28 + 12) { t.type = 1; t.keycode = 97; t.action = 1; ga_input(&t); }
        }
        if (roblox && s > 120 * 16 && s < 120 * 26 && droid_tool("RbxCursorSweep")) {
            extern float droid_cursor_x, droid_cursor_y;
            droid_cursor_x = 300.0f + (float)((s * 5) % 1200);
            droid_cursor_y = 800.0f;
            cursor_used_ms = now_ms_i();
        }
        if (roblox && droid_tool("RbxAutoTap")) { // a tap on "Sign In" (960,518) at 36 s in
            if (s == 120 * 36) touch(0, 1, 960, 518);
            if (s == 120 * 36 + 18) touch(0, 0, 960, 518);
            if (s == 120 * 44) touch(0, 1, 960, 430);
            if (s == 120 * 44 + 18) touch(0, 0, 960, 430);
            if (droid_tool("RbxAutoTapQuick")) {
                if (s == 120 * 48) touch(0, 1, 960, 648);
                if (s == 120 * 48 + 18) touch(0, 0, 960, 648);
            }
        }
        if (roblox && s == 120 * 25 && droid_tool("RbxResend")) { // 25 s in (extern int droid_tool: game_settings.c)
            if (on_changed) on_changed(env, activity, handle, surface, 1, w ? w->width : 1920, w ? w->height : 1080);
            if (on_focus) on_focus(env, activity, handle, 1);
            if (on_resume) on_resume(env, activity, handle);
            droid_log("roblox: window events sent again (RbxResend)");
        }
        // One dump at 20 s is enough to see what every thread was doing; the rest were seven more
        // stop-the-world reports (each logging hundreds of lines to the console's disk) in the
        // first two minutes, felt as hitches while the app loaded. tools.txt "RbxThreads" has all.
        if (s == 2400 || (s % 2400 == 0 && s <= 14400 && droid_tool("RbxThreads"))) {
            droid_log("gameactivity: %d s in: what every thread is doing:", s / 120);
            arm_threads_report();
        }
    }
}
