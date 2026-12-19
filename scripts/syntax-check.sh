#!/bin/bash
# 对新增/修改的 Switch 相关源文件做单文件语法检查（不依赖完整依赖树）
set -e
export DEVKITPRO=/opt/devkitpro
export PATH=$DEVKITPRO/devkitA64/bin:$DEVKITPRO/tools/bin:$PATH

SRC=${1:-/work/proj}
P=$SRC/emu

CFLAGS="-std=c++20 -march=armv8-a+crc+crypto -mtp=soft -D__SWITCH__ -O1 -fsyntax-only"
INC="-I$P/common/include -I$P/drivers/include -I$P/sdl2/include \
     -I$DEVKITPRO/libnx/include -I$DEVKITPRO/portlibs/switch/include \
     -I$DEVKITPRO/portlibs/switch/include/SDL2"

echo "=== switch_platform.cpp ==="
aarch64-none-elf-g++ $CFLAGS $INC "$P/sdl2/src/switch_platform.cpp" 2>&1 | head -30

echo "=== stream_sdl.cpp ==="
aarch64-none-elf-g++ $CFLAGS $INC "$P/drivers/src/audio/backend/sdl/stream_sdl.cpp" 2>&1 | head -30

echo "=== audio_sdl.cpp ==="
aarch64-none-elf-g++ $CFLAGS $INC "$P/drivers/src/audio/backend/sdl/audio_sdl.cpp" 2>&1 | head -30

echo "=== done ==="
