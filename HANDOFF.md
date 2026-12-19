# nseka2l1 交接文档（换电脑继续开发必读）

> 最后更新：2026-12-19
> 产物：`dist/switch/nseka2l1.nro`，MD5 `DA796C257AED35C1FDCAE195CB5FA2B1`（45,517,694 字节，2026-12-19 构建）
> NSP 转发器：`dist/switch/nseka2l1-forwarder.nsp`，MD5 `1DDBDE664F813E3589AA0AD53F37DEBB`（411,352 字节，TitleID `083FF2B7EF192000`，指向 `sdmc:/switch/nseka2l1/nseka2l1.nro`）
> 发布包：`dist/switch/nseka2l1-switch-release.zip`（17,107,003 字节，MD5 `2EB21F766793DEF6BBE98D0B1361442B`，由 `scripts/package-switch-release.py` 自动生成，已内含 NSP 转发器）
> **必须连同 `dist/switch/patch/`（24 个文件）一起发布** —— 没有 patch 目录，
> ROM 导出不会被改写成跳板，游戏会黑屏 / 0 帧 / 卡死
> （详见 `.workbuddy-ai/memory/2026-11-08.md`）
> 详细技术说明见 `docs/Switch移植说明.md`（9 章，含每一处坑的来龙去脉）
>
> 近期关键进展（2026-11-12 ~ 2026-12-16）：
> 1. **N-Gage 安装游戏卡死三根因已修复**（`SVC 0xB1` `disabled_capabilities`、窗口可见性回调锁序、调度器摘链与轮转判空），详见 `NGAGE_INSTALL_FREEZE_ANALYSIS.md`；
> 2. **左软键按应用 UID 兼容模式**（`left_softkey.h` + `test-switch-softkey.sh`），支持自动/标准/兼容三档，《七夜》默认兼容；
> 3. **N-Gage 跨进程双 JIT 缓存**（`switch_process_cache.h` / 64MB `parked_jit_`），减少 PlayServer 与 player 频繁切换时的重编译；
> 4. **发布打包脚本与前端功能完善**（`package-switch-release.py`、`dist/switch/使用说明.txt`）；
> 5. **2026-12-19 已完成重编与转发器打包**：`epoc.cpp` / `scheduler.cpp`（修复 `can_dispatch()` 中 `thr->state` → `thr->current_state()`）/ `thread.cpp` 改动已编入最新 NRO，并已生成桌面转发器 `nseka2l1-forwarder.nsp` 一并打入发布包，待上机验证。

---

## 0. 一句话现状

EKA2L1（塞班/EKA2 模拟器）的 Switch 移植已能在实机上流畅运行：中文主界面、固件/SIS 批量安装、
最近游玩排序、应用内快捷菜单（旋转/画面比例/音量/帧率/左软键模式）、手柄操作、音频、图形均已打通，
CPU 后端为 dynarmic ARM64 JIT（含内联页表、按页复用翻译与 N-Gage 跨进程双 JIT 缓存）。

2026-11-12 至 2026-12-19 陆续完成了 N-Gage 安装游戏卡死三根因修复、左软键按 UID 兼容模式、
N-Gage 双 JIT 缓存、自动发布打包脚本与 NSP 桌面转发器；`epoc.cpp`、`scheduler.cpp`、`thread.cpp`
的最新改动也已全部编入 `dist/switch/nseka2l1.nro` 并打包进 `nseka2l1-switch-release.zip`，可随时上机验证。

---

## 1. 换电脑：先把构建环境搬过去

构建**不在 Windows 上跑**，在一个 Debian 12 的 chroot 里（devkitPro 装在里面）。
这个 chroot 有 4.5 GB，是整条链最麻烦的部分。两条路，**优先选 A**。

### 路线 A：整机导出 WSL 发行版（推荐，一次搞定）

当前 WSL 发行版名叫 **`AndroidTool`**（不是 Ubuntu-22.04，别按发行版名去猜），
rootfs 在 `C:\wsl`，chroot 根是 `/opt/dkp_root`。

在**旧机器**上（PowerShell，管理员）：

```powershell
wsl --shutdown
wsl --export AndroidTool D:\AndroidTool-backup.tar
```

文件大约 6~10 GB。拷到新机器后：

