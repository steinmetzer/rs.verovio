cmake_minimum_required(VERSION 3.19)

# Must be set before project() so compiler detection uses a target Xcode supports
set(CMAKE_OSX_DEPLOYMENT_TARGET "13.3" CACHE STRING "Minimum macOS deployment version" FORCE)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Path to Max SDK script directory
set(C74_SUPPORT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../max-sdk-base/c74support" CACHE PATH "Path to c74support")

# Include Max SDK pre-target configuration (calls project(rs.verovio) with C and C++)
include(${CMAKE_CURRENT_SOURCE_DIR}/../../max-sdk-base/script/max-pretarget.cmake)

# Build universal binary (Intel + Apple Silicon) - must be after pretarget include
set(CMAKE_OSX_ARCHITECTURES "x86_64;arm64" CACHE STRING "Build architectures" FORCE)

# The SDK script forces 10.11, but Verovio uses std::format, which needs 13.3
set(CMAKE_OSX_DEPLOYMENT_TARGET "13.3" CACHE STRING "Minimum macOS deployment version" FORCE)

set(VEROVIO_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/verovio")
set(VEROVIO_LIB "${CMAKE_CURRENT_SOURCE_DIR}/verovio-lib/build/libverovio.a")

# Verovio is built once, separately (about 2.5 minutes).
if(NOT EXISTS "${VEROVIO_LIB}")
    message(FATAL_ERROR "${VEROVIO_LIB} is missing: run ./setup-verovio.sh (see README.md)")
endif()

add_library(${PROJECT_NAME} MODULE
    src/rs.verovio.c
    src/rs_verovio_engine.cpp
    src/rs_verovio_builder.c
    src/rs_verovio_recorder.c
)

target_include_directories(${PROJECT_NAME} PRIVATE ${C74_INCLUDES} src)

# Verovio lives in its own translation unit; Max headers never see it.
# The definitions must match verovio-lib/CMakeLists.txt: they change class layouts.
set(V "${VEROVIO_DIR}")
set_source_files_properties(src/rs_verovio_engine.cpp PROPERTIES
    INCLUDE_DIRECTORIES "${V}/include;${V}/include/vrv;${V}/libmei/dist;${V}/libmei/addons;${V}/external/crc;${V}/external/json;${V}/external/midifile/include;${V}/external/miniz-cpp;${V}/external/pugixml/src;${V}/external/tuning-library/include"
    COMPILE_DEFINITIONS "NO_HUMDRUM_SUPPORT;NO_DARMS_SUPPORT;NO_RUNTIME;BROTLI_STATIC;NDEBUG"
    COMPILE_OPTIONS "-std=c++20;-w;-O2;-fvisibility=hidden;-fvisibility-inlines-hidden"
)

if(APPLE)
    set_target_properties(${PROJECT_NAME} PROPERTIES
        LINK_FLAGS "${C74_SYM_MAX_LINKER_FLAGS} -Wl,-dead_strip -Wl,-exported_symbol,_ext_main"
    )
    target_link_libraries(${PROJECT_NAME} PRIVATE "${VEROVIO_LIB}" "-framework CoreFoundation" z)
    set_target_properties(${PROJECT_NAME} PROPERTIES LINK_DEPENDS "${VEROVIO_LIB}")
endif()

# Include Max SDK post-target configuration
include(${CMAKE_CURRENT_SOURCE_DIR}/../../max-sdk-base/script/max-posttarget.cmake)

if(APPLE)
    set_target_properties(${PROJECT_NAME} PROPERTIES
        XCODE_SCHEME_EXECUTABLE "/Applications/Max.app"
        XCODE_SCHEME_ARGUMENTS ""
    )
endif()

# Fonts and license texts go into the bundle
add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_BUNDLE_DIR:${PROJECT_NAME}>/Contents/Resources/verovio/licenses"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${VEROVIO_DIR}/data" "$<TARGET_BUNDLE_DIR:${PROJECT_NAME}>/Contents/Resources/verovio"
    COMMAND ${CMAKE_COMMAND} -E copy "${VEROVIO_DIR}/COPYING" "${VEROVIO_DIR}/COPYING.LESSER" "${VEROVIO_DIR}/THIRD_PARTY_NOTICES.md" "$<TARGET_BUNDLE_DIR:${PROJECT_NAME}>/Contents/Resources/verovio/licenses"
    COMMENT "Adding Verovio's fonts and licenses"
)

# Copy to rs.externals package after building, signed ad-hoc
# (Apple Silicon refuses to load unsigned arm64 code).
set(RS_EXTERNALS_DEST "/Users/fauvel/Documents/Max 9/Packages/rs.externals/externals/${PROJECT_NAME}.mxo")
add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${RS_EXTERNALS_DEST}"
    COMMAND ${CMAKE_COMMAND} -E copy_directory $<TARGET_BUNDLE_DIR:${PROJECT_NAME}> "${RS_EXTERNALS_DEST}"
    COMMAND codesign --force --sign - "${RS_EXTERNALS_DEST}"
    COMMENT "Copying and signing ${PROJECT_NAME}.mxo in rs.externals package"
)
