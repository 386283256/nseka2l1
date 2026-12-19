#!/usr/bin/env bash
# 仅做 configure（快速验证 CMake 接线），不编译
set -euo pipefail
PROJ_HOST="$(cd "$(dirname "$0")/.." && pwd)"
DKP_ROOT="${DKP_ROOT:-/opt/dkp_root}"
DEST="$DKP_ROOT/work/nseka2l1"

mkdir -p "$DEST"
rsync -a --exclude '.git' --exclude '.workbuddy-ai' --exclude 'build*' --exclude 'dist' \
    "$PROJ_HOST/" "$DEST/"

cat > "$DEST/_configure_inner.sh" <<'INNER'
#!/bin/bash
export DEVKITPRO=/opt/devkitpro
export PATH=$DEVKITPRO/devkitA64/bin:$DEVKITPRO/tools/bin:$PATH
cd /work/nseka2l1
rm -rf build-switch
cmake -B build-switch -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-switch.cmake \
    -DCMAKE_BUILD_TYPE=Release 2>&1 | tail -40
INNER

chmod +x "$DEST/_configure_inner.sh"
chroot "$DKP_ROOT" /work/nseka2l1/_configure_inner.sh
