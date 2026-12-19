add_executable(eka2l1_sdl2
    include/sdl2/emu_window_sdl2.h
    include/sdl2/gl_context_sdl2.h
    src/emu_window_sdl2.cpp
    src/gl_context_sdl2.cpp
    src/dialog_driver_sdl2.cpp
    src/main.cpp
)

if (NSEKA2L1_SWITCH)
    target_sources(eka2l1_sdl2 PRIVATE
        include/sdl2/switch_platform.h
        src/switch_platform.cpp)
endif()

target_include_directories(eka2l1_sdl2 PUBLIC include)

# -----------------------------------------------------------------------------
# SDL2_ttf
# -----------------------------------------------------------------------------
if (NSEKA2L1_SWITCH)
    set (PORTLIBS_DIR "${DEVKITPRO}/portlibs/switch")
    set (SDL2_TTF_LIBRARY "${PORTLIBS_DIR}/lib/libSDL2_ttf.a")

    if (NOT EXISTS "${SDL2_TTF_LIBRARY}")
        message(FATAL_ERROR "SDL2_ttf not found in ${PORTLIBS_DIR}/lib")
    endif()
else()
    find_library(SDL2_TTF_LIBRARY NAMES SDL2_ttf)
    if (NOT SDL2_TTF_LIBRARY)
        message(FATAL_ERROR "SDL2_ttf not found")
    endif()
endif()

