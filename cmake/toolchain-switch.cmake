# =============================================================================
#  toolchain-switch.cmake — nseka2l1 Nintendo Switch 交叉编译工具链
#
#  依赖 devkitPro (devkitA64 + libnx)，默认安装位置 /opt/devkitpro。
#  在 WSL 中通常通过 chroot 进入 devkitPro 根文件系统后调用：
#      cmake -B build-switch -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-switch.cmake
#
#  可用环境变量覆盖：
#      DEVKITPRO   devkitPro 根目录（默认 /opt/devkitpro）
# =============================================================================

if(NOT DEFINED ENV{DEVKITPRO} AND NOT DEFINED DEVKITPRO)
    if(EXISTS "/opt/devkitpro")
        set(ENV{DEVKITPRO} "/opt/devkitpro")
    else()
        message(FATAL_ERROR
            "找不到 devkitPro。请先设置 DEVKITPRO 环境变量（例如 export DEVKITPRO=/opt/devkitpro）。")
    endif()
endif()

set(DEVKITPRO "$ENV{DEVKITPRO}")
set(CMAKE_SYSTEM_NAME NintendoSwitch)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

# devkitPro 官方平台脚本：负责编译器、sysroot、portlibs、pkg-config 与打包工具
include(${DEVKITPRO}/cmake/Switch.cmake)

# Switch 的 CPU 是 Cortex-A57 (ARMv8-A)，homebrew 允许使用 crc/crypto 扩展
set(NSW_ARCH_FLAGS "-march=armv8-a+crc+crypto -mtp=soft")

set(CMAKE_C_FLAGS_INIT "${NSW_ARCH_FLAGS} -D__SWITCH__")
set(CMAKE_CXX_FLAGS_INIT "${NSW_ARCH_FLAGS} -D__SWITCH__")

# --gc-sections 配合 -ffunction-sections/-fdata-sections 回收未引用的代码，
# 能把 .nro 体积砍掉一半以上（模拟器里大量代码是按平台/后端条件编译进来的）。
set(CMAKE_EXE_LINKER_FLAGS_INIT
    "-specs=${DEVKITPRO}/libnx/switch.specs -Wl,--gc-sections -Wl,--as-needed")

# 静态链接，产出可直接打包的 ELF
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
