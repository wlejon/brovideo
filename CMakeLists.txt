cmake_minimum_required(VERSION 3.24)

project(brovideo VERSION 0.1.0 LANGUAGES C CXX)

# Dependencies (cmake/bro_deps.cmake): an outer project's target wins (under bro
# these are all bro's), else the ../<name> working tree beside the top-level
# project, else the head of its main, fetched at configure.
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/bro_deps.cmake)
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

# Targets
#   brovideo::brovideo   codec enum, frames / packets / pictures, Encoder / Decoder,
#                        C11 API (brovideo_c.h), the capability probe, and the backends
#   brovideo::shared     shared library exposing the C11 API (when BROVIDEO_BUILD_SHARED=ON)
#
# Platform APIs only: VA-API (libva, libva-drm, libdrm) and brodmabuf on
# Linux, Media Foundation and D3D11 (the Windows SDK) on Windows, VideoToolbox
# on macOS. The Raw codec is built everywhere, so a build with no backend still
# encodes and decodes.

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(_brovideo_top_level OFF)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(_brovideo_top_level ON)
endif()

option(BROVIDEO_BUILD_TESTS "Build the brovideo tests" ${_brovideo_top_level})
option(BROVIDEO_BUILD_SHARED "Build the shared brovideo library" OFF)
option(BROVIDEO_INSTALL "Enable CMake install targets" ${_brovideo_top_level})

if(MSVC AND _brovideo_top_level)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

function(brovideo_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8 /MP)
        target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra)
    endif()
endfunction()

set(BROVIDEO_SOURCES
    src/factory.cpp
    src/bitstream.cpp
    src/damage.cpp
    src/camera.cpp
    src/brovideo_c.cpp
    src/raw/raw_codec.cpp
)
set(BROVIDEO_DEFS)
set(BROVIDEO_LIBS)

# ---- VA-API encoder (Linux) --------------------------------------------------------
# Auto: on when libva, libva-drm and libdrm (for the fourcc header) are found.
# It also needs brodmabuf (fence waits), a bro_dependency (cmake/bro_deps.cmake):
# an existing brodmabuf target (bro's), else ../brodmabuf, else the head of its main.
set(_brodmabuf_imported OFF)
if(UNIX AND NOT APPLE)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(BROVIDEO_VA IMPORTED_TARGET GLOBAL libva libva-drm libdrm)
    endif()
    if(BROVIDEO_VA_FOUND)
        set(_brovideo_vaapi_default ON)
    else()
        set(_brovideo_vaapi_default OFF)
    endif()
    option(BROVIDEO_WITH_VAAPI "Build the VA-API encoder" ${_brovideo_vaapi_default})
    if(BROVIDEO_WITH_VAAPI AND NOT BROVIDEO_VA_FOUND)
        message(FATAL_ERROR "BROVIDEO_WITH_VAAPI is ON but libva, libva-drm and libdrm were not all found")
    endif()
    if(BROVIDEO_WITH_VAAPI)
        if(NOT TARGET brodmabuf::brodmabuf AND NOT TARGET brodmabuf)
            find_package(brodmabuf CONFIG QUIET)
        endif()
        if(NOT TARGET brodmabuf::brodmabuf AND NOT TARGET brodmabuf)
            bro_dependency(brodmabuf GITHUB wlejon/brodmabuf
                           OPTIONS BRODMABUF_BUILD_TESTS=OFF)
        endif()
        if(TARGET brodmabuf::brodmabuf)
            get_target_property(_brodmabuf_imported brodmabuf::brodmabuf IMPORTED)
        endif()
        message(STATUS "brovideo: VA-API encoder enabled (libva ${BROVIDEO_VA_libva_VERSION})")
        list(APPEND BROVIDEO_SOURCES
            src/vaapi/va_util.cpp
            src/vaapi/va_device.cpp
            src/vaapi/va_source.cpp
            src/vaapi/va_vpp.cpp
            src/vaapi/va_encoder.cpp
            src/vaapi/va_h264.cpp
            src/vaapi/va_hevc.cpp
            src/vaapi/va_av1.cpp
            src/vaapi/va_decoder.cpp
            src/vaapi/va_dec_h264.cpp
            src/vaapi/va_dec_hevc_parse.cpp
            src/vaapi/va_dec_hevc.cpp
            src/vaapi/va_dec_av1.cpp
        )
        list(APPEND BROVIDEO_DEFS BROVIDEO_HAVE_VAAPI)
        list(APPEND BROVIDEO_LIBS PkgConfig::BROVIDEO_VA)
        if(_brodmabuf_imported)
            list(APPEND BROVIDEO_LIBS brodmabuf::brodmabuf)
        else()
            list(APPEND BROVIDEO_LIBS $<BUILD_INTERFACE:brodmabuf::brodmabuf>)
        endif()
    else()
        message(STATUS "brovideo: VA-API encoder disabled (libva, libva-drm and libdrm not all found)")
    endif()