```powershell
wsl --import AndroidTool D:\wsl D:\AndroidTool-backup.tar --version 2
wsl -d AndroidTool -u root
```

进去验证：

```bash
ls /opt/dkp_root/opt/devkitpro/devkitA64/bin/aarch64-none-elf-g++   # 应存在
chroot /opt/dkp_root /opt/devkitpro/devkitA64/bin/aarch64-none-elf-g++ --version
```

> 注意：`--import` 后默认用户是 root，且 `/etc/wsl.conf` 里的默认用户设置会保留。
> 如果新机器没有 D 盘，路径自己换。

### 路线 B：重新搭（路线 A 不可用时）

1. 装 WSL2 + Debian 12：`wsl --install -d Debian`（或 Ubuntu 22.04 也行，脚本不挑）
2. 建 chroot 根：
   ```bash
   sudo apt install debootstrap
   sudo debootstrap --variant=minbase bookworm /opt/dkp_root http://deb.debian.org/debian
   sudo mount --bind /dev /opt/dkp_root/dev
   sudo mount --bind /proc /opt/dkp_root/proc
   sudo mount --bind /sys /opt/dkp_root/sys
   sudo cp /etc/resolv.conf /opt/dkp_root/etc/
   sudo chroot /opt/dkp_root
   ```
3. chroot 内装 devkitPro（按官方 pacman 流程）：
   ```bash
   apt update && apt install -y wget curl git cmake ninja-build ccache rsync
   wget https://apt.devkitpro.org/install-devkitpro-pacman
   chmod +x install-devkitpro-pacman && ./install-devkitpro-pacman
   dkp-pacman -Syu
   dkp-pacman -S devkitA64 libnx switch-sdl2 switch-sdl2_ttf switch-sdl2_image \
       switch-freetype switch-ffmpeg switch-curl switch-zlib switch-libpng \
       switch-libjpeg-turbo switch-glad switch-egl switch-gles2 switch-mesa \
       switch-boost switch-pkg-config
   ```
   **必须有的 portlibs**：SDL2、SDL2_ttf、EGL、GLESv2、freetype、ffmpeg(libav*)、
   boost（header-only，dynarmic 要 `boost/icl`、`boost/variant`）。
4. 确认 `$DEVKITPRO/cmake/Switch.cmake` 存在（`nx_create_nro` / `nx_generate_nacp` 在里面）。

> 环境变量 `DKP_ROOT` 可覆盖 chroot 路径，默认 `/opt/dkp_root`。
> **chroot 内看不到 `/mnt/f`**，所以 `build-switch.sh` 会先 rsync 到 `$DKP_ROOT/work/nseka2l1`
> 再 chroot 进去编译，不用手动复制。

---

## 2. 换电脑：把项目搬过去

工程根：`F:\switch相关项目\switch移植项目\塞班模拟器`（**无 .git**，是源码快照）。

需要搬的东西：

| 内容 | 大小 | 说明 |
|---|---|---|
| `src/` | 407 MB | 主体。**`src/external/` 373 MB 是第三方源码，必须一起搬** |
| `cmake/` | 55 KB | 含新增的 `toolchain-switch.cmake` |
| `scripts/` | 62 KB | 全部构建脚本 |
| `docs/` | 50 KB | 移植说明 |
| `CMakeLists.txt` / `README.md` | — | 顶层改动 |
| `dist/switch/nseka2l1.nro` | 41 MB | 当前产物，可重编但建议留着对照 |
| `.workbuddy-ai/memory/` | 65 KB | 开发记忆（历史决策与踩坑） |

**不要搬**：`build-switch/`（在 chroot 里）、`.git`（没有）。

`src/external/` 里 18 个目录是空的（原本是 git submodule，快照没带源码），
**Switch 构建不需要它们**，不用管：Catch2、RectangleBinPack、TinySoundFont、cubeb、
ext-boost、ffmpeg、freetype、glfw、libcxxabi、libfat、libuv、luajit*、miniBAE、
miniupnp、sdl2-cmake-scripts、uvw。

> 为什么必须搬 external 而不是重跑 `fetch-deps.sh`：GitHub 在国内不可达，
> gitee/gitcode 镜像部分库拿不到指定版本（mbedtls 要 v3.4.0、re2 要 2022-06-01），
> 而且 **dynarmic 是手工放进去的**（yuzu-mirror 快照 + 我们改过 oaknut），重拉会丢改动。

