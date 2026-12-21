// ps5_input.c - the console's own keyboard and mouse (ps5_input.h): the modules a title loads
// (sceSysmoduleLoadModule), their open/read calls, and the edges of every state (a key's press,
// a mouse button's click) so the game's host can hand them to its engine. The pad stays the
// host's own path; these are the devices Roblox plays with on a desktop.
//
// The open parameters are the ones a device-tested title uses (ProsperoLight): the keyboard
// answers a zeroed 8-byte parameter, the mouse a parameter whose behavior flag is 1. Both are
// tried before NULL (some firmware only answers the parameter form). Every user's stream is
// decoded into one union of held keys: the same keyboard may be open on several users, and a
// phantom stream must not be able to hide the real one.

#include "ps5_input.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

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

// The open parameters: 8 bytes, as the firmware's SDK declares them (ps5_mouse.hpp's Data,
// ProsperoLight's ps5_mouse_open_param). A zeroed keyboard parameter is the one that works on
// the console; the mouse needs behavior_flag = 1.
typedef struct { uint8_t reserved[8]; } keyboard_open_param;
typedef struct { uint8_t behavior_flag, reserved[7]; } mouse_open_param;
_Static_assert(sizeof(keyboard_open_param) == 8, "keyboard open parameter");
_Static_assert(sizeof(mouse_open_param) == 8, "mouse open parameter");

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
_Static_assert(offsetof(kb_record, connected) == 0x10, "keyboard connected byte");
_Static_assert(offsetof(kb_record, length) == 0x14, "keyboard length");
_Static_assert(offsetof(kb_record, modifiers) == 0x1c, "keyboard modifiers");
_Static_assert(offsetof(kb_record, keys) == 0x20, "keyboard keys");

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
#define KB_DEVICES 4
#define KB_SLOTS (KB_USERS * KB_DEVICES)
#define MICE 4

typedef struct {
    int handle;
    int user;
    int index;
    int null_param;        // opened with NULL after the parameter form failed
    uint8_t last[256];     // what this stream held at its last usable state (a rollover keeps it)
    uint8_t connected;     // the last state said the device is there
    uint8_t seen;          // a state has been logged for this handle
    int32_t length;        // the record's length field (logged, never trusted for decoding)
    uint32_t modifiers;
    uint16_t keys[16];
    unsigned changes;      // state dumps logged (a keyboard held for an hour must not fill the log)
    unsigned errors;       // read / read-state calls that failed
    unsigned attempts;     // open attempts (only the first failure is logged)
} kb_slot;
static kb_slot kb[KB_SLOTS];
static int kb_users_n;     // the user list the slots were built from
static int kb_open_count;  // handles opened (a stream exists even with no keyboard plugged in)
static int kb_inited, mouse_inited;
static int mouse_user;
static int64_t last_probe_ms;
static uint8_t kb_down[256]; // every connected keyboard's keys together (the engine sees one keyboard)
static int mice[MICE];
static uint32_t mouse_buttons[MICE];
static uint8_t mouse_seen[MICE];
static unsigned mouse_reads[MICE], mouse_samples[MICE], mouse_moves[MICE], mouse_clicks[MICE], mouse_wheels[MICE];
static unsigned mouse_errors[MICE];
static int opened;

// Hot-plug and reconnects (from OdobGames' upstream keyboard and mouse work, roblox-ps5 commit
// 693c372 / Issue #6): the devices are re-scanned every 2 s, a handle that stops answering is
// closed, and a keyboard or mouse plugged in later is opened when it appears.
static int64_t hid_now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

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

static void hex_dump(char *out, size_t cap, const uint8_t *p, size_t n) {
    static const char digits[] = "0123456789abcdef";
    size_t o = 0;
    for (size_t i = 0; i < n && o + 3 < cap; i++) {
        out[o++] = digits[p[i] >> 4];
        out[o++] = digits[p[i] & 15];
        if ((i & 7) == 7 && o + 1 < cap) out[o++] = ' ';
    }
    out[o] = 0;
}

