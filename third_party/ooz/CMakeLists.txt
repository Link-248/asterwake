add_library(unoodle SHARED kraken.cpp unoodle.cpp)
# Leviathan stores backwards match distances in size_t and adds them to a pointer.
target_compile_options(unoodle PRIVATE -O2 -g0 -UNDEBUG -fno-strict-aliasing -fwrapv -fno-strict-overflow -fvisibility=hidden -w)
target_link_options(unoodle PRIVATE -static-libstdc++)

set(source_hashes "")
foreach(source kraken.cpp stdafx.h ooz_neon.h unoodle.cpp CMakeLists.txt)
  set(path "${CMAKE_CURRENT_SOURCE_DIR}/${source}")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
  file(SHA256 "${path}" hash)
  string(APPEND source_hashes "${hash}")
endforeach()
string(SHA256 digest "${source_hashes}")
target_compile_definitions(unoodle PRIVATE UNOODLE_LIBRARY UNOODLE_SOURCE="${digest}")
