#!/usr/bin/env bash
# 最小工具链验证：编译一个 hello .nro，确认 devkitA64 + libnx + elf2nro 全链路可用。
set -e

DKP_ROOT="${DKP_ROOT:-/opt/dkp_root}"
DKP="${DKP:-/opt/devkitpro}"

mkdir -p "$DKP_ROOT/work/hello"
cat > "$DKP_ROOT/work/hello/main.c" <<'EOF'
#include <stdio.h>
#include <switch.h>
int main(int argc, char **argv) {
    consoleInit(NULL);
    printf("nseka2l1 toolchain probe ok\n");
    consoleUpdate(NULL);
    while (appletMainLoop()) { consoleUpdate(NULL); }
    consoleExit(NULL);
    return 0;
}
EOF

cat > "$DKP_ROOT/work/hello/build.sh" <<'EOF'
#!/bin/bash
set -e
export DEVKITPRO=/opt/devkitpro
export PATH=$DEVKITPRO/devkitA64/bin:$DEVKITPRO/tools/bin:$PATH
cd /work/hello
aarch64-none-elf-gcc -O2 -march=armv8-a+crc+crypto -mtp=soft -fPIE \
    -I$DEVKITPRO/libnx/include main.c -o hello.elf \
    -specs=$DEVKITPRO/libnx/switch.specs \
    -L$DEVKITPRO/libnx/lib -L$DEVKITPRO/portlibs/switch/lib -lnx
echo "--- elf ---"
ls -l hello.elf
elf2nro hello.elf nseka2l1.nro --icon=$DEVKITPRO/libnx/default_icon.jpg
echo "--- nro ---"
ls -l nseka2l1.nro
EOF

chmod +x "$DKP_ROOT/work/hello/build.sh"
chroot "$DKP_ROOT" /work/hello/build.sh