static void kb_key_list(char *out, size_t cap, const kb_record *r) {
    size_t o = 0;
    out[0] = 0;
    for (int i = 0; i < 16; i++) {
        if (!r->keys[i]) continue;
        const int n = snprintf(out + o, cap > o ? cap - o : 0, "%s%04x", o ? " " : "", r->keys[i]);
        if (n < 0) break;
        o += (size_t)n;
        if (o >= cap - 1) break;
    }
    if (!out[0]) snprintf(out, cap, "-");
}

static void kb_try_open(int s) {
    static const keyboard_open_param zero;
    kb_slot *k = &kb[s];
    if (k->handle >= 0) return;
    const int first = k->attempts == 0;
    k->attempts++;
    int h = sceKeyboardOpen(k->user, 0, k->index, &zero);
    const int param_rc = h;
    int null_param = 0;
    if (h < 0) {
        h = sceKeyboardOpen(k->user, 0, k->index, NULL);
        null_param = h >= 0;
    }
    if (h < 0) {
        if (first)
            droid_log("input: keyboard open user %d index %d: parameter %#x%s", k->user, k->index,
                      (unsigned)param_rc, param_rc >= 0 ? "" : ", NULL failed too");
        return;
    }
    for (int j = 0; j < KB_SLOTS; j++)
        if (kb[j].handle >= 0 && kb[j].handle == h) { // the same device under another user: one stream
            sceKeyboardClose(h);
            if (first) droid_log("input: keyboard user %d index %d: the same device as another stream", k->user, k->index);
            return;
        }
    k->handle = h;
    k->null_param = null_param;
    k->connected = 0;
    k->seen = 0;
    k->errors = 0;
    k->length = 0;
    k->modifiers = 0;
    memset(k->keys, 0, sizeof(k->keys));
    memset(k->last, 0, sizeof(k->last));
    kb_open_count++;
    droid_log("input: keyboard user %d index %d: %sopened %#x%s (%d keyboard(s))", k->user, k->index,
              first ? "" : "hot-plug, ", (unsigned)h, null_param ? " with NULL" : "", kb_open_count);
}

static void open_keyboards(const int *users, int user_count) {
    if (user_count > KB_USERS) user_count = KB_USERS;
    memset(kb, 0, sizeof(kb));
    for (int s = 0; s < KB_SLOTS; s++) kb[s].handle = -1;
    kb_users_n = user_count;
    for (int u = 0; u < user_count; u++)
        for (int i = 0; i < KB_DEVICES; i++)
            kb[u * KB_DEVICES + i].user = users[u], kb[u * KB_DEVICES + i].index = i;
    kb_open_count = 0;
    for (int s = 0; s < user_count * KB_DEVICES; s++) kb_try_open(s);
}

static int mice_open_count(void) {
    int n = 0;
    for (int i = 0; i < MICE; i++) n += mice[i] >= 0;
    return n;
}
static int open_mouse_index(int user, int i, int first) {
    static const mouse_open_param behavior_one = { 1, { 0 } };
    int h = sceMouseOpen(user, 0, i, &behavior_one);
    const int param_rc = h;
    int how = 0; // 0: parameter, 1: NULL, 2: the system user
    if (h < 0) h = sceMouseOpen(user, 0, i, NULL), how = 1;
    if (h < 0 && user != 0xff) h = sceMouseOpen(0xff, 0, i, &behavior_one), how = 2;
    if (h < 0 && user != 0xff) h = sceMouseOpen(0xff, 0, i, NULL), how = 2;
    if (h < 0) {
        if (first)
            droid_log("input: mouse open index %d: behavior-1 %#x, every form failed", i, (unsigned)param_rc);
        return 0;
    }
    for (int j = 0; j < MICE; j++)
        if (j != i && mice[j] >= 0 && mice[j] == h) { // the same device under another user: one stream
            sceMouseClose(h);
            if (first) droid_log("input: mouse index %d: the same device as another stream", i);
            return 0;
        }
    mice[i] = h;
    mouse_buttons[i] = 0;
    mouse_seen[i] = 0;
    mouse_reads[i] = mouse_samples[i] = mouse_moves[i] = mouse_clicks[i] = mouse_wheels[i] = 0;
    mouse_errors[i] = 0;
    droid_log("input: mouse index %d: %sopened %#x%s, user %d (%d mouse(s))", i, first ? "" : "hot-plug, ",
              (unsigned)h, how == 0 ? "" : how == 1 ? " with NULL" : " with the system user", user, mice_open_count());
    return 1;
}
static void open_mice(int user) {
    mouse_user = user;
    for (int i = 0; i < MICE; i++) mice[i] = -1;
    for (int i = 0; i < MICE; i++) open_mouse_index(user, i, 1);
}

