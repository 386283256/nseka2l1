cmake_minimum_required(VERSION 3.13)

# nseka2l1 — EKA2L1 的 Nintendo Switch 移植
project (nseka2l1)

# Clang 14 is required to compile nicely with C++ 20
set (CMAKE_CXX_STANDARD 20)

# -----------------------------------------------------------------------------
# 平台识别
#   Switch 构建由 cmake/toolchain-switch.cmake 驱动，该文件会把
#   CMAKE_SYSTEM_NAME 设为 NintendoSwitch。
# -----------------------------------------------------------------------------
if (CMAKE_SYSTEM_NAME STREQUAL "NintendoSwitch")
    set (NSEKA2L1_SWITCH 1)
    message (STATUS "nseka2l1: building for Nintendo Switch (devkitA64)")
else ()
    set (NSEKA2L1_SWITCH 0)
endif ()

option(EKA2L1_BUILD_TOOLS "Build EKA2L1's tool" ON)
option(EKA2L1_BUILD_TESTS "Build EKA2L1's tests" ON)
option(EKA2L1_ENABLE_SCRIPTING_ABILITY "Enable to script with Python or Lua" ON)
option(EKA2L1_ENABLE_UNEXPECTED_EXCEPTION_HANDLER "Enable EKA2L1 to dump unexpected exception" OFF)
option(EKA2L1_BUILD_VULKAN_BACKEND "Build Vulkan backend" OFF)
option(EKA2L1_DEPLOY_DMG "Deploy EKA2L1 as .dmg" OFF)
option(EKA2L1_BUILD_PATCH "Enable building Symbian's DLL patches using Symbian SDK" OFF)
option(EKA2L1_ENABLE_DISCORD_RICH_PRESENCE "Enable support for Discord Rich Presence" OFF)
option(EKA2L1_BUILD_SDL2_FRONTEND "Build the SDL2-based CLI frontend (no Qt dependency)" OFF)
option(EKA2L1_NO_QT_FRONTEND "Skip building the Qt frontend" OFF)
option(EKA2L1_USE_SYSTEM_FFMPEG "Use prebuilt ffmpeg from devkitPro portlibs" OFF)

# Switch 上这些组件没有意义或缺少依赖：默认全部关闭。
if (NSEKA2L1_SWITCH)
    set (EKA2L1_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
    set (EKA2L1_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set (EKA2L1_ENABLE_SCRIPTING_ABILITY OFF CACHE BOOL "" FORCE)
    set (EKA2L1_NO_QT_FRONTEND ON CACHE BOOL "" FORCE)
    set (EKA2L1_BUILD_SDL2_FRONTEND ON CACHE BOOL "" FORCE)
    set (EKA2L1_ENABLE_DISCORD_RICH_PRESENCE OFF CACHE BOOL "" FORCE)
    set (EKA2L1_BUILD_VULKAN_BACKEND OFF CACHE BOOL "" FORCE)
    set (EKA2L1_USE_SYSTEM_FFMPEG ON CACHE BOOL "" FORCE)
endif ()

set (CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
set (ROOT ${CMAKE_CURRENT_SOURCE_DIR})

# -----------------------------------------------------------------------------
# MIDI 合成后端探测
#   miniBAE / TinySoundFont 是可选依赖：源码存在就编入，缺失时降级为
#   "无 MIDI 音乐"（安装 SIS、运行游戏仍然正常）。结果放进 CACHE INTERNAL，
#   供 src/external 与 src/emu/drivers 共享。
# -----------------------------------------------------------------------------
if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/external/miniBAE/minibae/BAE_Source/Common")
    set (NSEKA2L1_HAVE_MINIBAE 1 CACHE INTERNAL "miniBAE MIDI backend available")
else()
    set (NSEKA2L1_HAVE_MINIBAE 0 CACHE INTERNAL "miniBAE MIDI backend available")
    message (STATUS "nseka2l1: miniBAE sources not found -> MIDI (miniBAE) disabled")
endif()

if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/external/TinySoundFont/tsf.h")
    set (NSEKA2L1_HAVE_TSF 1 CACHE INTERNAL "TinySoundFont MIDI backend available")
else()
    set (NSEKA2L1_HAVE_TSF 0 CACHE INTERNAL "TinySoundFont MIDI backend available")
    message (STATUS "nseka2l1: TinySoundFont sources not found -> MIDI (TSF) disabled")
endif()

if (NOT NSEKA2L1_HAVE_MINIBAE AND NOT NSEKA2L1_HAVE_TSF)
    add_definitions(-DNSEKA2L1_NO_MIDI_SYNTH)
endif()

if (NSEKA2L1_HAVE_MINIBAE)
    add_definitions(-DNSEKA2L1_HAS_MINIBAE=1)
endif()

if (NSEKA2L1_HAVE_TSF)
    add_definitions(-DNSEKA2L1_HAS_TSF=1)
endif()

find_program(CCACHE_PROGRAM ccache)
if(CCACHE_PROGRAM)
    set(CMAKE_C_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
    set(CMAKE_CXX_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")

    message("Using CCache for building")
endif()

if (MSVC)
    add_definitions(-D_CRT_SECURE_NO_DEPRECATE)
    add_definitions(-D_CRT_NONSTDC_NO_DEPRECATE)
    add_definitions(-D_DISABLE_VECTOR_ANNOTATION)
endif(MSVC)

if (CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    add_compile_options(-Wno-error)
endif()

if (NSEKA2L1_SWITCH)
    # devkitA64 的 newlib 缺少部分 POSIX 接口，放宽告警以便先跑通构建
    add_compile_options(-Wno-unused-parameter)

    # newlib 默认只暴露 ISO C 接口；打开 GNU/BSD 可见性后才能拿到
    # fileno()、fwrite_unlocked()、strdup() 等 POSIX/GNU 函数声明
    # （注意：struct tm 的 tm_gmtoff 在 newlib 里确实不存在，需代码层单独处理）。
    add_definitions(-D_GNU_SOURCE -D_DEFAULT_SOURCE)
endif ()

if (EKA2L1_BUILD_VULKAN_BACKEND)
    set (BUILD_WITH_VULKAN 1)
else()
    set (BUILD_WITH_VULKAN 0)
endif()

if (EKA2L1_ENABLE_SCRIPTING_ABILITY)
    set (ENABLE_SCRIPTING 1)
endif(EKA2L1_ENABLE_SCRIPTING_ABILITY)

if (CI)
    set (BUILD_FOR_USER 1)
endif (CI)

set (ENABLE_SEH_HANDLER 0)

if (EKA2L1_ENABLE_UNEXPECTED_EXCEPTION_HANDLER)
    set(ENABLE_SEH_HANDLER 1)
endif (EKA2L1_ENABLE_UNEXPECTED_EXCEPTION_HANDLER)

if (EKA2L1_ENABLE_DISCORD_RICH_PRESENCE AND NOT ANDROID AND NOT NSEKA2L1_SWITCH AND NOT (CMAKE_CXX_COMPILER_ID STREQUAL "GNU"))
    set(ENABLE_DISCORD_RICH_PRESENCE 1)
else()
    set(ENABLE_DISCORD_RICH_PRESENCE 0)
endif()

add_subdirectory(src/patch)
add_subdirectory(src/external)
add_subdirectory(src/emu)

if (EKA2L1_BUILD_TOOLS)
    add_subdirectory(src/tools)
endif()

if (EKA2L1_BUILD_TESTS)
    enable_testing()
    add_subdirectory(src/tests)
endif()
