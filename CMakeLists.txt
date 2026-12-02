cmake_minimum_required(VERSION 3.20)
project(astral_chain_ps5 C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)

option(PS5_BUILD "Build as native PS5 title (PPSA99430)" ON)
option(PS5_LAUNCHER_TEST_CONTROL "Enable local launcher commands for hardware smoke tests" OFF)
set(UPSTREAM_DIR "${CMAKE_SOURCE_DIR}/upstream" CACHE PATH "Path to captainj-sparrow/astral-chain-pc-recomp")
set(PS5_VULKAN_DIR "$ENV{PS5_VULKAN_DIR}" CACHE PATH "Path to mihawk-99/PS5_Vulkan checkout")

if(PS5_BUILD)
    add_compile_definitions(
        __PROSPERO__=1
        AC_TARGET_PS5=1
        AC_PS5_TITLE_ID="PPSA99430"
        AC_PS5_BASE_DIR="/data/homebrew/PPSA99430"
        AC_USE_RADV_STATIC=1
        AC_DISABLE_DLSS=1
        AC_DISABLE_XESS=1
        AC_FORCE_ASTC_COMPUTE=1
        AC_DEFAULT_PS_PROMPTS=1
    )
    add_compile_options(
        -march=znver2
        -O2
        -fno-strict-aliasing
        -fvisibility=hidden
        -fPIC
        -Wall
        -Wextra
        -Wno-unused-parameter
        -Wno-unreachable-code-generic-assoc
    )
endif()

set(PS5_PORT_SOURCES
    ps5/src/ps5_main.c
    ps5/src/ps5_memory.c
    ps5/src/ps5_vk_radv.c
    ps5/src/ps5_input.c
    ps5/src/ps5_audio.c
    ps5/src/ps5_preparer.c
)

find_path(VULKAN_HEADERS_DIR NAMES vulkan/vulkan.h HINTS "${PS5_VULKAN_DIR}/include" REQUIRED)

add_library(ac_ps5_platform STATIC ${PS5_PORT_SOURCES})
if(PS5_LAUNCHER_TEST_CONTROL)
    target_compile_definitions(ac_ps5_platform PRIVATE AC_PS5_LAUNCHER_TEST_CONTROL=1)
endif()
if(PS5_BUILD)
    add_subdirectory(ps5/vendor/hactool)
    target_link_libraries(ac_ps5_platform PUBLIC ac_ps5_extract)
    find_path(SDL3_HEADERS_DIR NAMES SDL3/SDL.h REQUIRED)
    find_path(VMA_INCLUDE_DIR NAMES vk_mem_alloc.h
        HINTS "${PS5_VULKAN_DIR}/include" "${UPSTREAM_DIR}/runtime"
        PATH_SUFFIXES vma REQUIRED)
    target_sources(ac_ps5_platform PRIVATE
        ps5/src/ps5_launcher_video.c
        ps5/src/ps5_launcher.c
        ps5/src/ps5_extract.c
        ps5/src/ps5_launcher_canvas.c
        ps5/src/ps5_audio_out.c
        ps5/src/ps5_gfx_window.c
        ps5/src/ps5_input_sdl.c
        ps5/vendor/totk-platform/platform_ps5.c
        ps5/vendor/totk-platform/plat_ps5_mem.c)
    target_include_directories(ac_ps5_platform PRIVATE "${VMA_INCLUDE_DIR}" "${SDL3_HEADERS_DIR}")
endif()
target_include_directories(ac_ps5_platform PUBLIC
    ${CMAKE_SOURCE_DIR}/ps5/include
    ${UPSTREAM_DIR}/runtime
    ${VULKAN_HEADERS_DIR}
)

# The title executable still needs the upstream runtime and generated code.
# Select ps5_gfx_window.c in place of the Win32 and SDL window adapters.

# Optional game-specific runtime build. The lift and generated shader headers
# are prepared on the host, outside this source tree.
set(PS5_GENERATED_DIR "" CACHE PATH "Astral Chain v101 lift directory")
set(PS5_BUILD_HEADERS_DIR "" CACHE PATH "Generated RomFS configuration and FidelityFX headers")
if(PS5_BUILD AND PS5_GENERATED_DIR)
    foreach(header
        "${PS5_GENERATED_DIR}/layout.h"
        "${PS5_GENERATED_DIR}/patches.h"
        "${PS5_BUILD_HEADERS_DIR}/romfs_config.h"
        "${PS5_BUILD_HEADERS_DIR}/fsr3_spv.h"
        "${PS5_BUILD_HEADERS_DIR}/ffxfg_spv.h")
        if(NOT EXISTS "${header}")
            message(FATAL_ERROR "The PS5 runtime needs ${header}")
        endif()
    endforeach()
    find_path(OPUS_INCLUDE_DIR NAMES opus/opus.h REQUIRED)
    find_path(ZSTD_INCLUDE_DIR NAMES zstd.h REQUIRED)
    file(GLOB PS5_RUNTIME_SOURCES CONFIGURE_DEPENDS
        "${UPSTREAM_DIR}/runtime/*.c" "${UPSTREAM_DIR}/runtime/*.cpp"
        "${UPSTREAM_DIR}/runtime/ui/*.cpp"
        "${UPSTREAM_DIR}/runtime/third_party/imgui/*.cpp")
    list(FILTER PS5_RUNTIME_SOURCES EXCLUDE REGEX "_(win|sdl)[.][^.]*$")
    add_library(ac_ps5_runtime STATIC
        ${PS5_RUNTIME_SOURCES}
        "${UPSTREAM_DIR}/runtime/platform/common.c"
        "${UPSTREAM_DIR}/runtime/swkbd_sdl.c"
        "${UPSTREAM_DIR}/runtime/third_party/imgui/backends/imgui_impl_vulkan.cpp")
    target_include_directories(ac_ps5_runtime PRIVATE
        ${CMAKE_SOURCE_DIR}/ps5/include
        "${UPSTREAM_DIR}/runtime"
        "${UPSTREAM_DIR}/runtime/third_party/imgui"
        "${PS5_GENERATED_DIR}" "${PS5_BUILD_HEADERS_DIR}"
        "${VULKAN_HEADERS_DIR}" "${VMA_INCLUDE_DIR}" "${SDL3_HEADERS_DIR}"
        "${OPUS_INCLUDE_DIR}" "${ZSTD_INCLUDE_DIR}")
endif()
