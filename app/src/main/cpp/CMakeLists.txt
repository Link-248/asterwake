# The launcher's native side: libnxhost.so from platform/android/host, the host that runs every game, and libnxlaunch.so, the JNI shim that starts it (nxlaunch.c)
# All are linked for 16 KB pages (Android 15+ devices may use them; NDK 28 does this by default, the flag keeps it explicit)
cmake_minimum_required(VERSION 3.22)
project(nxlaunch C)
set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -Wl,-z,max-page-size=16384 -Wl,-z,common-page-size=16384")
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../../../platform/android/host ${CMAKE_CURRENT_BINARY_DIR}/host)
# Source paths in nxlaunch (__FILE__, debug info) relative to the repository, not the build machine's folders; platform/android/host sets the same for the hosts
get_filename_component(NX_REPO_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../../.. ABSOLUTE)
add_compile_options(-ffile-prefix-map=${NX_REPO_ROOT}/=)
add_library(nxlaunch SHARED nxlaunch.c nxlog.c companion_jni.c)
target_include_directories(nxlaunch PRIVATE ${NX_REPO_ROOT}/runtime)   # the host's launcher interface
target_compile_options(nxlaunch PRIVATE -O2 -g -Wall -Wextra -Wno-unused-parameter)
target_link_options(nxlaunch PRIVATE -Wl,--no-undefined)
target_link_libraries(nxlaunch PRIVATE nxhost android log)

# Independent of game profiles so the launcher can test the installed drivers.
add_library(nxaccelerator SHARED npu_device.c)
target_include_directories(nxaccelerator PRIVATE ${NX_REPO_ROOT}/runtime)
target_compile_options(nxaccelerator PRIVATE -Wall -Wextra)
target_link_libraries(nxaccelerator PRIVATE neuralnetworks dl)

add_library(nximport_zstd SHARED nsp_zstd.c)
target_include_directories(nximport_zstd PRIVATE ${NX_REPO_ROOT}/third_party/zstd-zbic/lib)
target_link_libraries(nximport_zstd PRIVATE zstddec)
