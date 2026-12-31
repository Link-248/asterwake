cmake_minimum_required(VERSION 3.22)
project(aw_companion LANGUAGES C CXX)

option(AW_COMPANION_TEST "Build the Linux host test program rt_test" OFF)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

set(AWRT_DIR ${CMAKE_CURRENT_SOURCE_DIR})
set(AWRT_THIRD_PARTY ${AWRT_DIR}/..)

# The lifted files include each other as "core/mods/<name>" (unchanged Eden paths). Rather than a
# symlink in the tree, a generated include root maps core/mods -> mods/.
set(AWRT_INC_ROOT ${CMAKE_CURRENT_BINARY_DIR}/awrt_include)
file(MAKE_DIRECTORY ${AWRT_INC_ROOT}/core)
file(CREATE_LINK ${AWRT_DIR}/mods ${AWRT_INC_ROOT}/core/mods RESULT awrt_link SYMBOLIC)
if(NOT awrt_link EQUAL 0 AND CMAKE_HOST_WIN32)
  # Windows makes symbolic links only with Developer Mode or as administrator; a directory junction needs neither
  if(IS_DIRECTORY ${AWRT_INC_ROOT}/core/mods)
    set(awrt_link 0)   # the junction of an earlier configure
  else()
    file(TO_NATIVE_PATH ${AWRT_INC_ROOT}/core/mods awrt_link_n)
    file(TO_NATIVE_PATH ${AWRT_DIR}/mods awrt_dir_n)
    execute_process(COMMAND cmd /c mklink /J ${awrt_link_n} ${awrt_dir_n} RESULT_VARIABLE awrt_link OUTPUT_QUIET)
  endif()
endif()
if(NOT awrt_link EQUAL 0)
  message(FATAL_ERROR "cannot link ${AWRT_INC_ROOT}/core/mods to ${AWRT_DIR}/mods: ${awrt_link}")
endif()

set(AWRT_LIFTED
  mods/engine_ichigo.cpp
  mods/engine_il2cpp.cpp
  mods/engine_mercury.cpp
  mods/mod_actions.cpp
  mods/mod_assets.cpp
  mods/mod_clock.cpp
  mods/mod_expr.cpp
  mods/mod_font_pages.cpp
  mods/mod_host_values.cpp
  mods/mod_input.cpp
  mods/mod_launch_gate.cpp
  mods/mod_load_plan.cpp
  mods/mod_manifest.cpp
  mods/mod_map.cpp
  mods/mod_module.cpp
  mods/mod_module_host.cpp
  mods/mod_module_services.cpp
  mods/mod_msbt.cpp
  mods/mod_nav.cpp
  mods/mod_nx_assets.cpp
  mods/mod_nx_runtime.cpp
  mods/mod_pages.cpp
  mods/mod_persist.cpp
  mods/mod_redraw.cpp
  mods/mod_romfs_sources.cpp
  mods/mod_runtime.cpp
  mods/mod_settings.cpp
  mods/mod_sources.cpp
  mods/mod_state.cpp
  mods/mod_sysfont_source.cpp
  mods/mod_texture_readback.cpp
  mods/mod_ui.cpp
  mods/mod_ui_canvas.cpp
  mods/mod_ui_expand.cpp
  mods/mod_ui_image.cpp
  mods/mod_ui_map_widget.cpp
  mods/mod_ui_scroll.cpp
  mods/mod_ui_text.cpp
  mods/mod_ui_transitions.cpp
  mods/mod_ui_widget_state.cpp
  mods/mod_user_source.cpp
)

if(ANDROID)
  set(runtime_kind SHARED)
else()
  set(runtime_kind STATIC)
endif()
add_library(aw_companion ${runtime_kind}
  ${AWRT_LIFTED}
  mods/awrt_stubs.cpp
  shim/shim.cpp
  shim/shim_r5.cpp
  shim/shim_readback.cpp
  shim/shim_services.cpp
  shim/stb_impl.cpp
  ${AWRT_THIRD_PARTY}/bc_decoder/bc_decoder.cpp
  ${AWRT_THIRD_PARTY}/astc/video_core/textures/astc.cpp
  aw_companion.cpp
  load_plan_helper.cpp
  manifest_patches.cpp
)
target_compile_features(aw_companion PUBLIC cxx_std_20)
target_include_directories(aw_companion
  PUBLIC ${AWRT_DIR}
  PRIVATE ${AWRT_DIR}/shim ${AWRT_INC_ROOT} ${AWRT_THIRD_PARTY} ${AWRT_THIRD_PARTY}/stb
          ${AWRT_THIRD_PARTY}/bc_decoder ${AWRT_THIRD_PARTY}/astc)
target_compile_definitions(aw_companion PRIVATE AWRT=1 EDEN_DSMOD_BUILD_DEV_TOOLS=0)
target_compile_options(aw_companion PRIVATE -fvisibility=hidden -fvisibility-inlines-hidden
  -Wall -Wno-unused-parameter -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable
  -Wno-missing-field-initializers)
find_package(Threads REQUIRED)
# dlopen (mod_module.cpp loads a package's native module through Common::DynamicLibrary).
target_link_libraries(aw_companion PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
# zlib: engine_mercury.cpp inflates the gzip stream inside a Dread .bctex (InflateGzip). The NDK
# ships libz.so; FindZLIB finds it through the toolchain sysroot, and `z` is the fallback either way.
find_package(ZLIB)
if(ZLIB_FOUND)
  target_link_libraries(aw_companion PUBLIC ZLIB::ZLIB)
else()
  target_link_libraries(aw_companion PUBLIC z)
endif()
if(APPLE)
  target_compile_options(aw_companion PUBLIC -fexperimental-library)
  target_link_options(aw_companion PUBLIC -fexperimental-library)
  # AWRT: the standalone tests have no Android host to provide the optional callbacks.
  foreach(hook vka_rb_available vka_rb_submit)
    target_link_options(aw_companion PUBLIC "-Wl,-U,_${hook}")
  endforeach()
endif()
if(ANDROID)
  target_link_libraries(aw_companion PUBLIC log)
  # The NDK's libc++ keeps std::jthread / std::stop_token (the redraw worker) experimental; Eden's
  # own Android build sets the same flag (eden/CMakeLists.txt).
  target_compile_options(aw_companion PRIVATE -fexperimental-library)
  target_link_options(aw_companion PRIVATE -fexperimental-library)
endif()

if(AW_COMPANION_TEST)
  foreach(test rt_test gaps_test aux_sink_test)
    add_executable(${test} test/${test}.cpp)
    target_link_libraries(${test} PRIVATE aw_companion)
    target_include_directories(${test} PRIVATE ${AWRT_DIR}/shim ${AWRT_INC_ROOT} ${AWRT_THIRD_PARTY}/stb ${AWRT_THIRD_PARTY})
    target_compile_definitions(${test} PRIVATE AWRT=1 EDEN_DSMOD_BUILD_DEV_TOOLS=0)
  endforeach()
endif()
