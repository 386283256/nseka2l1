#!/usr/bin/env bash
# =============================================================================
#  build-switch.sh — 在 WSL 中构建 nseka2l1.nro
#
#  前提：
#    * WSL 内已有 devkitPro（本机安装在 /opt/dkp_root，可用 DKP_ROOT 覆盖）
#    * 依赖已就绪：bash scripts/fetch-deps.sh
#
#  用法：
#      bash scripts/build-switch.sh            # Release 构建（-g1，够 addr2line）
#      bash scripts/build-switch.sh --clean    # 先清空构建目录（全量重编）
#      bash scripts/build-switch.sh --debug    # 完整调试信息（ELF 很大，链接慢）
#
#  说明：chroot 内看不到 /mnt/f，因此先把工程同步到 $DKP_ROOT/work/nseka2l1
#        再在 chroot 里配置与编译，最后把 .nro 拷回 dist/switch/。
#
#  提速要点（改这里之前先读）：
#    * 走 ccache：全量重编从 ~10 分钟降到 ~1 分钟（首次仍是冷缓存）
#    * Release 用 -g1 而不是 -g：ELF 从 ~317MB 降到 ~60MB，链接快一倍以上，
#      addr2line 仍然可用（有行号表）；要查变量再 --debug
#    * 只有改到 src/emu/common/include 这类公共头文件才会触发全量重编，
#      改 .cpp 通常 30~60 秒
# =============================================================================
set -euo pipefail

PROJ_HOST="$(cd "$(dirname "$0")/.." && pwd)"
DKP_ROOT="${DKP_ROOT:-/opt/dkp_root}"
DEST="$DKP_ROOT/work/nseka2l1"
BUILD_TYPE="${BUILD_TYPE:-Release}"
CCACHE_DIR_INNER="${CCACHE_DIR_INNER:-/root/.ccache}"

# Release 默认只带行号表；--debug 时恢复完整调试信息
RELEASE_FLAGS="-O3 -mtune=cortex-a57 -DNDEBUG -g1"
CLEAN=0

for arg in "$@"; do
    case "$arg" in
        --clean) CLEAN=1 ;;
        --debug) RELEASE_FLAGS="-O2 -DNDEBUG -g" ;;
        *) echo "未知参数：$arg" >&2; exit 1 ;;
    esac
done

if [ ! -d "$DKP_ROOT/opt/devkitpro/devkitA64" ]; then
    echo "错误：未找到 devkitPro，请检查 DKP_ROOT（当前：$DKP_ROOT）" >&2
    exit 1
fi

if [ "$CLEAN" = "1" ]; then
    rm -rf "$DEST/build-switch"
fi

T0=$(date +%s)
phase() {
    local now
    now=$(date +%s)
    echo "   （上一阶段耗时 $((now - T0)) 秒）"
    T0=$now
}

echo "== 1/4 同步源码到 chroot =="
mkdir -p "$DEST"
rsync -a \
    --exclude '.git' \
    --exclude '.workbuddy-ai' \
    --exclude 'build' \
    --exclude 'build-switch' \
    --exclude 'dist' \
    --exclude 'native' \
    --exclude 'screenshots' \
    "$PROJ_HOST/" "$DEST/"
phase

echo "== 2/4 生成 chroot 内构建脚本 =="
cat > "$DEST/_build_inner.sh" <<'INNER'
#!/bin/bash
set -e
export DEVKITPRO=/opt/devkitpro
export PATH=$DEVKITPRO/devkitA64/bin:$DEVKITPRO/tools/bin:$PATH
export CCACHE_DIR=__CCACHE_DIR__
export CCACHE_COMPRESS=1
export CCACHE_MAXSIZE=8G
cd /work/nseka2l1

CCACHE_ARGS=()
if command -v ccache >/dev/null 2>&1; then
    CCACHE_ARGS+=("-DCMAKE_C_COMPILER_LAUNCHER=ccache"
                  "-DCMAKE_CXX_COMPILER_LAUNCHER=ccache")
else
    echo "提示：未安装 ccache，全量重编会比较慢（apt install ccache 可解决）"
fi

cmake -B build-switch -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-switch.cmake \
    -DCMAKE_BUILD_TYPE=__BUILD_TYPE__ \
    -DCMAKE_C_FLAGS_RELEASE="__RELEASE_FLAGS__" \
    -DCMAKE_CXX_FLAGS_RELEASE="__RELEASE_FLAGS__" \
    -DEKA2L1_BUILD_TOOLS=OFF \
    -DEKA2L1_BUILD_TESTS=OFF \
    -DEKA2L1_ENABLE_SCRIPTING_ABILITY=OFF \
    -DEKA2L1_NO_QT_FRONTEND=ON \
    -DEKA2L1_BUILD_SDL2_FRONTEND=ON \
    "${CCACHE_ARGS[@]}"

cmake --build build-switch --target eka2l1_sdl2_nro -j"$(nproc)"

if command -v ccache >/dev/null 2>&1; then
    echo "--- ccache 命中统计 ---"
    ccache -s | head -8
fi
INNER

sed -i "s|__BUILD_TYPE__|${BUILD_TYPE}|" "$DEST/_build_inner.sh"
sed -i "s|__CCACHE_DIR__|${CCACHE_DIR_INNER}|" "$DEST/_build_inner.sh"
sed -i "s|__RELEASE_FLAGS__|${RELEASE_FLAGS}|" "$DEST/_build_inner.sh"
chmod +x "$DEST/_build_inner.sh"
phase

echo "== 3/4 编译（chroot: devkitA64） =="
chroot "$DKP_ROOT" /work/nseka2l1/_build_inner.sh
phase

echo "== 4/4 收集产物 =="
mkdir -p "$PROJ_HOST/dist/switch"
cp "$DEST/build-switch/bin/nseka2l1.nro" "$PROJ_HOST/dist/switch/nseka2l1.nro"
ls -lh "$PROJ_HOST/dist/switch/nseka2l1.nro"
if command -v python3 >/dev/null 2>&1; then
    python3 "$PROJ_HOST/scripts/package-switch-release.py"
fi

echo
echo "完成。把 nseka2l1.nro 放到 SD 卡：/switch/nseka2l1.nro"
echo "首次运行会在 sdmc:/switch/nseka2l1/ 下创建数据目录。"
