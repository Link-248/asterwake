# libnxhost.so: the Horizon host (dm/host) and the parts of dm/gfx that are not Metal, for Android arm64-v8a, API 33+ (android/PORTING.md).
# Configure with the NDK's toolchain file and a game profile (there is no default game, as in dm/host/Makefile):
#   cmake -S android/host -B <build> -G Ninja -DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=33 -DGAME=<title ID>
#   cmake --build <build>
# The launcher APK builds one host per game instead: -DNX_GAMES=<title ID>,<title ID>,… makes libnxhost_<title ID>.so for each (the same sources, each with its own
# profile header), and no plain nxhost or nxreplay (android/app/src/main/cpp/CMakeLists.txt links a libnxlaunch_<title ID>.so to each)
# The Apple-only sources are left out. NVN replays on Vulkan (dm/gfx/vk_android); audio output, AAC, H.264 and input are Android implementations (dm/host/android,
# dm/host/plat/movie_avc_android.c). The rest of their entry points come from dm/gfx/nvn/android_stub.c, which logs [RED] lines (what the Vulkan replay does not do yet,
# Vulkan and OpenGL games on Metal).
cmake_minimum_required(VERSION 3.22)
project(nxhost C CXX ASM)

if(NOT ANDROID OR NOT CMAKE_ANDROID_ARCH_ABI STREQUAL "arm64-v8a")
  message(FATAL_ERROR "libnxhost is built for Android arm64-v8a only: use the NDK toolchain file with -DANDROID_ABI=arm64-v8a")
endif()
if(NX_GAMES)
  string(REPLACE "," ";" NX_GAME_LIST "${NX_GAMES}")
elseif(NOT GAME)
  message(FATAL_ERROR "GAME is not set: -DGAME=<base game title ID> (the profiles are in dm/games), or -DNX_GAMES=<title ID>,… for one host per game")
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)