// Hot-plug: once every 2 s, open what is not open (a device plugged in after the start), and
// retry module initialisation if it was not accepted.
static void probe_devices(void) {
    const int64_t now = hid_now_ms();
    if (last_probe_ms && now - last_probe_ms < 2000) return;
    last_probe_ms = now;
    if (!kb_inited) {
        sceSysmoduleLoadModule(KB_MODULE);
        const int kr = sceKeyboardInit();
        kb_inited = kr == 0 || kr == (int)0x80DA0004;
    }
    if (!mouse_inited) {
        sceSysmoduleLoadModule(MOUSE_MODULE);
        const int mr = sceMouseInit();
        mouse_inited = mr == 0 || mr == (int)0x80DF0004;
    }
    for (int s = 0; s < kb_users_n * KB_DEVICES; s++)
        if (kb[s].handle < 0) kb_try_open(s);
    for (int i = 0; i < MICE; i++)
        if (mice[i] < 0) open_mouse_index(mouse_user, i, 0);
}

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

    const int km = sceSysmoduleLoadModule(KB_MODULE);
    const int kr = sceKeyboardInit();
    const int priv = sceKeyboardSetProcessPrivilege(1);
    kb_inited = kr == 0 || kr == (int)0x80DA0004;
    open_keyboards(users, user_count);
    droid_log("input: keyboard module %#x, init %#x, privilege %#x, %d opened, user %d, %d users, %d indexes",
              (unsigned)km, (unsigned)kr, (unsigned)priv, kb_open_count, user, user_count, KB_DEVICES);

    const int mm = sceSysmoduleLoadModule(MOUSE_MODULE);
    const int mr = sceMouseInit();
    mouse_inited = mr == 0 || mr == (int)0x80DF0004;
    droid_log("input: mouse module %#x, init %#x", (unsigned)mm, (unsigned)mr);
    open_mice(user);
    return kb_open_count > 0 || mice_open_count() > 0;
}

// Only keyboards the console reports as connected: sceKeyboardOpen succeeds (and keeps a handle
// open, one per index) with no keyboard plugged in at all, so opened handles are not keyboards.
int ps5_input_keyboard_count(void) {
    int n = 0;
    for (int s = 0; s < kb_users_n * KB_DEVICES && s < KB_SLOTS; s++)
        if (kb[s].handle >= 0 && kb[s].connected) n++;
    return n;
}

static void kb_apply_union(const uint8_t *now, const ps5_input_handlers *h) {
    if (!h || !h->key) {
        memcpy(kb_down, now, sizeof(kb_down));
        return;
    }
    // ordinary keys let go, then modifiers; pressed the other way round (a chord keeps its
    // modifier until the key it modified is up)
    for (unsigned usage = 4; usage < 0xe0; usage++)
        if (kb_down[usage] && !now[usage]) {
            kb_down[usage] = 0;
            h->key(usage, 0);
        }
    for (unsigned usage = 0xe0; usage <= 0xe7; usage++)
        if (kb_down[usage] && !now[usage]) {
            kb_down[usage] = 0;
            h->key(usage, 0);
        }
    for (unsigned usage = 0xe0; usage <= 0xe7; usage++)
        if (!kb_down[usage] && now[usage]) {
            kb_down[usage] = 1;
            h->key(usage, 1);
        }
    for (unsigned usage = 4; usage < 0xe0; usage++)
        if (!kb_down[usage] && now[usage]) {
            kb_down[usage] = 1;
            h->key(usage, 1);
        }
    memcpy(kb_down, now, sizeof(kb_down));
}

