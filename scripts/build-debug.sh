#!/usr/bin/env bash
# 迭代用：同步源码 → 构建（keep-going）→ 汇总编译错误
set -uo pipefail
PROJ_HOST="$(cd "$(dirname "$0")/.." && pwd)"
DKP_ROOT="${DKP_ROOT:-/opt/dkp_root}"
DEST="$DKP_ROOT/work/nseka2l1"

mkdir -p "$DEST"
rsync -a --exclude '.git' --exclude '.workbuddy-ai' --exclude 'build*' --exclude 'dist' \
    "$PROJ_HOST/" "$DEST/"

cat > "$DEST/_build_debug.sh" <<'INNER'
#!/bin/bash
export DEVKITPRO=/opt/devkitpro
export PATH=$DEVKITPRO/devkitA64/bin:$DEVKITPRO/tools/bin:$PATH
cd /work/nseka2l1
# eka2l1_sdl2_nro 是 nx_create_nro 生成的打包目标（依赖 eka2l1_sdl2.elf）
cmake --build build-switch --target eka2l1_sdl2_nro -j"$(nproc)" -- -k 0 > /work/build.log 2>&1
echo "exit=$?"
echo "=== 错误统计 ==="
grep -c "error:" /work/build.log || true
echo "=== 前 40 条错误 ==="
grep "error:" /work/build.log | head -40
echo "=== 失败目标 ==="
grep -E "^FAILED:" /work/build.log | head -20
echo "=== 未定义符号 ==="
grep "undefined reference" /work/build.log | sed 's/.*undefined reference to //' | sort -u | head -30
echo "=== 产物 ==="
ls -lh /work/nseka2l1/build-switch/bin/*.nro 2>/dev/null || echo "(no nro)"
INNER

chmod +x "$DEST/_build_debug.sh"
chroot "$DKP_ROOT" /work/nseka2l1/_build_debug.sh
