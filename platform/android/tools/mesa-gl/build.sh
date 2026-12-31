#!/bin/sh
# build.sh <mesa checkout> <work dir>: Mesa's OpenGL on Vulkan (Zink) for games that draw with OpenGL, as <work dir>/mesa-gl.zip (libEGL_aw.so, libgallium_dri.so, meta.json, LICENSE.txt).
# Mesa at MESA_COMMIT with host-vulkan.patch: Zink takes Vulkan from the renderer (zink_set_host_vulkan, runtime/vulkan/vka_guestgl.c), and EGL's surfaceless platform makes windows for the
# console's display. No Android platform and libdrm linked in, so the libraries need only what an app may load. The checkout must be clean; an existing <work dir>/build is only updated.
# Needs ANDROID_NDK_HOME (r28), meson, ninja and bison 3 or newer on PATH. A rebuild does not reproduce the zip byte for byte: put its SHA-256 in app/build.gradle.
set -eu
MESA_COMMIT=01638af585b5
src=$1 work=$2 here=$(cd "$(dirname "$0")" && pwd)
bin=$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/$(uname -s | tr '[:upper:]' '[:lower:]')-x86_64/bin
if [ "$src" != "$work/src" ]; then   # (a source already patched there is built as it is)
  mkdir -p "$work/src"; git -C "$src" archive "$MESA_COMMIT" | tar -x -C "$work/src"; patch -s -p1 -d "$work/src" < "$here/host-vulkan.patch"; src=$work/src
fi
cat > "$work/cross.ini" <<EOF
[binaries]
ar = '$bin/llvm-ar'
c = ['$bin/aarch64-linux-android31-clang']
cpp = ['$bin/aarch64-linux-android31-clang++', '-fno-exceptions', '-fno-unwind-tables', '-fno-asynchronous-unwind-tables', '-static-libstdc++']
c_ld = 'lld'
cpp_ld = 'lld'
strip = '$bin/llvm-strip'
pkg-config = ['/usr/bin/false']

[host_machine]
system = 'android'
cpu_family = 'aarch64'
cpu = 'armv8'
endian = 'little'
EOF
[ -f "$work/build/build.ninja" ] || meson setup "$work/build" "$src" --cross-file="$work/cross.ini" -Dbuildtype=release -Db_lto=false -Db_ndebug=true -Dplatforms= -Dplatform-sdk-version=31 \
  -Dandroid-libbacktrace=disabled -Dgallium-drivers=zink -Dvulkan-drivers= -Dopengl=true -Dgles1=disabled -Dgles2=enabled -Degl=enabled -Degl-lib-suffix=_aw -Dunversion-libgallium=true \
  -Dglx=disabled -Dgbm=disabled -Dllvm=disabled -Dexpat=disabled -Dzstd=disabled -Dlibunwind=disabled -Dvalgrind=disabled \
  --force-fallback-for=libdrm -Dallow-fallback-for=libdrm -Dlibdrm:default_library=static -Dcpp_args=-Wno-c++11-narrowing
ninja -C "$work/build" -j "${JOBS:-4}" src/egl/libEGL_aw.so src/gallium/targets/dri/libgallium_dri.so
rm -rf "$work/zip" "$work/mesa-gl.zip"; mkdir -p "$work/zip"
for l in egl/libEGL_aw.so gallium/targets/dri/libgallium_dri.so; do "$bin/llvm-strip" -o "$work/zip/$(basename $l)" "$work/build/src/$l"; done
# an app may load only these; the page size must be 16 KB or more for newer phones
if "$bin/llvm-readelf" -d "$work"/zip/*.so | grep NEEDED | grep -v '\[\(libgallium_dri\|libc\|libm\|libdl\|liblog\|libz\|libsync\|libandroid\|libnativewindow\)\.so\]'; then echo "needs a library an app cannot load" >&2; exit 1; fi
cp "$here/LICENSE.txt" "$here/meta.json" "$work/zip/"
(cd "$work/zip" && zip -q -9 -X ../mesa-gl.zip libEGL_aw.so libgallium_dri.so meta.json LICENSE.txt)
shasum -a 256 "$work/mesa-gl.zip"
