# The launcher's native side, one pair per game the APK runs (NX_GAMES, from Gradle's nxGames): libnxhost_<title ID>.so from android/host (the host, with that game's
# profile compiled in) and libnxlaunch_<title ID>.so, the JNI shim that starts it (nxlaunch.c), linked to that host. The game's process loads only its own pair (Native.load).
# The additional generic pair runs profiles prepared from imported dumps.
# All are linked for 16 KB pages (Android 15+ devices may use them; NDK 28 does this by default, the flag keeps it explicit)
cmake_minimum_required(VERSION 3.22)
project(nxlaunch C)
if(NOT NX_GAMES)
  message(FATAL_ERROR "NX_GAMES is not set: -DNX_GAMES=<title ID>,… (build.gradle passes nxGames)")
endif()
set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -Wl,-z,max-page-size=16384 -Wl,-z,common-page-size=16384")
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../../../host ${CMAKE_CURRENT_BINARY_DIR}/host)
# Source paths in nxlaunch (__FILE__, debug info) relative to the repository, not the build machine's folders; android/host sets the same for the hosts
get_filename_component(NX_REPO_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../../../.. ABSOLUTE)
add_compile_options(-ffile-prefix-map=${NX_REPO_ROOT}/=)
set(NX_LAUNCH_LTO_COMPILE $<$<BOOL:${NX_LTO}>:-flto=thin>)
set(NX_LAUNCH_LTO_LINK $<$<BOOL:${NX_LTO}>:-flto=thin;-Wl,--thinlto-jobs=all;-Wl,--thinlto-cache-dir=${CMAKE_CURRENT_BINARY_DIR}/thinlto-cache>)
string(REPLACE "," ";" games "${NX_GAMES}")
foreach(g generic ${games})
  add_library(nxlaunch_${g} SHARED nxlaunch.c companion_jni.c)
  target_include_directories(nxlaunch_${g} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../dm/host/android ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../dm/gfx/vk_android)   # the host's launcher interface
  target_compile_options(nxlaunch_${g} PRIVATE -O2 -g -Wall -Wextra -Wno-unused-parameter -fno-strict-aliasing -moutline-atomics -fno-omit-frame-pointer -momit-leaf-frame-pointer ${NX_LAUNCH_LTO_COMPILE})
  target_link_options(nxlaunch_${g} PRIVATE -Wl,--no-undefined ${NX_LAUNCH_LTO_LINK})
  target_link_libraries(nxlaunch_${g} PRIVATE nxhost_${g} android log)
endforeach()

# Independent of game profiles so the launcher can test the installed drivers.
add_library(nxaccelerator SHARED npu_device.c)
target_include_directories(nxaccelerator PRIVATE ${NX_REPO_ROOT}/dm/host/android)
target_compile_options(nxaccelerator PRIVATE -O2 -g -Wall -Wextra -moutline-atomics -fvisibility=hidden ${NX_LAUNCH_LTO_COMPILE})
target_link_options(nxaccelerator PRIVATE -Wl,--no-undefined ${NX_LAUNCH_LTO_LINK})
target_link_libraries(nxaccelerator PRIVATE neuralnetworks dl)

add_library(nximport_zstd SHARED nsp_zstd.c)
target_include_directories(nximport_zstd PRIVATE ${NX_REPO_ROOT}/dm/third_party/zstd-zbic/lib)
target_compile_options(nximport_zstd PRIVATE -O3 -g -Wall -Wextra -moutline-atomics -fvisibility=hidden ${NX_LAUNCH_LTO_COMPILE})
target_link_options(nximport_zstd PRIVATE -Wl,--no-undefined ${NX_LAUNCH_LTO_LINK})
target_link_libraries(nximport_zstd PRIVATE zstddec)
