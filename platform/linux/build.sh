#!/bin/sh
# Cross build of nxhost for aarch64 Linux on an x86_64 or arm64 machine with Docker: platform/linux/build.sh <base game title ID> [ninja arguments]
# → platform/linux/build/<title ID>/nxhost_<title ID>. The image (platform/linux/Dockerfile, NX_CROSS_IMAGE to use another) is built on first use. SDL3: platform/linux/sysroot
# (include/SDL3 and lib/libSDL3.so copied from the target system) when it is there, else SDL3 built from source (platform/linux/build-sdl3.sh)
set -e
GAME=${1:?usage: platform/linux/build.sh <base game title ID>}; shift
ROOT=$(cd "$(dirname "$0")/../.." && pwd); . "$ROOT/platform/linux/common.sh"
SYS=platform/linux/sysroot
if [ ! -f "$ROOT/$SYS/include/SDL3/SDL.h" ]; then
  [ -f "$ROOT/platform/linux/build/sdl3/out/include/SDL3/SDL.h" ] || "$ROOT/platform/linux/build-sdl3.sh" >/dev/null
  SYS=platform/linux/build/sdl3/out
fi
nx_run "cmake -S platform/linux/host -B platform/linux/build/$GAME -G Ninja -DCMAKE_TOOLCHAIN_FILE=/src/platform/linux/host/aarch64-clang.cmake -DGAME=$GAME -DNX_SYSROOT=/src/$SYS >/dev/null && ninja -C platform/linux/build/$GAME $*"
