# nseka2l1 — Symbian / EKA2 (N-Gage) Emulator for Nintendo Switch

基于 [EKA2L1](https://github.com/EKA2L1/EKA2L1)（GPLv3）的 **Nintendo Switch** 移植版，采用 **dynarmic ARM64 JIT** 后端，支持中文主界面、Symbian / N-Gage 固件与 SIS 应用安装运行，产物为单文件 `nseka2l1.nro`。

## 核心特性

- **高性能 CPU 后端**：启用 **dynarmic ARM64 JIT**（128MB 代码缓存、内联页表 fastmem-lite、换进程按页复用翻译），并在应用程序模式下为 **N-Gage** 分配额外 64MB 双 JIT 缓存，避免 PlayServer 与 player 频繁切换时的重编译卡顿；保留 `dyncom` 解释器作为回退（可在 `config.yml` 配置 `cpu_backend: dyncom`）。
- **图形与音频**：GLES2 / EGL 渲染（Mesa），自研共享设备 SDL2 音频后端（支持多流混音与按流重采样）。
- **中文前端与管理功能**：基于 Switch `pl:u` 系统共享字体的中文界面；支持固件选择/安装/删除、SIS/SISX 单选或批量安装、按“最近游玩”排序。
- **游戏兼容性优化**：
  - 修复 N-Gage 安装游戏回滚与死锁三处根因（`SVC 0xB1` `disabled_capabilities`、窗口可见性回调锁序、调度器摘链与轮转判空）；
  - 按应用 UID 记忆的**左软键兼容模式**（自动 / 标准 / 兼容，《七夜》默认兼容）；
  - 独立记忆每个应用的旋转角度、画面比例、系统音量与帧率显示。

## 安装与运行

1. 将发布包中的 `switch/` 目录解压覆盖到 Switch SD 卡根目录：
   - `sdmc:/switch/nseka2l1/nseka2l1.nro`
   - `sdmc:/switch/nseka2l1/patch/`（**必须一并放置**，共 24 个补丁文件，否则 ROM 导出无法改写为跳板）
2. 将自行准备的 Symbian / N-Gage 固件放入 `sdmc:/switch/nseka2l1/firmware/`，将 `.sis` / `.sisx` 安装包放入 `sdmc:/switch/nseka2l1/packages/`。
3. **强烈建议以「应用程序模式」启动**（在主界面任意游戏图标上按住 `R` 进入 hbmenu，或使用自备转发器）：相册模式 CPU 锁频 1020MHz，性能差距约 1.75 倍，且 N-Gage 额外 64MB JIT 缓存仅在应用程序模式下启用。

## 操作键位

| 场景 | 按键 | 功能 |
|------|------|------|
| 主界面 | 方向键 / 左摇杆 | 选择应用 / 切换顶部工具栏 |
| 主界面 | `A` | 启动应用 / 确认 |
| 主界面 | `+` | 当前选中应用菜单（旋转角度 / 卸载等） |
| 主界面 | `-` | 系统设置（固件管理等） |
| 游戏内 | 长按 `+` | 打开快捷菜单（旋转 / 比例 / 音量 / 帧率 / 左软键模式 / 退出应用） |
| 游戏内 | 十字键 / 左摇杆 | 方向键（2 / 4 / 6 / 8） |
| 游戏内 | `A` / `B` | 确认（5） / 返回或右软键 |
| 游戏内 | `L` / `R` | 左软键 / 右软键 |
| 游戏内 | `X` / `Y` / `ZL` / `ZR` | 功能映射键 |

## 从源码构建（Switch）

本仓库已内置含 Switch 补丁（包括 `dynarmic` 的 oaknut W^X 双映射适配）的 `src/external/` 第三方源码，克隆后无需重新拉取依赖即可直接编译。

构建环境：WSL2 + Debian chroot（`/opt/dkp_root`）+ devkitPro（`devkitA64` / `libnx` / `switch-sdl2` / `switch-sdl2_ttf` / `switch-freetype` / `switch-ffmpeg` / `switch-mesa` / `switch-boost` 等）。

```bash
# Release 增量构建（-O3 -mtune=cortex-a57 -DNDEBUG -g1），产物位于 dist/switch/nseka2l1.nro
bash scripts/build-switch.sh

# 全量重编（冷缓存耗时较长）
bash scripts/build-switch.sh --clean

# 打包发布目录与 zip（含 patch/、使用说明与必要空目录）
python3 scripts/package-switch-release.py

# 左软键兼容模式宿主回归测试
bash scripts/test-switch-softkey.sh
```

## 文档导航

- [docs/Switch移植说明.md](docs/Switch移植说明.md)：完整移植技术细节、性能分析与踩坑记录
- [HANDOFF.md](HANDOFF.md)：构建环境迁移、改动总览、验证项与待办
- [NGAGE_INSTALL_FREEZE_ANALYSIS.md](NGAGE_INSTALL_FREEZE_ANALYSIS.md)：N-Gage 安装游戏卡死三根因排查报告

## 开源协议与免责声明

- 本项目遵循上游 EKA2L1 的 **GNU General Public License v3.0**（详见 [LICENSE](LICENSE)）。
- **免责声明**：本仓库不包含任何 Symbian/N-Gage 固件、ROM、商业游戏安装包、Nintendo 密钥或 NSP 转发器二进制文件。用户需自行合法获取固件与游戏资源。

---

## SDL2 Frontend — ARM64/ROCKNIX Porting Notes

This fork adds an SDL2-based frontend targeting **ARM64 Linux handheld devices** (e.g. ROCKNIX), with keyboard-only input and no Qt dependency. Below is a summary of the porting work built on top of the base SDL2 CLI frontend.

### Commits

| # | Commit | Description |
|---|--------|-------------|
| 1 | `aab8df20a` — **OpenGL ES backend for aarch64 Linux** | Switch from desktop OpenGL + GLX/X11 to OpenGL ES + EGL/Wayland on ARM64. Conditionally link `GLESv2` instead of `libGL`. |
| 2 | `03d68b925` — **Fix display on ARM64 Wayland** | Create `gl_context_sdl2` wrapper using SDL's own GL context, avoiding EGL conflicts. Add missing screen redraw callback and gamepad crash guard. |
| 3 | `883f79b28` — **App launcher UI** | Interactive app launcher rendered with SDL_ttf. Arrow-key navigation, Enter to launch. Auto-return to launcher when an app exits. Default keyboard bindings for Symbian keys. ROCKNIX cross-compilation toolchain. |
| 4 | `ccc026842` — **Grid layout + app icon thumbnails** | Upgrade launcher to grid/tile layout. Load real icons from MIF (SVGB/NVG→SVG via lunasvg), MBM, or `get_icon()` bitmap. Colored placeholder icons as fallback. |
| 5 | `862b6c332` — **`--install` exits after completion** | SIS package installation via CLI now exits cleanly instead of continuing into the emulator. |
| 6 | `9915e804a` — **Persistent graphics driver across app launches** | Keep the SDL window and graphics driver alive between app transitions (hide/show), preserving GPU texture handles and fixing black-screen on re-entry. |

### Key Bindings

| Key | Symbian Function |
|-----|-----------------|
| Arrow Keys | D-pad (Up/Down/Left/Right) |
| Enter | OK / Select |
| F1 / F2 | Left / Right Softkey |
| F3 / F4 | Green (Call) / Red (End) |
| Backspace | Backspace |
| 0–9 | Number keys |
| Escape | End key |

### Build (cross-compile for aarch64 ROCKNIX)

```bash
cmake -B build-aarch64 \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-aarch64-rocknix.cmake \
  -DENABLE_UNEXPECTED_EXCEPTION_HANDLER=OFF \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build-aarch64 --target eka2l1_sdl2 -j$(nproc)
```

### Usage

```bash
# Install device firmware
./eka2l1_sdl2 --installdevice firmware.rpkg rom.rom

# Install a SIS game (exits after install)
./eka2l1_sdl2 --install Game.sis

# Launch (shows app launcher, select with arrow keys + Enter)
CUBEB_BACKEND=alsa ./eka2l1_sdl2
```

---

## SDL2 前端 — ARM64/ROCKNIX 移植说明

本分支为 **ARM64 Linux 掌机设备**（如 ROCKNIX）添加了基于 SDL2 的前端，仅需键盘输入，无 Qt 依赖。以下是在基础 SDL2 CLI 前端之上所做的移植工作总结。

### 提交记录

| # | Commit | 说明 |
|---|--------|------|
| 1 | `aab8df20a` — **aarch64 OpenGL ES 图形后端** | 在 ARM64 上从桌面 OpenGL + GLX/X11 切换到 OpenGL ES + EGL/Wayland，条件链接 `GLESv2`。 |
| 2 | `03d68b925` — **修复 ARM64 Wayland 显示** | 创建 `gl_context_sdl2` 封装使用 SDL 自身 GL 上下文，避免 EGL 冲突。补充缺失的屏幕重绘回调，修复手柄崩溃。 |
| 3 | `883f79b28` — **应用启动器 UI** | 使用 SDL_ttf 渲染的交互式应用启动器。方向键导航，Enter 启动。游戏退出后自动返回启动器。默认 Symbian 键盘映射。ROCKNIX 交叉编译工具链。 |
| 4 | `ccc026842` — **网格布局 + 应用图标缩略图** | 启动器升级为网格平铺布局。从 MIF（SVGB/NVG→SVG，通过 lunasvg 渲染）、MBM 或 `get_icon()` 加载真实图标。无图标时生成彩色占位图标。 |
| 5 | `862b6c332` — **`--install` 安装后退出** | CLI 安装 SIS 包后干净退出，不再继续启动模拟器。 |
| 6 | `9915e804a` — **跨应用启动保持 Graphics Driver** | 在应用切换间保持 SDL 窗口和图形驱动存活（隐藏/显示），保留 GPU 纹理句柄，修复再次进入游戏时黑屏问题。 |

### 按键映射

| 按键 | Symbian 功能 |
|------|-------------|
| 方向键 | 上/下/左/右 |
| Enter | 确认/选择 |
| F1 / F2 | 左/右软键 |
| F3 / F4 | 绿色拨号键/红色挂断键 |
| Backspace | 退格 |
| 0–9 | 数字键 |
| Escape | 挂断键 |

### 编译（aarch64 ROCKNIX 交叉编译）

```bash
cmake -B build-aarch64 \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-aarch64-rocknix.cmake \
  -DENABLE_UNEXPECTED_EXCEPTION_HANDLER=OFF \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build-aarch64 --target eka2l1_sdl2 -j$(nproc)
```

### 使用方法

```bash
# 安装设备固件
./eka2l1_sdl2 --installdevice firmware.rpkg rom.rom

# 安装 SIS 游戏（安装后自动退出）
./eka2l1_sdl2 --install Game.sis

# 启动（显示应用启动器，方向键选择 + Enter 进入）
CUBEB_BACKEND=alsa ./eka2l1_sdl2
```

---

<div class="header">
  <p align="center">
     <img src="https://i.imgur.com/FasrbKV.png" width="256">
     <!-- Margin not working for some reasons! Tried to fix it by searching but not working! Feel free to submit a patch! -->
     &nbsp;
     <!-- Old link: https://femto.pw/rasu.gif -->
     <img src="https://raw.githubusercontent.com/EKA2L1/eka2l1.github.io/main/assets/main/logo.gif">
  </p>

  <p align="center">
    <a href="https://github.com/EKA2L1/EKA2L1/actions?query=branch%3Amaster"><img src="https://github.com/eka2l1/eka2l1/workflows/C/C++%20CI/badge.svg"></a>
    <a href="https://crowdin.com/project/eka2l1"><img src="https://badges.crowdin.net/eka2l1/localized.svg"></a>
  </p>

  <h3 align="center">Symbian OS/N-Gage emulator, written in C++ 17.</h3>
</div>

---

The emulator *emulates* Symbian OS/N-Gage's kernel, and *reimplement* most of its critical app servers and libraries. 

### Download Builds/Artifacts:

- Builds/Artifacts for Windows, OSX, Linux and Android are provided through Github Actions. Click on the [***Releases***](https://github.com/EKA2L1/EKA2L1/releases/tag/continous) section to get the newest stable build.

    - **Note:** There's no official maintainer for OSX and Linux versions of the emulator. Please report to the developers through issues if versions for these OSes are not working.

### Compatibility:
- At the moment the emulator supports:
    - Almost all official N-Gage/N-Gage 2.0 official libraries
    - Most of Symbian's game libraries from S60v1 to Symbian Belle
    - A limited subsets of Symbian applications.

- Compatibility for the games and software that can (and can't) run on the emulator can be verified [**here**](https://github.com/EKA2L1/Compatibility-List)

### Links

For more information, discussion and support, please visit these links:

- [**Homepage**](https://12l1.com/)
- [**Emulator Wiki**](https://eka2l1.miraheze.org/wiki/Main_Page)
- [**Discord server**](https://discord.gg/5Bm5SJ9)

### Screenshots

Calculator (5530)                                               |  High Seize                                                   |          Dirk Dagger
:--------------------------------------------------------------:|:-------------------------------------------------------------:|:-----------------------------------------------:
![calculator](screenshots/0.0.8/screenshot_008_calculator.jpg)  | ![highseize](screenshots/0.0.8/screenshot_008_highseize.jpg)  | ![dirkdagger1](screenshots/0.0.8/screenshot_008_dirkdagger1.jpg)

The Big Roll in Paradise                                 | Mega Monster       
:-------------------------------------------------------:|:-----------------------------------------------------------------:
![BigRoll](screenshots/0.0.8/screenshot_008_bigroll.jpg) | ![MegaMonster](screenshots/0.0.8/screenshot_008_megamonster.jpg)

### Donations

From 2022, developing the emulator has shifted to become a part-time hobby and sometimes not actively maintained in months, since the compatibility for most popular games and Symbian operating systems have been satisfied.

Still, if you feel like our work has benefited you much and you want to support or give us some cheers, feel free to donate to two developers that maintain the PC/Android version by visiting the **Sponsor this project** section of the Github page.

Visit this [link](https://12l1.com/quickstart/donation/) for more information.

  -------------
 *GIFs are provided by [**Stranno**](https://www.youtube.com/user/9esferas1)!*
 
 *Logo is designed and drawn by dmolina007 and Frenesi!*