搬法二选一：

```powershell
# 直接拷（推荐，最快）
robocopy "F:\switch相关项目\switch移植项目\塞班模拟器" "E:\塞班模拟器" /E /XD build-switch dist .git /XF *.log
```

```bash
# 或者打包（排除产物与日志）
cd "/mnt/f/switch相关项目/switch移植项目/塞班模拟器"
tar -czf /mnt/e/nseka2l1-src-20261104.tar.gz \
    --exclude='build-switch' --exclude='dist' --exclude='*.log' .
```

---

## 3. 构建

**必须在 WSL 里执行**（Windows 的 Git Bash 里跑会因 `/opt/dkp_root` 不存在直接报错）。

```powershell
wsl.exe -d AndroidTool -u root -- bash -lc "bash '/mnt/f/switch相关项目/switch移植项目/塞班模拟器/scripts/build-switch.sh'"
```

参数：

| 参数 | 作用 |
|---|---|
| 无 | Release 增量构建（`-O3 -mtune=cortex-a57 -DNDEBUG -g1`） |
| `--clean` | 清空 `build-switch` 全量重编（冷缓存约 14 分钟） |
| `--debug` | 完整 `-g`（`-O2 -DNDEBUG -g`），ELF 约 317MB，链接慢，查变量时才用 |

耗时参考（4 核 WSL + ccache）：全量 14 分钟（ccache 命中后约 2 分钟）、
改 `.cpp` 约 1 分钟、改 `common/include` 公共头约 28 秒~2 分钟。
**不要随手 `--clean`。**

产物自动拷到 `dist/switch/nseka2l1.nro`。构建目标是 `eka2l1_sdl2_nro`
（`nx_create_nro` 生成的独立目标），只 build `eka2l1_sdl2` 只会得到 `.elf`。

常用辅助脚本：

```bash
# 打包发布目录与 dist/switch/nseka2l1-switch-release.zip（含 patch/、使用说明与必要空目录）
python3 scripts/package-switch-release.py

# 左软键兼容模式宿主回归测试
bash scripts/test-switch-softkey.sh
```

---

## 4. 代码结构：改过哪里

本轮移植共改动约 70 个文件（不含 `src/external/`）。按重要性：

### 4.1 新增文件

| 文件 | 作用 |
|---|---|
| `cmake/toolchain-switch.cmake` | devkitA64 工具链封装，`CMAKE_SYSTEM_NAME=NintendoSwitch` |
| `src/emu/sdl2/src/switch_platform.cpp` | romfs 挂载、`sdmc:` 目录、chdir、CPU 加速、共享字体、等待画面 |
| `src/emu/sdl2/include/sdl2/switch_platform.h` | 上述接口声明 |
| `src/emu/drivers/src/audio/backend/sdl/` | 自写 SDL2 音频后端（cubeb 无 Switch 后端） |
| `src/emu/services/src/net_stub_switch.cpp` | 网络栈空实现（Switch 无 libuv） |
| `src/emu/services/include/services/window/left_softkey.h` | 左软键按应用 UID 兼容模式（自动/标准/兼容），持久化到 `compat/left_softkey_<uid>.txt` |
| `src/emu/cpu/include/cpu/switch_process_cache.h` | N-Gage 跨进程切换 JIT 缓存接口声明 |
| `src/external/dynarmic/` | dynarmic 2024-03 快照（39 MB，**含我们对 oaknut 的改动**） |
| `scripts/package-switch-release.py` | 自动打包 `dist/switch/nseka2l1-switch-release/` 与 zip 发布包 |
| `scripts/test-switch-softkey.sh` | 左软键兼容模式宿主回归测试 |
| `scripts/*.sh` | 构建、依赖、探针脚本 |
| `NGAGE_INSTALL_FREEZE_ANALYSIS.md` | N-Gage 安装游戏卡死三根因排查与修复报告 |
| `docs/Switch移植说明.md` | 完整技术文档 |

### 4.2 改动最关键的几处