# -----------------------------------------------------------------------------
# 链接依赖
# -----------------------------------------------------------------------------
if (NSEKA2L1_SWITCH)
    # 同上：让工程自带 glad 头优先于 portlibs 里的旧版 glad
    target_include_directories(eka2l1_sdl2 BEFORE PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/../../external/glad/include")

    # 配合 -ffunction-sections/-fdata-sections 回收未引用代码，显著缩小 .nro
    target_link_options(eka2l1_sdl2 PRIVATE "-Wl,--gc-sections")

    # 注意：gdbstub 是 epoc/system 的依赖，Switch 上同样会被构建
    # （libnx 提供 BSD socket，远程调试可用），因此这里也要链接它。
    target_link_libraries(eka2l1_sdl2 PRIVATE
        common
        config
        drivers
        epoc
        epocservs
        epockern
        epocpkg
        epocloader
        gdbstub
        j2me
        stb
        lunasvg
        yaml-cpp
        SDL2
        ${SDL2_TTF_LIBRARY}
        "${PORTLIBS_DIR}/lib/libfreetype.a"
        "${PORTLIBS_DIR}/lib/libharfbuzz.a"
        "${PORTLIBS_DIR}/lib/libpng16.a"
        "${PORTLIBS_DIR}/lib/libbz2.a"
        "${PORTLIBS_DIR}/lib/libz.a"
        glad
        "${PORTLIBS_DIR}/lib/libEGL.a"
        "${PORTLIBS_DIR}/lib/libGLESv2.a"
        "${PORTLIBS_DIR}/lib/libglapi.a"
        "${PORTLIBS_DIR}/lib/libdrm_nouveau.a"
        "${DEVKITPRO}/libnx/lib/libnx.a")
else()
    target_link_libraries(eka2l1_sdl2 PRIVATE
        common
        config
        drivers
        epoc
        epocservs
        epockern
        epocpkg
        epocloader
        gdbstub
        uvw
        j2me
        stb
        lunasvg
        yaml-cpp
        SDL2
        ${SDL2_TTF_LIBRARY}
        glad
    )
endif()

if (EKA2L1_ENABLE_SCRIPTING_ABILITY)
    set_target_properties(eka2l1_sdl2 PROPERTIES ENABLE_EXPORTS 1)

    if (CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_link_libraries(eka2l1_sdl2 PRIVATE -Wl,--whole-archive $<TARGET_FILE:scripting> -Wl,--no-whole-archive)
    else()
        target_link_libraries(eka2l1_sdl2 PRIVATE scripting)
    endif()
endif()

set_target_properties(eka2l1_sdl2 PROPERTIES OUTPUT_NAME eka2l1_sdl2
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/bin"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/bin"
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${CMAKE_BINARY_DIR}/bin")

add_dependencies(eka2l1_sdl2
    audiooutputrouting
    avkonfep
    ecam
    scdv
    mediaclientaudio
    mediaclientaudiostream
    mediaclientvideo
    vibractrl
    backlightctrl
    postingsurfacefactory
    goommonitor)

# -----------------------------------------------------------------------------
# 资源部署 / 打包
# -----------------------------------------------------------------------------
if (NSEKA2L1_SWITCH)
    # 把运行期需要的资源做成 romfs 打进 .nro，玩家无需手动拷文件
    set (NSEKA2L1_ROMFS_DIR "${CMAKE_BINARY_DIR}/romfs")
    set (NSEKA2L1_ROMFS_STAMP "${CMAKE_BINARY_DIR}/romfs.stamp")

    # nx_create_nro 在 configure 阶段就会检查 romfs 目录是否存在，
    # 这里先建一个空目录，真正的内容由下面的 custom command 在编译前填充。
    file(MAKE_DIRECTORY "${NSEKA2L1_ROMFS_DIR}")

    add_custom_command(
        OUTPUT "${NSEKA2L1_ROMFS_STAMP}"
        COMMAND ${CMAKE_COMMAND} -E rm -rf "${NSEKA2L1_ROMFS_DIR}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${NSEKA2L1_ROMFS_DIR}/scripts"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${NSEKA2L1_ROMFS_DIR}/scripts/disabled"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${NSEKA2L1_ROMFS_DIR}/resources"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${NSEKA2L1_ROMFS_DIR}/resources/upscale"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${NSEKA2L1_ROMFS_DIR}/compat"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${NSEKA2L1_ROMFS_DIR}/patch"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PROJECT_SOURCE_DIR}/miscs/panic/panic.json" "${NSEKA2L1_ROMFS_DIR}/"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${PROJECT_SOURCE_DIR}/src/scripts/" "${NSEKA2L1_ROMFS_DIR}/scripts/"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${PROJECT_SOURCE_DIR}/src/emu/drivers/resources/gles/" "${NSEKA2L1_ROMFS_DIR}/resources/"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${PROJECT_SOURCE_DIR}/src/emu/drivers/resources/upscale/" "${NSEKA2L1_ROMFS_DIR}/resources/upscale/"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PROJECT_SOURCE_DIR}/src/emu/drivers/resources/defaultbank.hsb" "${NSEKA2L1_ROMFS_DIR}/resources/"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PROJECT_SOURCE_DIR}/src/emu/drivers/resources/defaultbank.sf2" "${NSEKA2L1_ROMFS_DIR}/resources/"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PROJECT_SOURCE_DIR}/src/emu/sdl2/resources/splash.jpg" "${NSEKA2L1_ROMFS_DIR}/resources/"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${NSEKA2L1_ROMFS_DIR}/resources/icons"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${PROJECT_SOURCE_DIR}/src/emu/sdl2/resources/icons/" "${NSEKA2L1_ROMFS_DIR}/resources/icons/"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${PROJECT_SOURCE_DIR}/miscs/compat/" "${NSEKA2L1_ROMFS_DIR}/compat/"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/patch/" "${NSEKA2L1_ROMFS_DIR}/patch/"
        COMMAND ${CMAKE_COMMAND} -E touch "${NSEKA2L1_ROMFS_STAMP}"
        COMMENT "Staging nseka2l1 romfs"
        DEPENDS "${PROJECT_SOURCE_DIR}/src/emu/sdl2/resources/splash.jpg"
            "${PROJECT_SOURCE_DIR}/src/emu/sdl2/resources/icons/apps.png"
            "${PROJECT_SOURCE_DIR}/src/emu/sdl2/resources/icons/install.png"
            "${PROJECT_SOURCE_DIR}/src/emu/sdl2/resources/icons/firmware.png"
            "${PROJECT_SOURCE_DIR}/src/emu/sdl2/resources/icons/settings.png"
            "${PROJECT_SOURCE_DIR}/src/emu/sdl2/resources/icons/exit.png"
        VERBATIM)

    add_custom_target(nseka2l1_romfs DEPENDS "${NSEKA2L1_ROMFS_STAMP}")
    if (TARGET goommonitor)
        add_dependencies(nseka2l1_romfs goommonitor)
    endif()
    add_dependencies(eka2l1_sdl2 nseka2l1_romfs)

    nx_generate_nacp(OUTPUT "${CMAKE_BINARY_DIR}/nseka2l1.nacp"
        NAME "nseka2l1" AUTHOR "Moxne" VERSION "0.1.0")

    nx_create_nro(eka2l1_sdl2
        OUTPUT "${CMAKE_BINARY_DIR}/bin/nseka2l1.nro"
        ICON "${CMAKE_CURRENT_SOURCE_DIR}/resources/hbmenu_icon.jpg"
        NACP "${CMAKE_BINARY_DIR}/nseka2l1.nacp"
        ROMFS "${NSEKA2L1_ROMFS_DIR}")
else()
    add_custom_command(
        TARGET eka2l1_sdl2
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:eka2l1_sdl2>/scripts"
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:eka2l1_sdl2>/scripts/disabled"
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:eka2l1_sdl2>/resources"
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:eka2l1_sdl2>/resources/upscale"
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:eka2l1_sdl2>/compat"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PROJECT_SOURCE_DIR}/miscs/panic/panic.json" "$<TARGET_FILE_DIR:eka2l1_sdl2>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PROJECT_SOURCE_DIR}/miscs/utils/leavehook.py" "$<TARGET_FILE_DIR:eka2l1_sdl2>/scripts/disabled/"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${PROJECT_SOURCE_DIR}/src/scripts/" "$<TARGET_FILE_DIR:eka2l1_sdl2>/scripts/"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${PROJECT_SOURCE_DIR}/src/emu/drivers/resources/$<IF:$<STREQUAL:${CMAKE_SYSTEM_PROCESSOR},aarch64>,gles,gl>/" "$<TARGET_FILE_DIR:eka2l1_sdl2>/resources/"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${PROJECT_SOURCE_DIR}/src/emu/drivers/resources/upscale/" "$<TARGET_FILE_DIR:eka2l1_sdl2>/resources/upscale/"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PROJECT_SOURCE_DIR}/src/emu/drivers/resources/defaultbank.hsb" "$<TARGET_FILE_DIR:eka2l1_sdl2>/resources/"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PROJECT_SOURCE_DIR}/src/emu/drivers/resources/defaultbank.sf2" "$<TARGET_FILE_DIR:eka2l1_sdl2>/resources/"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${PROJECT_SOURCE_DIR}/miscs/compat/" "$<TARGET_FILE_DIR:eka2l1_sdl2>/compat/"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PROJECT_SOURCE_DIR}/src/external/SDL_GameControllerDB/gamecontrollerdb.txt" "$<TARGET_FILE_DIR:eka2l1_sdl2>/resources/"
    )
endif()

if (EKA2L1_ENABLE_SCRIPTING_ABILITY AND LUA_DLL_PATH)
    add_custom_command(
        TARGET eka2l1_sdl2
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${LUA_DLL_PATH}" "$<TARGET_FILE_DIR:eka2l1_sdl2>"
    )
endif()
