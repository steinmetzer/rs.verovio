# Builds Verovio (third_party/verovio) as a universal static library for rs.verovio.
# Upstream's own CMakeLists only offers a shared library or a command-line tool.
cmake_minimum_required(VERSION 3.19)
# std::format with floats needs macOS 13.3
set(CMAKE_OSX_DEPLOYMENT_TARGET "13.3" CACHE STRING "" FORCE)
set(CMAKE_OSX_ARCHITECTURES "x86_64;arm64" CACHE STRING "")
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()
project(verovio_static C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(V "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/verovio")

# src/toolkit.cpp includes the generated git_commit.h
execute_process(COMMAND ../tools/get_git_commit.sh WORKING_DIRECTORY "${V}/cmake" OUTPUT_QUIET)

file(GLOB SRC "${V}/src/*.cpp" "${V}/libmei/dist/*.cpp" "${V}/libmei/addons/*.cpp"
    "${V}/external/midifile/src/*.cpp" "${V}/external/crc/*.cpp")
add_library(verovio STATIC ${SRC}
    "${V}/external/pugixml/src/pugixml.cpp"
    "${V}/external/harfbuzz/src/verovio-harfbuzz.cc"
    "${V}/external/woff2/src/verovio-woff2.cc"
    "${V}/external/brotli/c/verovio-brotli.c")
target_include_directories(verovio PUBLIC
    "${V}/include" "${V}/include/vrv" "${V}/libmei/dist" "${V}/libmei/addons"
    "${V}/external/crc" "${V}/external/json" "${V}/external/midifile/include"
    "${V}/external/miniz-cpp" "${V}/external/pugixml/src" "${V}/external/tuning-library/include"
    "${V}/external/harfbuzz/src" "${V}/external/woff2/include" "${V}/external/woff2/src"
    "${V}/external/brotli/c/include")
# These change class layouts, so whatever includes Verovio headers needs them too.
target_compile_definitions(verovio PUBLIC NO_HUMDRUM_SUPPORT NO_DARMS_SUPPORT NO_RUNTIME
    BROTLI_STATIC RESOURCE_DIR="/nonexistent")
target_compile_options(verovio PRIVATE -w -ffunction-sections -fdata-sections -fvisibility=hidden)
set_source_files_properties("${V}/external/harfbuzz/src/verovio-harfbuzz.cc" PROPERTIES
    COMPILE_DEFINITIONS "HB_LEAN;HB_MINI;HB_OPTIMIZE_SIZE_MORE;HB_CONFIG_OVERRIDE_H=\"verovio-hb-config.h\"")
