if (BUILD_WITH_VULKAN)
    set(DRIVERS_VULKAN_SRC
            include/drivers/graphics/backend/vulkan/graphics_vulkan.h
            src/graphics/backend/vulkan/graphics_vulkan.cpp)
endif ()

# MIDI 合成后端：miniBAE / TinySoundFont（源码缺失时自动跳过）
set (DRIVERS_MIDI_BACKEND_SRC "")

if (NSEKA2L1_HAVE_MINIBAE)
    list (APPEND DRIVERS_MIDI_BACKEND_SRC
        include/drivers/audio/backend/minibae/player_minibae.h
        src/audio/backend/minibae/player_minibae.cpp
        src/audio/backend/bae_platimpl.cpp)
endif()

if (NSEKA2L1_HAVE_TSF)
    list (APPEND DRIVERS_MIDI_BACKEND_SRC
        include/drivers/audio/backend/tinysoundfont/player_tsf.h
        src/audio/backend/tinysoundfont/player_tsf.cpp)
endif()

# 音频后端：Switch 没有 cubeb 后端，改用 SDL2 音频子系统
if (NSEKA2L1_SWITCH)
    set(DRIVERS_AUDIO_BACKEND_SRC
            include/drivers/audio/backend/sdl/audio_sdl.h
            include/drivers/audio/backend/sdl/stream_sdl.h
            src/audio/backend/sdl/audio_sdl.cpp
            src/audio/backend/sdl/stream_sdl.cpp)
else()
    set(DRIVERS_AUDIO_BACKEND_SRC
            include/drivers/audio/backend/cubeb/audio_cubeb.h
            include/drivers/audio/backend/cubeb/stream_cubeb.h
            src/audio/backend/cubeb/audio_cubeb.cpp
            src/audio/backend/cubeb/stream_cubeb.cpp)
endif()

add_library(drivers
        include/drivers/itc.h
        include/drivers/driver.h
        include/drivers/audio/audio.h
        include/drivers/audio/dsp.h
        include/drivers/audio/player.h
        include/drivers/audio/stream.h
        ${DRIVERS_AUDIO_BACKEND_SRC}
        include/drivers/audio/backend/ffmpeg/dsp_ffmpeg.h
        include/drivers/audio/backend/ffmpeg/player_ffmpeg.h
        ${DRIVERS_MIDI_BACKEND_SRC}
        include/drivers/audio/backend/dsp_shared.h
        include/drivers/audio/backend/player_shared.h
        include/drivers/camera/camera_collection.h
        include/drivers/hwrm/backend/vibration_null.h
        include/drivers/hwrm/vibration.h
        include/drivers/graphics/buffer.h
        include/drivers/graphics/emu_window.h
        include/drivers/graphics/fb.h
        include/drivers/graphics/context.h
        include/drivers/graphics/graphics.h
        include/drivers/graphics/input_desc.h
        include/drivers/graphics/shader.h
        include/drivers/graphics/texture.h
        include/drivers/graphics/backend/graphics_driver_shared.h
        include/drivers/graphics/backend/ogl/buffer_ogl.h
        include/drivers/graphics/backend/ogl/common_ogl.h
        include/drivers/graphics/backend/ogl/fb_ogl.h
        include/drivers/graphics/backend/ogl/graphics_ogl.h
        include/drivers/graphics/backend/ogl/input_desc_ogl.h
        include/drivers/graphics/backend/ogl/shader_ogl.h
        include/drivers/graphics/backend/ogl/texture_ogl.h
        include/drivers/input/emu_controller.h
        include/drivers/sensor/sensor.h
        include/drivers/video/backend/ffmpeg/video_player_ffmpeg.h
        include/drivers/video/video.h
        src/driver.cpp
        src/itc.cpp
        src/audio/audio.cpp
        src/audio/dsp.cpp
        src/audio/player.cpp
        src/audio/stream.cpp
        src/audio/backend/ffmpeg/dsp_ffmpeg.cpp
        src/audio/backend/ffmpeg/player_ffmpeg.cpp
        src/audio/backend/dsp_shared.cpp
        src/audio/backend/player_shared.cpp
        src/camera/camera_collection.cpp
        src/hwrm/backend/vibration_null.cpp
        src/hwrm/vibration.cpp
        src/input/common.cpp
        src/graphics/buffer.cpp
        src/graphics/context.cpp
        src/graphics/fb.cpp
        src/graphics/graphics.cpp
        src/graphics/input_desc.cpp
        src/graphics/shader.cpp
        src/graphics/texture.cpp
        src/graphics/backend/graphics_driver_shared.cpp
        src/graphics/backend/ogl/buffer_ogl.cpp
        src/graphics/backend/ogl/common_ogl.cpp
        src/graphics/backend/ogl/etcdec.cxx
        src/graphics/backend/ogl/fb_ogl.cpp
        src/graphics/backend/ogl/graphics_ogl.cpp
        src/graphics/backend/ogl/input_desc_ogl.cpp
        src/graphics/backend/ogl/pvrt-dec.cpp
        src/graphics/backend/ogl/texture_ogl.cpp
        src/graphics/backend/ogl/shader_ogl.cpp
        src/sensor/backend/null/sensor_null.cpp
        src/sensor/sensor.cpp
        src/video/backend/ffmpeg/video_player_ffmpeg.cpp
        src/video/video.cpp
        ${DRIVERS_VULKAN_SRC})