static void keyboard_poll(const ps5_input_handlers *h) {
    uint8_t now[256];
    memset(now, 0, sizeof(now));
    static int queue_drained;
    int queue_records = 0;

    for (int i = 0; i < kb_users_n * KB_DEVICES; i++) {
        if (kb[i].handle < 0) continue;
        if (!queue_drained) { // (once: the events that were queued before the app polls; ReadState is the stream)
            kb_record queued[16];
            const int q = sceKeyboardRead(kb[i].handle, queued, 16);
            if (q > 0) queue_records += q > 16 ? 16 : q;
            if (q < 0 && kb[i].errors++ < 3)
                droid_log("input: keyboard user %d index %d read: %#x", kb[i].user, kb[i].index, (unsigned)q);
        }
        kb_record r;
        const int rc = sceKeyboardReadState(kb[i].handle, &r);
        if (rc != 0) {
            if (kb[i].errors++ < 3)
                droid_log("input: keyboard user %d index %d read-state: %#x", kb[i].user, kb[i].index, (unsigned)rc);
            if (kb[i].connected) droid_log("input: keyboard user %d index %d: the state stopped answering", kb[i].user, kb[i].index);
            sceKeyboardClose(kb[i].handle);
            kb[i].handle = -1;
            kb[i].attempts = 0;
            kb_open_count--;
            kb[i].connected = 0;
            memset(kb[i].last, 0, sizeof(kb[i].last));
            continue;
        }
        if (!r.connected) {
            if (kb[i].connected) droid_log("input: keyboard user %d index %d: disconnected", kb[i].user, kb[i].index);
            kb[i].connected = 0;
            memset(kb[i].last, 0, sizeof(kb[i].last));
            continue;
        }
        // Scan all 16 usages: a firmware that leaves length at 1 even with keys held (measured
        // on 5.50) would otherwise never report a key. 1-3 are the HID rollover/error codes,
        // not a release: that state keeps what the stream held before.
        int rollover = 0;
        for (int k = 0; k < 16; k++)
            if (r.keys[k] >= 1 && r.keys[k] < 4) {
                rollover = 1;
                break;
            }
        uint8_t dev[256];
        if (rollover) {
            memcpy(dev, kb[i].last, sizeof(dev));
        } else {
            memset(dev, 0, sizeof(dev));
            for (int k = 0; k < 16; k++) {
                const unsigned usage = r.keys[k];
                if (usage >= 4 && usage < 0xe0) dev[usage] = 1;
            }
            for (int bit = 0; bit < 8; bit++)
                if (r.modifiers & (1u << bit)) dev[0xe0 + bit] = 1;
            memcpy(kb[i].last, dev, sizeof(dev));
        }
        const int changed = !kb[i].seen || !kb[i].connected || kb[i].length != r.length ||
                            kb[i].modifiers != r.modifiers || memcmp(kb[i].keys, r.keys, sizeof(r.keys)) != 0;
        if (changed && kb[i].changes < 24) {
            char keys[128], raw[160];
            kb_key_list(keys, sizeof(keys), &r);
            hex_dump(raw, sizeof(raw), ((const uint8_t *)&r) + 0x10, 0x30);
            droid_log("input: keyboard user %d index %d state: connected 1, length %d, modifiers %#x, keys %s%s (raw %s)",
                      kb[i].user, kb[i].index, r.length, (unsigned)r.modifiers, keys, rollover ? " [rollover]" : "", raw);
            if (++kb[i].changes == 24)
                droid_log("input: keyboard user %d index %d: no more state dumps (it keeps working)", kb[i].user, kb[i].index);
        }
        kb[i].seen = 1;
        kb[i].connected = 1;
        kb[i].length = r.length;
        kb[i].modifiers = r.modifiers;
        memcpy(kb[i].keys, r.keys, sizeof(r.keys));
        for (unsigned usage = 0; usage < 256; usage++) now[usage] |= dev[usage];
    }
    if (!queue_drained) {
        queue_drained = 1;
        droid_log("input: keyboard queue drained: %d record(s) at the first poll", queue_records);
    }
    kb_apply_union(now, h);
}

