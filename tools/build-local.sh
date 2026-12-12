#!/usr/bin/env bash
# Build the PS5 title on a local Ubuntu 24.04 host (native or WSL2), following
# the same steps as .github/workflows/build.yml:
#   PS5_Vulkan's toolchain, payload SDK, signing tool and runtime;
#   the published RADV release driver (Vulkan); Vulkan headers; ps5-opengl;
#   the Android NDK; Boost, dynarmic and astc-encoder; then title/build-title.sh.
#
# Vulkan is on when the RADV release is available; without it the title links
# with Vulkan off and the game uses GLES. No FFmpeg is built: the video player
# is stubbed (as in CI).
#
#   bash tools/build-local.sh
#
# Downloads and build trees go under $HYDROID_BUILD_ROOT
# (default ~/ps5/hydroid-build), except PS5_Vulkan's own .deps cache.
# Needs ~10 GB free and a few GB of RAM.
set -euo pipefail

repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
root=${HYDROID_BUILD_ROOT:-$HOME/ps5/hydroid-build}
# The PS5_Vulkan revision the published RADV driver is built with: the link
# recipe and the driver's SDK must match (the same pin as build.yml).
ps5_vulkan_commit=7f492b4c6f67a4e8c8c67a4272cfeef22abea9cc

vk=$root/PS5_Vulkan
payload_fork=$root/PS5_PayloadSDK
sdk=$vk/.deps/native/ps5-payload-sdk
ndk=$root/android-ndk-r27c
opengl_sdk=$root/ps5-opengl-sdk/sdk
vulkan_headers=$root/vulkan-headers/include
boost=$root/boost
dyn_src=$root/dynarmic
dyn_out=$root/build-dynarmic
astc_src=$root/astc-encoder
astc_out=$root/build-astc-ps5
mbedtls_src=$root/mbedtls
mbedtls_out=$root/build-mbedtls

say() { printf '==> %s\n' "$*"; }

[[ $(uname -s) == Linux ]] || {
    echo "run this inside Ubuntu 24.04 (WSL2 or native Linux)" >&2
    exit 2
}

# 1. Host packages. The script installs them if any are missing.
missing=()
for command in git curl wget unzip zip tar make python3 \
    clang-18 clang++-18 lld-18 llvm-ar-18 llvm-ranlib-18 llvm-nm-18 \
    llvm-readelf-18 cmake ninja; do
    command -v "$command" >/dev/null || missing+=("$command")
