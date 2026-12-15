#pragma once
// Roblox's own x86-64 library for the version installed here, run natively instead of translating
// the arm64 one (x86_probe.c: x86_native_load). Got by itself: the version's config.x86_64 split is
// downloaded once, checked against Roblox's certificate, and its libroblox.so kept outside the app's
// folder. For any version of Roblox, with the arm64 path behind it: no library, one that doesn't load,
// or two native starts in a row that ended before the game drew or crashed in the first 10 minutes -
// then the arm64 library for the next 5 starts, and natively once more. Each version counts apart.
// tools.txt "ForceArm64" turns it off.

int rbx_native_wanted(const char *pkg, long long version); // 1: Roblox, not turned off
int rbx_native_ready(long long version);                   // 1: its library is here, whole
int rbx_native_get(long long version, void (*show)(const char *text)); // downloads it: 0, or -1

// Before the library is loaded: its path, or NULL for the arm64 path this time (see above)
const char *rbx_native_begin(long long version);
void rbx_native_crashed(void); // from the crash handler (async-signal-safe): noted for the next start
extern long long rbx_native_version; // the version chosen at the start (0: no native library)
