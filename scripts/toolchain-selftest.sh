#!/bin/bash
# 用 nseka2l1 的 toolchain-switch.cmake 构建一个最小 .nro，验证工具链文件本身正确
set -e
export DEVKITPRO=/opt/devkitpro
export PATH=$DEVKITPRO/devkitA64/bin:$DEVKITPRO/tools/bin:$PATH

PROJ=/work/cmtest
rm -rf "$PROJ"
mkdir -p "$PROJ/src"

cat > "$PROJ/CMakeLists.txt" <<'EOF'
cmake_minimum_required(VERSION 3.13)
project(nseka2l1_toolchain_probe C CXX)

add_executable(probe src/main.c)
nx_create_nro(probe OUTPUT "${CMAKE_BINARY_DIR}/probe.nro")
EOF

cat > "$PROJ/src/main.c" <<'EOF'
#include <stdio.h>
#include <switch.h>
int main(int argc, char **argv) {
    consoleInit(NULL);
    printf("nseka2l1 toolchain probe via cmake\n");
    consoleUpdate(NULL);
    while (appletMainLoop()) { consoleUpdate(NULL); }
    consoleExit(NULL);
    return 0;
}
EOF

cd "$PROJ"
cmake -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE=/work/toolchain-switch.cmake -DCMAKE_BUILD_TYPE=Release 2>&1 | tail -15
cmake --build build 2>&1 | tail -10
echo "--- 产物 ---"
ls -l build/*.nro