else()
    set(BROVIDEO_WITH_VAAPI OFF)
endif()

# ---- V4L2 cameras (Linux) -----------------------------------------------------------
# The kernel alone, and libjpeg-turbo for cameras that send JPEGs: the target of
# broimage (bro's own) when there is one, so a process holds one copy, else the
# system's. Without it a camera's MJPEG modes are not listed.
set(BROVIDEO_WITH_V4L2 OFF)
set(BROVIDEO_WITH_SYSTEM_JPEG OFF)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(BROVIDEO_WITH_V4L2 ON)
    list(APPEND BROVIDEO_SOURCES src/v4l2/v4l2_camera.cpp src/v4l2/v4l2_unpack.cpp)
    list(APPEND BROVIDEO_DEFS BROVIDEO_HAVE_CAMERA)
    find_package(Threads REQUIRED)
    list(APPEND BROVIDEO_LIBS Threads::Threads)
    if(TARGET broimage_jpeg_turbo)
        list(APPEND BROVIDEO_DEFS BROVIDEO_HAVE_JPEG)
        list(APPEND BROVIDEO_LIBS $<BUILD_INTERFACE:broimage_jpeg_turbo>)
        message(STATUS "brovideo: V4L2 cameras enabled, MJPEG through broimage's libjpeg-turbo")
    else()
        find_package(JPEG QUIET)
        if(JPEG_FOUND)
            set(BROVIDEO_WITH_SYSTEM_JPEG ON)
            list(APPEND BROVIDEO_DEFS BROVIDEO_HAVE_JPEG)
            list(APPEND BROVIDEO_LIBS JPEG::JPEG)
            message(STATUS "brovideo: V4L2 cameras enabled, MJPEG through ${JPEG_LIBRARIES}")
        else()
            message(STATUS "brovideo: V4L2 cameras enabled, without MJPEG (no libjpeg found)")
        endif()
    endif()
endif()

# ---- Media Foundation (Windows) ----------------------------------------------------
# Everything it needs is in the Windows SDK; which codecs actually encode and
# decode is probed at run time (src/mf/mf_probe.cpp).
if(WIN32)
    option(BROVIDEO_WITH_MF "Build the Media Foundation backend" ON)
else()
    set(BROVIDEO_WITH_MF OFF)
