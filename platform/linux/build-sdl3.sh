#!/bin/sh
# Builds SDL3 for aarch64 Linux from source (git tag SDL3_VER, default release-3.4.2) in the cross image, with Wayland, X11 and PipeWire / PulseAudio / ALSA:
# the headers and library the host links against when there is no platform/linux/sysroot (a copy of the target system's, platform/linux/README.md), and the copy the AppImage carries (platform/linux/appimage/build-appimage.sh).
# Output: platform/linux/build/sdl3/out/{include/SDL3,lib/libSDL3.so*}
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd); VER=${SDL3_VER:-release-3.4.2}; . "$ROOT/platform/linux/common.sh"
[ -d "$ROOT/platform/linux/build/sdl3/src" ] || git clone -q --depth 1 -b "$VER" https://github.com/libsdl-org/SDL "$ROOT/platform/linux/build/sdl3/src"
nx_run "cmake -S platform/linux/build/sdl3/src -B platform/linux/build/sdl3/b -G Ninja -DCMAKE_TOOLCHAIN_FILE=/src/platform/linux/host/aarch64-clang.cmake -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/src/platform/linux/build/sdl3/out -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF -DSDL_KMSDRM=OFF -DSDL_OPENGL=OFF -DSDL_OPENGLES=OFF -DSDL_X11_XTEST=OFF -DSDL_UNIX_CONSOLE_BUILD=OFF >/dev/null && ninja -C platform/linux/build/sdl3/b install >/dev/null"
ls "$ROOT/platform/linux/build/sdl3/out/lib/"libSDL3.so*
