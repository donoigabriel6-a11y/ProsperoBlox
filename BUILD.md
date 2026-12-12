# Building Hydroid

Hydroid builds on Linux (Ubuntu 24.04, or WSL2 on Windows). The result is one PS5 app,
`dist/PPSA00000`: the engine. Each game app is a copy of it with the game's name, icon and
settings (see [PORTING.md](PORTING.md)). This repository's own app is Roblox: the engine packed
as `PPSA26384` by `tools/make_release.sh` (see [README.md](README.md)).

## 1. What you need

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

The build fetches the rest itself: Boost (`third_party/fetch-boost.sh`) and mbedTLS
(`third_party/build-mbedtls.sh`).

Every path has a default under `~/ps5/` (see the top of `title/build-title.sh`); set the
variables above when yours are elsewhere.

## 2. Build the engine

### One command (Ubuntu 24.04 or WSL2)

```bash
bash tools/build-local.sh
```

This follows the CI steps: it installs the apt packages it needs, fetches PS5_Vulkan,
the payload SDK, ps5-opengl, the Android NDK, Vulkan headers, Boost, dynarmic and
astc-encoder, builds the signing tool and runtime, then builds the title. Downloads and
build trees go under `~/ps5/hydroid-build` (set `HYDROID_BUILD_ROOT` to change that).
It also downloads the release RADV driver (Vulkan) from the project's `radv-release`
GitHub release, so games run on Vulkan. If that release is not reachable, the build
still succeeds and the title runs on OpenGL ES; set `HYDROID_RADV=0` to skip the
download (and remove `PS5_Vulkan/.deps/native/radv-release` to force GLES).
`REQUIRE_RADV=1` makes a missing driver fail the build instead (CI sets it). No
FFmpeg is built: the video player is stubbed, as in CI.

The script finishes by packing the Roblox app with `tools/make_release.sh`:
`dist/PPSA26384` (and `dist/PPSA26384.zip`). Put the Roblox XAPK/APK in `/data/hydroid/games/`
on the console, then copy the folder to `/data/homebrew/`.

To build RADV yourself instead, run PS5_Vulkan's `tools/build-radv.sh release` after
`tools/setup-native-dependencies.sh`; it needs Mesa's host tools (LLVM/Clang, libclc,
SPIRV-Tools, glslang; see `.github/workflows/radv.yml`). It writes
`.deps/native/radv-release/lib/libvulkan_radeon.ps5.a`, which `build-title.sh` links
automatically.

### By hand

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
(`title/console-missing.txt`). Pack the Roblox app with:

```bash
bash tools/make_release.sh dist
```

That makes `dist/PPSA26384` and `dist/PPSA26384.zip`.

## 3. Make a game's app

```bash
python3 tools/make_app.py games/temple-run-2 --engine dist/PPSA00000
```

This makes `dist/PPSA26379`: the engine with that game's title id, name, icon and background.

## 4. Put it on the PS5

1. Copy the app's folder (e.g. `dist/PPSA26379`) to `/data/homebrew/` on the console (FTP).
2. Put your copy of the game (`.apk`, `.xapk`, `.apks` or `.apkm`) in its `game` folder.
3. Start it from the home screen.

For the Roblox app (`PPSA26384`), put the file in `/data/hydroid/games/` instead: an update
replaces the app's own folder, and the file there would be lost.

After a new build, `PS5=<console IP> bash tools/upload.sh PPSA26379` sends only what changed.
For Roblox: `PS5=<console IP> bash tools/upload.sh PPSA26384`.

## 5. Read the log

Each app writes `android.log` in its folder (`/data/homebrew/<title id>/android.log`), and
streams it live while it runs:

```bash
python3 tools/live_log.py --host <console IP>
```