get_filename_component(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
# Source paths in the libraries (__FILE__ in log lines, debug info) relative to the repository, not the build machine's folders
add_compile_options(-ffile-prefix-map=${ROOT}/=)
# ThinLTO + ARM64 baseline-safe codegen: -moutline-atomics uses LSE single-instruction atomics on ARMv8.1+ phones while falling back cleanly to LL/SC on ARMv8.0;
# -fno-omit-frame-pointer -momit-leaf-frame-pointer keeps x29 unwind chains intact for dm_backtrace (crash.c) while keeping leaf functions lean.
option(NX_LTO "Build Android native targets with ThinLTO" ON)
set(NX_LTO_COMPILE $<$<BOOL:${NX_LTO}>:-flto=thin>)
set(NX_LTO_LINK $<$<BOOL:${NX_LTO}>:-flto=thin;-Wl,--thinlto-jobs=all;-Wl,--thinlto-cache-dir=${CMAKE_CURRENT_BINARY_DIR}/thinlto-cache>)
set(SCAN_SOURCE ${ROOT}/dm/tools/rewrite_scan.c)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${SCAN_SOURCE}")
file(SHA256 "${SCAN_SOURCE}" SCAN_SHA256)
add_library(rewrite_scan SHARED ${SCAN_SOURCE})
target_compile_definitions(rewrite_scan PRIVATE REWRITE_SOURCE_SHA256="${SCAN_SHA256}")
target_compile_options(rewrite_scan PRIVATE -O3 -moutline-atomics -Wall -Wextra ${NX_LTO_COMPILE})
target_link_options(rewrite_scan PRIVATE ${NX_LTO_LINK})
# The translator of 32-bit games' code (dm/tools/arm32_module.py loads it)
add_library(nxarm32 SHARED ${ROOT}/dm/tools/arm32_xlate.c)
target_compile_definitions(nxarm32 PRIVATE ARM32_LIBRARY)
target_include_directories(nxarm32 PRIVATE ${ROOT}/dm/host)
target_compile_options(nxarm32 PRIVATE -O3 -fno-strict-aliasing -moutline-atomics -Wall -Wno-unused-function ${NX_LTO_COMPILE})
target_link_options(nxarm32 PRIVATE ${NX_LTO_LINK})

set(HOST ${ROOT}/dm/host)
set(GFX ${ROOT}/dm/gfx)
set(TP ${ROOT}/dm/third_party)
# The shader split loads the decoder in its own Android service process.
add_subdirectory(${TP}/ooz ${CMAKE_CURRENT_BINARY_DIR}/ooz)

set(GEN ${CMAKE_CURRENT_BINARY_DIR}/gen)
file(GLOB companion_api CONFIGURE_DEPENDS "${TP}/*/aw_companion.h")
get_filename_component(companion_src "${companion_api}" DIRECTORY)
add_subdirectory("${companion_src}" ${CMAKE_CURRENT_BINARY_DIR}/companion)

# Mach-O assembly → ELF assembly (macho_asm_to_elf.py), so the Apple sources stay as they are
set(ASM_IN ${HOST}/entry.S ${HOST}/arm32_entry.S ${GFX}/nvn/nvn_entry.S ${GFX}/nvn/nvn_thunks.S)
set(ASM_OUT)
foreach(s ${ASM_IN})
  get_filename_component(n ${s} NAME_WE)
  set(o ${GEN}/asm/${n}.S)
  add_custom_command(OUTPUT ${o}
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/macho_asm_to_elf.py ${s} ${o}
    DEPENDS ${s} ${CMAKE_CURRENT_SOURCE_DIR}/macho_asm_to_elf.py)
  list(APPEND ASM_OUT ${o})
endforeach()

# The host: every C file of dm/host but the Apple-only ones (the same wildcard as the Makefile, so a new hle_*.c needs no change here)
file(GLOB HOST_C CONFIGURE_DEPENDS ${HOST}/*.c)
# The calls from a 32-bit game's code into the host, one thunk for each kind
file(GLOB_RECURSE ARM32_IN CONFIGURE_DEPENDS ${HOST}/*.c ${GFX}/*.c)
add_custom_command(OUTPUT ${GEN}/arm32/arm32_thunks.h
  COMMAND ${Python3_EXECUTABLE} ${ROOT}/dm/tools/arm32_thunks.py ${GEN}/arm32/arm32_thunks.h
  DEPENDS ${ROOT}/dm/tools/arm32_thunks.py ${ROOT}/dm/tools/arm32_exceptions.py ${ROOT}/dm/tools/gen_arm32_bridges.py ${ARM32_IN})
set_source_files_properties(${HOST}/arm32_bridge.c PROPERTIES OBJECT_DEPENDS ${GEN}/arm32/arm32_thunks.h INCLUDE_DIRECTORIES ${GEN}/arm32)
list(REMOVE_ITEM HOST_C ${HOST}/hle_movie_avc.c)   # VideoToolbox: dm/host/plat/movie_avc_android.c stands in
list(APPEND HOST_C ${HOST}/plat/plat_android.c ${HOST}/plat/movie_avc_android.c ${HOST}/plat/front_android.c)
# Local wireless (nn::ldn) over IP: pokopia-native's portable co-op module, wired by dm/host/hle_coop.c and inert unless DM_COOP is set. The module is a pinned
# third-party source the tree vendors separately (dm/third_party/pokopia-coop by default; -DNX_COOP_VENDOR_DIR=<dir> builds against a copy elsewhere). Where it is absent
# the host builds as before: NX_COOP_VENDOR=0, dm_coop_node() is NULL and every hook keeps its offline answer
# Tested dependency: Dittobyte/Recompia runtime/third_party/pokopia-coop at 75dae2f2ccdada74e6b8ba12ea7de30560a84221.
# Preserve the MIT originals' notices and Recompia extension attribution. Vendoring/licence changes are a separate maintainer-owned version bump.
set(NX_COOP_VENDOR_DIR "${TP}/pokopia-coop" CACHE PATH "The portable co-op module's sources (coop.h and its .c files)")
set(NX_COOP_VENDOR 0)
if(EXISTS "${NX_COOP_VENDOR_DIR}/coop.h")
  set(COOP_C)
  if(NOT EXISTS "${NX_COOP_VENDOR_DIR}/coop_int.h")
    message(FATAL_ERROR "Incomplete co-op module: missing coop_int.h in NX_COOP_VENDOR_DIR")
  endif()
  foreach(part ldn vnet mpnet plat auth disc)
    if(NOT EXISTS "${NX_COOP_VENDOR_DIR}/coop_${part}.c")
      message(FATAL_ERROR "Incomplete co-op module: missing coop_${part}.c in NX_COOP_VENDOR_DIR")
    endif()
    list(APPEND COOP_C "${NX_COOP_VENDOR_DIR}/coop_${part}.c")
  endforeach()
  list(APPEND HOST_C ${COOP_C})
  set(NX_COOP_VENDOR 1)
else()
  message(STATUS "co-op module not found at ${NX_COOP_VENDOR_DIR}: local wireless stays offline (NX_COOP_VENDOR=0)")
endif()
# Audio (AAudio, in hle_audio.c), AAC and H.264 (AMediaCodec), input, motion, rumble and the JNI bindings: dm/host/android
file(GLOB HOST_ANDROID_C CONFIGURE_DEPENDS ${HOST}/android/*.c)
list(APPEND HOST_C ${HOST_ANDROID_C})
# dm/gfx without Metal: the NVN front (hle_nvn.c and its C helpers), nn::vi, nvdrv, the CPU texture code; android_stub.c answers for nvn_mtl.m, hle_vk.m, hle_gl.m and the other .m files
file(GLOB GFX_C CONFIGURE_DEPENDS ${GFX}/*.c ${GFX}/nvn/*.c ${GFX}/tex/*.c ${GFX}/vk_android/*.c)   # vk_android: the NVN → Vulkan replay
# FSR 4.1.2 Lite (dm/gfx/vk_android/fsr4npu, GPL-3.0-or-later): the Upscaler's FSR 4.1 Lite mode on the phone's NPU (vka_ndsr_fsr4.inc)
if(NX_FSR4_LITE)
  file(GLOB FSR4_C CONFIGURE_DEPENDS ${GFX}/vk_android/fsr4npu/*.c)
  list(APPEND GFX_C ${FSR4_C})
  if(NX_NPU_SUPPORT)
    list(REMOVE_ITEM GFX_C ${GFX}/vk_android/fsr4npu/fsr4_qnn.c ${GFX}/vk_android/vka_fsr4_qnn.c)
    list(APPEND GFX_C ${CMAKE_CURRENT_LIST_DIR}/../npu/client.c)
    set_source_files_properties(${CMAKE_CURRENT_LIST_DIR}/../npu/client.c PROPERTIES INCLUDE_DIRECTORIES "${GFX}/vk_android")
  endif()
endif()
# Lossless Scaling frame generation (dm/gfx/vk_android/lsfg, ported from Eden): GPL-3.0-or-later, so a libnxhost.so built with it (the default) is GPL-3.0-or-later as a whole
# (android/README.md, android/NOTICE.md). -DNX_LSFG=OFF (Gradle -PnxLsfg=false) leaves it out: the rest of nxnative is MIT, and vka_framegen.c then reports "not in this build"
option(NX_LSFG "Lossless Scaling frame generation (GPL-3.0-or-later)" ON)
if(NX_LSFG)
  file(GLOB LSFG_C CONFIGURE_DEPENDS ${GFX}/vk_android/lsfg/*.c)
  list(APPEND GFX_C ${LSFG_C})
  if(NX_HEXAGON_HOST)
    file(GLOB HEXAGON_C CONFIGURE_DEPENDS "${NX_HEXAGON_HOST}/lsfg_npu_*.c")
    add_library(nxhexagon STATIC ${HEXAGON_C})
    target_include_directories(nxhexagon PUBLIC "${NX_HEXAGON_HOST}")
    target_compile_options(nxhexagon PRIVATE -O2 -ffp-contract=off -moutline-atomics -fvisibility=hidden ${NX_LTO_COMPILE})
    target_compile_definitions(nxhexagon PRIVATE _GNU_SOURCE)
  endif()
endif()

# Hot compute/graphics/audio/texture translation units compiled at -O3 (still inheriting -fno-strict-aliasing and frame-pointer rules from nxhost).
file(GLOB HOT_O3_C CONFIGURE_DEPENDS
  ${GFX}/vk_android/*.c
  ${GFX}/vk_android/lsfg/*.c
  ${GFX}/vk_android/fsr4npu/*.c
  ${GFX}/tex/*.c)
list(APPEND HOT_O3_C ${GFX}/nvn/nvn_dirty.c ${GFX}/nvn/nvn_tex.c ${HOST}/hle_audren.c ${HOST}/hle_audren_svc.c ${HOST}/audio_sync.c)
set_source_files_properties(${HOT_O3_C} PROPERTIES COMPILE_OPTIONS "-O3;-fvectorize;-funroll-loops")

# libvpx (VP8 / VP9 movies), as the Makefile builds it: its arm64 configuration is plain NEON C
file(GLOB_RECURSE VPX_C CONFIGURE_DEPENDS ${TP}/libvpx/*.c)
add_library(vpx STATIC ${VPX_C})
target_include_directories(vpx PRIVATE ${TP}/libvpx ${TP}/libvpx/config)
target_compile_options(vpx PRIVATE -O3 -w)

# zstd's decompressor (one file, dm/third_party/zstd): the Vulkan replay's shader library stores its SPIR-V modules as zstd frames (vka_shlib.c)
add_library(zstddec STATIC ${TP}/zstd/zstddeclib.c)
target_compile_options(zstddec PRIVATE -O3 -w -moutline-atomics -fvisibility=hidden ${NX_LTO_COMPILE})

# The pinned, header-only NX reader is shared by the launcher picker and each game host.
include(FetchContent)
FetchContent_Declare(nxformat
  URL "https://codeload.github.com/fab918/nxformat/tar.gz/5945353a297884108240dd496ad00462961942a4"
  URL_HASH SHA256=b33b9b05d476bab9b215ea4b6bd8c726d7ddfe7d39e3248435c1f45589604b0b
)
FetchContent_GetProperties(nxformat)
if(NOT nxformat_POPULATED)
  FetchContent_Populate(nxformat)
endif()
add_library(nxarchive SHARED ${HOST}/nx_image.cpp)
target_compile_features(nxarchive PRIVATE cxx_std_17)
target_compile_definitions(nxarchive PRIVATE DM_NXFORMAT)
target_compile_options(nxarchive PRIVATE -O2 -moutline-atomics -Wall -Wextra -fvisibility=hidden ${NX_LTO_COMPILE})
target_link_options(nxarchive PRIVATE ${NX_LTO_LINK})
target_include_directories(nxarchive PRIVATE ${nxformat_SOURCE_DIR}/reader ${TP}/zstd-zbic/lib)
target_link_libraries(nxarchive PRIVATE zstddec)

# The opt-in conversion worker and the reader use the same pinned source. Only the worker loads the Rust library.
find_program(NX_CARGO cargo REQUIRED)
find_package(Git REQUIRED)
get_filename_component(nx_ndk_bin "${CMAKE_C_COMPILER}" DIRECTORY)
string(REPLACE "android-" "" nx_api "${ANDROID_PLATFORM}")
set(nx_cc "${nx_ndk_bin}/aarch64-linux-android${nx_api}-clang")
if(CMAKE_HOST_WIN32)
  string(APPEND nx_cc ".cmd")
endif()
set(nx_ffi "${nxformat_SOURCE_DIR}/ffi")
set(nx_stage "${CMAKE_CURRENT_BINARY_DIR}/nxformat-src")
set(nx_patch "${CMAKE_CURRENT_SOURCE_DIR}/nxformat-android.patch")
set(nx_cargo_dir "${CMAKE_CURRENT_BINARY_DIR}/nxformat-cargo")
set(nx_converter "${nx_cargo_dir}/aarch64-linux-android/release/libnxformat.so")
file(GLOB_RECURSE nx_rust_src CONFIGURE_DEPENDS "${nx_ffi}/src/*.rs" "${nxformat_SOURCE_DIR}/packer/src/*.rs")
add_custom_command(OUTPUT "${nx_converter}"
  # Android gives an app search access to ancestors such as /data. Keep directory reads inside the staged tree.
  COMMAND "${CMAKE_COMMAND}" -E copy_directory "${nx_ffi}" "${nx_stage}/ffi"
  COMMAND "${CMAKE_COMMAND}" -E copy_directory "${nxformat_SOURCE_DIR}/packer" "${nx_stage}/packer"
  COMMAND "${CMAKE_COMMAND}" -E copy "${CMAKE_CURRENT_SOURCE_DIR}/nx_restore.rs" "${nx_stage}/packer/src/import/restore.rs"
  COMMAND "${CMAKE_COMMAND}" -E chdir "${nx_stage}" "${GIT_EXECUTABLE}" apply --no-index "${nx_patch}"
  COMMAND "${CMAKE_COMMAND}" -E env
    "CC_aarch64_linux_android=${nx_cc}" "AR_aarch64_linux_android=${CMAKE_AR}"
    "CARGO_TARGET_AARCH64_LINUX_ANDROID_LINKER=${nx_cc}"
    "CARGO_TARGET_AARCH64_LINUX_ANDROID_RUSTFLAGS=-C link-arg=-Wl,-z,max-page-size=16384 --remap-path-prefix=$ENV{HOME}=~"   # panic messages name source files: not with the builder's home folder
    "${NX_CARGO}" build --release --locked --manifest-path "${nx_stage}/ffi/Cargo.toml"
    --target aarch64-linux-android --target-dir "${nx_cargo_dir}"
  DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/nx_restore.rs" "${nx_patch}" ${nx_rust_src} "${nx_ffi}/Cargo.lock" "${nx_ffi}/Cargo.toml" "${nx_ffi}/build.rs" "${nxformat_SOURCE_DIR}/packer/Cargo.toml"
  VERBATIM)
add_custom_target(nxformat_build DEPENDS "${nx_converter}")
add_library(nxformat SHARED IMPORTED)
set_target_properties(nxformat PROPERTIES
  IMPORTED_LOCATION "${nx_converter}"
  INTERFACE_INCLUDE_DIRECTORIES "${nx_ffi}/include"
)
add_library(nxconvert_jni SHARED "${CMAKE_CURRENT_SOURCE_DIR}/nxconvert_jni.c")
add_dependencies(nxconvert_jni nxformat_build)
target_compile_options(nxconvert_jni PRIVATE -O2 -moutline-atomics -Wall -Wextra -fvisibility=hidden ${NX_LTO_COMPILE})
target_link_options(nxconvert_jni PRIVATE ${NX_LTO_LINK})
target_link_libraries(nxconvert_jni PRIVATE nxformat log)

# dav1d (AV1 movies, dm/third_party/dav1d): C sources and per-bit-depth wrappers
file(GLOB DAV1D_C CONFIGURE_DEPENDS ${TP}/dav1d/src/*.c ${TP}/dav1d/config/tmpl/*.c)
list(FILTER DAV1D_C EXCLUDE REGEX "_tmpl\\.c$")
list(APPEND DAV1D_C ${TP}/dav1d/src/arm/cpu.c)
# and its arm64 assembly (the NEON / dotprod / i8mm / SVE kernels, picked at run time by src/arm/cpu.c), with dav1d_config/config.h ahead of the vendored config, whose non-Apple
# block turns the assembly off: C only, a 2560x1440 AV1 frame of Fire Emblem Fortune's Weave's heaviest movie (NR14_00, 50-73 Mbit/s) took 18-21 ms of the submitting thread on the Pad 3
file(GLOB DAV1D_S CONFIGURE_DEPENDS ${TP}/dav1d/src/arm/64/*.S)
list(FILTER DAV1D_S EXCLUDE REGEX "(_tmpl|/util)\\.S$")
add_library(dav1d STATIC ${DAV1D_C} ${DAV1D_S})
target_include_directories(dav1d PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/dav1d_config ${TP}/dav1d ${TP}/dav1d/include ${TP}/dav1d/config)
target_compile_options(dav1d PRIVATE $<$<COMPILE_LANGUAGE:C>:-O3> -w -fvisibility=hidden)
target_compile_definitions(dav1d PRIVATE _GNU_SOURCE)

# A named host compiles its title profile. The generic host loads the selected pack at runtime. The game profile header, as dm/host/Makefile makes it (game.py header), goes into gen/<game>
function(nxhost_add tgt game)
  set(GAME_H ${GEN}/${game}/game_profile.h)
  set(sources ${HOST_C})
  if(game STREQUAL "generic")
    # Game-specific Android files register observation gates in their constructors.
    # The shared host takes the common platform interface and the handlers of the gates that the rewriter places
    # without a profile: sead_wide.c (sead_view.py) and those of version_gates.py. A gate without its handler does nothing.
    list(REMOVE_ITEM sources ${HOST_ANDROID_C})
    list(APPEND sources ${HOST}/android/aac_android.c ${HOST}/android/input_android.c
                        ${HOST}/android/input_map.c ${HOST}/android/jni_android.c
                        ${HOST}/android/sead_wide.c ${HOST}/android/dkb_wide.c ${HOST}/android/oot_wide.c
                        ${HOST}/android/mtf_wide.c ${HOST}/android/mtf_size.c ${HOST}/android/mtf_glyph.c
                        ${HOST}/android/pkp_aspect.c ${HOST}/android/pkp_ui43.c)
  endif()
  add_library(${tgt} SHARED ${sources} ${GFX_C} ${ASM_OUT} ${GAME_H})
  if(game STREQUAL "generic")
    set(defaults ${CMAKE_CURRENT_SOURCE_DIR}/generic)
    add_custom_command(OUTPUT ${GAME_H}
      COMMAND ${Python3_EXECUTABLE} ${ROOT}/dm/games/game.py generic-header ${defaults} ${GAME_H}
      DEPENDS ${defaults}/game.tsv ${ROOT}/dm/games/game.py)
    target_sources(${tgt} PRIVATE ${defaults}/generic_profile.c)
    target_compile_definitions(${tgt} PRIVATE DM_GENERIC_HOST=1)
    target_include_directories(${tgt} PRIVATE ${defaults})
  else()
    add_custom_command(OUTPUT ${GAME_H}
      COMMAND ${Python3_EXECUTABLE} ${ROOT}/dm/games/game.py header ${game} ${GAME_H}
      DEPENDS ${ROOT}/dm/games/${game}/game.tsv ${ROOT}/dm/games/game.py
      COMMENT "game profile ${game}")
    # The profile's prewarm seed list (vk_prewarm.bin, when it has one) as bytes for the Vulkan replay (vka_pso.c pw_load; dm/gfx/vk_android/vka_pwlist.h). A target that runs at
    # every build (a seed file added after CMake configured would not be seen by a DEPENDS list); game.py writes the header only when it changes
    set(SEED_H ${GEN}/${game}/vk_prewarm_seed.h)
    add_custom_target(${tgt}_seed COMMAND ${Python3_EXECUTABLE} ${ROOT}/dm/games/game.py seed ${game} ${SEED_H} BYPRODUCTS ${SEED_H} COMMENT "prewarm seed ${game}")
    set(EDIT_FILE ${ROOT}/dm/games/${game}/shader_edits.bin)
    if(EXISTS "${EDIT_FILE}")
      set(EDIT_ASM ${GEN}/${game}/profile_edits.S)
      set(EDIT_SYM nx_shader_edits)
      configure_file("${CMAKE_CURRENT_SOURCE_DIR}/profile_edits.S.in" "${EDIT_ASM}" @ONLY)
      set_source_files_properties("${EDIT_ASM}" PROPERTIES OBJECT_DEPENDS "${EDIT_FILE}")
      target_sources(${tgt} PRIVATE "${EDIT_ASM}")
      target_compile_definitions(${tgt} PRIVATE NX_PROFILE_EDITS=1)
      # Edits the player can turn off (DM_VK_PROFILE_EDITS_OPTIONAL=0), in a table of their own
      set(EDIT_FILE ${ROOT}/dm/games/${game}/shader_edits_optional.bin)
      if(EXISTS "${EDIT_FILE}")
        set(EDIT_ASM ${GEN}/${game}/profile_edits_optional.S)
        set(EDIT_SYM nx_shader_edits_optional)
        configure_file("${CMAKE_CURRENT_SOURCE_DIR}/profile_edits.S.in" "${EDIT_ASM}" @ONLY)
        set_source_files_properties("${EDIT_ASM}" PROPERTIES OBJECT_DEPENDS "${EDIT_FILE}")
        target_sources(${tgt} PRIVATE "${EDIT_ASM}")
        target_compile_definitions(${tgt} PRIVATE NX_PROFILE_EDITS_OPTIONAL=1)
      endif()
    endif()
    add_dependencies(${tgt} ${tgt}_seed)
  endif()
  target_include_directories(${tgt} PRIVATE ${GEN}/${game} ${GFX}/nvn/include ${TP}/vulkan-headers/include ${TP}/libvpx ${TP}/libvpx/config ${TP}/dav1d/include ${TP}/stb_vorbis ${HOST} ${NX_COOP_VENDOR_DIR})
  if(TARGET nxhexagon)
    target_link_libraries(${tgt} PRIVATE nxhexagon)
    target_compile_definitions(${tgt} PRIVATE NX_HEXAGON)
  endif()
  # DM_NUP_ZSTD: compressed files of a NUP container are decompressed with zstddec (dm/host/nup_image.h)
  if(NX_FSR4_LITE)
    target_compile_definitions(${tgt} PRIVATE NX_FSR4_LITE)
  endif()
  if(NX_MLFG)
    target_compile_definitions(${tgt} PRIVATE NX_FSR4_NPU=1)
  endif()
  target_compile_definitions(${tgt} PRIVATE _GNU_SOURCE DM_NUP_ZSTD DM_NXFORMAT NX_COOP_VENDOR=${NX_COOP_VENDOR} $<$<BOOL:${NX_LSFG}>:NX_LSFG>)
  # On in every build tested on devices since Dev 671 (until Dev 730 only the private build script set them): vertex and index ranges with holes and geometry in sparse
  # buffers, the release library's debug calls, an interrupted heavy compute compile tried once more, and those compiles saved every 120 s
  target_compile_definitions(${tgt} PRIVATE DM_VK_GEOM_TRIAL=1 DM_VK_SPARSE_GEOMETRY=1 DM_RELEASE_DIAGNOSTICS_TRIAL=1 DM_VK_HC_CHUNK_SEC=120 DM_VK_HC_RETRY=1)
  # Host and NVN C/C++ build at -O2 with -fno-strict-aliasing (guest pointer casting / packed NVN state structs) and ThinLTO; hot replay/audio/deswizzle/dirty sources
  # override to -O3 above. Hidden visibility: the assembly reaches C symbols with adrp, which a shared library allows only for symbols it binds itself.
  # -Wno-format: the host prints uint64_t with %ll* (unsigned long long on Darwin, unsigned long on Linux: the same 64 bits).
  target_compile_options(${tgt} PRIVATE -g
    $<$<COMPILE_LANGUAGE:C,CXX>:-O2;-Wall;-Wno-unused-function;-Wno-format;-fvisibility=hidden;-fno-strict-aliasing;-moutline-atomics;-fno-omit-frame-pointer;-momit-leaf-frame-pointer;${NX_LTO_COMPILE}>)
  target_link_options(${tgt} PRIVATE -Wl,-Bsymbolic -Wl,--no-undefined -Wl,--error-limit=0 -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/libnxhost.map ${NX_LTO_LINK})
  set_target_properties(${tgt} PROPERTIES LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/libnxhost.map)
  target_link_libraries(${tgt} PRIVATE aw_companion vpx dav1d zstddec nxarchive aaudio mediandk android log m dl z)   # libvulkan.so is opened at run time (vka_dev.c)
endfunction()

if(NX_GAMES)
  nxhost_add(nxhost_generic generic)
  foreach(g ${NX_GAME_LIST})
    if(NOT g MATCHES "^[0-9A-F]+$" OR NOT EXISTS ${ROOT}/dm/games/${g}/game.tsv)
      message(FATAL_ERROR "NX_GAMES: ${g} is not a profile in dm/games")
    endif()
    nxhost_add(nxhost_${g} ${g})
  endforeach()
else()
  nxhost_add(nxhost ${GAME})
endif()

# Custom GPU drivers (DM_VK_DRIVER, android/README.md "Custom GPU drivers"): libadrenotools and liblinkernsbypass (BSD-2-Clause, dm/third_party/libadrenotools), as Eden loads Turnip.
# libnxadreno.so is the loader; libhook_impl.so and libmain_hook.so are the hooks it loads into a linker namespace of its own (they must keep these names). The host opens
# libnxadreno.so only when DM_VK_DRIVER names a driver (vka_driver.c): linkernsbypass's constructor patches dlopen's page, so the system driver path loads none of this
set(ADT ${TP}/libadrenotools)
add_library(nx_linkernsbypass STATIC ${ADT}/lib/linkernsbypass/android_linker_ns.cpp ${ADT}/lib/linkernsbypass/elf_soname_patcher.cpp)
target_include_directories(nx_linkernsbypass PUBLIC ${ADT}/lib/linkernsbypass)
target_compile_options(nx_linkernsbypass PRIVATE -O2 -w -fPIC)
add_library(nxadreno SHARED ${ADT}/src/driver.cpp)
target_include_directories(nxadreno PRIVATE ${ADT}/include ${ADT})
target_compile_options(nxadreno PRIVATE -O2 -w)
target_link_libraries(nxadreno PRIVATE nx_linkernsbypass android log dl)
add_library(hook_impl SHARED ${ADT}/src/hook/hook_impl.cpp ${CMAKE_CURRENT_SOURCE_DIR}/adreno_binder_compat.c)
target_include_directories(hook_impl PRIVATE ${ADT}/include)
target_compile_options(hook_impl PRIVATE -O2 -w)
# Each driver namespace preloads hook_impl, not main_hook. Its Binder annotation
# must be in that namespace's global lookup group to satisfy a driver's imports.
target_link_options(hook_impl PRIVATE -Wl,-z,global)
set_target_properties(hook_impl PROPERTIES CXX_VISIBILITY_PRESET hidden)
target_link_libraries(hook_impl PRIVATE nx_linkernsbypass android log dl)
add_library(main_hook SHARED ${ADT}/src/hook/main_hook.c)
target_include_directories(main_hook PRIVATE ${ADT}/include)
target_compile_options(main_hook PRIVATE -O2 -w)
target_link_options(main_hook PRIVATE -Wl,-z,global)
target_link_libraries(main_hook PRIVATE hook_impl)

# nxreplay: the frame replayer, an executable for adb shell (pushed beside libnxhost.so, run with LD_LIBRARY_PATH; android/TESTING.md "Frame capture and replay"). Gradle does not
# build it (the APK does not carry it): cmake --build <build> --target nxreplay
if(NOT NX_GAMES)
  add_executable(nxreplay EXCLUDE_FROM_ALL nxreplay.c)
  target_compile_options(nxreplay PRIVATE -O2 -moutline-atomics ${NX_LTO_COMPILE})
  target_link_options(nxreplay PRIVATE ${NX_LTO_LINK})
  target_link_libraries(nxreplay PRIVATE nxhost)
  # nxoodle: the game's own Oodle decoder on the phone for a PC packer (DM_OODLE_SERVE tool mode, nxoodle.c); not in the APK either: --target nxoodle
  add_executable(nxoodle EXCLUDE_FROM_ALL nxoodle.c)
  target_compile_options(nxoodle PRIVATE -O2 -moutline-atomics ${NX_LTO_COMPILE})
  target_link_options(nxoodle PRIVATE ${NX_LTO_LINK})
  target_link_libraries(nxoodle PRIVATE nxhost)
endif()
