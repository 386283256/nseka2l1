#!/usr/bin/env bash
# =============================================================================
#  wsl-chroot-run.sh — 在 devkitPro chroot 中执行一个脚本
#
#  用法（在 WSL 内）：
#      bash scripts/wsl-chroot-run.sh <脚本路径> [参数...]
#
#  说明：chroot 内部看不到 /mnt/f 等宿主路径，因此先把脚本复制进
#        $DKP_ROOT/work/ 再执行。
# =============================================================================
set -e

DKP_ROOT="${DKP_ROOT:-/opt/dkp_root}"
SCRIPT="$1"
shift || true

if [ -z "$SCRIPT" ] || [ ! -f "$SCRIPT" ]; then
    echo "用法: $0 <脚本路径> [参数...]" >&2
    exit 1
fi

mkdir -p "$DKP_ROOT/work"
NAME="$(basename "$SCRIPT")"
cp "$SCRIPT" "$DKP_ROOT/work/$NAME"
chmod +x "$DKP_ROOT/work/$NAME"

chroot "$DKP_ROOT" "/work/$NAME" "$@"