| 文件 | 改了什么 | 为什么 |
|---|---|---|
| `src/external/dynarmic/externals/oaknut/include/oaknut/code_block.hpp` | 加 `__SWITCH__` 分支：`jitCreate` 双别名，`ptr()` 返 RX、新增 `wptr()` 返 RW | Horizon 强制 W^X，同址先 RW 后 RX 会被内核拒绝（0xD801） |
| `src/external/dynarmic/.../arm64/address_space.cpp` + `spin_lock_arm64.cpp` | 4 处 `CodeGenerator{ptr,ptr}` → `{wptr,ptr}` | 写入走 RW、执行走 RX |
| `src/emu/cpu/src/arm_dynarmic.cpp` | 删 TLB、内联页表（fastmem-lite）、按页复用翻译、`code_cache_size` 128MB、N-Gage 双 JIT 缓存 `select_process_cache()`（64MB `parked_jit_`）；加性能计数器 |
| `src/emu/cpu/src/arm_factory.cpp` | Switch 下 r12l1 → dynarmic，构造失败 catch 回落 dyncom | 兜底 |
| `src/emu/kernel/src/svc.cpp` | 实现并注册 `disabled_capabilities`（v93=`0xB1`、v94=`0xB2`、v10=`0xB3`） | 修复 `!InstallServer` 安装 N-Gage 游戏回滚 |
| `src/emu/services/src/window/window.cpp` | 修复 `WsDeliverReportVisiblityEvent` 锁序（先 `kern->lock()` 再 `screen_mutex`） | 修复 N-Gage 安装切回时 AB-BA 死锁 |
| `src/emu/kernel/src/scheduler.cpp` | 摘链缝合与时间片轮转判空；接入 `switch_process_cache()`；`22:12`：`oldt == newt` 保留剩余时间片、`idle_event.wait_for(5000)` | 防止丢线程断链、JIT 让出饿死同优先级线程与 N-Gage 重编译 |
| `src/emu/kernel/src/thread.cpp` | `22:12`：`E32USER-CBase` panic 21 时转储 `uid/image/pc/lr/sp` 与栈上返回地址候选并立即 `flush_log()` | 排查 RE2 / CBase21 崩溃 |
| `src/emu/system/src/epoc.cpp` | `get_patch_folder_path()` 查找 `sdmc:/switch/nseka2l1/patch/`；`22:12`：OSD 退出时防止对已停止或已释放 `mem_model` 的进程执行时间片 | 修复 patch 缺失 0 帧及退出应用野指针 |
| `src/emu/common/src/log.cpp` | `flush_on(warn)` → `flush_on(err)`，500ms 定时 flush | **卡顿主因**：每条 WARN 一次 SD 卡同步写 |
| `src/emu/common/include/common/log.h` | 新增 `LOG_*_THROTTLED` + `throttle_pass()` | 高频日志限流，保留「哪些 opcode 没实现」的信息 |
| `src/emu/services/src/window/io.cpp` | 删掉 `post_processing_scancode(scancode, ui_rotation)` | **方向键主因**：横屏应用把「上」转成「左」 |
| `src/emu/services/src/window/fifo.cpp` | `do_purge()` 补 `key_down`/`key_up` 分支，去 `assert(false)`，修 `erase` 跳元素 | 事件卡在队列里 |
| `src/emu/sdl2/src/main.cpp` | 主界面、等待画面、OSD 菜单、键位说明、CJK 分段渲染；**界面文案全中文化 + 三档字号 CJK 回退 + 字体缓存修复** | 前端 |
| `src/emu/sdl2/src/emu_window_sdl2.cpp` | 手柄按**物理位置**重映射（Switch 是任天堂布局） | SDL 是 Xbox 命名，物理 A 报成 SDL B |
| `src/emu/services/src/fbs/impls/font.cpp` | `add_single_font()` 加 INFO 日志 | 判断固件有没有 CJK 字体 |

### 4.3 不能忘的平台限制

- **Switch 版 SDL2 没有软件渲染器**，`SDL_RENDERER_SOFTWARE` 必然失败 → 所有
  SDL_Renderer 界面不可用，主界面是直接往 surface 上 blit。
- **devkitA64 pthread 默认栈只有 128KB** → 模拟器线程一律用 `eka2l1::sdl::emu_thread`（8MB）。
- **GLES 上下文里桌面 GL 入口是 NULL 指针** → 所有 `glFoo` 在 Switch 下要换 GLES 等价物，
  否则 `blr x0` → `PC=0x0` → Atmosphere 2168-0001。
