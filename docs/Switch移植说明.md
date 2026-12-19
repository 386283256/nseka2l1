# nseka2l1 — 塞班（Symbian / EKA2）模拟器的 Nintendo Switch 移植

本项目基于 [EKA2L1](https://github.com/EKA2L1/EKA2L1) 的 SDL2 前端分支，移植到 Nintendo Switch
（devkitA64 + libnx），目标产物是一个单文件 `nseka2l1.nro`。

---

## 1. 当前状态

> 最后同步：2026-12-19

| 项目 | 状态 |
|------|------|
| 工具链（devkitA64 / libnx / CMake） | ✅ 已验证（Release 默认 `-O3 -mtune=cortex-a57 -DNDEBUG -g1`） |
| CMake 平台接入（`cmake/toolchain-switch.cmake`） | ✅ 通过 |
| 平台适配层（内存 / 音频 / 图形 / 输入） | ✅ 已实机跑通 |
| 第三方依赖 | ✅ 18 个依赖已通过国内镜像拉取并锁定版本 |
| **CPU 后端** | ✅ **dynarmic ARM64 JIT**（128MB 代码缓存 + 内联页表 + 按页复用翻译 + N-Gage 64MB 双 JIT 缓存，兜底 dyncom） |
| **完整构建产出 `.nro`** | ✅ **`dist/switch/nseka2l1.nro`（45,517,694 字节，MD5 `DA796C257AED35C1FDCAE195CB5FA2B1`，2026-12-19）** |
| **NSP 转发器** | ✅ **`dist/switch/nseka2l1-forwarder.nsp`（411,352 字节，MD5 `1DDBDE664F813E3589AA0AD53F37DEBB`，TitleID `083FF2B7EF192000`）** |
| **发布打包** | ✅ **`dist/switch/nseka2l1-switch-release.zip`（17,107,003 字节，MD5 `2EB21F766793DEF6BBE98D0B1361442B`，含 NSP 转发器、24 个 `patch/` 文件与 `使用说明.txt`）** |
| 实机运行验证 | ✅ 主界面/固件与 SIS 安装/音频/图形/N-Gage 安装修复已通；最新 `2026-12-19` 构建与 NSP 转发器待上机验证 |

### 已通过的构建验证

```
cmake -B build-switch -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-switch.cmake \
      -DCMAKE_BUILD_TYPE=Release ...
cmake --build build-switch --target eka2l1_sdl2_nro
→ build-switch/bin/nseka2l1.nro     (41,322,241 字节)
```

产物头部校验：`HOMEBREW` + `NRO0` magic 正确，romfs（scripts / resources / compat）已内嵌。

体积构成（Release + `--gc-sections`）：`.text` 21.9 MB、`.rodata` 约 19 MB、`.bss` 21.9 MB（不占 nro）。
最大的一块是 capstone 反汇编表——必须关掉 `CAPSTONE_ARCHITECTURE_DEFAULT`，否则会多出 20+ MB。

> 说明：本仓库是**源码快照**，`src/external/*` 下的子模块目录大部分是空的。构建前必须先拉依赖
> （`bash scripts/fetch-deps.sh`）。例外是 `src/external/dynarmic/`——它已随仓库提供完整源码
> （含 oaknut / mcl / robin-map / fmt），无需再拉。
> dynarmic 需要的 boost 头文件（`boost/icl`、`boost/variant`，均为 header-only）来自
> devkitPro portlibs，需预先装到 `${DEVKITPRO}/portlibs/switch/include/boost`。

### Switch 上被裁剪的功能

| 功能 | 处理方式 | 原因 |
|------|----------|------|
| Dynarmic CPU 后端 | **已启用（ARM64 后端）** | 见第 2 节 |
| R12L1 CPU 后端 | 排除 | 生成的是 A32 代码，AArch64 用户态无法执行 |
| cubeb 音频 | 换成自写 SDL2 音频后端 | cubeb 无 Switch 后端 |
| miniBAE / TinySoundFont（MIDI） | 可选降级 | 源码无法获取，缺省无 MIDI 合成 |
| libfat（FAT/UDA 固件安装） | 可选降级 | 源码无法获取，RPKG 固件安装不受影响 |
| **蓝牙联网 / Symbian socket 协议栈** | 编译期排除 + 空实现 | 依赖 libuv，而 newlib 无 `sys/un.h`、无 epoll/kqueue |
| Vulkan / Qt / 脚本 / 工具 / 测试 | 关闭 | 对 Switch 无意义或无依赖 |

---

## 2. CPU 后端：Dynarmic（ARM64 后端）

EKA2L1 有三个 CPU 后端：

| 后端 | 原理 | Switch 可用性 |
|------|------|----------------|
| **Dynarmic** | 把 ARM 指令翻译成**宿主原生**机器码 | ✅ **已启用**（走 ARM64 后端，用 oaknut 生成 AArch64） |
| **R12L1** | ARM → ARM(A32) 重编译器，直接生成 ARMv7 指令 | ❌ Switch 是 AArch64 用户态，**无法执行 A32 代码** |
| **Dyncom** | 纯 C++ 解释器（源自 SkyEye / Citra） | ✅ 作为兜底保留 |

Dynarmic 的 x64 后端确实依赖 Xbyak、只能在 x86-64 上工作，但**它还有一个 arm64 后端**
（`src/dynarmic/backend/arm64/`），用 oaknut 生成 AArch64 代码 —— 而 Switch 的 CPU 正是
Cortex-A57（ARMv8-A）。所以这不是"移植 Dynarmic"，而是**让 Dynarmic 的 arm64 后端
能在 Horizon 上申请到可执行内存**。

### 2.1 三个必须解决的问题

**(1) Horizon 强制 W^X，没有 RWX 内存**

桌面平台 oaknut 用 `mmap(PROT_READ|PROT_WRITE|PROT_EXEC)` 一把梭；Horizon 上这是非法的
（`svcSetProcessMemoryPermission` 明确拒绝 `W+X` 组合，返回 0xD801）。libnx 的 `Jit`
提供两种模式，**都是 RW 与 RX 两个不同地址**：

| 模式 | 机制 | 别名关系 |
|------|------|----------|
| `JitType_CodeMemory` | `svcCreateCodeMemory` + `svcControlCodeMemory`（MapOwner=RW / MapSlave=RX） | 两个别名**同时有效** |
| `JitType_SetProcessMemoryPermission` | `svcMapProcessCodeMemory` + `svcSetProcessMemoryPermission` | 交替映射，执行态下 RW 别名**未映射** |

好在 oaknut 早就为此设计好了：`PointerCodeGeneratorPolicy(wmem, xmem)` 把"写入地址"
和"执行地址"分开，`xptr()` 返回 `xmem + (m_ptr - wmem)`。所以只要：

* `CodeBlock::ptr()` 返回 **RX 别名**（所有 `CodePtr`、块链接、prelude 里的绝对地址都用它，地址天然稳定）；
* 新增 `CodeBlock::wptr()` 返回 **RW 别名**（只在真正写指令时用）；
* 把 `CodeGenerator{mem.ptr(), mem.ptr()}` 改成 `{mem.wptr(), mem.ptr()}`（共 4 处）。

**dynarmic 自己的源码一行都不用改地址换算** —— 因为整个 JIT 缓存只有一个 `oaknut::CodeBlock`，
RX 与 RW 的偏移全局恒定，相对分支全部自然正确。

**(2) 写代码前后的保护切换**

`DYNARMIC_ENABLE_NO_EXECUTE_SUPPORT=ON` 让 dynarmic 在 `Emit()` / `InvalidateBasicBlocks()`
前后调用 `mem.unprotect()` / `mem.protect()`。我们的实现：

* `JitType_CodeMemory`：两个别名常驻，`protect()`/`unprotect()` **什么都不做**。
  缓存一致性由 `invalidate(mem, size)` 按范围处理（`armDCacheFlush(rw)` + `armICacheInvalidate(rx)`）。
  这一点很关键 —— `jitTransitionToExecutable()` 会刷**整个**代码缓存（32MB），每发射一个基本块都做一次就没法用了。
* `JitType_SetProcessMemoryPermission`：`unprotect()` 走 `jitTransitionToWritable()`、
  `protect()` 走 `jitTransitionToExecutable()`（内部 unmap/map 整块，天然保证一致性）。

**(3) libnx 头文件没有 `extern "C"`**

`switch/kernel/jit.h` 等头文件里没有 `extern "C"`，从 C++ 里直接 `#include` 会得到 C++ 修饰名，
链接时找不到 `libnx.a` 里的 `jitCreate`。所以 oaknut 里包了一层：

```cpp
extern "C" {
#  include <switch/result.h>
#  include <switch/arm/cache.h>
#  include <switch/kernel/jit.h>
}
#undef BIT      // libnx 的 BIT(n) 宏会和 oaknut 的 BIT 指令助记符（三参数）撞车
#undef BITL
```

### 2.2 访存：不用 fastmem，全走 callbacks

Dynarmic 提供 `page_table`（4KB 页直接映射）和 `fastmem_pointer`（4GB 平坦映射）两种加速，
本移植**都没用**，所有访存经 `A32::UserCallbacks::MemoryRead*/MemoryWrite*` 回到 EKA2L1 自己的
内存系统（它自己做地址翻译与权限检查）。

原因是：EKA2L1 的模拟器主体**从来不调用** `set_tlb_page()`（只有 12l1r 的单元测试用），
所以旧的 `Dynarmic::TLB` 本来就是空转的，dyncom 后端同样全走 callbacks。保持这个模型
既能保证语义完全一致（异常、写保护、地址别名全部照旧），又不用在 Horizon 上搞 4GB 虚拟映射。

代价是每次访存多一次函数调用；收益是指令译码/调度完全原生。实测见 7.6。

### 2.3 兜底：JIT 拿不到内存时回落解释器

`jitCreate()` 需要 hbloader 把相关 syscall 标记为可用（`envIsSyscallHinted`）。
若环境不满足（例如以 NSP 方式安装运行），`CodeBlock` 构造函数抛 `std::bad_alloc`，
`arm_factory.cpp` 捕获后回落到 `dyncom_core`，并在日志里留一行：

```
dynarmic unavailable on this environment (...), falling back to dyncom interpreter
```

启动成功时会打：

```
dynarmic ARM64 JIT ready: code cache 32 MB, libnx JIT mode = CodeMemory
```

`libnx JIT mode` 是判断性能档位的关键：`CodeMemory` 是快路径，
`SetProcessMemoryPermission` 每次发射基本块都要重映射（能用但慢）。

### 2.4 代码位置

| 改动 | 文件 |
|------|------|
| dynarmic 源码（arm64 后端） | `src/external/dynarmic/`（yuzu-mirror/dynarmic @ 2024-03-05） |
| oaknut Switch JIT 后端 | `src/external/dynarmic/externals/oaknut/include/oaknut/code_block.hpp` |
| `CodeGenerator{wptr, xptr}` | `.../backend/arm64/address_space.cpp`（3 处）、`.../common/spin_lock_arm64.cpp`（1 处） |
| 跳过 install/export | `src/external/dynarmic/CMakeLists.txt`（作为子项目引入时） |
| 新版 API 适配 | `src/emu/cpu/src/arm_dynarmic.cpp`、`include/cpu/arm_dynarmic.h` |
| 后端选择与兜底 | `src/emu/cpu/src/arm_factory.cpp` |

---

## 3. 依赖策略

Switch 上**不使用**以下依赖（构建脚本已自动跳过）：

| 依赖 | 替代方案 |
|------|----------|
| dynarmic 的 x64 后端（Xbyak / Zydis） | 只用 arm64 后端（oaknut） |
| cubeb | 新增 SDL2 音频后端 `drivers/src/audio/backend/sdl/` |
| ffmpeg | 使用 devkitPro portlibs 里预编译的 `libav*.a` |
| freetype / SDL2 | 使用 portlibs 里的 switch 版 |
| luajit / Python 脚本 | 关闭（`EKA2L1_ENABLE_SCRIPTING_ABILITY=OFF`） |
| libuv / uvw / miniupnp | 关闭（不做联机） |
| gdbstub | 不链接（调试桩，Switch 上用不到） |
| Qt 前端 | 关闭（只用 SDL2 前端） |

需要从源码编译的依赖（`scripts/fetch-deps.sh` 负责拉取）：
`fmt`、`spdlog`、`glm`、`yaml-cpp`、`pugixml`、`xxHash`、`capstone`、`stb`、`miniz`、
`mbedtls`、`re2`、`sqlite3`、`libtess2`、`thread-pool`、`lunasvg`、`microprofile`、
`SDL_GameControllerDB`、`upscale-shaders`。

**可选依赖**（缺失时自动降级，不阻塞构建）：

* `miniBAE` / `TinySoundFont`：MIDI 合成。缺失时 `NSEKA2L1_NO_MIDI_SYNTH` 生效，
  游戏可以运行但**没有 MIDI 背景音乐**（SMAF/MMF 铃声类资源会静音）。
* `libfat`：从 FAT 镜像安装固件时用到；`RectangleBinPack`：纹理图集打包。
  这两个缺失会导致 configure 阶段报错，需优先补齐。

---

## 4. 目录与数据布局

Switch 上所有可写数据放在 SD 卡：

```
sdmc:/switch/
├── nseka2l1.nro                # 程序本体（单文件，含 romfs 资源）
└── nseka2l1/                   # 运行时自动创建的数据根目录
    ├── config/                 # 配置（config.yml 等）
    ├── cache/                  # 临时解包
    ├── drives/                 # 模拟的 Symbian 盘符（C: D: E: Z:）
    ├── packages/               # 安装的 SIS/SISX
    └── resources/              # 可选：外置音色库（defaultbank.sf2 等）
```

只读资源（`scripts/`、`compat/`、`resources/` 的着色器与音色库）通过 **romfs** 打进 `.nro`，
由 `romfsInit()` 挂载为 `romfs:/`，玩家不需要手动拷贝。

> 注意：`romfs:/` 是只读的。程序启动时会把工作目录切到 `sdmc:/switch/nseka2l1`，
> EKA2L1 内部大量使用相对路径，这样能保证配置/缓存写到 SD 卡而不是只读分区。

---

## 5. 手柄键位

Switch 上完全用 Joy-Con / Pro 手柄操作，映射在
`src/emu/sdl2/src/emu_window_sdl2.cpp` 中统一转换成 SDL 键盘码，
因此启动器与模拟器**共用同一套按键逻辑**。

### 5.0 为什么按键要按「物理位置」映射（踩过）

SDL 用的是 **Xbox 命名**：`SDL_CONTROLLER_BUTTON_A` 是**下**面的键、
`B` 是**右**面的键。而 Switch 是**任天堂布局**：物理 A 在右、物理 B 在下。
所以物理 A 报上来是 SDL 的 `B`，物理 B 报上来是 SDL 的 `A`。

一开始直接按 SDL 名字映射，实机表现就是**确认/返回反了**：

| 玩家按的 | SDL 报的 | 早期映射结果 |
|---|---|---|
| 物理 B（下） | `SDL_CONTROLLER_BUTTON_A` | Enter → **启动了应用** |
| 物理 A（右） | `SDL_CONTROLLER_BUTTON_B` | Esc → **退回主界面** |
| 物理 Y（左） | `SDL_CONTROLLER_BUTTON_X` | F1 / Tab → 切换列表 |

现在 `#if defined(__SWITCH__)` 分支里按**物理位置**重新映射，
桌面端仍保留 Xbox 命名那套。

| Switch 按键（物理） | SDL 按钮常量 | SDL 键码 | 塞班功能 |
|-------------|--------------|----------|----------|
| A（右） | `SDL_CONTROLLER_BUTTON_B` | Enter | OK / 确认 / 启动应用 |
| B（下） | `SDL_CONTROLLER_BUTTON_A` | Esc | 结束 / 返回 |
| X（上） | `SDL_CONTROLLER_BUTTON_Y` | F1 | 左软键 |
| Y（左） | `SDL_CONTROLLER_BUTTON_X` | F2 | 右软键 |
| L | `LEFTSHOULDER` | F3 | 绿键（拨号） |
| R | `RIGHTSHOULDER` | F4 | 红键（挂断） |
| ＋ (Start) | `START` | F5 | 快捷菜单（OSD：旋转、数字键盘当方向键等） |
| － (Select) | `BACK` | Backspace | 退格 |
| 十字键 / 左摇杆 | `DPAD_*` | 方向键 | 方向键（旋转后自动重映射） |

启动器：方向键选择、**A 启动**、**B 退出**、**X 或 Y 切换「只看自己装的 / 连系统应用」**。

### 5.1 键位说明现在直接画在界面上

不用再翻文档：

* **启动器底部**常驻三行键位表（`启动器 ...` / `游戏内 ...` / 续行），见
  `main.cpp` 的 `switch_menu_render()` 末尾。文案是中文，走 CJK 回退绘制。
* **模拟器内按 ＋（START）** 弹出的 OSD 菜单里，除了「旋转角度 / 2468 当方向键」，
  下方固定显示三行手柄说明（同样中文）。

> OSD 菜单曾经在 Switch 上完全打不开，原因有两层：
> 1. 字体：原来用 `load_launcher_font()` 找 `/usr/share/fonts`，Switch 上没有这个目录
>    → 返回 `nullptr` → 直接 return。现在按平台选字体（Switch 走 `pl:u`）。
> 2. **调用点**：主循环里 `show_osd_requested` 的处理被写在
>    `#if !defined(__SWITCH__)` 里，Switch 上按 ＋ 只会把标志置位、没人消费。
>    OSD 早已改成「画进像素缓冲、由图形线程合成」，不依赖 SDL_Renderer，
>    第十四轮把这个判断去掉，Switch 上也能呼出了。
>
> 另外 OSD 的事件循环原来只认 `SDL_KEYDOWN`（Switch 没有键盘 → 弹出后按键全无反应、
> 也退不出去）。现在同时接受 `SDL_CONTROLLERBUTTONDOWN`，用
> `switch_menu_key_from_button()` 按物理位置翻成菜单键码，
> 并在进入前 `ensure_controller()`。

#### ＋ 键不能映射成 ESCAPE（「按 ＋ 闪退」的根因）

`switch_menu_key_from_button()` 的 Switch 分支原来把**物理 B 和 ＋ 一起**映射成
`SDLK_ESCAPE`。在模拟器里按 ＋ 是「打开 OSD」没错（`on_key_press` 里 `SDLK_F5`
那条路），但**启动器**是用自己的事件循环直接调 `switch_menu_key_from_button()` 的，
所以 ＋ 在启动器里等于「退出」，按下去整个进程就没了 —— 玩家看到的就是「按 ＋ 闪退」。

现在 ＋ 单独映射成 `SDLK_F1`：

* **启动器**：`SDLK_F1` 打开 / 关闭键位说明浮层（`switch_draw_help_overlay()`），
  浮层是模态的，任意其它键先关掉它。
* **OSD 菜单**：`SDLK_F1` 加进了关闭分支，所以 ＋ 依旧能关掉 OSD。
* 桌面端映射不变（START 仍是 ESCAPE）。

### 5.2 固件管理与应用内菜单（第十六轮）

**不再自动装固件。** 以前 `device_manager->total() == 0` 时会把 `firmware/` 里第一对
`.rpkg` / `.rom` 闷头装上，装错了只能去删 SD 卡。现在改成：

1. 启动 → 没有设备 → 先弹**「选择固件」**列表，列出 `firmware/` 里的候选
   （`.rpkg` 与同名 `.rom` 配对，配不上就配第一个 `.rom`），A 安装、B 退出。
2. 必须在 `os_thread` 起来之前完成 —— `stage_two()` 要靠已装好的设备引导系统。

**系统菜单（启动器按 －）**：

| 项 | 行为 |
|---|---|
| 安装固件 | 同上选择列表；装完提示「重启后生效」 |
| 删除固件 | 列出已安装设备 → 二次确认 → 删注册表 + `roms/<code>/` + `drives/z/` |
| 键位说明 | 完整键位表 |
| 关闭 | 返回 |

删除要注意：`common::remove()` 底层是 `::remove()` / `RemoveDirectoryW`，**只能删空目录**，
而 `drives/z/` 有几千个文件，所以自己写了 `switch_remove_tree()` 递归删
（用 `dir_iterator` + `detail = true` 判断子目录）。

三处界面（选择固件 / 删除固件 / 系统菜单）共用 `switch_show_list()`：
标题栏 + 条目列表 + 底部提示，上下选、A 确认、B 取消。

**应用内快捷菜单（模拟器运行时按 ＋ 或 －）**：

| 项 | 行为 |
|---|---|
| 旋转角度 | 左右改，写入 `host_rotation` |
| 2468 当方向键 | 左右开关 |
| 继续游戏 | 关闭菜单 |
| 退出应用 | 结束当前应用进程，回到启动器 |

「退出应用」按 `state.running_app_path`（启动时从 registry 记下的 exe 路径）在
`kernel_system::get_process_list()` 里找同一个进程再 `kill(terminate, "KERN-EXEC", 3)`；
路径比不中就退一步只比文件名。**不能盲杀「非 Z: 盘的进程」**，那会把装在 C:/E: 上的
系统服务一起带走。找不到进程时只打 WARN 并照样退回启动器。

> `＋`（START）映射成 `SDLK_F5`、`－`（BACK）映射成 `SDLK_BACKSPACE`，
> 两者在 `on_key_press` 里都置 `show_osd_requested`；`on_key_release` 对这两个键直接
> return，免得 guest 收到「只有抬起没有按下」的按键事件。

---

## 6. 构建

### 6.1 环境

WSL（Ubuntu 22.04）内已装好 devkitPro，本机布局：

```
/opt/dkp_root/                      # chroot 根
└── opt/devkitpro/
    ├── devkitA64/bin/aarch64-none-elf-g++   # GCC 15.2.0
    ├── libnx/                                # 含 switch.specs / 默认图标
    ├── portlibs/switch/                      # SDL2、SDL2_ttf、EGL、GLESv2、ffmpeg…
    └── cmake/Switch.cmake                    # 官方平台脚本
```

若 `DKP_ROOT` 不同，构建时用环境变量覆盖即可：

```bash
export DKP_ROOT=/your/devkitpro/root
```

### 6.2 步骤

```bash
# 0) 进入 WSL，切到工程目录
cd /mnt/f/switch相关项目/switch移植项目/塞班模拟器

# 1) 拉依赖（GitHub 不可达时自动走 gitee / gitcode 镜像）
bash scripts/fetch-deps.sh

# 2) 构建
bash scripts/build-switch.sh

# 产物：dist/switch/nseka2l1.nro
```

首次构建建议加 `--clean`。构建脚本会把源码同步到 `$DKP_ROOT/work/nseka2l1`
（chroot 内看不到 `/mnt/f`），编译完成后把 `.nro` 拷回 `dist/switch/`。

### 6.3 单步构建（排查问题时）

```bash
# 在 chroot 内手动执行
chroot /opt/dkp_root /bin/bash
export DEVKITPRO=/opt/devkitpro
export PATH=$DEVKITPRO/devkitA64/bin:$DEVKITPRO/tools/bin:$PATH
cd /work/nseka2l1
cmake -B build-switch -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-switch.cmake
# 注意：.nro 由 nx_create_nro 生成的独立目标 eka2l1_sdl2_nro 打包，
#       只 build eka2l1_sdl2 只会得到 .elf
cmake --build build-switch --target eka2l1_sdl2_nro -j$(nproc)
```

迭代调试用 `scripts/build-debug.sh`：它用 `-k 0` 继续编译并汇总错误、失败目标与未定义符号。

---

## 7. 在 Switch 上使用

1. 把 `nseka2l1.nro` 拷到 SD 卡 `switch/` 目录；
2. 首次运行会创建 `sdmc:/switch/nseka2l1/`；
3. 把固件（一个 `.rpkg` + 一个 `.rom`）放进 `sdmc:/switch/nseka2l1/firmware/`，
   把游戏 `.sis` / `.sisx` 放进 `sdmc:/switch/nseka2l1/packages/`；
4. 启动后会自动装好设备、装好游戏包，然后进入**主界面**选游戏。

### 7.0 首次启动会自动铺资源（重要）

`.nro` 里打包了一份 romfs，内容是从仓库的 `src/emu/drivers/resources/gles/`、
`miscs/compat/`、`src/scripts/` 收进来的着色器、兼容性补丁、Lua 脚本。

**但模拟器内部读资源用的是相对路径**（`resources//sprite_norm.vert`、
`compat//panicBlackList.json`），相对的是工作目录 `sdmc:/switch/nseka2l1/`，
而 romfs 挂在 `romfs:/`，两者不互通。所以 `switch_platform_init()` 会在
`chdir()` 之后、图形线程启动之前，把 romfs 里的目录递归同步到数据目录：

```
romfs:/resources/  →  sdmc:/switch/nseka2l1/resources/
romfs:/compat/     →  sdmc:/switch/nseka2l1/compat/
romfs:/scripts/    →  sdmc:/switch/nseka2l1/scripts/
romfs:/panic.json  →  sdmc:/switch/nseka2l1/panic.json
```

规则是「目标已存在就不覆盖」，方便玩家自己替换着色器/补丁。

少了这些文件会怎样：`ogl_graphics_driver::do_init()` 加载着色器失败，
旧版本会在 `ro_std_file_stream` 上对空 `FILE*` 调 `ftello` 直接 Data Abort
（表现为一进主界面就闪退）。现在构造函数会安全返回，并且在同步结束后检查
`resources/sprite_norm.vert` 是否存在，缺失会往 stderr 打 WARNING。

### 7.1 主界面

因为 Switch 版 SDL2 的视频驱动没有实现 `CreateWindowFramebuffer`，
`SDL_RENDERER_SOFTWARE` 必然创建失败，所以所有 SDL_Renderer 界面都用不了。
主界面改成了「内存位图 + 全屏纹理」自绘：

- 用 `SDL_Surface` + `SDL_ttf` 在 CPU 上画整屏（1280×720 或 1920×1080）
- 通过 `graphics_command_builder::update_bitmap` 上传成一张纹理
- 再 `draw_bitmap` + `present` 提交给 graphics driver（与 OSD 菜单同一路径）

字体来自 libnx 的 `pl:u` 共享字体（`plGetSharedFontByType`），
桌面端那套 `/usr/share/fonts` 路径在 Switch 上不存在。
界面文字为中文，通过 `ChineseSimplified` 补充字体做分段回退（见 7.9）。

操作：

| 按键 | 作用 |
|---|---|
| ↑ / ↓ | 上下选择（自动滚动，右侧显示滚动条） |
| A | 启动选中的应用 |
| X | 切换「只看自己装的游戏 / 连固件自带应用一起看」 |
| B / Start | 退出程序 |

应用退出后会回到主界面，不需要重启 nro。

#### 主线程绝不能阻塞在 present 上（重要，踩过两次）

`graphics_driver::wait_for(status)` 会一直等到上一帧的 `present` 命令执行完
（`ogl_graphics_driver::display()` 里 `swap_buffers()` 之后才 `finish()`）。
而在 Switch 上，`SDL_GL_SwapWindow` → `eglSwapBuffers` 需要合成器回收上一个
buffer，回收动作发生在 **SDL 事件泵内部的 `appletMainLoop()`** 里。

于是形成死锁：

```
主线程  : SDL_PollEvent（抽事件 → appletMainLoop → 回收 buffer）
          ↓ 但它在 wait_for 里阻塞了，根本走不到 PollEvent
图形线程: eglSwapBuffers 等 buffer 回收 → 永远等不到 → 不调用 finish()
```

表现就是**画面停在第一帧、手柄一个键都没反应、日志停在 `MENU DIAG` 之后没有下文**。

所以凡是「UI 线程既抽事件又提交画面」的地方，一律用
`switch_present_fullscreen(..., allow_block = false)`：

- `*status == -100`（上一帧还没完成）→ **直接跳过这一帧**，绝不 `wait_for`；
- 连续跳过约 240 帧（≈4 秒）就打一条
  `present has not completed for 4s, resetting` 并强制把 status 复位；
- 等待画面（`switch_wait_screen::pump()`）额外每帧调一次 `SDL_PumpEvents()`，
  保证 `appletMainLoop()` 会被跑到。

模拟器自己的画面（`draw_screen_impl`，跑在 Symbian 窗口服务器线程上）仍然用
阻塞版 `wait_for`，那是它的 vsync 节流来源，主线程会一直帮忙抽事件，不会死锁。

#### 手柄事件从哪来

`SDL_CONTROLLERBUTTONDOWN` **只会为已经 `SDL_GameControllerOpen()` 过的手柄产生**。
桌面端在 `poll_events()` 的 `SDL_CONTROLLERDEVICEADDED` 分支里补开，但主界面是自己
`SDL_PollEvent` 抽事件的、不走 `poll_events()`，而且 `init()` 那一刻 Switch 的
joystick 子系统还没把 8 个 pad 槽位枚举出来 —— 所以主界面必须自己调
`emu_window_sdl2::ensure_controller()`，并且在循环里处理
`SDL_CONTROLLERDEVICEADDED` / `SDL_JOYDEVICEADDED` 重新尝试。

`ensure_controller()` 会把所有 `SDL_IsGameController()` 为真的槽位都打开
（Switch 固定报 8 个槽位，只开第 0 个在掌机 / 双 Joy-Con 场景下可能开错），
事件里不区分 `which`，谁发都算。

#### 列表里显示哪些应用

`applist_server::get_registerations()` 返回的是**全部**登记项，一个固件有 150 条以上，
里面混着 DLL、插件、后台服务、只有 `_reg.rsc` 没有可执行体的空条目
（标题为空 → 界面上会显示成 `(0x0000XXXX)`）。

主界面分两层：

**基础校验**（`switch_is_valid_app_entry()`）——不合格的直接丢弃：

1. UID 为 0 → 空壳；
2. `caps.flags & built_as_dll` → 注册成 DLL，没有可执行体；
3. 标题为空 / 是未解析的资源键（`qtn_*`、`txt_*`）**且**没有可执行体 → 空壳。

**按来源分栏**（`switch_is_user_installed_app()`）：

- `land_drive != Z:` → 用户自己装的（`packages/` 里的 SIS 会注册到
  `c:\private\10003a3f\import\apps\`）；
- `land_drive == Z:` → 固件自带。

默认**只列用户自己装的**，所以放进去的 `.sis` 一定会出现在列表里；
按 **X** 才把固件自带的应用一起列出来（`Z:` 且 UID < `0x10300000` 的核心系统组件
仍然会被排除，那些不是能独立启动的应用，点了也是秒退）。
如果用户一个游戏都没装，列表会自动回落到「全部」，不至于看到空白页。

> 早期版本用 `caps.is_hidden` 判隐藏，结果固件里一堆正常应用（包括用户自己装的
> Live Sudoku）`is_hidden` 都是 1，全被筛掉了。现在只用盘符区分来源，
> 不再依赖这个字段。

一个 Nokia 6730c 固件 + 3 个自己装的 SIS：默认 3 条，按 X 后 48 条。

想直接启动不在列表里的应用（比如 Messaging、Camera），用 7.3 的 `autorun.txt`
写 UID 即可，`switch_auto_launch_app()` 走的是 `get_registration(uid)`，
不受这份列表影响。

启动失败（条目没有可执行体等）不会退出程序，会显示 1.5 秒
`Launch failed` 再回到主界面；应用启动后 90 秒内一帧都没画出来也会自动退回主界面
并写日志，避免变成永久黑屏。应用进程退出时会打一行
`App process exited: exit_type=... exit_reason=... frames_so_far=...`，
配合 `Launching UID 0x...: drive=... path=...` 可以判断是「进程没起来」
「起来就 panic」还是「正常退出」。

#### 按 A 之后为什么要等一会儿（以及怎么让它更快）

按 A 到画面出来之间的时间主要花在三件事上：

1. **Dyncom 解释器跑 avkon 启动流程**：`LiveSudoku.exe` 要连带加载
   `aknskins / avkon / apparc / cone / gdi / fbscli` 等十几个 DLL，
   还要起 `AknIconSrv / ecomserver / cdlserver / baksrvs` 几个服务进程。
   这是解释执行的固有成本，换不了。
2. **日志写 SD 卡**（这条影响最大）。这个构建没定义 `BUILD_FOR_USER`，
   `config.h` 的默认 `log_filter` 会落到 `*:trace`（全开）。Dyncom 的 VFP
   每条指令都在 `LOG_TRACE`，实测**一次启动能刷出 5 万行日志**，
   其中 `CPU.DynCom` 占 48519 行。原来 `flush_on(debug)` 还意味着每行都
   `fflush` 一次 —— 5 万次写盘系统调用。
3. 屏幕停在主界面最后一帧，看起来像「没反应」。

对应的三处改动：

- **Switch 默认日志预设**（`eka2l1::LOG_FILTER_SWITCH_PRESET`）：
  `*:warn Emulated.Stdout:off Frontend.Cmdline:info Driver.Graphics:info Package:info Service.Applist:info`
  → 5 万行降到几百行。想还原完整日志：`config.yml` 里把 `log_filter` 写成 `"*:trace"`。
- **`flush_on(warn)` + `flush_every(500ms)`**：不再逐行 `fflush`，
  崩溃时最多丢半秒日志。
- **Switch 上不再挂 stdout sink**：stdout 是调试控制台，没接 nxlink 时纯浪费系统调用。
- **「Starting xxx」提示画面**：启动成功后立刻顶一个等待画面，
  等 `emu_frames` 增长（应用画出第一帧）再让位，最多等 20 秒。

> 小技巧：如果某个游戏启动特别慢，先看 `EKA2L1.log` 的行数。
> 上万行说明日志还没降下来（`log_filter` 被改回 `*:trace` 了）。

### 7.2 OpenGL ES 兼容：一堆桌面 GL 入口在 Switch 上是空指针

Switch 上没有桌面 OpenGL，只有 GLES 3.0（`gl_context_sdl2` 用 `use_gles = true`）。
glad 加载不到的函数指针是 **NULL**，而 `glFoo(...)` 宏展开就是 `glad_glFoo(...)`，
直接调用等于 `blr x0`（x0 = 0）→ **Instruction Abort / Atmosphere 2168-0001，
PC = 0x0**。crash 报告里只能看到 `PC: 0000000000000000` 加一个 LR。

工程里原本只有 `EKA2L1_PLATFORM_ANDROID` / `EKA2L1_PLATFORM_UNIX + EKA2L1_ARCH_ARM64`
两个条件走 GLES 分支，Switch 一个都不满足，于是全走了桌面 GL 路径。
现在这几处都补了 `|| defined(__SWITCH__)`：

| 位置 | 桌面 GL（ES 里不存在） | Switch 分支 |
|---|---|---|
| `fb_ogl.cpp` framebuffer 构造 | `glClearDepth` | `glClearDepthf` |
| `fb_ogl.cpp` `set_draw_buffer` | `glDrawBuffer` | `glDrawBuffers` |
| `graphics_ogl.cpp` `clear` | `glClearDepth` | `glClearDepthf` |
| `texture_ogl.cpp` 1D 纹理 | `glTexImage1D` / `glTexSubImage1D` / `glCompressedTexImage1D` / `glCompressedTexSubImage1D` | 记 ERROR 并跳过（Symbian 位图都是 2D） |
| `graphics_ogl.cpp` `draw_indexed` | `glDrawElementsBaseVertex`（ES **3.2** 才有） | 指针为空时退回 `glDrawElements` |

`ogl_graphics_driver::do_init()` 末尾还会做一次**入口体检**，把上述
高风险函数里解析不到的列成一行：

```
W GL entry points NOT available on this context: glClearDepth;glDrawBuffer;...
```

下次再遇到 `PC = 0` 的崩溃，先看这行就知道缺哪个入口。

### 7.3 跳过主界面

`autorun.txt` 第一行写应用 UID（`0x...`）或长名称，启动时就会直接进该应用，
方便反复测试同一个游戏：

```
0x2002A4C1
```

文件留空或删除则恢复正常主界面。

### 7.4 性能：解释器为什么慢，以及改了什么

Switch 上只有 Dyncom 解释器可用（见第 2 节），本来就比桌面端的 dynarmic JIT 慢
一个数量级。但实机反馈的「慢」并不全是解释器固有的，有三处实现问题叠在上面。

#### (1) 翻译缓存被当成一次性缓存用（最大的一处）

`dyncom_core::load_context()` 里有一句从 Citra 继承来的 `clear_instruction_cache()`。
问题在于 `load_context()` 是**每次调度**都会调的：

```
system_impl::loop()
  └─ kernel::thread_scheduler::reschedule()
       └─ switch_context(crr, next)
            └─ run_core->load_context(...)   ← 只要挑到可运行线程就调，哪怕还是同一个
                 └─ clear_instruction_cache()
                      ├─ instruction_cache.clear()   // PC → 已翻译基本块 全丢
                      └─ trans_cache_buf_top = 0     // 128MB 翻译区从头再来
```

也就是说每个 10ms 时间片就把整张翻译表清空一次，解释器退化成「边翻译边执行」，
同一段代码被反复翻译。线程切换本身既不改变 PC 也不改变代码字节，根本不需要失效。

修法是把失效挪到真正该失效的地方 —— `switch_context()` 里**进程切换**那条分支
（原本就在那里调 `flush_tlb()`）：

| 事件 | 是否需要失效翻译缓存 | 现在由谁负责 |
|------|------------------|------------|
| 线程切换（同进程） | 否 | 不再失效 |
| 进程切换（换地址空间） | 是 | `scheduler.cpp` 里 `clear_instruction_cache()` |
| 代码被改写 / 代码块销毁 | 是 | `imb_range()` |
| 内核 reset / 固件重载 | 是 | `kernel_system::reset()` |

`dynarmic_core::load_context()` 本来就不清缓存，两边语义现在一致了。

#### (2) 每条分支指令都要走一次 `unordered_map`

`DISPATCH` 把 `Reg[15]` 翻成 `trans_cache_buf` 里的偏移，原来只有一张
`std::unordered_map<uint32_t, size_t>`：哈希（identity）+ 取模除法 + 桶指针 +
节点指针，A57 上大约 30~60 周期，而且节点访问基本必吃一次 cache miss。

现在在前面加了一层直接映射表 `ARMul_State::inst_lookup`（16384 项 × 8 字节 = 128KB）：

```
tag 命中  → 一次比较，直接用偏移
tag 未命中 → 回落到 unordered_map；命中就顺手填 L1，未命中才真翻译
```

`unordered_map` 仍是权威数据源，语义完全不变，只是把常见路径缩短到几次指令。

#### (3) Thumb 的 `ADD` 每条都读一次代码内存

`ADD_INST` 里为了区分 Thumb 的 `ADR`（`ADD Rd, PC, #imm8`）与普通 `ADD`，
无条件执行了：

```cpp
std::uint32_t inst = cpu->ReadCode(cpu->Reg[15] & 0xFFFFFFFC);
```

`ReadCode` 是 `std::function` 间接调用 + 页表/TLB 查找，比 `ADD` 本身贵两个数量级。
而这段结果只在 `Rn == 15` 时才被用到（`CHECK_READ_REG15` 对其它寄存器就是直接
取 `cpu->Reg[Rn]`）。Symbian 应用绝大多数是 Thumb 代码、`ADD` 又极常见，
这一处白白扔掉了相当一部分吞吐。现在加了 `inst_cream->Rn == 15` 的前置条件。

#### (4) 顺带修掉的隐患：翻译缓存溢出会写穿内存

`AllocBuffer()` 里的 `assert(trans_cache_buf_top <= TRANS_CACHE_SIZE)` 在 Release
（`-DNDEBUG`）下是空的。缓存一旦写满，`trans_cache_buf[128MB]` 会被直接写穿，
踩到紧跟其后的 `instruction_cache`。缓存不再每次调度清空之后，这条路径变得更容易
走到，所以在基本块边界加了 `trans_cache_need_flush()`，剩余不足 512KB 时整体回收。

#### (5) 跳转表每次进函数都在栈上重建

`InterpreterMainLoop()` 里的 `void *InstLabel[] = { &&VMLA_INST, ... }` 是个**局部数组**，
200 个指针 = 1.6KB，每进一次函数就要在栈上初始化一遍。改成 `static void *const`
（GCC 允许用 label 地址做静态初始化）。

#### (6) `num_instrs` 是引用参数，每条指令都要经指针读写

`InterpreterMainLoop(cpu, std::uint32_t &num_instrs)` 传进来的是
`dyncom_core::ticks_executed_`。而 `ARMul_State` 里又有 `core` 指针指回 `dyncom_core`，
编译器无法证明两者不别名，于是每执行一条指令的 `num_instrs++` 都是一次 load + 一次
store；主循环里到处是 `ReadMemory32` / `shtop_func` / `AddWithCarry` 这类外部调用，
每次调用前还得把它落回内存、调用后再读回来。

改成局部变量 `std::uint32_t num_instrs = 0;`，退出时写回引用参数。
`cpu->NumInstrsToExecute` **仍然每条指令都读** —— `dyncom_core::stop()` 是另一个线程
靠改它来打断解释器的，不能缓存。

#### (7) 同一个线程继续跑时不要再 load_context

`switch_context()` 里 `oldt == newt`（时间片没用完、还是同一个线程）时，前面刚
`save_context()` 过，紧接着又把同一份 `ctx` 写回 CPU，等于每次调度白搬
16 个通用寄存器 + 64 个 VFP 寄存器。已跳过。

#### (8) 相册（applet）模式只有 1020MHz

从相册启动时系统把 CPU 锁在 1020MHz，`appletSetCpuBoostMode` 基本无效。
以「应用程序」方式启动（在游戏图标上按住 R 再进 hbmenu，或装成 NSP）能到 1785MHz，
**整整 1.75 倍**。启动日志里会明确提示当前处于哪种模式。

#### 怎么验证有没有变快

日志里每 5 秒会打一行：

```
Perf: 41.28 MIPS, 1832 runs (avg 112680 instr/run), 1904 ctx, 61 frames in 5000 ms
```

帧率会被 vsync 锁在 60，看不出 CPU 侧快了多少；**MIPS 才是硬指标**。

`avg instr/run` 用来判断时间花在哪：如果这个数很小（几百），说明时间都耗在调度和
上下文切换上；如果是几十万，说明就是解释器本身的吞吐上限，再优化只能动解释器或换
后端。

### 7.5 11 MIPS 意味着什么（要不要上 JIT）

实测 Live Sudoku / 炸弹人都稳定在 **11.4 MIPS** 左右，也就是每条模拟指令约 90 个周期。
对照一下：

| | 数值 |
|---|---|
| Switch A57 @1020MHz（相册模式） | 11.4 MIPS |
| Switch A57 @1785MHz（应用程序模式） | 约 20 MIPS（理论） |
| 目标机 ARM11 @369MHz 的实际吞吐 | 约 250~350 MIPS |
| 需要达到的比例 | **约 4%** |

也就是说，即便把所有微优化都吃干净（乐观估计 2 倍），也只到 8% 左右。
**Dyncom 解释器这条路走不到「流畅」**，天花板就在这里。

真正能解决问题的是把 **dynarmic** 接回来。之前的判断「dynarmic 依赖 Xbyak，只能
x86-64」是不完整的 —— dynarmic 的 A32 前端有 **ARM64 后端**（用 oaknut 生成代码），
Skyline / yuzu 的 Android ARM64 版就是这么跑的。EKA2L1 自己的
`arm_dynarmic.cpp` 是后端无关的（只依赖 `Dynarmic::A32::Jit` 接口），
所以工作量主要在**依赖构建**和**可执行内存**两件事上：

1. `src/external/dynarmic` 目前是空的（子模块没初始化，仓库又没有 .git，
   commit SHA 已丢失）。可用镜像：`ghproxy.net` + `yuzu-mirror/dynarmic`
   （`merryhime/dynarmic` 本体在该代理上返回 404）。
2. 还需要 `oaknut`（`merryhime/oaknut`，同一代理可达）和 `mcl`（gitcode 可达）。
3. **可执行内存是最大风险**：Horizon 不允许 RWX。dynarmic 的代码缓存需要
   「写一段、执行一段」，得用 libnx 的 `jit.h`（`jitCreate` /
   `jitTransitionToRW` / `jitTransitionToRX`）做 W^X 切换。按块切换会有 syscall
   开销，需要批量化，否则收益会被吃掉。

在动这件事之前，先把上面 (1)~(7) 的实测数字拿到手。

### 7.6 dynarmic ARM64 后端：落地结果与怎么看日志

上一节的结论已经执行完毕，dynarmic 的 arm64 后端现在**编译并链接进 nro 了**
（实现细节见第 2 节）。当前状态：

| 项目 | 状态 |
|---|---|
| dynarmic 源码 | `src/external/dynarmic/`（yuzu-mirror，2024-03-05，38MB，无 .git） |
| 编译 | 154 个目标全过，`libdynarmic.a` 正常链接 |
| oaknut Switch JIT 后端 | 已实现（RW/RX 双别名 + W^X 切换） |
| 访存 | 全走 callbacks（不开 fastmem / page_table） |
| 兜底 | JIT 申请不到内存时自动回落 dyncom |
| 代码缓存 | 32MB（默认 128MB，Switch 上收紧） |
| **实机验证** | **已做，JIT 正常工作（见 7.7）** |

**运行时怎么确认走的是 JIT**：在 `sdmc:/switch/nseka2l1/EKA2L1.log` 里搜这两行

```
dynarmic ARM64 JIT ready: code cache 32 MB, libnx JIT mode = CodeMemory
```

或者（兜底时）

```
dynarmic unavailable on this environment (...), falling back to dyncom interpreter
```

然后看每 5 秒一行的性能统计：

```
Perf: 123.45 MIPS, 6789 runs (avg 45678 instr/run), 12 ctx, 300 frames in 5000 ms
```

`MIPS` 现在把 dyncom 与 dynarmic 两份计数器加在一起，所以切换后端时日志口径不变，
可以直接和 7.5 的 11.4 MIPS 对比。

**逃生门**：如果某个应用在 JIT 下出问题，把 `sdmc:/switch/nseka2l1/config.yml` 里的

```yaml
cpu_backend: dyncom
```

改掉即可切回解释器，不用重新编译（Switch 上这一项现在会真正生效；
填其它值或留空则一律按 dynarmic 处理）。

**已知的两个不确定性**（都需要实机确认）：

1. `jitCreate()` 依赖 hbloader 把 `0x4B/0x4C`（CodeMemory）或 `0x73/0x77/0x78`
   标记为可用。Atmosphere 的 hbmenu 环境通常没问题，但以 NSP 方式安装运行可能拿不到。
   拿不到时会自动回落解释器，不会崩。
2. `JitType_CodeMemory` 在 5.0.0+ 上要求内核补丁（`svcControlCodeMemory` 在
   owner == 当前进程时报 0xE401）。若只有 `SetProcessMemoryPermission` 可用，
   每次发射基本块都要 unmap/map 一次，性能会明显低于快路径 —— 但仍然是 JIT，
   比解释器快一个数量级。

---

### 7.7 实机反馈「还是很卡」的真实原因：不是 CPU，是日志写盘

dynarmic 上机后日志里出现了两种截然不同的性能数字：

```
Perf: 10.27 MIPS, 38 runs (avg 1441520 instr/run), 0 ctx, 0 frames in 5336 ms   <- 应用启动，真在跑
Perf:  0.14 MIPS, 62 runs (avg   69543 instr/run), 0 ctx, 30 frames in 30166 ms  <- 「卡」的段落
Perf:  0.01 MIPS, 30 runs (avg    2536 instr/run), 0 ctx,  0 frames in  6230 ms
```

低 MIPS 的段落里 `avg instr/run` 极小、`runs` 也极少 —— 说明**时间根本没花在
执行指令上**，而是每次 `run()` 之间被别的东西卡住了。顺着这条线查到三件事：

#### (1) 主犯：`flush_on(warn)` 把每条 WARN 变成一次 SD 卡同步写

`log.cpp` 里为了让崩溃前的日志能落盘，设了 `flush_on(spdlog::level::warn)`。
问题是模拟器里有一批 WARN 是**按帧 / 按 IPC** 触发的：

| 日志点 | 一次运行的条数 |
|---|---|
| `Service.Window: Unimplemented graphics context opcode N` | **569** |
| `Service.Track: Getting packed struct with mismatch size` | 19 |
| `Service.UI: Unimplemented opcode for OOM AKNCAP server` | 12 |
| `Service.Window: Unhandled purge of event type 2/3` | 12（还带 `assert(false)`） |

一次 SD 卡同步写 10~50ms，几百条就是**十几秒的纯 I/O 阻塞**。表现完全就是
「CPU 没跑满，画面却卡成幻灯片」。

修法两条：

* `flush_on(err)`：只有 error 以上立即落盘，其余靠 500ms 定时 flush。
* 给这几处换成 `LOG_*_THROTTLED`（`common/log.h` 新增），同一个日志点按
  key（opcode / 事件类型 / 属性号）分别计数，每个 key 只打 2~4 条。
  保留「到底有哪些东西没实现」这个关键信息，但不再刷屏。

#### (2) 事件队列 purge 里 `key_down/key_up` 落到 default 分支

`window/fifo.cpp` 的 `do_purge()` 只处理了 `key`，`key_down`(3) / `key_up`(2)
落进 default —— 打一条 `assert(false)` 日志，然后**事件原封不动留在队列里**。
现在按 Symbian 语义补上：相邻的 up/down 一起清掉，落单的清掉自己；
顺手修了 `for (i++)` 在 `erase` 之后会跳过下一个元素的越界式 bug。

#### (3) 结论：瓶颈不在 CPU 后端

忙的时候 JIT 能跑到 **8~10 MIPS**（和解释器持平），而 `0 frames / 30 秒` 的段落
是 guest 在等事件、加上日志写盘。所以「换 JIT 没变快」不等于 JIT 没用 ——
是**别的地方把时间吃掉了**。

---

### 7.8 左软键菜单里方向键没反应：`ui_rotation` 把方向键转了一次

`window/io.cpp` 的 `window_key_shipper::start_shipping()` 原来对每个按键调
`epoc::post_processing_scancode(scancode, ui_rotation)`。这个函数是给**真实设备**
写的：手机横过来时机身上的方向键也跟着转了 90°，所以要补偿。

但模拟器上：

* 手柄的十字键是**绝对**的（上就是上）；
* 横屏应用（炸弹人、数独这类）的 `ui_rotation` 是 **90**；
* 前端 `on_key_press()` 里**还会**按 `host_rotation` 再转一次。

于是「上」被换成「左」、「下」换成「右」。在一个**竖排**的 S60 菜单里，
按上下等于按左右 —— 菜单当然一动不动。这就是「左软键菜单打开后上下左右没反应」。

修法：窗口服务器侧**不再按 `ui_rotation` 旋转方向键**，旋转只保留前端
`host_rotation`（按 R 键 / OSD 菜单里选）这一条路径。这样：

* 不旋转时：按上就是上；
* 想要旋转时：OSD 里选 90°，画面和方向键一起转，语义一致。

顺带修了 `start_shipping()` 在没有焦点时 `return` 却**不清 `evts_`** 的问题
（下一次投递会把旧按键再发一遍，表现是「按一下动两格」）。

诊断开关：`Service.Window` 已经加进 Switch 的 info 预设，日志里会出现

```
Key in: code=0x40000052 state=0 -> scancode=0x10 mapped=1 map_size=26
```

`code` 是 SDL 键码、`scancode` 是最终发给 guest 的 Symbian 扫描码
（`0x10` = `EStdKeyUpArrow`）、`mapped=0` 表示映射表里没有这个键。

---

### 7.9 中文显示：启动器能修，guest 侧要看固件

分成两层，原因完全不同。

#### 启动器（已修）

Switch 的系统共享字体是**拆开存的**（`pl:u` 的 `PlSharedFontType`）：

| 类型 | 内容 |
|---|---|
| `Standard` | 拉丁字母、日文假名、常用汉字（**没有简体专用字**） |
| `ChineseSimplified` | 简体中文补充字形（通常**不含拉丁字母**） |
| `ExtChineseSimplified` | 简体生僻字 |
| `ChineseTraditional` | 繁体补充字形 |
| `KO` | 韩文 |

原来只挂了 `Standard`，所以应用名里的「炸弹人」→「弹」是简体专用字 →
渲染成豆腐块。这个 SDL_ttf 构建（2.22）里**没有 `TTF_AddFallbackFont`**，
所以 `switch_platform.cpp` 里加了 `switch_load_cjk_font()`，`main.cpp` 里加了
`draw_text_cjk()` / `draw_text_cjk_centered()` / `draw_text_cjk_right()`：用
`TTF_GlyphIsProvided()` 判断主字体有没有这个字形，按「有 / 没有」把字符串切段，
缺字那段用 CJK 字体渲染再逐段贴上去。

字体拿不到时自动退回原行为（豆腐块），不影响启动。

#### 界面文案全部中文化（第十四轮）

早期启动器 / 等待画面 / OSD 菜单的文案是英文，注释里的理由是「`Standard` 共享字体
只保证日/英/欧字形」。有了上面的 CJK 回退之后这个限制就不成立了，本轮把三处
界面文案全部换成中文：

| 位置 | 内容 | 实现 |
|---|---|---|
| 主界面 | 副标题「未安装固件」、空列表提示（没固件 / 没装游戏两种）、底部三行键位说明 | `switch_menu_render()` |
| 等待画面 | 「正在安装固件 / 正在解包 RPKG」「正在启动系统 / 正在加载塞班系统」
「正在启动 <应用名> / 正在加载系统组件」「启动失败」「应用已退出」
以及底部「已用时 m:ss - 请勿断电」 | `switch_wait_screen` + 各调用点 |
| OSD 快捷菜单（＋键） | 「旋转角度」「2468 当方向键」「开 / 关」+ 三行键位说明 | `render_osd_pixels()` |

三处配套改动：

1. **CJK 字体按字号缓存**（`cjk_font_cache()`）。原来只有一个 `(字体, 字号)` 槽位，
   只服务应用名（正文字号）。现在标题 / 正文 / 小字三档都要渲染中文，
   改成 `std::map<int, TTF_Font *>`，每种字号各开一份。
2. **修复字体缓存悬空**。`TTF_Quit()` 会把所有还开着的字体一起释放，而缓存里
   留着旧指针 —— 应用退出回主界面时会拿到已释放的字体（偶发崩溃 / 花屏）。
   现在每个 UI 收尾都在 `TTF_Quit()` 前调 `switch_release_cjk_fonts()`。
3. **OSD 面板宽度按文本量**。中文键位说明比英文长，原来固定 `min(win_w*3/4, 620)`，
   中文会被画布裁掉。现在用 `measure_cjk_text()` 量一遍三行说明，取最大值 + 内边距，
   再夹到窗口宽度内。
4. **行高 / 字高取「主字体与 CJK 字体较大者」**（`line_skip_with_cjk()` /
   `font_height_with_cjk()`）。两支 face 的行高不一定相同，混排时若按主字体算，
   中文那行可能压到下一行。
5. **OSD 在 Switch 上真正可用了**（原来调用点在 `#if !defined(__SWITCH__)` 里，
   等于死代码；且事件循环只认 `SDL_KEYDOWN`，Switch 没有键盘）。详见 5.1 的说明。

> 桌面端没有 `pl:u` 共享字体，`open_cjk_font()` 的 `#else` 分支会按常见路径找
> Noto Sans CJK / 文泉驿 / Droid Sans Fallback，找不到就退化成豆腐块。

#### 模拟器内（取决于固件）

guest 的字形来自 `fbs_server::load_fonts()`：扫描每个盘的
`?:\Resource\Fonts\`，把里面所有 `.gdr` / `.ttf` 交给 `font_store`。

所以中文能不能显示，**首先取决于固件里有没有带 CJK 字形的字体文件**
（S60 中文机通常是 `S60SC.gdr` 之类）。为了能一眼判断，`add_single_font()`
现在会打：

```
[Service.FBS]: Found font folder: C:\Resource\Fonts\
[Service.FBS]: Loaded font file: C:\Resource\Fonts\S60SC.gdr (1234567 bytes, gdr)
```

如果这一行根本没有 CJK 字体 → 换一套中文固件（`.rpkg` / `.rom`）就行，
和模拟器无关。

如果有字体但仍缺字，剩下的是 **typeface 选择 + 字形回退**：
`font_atlas` 是「一个 face 一张图集」，而 `font_store::seek_the_open_font()`
只会挑**一个**最匹配的 face。S60 应用通常请求「Series 60 Sans」，
拿到的是拉丁那一支，CJK 字就在另一支字体里但永远不会被问。

要做完整的跨 face 字形回退，需要让 `font_atlas` 能同时持有多个 adapter
的图集并按字符路由 —— 这是下一步的事，本轮没做（改动面大、风险高，
会动到字形图集的打包与缓存路径）。

---

### 7.10 低帧率：接上 dynarmic 的内联页表（fastmem-lite）

#### 问题：JIT 只在「纯运算」时快

改完代码缓存尺寸（32MB → 128MB）之后，日志里出现了两组截然不同的数字：

```
Perf: 32.45 MIPS, 44 runs (avg 3690002 instr/run)   ← 忙等死循环，一个时间片跑满
Perf:  9.98 MIPS, 37 runs (avg 1365701 instr/run)   ← 真实应用
Perf:  0.69 MIPS, 73 runs (avg   48993 instr/run)   ← 游戏内
```

`avg 3690002` 正好等于时间片（`369MHz × 10ms / 1000`），说明 JIT 本身能吃满整片。
但同样的 JIT 在真实应用里只有 10 MIPS：按 1785MHz 算，**每条 guest 指令要 178 个宿主周期**，
而纯运算紧循环只要 55 个。差值全部落在访存上。

原因是原来 `config.page_table` 留空，**每一次 guest 读写都是一次 C++ 回调**：

```
dynarmic 生成代码 → 溢出所有分配到的 guest 寄存器
  → 虚函数 UserCallbacks::MemoryRead32
    → std::function parent.read_32bit
      → mmu_base::read_32bit_data
        → control_multiple::get_page_info（目录/页表两级查找 + 全局区判断）
        → 取 host_addr + 页内偏移，读值
        → 再调一次虚函数 cpu_->set_tlb_page()（原来还是空实现）
```

#### 做法：让 JIT 自己算宿主地址

dynarmic 的 `UserConfig::page_table` 是 `std::array<std::uint8_t*, 1M>*`
（4GB / 4KB = 1M 项，8MB），JIT 生成的访存代码是：

```asm
UBFX X0, Xaddr, #12, #20      ; 页号
LDR  X0, [Xpagetable, X0, LSL #3]
CBZ  X0, fallback             ; 空项 → 走 UserCallbacks
AND  X1, Xaddr, #0xFFF        ; 页内偏移
LDR  Wval, [X0, X1]           ; 真正的访存
```

命中时只要 4~5 条宿主指令，**完全不进 C++**。

| 位置 | 改动 |
|------|------|
| `arm_dynarmic.h` | 新增 `page_table_`（8MB）+ `page_table_dirty_`（填过的页索引） |
| `arm_dynarmic.cpp` `make_jit` | `config.page_table = ...`；`detect_misaligned_access_via_page_table = 8\|16\|32\|64` + 只在跨页时检查 |
| `arm_dynarmic.cpp` `set_tlb_page` | 顺手把 `page_table[vaddr>>12] = host_page`，并记进 dirty 列表 |
| `arm_dynarmic.cpp` `dirty_tlb_page` | 该页置空（chunk decommit / free 时由 `mmu_base::unmap_from_cpu` 逐页调用） |
| `arm_dynarmic.cpp` `flush_tlb` | 换地址空间：把 dirty 列表里的项置空（8MB 全清太贵），代码取指缓存也作废 |
| `mem/mmu.cpp` `map_to_cpu` | 原来是个空函数（`cpu_->map_backing_mem` 被注释掉了），现在逐页 `set_tlb_page`，chunk 一提交页表就是热的 |
| `mem/mmu.cpp` `unmap_from_cpu` | 页数改为向上取整，避免半页范围漏掉 |

**为什么安全**：页表项只可能是 EKA2L1 自己算出来的宿主页基址；
`map_to_cpu` / `unmap_from_cpu` 是 chunk 提交/回收的唯一入口，两者都更新页表；
换进程时 `switch_context` 一定调 `flush_tlb()`。跨 4KB 页的访存由
`detect_misaligned_access_via_page_table` 拦回回调，不会读到相邻页。

#### 顺带：翻译期的取指缓存

dynarmic 翻译一个基本块时，对**每条 guest 指令**调一次 `MemoryReadCode`，
原来每次都走 `control_multiple::get_host_pointer` 的目录/页表两级查找。
现在 `MemoryReadCode` 里有一张 8 项 4KB 页的直接映射缓存
（`code_cache_`），同页连续取指只查一次；失效由
`imb_range` / `clear_instruction_cache` / `flush_tlb` / `dirty_tlb_page` 统一 bump 代际号。
`mmu_base` 为此新增了一个 `cpu->get_host_page` 钩子（其它后端不设置，行为不变）。

这条对「进程切换导致整块代码缓存被清、全部重编译」的场景收益最大。

---

### 7.11 Perf 行怎么读（本轮重新设计）

原来的 Perf 行只能告诉你「忙不忙」，判不出时间花在哪。现在一行里带够了信息：

```
Perf: 0.69 MIPS, 73 runs (avg 48993 instr/run), 11 frames, wait 0 ms/frame,
      loops 73 busy 5188ms | run 5100ms svc 4200ms/1520 | idle 4900ms/70 |
      slept 4600ms/70 | fetch 1200, inv 43, late 12us/68 (>5ms 3) | interp 0.0% in 5188 ms
```

判读顺序：

| 字段 | 含义 | 怎么用 |
|------|------|--------|
| `busy` | 花在 `symsys->loop()` 里的墙钟时间 | 接近区间长度 = 模拟器线程没在闲逛 |
| `run` | 其中花在 `cpu->run()`（JIT）里的 | `run ≈ busy` 说明时间全在 CPU 里 |
| `svc a/b` | `run` 里有多少在 SVC 处理（含 SVC 内嵌套调度后的阻塞），b 是 SVC 次数 | `svc ≈ run` = 时间在服务端实现（IPC / 文件 / 图形同步） |
| `idle a/b` | 所有 guest 线程都在等（`switch_context` 里 `idle_event.wait()`） | **`idle` 接近区间长度 = guest 自己在等，CPU 再快也没用** |
| `slept a/b` | guest 线程**主动请求**的睡眠总时长 / 次数 | 和 `idle` 对比：两者接近 = 定时器准时、guest 就是要睡这么久；`idle` 远大于 `slept` = 唤醒迟到 |
| `fetch` | 翻译期取指次数（≈ 重编译的 guest 指令数） | 和 MIPS 一起猛涨 = 一直在重编译；很小 = 纯执行，那是真的吞吐上限 |
| `inv` | 代码缓存失效次数（`imb_range` + `ClearCache`） | 游戏内还在涨 = 每帧都在清缓存（多半是进程切换） |
| `late a/b (>5ms c)` | ntimer 事件平均迟到多少微秒 / 事件数 / 迟到超 5ms 的个数 | **定时器迟到就是「明明在等却一直不醒」的直接证据** |
| `interp` | 有多少比例退回 dyncom 解释器执行 | 接近 100% 说明 JIT 没干活，该补指令而不是调参数 |

对应实现：`arm_dynarmic.cpp` 里 `dynarmic_total_run_us/svc_us/svc_count/code_fetches`，
`scheduler.cpp` 里 `scheduler_total_idle_wait_us/waits` 与
`scheduler_total_sleep_request_us/requests`，
`timing.cpp` 里 `ntimer_total_event_late_us/fired/late_over_5ms`，
`main.cpp` 的 Perf 行把它们做成区间差值。

---

### 7.12 实机定位：真正吃掉帧率的是「每次进程切换重编译整个工作集」

接上内联页表后仍然卡，从实机日志（`sdcard:/switch/nseka2l1/EKA2L1.log`）拿到决定性数据：

```
Perf: 94.90 MIPS, 129 runs (avg 3690002 instr/run), 0 frames, busy 5015ms
      | run 5015ms svc 1172ms/2879096 | idle 0 | fetch 0, inv 0
Perf:  0.49 MIPS,  19 runs (avg 130395),   0 frames, busy 5107ms
      | run 5107ms svc   41ms/661     | idle 0 | fetch 206950, inv 18
```

- `avg 3690002` = 一个完整时间片（369MHz × 10ms），说明**纯执行时 JIT 是 94.9 MIPS**。
- 慢的区间里 `run ≈ busy`、`idle 0`、`svc` 很小 —— 时间全在 `jit->Run()` 内部，
  既不是 guest 在等，也不是服务端。
- 唯一的差别是 `fetch`（翻译期取指次数）：慢区间 20 万条 / 5 秒，
  快区间 0。用 `time ≈ instr/95M + fetch×25µs` 去套，**每个区间都对得上**。

也就是说：dynarmic 每发射一个基本块要跑一整套 IR 优化
（`NamingPass` → `A32GetSetElimination` → `ConstantPropagation` → `DCE` →
`VerificationPass`），在 Switch 上单块几十微秒；而**每次进程切换都会
`ClearCache()`，把整个工作集（约 11K 条 guest 指令）重新翻译一遍**。

推论链：
1. 每秒 3~7 次进程切换（Symbian 的服务端在 EKA2L1 里各自是独立进程，
   一次 IPC 就切一次）；
2. 每次切换要重编译 ~11K 条指令 ≈ 数百毫秒；
3. 于是 95 MIPS 的执行能力被压到 0.5 MIPS，帧率掉到 2~6 fps。

顺带排除掉的两个猜测：
- **`armICacheInvalidate` / `armDCacheFlush` 不是系统调用**（反汇编确认：
  纯 `ctr_el0` + `dc cvau` / `ic ivau` 指令循环），所以按块刷 cache 不是元凶；
- **`AddressSpace::ClearCache()` 本身很便宜**（只是清几个 map + 复位代码指针），
  不涉及 128MB 的 memset。

#### 修复：换地址空间时按页复用翻译

`dynarmic_core::clear_instruction_cache()` 不再无脑 `jit->ClearCache()`：

1. `MemoryReadCode` 翻译每一页时，把 `页号 → 该页宿主基址` 记进 `code_pages_`
   （上限 64K 页，超了退化成整块清）。
2. 换地址空间时逐页核对 `get_host_page(页)`：
   - **宿主指针相同** → 字节相同 → 之前的基本块依然正确，**保留**；
   - 不同或变成未映射 → 作废这一页。
3. 脏页排序 + 合并（间隔 ≤32 页的并成一段）后逐段 `InvalidateCacheRange`；
   若脏页超过一半（典型情况：两个进程的 EXE 落在同一个基址），
   直接整块 `ClearCache()`，退化成原来的行为、不会更慢。

**安全性依据**：`UserCallbacks::IsReadOnlyMemory()` 显式返回 `false`，
dynarmic 的 `A32ConstantMemoryReads` 就不会把内存读折叠成常量，
因此基本块的翻译结果**只依赖代码字节**、与数据无关。宿主页相同 ⇒ 字节相同 ⇒ 翻译可复用。
而 Symbian 的 ROM / DLL 代码在 multiple 模型里属于全局目录，
所有进程指向同一块宿主内存 —— 这部分本来就应该跨进程复用。

#### Perf 行新增字段

```
... | fetch FFF, clr CCC/XXXms pg KEEP+DROP-, imbr RRR/YYYms | ...
```

| 字段 | 含义 |
|------|------|
| `clr CCC/XXXms` | 进程切换触发**整块清缓存**的次数 / 耗时 |
| `pg KEEP+DROP-` | 换进程时**保留**的翻译页数 + **作废**的页数 |
| `imbr RRR/YYYms` | guest 主动 `User::IMB_Range` 的次数 / 耗时 |

`pg 0+0-` 表示这段时间没有进程切换；`pg 3000+20-` 表示 3000 页翻译被复用、
只有 20 页需要重编译（理想情况）；`clr` 次数多而 `pg` 的 DROP 接近 KEEP，
说明两个进程的代码地址冲突严重，退化成了整块清。

**第二轮实机**（`clr 81(0-full)/3ms pg 22767+10-`）证明这条修好了 ——
0 次整块清、22767 页翻译被复用、只作废 10 页。但帧率仍低，瓶颈变成了 `idle`。

补的一个坑：`code_pages_` **不能每次清缓存后 `clear()`**。清掉之后，下一次切换看到
空表就会以为什么都没翻译过（其实上一轮全被保留了），于是退化回整块 `ClearCache()`，
把刚保住的东西又全毁 —— 表现是「每隔一次切换就白白清一次」。它必须是一张
**跨切换持久保留**的表，只把作废的页从表里删掉。

---

### 7.13 低帧率的第二个原因：调度器把 ready 线程弄丢了

加了一条诊断（空等超过 50ms 就把所有线程名字 + 状态打出来），日志立刻给了答案：

```
Idle 5194 ms with no runnable thread, 5 threads:
     (st=3) !AknIconServer(st=5) !ecomserver(st=5) CdlServer(st=5) Blaster sound thread(st=5)
```

`thread_state` 里 **3 = ready**。也就是说：**主线程明明是就绪的，调度器却认为
没有任何可运行线程，于是 `idle_event.wait()` 空等 5 秒。** 帧率掉到 2~4 fps 就是这么来的。

成因：`switch_context(oldt, newt)` 在 `oldt->state == run` 时会把它改成 `ready`
并把时间片还回去，但**不会把它重新塞回 `readys[]`**；而 `dewait()` 一看到
`state == ready` 就直接 `return false`，也拒绝帮它排队。于是只要有一条路径
（比如 `wait()` 把它从队列摘下、状态却留在 ready）把它弄成「ready 但不在队列」，
它就再也不会被 `next_ready_thread()` 看到，永久丢失。

修法：`reschedule()` 在拿到 `next_thread == nullptr` 时，扫一遍线程表，
把第一条 `state == ready && scheduler_link.next == nullptr && previous == nullptr`
的线程补回就绪队列，并打一条 WARN（限流 1 条/秒）报告线程名。
这是自愈式兜底，不依赖找出全部漏线程的调用点。

---

### 7.14 应用内中文显示成方框

固件里 CJK 字形只存在于 GDR 位图字体（`s60sc.ccc` / `s60tchk.ccc`），
而应用请求的 "Series 60 Sans" 会命中拉丁 TTF（`nssb60.ttf` / `nstsb60.ttf`）。
`freetype_font_adapter::get_glyph_bitmap()` 里 `FT_Get_Char_Index()` 对汉字返回 0，
FreeType 于是栅格化 **glyph 0（.notdef）**，屏幕上就是一个方框。

修法在字形栅格化的入口 `fbscli::rasterize_glyph()`：

1. 先用 `does_glyph_exist()` 判断当前 face 到底有没有这个字形（**不能只看
   `get_glyph_bitmap()` 是否返回空** —— .notdef 是有位图的！）；
2. 没有就调 `font_store::seek_fallback_for_glyph()`，在整张字体表里找
   「真的有这个码位、且高度最接近」的 face（`design_height` 差值，
   且差值不得超过目标高度本身）；
3. 用替身 face 自己的 `adapter / idx / metric_identifier` 去取位图，
   `char_metric` 也来自替身 —— 这样汉字的步进宽度是全角，排版才不会挤在一起。

替身 `open_font_info` 必须是**局部变量并活得比 bitmap 久**，
因为后面 `free_glyph_bitmap()` 还要用 `info->adapter`。
若一个都找不到，仍回退到原来的 .notdef 方框行为。

> 2026-11-08 结案：同一套中文固件在官方安卓版 EKA2L1 上同样显示方块，因为上游未实现 `.ccc` 容器解析；
> 本移植保留 Switch 系统共享字体 `ChineseSimplified` 作为首选回退兜底。

### 7.15 2026-11-12 ~ 2026-12-16 演进：N-Gage 安装修复、左软键兼容、双 JIT 缓存与发布打包

1. **N-Gage 安装游戏卡死三根因修复**（详见根目录 `NGAGE_INSTALL_FREEZE_ANALYSIS.md`）：
   - `src/emu/kernel/src/svc.cpp` 实现并注册 `disabled_capabilities`（v93=`0xB1`、v94=`0xB2`、v10=`0xB3`），向 `*r0` 写入 8 字节 `0xFF`，修复 `!InstallServer` 权限校验失败回滚；
   - `src/emu/services/src/window/window.cpp` 修复 `WsDeliverReportVisiblityEvent` 锁序为先 `kern->lock()` 再 `screen_mutex`，消除 AB-BA 死锁；
   - `src/emu/kernel/src/scheduler.cpp` 加固 `find_lost_ready_thread` 摘链缝合与时间片轮转非空保护。
2. **左软键按应用 UID 兼容模式**：
   - 新增 `src/emu/services/include/services/window/left_softkey.h` 与宿主回归测试 `scripts/test-switch-softkey.sh`，支持自动/标准/兼容三档并持久化至 `compat/left_softkey_<uid>.txt`；
   - 《七夜》（UID `0xE534CAFF`）默认兼容模式（仅 down/up），应用内长按 `+` 菜单可实时切换并立即生效。
3. **N-Gage 跨进程双 JIT 缓存**：
   - 新增 `src/emu/cpu/include/cpu/switch_process_cache.h`，在 `src/emu/cpu/src/arm_dynarmic.cpp` 实现 `select_process_cache()`；
   - `scheduler.cpp` 识别 N-Gage player（UID `0x20003B78` 或 `ngiplay0x*`）；应用程序模式（`appletGetAppletType()` 为 `0` 或 `4`）下分配额外 64MB `parked_jit_` 保留热游戏进程缓存，减少 PlayServer 与 player 频繁切换造成的重编译。
4. **构建与发布打包**：
   - `scripts/build-switch.sh` Release 默认选项调整为 `-O3 -mtune=cortex-a57 -DNDEBUG -g1`；
   - 新增 `scripts/package-switch-release.py` 自动打包发布目录与 `dist/switch/nseka2l1-switch-release.zip`（同步 `nseka2l1.nro`、24 个 `patch/` 文件、`使用说明.txt` 及全部必需目录）。
5. **2026-12-16 22:12 改动（已于 2026-12-19 修复并编入 NRO）**：
   - `src/emu/system/src/epoc.cpp`：OSD 退出时防止对已停止或已释放 `mem_model` 的进程执行时间片；
   - `src/emu/kernel/src/scheduler.cpp`：`oldt == newt`（JIT 编译让出）保留剩余时间片；`idle_event.wait_for(5000)`（5ms 唤醒兜底）；`can_dispatch()` 修复 `thr->state` → `thr->current_state()`；
   - `src/emu/kernel/src/thread.cpp`：`E32USER-CBase` panic 21 时转储 `uid/image/pc/lr/sp` 与栈上返回地址候选并立即 `flush_log()`（配合排查 RE2 / CBase21 崩溃）。
6. **NSP 桌面转发器（2026-12-19）**：
   - 使用 `hacBrewPack` 与 `nacptool --titleid="083FF2B7EF192000"` 生成 `dist/switch/nseka2l1-forwarder.nsp`，指向 `sdmc:/switch/nseka2l1/nseka2l1.nro`，已整合进 `package-switch-release.py` 发布包。

---

## 8. 移植改动清单

新增文件：

| 文件 | 作用 |
|------|------|
| `cmake/toolchain-switch.cmake` | devkitA64 工具链封装，`CMAKE_SYSTEM_NAME=NintendoSwitch` |
| `src/emu/sdl2/include/sdl2/switch_platform.h` | Switch 平台入口声明 |
| `src/emu/sdl2/src/switch_platform.cpp` | romfs 挂载、SD 目录创建、chdir、CPU 加速、dlopen 桩 |
| `src/emu/drivers/include/drivers/audio/backend/sdl/audio_sdl.h` | SDL 音频驱动 |
| `src/emu/drivers/include/drivers/audio/backend/sdl/stream_sdl.h` | SDL 音频流 |
| `src/emu/drivers/src/audio/backend/sdl/audio_sdl.cpp` | SDL 音频驱动实现 |
| `src/emu/drivers/src/audio/backend/sdl/stream_sdl.cpp` | SDL 音频流实现（含音量缩放、帧计数） |
| `scripts/fetch-deps.sh` | 依赖拉取（多镜像回退） |
| `scripts/build-switch.sh` | WSL 一键构建 |
| `scripts/build-debug.sh` | 迭代构建：keep-going + 错误汇总 |
| `scripts/wsl-chroot-run.sh` | 在 devkitPro chroot 内执行脚本的小工具 |
| `scripts/toolchain-selftest.sh` | 工具链自检（最小 `.nro`） |
| `src/emu/services/src/net_stub_switch.cpp` | 网络协议栈空实现（Switch 无 libuv） |
| `src/emu/drivers/include/drivers/audio/backend/ffmpeg/ffmpeg_compat.h` | FFmpeg 5.1/6.0+ 声道布局 API 兼容层 |
| `src/emu/services/include/services/window/left_softkey.h` | 左软键按应用 UID 兼容模式（自动/标准/兼容）及持久化 |
| `src/emu/cpu/include/cpu/switch_process_cache.h` | N-Gage 跨进程切换 JIT 缓存接口声明 |
| `scripts/package-switch-release.py` | 自动打包 Switch 发布目录与 zip（含 `patch/`、`使用说明.txt` 与必需空目录） |
| `scripts/test-switch-softkey.sh` | 左软键兼容模式宿主回归测试 |
| `NGAGE_INSTALL_FREEZE_ANALYSIS.md` | N-Gage 安装游戏卡死三根因排查与修复报告 |
| `src/external/dynarmic/` | dynarmic 源码快照（yuzu-mirror @ 2024-03-05，含 oaknut / mcl / robin-map / fmt） |

修改文件：

| 文件 | 改动 |
|------|------|
| `CMakeLists.txt` | `project(nseka2l1)`；Switch 平台识别与默认开关；MIDI 后端探测；`-D_GNU_SOURCE -D_DEFAULT_SOURCE` |
| `src/external/CMakeLists.txt` | Switch 上启用 dynarmic（arm64 后端）；跳过 cubeb/luajit/libuv/uvw/Catch2；portlibs 的 SDL2/freetype/ffmpeg/boost；capstone 只留 ARM；可选 MIDI/libfat |
| `src/emu/cpu/CMakeLists.txt` | Switch 编入 `arm_dynarmic.cpp` 并链接 dynarmic（不再只编 Dyncom） |
| `src/emu/cpu/src/arm_factory.cpp` | Switch 上 dynarmic 可用；JIT 申请失败时回落 dyncom |
| `src/emu/common/include/common/platform.h` | `EKA2L1_PLATFORM_SWITCH`、POSIX 归类、`PROT_*` 兜底 |
| `src/emu/common/src/virtualmem.cpp` | 用 malloc/free 顶替 mmap/mprotect |
| `src/emu/common/src/upnp.cpp` | Switch 下 UPnP 空实现（无 miniupnpc） |
| `src/emu/common/src/fileutils.cpp` | `stat64` → `stat` 宏切换 |
| `src/emu/common/src/thread.cpp` / `time.cpp` | 线程名/优先级、`tm_gmtoff` 缺失兜底 |
| `src/emu/drivers/CMakeLists.txt` | Switch 音频/图形上下文分支、可选 MIDI、glad 头目录前置 |
| `src/emu/drivers/src/audio/audio.cpp` | 音频后端工厂支持 SDL |
| `src/emu/drivers/src/audio/player.cpp` | MIDI 播放器可选编译 |
| `src/emu/drivers/src/audio/backend/ffmpeg/*` | 适配 FFmpeg 7（`ch_layout` / `swr_alloc_set_opts2`） |
| `src/emu/drivers/src/graphics/backend/ogl/graphics_ogl.cpp` | Switch 走 GLES2 loader，EGL 头补 SWITCH 分支 |
| `src/emu/dispatch/include/dispatch/libraries/vg/gnuVG_font.hh` | `SkylineBinPack.h` 改为 `__has_include` 可选 |
| `src/emu/services/CMakeLists.txt` | 网络协议栈源文件条件排除；不链接 uv/uvw/uvlooper |
| `src/emu/services/src/bluetooth/btmidman.cpp` | Switch 用空 midman 占位 |
| `src/emu/services/include/services/applist/applist.h` | `BS::thread_pool` → `BS::thread_pool<>`（v5 API） |
| `src/emu/system/CMakeLists.txt` | libfat 改为可选链接 |
| `src/external/dynarmic/externals/oaknut/include/oaknut/code_block.hpp` | 新增 Switch JIT 后端：libnx `Jit` 双别名、`wptr()`、W^X 切换、按范围刷 cache |
| `src/external/dynarmic/src/dynarmic/backend/arm64/address_space.cpp` | `CodeGenerator{mem.ptr(), mem.ptr()}` → `{mem.wptr(), mem.ptr()}`（3 处） |
| `src/external/dynarmic/src/dynarmic/common/spin_lock_arm64.cpp` | 同上（1 处） |
| `src/external/dynarmic/CMakeLists.txt` | 作为子项目引入时跳过 install/export |
| `src/emu/cpu/src/arm_dynarmic.cpp` / `include/cpu/arm_dynarmic.h` | 适配 dynarmic 2024-03 API：去掉 `Dynarmic::TLB` / `MemoryPermission`，改 32MB 代码缓存，解释器改懒加载，加性能计数器 |
| `src/emu/sdl2/src/main.cpp` | 性能统计同时累加 dynarmic 计数器 |
| `src/emu/gdbstub/include/gdbstub/gdbstub.h` | Switch 补 `<arpa/inet.h>`、去掉 `sys/un.h` |
| `src/emu/sdl2/CMakeLists.txt` | `nseka2l1.nro` 目标、romfs 打包、NACP、`--gc-sections` |
| `src/emu/sdl2/src/main.cpp` | 平台初始化、GLES、Switch 分辨率 |
| `src/emu/sdl2/src/emu_window_sdl2.cpp` | 手柄 → 键盘码映射（含摇杆虚拟方向键） |
| `src/external/sqlite3/sqlite3.c` | 关 WAL / mmap / 扩展加载，去掉 fchown/geteuid |
| `src/external/spdlog/include/spdlog/details/os-inl.h` | `fileno`、`tm_gmtoff` 的 newlib 兼容 |
| `src/external/glad/src/glad.c` | Switch 无 `dlfcn.h`，改用本地声明 |
| `src/external/lunasvg/plutovg/source/plutovg-font.c` | Switch 用 malloc 读字体文件替代 mmap |
| `src/emu/common/include/common/log.h` / `src/emu/common/src/log.cpp` | 新增 `throttle_pass()` 与 `LOG_*_THROTTLED`；`flush_on(warn)` → `flush_on(err)`（见 7.7） |
| `src/emu/services/src/window/fifo.cpp` | `do_purge()` 补上 `key_down`/`key_up` 处理，去掉 `assert(false)`，修 erase 后跳过元素的 bug |
| `src/emu/services/src/window/io.cpp` | 方向键不再按 `ui_rotation` 二次旋转（见 7.8）；无焦点时清空待投递事件 |
| `src/emu/services/src/window/window.cpp` | 按键诊断改为按按键码限流；`Unimplemented ClOp` 限流 |
| `src/emu/services/src/window/classes/gctx.cpp` / `winuser.cpp` | 未实现 opcode 日志按 opcode 限流 |
| `src/emu/services/src/ui/cap/oom_app.cpp` / `include/services/context.h` | 高频 WARN 限流 |
| `src/emu/kernel/src/svc.cpp` | 属性缺失 WARN 按 (category,key) 限流 |
| `src/emu/services/src/fbs/impls/font.cpp` | 字体文件加载打 INFO 日志（判断中文缺字是固件问题还是模拟器问题） |
| `src/emu/sdl2/src/switch_platform.cpp` / `include/sdl2/switch_platform.h` | 新增 `switch_load_cjk_font()`：加载简/繁中文共享字体（见 7.9） |
| `src/emu/sdl2/src/main.cpp` | 启动器底部常驻键位表；OSD 菜单补键位说明并改用 `pl:u` 字体（原来在 Switch 上按 ＋ 没反应）；应用名走 CJK 回退绘制；**界面文案全中文化 + 三档字号 CJK 回退 + 按字号缓存字体 + 修复 `TTF_Quit` 后缓存悬空**（见 7.9） |
| `src/emu/config/include/config/config.h` | Switch 日志预设加 `Service.Window:info` / `Service.FBS:info` |
| `src/emu/cpu/include/cpu/arm_interface.h` | 新增 `get_host_page` 钩子（给 dynarmic 的取指页缓存用） |
| `src/emu/cpu/src/arm_dynarmic.cpp` / `include/cpu/arm_dynarmic.h` | **接上 dynarmic 内联页表（8MB / 1M 项，4KB 页）替代全 callback 访存**；`MemoryReadCode` 加 8 项取指页缓存；新增 `run_us` / `svc_us` / `svc_count` / `code_fetches` 计数器（见 7.10 / 7.11） |
| `src/emu/mem/src/mmu.cpp` | `map_to_cpu()` 从空函数改成逐页 `set_tlb_page`（chunk 提交即热）；`unmap_from_cpu()` 页数向上取整；注册 `get_host_page` |
| `src/emu/kernel/src/scheduler.cpp` / `include/kernel/scheduler.h` | 统计 `idle_event.wait()` 的累计时长与次数（判断 guest 是不是在等） |
| `src/emu/kernel/src/timing.cpp` / `include/kernel/timing.h` | 统计 ntimer 事件的实际迟到量（平均 / 总数 / 超过 5ms 的个数） |
| `src/emu/sdl2/src/main.cpp` | Perf 行重做：`run/svc/idle/fetch/late` 分解（见 7.11）；固件/SIS 批量安装、最近游玩排序、画面比例/音量/帧率/左软键菜单 |
| `src/emu/kernel/src/svc.cpp` | 实现并注册 `disabled_capabilities`（v93=`0xB1`、v94=`0xB2`、v10=`0xB3`）（见 7.15） |
| `src/emu/services/src/window/window.cpp` | 修复 `WsDeliverReportVisiblityEvent` 锁序（先 `kern->lock()` 再 `screen_mutex`）（见 7.15） |
| `src/emu/cpu/src/arm_dynarmic.cpp` | 新增 `select_process_cache()`（N-Gage 64MB `parked_jit_` 双 JIT 缓存）（见 7.15） |
| `src/emu/kernel/src/scheduler.cpp` | 摘链缝合与轮转判空；接入 `switch_process_cache()`；`22:12`：`oldt == newt` 保留时间片与 `idle_event.wait_for(5000)` |
| `src/emu/kernel/src/thread.cpp` | `22:12`：`E32USER-CBase` panic 21 栈返回地址候选转储并立即 `flush_log()` |
| `src/emu/system/src/epoc.cpp` | `get_patch_folder_path()` 查找 `sdmc:/switch/nseka2l1/patch/`；`22:12`：OSD 退出防止对已释放 `mem_model` 执行时间片 |

---

## 9. 后续工作

按优先级：

1. **重编并实机验证 `2026-12-16 22:12` 三处改动**：`epoc.cpp`（OSD 退出保护）、`scheduler.cpp`（JIT 让出保留时间片 + 5ms 唤醒）、`thread.cpp`（`CBase21` 栈诊断），继续排查 RE2 / CBase21 崩溃。
2. **N-Gage 与左软键实机回归**：验证 N-Gage 安装不回滚/不死锁、64MB `parked_jit_` 双 JIT 缓存在应用程序模式下的帧率表现，以及《七夜》左软键兼容模式（配合 `bash scripts/test-switch-softkey.sh`）。
3. **历史遗留问题排查**：切应用偶发旧画面残留（排查 `screen.cpp` `redraw()` / DSA 缓冲）、音频偶发破音与延迟、存档（`E:\` 盘映射）完整验证。
4. **MIDI**：接入 miniBAE / TinySoundFont，恢复游戏背景音乐。
5. **休眠唤醒**：处理 Switch 睡眠唤醒后音频设备重建、时钟跳变。
6. **网络**：若要支持 Symbian socket / 蓝牙联网，需要移植 libuv 或改用原生 BSD socket 重写 `services/internet`。
