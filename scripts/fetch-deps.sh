#!/usr/bin/env bash
# =============================================================================
#  fetch-deps.sh — 拉取 nseka2l1 构建所需的第三方依赖
#
#  背景：本仓库是源码快照，src/external 下的子模块目录都是空的。
#        GitHub 在国内网络经常不可达，因此这里按 "官方 → gitee → gitcode" 的顺序
#        依次尝试。
#
#  用法：
#      bash scripts/fetch-deps.sh              # 拉取全部
#      bash scripts/fetch-deps.sh --check      # 只检查，不下载
#
#  说明：
#    * 只拉取 Switch 构建真正需要的依赖；dynarmic / luajit / cubeb / libuv /
#      ffmpeg / freetype / SDL2 在 Switch 上分别由"不用"或 devkitPro portlibs 替代。
#    * 若某个依赖三种源都失败，脚本会把它列在最后的 MISSING 清单里，
#      请手动放置到对应目录（或用代理执行 git clone）。
# =============================================================================
set -u

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CHECK_ONLY=0
[ "${1:-}" = "--check" ] && CHECK_ONLY=1

MISSING=()
OK=0
SKIP=0

# path|url1|url2|url3
DEPS=(
    "src/external/fmt|https://gitee.com/mirrors_fmtlib/fmt.git|https://gitcode.com/gh_mirrors/fm/fmt.git|https://github.com/fmtlib/fmt.git"
    "src/external/spdlog|https://gitcode.com/gh_mirrors/sp/spdlog.git|https://gitee.com/mirrors/spdlog.git|https://github.com/gabime/spdlog.git"
    "src/external/glm|https://gitee.com/mirrors/glm.git|https://github.com/g-truc/glm.git"
    "src/external/yaml-cpp|https://gitee.com/mirrors/yaml-cpp.git|https://github.com/jbeder/yaml-cpp.git"
    "src/external/pugixml|https://gitee.com/mirrors/pugixml.git|https://github.com/zeux/pugixml.git"
    "src/external/xxHash|https://gitcode.com/gh_mirrors/xx/xxHash.git|https://github.com/Cyan4973/xxHash.git"
    "src/external/capstone|https://gitee.com/mirrors/capstone.git|https://github.com/capstone-engine/capstone.git"
    "src/external/stb|https://gitcode.com/gh_mirrors/st/stb.git|https://github.com/nothings/stb.git"
    "src/external/miniz|https://gitcode.com/gh_mirrors/mi/miniz.git|https://github.com/richgel999/miniz.git"
    "src/external/mbedtls|https://gitee.com/mirrors/mbedtls.git|https://github.com/Mbed-TLS/mbedtls.git"
    "src/external/re2|https://gitee.com/mirrors/re2.git|https://github.com/google/re2.git"
    "src/external/sqlite3|https://gitee.com/mirrors/sqlite3.git|https://github.com/sqlite/sqlite.git"
    "src/external/libtess2|https://gitee.com/mirrors/libtess2.git|https://github.com/memononen/libtess2.git"
    "src/external/thread-pool|https://gitcode.com/gh_mirrors/th/thread-pool.git|https://github.com/bshoshany/thread-pool.git"
    "src/external/lunasvg|https://gitcode.com/gh_mirrors/lu/lunasvg.git|https://github.com/sammycage/lunasvg.git"
    "src/external/microprofile|https://gitcode.com/gh_mirrors/mi/microprofile.git|https://github.com/jonasmr/microprofile.git"
    "src/external/SDL_GameControllerDB|https://gitcode.com/gh_mirrors/sd/SDL_GameControllerDB.git|https://github.com/mdqinc/SDL_GameControllerDB.git"
    "src/emu/drivers/resources/upscale|https://gitcode.com/gh_mirrors/up/upscale-shaders.git|https://github.com/EKA2L1/upscale-shaders.git"

    # ---- 可选 / 暂无法获取（缺失时构建会自动降级或跳过）----
    "src/external/libfat|https://gitee.com/mirrors/libfat.git|https://github.com/Vita3K/libfat16.git"
    "src/external/RectangleBinPack|https://github.com/juj/RectangleBinPack.git"
    "src/external/miniBAE|https://github.com/EKA2L1/miniBAE.git"
    "src/external/TinySoundFont|https://github.com/schellingb/TinySoundFont.git"
)

fetch_one() {
    local path="$1"
    shift
    local dest="$ROOT/$path"

    if [ -d "$dest" ] && [ -n "$(ls -A "$dest" 2>/dev/null)" ]; then
        echo "  [skip] $path  (已有内容)"
        SKIP=$((SKIP + 1))
        return 0
    fi

    if [ "$CHECK_ONLY" = "1" ]; then
        echo "  [miss] $path"
        MISSING+=("$path")
        return 1
    fi

    mkdir -p "$dest"

    for url in "$@"; do
        printf '  [try ] %-38s <- %s\n' "$path" "$url"
        if git clone --depth 1 "$url" "$dest" >/dev/null 2>&1; then
            echo "  [ ok ] $path"
            OK=$((OK + 1))
            return 0
        fi
        rm -rf "$dest"
        mkdir -p "$dest"
    done

    echo "  [MISS] $path  (所有源均失败)"
    MISSING+=("$path")
    return 1
}

echo "== nseka2l1 依赖拉取 =="
echo "仓库根目录: $ROOT"
echo

for entry in "${DEPS[@]}"; do
    IFS='|' read -r -a parts <<< "$entry"
    fetch_one "${parts[@]}"
done

echo
echo "== 版本锁定 =="
# 部分库的新版本改动了构建方式（需要额外子模块 / 引入 abseil 等），
# 这里锁定到 EKA2L1 能直接吃下的版本。
PINNED=(
    "src/external/mbedtls|v3.4.0|mbedtls 4.x 需要 framework 子模块"
    "src/external/re2|2022-06-01|新版 re2 依赖 abseil"
)

for entry in "${PINNED[@]}"; do
    IFS='|' read -r path tag reason <<< "$entry"
    dest="$ROOT/$path"
    [ -d "$dest/.git" ] || continue

    current="$(git -C "$dest" describe --tags --always 2>/dev/null || echo unknown)"
    if [ "$current" = "$tag" ]; then
        echo "  [ok  ] $path 已在 $tag"
        continue
    fi

    echo "  [pin ] $path -> $tag  ($reason)"
    if git -C "$dest" fetch --depth 1 origin "refs/tags/$tag:refs/tags/$tag" >/dev/null 2>&1 \
        && git -C "$dest" checkout -q "$tag"; then
        echo "  [ ok ] $path = $tag"
    else
        echo "  [warn] $path 切换到 $tag 失败，请手动处理"
    fi
done

echo
echo "== 汇总: 新拉取 $OK / 跳过 $SKIP / 缺失 ${#MISSING[@]} =="

if [ ${#MISSING[@]} -gt 0 ]; then
    echo "以下目录仍为空，请手动补齐（或用代理 git clone）："
    for m in "${MISSING[@]}"; do
        echo "  - $m"
    done
    echo
    echo "提示：miniBAE / TinySoundFont 缺失时构建会自动关闭 MIDI 合成（游戏无背景音乐）；"
    echo "      RectangleBinPack / libfat 缺失会导致 configure 失败，需优先补齐。"
    exit 1
fi
