// ps5_input.c - the console's own keyboard and mouse (ps5_input.h): the modules a title loads
// (sceSysmoduleLoadModule), their open/read calls, and the edges of every state (a key's press,
// a mouse button's click) so the game's host can hand them to its engine. The pad stays the
// host's own path; these are the devices Roblox plays with on a desktop.

#include "ps5_input.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "android_shim.h"

#ifndef DROID_PC

// The firmware's keyboard and mouse: loaded as modules, then their exports are called.
int sceSysmoduleLoadModule(uint16_t id);
int sceUserServiceInitialize(const void *param);
int sceUserServiceGetInitialUser(int *user);
int sceUserServiceGetLoginUserIdList(int users[4]);
int sceKeyboardInit(void);
int sceKeyboardOpen(int user, int type, int index, const void *param);
int sceKeyboardRead(int handle, void *records, int count);
int sceKeyboardReadState(int handle, void *record);
int sceKeyboardClose(int handle);
int sceKeyboardSetProcessPrivilege(int enabled);
int sceMouseInit(void);
int sceMouseOpen(int user, int type, int index, const void *param);
int sceMouseRead(int handle, void *records, int count);
int sceMouseClose(int handle);

#define KB_MODULE 0x0106
#define MOUSE_MODULE 0x00a9

// Firmware 5.50: sceKeyboardReadState's record, 96 bytes.
typedef struct {
    uint64_t timestamp;
    uint8_t reserved0[8];
    uint8_t connected, reserved1[3];
    int32_t length;
    uint32_t leds, modifiers;
    uint16_t keys[16];
    uint8_t reserved2[32];
} kb_record;
_Static_assert(sizeof(kb_record) == 96, "keyboard record");

// ps5_mouse.hpp's Data, 40 bytes. buttons' 0x80000000 bit: no new state in this record,
// the rest of the fields are what was there before.
typedef struct {
    uint64_t timestamp;
    uint8_t connected, reserved0[3];
    uint32_t buttons;
    int32_t x, y, wheel, tilt;
    uint8_t reserved1[8];
} mouse_record;
_Static_assert(sizeof(mouse_record) == 40, "mouse record");

#define KB_USERS 7 // the initial user, 0xff, 0xfe, then the login users
#define KB_DEVICES 2
#define KB_SLOTS (KB_USERS * KB_DEVICES)
#define MICE 4

static struct {
    int handle;
    int user;
    int decoding;      // it is the stream whose states become events (one device, many users)
    uint8_t down[256];
} kb[KB_SLOTS];
static int kb_count;
static int mice[MICE] = { -1, -1, -1, -1 };
static uint32_t mouse_buttons[MICE];
static int opened;

static int user_initial(void) {
    int user = -1;
    if (sceUserServiceInitialize(NULL) < 0) droid_log("input: user service already up (or absent)");
    if (sceUserServiceGetInitialUser(&user) < 0 || user < 0) user = 0xff;
    return user;
}

static int add_user(int *users, int *count, int user) {
    if (user < 0 || *count >= KB_USERS) return 0;
    for (int i = 0; i < *count; i++)
        if (users[i] == user) return 0;
    users[(*count)++] = user;
    return 1;
}

// One device can be opened for several users; the same state would then arrive more than
// once. The first stream that reports a device is the one decoded, as the SDK's samples do.
// The variants (user, device index, NULL or zero open parameter) are the ones the SDK's
// samples and ps5-forever's diagnostics found on a console: a keyboard may only answer on
// one of them.
int ps5_input_open(void) {
    if (opened) return 1;
    opened = 1;
    const int user = user_initial();
    int users[KB_USERS], user_count = 0;
    add_user(users, &user_count, user);
    add_user(users, &user_count, 0xff); // (the system's own devices)
    add_user(users, &user_count, 0xfe);
    int login[4] = { -1, -1, -1, -1 };
    if (sceUserServiceGetLoginUserIdList(login) == 0)
        for (int i = 0; i < 4; i++) add_user(users, &user_count, login[i]);
    static const uint8_t zero_param[8];

    (void)sceSysmoduleLoadModule(KB_MODULE);
    const int kr = sceKeyboardInit();
    const int priv = sceKeyboardSetProcessPrivilege(1);
    kb_count = 0;
    for (int u = 0; u < user_count; u++)
        for (int index = 0; index < KB_DEVICES; index++) {
            int h = sceKeyboardOpen(users[u], 0, index, NULL);
            if (h < 0) h = sceKeyboardOpen(users[u], 0, index, zero_param);
            if (h < 0) continue;
            if (kb_count >= KB_SLOTS) {
                sceKeyboardClose(h);
                continue;
            }
            kb[kb_count].handle = h;
            kb[kb_count].user = users[u];
            kb[kb_count].decoding = 0;
            memset(kb[kb_count].down, 0, sizeof(kb[kb_count].down));
            kb_count++;
        }
    droid_log("input: keyboard init %#x, privilege %#x, %d opened (user %d, %d users, 2 indexes)", (unsigned)kr,
              (unsigned)priv, kb_count, user, user_count);

    (void)sceSysmoduleLoadModule(MOUSE_MODULE);
    const int mr = sceMouseInit();
    int mouse_count = 0;
    for (int i = 0; i < MICE; i++) {
        mice[i] = sceMouseOpen(user, 0, i, NULL);
        if (mice[i] >= 0) mouse_count++;
    }
    if (!mouse_count && user != 0xff) { // the device may be the system's, not the initial user's
        for (int i = 0; i < MICE; i++) {
            mice[i] = sceMouseOpen(0xff, 0, i, NULL);
            if (mice[i] >= 0) mouse_count++;
        }
    }
    memset(mouse_buttons, 0, sizeof(mouse_buttons));
    droid_log("input: mouse init %#x, %d opened", (unsigned)mr, mouse_count);
    return kb_count > 0 || mouse_count > 0;
}