- **`common::event` 是消费型的**，一次 `set()` 只能唤醒一次 `wait()`，等多次要用 atomic 轮询。
- **UI 线程不能阻塞在 `graphics_driver->wait_for(status)`**，会死锁（present 在 swap 之后 finish，
  而 swap 要等事件泵回收 buffer）。

---

## 5. 下次上机要验证的几件事

先重新运行 `build-switch.sh` 将 `2026-12-16 22:12` 的三处改动编入 `nseka2l1.nro`（如需发布包再跑 `package-switch-release.py`），
然后连同 `patch/` 放到 `sd:/switch/nseka2l1/`，**以「应用程序」方式启动**（游戏图标上按住 R 进 hbmenu；相册模式 CPU 锁 1020MHz，性能差 1.75 倍，且 N-Gage 额外 64MB JIT 缓存仅在应用程序模式启用）。

| # | 验证点 | 看哪里 | 期望 |
|---|---|---|---|
| 1 | `22:12` 改动稳定性 | 实机运行 / OSD 退出 / 日志 | JIT 让出不饿死同优先级线程；OSD 退出应用不崩；若遇 CBase21 日志完整输出 `CBase21 uid=... stack:` |
| 2 | N-Gage 安装游戏 | 实际安装流程 + `EKA2L1.log` | 不再出现 `Unimplement system call: 0xB1!` / `integrityservices\*.log` 回滚，不触发 `App stalled 20s` |
| 3 | N-Gage 双 JIT 性能 | 实机帧率 + `Perf:` 行 | PlayServer 与 player 切换后保持流畅，`fetch`/`clr` 不再暴涨 |
| 4 | 左软键兼容模式 | 应用内长按 ＋ 菜单切换 | 《七夜》（`0xE534CAFF`）默认兼容模式，切换后立即生效并按 UID 持久化 |
| 5 | 主界面与打包目录 | 发布包解压启动 | 固件/SIS 批量安装、最近游玩排序、顶部工具栏、画面比例/音量/帧率显示全部正常 |
| 6 | 退出与切应用 | 启动器 B / 应用内退出 | 正常回主界面或 hbmenu，日志含 `Shutdown: ...` 四行；留意是否仍残留旧画面 |

**本轮（2026-11-07）重点看 Perf 行的这四段**：

```
Perf: X MIPS, R runs (avg I), F frames, wait W ms/frame, loops L busy Bms
      | run aaa ms svc bbb ms/CCC | idle ddd ms/EEE | slept fff ms/GGG
      | fetch FFF, clr CCC/XXXms pg KEEP+DROP-, imbr RRR/YYYms
      | late GGGus/HHH (>5ms III) | interp P% in T ms
```

| 现象 | 结论 | 下一步 |
|---|---|---|
| `idle` ≈ `busy` ≈ 区间长度 | guest 自己在等（定时器/信号量），CPU 再快也没用 | 比 `slept`：两者接近 = 定时器准时、guest 就是要睡；`idle` 远大于 `slept` = 唤醒迟到 |
| `late` 平均几十毫秒 | 定时器投递有问题（线程被拖住 / 宿主时钟粒度） | 查是否有线程长期持内核锁（`animation_scheduler` 的同步 GPU 回读是嫌疑） |
| `svc` ≈ `run` 且都很大 | 时间在服务端实现（IPC / 文件 / 图形同步） | 按 SVC 次数估单次耗时，再抓具体服务 |
| `svc` 小、`run` 大、`fetch` 猛涨 | 一直在重编译。看 `clr`/`pg`：`pg KEEP+DROP-` 里 DROP 大 = 换进程时翻译被大量作废 | 若 DROP 仍接近 KEEP，说明两个进程代码地址冲突严重，需要按 codeseg 范围精确作废 |
| `svc` 小、`run` 大、`fetch` 很小 | 纯执行，真到吞吐上限了 | 才轮到继续调 JIT |
| `interp` 接近 100% | 退回了 dyncom 解释器 | 看 `dynarmic fallback #N ... opcode`，补指令 |

已知性能事实（2026-11-07 实测）：

- 纯执行 **94.9 MIPS**（`avg` 跑满时间片且 `fetch 0` 的区间）；
- **翻译约 25µs / 条 guest 指令**（每基本块要跑整套 IR 优化），
  所以 11K 条指令的工作集被清一次的代价是数百毫秒；