done
if (( ${#missing[@]} )); then
    say "Missing host packages: ${missing[*]}"
    say "Installing them with apt (sudo will ask for your password)"
    sudo apt-get update
    sudo apt-get install -y \
        clang-18 lld-18 llvm-18 libclang-rt-18-dev \
        cmake ninja-build python3-mako python3-markupsafe \
        git curl wget zip unzip make rsync
fi

mkdir -p "$root"

# 2. PS5_Vulkan: its toolchain, payload SDK, signing tool and runtime.
if [[ ! -d $vk/.git ]]; then
    say "Cloning PS5_Vulkan"
    git clone --depth 1 https://github.com/Mihawk-99/PS5_Vulkan.git "$vk"
fi
if [[ $(git -C "$vk" rev-parse HEAD) != "$ps5_vulkan_commit" ]]; then
    say "Checking out the pinned PS5_Vulkan revision"
    git -C "$vk" fetch --depth 1 origin "$ps5_vulkan_commit"
    git -C "$vk" checkout --detach FETCH_HEAD
fi
if [[ ! -d $payload_fork/.git ]]; then
    say "Cloning the pinned PS5 payload SDK fork"
    git clone https://github.com/Mihawk-99/PS5_PayloadSDK.git "$payload_fork"
fi
# zlib.net intermittently serves a bad copy; try the upstream GitHub release
# first. setup-native-dependencies.sh verifies the same hash, and falls back
# to its own download if this one did not work.
zlib_dir=$vk/.deps/native/zlib
zlib_archive=$zlib_dir/zlib-1.3.2.tar.gz
zlib_hash=bb329a0a2cd0274d05519d61c667c062e06990d72e125ee2dfa8de64f0119d16
mkdir -p "$zlib_dir"
if ! { [[ -f $zlib_archive ]] &&
    echo "$zlib_hash  $zlib_archive" | sha256sum -c --strict --status; }; then
    for url in \
        https://github.com/madler/zlib/releases/download/v1.3.2/zlib-1.3.2.tar.gz \
        https://zlib.net/fossils/zlib-1.3.2.tar.gz; do
        if curl -fL --retry 5 --retry-all-errors --connect-timeout 20 -o "$zlib_archive" "$url" &&
            echo "$zlib_hash  $zlib_archive" | sha256sum -c --strict --status; then
            break
        fi
        rm -f "$zlib_archive"
    done
fi
say "Installing the payload SDK and zlib"
PS5_PAYLOAD_SDK_FORK=$payload_fork bash "$vk/tools/setup-native-dependencies.sh"
say "Building the clean-room libc and ps5-native-tool"
(cd "$vk" && bash tools/rebuild-libc.sh)
# title/build-title.sh signs with build/host/ps5-native-tool; the runtime
# reproducer compiled the same tool into build/runtime-shim.
mkdir -p "$vk/build/host"
cp "$vk/build/runtime-shim/ps5-native-tool" "$vk/build/host/ps5-native-tool"

# 3. The RADV release driver (Vulkan). The app workflow publishes it as the
#    radv-release GitHub release; fetching it makes this build match CI and
#    turns Vulkan on. Without it the title still builds and runs on GLES.
radv_dir=$vk/.deps/native/radv-release
radv_url=${HYDROID_RADV_URL:-https://github.com/donoigabriel6-a11y/roblox-ps5/releases/download/radv-release}
if [[ ${HYDROID_RADV:-1} != 0 && ! -f $radv_dir/lib/libvulkan_radeon.ps5.a ]]; then
    say "Fetching the RADV release driver (Vulkan)"
    radv_tmp=$(mktemp -d)
    if curl -fsSL --retry 3 -o "$radv_tmp/libvulkan_radeon.ps5.a" \
            "$radv_url/libvulkan_radeon.ps5.a" &&
        curl -fsSL --retry 3 -o "$radv_tmp/SHA256SUMS" "$radv_url/SHA256SUMS"; then
        expected=$(awk '/libvulkan_radeon\.ps5\.a$/ { print $1 }' "$radv_tmp/SHA256SUMS")
        actual=$(sha256sum "$radv_tmp/libvulkan_radeon.ps5.a" | awk '{ print $1 }')
        if [[ -z $expected || $expected != "$actual" ]]; then
            rm -rf "$radv_tmp"
            echo "RADV checksum mismatch: expected '$expected', got '$actual'" >&2
            exit 1
        fi
        mkdir -p "$radv_dir/lib"
        mv "$radv_tmp/libvulkan_radeon.ps5.a" "$radv_dir/lib/"
        curl -fsSL --retry 3 -o "$radv_dir/PROVENANCE.txt" "$radv_url/PROVENANCE.txt" || true
        say "RADV ready: Vulkan on"
    else
        say "RADV release unavailable: Vulkan off, the game runs on OpenGL ES"
    fi
    rm -rf "$radv_tmp"
fi

# 4. Vulkan headers for the Vulkan bridge's compile. With RADV fetched above,
#    the title links it; without it, vk_ps5.c's weak vk_icdGetInstanceProcAddr
#    leaves Vulkan off at run time.
if [[ ! -f $vulkan_headers/vulkan/vulkan.h ]]; then
    say "Fetching Vulkan headers"
    git clone --depth 1 https://github.com/KhronosGroup/Vulkan-Headers.git "$root/vulkan-headers"
fi

# 5. ps5-opengl SDK 1.0.2, restored to the layout the build expects.
if [[ ! -f $opengl_sdk/lib/libPS5OpenGL.a ]]; then
    say "Downloading ps5-opengl SDK 1.0.2"
    opengl_raw=$root/ps5-opengl-sdk-raw
    mkdir -p "$opengl_raw"
    wget -q https://github.com/darkxex/ps5-opengl/releases/download/v1.0.2/ps5-opengl-sdk-1.0.2.tar.gz \
        -O "$root/ps5-opengl.tar.gz"
    tar -xzf "$root/ps5-opengl.tar.gz" -C "$opengl_raw" --strip-components=1
    mkdir -p "$opengl_sdk"
    cp -r "$opengl_raw/sdk/." "$opengl_sdk/"
fi

# 6. Android NDK r27c.
if [[ ! -d $ndk ]]; then
    say "Downloading Android NDK r27c"
    wget -q https://dl.google.com/android/repository/android-ndk-r27c-linux.zip \
        -O "$root/ndk.zip"
    unzip -q "$root/ndk.zip" -d "$root"
    rm -f "$root/ndk.zip"
fi

# 7. Build-time dependencies. build-title.sh builds mbedTLS itself; these are
#    the sources it needs to exist first.
if [[ ! -f $boost/boost/version.hpp ]]; then
    say "Fetching Boost headers"
    bash "$repo/third_party/fetch-boost.sh" "$boost"
fi
if [[ ! -d $dyn_src/.git ]]; then
    say "Cloning dynarmic"
    git clone --depth 1 https://github.com/lioncash/dynarmic.git "$dyn_src"
fi
if [[ ! -d $astc_src/Source ]]; then
    say "Cloning astc-encoder 4.8.0"
    git clone --depth 1 -b 4.8.0 https://github.com/ARM-software/astc-encoder.git "$astc_src"
fi

# 8. The title.
say "Building the PS5 title (Vulkan when RADV is present; video player disabled)"
cd "$repo"
PS5_VULKAN=$vk \
PS5_PAYLOAD_SDK=$sdk \
PS5_OPENGL_PREFIX=$opengl_sdk \
VULKAN_HEADERS=$vulkan_headers \
ANDROID_NDK=$ndk \
BOOST_DIR=$boost \
DYNARMIC_SRC=$dyn_src \
DYNARMIC_OUT=$dyn_out \
ASTC_SRC=$astc_src \
ASTC_PS5_OUT=$astc_out \
MBEDTLS_SRC=$mbedtls_src \
MBEDTLS_OUT=$mbedtls_out \
SKIP_FFMPEG=1 \
bash title/build-title.sh

title=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["titleId"])' \
    "$repo/title/sce_sys/param.json")
say "Engine built: $repo/dist/$title"

# 9. The Roblox app: the engine plus this repository's root sce_sys/
#    (PPSA26384, Roblox's name and art) and single_game.txt
#    (com.roblox.client). The game itself is the user's own XAPK.
say "Packing the Roblox app"
bash "$repo/tools/make_release.sh" "$repo/dist"
id=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["titleId"])' \
    "$repo/sce_sys/param.json")
say "Done: $repo/dist/$id (zip: $repo/dist/$id.zip)"
say "Copy that folder to the console's /data/homebrew/ (FTP), and put the Roblox XAPK in /data/hydroid/games/."
