#!/bin/bash
# build-universal.sh <clean mesa worktree> <work dir>: a Turnip for Adreno 6xx/7xx/8xx (the default driver).
# Mesa c5ef4bd (the commit StevenMXZ/Adreno-Tools-Drivers v40 "Turnip v27.0.0-R3" was built from) with that repo's device-support
# patches (PICK.txt: branch A8xx with four files from v40 that fit this Mesa; its later A8xx context recovery and Gen8 profiles), minus the two
# Adreno 740 UBWC patches behind its open reports (#13 second-screen white lines on the Thor Max, #6 flicker on the Retroid Pocket 6,
# #5 a candidate): a7xx/0001-oneui-ubwc-hint and common/tu-vauzi-mutable-ubwc.
# Runtime changes keep the existing cache ID. Only forced sysmem omits a shader
# variant, so that mode also hashes sysmem-binning into its cache UUID.
# Needs ANDROID_NDK_HOME (r28), meson, ninja and bison 3 or newer on PATH. A rebuild does not reproduce the zip byte for byte: put its SHA-256 in build.gradle.
set -euo pipefail
MESA_COMMIT=c5ef4bdfabf2e1a76d5e41ab8e5d75ddbc121275
API=35
src=$1 work=$2 here=$(cd "$(dirname "$0")" && pwd)
base=$here/patches ours=$here/..
bin=$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/$(uname -s | tr '[:upper:]' '[:lower:]')-x86_64/bin
[ "$(git -C "$src" rev-parse HEAD)" = "$MESA_COMMIT" ] || { echo "mesa tree is not at $MESA_COMMIT" >&2; exit 1; }
[ -z "$(git -C "$src" status --porcelain)" ] || { echo "mesa tree is not clean: make a fresh worktree" >&2; exit 1; }
mkdir -p "$work/zip"
ids=()   # files folded into tu-build-id
used=()   # every file applied, for the check below
pa() { echo "patch $1"; git -C "$src" apply "$2"; used+=("$2"); }   # not in the build id
ap() { pa "$1" "$2"; ids+=("$2"); }
sc() { echo "script $1"; (cd "$src" && python3 -B "$base/$1"); used+=("$base/$1"); }   # not in the build id
py() { sc "$1"; ids+=("$base/$1"); }

ap a8xx/0001 "$base/a8xx/0001-device-compatibility.patch"
for s in a8xx/apply_a8xx_gpus.py a8xx/a8xx_gpu_ids.py a7xx/apply_a7xx_gen1_quirks.py; do py "$s"; done
for s in android/fix_gralloc_flushall.py android/add_aimapper_gralloc.py android/add_ubwc_swapchain_usage.py; do   # Android image handling: no shader effect
  sc "$s"
