# ProsperoBlox

This repository builds **ProsperoBlox**, the Roblox PS5 title `PPSA90001`: Hydroid (the Android
game engine for the PS5) configured with its own title id, name and icon and `single_game.txt`
(`com.roblox.client`), so the app starts Roblox directly instead of a launcher. The title id is
its own, not Roblox's `PPSA26384`, so it can sit beside Roblox's own entry in a store.

Roblox runs **natively**: the app downloads the x86-64 library Roblox publishes for the same
version and runs it on the PS5's processor, instead of translating the ARM64 library. The ARM64
path stays as the fallback.

**It does not include Roblox.** You supply your own arm64 Roblox XAPK/APK.

**[ProsperoStore](https://prosperostore.net/app/PPSA90001/)** · [latest release](https://github.com/donoigabriel6-a11y/ProsperoBlox/releases/latest) · [build from source](BUILD.md) · [Credits](#credits) · [Discord](https://discord.gg/pVv8pt2QBn)

## Install

Install it from **ProsperoStore**: the app is listed as **ProsperoBlox** (`PPSA90001`) on the
Emulators shelf, and the store installs it and keeps it up to date. Its page is
[prosperostore.net/app/PPSA90001](https://prosperostore.net/app/PPSA90001/).

Or install it by hand:

1. Download `PPSA90001.zip` from the [latest release](https://github.com/donoigabriel6-a11y/ProsperoBlox/releases/latest)
   and unpack it (or take the `prosperoblox-ps5` artifact from **Actions → Build ProsperoBlox**,
   or build it locally with `bash tools/build-local.sh` and use `dist/PPSA90001`).
2. Copy `PPSA90001` to `/data/homebrew/PPSA90001` on the console (FTP).
3. Put your Roblox XAPK/APK in `/data/hydroid/games/` (create it if needed). The file name does
   not matter; with several versions there, the newest is used.
4. Start **ProsperoBlox** from the home screen.

Keep the game file in `/data/hydroid/games/`, not in the app's own folder: updating the app
replaces its folder. Roblox's data (login, settings, cache) lives in `/data/android-fast/games/`
and survives updates.

The app starts Roblox automatically. If no game file is there, the console shows a notification
with the folder to put it in instead of starting into nothing. The first native start downloads
about 55 MB (the x86-64 library for the installed Roblox version), checks Roblox's signature and
keeps it in `/data/hydroid/native/`; later starts use it.

## Keyboard and mouse

The console's own keyboard and mouse work in Roblox: plug them in (or pair a Bluetooth keyboard
or mouse) at any time, before or after the app starts. Roblox receives their keys and mouse
buttons directly, so chat typing, keyboard shortcuts, a game's own key bindings, mouse aim and
clicking the Roblox menus all work beside the DualSense.

- **Keyboard:** letters, digits, Enter, Esc, Space, Tab, Backspace, the modifiers, the arrow
  keys, F1-F24, the keypad, Home / End / Page Up / Page Down / Insert / Delete. Every key is
  passed to Roblox as a native keyboard event (Linux evdev codes and Android modifier state), so
  Roblox's own bindings - walking with W A S D or the arrows, jumping with Space, its shortcuts
  and Home's selection - work directly, with no gamepad emulation. Held keys repeat as they do
  on Android (500 ms, then every 40 ms). With a physical keyboard connected, text boxes are
  edited straight from that keyboard; without one, the console's on-screen keyboard appears for
  the pad (Issue #4: the dialog's functions are resolved from its loaded system module with
  `sceSysmoduleGetModuleHandleInternal` and `sceKernelDlsym`, so the keyboard opens on firmware
  whose stub slots stay empty). Only keyboards the console reports as connected count as attached
  (Issue #7): a keyboard handle that opens with nothing plugged in leaves the on-screen keyboard
  path in place, and a keyboard plugged in later is picked up.
- **Mouse:** movement, left / right / middle buttons, and the wheel. The engine drives pointer
  lock itself: in a game, holding the right button turns the camera, and when Roblox captures the
  mouse (first-person or Shift Lock) both cursors are hidden and kept at the centre while raw
  relative movement turns the camera, in Gamepad Mode as well as Mouse Cursor Mode (Issues #6,
  #11). Roblox draws and aims with its own cursor from the pointer the host hands it, so the host
  arrow is only drawn for the stick's virtual cursor and disappears while the physical mouse is
  driving Roblox's cursor (Issue #11: no second, faster cursor hiding the one that aims and
  clicks). The pointer position and delta stay consistent at the screen edge.
- **Hot-plug:** the console's devices are re-scanned every 2 s, so a USB or Bluetooth keyboard or
  mouse connected after the app started is picked up, and one that stops answering is reopened
  when it comes back. Composite keyboard / mouse receivers (hybrid 2.4 GHz dongles that expose
  both HID collections) are opened on the keyboard and mouse streams independently and
  deduplicated per stream, so a receiver's keyboard interface does not hide its mouse (Issue
  #11, secondary note). If a receiver's mouse is not exposed by the console's mouse module at
  all, it can only appear as a keyboard to the app.
- **Pad:** the pad starts as the mouse cursor (either stick moves it, Cross clicks, the touchpad
  click switches modes). Pressing any other button switches to the gamepad: left stick moves and
  D-pad selects in menus, right stick turns the camera, and L2 / R2 are the triggers. Roblox
  menus scroll with the **left stick or D-pad** (the right stick turns the camera, it does not
  scroll menus); click the touchpad to go back to the mouse cursor. After leaving a game the pad
  is connected again once Roblox has rebuilt its input, so Home responds to it as it does on the
  app's first start. The stick axes are resent neutral when the gamepad takes over and for a
  moment after a stick lets go, against Roblox's Virtual Cursor camera latch (Issue #2). Sticks
  use a radial dead zone, so a resting stick reads zero on both axes (Issue #8). A button bit
  that shows for a single sample, and a cursor/gamepad mode switch that comes back within 40 ms,
  are ignored, so a D-pad press is not swallowed by mode flapping (Issue #10).

The hot-plug detection and FPS / Shift-Lock mouse capture are ported from **OdobGames**' upstream
keyboard and mouse support ([roblox-ps5](https://github.com/OdobGames/roblox-ps5), commit
`693c372`, Issue #6) into this fork's input layer.

The title also plays the supplied theme while the Roblox splash is up; it fades out when the
game's first frame is drawn. A frame rate counter is drawn at the top right all the time
(`stats=0` in the app's `app_settings.txt` turns it off).

## Performance

Roblox draws at the TV's **1920x1080** with its full quality and full texture quality by default;
there is no lowered render resolution, texture quality or effect limit. Asset and texture loading
runs without the phone-class throttles: more concurrent asset workflows, HTTP connection pooling,
faster workflow pickup, and the full LOD streaming budget.

- RADV is told the GPU has **4 GB of VRAM** instead of the 64 MB a phone driver reports, so
  Roblox keeps its textures instead of evicting them all the time.
- Roblox's Vulkan renderer makes hundreds of thousands of calls a second into the engine;
  each one now copies only the arguments the call uses, and they are not timed unless a
  profiler asks.
- If a place is too heavy at full quality, `graphics=1` (balanced) or `graphics=3` (the
  1280x720 low preset) in `app_settings.txt` trades some of the picture for frame rate.

**Native x86-64:** Roblox's own x86-64 library runs directly on the PS5's processor instead
of the ARM64 library under translation. The app downloads it once for the installed Roblox version
(about 55 MB), verifies Roblox's signature and keeps it in `/data/hydroid/native/`. If it cannot be
downloaded, or two native starts in a row fail, the app uses the ARM64 path for five starts and
then tries native again. `ForceArm64` in the app's `data/tools.txt` forces ARM64. Native support is
**Donas4Ceos**' work (upstream PR #4).

The app also repairs Roblox's cache at start (entries whose file is missing are dropped so Roblox
asks for them again), keeps the cache database in memory with crash-safe saves (`NoRamDb` turns it
off), updates Roblox only when its server asks for it, checks every APK against Roblox's signing
certificate, and keeps Vulkan's pipeline cache between starts.

`/data/homebrew/PPSA90001/data/app_settings.txt` changes the look (it is read at start):

| `graphics=` | What you get |
|---|---|
| `0` | full (the default): 1920x1080, quality 10, full texture quality, Roblox's own effects |
| `1` | balanced: 1920x1080, quality 5, no MSAA |
| `2` | Roblox's own graphics choices, at 1920x1080 |
| `3` | performance: 1280x720, the low preset |

An app update replaces the app's folder: set `graphics` again after updating if you changed it.

## Troubleshooting

- **The log:** `/data/homebrew/PPSA90001/android.log` (or `python3 tools/live_log.py --host <console IP>`).
  App, Roblox and FastFlag lines are all there; `debug_log=1` in the game's `settings.txt` adds the
  game's own debug lines.
- **App switches:** put one name per line in `/data/homebrew/PPSA90001/data/tools.txt`:
  `NoRbxPerfFlags` (skip Roblox's own performance FastFlags), `NoRbxCache` (the in-memory asset
  cache), `NoSkyBc1` (keep the sky as ETC1), `NoRbxHaptics` (controller haptics off), `ForceArm64`
  (ARM64 library instead of native x86-64), `X86Native` (always prefer x86-64), `RbxSlowStartup`
  (Roblox's stock 10 s startup throttle), `RbxFLog` (Roblox's own log categories).
- **A heavy place drops frames at full quality:** lower `graphics=` in `app_settings.txt` to `1`
  (balanced) or `3` (1280x720 low preset); see the table above.
- **Updates replace the app's folder:** `app_settings.txt` and `tools.txt` there are reset, and a
  game file kept in the app's own folder is gone. Keep Roblox's file in `/data/hydroid/games/`;
  the account and caches in `/data/android-fast/games/` survive.
- **Controller in menus (can't scroll):** the controller starts as the mouse cursor (either stick
  moves it, Cross clicks); press any button (or move a stick for a second) to switch to gamepad
  mode. Roblox moves the menu selection and scrolls with the **left stick or D-pad**; the right
  stick turns the in-game camera and does not scroll menus. Click the touchpad to go back to the
  cursor. See the Pad note under [Keyboard and mouse](#keyboard-and-mouse).
- **"Waiting for an available server" (Blox Fruits):** that message and the matching join are
  Roblox's matchmaking / the experience's own server, not the app's input or native library; the
  app does not choose the server. Try Play again, pick another server or region, and wait if the
  experience is busy.
- **Region availability:** Roblox decides which regions it serves from the connection's IP
  address. ProsperoBlox reports the console's language and locale to Roblox, but it does not
  change or bypass regional availability; a region Roblox does not serve needs a different
  network route arranged outside the app.

## Porting a game

Hydroid runs a game's own 64-bit ARM code on the PS5 (dynarmic) and answers the Android calls
it makes: the C library, OpenGL ES / Vulkan, audio, input, files, network, and the game's Java
side (`src/java_layer.c`). A port is the game's app plus whatever that game needs that Hydroid
doesn't answer yet.

## 1. Try it

1. Build the engine ([BUILD.md](BUILD.md)).
2. Make a folder for the game in `games/`, as the others are:
   - `game.json`: `name`, `package` (e.g. `com.imangi.templerun2`), `titleId` (`PPSA` + 5 digits,
     not used by another app on your console), `label` (16 letters/digits), `testedVersion`
   - `icon0.png` (the game's icon), `background.png` (any size, cut to 16:9)
3. `python3 tools/make_app.py games/<name> --engine dist/PPSA00000`, copy the app to the console,
   put the game's file in its `game` folder, start it.
4. Read its `android.log` (or `tools/live_log.py` while it runs).

Only 64-bit games run (`lib/arm64-v8a`). Supported engines: Unity (IL2SCC), Cocos2d-x,
Halfbrick's Mortar, Godot, Unreal (GameActivity), NativeActivity / GameActivity games.

## 2. Reading the log

| You see | Look at |
|---|---|
| `java: ... -> NOT FOUND`, `stub ... called` | a Java method the game calls that has no answer: add one in `src/java_layer.c` |
| `missing import: <name> (ARM stub returns 0)` | a C function the game imports that has no answer: `src/arm_imports.c`, `src/libc_extra.c` |
| a crash report (`arm: thread report`, a library + offset) | where the game stopped, and its last calls |
| `unity: N fps, slowest frame ...` | frame times every 5 s; `hitch` reports show what every thread was doing |

## 3. Fixes go per game

A fix for one game can break another, so game-specific fixes are switched on by package name.
Each list is a `#define ..._GAMES "com.a,com.b"` in the source (a name can be a prefix:
`com.imangi.`), checked with `droid_game_in()`:

| List | What it does |
|---|---|
| `FAST_JIT_GAMES`, `PARALLEL_WARM_GAMES` (`arm_cpu.cpp`) | faster ARM translation, translated ahead on more threads |
| `ARM_MEMMOVE_GAMES` (`arm_imports.c`) | memmove as ARM code (games that call it millions of times) |
| `PHONE_VIEW_GAMES` (`app_main.c`) | portrait games: a phone-shaped screen in the middle |
| `PAD_FIRST_GAMES`, `PAD_FIRST_CURSOR_GAMES` (`unity_host.c`) | the game's own controller support, from the start |
| `PAD_KEYBOARD_GAMES` / `PLAY_PC_GAMES` | games with keyboard controls (Google Play Games on PC builds): the pad as those keys |
| `SWIPE_GAMES` (`unity_host.c`) | runners: the pad as swipes |
| `CURSOR_ONLY_GAMES`, `CURSOR_RIGHT_GAMES` | the cursor (right stick, R2 taps) and the touchpad |
| `MOTION_GAMES`, `TILT_LEVEL_GAMES` (`sensors.c`) | the DualSense's motion as the phone's tilt |

**Portrait games:** a game made only for an upright phone (its manifest's `screenOrientation`
is portrait) goes in `PHONE_VIEW_GAMES`: it's told it has a 1080x1920 screen and is drawn in the
middle of the TV. Don't force such a game wide: it has no layout for it, so its menus and
buttons come out stretched, cut or in black boxes.

The Java answers in `src/java_layer.c` are tables of `{ answer, class, package }`: an answer
with a package is only for that game.

## 4. Controls

Look for the game's own controller support first: it covers the menus too.

- **Unity:** search `assets/bin/Data/Managed/Metadata/global-metadata.dat` for `Gamepad`,
  `InControl`, `Rewired`, `Controller`. Found: add the package to `PAD_FIRST_GAMES`.
- **Keyboard controls for PC:** games checking `com.google.android.play.feature.HPE_EXPERIENCE`
  turn them on for Google Play Games on PC: `PLAY_PC_GAMES` and `PAD_KEYBOARD_GAMES`.
- **Touch only:** make a button layout with the Keymap Editor:
  1. Put an empty file named `keyedit.txt` in the app's folder on the console.
  2. In the game, hold **Options**: the Quick menu opens. Pick **Keymap Editor**.
  3. L1 / R1 pick a DualSense button, the stick aims, ✕ places it on the game's button; the
     joystick sizes with L2 / R2; □ removes; △ saves.
  4. Copy the saved `data/games/<game>/touchmap.txt` from the console into `games/<name>/`,
     delete `keyedit.txt`. `make_app.py` puts the layout in the app.

Positions are in the game's 1920x1080 points, so a layout fits every TV.

## 5. Debug tools

Write tool names, one per line, in `tools.txt` in the game's folder on the console
(`/data/homebrew/<title id>/data/games/<game>/tools.txt`) and start the game:

| Tool | Shows |
|---|---|
| `NetSpy` | every network call (lookups, connects, sends, receives) |
| `ThreadScope` | what each thread does, every few seconds |
| `ArmProf` | where the ARM code spends its time |
| `CallDiff` | the host calls each frame, to compare two runs |
| `JavaMap` | every Java class and method the game asks for |
| `TexSpy` | texture formats and uploads |
| `ShotBox` | screenshots into the game's folder |
| `FlipMeter`, `FlipRate` | frame pacing |
| `RbxThreads` | the thread report again every 20 s (Roblox's first two minutes) |

`xtool.txt` in the game's folder traces functions of the game's own code by library + offset
(arguments and results in the log); see `src/arm_trace.c`.

## 6. Adding an engine

Each engine Hydroid knows has a small "host" in `src/`: it plays the part of the engine's Java
side (Android's Activity, its GL thread and its input) and calls the engine's native functions in
the order the engine's own Java would.

| Engine | Host |
|---|---|
| Unity | `unity_host.c` |
| Cocos2d-x | `cocos_host.c` |
| Halfbrick's Mortar | `mortar_host.c` |
| Godot | `godot_host.c` |
| Unreal / GameActivity | `gameactivity_host.c` |
| NativeActivity | `native_activity.c` |
| Rockstar (RenderWare, its oswrapper Android ports) | `gtasa_host.c` |

A new one is two functions, as the others have:

```c
// a library of the game is this engine: one of its own natives is there
int myengine_detect(so_module *mod) { return so_sym(mod, "Java_com_example_engine_Native_init") != NULL; }

// the engine's Java side: its init calls, then its frame call in a loop; poll() hands over
// the DualSense's input each frame. Never returns.
void myengine_run(so_module *mod, const char *apk_path, myengine_poll_fn poll);
```

1. Read the engine's Java (decompile the game's APK, e.g. with jadx): which `native` methods its
   Activity / view / renderer call, in what order, with what arguments.
2. Write `src/myengine_host.c` and `.h`: `godot_host.c` (the smallest) and `mortar_host.c` are good
   ones to copy from. Java calls the engine makes back are answered in `src/java_layer.c`.
3. Add its detect / run to `run_apk` in `src/app_main.c`, next to the others.
4. Add `myengine_host` to the file list in `title/build-title.sh`.

The log says which host started (`Android: <engine> game (...)`), or that none matched the game.

## Building Hydroid

Hydroid builds on Linux (Ubuntu 24.04, or WSL2 on Windows). The result is one PS5 app,
`dist/PPSA00000`: the engine. Each game app is a copy of it with the game's name, icon and
settings (see [PORTING.md](PORTING.md)).

### 1. What you need

| | Where | Set with |
|---|---|---|
| clang 18, cmake, ninja, python3, git, curl | `sudo apt install clang-18 lld-18 llvm-18 cmake ninja-build python3 python3-pip git curl` | |
| Pillow, etcpak | `pip install pillow etcpak` | |
| Android NDK r27c | [developer.android.com/ndk](https://developer.android.com/ndk/downloads) | `ANDROID_NDK` |
| PS5_Vulkan (its toolchain, payload SDK, signing tool and runtime) | [Mihawk-99/PS5_Vulkan](https://github.com/Mihawk-99/PS5_Vulkan), built as its README says | `PS5_VULKAN` |
| ps5-opengl SDK 1.0.0 | [ps5-opengl](https://github.com/darkxex/ps5-opengl) release | `PS5_OPENGL_PREFIX` (its `sdk` folder) |
| FFmpeg, built for the PS5 as static libraries | your own PS5 build of FFmpeg (`lib/` and `include/`) | `FFMPEG_PREFIX` |
| dynarmic source | [dynarmic](https://github.com/lioncash/dynarmic) | `DYNARMIC_SRC` |
| astc-encoder 4.8.0 source | [ARM-software/astc-encoder](https://github.com/ARM-software/astc-encoder) (tag 4.8.0) | `ASTC_SRC` |
| ANGLE (optional: OpenGL ES on Vulkan) | [ANGLE](https://chromium.googlesource.com/angle/angle), then `python3 third_party/build-angle-ps5.py` | `ANGLE_LIB` |

Every path has a default under `~/ps5/` (see the top of `title/build-title.sh`); set the
variables above when yours are elsewhere.

### 2. Build the engine

```bash
bash third_party/fetch-boost.sh
bash title/build-title.sh
```

The first build also builds dynarmic and astc-encoder for the PS5 (a few minutes). The engine
is then in `dist/PPSA00000`, ending with a line like:

```
==> PPSA00000: dist/PPSA00000 (eboot.bin 79509223 bytes, 472 imports)
```

The build stops if the engine would call a function the PS5 doesn't have
(`title/console-missing.txt`).

### 3. Make a game's app

```bash
python3 tools/make_app.py games/temple-run-2 --engine dist/PPSA00000
```

This makes `dist/PPSA26379`: the engine with that game's title id, name, icon and background.

### 4. Put it on the PS5

1. Copy the app's folder (e.g. `dist/PPSA26379`) to `/data/homebrew/` on the console (FTP).
2. Put your copy of the game (`.apk`, `.xapk`, `.apks` or `.apkm`) in its `game` folder.
3. Start it from the home screen.

After a new build, `PS5=<console IP> bash tools/upload.sh PPSA26379` sends only what changed.

### 5. Read the log

Each app writes `android.log` in its folder (`/data/homebrew/<title id>/android.log`), and
streams it live while it runs:

```bash
python3 tools/live_log.py --host <console IP>
```

## License

GPL-3.0 ([LICENSE](LICENSE)).

## Credits

- **Hydroid** — the Android-on-PS5 engine this title is built on.
- **[OdobGames](https://github.com/OdobGames)** — the [roblox-ps5](https://github.com/OdobGames/roblox-ps5)
  fork this project builds on: the native x86-64 path (01.003.001), the cache repair and in-memory
  cache database, the signature-checked updater, DualSense haptics, the console's language, and the
  per-thread signal stacks. The USB/Bluetooth keyboard and mouse hot-plug and the FPS / Shift-Lock
  mouse capture come from its keyboard and mouse work (commit `693c372`, PR #6).
- **Donas4Ceos** — the native x86-64 start and fallback work, merged upstream as PR #4.
- **[darkxex](https://github.com/darkxex)** — ps5-opengl and the ProsperoStore catalog.
