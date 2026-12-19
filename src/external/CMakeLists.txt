include(ExternalProject)
include(CheckSymbolExists)

add_library(miniz miniz/miniz.h miniz/miniz.c)
target_include_directories(miniz PUBLIC miniz)

# Force Boost directory for Dynarmic - we never use one
if (NSEKA2L1_SWITCH)
    # Switch 上 dynarmic 需要的 boost（icl / variant，均为 header-only）来自
    # devkitPro portlibs，仓库里的 ext-boost 是空的（子模块没拉下来）。
    set (Boost_INCLUDE_DIR "${DEVKITPRO}/portlibs/switch/include" CACHE PATH "Boost include directory" FORCE)
    set (BOOST_ROOT "${DEVKITPRO}/portlibs/switch" CACHE PATH "Boost root" FORCE)
else()
    set (Boost_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/ext-boost/" CACHE PATH "Boost include directory")
endif()
if (ANDROID)
    add_definitions(-DBOOST_ERROR_CODE_HEADER_ONLY
            -DBOOST_SYSTEM_NO_LIB
            -DBOOST_DATE_TIME_NO_LIB
            -DBOOST_REGEX_NO_LIB
            -DBOOST_ALL_NO_LIB
            )
    set (BOOST_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/ext-boost/")
    add_library(boost INTERFACE)
    target_include_directories(boost SYSTEM INTERFACE ${Boost_INCLUDE_DIR})
endif()

# PugiXML
add_library(pugixml
    pugixml/src/pugiconfig.hpp
    pugixml/src/pugixml.cpp
    pugixml/src/pugixml.hpp)

target_include_directories(pugixml PUBLIC pugixml/src)

# fmt
add_subdirectory(fmt)
add_library(fmt::fmt ALIAS fmt)
set (fmt_DIR fmt)

set(CMAKE_REQUIRED_QUIET 1)

if (MSVC)
    check_symbol_exists("_M_ARM" "" ARCHITECTURE_ARM32)
    check_symbol_exists("_M_ARM64" "" ARCHITECTURE_AARCH64)
else()
    check_symbol_exists("__arm__" "" ARCHITECTURE_ARM32)
    check_symbol_exists("__aarch64__" "" ARCHITECTURE_AARCH64)
endif()

unset(CMAKE_REQUIRED_QUIET)

if (EKA2L1_ENABLE_SCRIPTING_ABILITY)
    set(LUA_BINARY_DIR ${CMAKE_CURRENT_BINARY_DIR}/luaorg)

    add_library(liblua INTERFACE)

    if (ANDROID)
        target_include_directories(liblua INTERFACE  "${CMAKE_CURRENT_SOURCE_DIR}/luajit-android-src/src/")

        if (ARCHITECTURE_ARM32)
            target_link_libraries(liblua INTERFACE
                "${CMAKE_CURRENT_SOURCE_DIR}/luajit-android/armv7a/libluajit.a")

            set(LUA_DLL_PATH "${CMAKE_CURRENT_SOURCE_DIR}/luajit-android/armv7a/libluajit.so")
        elseif (ARCHITECTURE_AARCH64)
            target_link_libraries(liblua INTERFACE
                    "${CMAKE_CURRENT_SOURCE_DIR}/luajit-android/aarch64/libluajit.a")

            set(LUA_DLL_PATH "${CMAKE_CURRENT_SOURCE_DIR}/luajit-android/aarch64/libluajit.so")
        else()
            target_link_libraries(liblua INTERFACE
                    "${CMAKE_CURRENT_SOURCE_DIR}/luajit-android/x86_64/libluajit.a")

            set(LUA_DLL_PATH "${CMAKE_CURRENT_SOURCE_DIR}/luajit-android/x86_64/libluajit.so")
		endif()
    else()
        target_include_directories(liblua INTERFACE  "${CMAKE_CURRENT_SOURCE_DIR}/luajit/src/")

        option(LUAJIT_DIR "" ON)
        set(LUAJIT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/luajit")

        add_subdirectory(luajit-cmake)

        # Fix up a bit
        target_include_directories(buildvm PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/luajit-cmake")

        target_link_libraries(liblua INTERFACE luajit::lib luajit::header)
        target_include_directories(liblua INTERFACE "${CMAKE_CURRENT_BINARY_DIR}/luajit-cmake")
    endif()
endif()

# SPDLOG - Build examples off
option (SPDLOG_BUILD_EXAMPLES "Build spdlog Examples" OFF) 
option (SPDLOG_BUILD_BENCH "Build spdlog benchmarks" OFF)
option (SPDLOG_FMT_EXTERNAL "Use external fmt library instead of bundled" ON)

add_subdirectory(spdlog)

# GLM
option (GLM_TEST_ENABLE "Enable glm tests" OFF)
add_subdirectory(glm)

# Dynarmic: disable tests
option(DYNARMIC_TESTS "Enable dynarmic tests" OFF)

# Dynarmic 的 ARM64 后端用 oaknut 生成 AArch64 代码，正好是 Switch 的原生指令集。
# x64 后端（Xbyak）在 aarch64 宿主上无意义，因此 Switch 只编 arm64 后端。
if (NOT ARCHITECTURE_ARM32)
    if (NSEKA2L1_SWITCH)
        set (ARCHITECTURE "arm64" CACHE STRING "Host architecture for dynarmic" FORCE)
        set (DYNARMIC_FRONTENDS "A32" CACHE STRING "Enabled dynarmic frontends" FORCE)
        set (DYNARMIC_USE_BUNDLED_EXTERNALS ON CACHE BOOL "Use dynarmic's bundled externals" FORCE)
        # Horizon 强制 W^X：让 dynarmic 在写代码前后调用 CodeBlock::unprotect()/protect()
        set (DYNARMIC_ENABLE_NO_EXECUTE_SUPPORT ON CACHE BOOL "Support W^X systems" FORCE)
        set (DYNARMIC_USE_PRECOMPILED_HEADERS OFF CACHE BOOL "Use PCH" FORCE)
        set (DYNARMIC_WARNINGS_AS_ERRORS OFF CACHE BOOL "Warnings as errors" FORCE)
        set (DYNARMIC_ENABLE_CPU_FEATURE_DETECTION OFF CACHE BOOL "CPU feature detection" FORCE)
    endif()

    add_subdirectory(dynarmic)
endif()

add_subdirectory(lunasvg)

option(YAML_CPP_BUILD_TESTS "Enable YAML cpp testing" OFF)
add_subdirectory(yaml-cpp)

if (MSVC)
    add_library(libdemangle
		libdemangle/include/cxxabi.h
		libcxxabi/src/cxa_demangle.cpp)

    target_include_directories(libdemangle PUBLIC libdemangle/include)
endif()

add_library(glad glad/include/glad/glad.h glad/src/glad.c)
target_include_directories(glad PUBLIC glad/include)

#stb
add_library(stb INTERFACE)
target_include_directories(stb INTERFACE stb)

#catch2
option (CATCH_BUILD_TESTING "Build catch testing" OFF)
option (CATCH_ENABLE_WERROR "Disable catch werror" OFF)

if (NOT NSEKA2L1_SWITCH)
    add_subdirectory(Catch2)
endif()

# Microprofile
add_library(microprofile STATIC microprofile/microprofile.cpp microprofile/microprofile.h)
target_include_directories(microprofile PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/microprofile")
set_property(TARGET microprofile PROPERTY CXX_STANDARD 11)
target_compile_definitions(microprofile PUBLIC MICROPROFILE_ENABLED=0 MICROPROFILE_GPU_TIMERS=0)

## XXHash
add_library(xxHash STATIC xxHash/xxhash.c)
target_include_directories(xxHash PUBLIC xxHash)

if (BUILD_TOOLS)
    find_package(LibClang QUIET)

    if (LIBCLANG_FOUND)
        set (LIBCLANG_AVAILABLE TRUE PARENT_SCOPE)

        add_library(libclang INTERFACE)
        target_link_libraries(libclang INTERFACE ${libclang_lib})
        target_include_directories(libclang INTERFACE ${libclang_include_dir})
    endif()
endif()

# Find Vulkan SDK
find_package(Vulkan QUIET)

if (NOT Vulkan_FOUND)
    message("Couldn't find Vulkan SDK, building Vulkan backend not enabled!")
    set (BUILD_WITH_VULKAN 0 PARENT_SCOPE)
endif()

add_library(Vulkan INTERFACE)
target_include_directories(Vulkan INTERFACE ${Vulkan_INCLUDE_DIRS})
target_link_libraries(Vulkan INTERFACE ${Vulkan_LIBRARIES})

# Cubeb
option (BUILD_TOOLS "Build tools" OFF)
option (BUILD_TESTS "Build cubeb tests" OFF)

# Forcefully disable AAudio (we build with API target 21 minimum)
set (USE_AAUDIO FALSE CACHE INTERNAL "" FORCE)

# Switch 上没有 cubeb 后端，音频改用 SDL2 音频子系统（见 drivers/src/audio/backend/sdl）
if (NOT NSEKA2L1_SWITCH)
    add_subdirectory(cubeb)
endif()


# FFMPEG
if (NSEKA2L1_SWITCH)
    # 直接复用 devkitPro portlibs 里预编译好的 ffmpeg
    set (PORTLIBS_DIR "${DEVKITPRO}/portlibs/switch")

    add_library(ffmpeg INTERFACE)
    target_include_directories(ffmpeg INTERFACE "${PORTLIBS_DIR}/include")
    # 顺序照抄 portlibs 的 pkg-config 输出（静态库链接顺序敏感），
    # 其中 libdav1d 是 libavcodec 的 AV1 解码后端，必须一并链接。
    target_link_libraries(ffmpeg INTERFACE
        "${PORTLIBS_DIR}/lib/libavformat.a"
        "${PORTLIBS_DIR}/lib/libbz2.a"
        "${PORTLIBS_DIR}/lib/libavcodec.a"
        "${PORTLIBS_DIR}/lib/libdav1d.a"
        "${PORTLIBS_DIR}/lib/libz.a"
        "${PORTLIBS_DIR}/lib/libswresample.a"
        "${PORTLIBS_DIR}/lib/libswscale.a"
        "${PORTLIBS_DIR}/lib/libavutil.a"
        pthread
        m)
else()
    add_subdirectory(ffmpeg)
    if (APPLE)
        target_link_libraries(ffmpeg INTERFACE "-framework CoreVideo" "iconv")
    endif()
endif()

if (CMAKE_CROSSCOMPILING)
    find_package(capstone QUIET CONFIG)
endif()
if (TARGET capstone::capstone_static AND NOT TARGET capstone-static)
    add_library(capstone-static INTERFACE)
    target_link_libraries(capstone-static INTERFACE capstone::capstone_static)
else()
    option(CAPSTONE_BUILD_SHARED "Build shared library" OFF)
    option(CAPSTONE_BUILD_TESTS "Build tests" OFF)
    # capstone 的 CAPSTONE_<ARCH>_SUPPORT 是 option()，一旦在首次 configure 时
    # 被 CAPSTONE_ARCHITECTURE_DEFAULT(=ON) 写成 ON，就会固化在 CMakeCache 里，
    # 之后再改默认值也不会生效。这里逐个 FORCE 关掉，只保留 ARM/THUMB
    # （EKA2L1 只用 CS_ARCH_ARM 反汇编，其余架构会白占几十 MB 体积）。
    set (CAPSTONE_ARCHITECTURE_DEFAULT OFF CACHE BOOL "Enable all architectures by default" FORCE)
    foreach (_capstone_arch
            AARCH64 ALPHA ARC BPF EVM HPPA LOONGARCH M680X M68K MIPS
            MOS65XX PPC RISCV SH SPARC SYSTEMZ SYSZ TMS320C64X TRICORE
            WASM X86 XCORE XTENSA)
        set (CAPSTONE_${_capstone_arch}_SUPPORT OFF CACHE BOOL "" FORCE)
    endforeach ()
    set (CAPSTONE_ARM_SUPPORT ON CACHE BOOL "ARM support" FORCE)

    add_subdirectory(capstone EXCLUDE_FROM_ALL)
endif()

# capstone 5.x 起把静态库目标从 `capstone-static` 改名为 `capstone_static`，
# 而工程内部统一引用 `capstone-static`，这里做一次别名兼容。
if (NOT TARGET capstone-static)
    if (TARGET capstone_static)
        add_library(capstone-static ALIAS capstone_static)
    elseif (TARGET capstone)
        add_library(capstone-static ALIAS capstone)
    endif()
endif()

# libfat
# 仅用于从 FAT(UDA) 镜像安装旧固件；源码缺失时降级（RPKG 固件安装不受影响）
if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/libfat/CMakeLists.txt")
    add_subdirectory(libfat)
    add_definitions(-DNSEKA2L1_HAS_LIBFAT=1)
else()
    message(STATUS "nseka2l1: libfat not found -> UDA(FAT) firmware install disabled")
endif()

# mbedtls
set(ENABLE_TESTING OFF CACHE BOOL "Build mbed TLS tests." FORCE)
add_subdirectory(mbedtls)

# SQLite3
add_library(sqlite3
    sqlite3/sqlite3.c
    sqlite3/sqlite3.h
    sqlite3/sqlite3ext.h)

target_include_directories(sqlite3 PUBLIC sqlite3)

# devkitA64/newlib 没有 sys/mman.h，且 Switch 上 mmap 无意义：
# 关掉 WAL（WAL 需要共享内存映射），并把 mmap 上限置 0。
if (NSEKA2L1_SWITCH)
    target_compile_definitions(sqlite3 PRIVATE
        SQLITE_OMIT_WAL
        SQLITE_OMIT_LOAD_EXTENSION
        SQLITE_MAX_MMAP_SIZE=0
        SQLITE_DEFAULT_MMAP_SIZE=0
        SQLITE_THREADSAFE=1
        SQLITE_TEMP_STORE=3)
endif ()

# miniBae. Later in driver, we will implement the full thing hopefully :D
# 可用性由顶层 CMakeLists.txt 探测（NSEKA2L1_HAVE_MINIBAE / NSEKA2L1_HAVE_TSF）
file(GLOB MINIBAE_SHARED_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/miniBAE/minibae/BAE_Source/Common/*.c
    ${CMAKE_CURRENT_SOURCE_DIR}/miniBAE/minibae/BAE_Source/Common/*.h
)

set(MINIBAE_INTERNAL_INCLUDE_DIRS
    ${CMAKE_CURRENT_SOURCE_DIR}/miniBAE/minibae/BAE_Source/Common/
    ${CMAKE_CURRENT_SOURCE_DIR}/miniBAE/minibae/BAE_Source/Platform/
    CACHE INTERNAL "MiniBAE internal include directories")

set(MINIBAE_PUBLIC_INCLUDE_DIRS
    ${CMAKE_CURRENT_SOURCE_DIR}/miniBAE/minibae/
    CACHE INTERNAL "MiniBAE public include directories")

set(MINIBAE_SHARED_SOURCES ${MINIBAE_SHARED_SOURCES} CACHE INTERNAL "MiniBAE source code")

# TinySoundFont
set (TSF_INCLUDE ${CMAKE_CURRENT_SOURCE_DIR} CACHE INTERNAL "TSF include path")

# SDL2
# Can't believe in 2022 the official CMake can't still ship a FindSDL2 with the program...
if (NOT ANDROID)
    if (NSEKA2L1_SWITCH)
        # devkitPro portlibs 中的 switch 版 SDL2，直接构造目标避免 FindSDL2 走偏
        set (PORTLIBS_DIR "${DEVKITPRO}/portlibs/switch")

        add_library(SDL2 INTERFACE)
        # 同时给出 include 与 include/SDL2：
        #   工程代码用 <SDL2/SDL.h>，部分第三方代码用 <SDL.h>
        target_include_directories(SDL2 INTERFACE
            "${PORTLIBS_DIR}/include"
            "${PORTLIBS_DIR}/include/SDL2")
        target_link_libraries(SDL2 INTERFACE
            "${PORTLIBS_DIR}/lib/libSDL2.a"
            "${PORTLIBS_DIR}/lib/libEGL.a"
            "${PORTLIBS_DIR}/lib/libGLESv2.a"
            "${PORTLIBS_DIR}/lib/libglapi.a"
            "${PORTLIBS_DIR}/lib/libdrm_nouveau.a"
            "${DEVKITPRO}/libnx/lib/libnx.a")
    else()
        set(CMAKE_MODULE_PATH ${CMAKE_MODULE_PATH} "${CMAKE_CURRENT_SOURCE_DIR}/sdl2-cmake-scripts")

        if(APPLE)
            set(SDL2_PATH "${CMAKE_CURRENT_SOURCE_DIR}/sdl2/macos" CACHE PATH "Where SDL2 is located" FORCE)
        elseif(WIN32)
            set(SDL2_PATH "${CMAKE_CURRENT_SOURCE_DIR}/sdl2/Windows" CACHE PATH "Where SDL2 is located" FORCE)
            set(SDL2_INCLUDE_DIR "${SDL2_PATH}/include" CACHE PATH "Where the SDL2 include files can be found" FORCE)
        endif()

        find_package(SDL2 REQUIRED)
        if (NOT TARGET SDL2)
            add_library(SDL2 INTERFACE)
            if (TARGET SDL2::SDL2)
                target_link_libraries(SDL2 INTERFACE SDL2::SDL2)
            else()
                target_include_directories(SDL2 INTERFACE "${SDL2_INCLUDE_DIR}" "${SDL2_INCLUDE_DIRS}")
                target_link_libraries(SDL2 INTERFACE "${SDL2_LIBRARY}" "${SDL2_LIBRARIES}")
            endif()
        endif()
    endif()
endif()

# libuv
# Switch 上不启用网络联机（netplay），因此 libuv/uvw/miniupnp 全部跳过。
if (NOT NSEKA2L1_SWITCH)
    option(LIBUV_BUILD_TESTS "Build test for libuv" OFF)
    option(LIBUV_BUILD_BENCH "Build bench for libuv" OFF)
    option(BUILD_UVW_LIBS "Build UVW libraries" ON)
    option(FETCH_LIBUV "Fetch the libuv repo using CMake FetchContent facility" ON)
    set (BUILD_TESTING OFF CACHE INTERNAL "Enable testing with ctest." FORCE)

    add_subdirectory(uvw)
    add_subdirectory(uvlooper)

    # UPNP

    option (UPNPC_BUILD_SHARED "Build shared library" FALSE)
    option (UPNPC_BUILD_TESTS "Build test executables" FALSE)
    option (UPNPC_BUILD_SAMPLE "Build sample executables" FALSE)
    option (UPNPC_NO_INSTALL "Disable installation" TRUE)

    add_subdirectory(miniupnp/miniupnpc)
endif()

# libtess2

add_library(libtess2
    libtess2/Source/bucketalloc.c
    libtess2/Source/bucketalloc.h
    libtess2/Source/dict.c
    libtess2/Source/dict.h
    libtess2/Source/geom.c
    libtess2/Source/geom.h
    libtess2/Source/mesh.c
    libtess2/Source/mesh.h
    libtess2/Source/priorityq.c
    libtess2/Source/priorityq.h
    libtess2/Source/sweep.c
    libtess2/Source/sweep.h
    libtess2/Source/tess.c
    libtess2/Source/tess.h)

target_include_directories(libtess2 PUBLIC libtess2/Include)

# RectangleBinPack
# 仓库中实际未被引用（dispatch 只是链接了目标名），源码缺失时直接跳过
if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/RectangleBinPack/CMakeLists.txt")
    add_subdirectory(RectangleBinPack)
else()
    message(STATUS "nseka2l1: RectangleBinPack not found -> skipped")
endif()

# Re2
option(RE2_BUILD_TESTING "enable testing for RE2" OFF)
add_subdirectory(re2)

# Discord-RPC
# NOTE: Literally brought this code from Vita3K. I give credits to the contributors! if you want
# specific name here please raise an issue on the tracker! Thanks a lot

if(ENABLE_DISCORD_RICH_PRESENCE)
	if(NOT EXISTS "${CMAKE_BINARY_DIR}/external/discord_game_sdk.zip")
		message(STATUS "Downloading discord gamesdk...")
		file(DOWNLOAD https://dl-game-sdk.discordapp.net/2.5.6/discord_game_sdk.zip
			"${CMAKE_BINARY_DIR}/external/discord_game_sdk.zip" SHOW_PROGRESS)
	endif()
endif()

if(ENABLE_DISCORD_RICH_PRESENCE)
	if(NOT EXISTS "${CMAKE_BINARY_DIR}/external/discord_game_sdk")
		file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/external/discord_game_sdk")
		execute_process(COMMAND ${CMAKE_COMMAND} -E tar xf "${CMAKE_BINARY_DIR}/external/discord_game_sdk.zip"
			WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/external/discord_game_sdk")
		file(RENAME "${CMAKE_BINARY_DIR}/external/discord_game_sdk/lib/x86_64/discord_game_sdk.so"
			"${CMAKE_BINARY_DIR}/external/discord_game_sdk/lib/x86_64/libdiscord_game_sdk.so")
	endif()

	add_library(discord-rpc STATIC
		${CMAKE_BINARY_DIR}/external/discord_game_sdk/cpp/achievement_manager.cpp
		${CMAKE_BINARY_DIR}/external/discord_game_sdk/cpp/activity_manager.cpp
		${CMAKE_BINARY_DIR}/external/discord_game_sdk/cpp/application_manager.cpp
		${CMAKE_BINARY_DIR}/external/discord_game_sdk/cpp/core.cpp
		${CMAKE_BINARY_DIR}/external/discord_game_sdk/cpp/image_manager.cpp
		${CMAKE_BINARY_DIR}/external/discord_game_sdk/cpp/lobby_manager.cpp
		${CMAKE_BINARY_DIR}/external/discord_game_sdk/cpp/network_manager.cpp
		${CMAKE_BINARY_DIR}/external/discord_game_sdk/cpp/overlay_manager.cpp
		${CMAKE_BINARY_DIR}/external/discord_game_sdk/cpp/relationship_manager.cpp
		${CMAKE_BINARY_DIR}/external/discord_game_sdk/cpp/storage_manager.cpp
		${CMAKE_BINARY_DIR}/external/discord_game_sdk/cpp/store_manager.cpp
		${CMAKE_BINARY_DIR}/external/discord_game_sdk/cpp/types.cpp
		${CMAKE_BINARY_DIR}/external/discord_game_sdk/cpp/user_manager.cpp
		${CMAKE_BINARY_DIR}/external/discord_game_sdk/cpp/voice_manager.cpp)

	if(APPLE)
		target_link_libraries(discord-rpc PUBLIC "${CMAKE_BINARY_DIR}/external/discord_game_sdk/lib/x86_64/discord_game_sdk.dylib")
	elseif(WIN32)
		target_link_libraries(discord-rpc PUBLIC "${CMAKE_BINARY_DIR}/external/discord_game_sdk/lib/x86_64/discord_game_sdk.dll.lib")
	elseif(UNIX)
		target_link_libraries(discord-rpc PUBLIC "${CMAKE_BINARY_DIR}/external/discord_game_sdk/lib/x86_64/libdiscord_game_sdk.so")
	endif()

	target_include_directories(discord-rpc PUBLIC "${CMAKE_BINARY_DIR}/external/discord_game_sdk/cpp")
	set_property(TARGET discord-rpc PROPERTY FOLDER externals)
endif()

add_library(thread-pool INTERFACE)
target_include_directories(thread-pool INTERFACE thread-pool/include)

if (NSEKA2L1_SWITCH)
    # 直接使用 portlibs 中的 freetype（SDL2_ttf 也依赖它）
    set (PORTLIBS_DIR "${DEVKITPRO}/portlibs/switch")

    add_library(freetype INTERFACE)
    target_include_directories(freetype INTERFACE
        "${PORTLIBS_DIR}/include/freetype2"
        "${PORTLIBS_DIR}/include")
    target_link_libraries(freetype INTERFACE
        "${PORTLIBS_DIR}/lib/libfreetype.a"
        "${PORTLIBS_DIR}/lib/libbz2.a"
        "${PORTLIBS_DIR}/lib/libpng16.a"
        "${PORTLIBS_DIR}/lib/libz.a")
elseif (CMAKE_CROSSCOMPILING)
    find_package(Freetype QUIET)
endif()
if (NSEKA2L1_SWITCH)
    # freetype 目标已在上面用 portlibs 构造，无需再处理
elseif (Freetype_FOUND AND NOT TARGET freetype)
    add_library(freetype INTERFACE)
    target_link_libraries(freetype INTERFACE ${FREETYPE_LIBRARIES})
    target_include_directories(freetype INTERFACE ${FREETYPE_INCLUDE_DIRS})
else()
    add_definitions(-DFT_CONFIG_OPTION_SUBPIXEL_RENDERING)

    set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
    set(FT_ENABLE_ERROR_STRINGS ON CACHE BOOL "" FORCE)

    add_subdirectory(freetype)
endif()

if (TARGET capstone::capstone_static)
    get_target_property(capstone_INCLUDE_DIRS capstone::capstone_static INTERFACE_INCLUDE_DIRECTORIES)
    set (capstone_INCLUDE_DIRS "${capstone_INCLUDE_DIRS}" PARENT_SCOPE)
else()
    set (capstone_INCLUDE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/capstone/include" PARENT_SCOPE)
endif()
set (YAML_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/yaml-cpp/include" PARENT_SCOPE)
set (LIBCXXABI_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/libcxxabi/include" PARENT_SCOPE)
set (FRSML_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/FRSML/include" PARENT_SCOPE)
set (GLM_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/glm" PARENT_SCOPE)
