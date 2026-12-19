#!/bin/bash
# 检测 devkitA64 预定义宏，确认平台宏组合
set -e
export DEVKITPRO=/opt/devkitpro
export PATH=$DEVKITPRO/devkitA64/bin:$DEVKITPRO/tools/bin:$PATH

echo "--- gcc ---"
aarch64-none-elf-gcc -dumpversion

echo "--- 相关宏 ---"
echo | aarch64-none-elf-gcc -dM -E - | grep -E '__unix__|__SWITCH__|__aarch64__|__linux__|_NEWLIB_VERSION|__NEWLIB__' | sort

echo "--- 关键头文件 ---"
S=$DEVKITPRO/devkitA64/aarch64-none-elf/include
for h in sys/mman.h pthread.h dirent.h unistd.h sys/socket.h; do
    if [ -f "$S/$h" ]; then echo "OK   $h"; else echo "MISS $h"; fi
done
