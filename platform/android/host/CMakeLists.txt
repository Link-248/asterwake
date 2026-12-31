# libnxhost.so: the game process (runtime/: one folder for each module) for Android arm64-v8a, API 33+ (platform/android/PORTING.md).
# The launcher APK builds it through app/src/main/cpp/CMakeLists.txt. Alone, with the NDK's toolchain file:
#   cmake -S platform/android/host -B <build> -G Ninja -DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=33
#   cmake --build <build>
cmake_minimum_required(VERSION 3.22)
project(nxhost C CXX ASM)

if(NOT ANDROID OR NOT CMAKE_ANDROID_ARCH_ABI STREQUAL "arm64-v8a")
  message(FATAL_ERROR "libnxhost is built for Android arm64-v8a only: use the NDK toolchain file with -DANDROID_ABI=arm64-v8a")
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)

get_filename_component(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
# Source paths in the libraries (__FILE__ in log lines, debug info) relative to the repository, not the build machine's folders
add_compile_options(-ffile-prefix-map=${ROOT}/=)
add_library(rewrite_scan SHARED ${ROOT}/prepare/rewrite/rewrite_scan.c)
target_compile_options(rewrite_scan PRIVATE -O3 -Wall -Wextra)
# The translator of 32-bit games' code (prepare/rewrite/arm32_module.py loads it)
add_library(nxarm32 SHARED ${ROOT}/prepare/rewrite/arm32_xlate.c)
target_compile_definitions(nxarm32 PRIVATE ARM32_LIBRARY)
target_include_directories(nxarm32 PRIVATE ${ROOT}/runtime)
target_compile_options(nxarm32 PRIVATE -O2 -Wall -Wno-unused-function)
# CRI CRILAYLA decompressor for CRI CPK archives (prepare/formats/cpk.py loads it through ctypes)
add_library(nxcpk SHARED ${ROOT}/prepare/formats/cpk_crilayla.c)
target_compile_options(nxcpk PRIVATE -O3 -Wall -Wextra -Werror)

set(RUNTIME ${ROOT}/runtime)
set(TP ${ROOT}/third_party)
# The shader split loads the decoder in its own Android service process.
add_subdirectory(${TP}/ooz ${CMAKE_CURRENT_BINARY_DIR}/ooz)

set(GEN ${CMAKE_CURRENT_BINARY_DIR}/gen)
file(GLOB companion_api CONFIGURE_DEPENDS "${TP}/*/aw_companion.h")
get_filename_component(companion_src "${companion_api}" DIRECTORY)
add_subdirectory("${companion_src}" ${CMAKE_CURRENT_BINARY_DIR}/companion)

# Mach-O assembly → ELF assembly (macho_asm_to_elf.py), so the Apple sources stay as they are
set(ASM_IN ${RUNTIME}/guest/entry.S ${RUNTIME}/guest/arm32_entry.S ${RUNTIME}/nvn/nvn_entry.S ${RUNTIME}/nvn/nvn_thunks.S)
set(ASM_OUT)
foreach(s ${ASM_IN})
  get_filename_component(n ${s} NAME_WE)
  set(o ${GEN}/asm/${n}.S)
  add_custom_command(OUTPUT ${o}
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/macho_asm_to_elf.py ${s} ${o}
    DEPENDS ${s} ${CMAKE_CURRENT_SOURCE_DIR}/macho_asm_to_elf.py)
  list(APPEND ASM_OUT ${o})
endforeach()

# Every C file of every module: a new file needs no change here. The renderer's optional parts, in folders of their own, follow below
file(GLOB HOST_C CONFIGURE_DEPENDS ${RUNTIME}/*/*.c)
list(FILTER HOST_C EXCLUDE REGEX "/runtime/tests/")
# The calls from a 32-bit game's code into the host, one thunk for each kind
file(GLOB_RECURSE ARM32_IN CONFIGURE_DEPENDS ${RUNTIME}/*.c)
add_custom_command(OUTPUT ${GEN}/arm32/arm32_thunks.h
  COMMAND ${Python3_EXECUTABLE} ${ROOT}/prepare/rewrite/arm32_thunks.py ${GEN}/arm32/arm32_thunks.h
  DEPENDS ${ROOT}/prepare/rewrite/arm32_thunks.py ${ROOT}/prepare/rewrite/arm32_exceptions.py ${ROOT}/prepare/rewrite/arm32_types.py ${ARM32_IN})
set_source_files_properties(${RUNTIME}/guest/arm32_bridge.c PROPERTIES OBJECT_DEPENDS ${GEN}/arm32/arm32_thunks.h INCLUDE_DIRECTORIES ${GEN}/arm32)
# Local wireless (nn::ldn) over IP: pokopia-native's portable co-op module, wired by runtime/services/hle_coop.c and inert unless DM_COOP is set. The module is a pinned
# third-party source the tree vendors separately (third_party/pokopia-coop by default; -DNX_COOP_VENDOR_DIR=<dir> builds against a copy elsewhere). Where it is absent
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
# FSR 4.1.2 Lite (runtime/vulkan/fsr4npu, GPL-3.0-or-later): the Upscaler's FSR 4.1 Lite mode on the phone's NPU (vka_ndsr.c)
if(NX_FSR4_LITE)
  file(GLOB FSR4_C CONFIGURE_DEPENDS ${RUNTIME}/vulkan/fsr4npu/*.c)
  list(APPEND HOST_C ${FSR4_C})
  if(NX_NPU_SUPPORT)
    list(REMOVE_ITEM HOST_C ${RUNTIME}/vulkan/fsr4npu/fsr4_qnn.c ${RUNTIME}/vulkan/vka_fsr4_qnn.c)
    list(APPEND HOST_C ${CMAKE_CURRENT_LIST_DIR}/../npu/client.c)
    set_source_files_properties(${CMAKE_CURRENT_LIST_DIR}/../npu/client.c PROPERTIES INCLUDE_DIRECTORIES "${RUNTIME}")
  endif()
endif()
# Lossless Scaling frame generation (runtime/vulkan/lsfg, ported from Eden): GPL-3.0-or-later, so a libnxhost.so built with it (the default) is GPL-3.0-or-later as a whole
# (platform/android/README.md, platform/android/NOTICE.md). -DNX_LSFG=OFF (Gradle -PnxLsfg=false) leaves it out: the rest of nxnative is MIT, and vka_framegen.c then reports "not in this build"
option(NX_LSFG "Lossless Scaling frame generation (GPL-3.0-or-later)" ON)
if(NX_LSFG)
  file(GLOB LSFG_C CONFIGURE_DEPENDS ${RUNTIME}/vulkan/lsfg/*.c)
  list(APPEND HOST_C ${LSFG_C})
  if(NX_HEXAGON_HOST)
    file(GLOB HEXAGON_C CONFIGURE_DEPENDS "${NX_HEXAGON_HOST}/lsfg_npu_*.c")
    add_library(nxhexagon STATIC ${HEXAGON_C})
    target_include_directories(nxhexagon PUBLIC "${NX_HEXAGON_HOST}")
    target_compile_options(nxhexagon PRIVATE -O2 -ffp-contract=off -fvisibility=hidden)
    target_compile_definitions(nxhexagon PRIVATE _GNU_SOURCE)
  endif()
endif()

# libvpx (VP8 / VP9 movies), as the Makefile builds it: its arm64 configuration is plain NEON C
file(GLOB_RECURSE VPX_C CONFIGURE_DEPENDS ${TP}/libvpx/*.c)
add_library(vpx STATIC ${VPX_C})
target_include_directories(vpx PRIVATE ${TP}/libvpx ${TP}/libvpx/config)
target_compile_options(vpx PRIVATE -O2 -w)

# zstd's decompressor (one file, third_party/zstd): the Vulkan replay's shader library stores its SPIR-V modules as zstd frames (vka_shlib.c)
add_library(zstddec STATIC ${TP}/zstd/zstddeclib.c)
target_compile_options(zstddec PRIVATE -O2 -w -fvisibility=hidden)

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
add_library(nxarchive SHARED ${RUNTIME}/files/nx_image.cpp)
target_compile_features(nxarchive PRIVATE cxx_std_17)
target_compile_definitions(nxarchive PRIVATE DM_NXFORMAT)
target_compile_options(nxarchive PRIVATE -O2 -Wall -Wextra -fvisibility=hidden)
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
target_link_libraries(nxconvert_jni PRIVATE nxformat log)

# dav1d (AV1 movies, third_party/dav1d): C sources and per-bit-depth wrappers
file(GLOB DAV1D_C CONFIGURE_DEPENDS ${TP}/dav1d/src/*.c ${TP}/dav1d/config/tmpl/*.c)
list(FILTER DAV1D_C EXCLUDE REGEX "_tmpl\\.c$")
list(APPEND DAV1D_C ${TP}/dav1d/src/arm/cpu.c)
# and its arm64 assembly (the NEON / dotprod / i8mm / SVE kernels, picked at run time by src/arm/cpu.c), with dav1d_config/config.h ahead of the vendored config, whose non-Apple
# block turns the assembly off: C only, a 2560x1440 AV1 frame of Fire Emblem Fortune's Weave's heaviest movie (NR14_00, 50-73 Mbit/s) took 18-21 ms of the submitting thread on the Pad 3
file(GLOB DAV1D_S CONFIGURE_DEPENDS ${TP}/dav1d/src/arm/64/*.S)
list(FILTER DAV1D_S EXCLUDE REGEX "(_tmpl|/util)\\.S$")
add_library(dav1d STATIC ${DAV1D_C} ${DAV1D_S})
target_include_directories(dav1d PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/dav1d_config ${TP}/dav1d ${TP}/dav1d/include ${TP}/dav1d/config)
target_compile_options(dav1d PRIVATE -O2 -w -fvisibility=hidden)
target_compile_definitions(dav1d PRIVATE _GNU_SOURCE)

# One host runs every game: it takes the selected game's settings from the launcher at run time (runtime/base/generic_profile.h). game.py writes the rest, the
# tables that name the exact build they are for. The gates' handlers (runtime/extras) do nothing unless the rewriter placed their gate in the game
set(GAME_H ${GEN}/game_profile.h)
file(GLOB PROFILES CONFIGURE_DEPENDS ${ROOT}/titles/*/game.tsv ${ROOT}/titles/*/patches.py)
add_custom_command(OUTPUT ${GAME_H}
  COMMAND ${Python3_EXECUTABLE} ${ROOT}/prepare/survey/game.py generic-header ${RUNTIME}/base ${GAME_H}
  DEPENDS ${RUNTIME}/base/game.tsv ${RUNTIME}/base/generic_profile.h ${ROOT}/prepare/survey/game.py ${PROFILES})
add_library(nxhost SHARED ${HOST_C} ${ASM_OUT} ${GAME_H})
target_compile_definitions(nxhost PRIVATE DM_GENERIC_HOST=1)
target_include_directories(nxhost PRIVATE ${GEN} ${RUNTIME} ${ROOT} ${TP}/vulkan-headers/include ${TP}/libvpx ${TP}/libvpx/config ${TP}/dav1d/include ${TP}/stb_vorbis ${NX_COOP_VENDOR_DIR})
if(TARGET nxhexagon)
  target_link_libraries(nxhost PRIVATE nxhexagon)
  target_compile_definitions(nxhost PRIVATE NX_HEXAGON)
endif()
# DM_NUP_ZSTD: compressed files of a NUP container are decompressed with zstddec (runtime/files/nup_image.h)
if(NX_FSR4_LITE)
  target_compile_definitions(nxhost PRIVATE NX_FSR4_LITE)
endif()
if(NX_MLFG)
  target_compile_definitions(nxhost PRIVATE NX_FSR4_NPU=1)
endif()
target_compile_definitions(nxhost PRIVATE _GNU_SOURCE DM_NUP_ZSTD DM_NXFORMAT NX_COOP_VENDOR=${NX_COOP_VENDOR} $<$<BOOL:${NX_LSFG}>:NX_LSFG>)
# On in every build tested on devices since Dev 671 (until Dev 730 only the private build script set them): vertex and index ranges with holes and geometry in sparse
# buffers, the release library's debug calls, an interrupted heavy compute compile tried once more, and those compiles saved every 120 s
target_compile_definitions(nxhost PRIVATE DM_VK_GEOM_TRIAL=1 DM_VK_SPARSE_GEOMETRY=1 DM_RELEASE_DIAGNOSTICS_TRIAL=1 DM_VK_HC_CHUNK_SEC=120 DM_VK_HC_RETRY=1)
# -fno-strict-aliasing: the host reads the game's packed structures through casts. Hidden visibility: the assembly reaches C symbols with adrp, which a shared library allows only
# for symbols it binds itself. -Wno-format: the host prints uint64_t with %ll* (unsigned long long on Darwin, unsigned long on Linux: the same 64 bits)
target_compile_options(nxhost PRIVATE -O2 -fno-strict-aliasing -g -Wall -Wno-unused-function -Wno-format -fvisibility=hidden)
target_link_options(nxhost PRIVATE -Wl,-Bsymbolic -Wl,--no-undefined -Wl,--error-limit=0 -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/libnxhost.map)
set_target_properties(nxhost PROPERTIES LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/libnxhost.map)
target_link_libraries(nxhost PRIVATE aw_companion vpx dav1d zstddec nxarchive aaudio mediandk android log m dl z)   # libvulkan.so is opened at run time (vka_dev.c)

# Custom GPU drivers (DM_VK_DRIVER, platform/android/README.md "Custom GPU drivers"): libadrenotools and liblinkernsbypass (BSD-2-Clause, third_party/libadrenotools), as Eden loads Turnip.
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

# nxreplay: the frame replayer, an executable for adb shell (pushed beside libnxhost.so, run with LD_LIBRARY_PATH; platform/android/TESTING.md "Frame capture and replay"). Gradle does not
# build it (the APK does not carry it): cmake --build <build> --target nxreplay
add_executable(nxreplay EXCLUDE_FROM_ALL nxreplay.c)
target_link_libraries(nxreplay PRIVATE nxhost)
# nxoodle: the game's own Oodle decoder on the phone for a PC packer (DM_OODLE_SERVE tool mode, nxoodle.c); not in the APK either: --target nxoodle
add_executable(nxoodle EXCLUDE_FROM_ALL nxoodle.c)
target_link_libraries(nxoodle PRIVATE nxhost)