static void kb_release_all(int slot, const ps5_input_handlers *h) {
    for (unsigned usage = 0; usage < 256; usage++) {
        if (!kb[slot].down[usage]) continue;
        kb[slot].down[usage] = 0;
        if (h && h->key) h->key(usage, 0);
    }
}

static void kb_apply(int slot, const kb_record *r, const ps5_input_handlers *h) {
    uint8_t now[256];
    memset(now, 0, sizeof(now));
    if (!r->connected) { // unplugged: everything it held is let go
        kb_release_all(slot, h);
        return;
    }
    int length = r->length;
    if (length < 0) length = 0;
    if (length > 16) length = 16;
    int ok = 1;
    for (int i = 0; i < length; i++) {
        const unsigned usage = r->keys[i];
        if (usage >= 1 && usage < 4) { ok = 0; break; } // rollover / error, not a key
        if (usage >= 4 && usage < 0xe0) now[usage] = 1;
    }
    if (!ok) return;
    for (int bit = 0; bit < 8; bit++)
        if (r->modifiers & (1u << bit)) now[0xe0 + bit] = 1;
    if (!h || !h->key) return;
    // ordinary keys let go, then modifiers; pressed the other way round (a chord keeps its
    // modifier until the key it modified is up)
    for (unsigned usage = 4; usage < 0xe0; usage++)
        if (kb[slot].down[usage] && !now[usage]) {
            kb[slot].down[usage] = 0;
            h->key(usage, 0);
        }
    for (unsigned usage = 0xe0; usage <= 0xe7; usage++)
        if (kb[slot].down[usage] && !now[usage]) {
            kb[slot].down[usage] = 0;
            h->key(usage, 0);
        }
    for (unsigned usage = 0xe0; usage <= 0xe7; usage++)
        if (!kb[slot].down[usage] && now[usage]) {
            kb[slot].down[usage] = 1;
            h->key(usage, 1);
        }
    for (unsigned usage = 4; usage < 0xe0; usage++)
        if (!kb[slot].down[usage] && now[usage]) {
            kb[slot].down[usage] = 1;
            h->key(usage, 1);
        }
}

static void keyboard_poll(const ps5_input_handlers *h) {
    for (int i = 0; i < kb_count; i++) {
        if (kb[i].handle < 0) continue;
        kb_record state;
        kb_record queued[16];
        (void)sceKeyboardRead(kb[i].handle, queued, 16); // drain the event queue; the state is below
        if (sceKeyboardReadState(kb[i].handle, &state) < 0) {
            if (kb[i].decoding) kb_release_all(i, h);
            kb[i].decoding = 0;
            continue;
        }
        if (!state.connected) {
            if (kb[i].decoding) kb_release_all(i, h);
            kb[i].decoding = 0;
            continue;
        }
        if (!kb[i].decoding) {
            int other = 0;
            for (int j = 0; j < kb_count; j++) other |= j != i && kb[j].decoding;
            if (other) continue; // this device's stream already arrives on another user
            kb[i].decoding = 1;
            droid_log("input: keyboard on user %d is the stream", kb[i].user);
        }
        kb_apply(i, &state, h);
    }
}

static void mouse_poll(const ps5_input_handlers *h) {
    for (int i = 0; i < MICE; i++) {
        if (mice[i] < 0) continue;
        mouse_record records[16];
        int count = sceMouseRead(mice[i], records, 16);
        if (count > 16) count = 16; // (never more than asked; a bad return can't walk past the array)
        for (int n = 0; n < count; n++) {
            const mouse_record *r = &records[n];
            // no new state in this record (the pad's own reports come this way too)
            if (r->buttons & 0x80000000u) continue;
            const uint32_t buttons = r->connected ? r->buttons & 0x1f : 0;
            if (h && h->mouse_move && (r->x || r->y)) h->mouse_move(r->x, r->y);
            for (uint32_t bit = 1; bit <= 0x10; bit <<= 1)
                if ((buttons ^ mouse_buttons[i]) & bit) {
                    if (h && h->mouse_button) h->mouse_button((int)bit, !!(buttons & bit));
                    mouse_buttons[i] ^= bit;
                }
            if (h && h->mouse_wheel && (r->wheel || r->tilt)) h->mouse_wheel(r->wheel);
        }
    }
}

void ps5_input_poll(const ps5_input_handlers *handlers) {
    if (!opened) return;
    keyboard_poll(handlers);
    mouse_poll(handlers);
}

#else // the PC test runner: no console devices

int ps5_input_open(void) { return 0; }
void ps5_input_poll(const ps5_input_handlers *handlers) { (void)handlers; }

#endif