static void mouse_poll(const ps5_input_handlers *h) {
    static unsigned polls;
    polls++;
    for (int i = 0; i < MICE; i++) {
        if (mice[i] < 0) continue;
        // A 1000-2000 Hz mouse makes more records than one read takes: drain up to 64 so the
        // pointer does not lose movement (each record was an engine call).
        mouse_record records[64];
        int count = 0;
        while (count < (int)(sizeof(records) / sizeof(records[0]))) {
            mouse_record *dst = records + count;
            const int room = (int)(sizeof(records) / sizeof(records[0])) - count;
            const int n = sceMouseRead(mice[i], dst, room);
            if (n <= 0) {
                if (n < 0) {
                    if (mouse_errors[i]++ < 3)
                        droid_log("input: mouse %d read: %#x", i, (unsigned)n);
                    // 0x80df0002 is "no new state"; anything else: the device went away
                    if (n != (int)0x80DF0002) {
                        for (uint32_t bit = 1; bit <= 0x10; bit <<= 1)
                            if ((mouse_buttons[i] & bit) && h && h->mouse_button) h->mouse_button((int)bit, 0);
                        mouse_buttons[i] = 0;
                        mouse_seen[i] = 0;
                        sceMouseClose(mice[i]);
                        mice[i] = -1;
                    }
                }
                break;
            }
            count += n > room ? room : n;
            if (n < room) break;
        }
        mouse_reads[i]++;
        const int n = count;
        if (n <= 0) continue;
        mouse_samples[i] += (unsigned)n;
        // A fast mouse makes a report per millisecond, and each move became a Java call (and a
        // touch, on Home): thousands a second, enough to bury the emulated app. One move per
        // poll with the summed deltas is the same pointer, 120 times a second.
        int32_t move_x = 0, move_y = 0;
        for (int k = 0; k < count; k++) {
            const mouse_record *r = &records[k];
            // no new state in this record (the pad's own reports come this way too)
            if (r->buttons & 0x80000000u) continue;
            if (!mouse_seen[i]) {
                mouse_seen[i] = 1;
                droid_log("input: mouse %d first sample: connected %d, buttons %#x, x %d, y %d, wheel %d, tilt %d",
                          i, r->connected, (unsigned)(r->buttons & 0x1f), r->x, r->y, r->wheel, r->tilt);
            }
            const uint32_t buttons = r->connected ? r->buttons & 0x1f : 0;
            if (r->connected) {
                move_x += r->x;
                move_y += r->y;
            }
            for (uint32_t bit = 1; bit <= 0x10; bit <<= 1)
                if ((buttons ^ mouse_buttons[i]) & bit) {
                    droid_log("input: mouse %d button %#x %s", i, (unsigned)bit, (buttons & bit) ? "down" : "up");
                    mouse_clicks[i]++;
                    if (h && h->mouse_button) h->mouse_button((int)bit, !!(buttons & bit));
                    mouse_buttons[i] ^= bit;
                }
            if (r->connected && (r->wheel || r->tilt)) {
                if (mouse_wheels[i] < 8)
                    droid_log("input: mouse %d wheel %d, tilt %d", i, r->wheel, r->tilt);
                mouse_wheels[i]++;
                // (one call a notch: they are few, and a poll may hold a notch and its settle)
                if (h && h->mouse_wheel && r->wheel) h->mouse_wheel(r->wheel);
            }
        }
        if (h && h->mouse_move && (move_x || move_y)) {
            if (mouse_moves[i] < 8) droid_log("input: mouse %d move %d,%d", i, (int)move_x, (int)move_y);
            mouse_moves[i]++;
            h->mouse_move(move_x, move_y);
        }
        if (polls % 1200 == 0 && (mouse_samples[i] || mouse_moves[i] || mouse_clicks[i] || mouse_wheels[i]))
            droid_log("input: mouse %d in 10 s: %u reads, %u samples, %u moves, %u button changes, %u wheel notches",
                      i, mouse_reads[i], mouse_samples[i], mouse_moves[i], mouse_clicks[i], mouse_wheels[i]);
    }
}

void ps5_input_poll(const ps5_input_handlers *handlers) {
    if (!opened) return;
    probe_devices();
    keyboard_poll(handlers);
    mouse_poll(handlers);
}

#else // the PC test runner: no console devices

int ps5_input_open(void) { return 0; }
void ps5_input_poll(const ps5_input_handlers *handlers) { (void)handlers; }
int ps5_input_keyboard_count(void) { return 0; }

#endif