done
for p in "$base"/a8xx/mesh-and-compute/*.patch; do ap "mesh/$(basename "$p")" "$p"; done   # (v40's; PICK.txt)
ap a8xx/0002 "$base/a8xx/0002-scope-pipeline-and-mesh-to-a8xx.patch"
# a6xx/0001 (D32S8 LRZ fast-clear, experimental) not applied: it removes upstream's A630/A650 hang workaround, and no 6xx is here to test it
ap a6xx/0002 "$base/a6xx/0002-kgsl-context-recovery.patch"
py a8xx/restore_gen8_profiles.py
for s in a8xx/apply_a8xx_cat4_rpt.py a8xx/a8xx_resolve_cr_cntl.py a8xx/a8xx_lrz_color_mask.py; do py "$s"; done
ap quickcap "$ours/quickcap.patch"
pa pcache-ref "$ours/pcache-ref.patch"   # loading only: not in the build id
pa anon-pages "$ours/anon-pages.patch"   # image memory of the app's own pages, where the app asks (DM_VK_IMG_ANON): not in the build id
pa spill-memory "$ours/spill-memory.patch"   # the register allocator's tables in far less memory (same code out): not in the build id
pa shader-memory "$ours/shader-memory.patch"   # one copy of each shader's code in place of two: not in the build id
pa compute-state "$ours/compute-state.patch"   # a compute program already bound is not emitted again: not in the build id
for p in pcache-used-only cs-trim sysmem-binning query-waits a8xx/indexed-draw; do
  pa "$p" "$base/$p.patch"
done
pa merge-speed "$base/merge-speed.patch"   # large shaders compile faster, same code out: not in the build id
pa compiler-storage "$base/compiler-storage.patch"   # reuse register arrays and group block storage
pa compiler-visits "$base/compiler-visits.patch"   # visit fewer unchanged blocks, preserving the original order and shader code
pa a740-fixes "$base/a740-fixes.patch"   # commands only, no shader code: not in the build id, so games keep their pipelines (TU_BR_REGS=0, TU_SPILL_WFI=0 turn them off)
pa sparse-a740 "$base/sparse-a740.patch"   # sparse residency images on the Adreno 740 (Mario Kart World's largest textures at full size): no shader code, not in the build id
pa compiler-initialize "$base/compiler-initialize.patch"   # Initialize allocator state before use.
pa compiler-index "$base/compiler-index.patch"   # Look up register ranges directly. Keep the same choice order.
pa paired "$base/paired.patch"   # Only marked fragment libraries can omit an unused alternate.
pa twins "$base/twins.patch"   # A marked fragment library also writes its whole-number texture forms, the same bytes as compiled ones: not in the build id
pa init-sync "$base/init-sync.patch"   # caches cleared and idle after a command buffer's fixed registers too: commands only, not in the build id (TU_INIT_SYNC=0 turns it off)
# Every patch in these folders is applied above or named here with its reason (sparse.patch was left behind unnoticed at aw404). The zip's meta.json then lists what went in
python3 - "$here/.." "$here/meta-universal.json" "$work/zip/meta.json" "${used[@]}" <<'PY'
import hashlib, json, os, sys
top, meta, out, *used = sys.argv[1:]
left_out = {'oqnowfi.patch': 'no wait after an occlusion query: the GPU hung twice; query-waits.patch groups the waits instead',
            'sparse.patch': "Mesa 944ddb8's (build.sh sparse); universal/patches/sparse-a740.patch is its successor"}
rel = lambda f: os.path.relpath(os.path.realpath(f), os.path.realpath(top))
used = {rel(f): hashlib.sha256(open(f, 'rb').read()).hexdigest()[:12] for f in used}
have = {rel(os.path.join(d, f)) for d, _, fs in os.walk(top) for f in fs if f.endswith('.patch')}
if missing := sorted(have - used.keys() - left_out.keys()): sys.exit('not applied, and not named in left_out: ' + ', '.join(missing))
if wrong := sorted(left_out.keys() & used.keys()): sys.exit('applied, but named in left_out: ' + ', '.join(wrong))
m = json.load(open(meta)); m['patches'] = dict(sorted(used.items())); m['left_out'] = left_out
with open(out, 'w') as f: json.dump(m, f, indent=2, ensure_ascii=False); f.write('\n')
PY
sysmem_key=$(shasum -a 256 "$base/sysmem-binning.patch" | cut -c1-16)
name=turnip-c5ef-universal   # (the driver's own name keeps the test builds' _oq: players' picks and pipeline caches are stored under it)
build_id=$( { echo "$MESA_COMMIT"; cat "${ids[@]}"; } | shasum -a 1 | cut -d' ' -f1)
echo "tu-build-id $build_id"

cat > "$work/cross.ini" <<EOF
[binaries]
ar = '$bin/llvm-ar'
c = ['$bin/aarch64-linux-android$API-clang']
cpp = ['$bin/aarch64-linux-android$API-clang++', '-fno-exceptions', '-fno-unwind-tables', '-fno-asynchronous-unwind-tables', '-static-libstdc++']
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
meson setup "$work/build" "$src" --cross-file="$work/cross.ini" -Dbuildtype=release -Db_lto=false -Dstrip=false -Db_ndebug=true \
  -Dplatforms=android -Dplatform-sdk-version=$API -Dandroid-stub=true -Dandroid-libbacktrace=disabled -Dgallium-drivers= -Dvulkan-drivers=freedreno \
  -Dfreedreno-kmds=kgsl -Dvulkan-beta=true -Dllvm=disabled -Dgles1=disabled -Dgles2=disabled -Dopengl=false -Dglx=disabled -Degl=disabled -Dzstd=disabled \
  -Dexpat=disabled -Dvalgrind=disabled -Dlibunwind=disabled -Dperfetto=false -Dvideo-codecs= -Dtu-build-id="$build_id" "-Dcpp_args=-Wno-c++11-narrowing -DTU_SYSMEM_KEY=0x${sysmem_key}ULL"
ninja -C "$work/build" src/freedreno/vulkan/libvulkan_freedreno.so
"$bin/llvm-strip" -o "$work/zip/libvulkan_freedreno.so" "$work/build/src/freedreno/vulkan/libvulkan_freedreno.so"
rm -f "$work/$name.zip"
(cd "$work/zip" && zip -q -X "../$name.zip" libvulkan_freedreno.so meta.json)
shasum -a 256 "$work/$name.zip"