if (NOT ANDROID)
    target_sources(drivers PRIVATE
        include/drivers/input/backend/emu_controller_sdl2.h
        include/drivers/hwrm/backend/vibration_sdl2.h
        src/graphics/emu_window.cpp
        src/input/backend/emu_controller_sdl2.cpp
        src/input/emu_controller.cpp
        src/hwrm/backend/vibration_sdl2.cpp
        src/sdl2_scoping.cpp
        src/sdl2_scoping.h)
else()
    target_sources(drivers PRIVATE
        include/drivers/camera/backend/android/camera_android.h
        include/drivers/camera/backend/android/camera_collection_android.h
        include/drivers/hwrm/backend/vibration_jdk.h
        src/camera/backend/android/camera_android.cpp
        src/camera/backend/android/camera_collection_android.cpp
        src/camera/backend/android/emulator_camera_jni.cpp
        src/camera/backend/android/emulator_camera_jni.h
        src/hwrm/backend/vibration_jdk.cpp
        src/sensor/backend/android/sensor_android.cpp
        src/sensor/backend/android/sensor_android.h)
endif()

if(WIN32)
    target_sources(drivers PRIVATE
        include/drivers/audio/backend/wmf/player_wmf.h
        include/drivers/audio/backend/wmf/wmf_loader.h
        src/audio/backend/wmf/wmf_loader.cpp
        src/audio/backend/wmf/player_wmf.cpp
        src/graphics/backend/context_wgl.cpp
        src/graphics/backend/context_wgl.h
    )

    target_link_libraries(drivers PRIVATE opengl32.lib Mfuuid.lib Propsys.lib)
elseif(APPLE)
    target_sources(drivers PRIVATE
        src/graphics/backend/context_agl.h
        src/graphics/backend/context_agl.mm
    )
elseif(HAIKU)
    target_sources(drivers PRIVATE
        src/graphics/backend/context_bgl.cpp
        src/graphics/backend/context_bgl.h
    )
elseif(ANDROID)
    target_sources(drivers PRIVATE
        src/graphics/backend/context_egl.cpp
        src/graphics/backend/context_egl.h
        src/graphics/backend/context_egl_android.cpp
        src/graphics/backend/context_egl_android.h
    )
elseif(NSEKA2L1_SWITCH)
    # Switch：实际渲染上下文由 SDL2 前端创建（gl_context_sdl2 → SDL_GL_CreateContext），
    # 驱动层保留一份通用 EGL 实现作为回退，并链接 libnx 提供的 EGL/GLESv2。
    target_sources(drivers PRIVATE
        src/graphics/backend/context_egl.cpp
        src/graphics/backend/context_egl.h
    )

    target_link_libraries(drivers PUBLIC
        "${DEVKITPRO}/portlibs/switch/lib/libEGL.a"
        "${DEVKITPRO}/portlibs/switch/lib/libGLESv2.a"
        "${DEVKITPRO}/portlibs/switch/lib/libglapi.a")
else()
    find_package(Wayland REQUIRED EGL)

    target_sources(drivers PRIVATE
        src/graphics/backend/context_egl.cpp
        src/graphics/backend/context_egl.h
        src/graphics/backend/context_wayland.cpp
        src/graphics/backend/context_wayland.h
    )

    if (CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|ARM64")
        target_link_libraries(drivers PUBLIC ${WAYLAND_LIBRARIES} EGL GLESv2)
    else()
        find_package(X11 REQUIRED)
        find_package(OpenGL REQUIRED)

        target_sources(drivers PRIVATE
            src/graphics/backend/context_glx.cpp
            src/graphics/backend/context_glx.h
        )

        target_link_libraries(drivers PUBLIC ${OPENGL_LIBRARIES} ${X11_LIBRARIES} ${WAYLAND_LIBRARIES} EGL)
    endif()
endif()

# Make miniBAE build alone so that its include directories don't messed up system headers
if (NSEKA2L1_HAVE_MINIBAE)
    add_library(miniBAE_EMU STATIC ${MINIBAE_SHARED_SOURCES})
    target_include_directories(miniBAE_EMU
        PRIVATE include/drivers/audio/backend/minibae ${MINIBAE_INTERNAL_INCLUDE_DIRS})
    target_compile_options(miniBAE_EMU PRIVATE
        -Wno-int-conversion -Wno-incompatible-pointer-types -Wno-int-to-pointer-cast)
    target_link_libraries(miniBAE_EMU PRIVATE common)
endif()

set (DRIVERS_MIDI_LINK "")
if (NSEKA2L1_HAVE_MINIBAE)
    set (DRIVERS_MIDI_LINK miniBAE_EMU)
endif()

if (NSEKA2L1_SWITCH)
    # devkitPro portlibs 里带了一份很旧的 glad（只有 GLES2、没有 gladLoadGLES2Loader /
    # glad_set_post_callback / PVRTC 宏），而它又会通过 ffmpeg/SDL2 的 interface include
    # 目录抢先被找到。这里把工程自带的 glad 头目录前置，确保优先命中。
    target_include_directories(drivers BEFORE PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/../../external/glad/include")
    target_link_libraries(drivers PRIVATE common ffmpeg glad glm ${DRIVERS_MIDI_LINK} SDL2)
else()
    target_link_libraries(drivers PRIVATE common cubeb ffmpeg glad glm ${DRIVERS_MIDI_LINK})
    if (NOT ANDROID)
        target_link_libraries(drivers PRIVATE SDL2)
    else()
        target_link_libraries(drivers PRIVATE android)
    endif()
endif()

target_include_directories(drivers PUBLIC include ${MINIBAE_PUBLIC_INCLUDE_DIRS} ${TSF_INCLUDE})

if (BUILD_WITH_VULKAN)
    target_link_libraries(drivers PRIVATE Vulkan)
endif ()