- `armICacheInvalidate`/`armDCacheFlush` 是纯用户态指令，**不是系统调用**；
- `AddressSpace::ClearCache()` 很便宜，不碰 128MB。

日志位置：`sd:/switch/nseka2l1/EKA2L1.log`（或 SD 根目录，看 `config.yml`）。

**诊断开关**：`config.yml` 里 `log_filter` 改成 `"*:trace"` 可还原完整日志（会非常慢，
只在排查时用）；`cpu_backend: dyncom` 可切回解释器对照。

---

## 6. 待办（按优先级）

1. **重编并验证 `2026-12-16 22:12` 三处改动**：`epoc.cpp`（OSD 退出保护）、`scheduler.cpp`（JIT 让出保留时间片 + 5ms 唤醒）、`thread.cpp`（`CBase21` 栈候选转储），结合 `dist/backup-pre-re2` 继续排查 RE2 / CBase21 崩溃。
2. **实机回归 N-Gage 与左软键兼容**：确认 N-Gage 安装流程不再回滚/死锁、64MB `parked_jit_` 双 JIT 缓存在应用程序模式下正常生效；跑 `bash scripts/test-switch-softkey.sh` 及实机验证《七夜》左软键。
3. **历史遗留问题**：
   - 换应用后偶发画面残留旧应用内容（排查 `screen.cpp` `redraw()` / DSA 缓冲）；
   - 音频偶发破音（排查 underrun / 缓冲大小）；
   - 音频延迟与存档（`E:\` 盘映射）完整验证。
4. **已结案 / 已完成（不再重复投入）**：
   - ~~dynarmic 内联页表（fastmem-lite）+ 按页复用翻译~~（2026-11-07 完成）；
   - ~~N-Gage 安装卡死三根因~~（2026-11-12 ~ 11-15 修复落地）；
   - ~~guest 侧 `.ccc` 中文方框~~（2026-11-08 结案：上游安卓版官方 EKA2L1 同样无法解析 `.ccc`，保留 Switch 共享字体回退兜底）。

---

## 7. 快速自检

新机器上第一次跑之前，按顺序确认：

```bash
# 1) 工具链在
wsl -d AndroidTool -u root -- bash -lc "chroot /opt/dkp_root /opt/devkitpro/devkitA64/bin/aarch64-none-elf-g++ --version"

# 2) portlibs 齐
wsl -d AndroidTool -u root -- bash -lc "ls /opt/dkp_root/opt/devkitpro/portlibs/switch/lib | grep -E 'SDL2|EGL|GLESv2|freetype|avcodec'"

# 3) dynarmic 在（39MB，不是空目录）
wsl -d AndroidTool -u root -- bash -lc "ls '/mnt/f/switch相关项目/switch移植项目/塞班模拟器/src/external/dynarmic/CMakeLists.txt'"

# 4) 构建
wsl -d AndroidTool -u root -- bash -lc "bash '/mnt/f/switch相关项目/switch移植项目/塞班模拟器/scripts/build-switch.sh'"
```

第 4 步最后应该看到：

```
完成。把 nseka2l1.nro 放到 SD 卡：/switch/nseka2l1.nro
-rwxr-xr-x ... 41M dist/switch/nseka2l1.nro
```

---

## 8. 文档索引

| 想看什么 | 看哪里 |
|---|---|
| 完整技术细节、每个坑的来龙去脉 | `docs/Switch移植说明.md` |
| 发布版安装与操作说明 | `dist/switch/使用说明.txt` |
| N-Gage 安装卡死三根因排查与修复 | `NGAGE_INSTALL_FREEZE_ANALYSIS.md` |
| 性能优化全过程（Dyncom 11.4 MIPS 天花板 → dynarmic） | `docs/Switch移植说明.md` 7.4 / 7.5 / 7.6 |
| 卡顿、方向键、中文三个问题的分析 | 同上 7.7 / 7.8 / 7.9 |
| 2026-11-12 ~ 12-16 演进记录与备份说明 | `.workbuddy-ai/memory/2026-12-16.md` |
| 历史决策与踩坑记录 | `.workbuddy-ai/memory/2026-11-0*.md` |
| 长期结论速查 | `.workbuddy-ai/memory/MEMORY.md` |
