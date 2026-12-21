#ifndef PS5_INPUT_H
#define PS5_INPUT_H
// ps5_input.c - the console's own keyboard and mouse, polled beside the pad (libSceKeyboard,
// libSceMouse). The events are the devices' own: HID usages for the keyboard (4..0xe7),
// relative counts for the mouse. The game's host turns them into its engine's input calls.

typedef struct {
    void (*key)(unsigned usage, int down);       // HID usage, 0xe0..0xe7 are the modifiers
    void (*mouse_move)(int dx, int dy);          // counts since the last poll
    void (*mouse_button)(int button, int down);  // 1 left, 2 right, 4 middle, 8 back, 16 forward
    void (*mouse_wheel)(int delta);              // one notch = 1 (away from the user: up)
} ps5_input_handlers;

// Loads the modules and opens what is there. 1: at least one device opened (or may appear later).
int ps5_input_open(void);
// Once a frame: every state since the last call, in order (the handlers may be NULL).
void ps5_input_poll(const ps5_input_handlers *handlers);
// How many keyboards are actually connected (the Android layer shows a physical keyboard only
// when there is a real one; empty console streams opened by sceKeyboardOpen do not count).
int ps5_input_keyboard_count(void);

#endif
