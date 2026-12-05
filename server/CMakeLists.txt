cmake_minimum_required(VERSION 3.20)
# `CMAKE_CUDA_ARCHITECTURES` requires 3.18
# `set_source_files_properties` requires 3.18
# `cmake_path(CONVERT ... TO_NATIVE_PATH_LIST ...)` requires 3.20
# todo - set this conditionally

# Beam: the Beam remote desktop server, built on Beam (itself a fork of Sunshine)
project(Beam VERSION 2.5.0
        DESCRIPTION "Beam remote desktop server"
        HOMEPAGE_URL "")

set(PROJECT_LICENSE "GPL-3.0-only")

set(PROJECT_FQDN "dev.lizardbyte.app.Sunshine")

set(PROJECT_BRIEF_DESCRIPTION "GameStream host for Beam")  # must be <= 35 characters

set(PROJECT_LONG_DESCRIPTION "Offering low latency, cloud gaming server capabilities with support for AMD, Intel, \
and Nvidia GPUs for hardware encoding. Software encoding is also available. You can connect to Beam from any \
Beam client on a variety of devices. A web UI is provided to allow configuration, and client pairing, from \
your favorite web browser. Pair from the local server or any mobile device.")

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    message(STATUS "Setting build type to 'Release' as none was specified.")
    set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Choose the type of build." FORCE)
endif()

# set the module path, used for includes
set(CMAKE_MODULE_PATH "${CMAKE_SOURCE_DIR}/cmake")

# export compile_commands.json
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# set version info for this build
include(${CMAKE_MODULE_PATH}/prep/build_version.cmake)

# cmake build flags
include(${CMAKE_MODULE_PATH}/prep/options.cmake)

# initial prep
include(${CMAKE_MODULE_PATH}/prep/init.cmake)

# configure special package files, such as sunshine.desktop, Flatpak manifest, Portfile , etc.
include(${CMAKE_MODULE_PATH}/prep/special_package_configuration.cmake)

# Exit early if END_BUILD is ON, i.e. when only generating package manifests
if(${END_BUILD})
    return()
endif()

# project constants
include(${CMAKE_MODULE_PATH}/prep/constants.cmake)

# load macros
include(${CMAKE_MODULE_PATH}/macros/common.cmake)

# load dependencies
include(${CMAKE_MODULE_PATH}/dependencies/common.cmake)

set(BEAM_RUST_NETWORK_TARGET_DIR "" CACHE PATH "Cargo target directory for the experimental Beam network policy")
set(BEAM_RUST_HOST_TARGET_DIR "" CACHE PATH "Cargo target directory for the Beam Rust host runtime")

# setup compile definitions and Windows tools
include(${CMAKE_MODULE_PATH}/compile_definitions/common.cmake)

if(BEAM_RUST_HOST_TARGET_DIR)
    list(REMOVE_ITEM SUNSHINE_TARGET_FILES "${CMAKE_SOURCE_DIR}/third-party/moonlight-common-c/src/RtspParser.c")
    if(WIN32)
        list(REMOVE_ITEM SUNSHINE_TARGET_FILES "${CMAKE_SOURCE_DIR}/third-party/ViGEmClient/src/ViGEmClient.cpp")
    endif()
endif()

# target definitions
include(${CMAKE_MODULE_PATH}/targets/common.cmake)
if(BEAM_RUST_HOST_TARGET_DIR)
    include(../common/rust-network/BeamRustNetwork.cmake)
    include(dependencies/BeamHttpParser)
    beam_link_rust_network(sunshine "${BEAM_RUST_HOST_TARGET_DIR}/x86_64-pc-windows-gnu/release/libbeam_host.a")
    set_property(SOURCE src/main.cpp src/config.cpp src/nvhttp.cpp src/confighttp.cpp src/httpcommon.cpp src/upnp.cpp src/display_device.cpp
        src/beam/users.cpp src/beam/displays.cpp src/beam/auto_config.cpp src/entry_handler.cpp src/stream.cpp src/input.cpp src/audio.cpp src/video.cpp src/rtsp.cpp src/process.cpp
        src/nvenc/nvenc_base.cpp
        src/platform/windows/audio.cpp src/platform/windows/display_base.cpp src/platform/windows/display_vram.cpp
        src/platform/windows/display_wgc.cpp src/platform/windows/display_ram.cpp
        src/platform/windows/input.cpp
        src/platform/windows/misc.cpp src/platform/windows/process_audio.cpp src/platform/windows/publish.cpp
        src/platform/windows/virtual_display.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS BEAM_RUST_HOST)
    set_property(SOURCE src/httpcommon.cpp APPEND PROPERTY COMPILE_DEFINITIONS BEAM_RUST_STATE_FILE)
elseif(BEAM_RUST_NETWORK_TARGET_DIR)
    include(../common/rust-network/BeamRustNetwork.cmake)
    beam_link_rust_network(sunshine)
endif()
if(WIN32)
    target_link_libraries(sunshine bcrypt advapi32 shell32)
    if(BEAM_RUST_HOST_TARGET_DIR)
        target_link_libraries(sunshine cfgmgr32)
    endif()
    add_executable(beam-easytier-host "${CMAKE_SOURCE_DIR}/../common/easytier/host.cpp")
    target_compile_features(beam-easytier-host PRIVATE cxx_std_17)
    target_link_libraries(beam-easytier-host bcrypt advapi32 shell32 iphlpapi winhttp ws2_32)
    if(MINGW)
        target_link_options(beam-easytier-host PRIVATE -municode -static -static-libgcc -static-libstdc++)
    endif()
endif()

# packaging
include(${CMAKE_MODULE_PATH}/packaging/common.cmake)