endif()
if(BROVIDEO_WITH_MF)
    message(STATUS "brovideo: Media Foundation backend enabled")
    list(APPEND BROVIDEO_SOURCES
        src/mf/mf_util.cpp
        src/mf/mf_encoder.cpp
        src/mf/mf_decoder.cpp
        src/mf/mf_probe.cpp
        src/mf/mf_camera.cpp
    )
    list(APPEND BROVIDEO_DEFS BROVIDEO_HAVE_MF BROVIDEO_HAVE_CAMERA WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
    list(APPEND BROVIDEO_LIBS mfplat mf mfreadwrite mfuuid strmiids d3d11 dxgi ole32 oleaut32)
endif()

# ---- VideoToolbox (macOS) ----------------------------------------------------------
if(APPLE)
    option(BROVIDEO_WITH_VT "Build the VideoToolbox backend" ON)
else()
    set(BROVIDEO_WITH_VT OFF)
endif()
if(BROVIDEO_WITH_VT)
    message(STATUS "brovideo: VideoToolbox backend enabled")
    list(APPEND BROVIDEO_SOURCES
        src/vt/vt_encoder.cpp
        src/vt/vt_decoder.cpp
    )
    list(APPEND BROVIDEO_DEFS BROVIDEO_HAVE_VT)
    list(APPEND BROVIDEO_LIBS
        "-framework VideoToolbox"
        "-framework CoreMedia"
        "-framework CoreVideo"
        "-framework CoreFoundation"
    )
endif()

# ---- AVFoundation cameras (macOS) --------------------------------------------------
if(APPLE)
    enable_language(OBJCXX)
    list(APPEND BROVIDEO_SOURCES src/avf/avf_camera.mm)
    set_source_files_properties(src/avf/avf_camera.mm PROPERTIES
        COMPILE_OPTIONS "-std=c++20;-fobjc-arc")
    list(APPEND BROVIDEO_DEFS BROVIDEO_HAVE_CAMERA)
    list(APPEND BROVIDEO_LIBS
        "-framework AVFoundation"
        "-framework Foundation"
        "-framework CoreMedia"
        "-framework CoreVideo"
    )
endif()

add_library(brovideo STATIC ${BROVIDEO_SOURCES})
add_library(brovideo::brovideo ALIAS brovideo)
target_include_directories(brovideo
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_definitions(brovideo PRIVATE ${BROVIDEO_DEFS})
target_link_libraries(brovideo PRIVATE ${BROVIDEO_LIBS})
if(APPLE)
    target_link_libraries(brovideo PUBLIC $<$<LINK_LANGUAGE:C>:-lc++>)
elseif(UNIX)
    target_link_libraries(brovideo PUBLIC $<$<LINK_LANGUAGE:C>:-lstdc++>)
endif()
target_compile_features(brovideo PUBLIC cxx_std_20)
brovideo_warnings(brovideo)

if(BROVIDEO_BUILD_SHARED)
    add_library(brovideo_shared SHARED ${BROVIDEO_SOURCES})
    add_library(brovideo::shared ALIAS brovideo_shared)
    set_target_properties(brovideo_shared PROPERTIES
        OUTPUT_NAME brovideo
        EXPORT_NAME shared
        MACOSX_RPATH ON
        VERSION ${PROJECT_VERSION}
        SOVERSION ${PROJECT_VERSION_MAJOR}
    )
    target_include_directories(brovideo_shared
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_compile_definitions(brovideo_shared PRIVATE ${BROVIDEO_DEFS} BROVIDEO_BUILDING_SHARED)
    if(WIN32)
        target_compile_definitions(brovideo_shared PUBLIC BROVIDEO_SHARED)
    endif()
    target_link_libraries(brovideo_shared PRIVATE ${BROVIDEO_LIBS})
    target_compile_features(brovideo_shared PUBLIC cxx_std_20)
    brovideo_warnings(brovideo_shared)
endif()

if(BROVIDEO_INSTALL)
    set(_brovideo_install_targets brovideo)
    if(BROVIDEO_BUILD_SHARED)
        list(APPEND _brovideo_install_targets brovideo_shared)
    endif()

    install(TARGETS ${_brovideo_install_targets}
        EXPORT brovideoTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )

    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/include/brovideo"
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

    install(EXPORT brovideoTargets
        FILE brovideoTargets.cmake
        NAMESPACE brovideo::
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/brovideo")

    configure_package_config_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/brovideoConfig.cmake.in"
        "${CMAKE_CURRENT_BINARY_DIR}/brovideoConfig.cmake"
        INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/brovideo")

    write_basic_package_version_file(
        "${CMAKE_CURRENT_BINARY_DIR}/brovideoConfigVersion.cmake"
        VERSION ${PROJECT_VERSION}
        COMPATIBILITY SameMajorVersion)

    install(FILES
        "${CMAKE_CURRENT_BINARY_DIR}/brovideoConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/brovideoConfigVersion.cmake"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/brovideo")

    if(IS_ABSOLUTE "${CMAKE_INSTALL_LIBDIR}")
        set(BROVIDEO_PC_PREFIX "${CMAKE_INSTALL_PREFIX}")
        set(BROVIDEO_PC_LIBDIR "${CMAKE_INSTALL_LIBDIR}")
    else()
        # Any absolute root works for the relative walk ("/" is not one on Windows).
        set(_bv_pc_root "${PROJECT_BINARY_DIR}/pc-root")
        file(RELATIVE_PATH _bv_pc_rel "${_bv_pc_root}/${CMAKE_INSTALL_LIBDIR}/pkgconfig" "${_bv_pc_root}")
        string(REGEX REPLACE "/$" "" _bv_pc_rel "${_bv_pc_rel}")
        set(BROVIDEO_PC_PREFIX "\${pcfiledir}/${_bv_pc_rel}")
        set(BROVIDEO_PC_LIBDIR "\${prefix}/${CMAKE_INSTALL_LIBDIR}")
    endif()
    if(IS_ABSOLUTE "${CMAKE_INSTALL_INCLUDEDIR}")
        set(BROVIDEO_PC_INCLUDEDIR "${CMAKE_INSTALL_INCLUDEDIR}")
    else()
        set(BROVIDEO_PC_INCLUDEDIR "\${prefix}/${CMAKE_INSTALL_INCLUDEDIR}")
    endif()

    set(BROVIDEO_PC_REQUIRES_PRIVATE "")
    set(BROVIDEO_PC_LIBS_PRIVATE "")
    if(APPLE)
        set(BROVIDEO_PC_LIBS_PRIVATE "-framework AVFoundation -framework Foundation -framework CoreMedia -framework CoreVideo -framework CoreFoundation -lc++")
        if(BROVIDEO_WITH_VT)
            string(PREPEND BROVIDEO_PC_LIBS_PRIVATE "-framework VideoToolbox ")
        endif()
    elseif(UNIX)
        if(BROVIDEO_WITH_VAAPI)
            set(BROVIDEO_PC_REQUIRES_PRIVATE "libva libva-drm libdrm")
        endif()
        set(BROVIDEO_PC_LIBS_PRIVATE "-lstdc++")
        if(BROVIDEO_WITH_SYSTEM_JPEG)
            string(PREPEND BROVIDEO_PC_LIBS_PRIVATE "-ljpeg ")
        endif()
    endif()

    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/brovideo.pc.in"
        "${CMAKE_CURRENT_BINARY_DIR}/brovideo.pc"
        @ONLY)
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/brovideo.pc"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/pkgconfig")
endif()

if(BROVIDEO_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
