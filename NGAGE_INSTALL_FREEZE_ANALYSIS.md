# N-Gage 打开后安装游戏卡死问题排查报告与改造方案

生成时间：2026-11-12  
针对固件：Nokia 5320 XpressMusic (`RM-409`, `epoc93fp2`)  
取证样本：Switch 实机日志 `EKA2L1.log`、`EKA2L1_TakeThis.log` 及实机 `SYM.ROM`

---

## 一、问题现象与实机日志还原

在 Switch 上启动 N-Gage 主程序（`Games`，UID `0x20007B39`，对应 `E:\sys\bin\playserver.exe` 與 `N-Gage_20007b39`）后，选择游戏包进行安装时：

1. **第一阶段（安装立即报错回滚）**：
   `N-Gage Installer` 拉起系统 `!SISHELPER` 与 `!InstallServer` 解包安装内嵌 SIS 时，`!InstallServer` 触发未实现系统调用 `0xB1`，随后立刻进入 `CIntegrityServices::RollBackL()` 回滚并退出：
   ```text
   E /work/nseka2l1/src/emu/kernel/src/libmanager.cpp:1094 [Kernel]: Unimplement system call: 0xB1! (thread='!InstallServer' pc=0x8019E194 r0=0x502d50 r1=0x502d70 r2=0xffffffff r3=0x0)
     code: E12FFF1E EF0000AE E12FFF1E EF0000AF E12FFF1E EF0000B0 E12FFF1E EF0000B1 E12FFF1E EF0000B2 E12FFF1E EF0000B3 E12FFF1E EF0000B4 E12FFF1E EF0000B5 
   E /work/nseka2l1/src/emu/services/src/fs/files.cpp:843 [Service.EFsrv]: Trying to open a non-existent file: C:\sys\install\integrityservices\E33DA1B0C78A14.log while the open mode requires its availbility!
   ```

2. **第二阶段（模拟器主线程 `os_thread` 彻底卡死）**：
   安装失败后切回 N-Gage 界面时，模拟器线程在 `PlayServerImageConverterThread` 执行 `SVC 0x4C` (`session_send_sync`, `pc=0x8019E38C`) 期间卡死在 `state.symsys->loop()` 内部，`loops` 与 `frames` 计数完全停止增长，持续 20 秒以上触发哨兵日志：
   ```text
   I /work/nseka2l1/src/emu/sdl2/src/main.cpp:1499 [Frontend.Cmdline]: Alive: pc=0x8019E38C thr='PlayServerImageConverterThread' frames=114 draw=3534 clr=1749 disp=1631
   E /work/nseka2l1/src/emu/sdl2/src/main.cpp:3260 [Frontend.Cmdline]: App stalled 20s: frames=115 loops=1906 gl_cmds=30007 last_opcode=0x36
   E /work/nseka2l1/src/emu/sdl2/src/main.cpp:3260 [Frontend.Cmdline]: Stalled threads: PlayServer(st=5)[wait:requestSema2412496532] ... N-Gage Installer(st=5)[wait:requestSema2412496532] PlayServerImageConverterThread(st=1) ... !InstallServer(st=5)[wait:requestSema2412496532]
   ```

---

## 二、已定位的三个根因

### 根因 1：`SVC 0xB1` (`Exec::DisabledCapabilities`) 未实现，导致 `!InstallServer` 权限校验 `User::Leave(-10254)` 回滚

#### 1. 固件反汇编证据
通过对实机 `SYM.ROM` 反汇编定位：
- **`0x8019E190` (`EUSER.DLL` Exec 跳板)**：
  ```armasm
  0x8019E190: EF0000B1    SVC #0xB1
  0x8019E194: E12FFF1E    BX  lr
  ```
  在 Symbian 9.3 (`epoc93fp1` / `epoc93fp2`) 的内核执行号表中，`0xB1` 对应 `Exec::DisabledCapabilities(SCapabilitySet& aCaps)`（紧随 `0xAF = MessageSecurityInfo`、`0xB0 = CreatorSecurityInfo` 之后）。

- **`0x801B25C4` (`TCapabilitySet::SetDisabled()`) 与 `0x801B29F6` (`PlatSec::IsCapabilityEnforced(TCapability)`)**：
  - `TCapabilitySet::SetDisabled()` 直接调用 `0x8019E190` (`SVC 0xB1`)，由内核向 `r0` 指向的 8 字节 `SCapabilitySet`（即 `uint32_t[2]`）写入当前系统禁用的平台安全能力集。
  - `PlatSec::IsCapabilityEnforced(aCap)` 先在栈上分配 8 字节未初始化的 `SCapabilitySet`，调用 `SVC 0xB1` 填充后检查 `HasCapability(aCap)`；若该位为 `1`（表示该能力已被禁用/不强制检查），直接返回 `0` (`EFalse`)；若为 `0`，则继续调用未实现的 `0x8019E1A0` (`SVC 0xB5`)。

- **`0x80BCF5B6..0x80BCF61C` (`!InstallServer` 安装权限检查逻辑)**：
  ```armasm
  80BCF5B6: A918        ADD  r1, sp, #0x60       ; r1 = 0x502d70 (SIS 签名授予的 grantedCaps)
  80BCF5B8: A829        ADD  r0, sp, #0xA4       ; r0 = EXE/DLL 请求的 missingCaps
  80BCF5BA: F00C E992   BLX  TCapabilitySet::Remove(grantedCaps)
  80BCF5BE: A810        ADD  r0, sp, #0x40       ; r0 = 0x502d50 (栈上未初始化的 disabledCaps)
  80BCF5C0: F00C E982   BLX  TCapabilitySet::SetDisabled() -> 内部调用 SVC 0xB1
  80BCF5C4: A910        ADD  r1, sp, #0x40       ; r1 = disabledCaps
  80BCF5C6: A829        ADD  r0, sp, #0xA4       ; r0 = missingCaps
  80BCF5C8: F00C E98A   BLX  TCapabilitySet::Remove(disabledCaps)
  ```
  随后在 `0x80BCF5CC..0x80BCF608` 循环检查 `missingCaps` 是否仍有残留的未授权 Capability；若有，则在 `0x80BCF61A` 调用 `User::Leave(-10254)` (`KErrSecurityError`)，触发 `CIntegrityServices::RollBackL()` 试图打开尚未创建的事务日志 `C:\sys\install\integrityservices\*.log` 并终止安装。

#### 2. 为什么此前在 `libmanager.cpp` 放行 `0xAE~0xB5` 仍会失败
- [libmanager.cpp](file:///f:/switch相关项目/switch移植项目/塞班模拟器/src/emu/kernel/src/libmanager.cpp#L1120) 对 `0xAE~0xB5` 做了“不把 `r0` 改写成 `-5`”的处理，但 `SVC 0xB1` 的返回值类型是 `void`，调用方是通过输出参数 `*r0`（8 字节 `SCapabilitySet`）读取结果的。
- 因为 [svc.cpp](file:///f:/switch相关项目/switch移植项目/塞班模拟器/src/emu/kernel/src/svc.cpp#L6141-L6142) 没有实现 `0xB1`，`0x502d50` 处的 8 字节保持为栈上的随机垃圾值；同时 N-Gage 游戏的 `.ngage` 包内嵌 SIS 往往是脱壳/自签名包（`grantedCaps` 为空或不全），只有让 `Exec::DisabledCapabilities` 将 8 字节全部置为 `0xFF`（表示所有 Capability 检查均禁用，等价于 Symbian `PlatSecDisabledCaps = All`），`missingCaps.Remove(disabledCaps)` 才会清空所有缺失权限，从而顺利走完 `!InstallServer` 安装流程。

---

### 根因 2：`window_server` 定时器回调与模拟器主线程发生 `screen_mutex` / `kern->lock()` AB-BA 死锁

#### 1. 为什么 `os_thread` 会卡死在 `state.symsys->loop()` 内部
- 日志中 `App stalled 20s` 触发时，`loops` 计数（每次 `state.symsys->loop()` 返回后自增）在 20 秒内完全未变，且 `PlayServerImageConverterThread` 状态为 `st=1` (`thread_state::run`)。
- 在代码中只有 [scheduler.cpp](file:///f:/switch相关项目/switch移植项目/塞班模拟器/src/emu/kernel/src/scheduler.cpp#L126) 的 `switch_context` 会把线程设为 `thread_state::run`；若调度器进入空闲等待（`idle_event.wait()`），`oldt->state` 会先被改为 `ready(3)` 且 `crr_thread` 置空。因此 `st=1` 证明 `os_thread` 正在 `loop()` 内部执行 `PlayServerImageConverterThread` 的系统调用（`pc=0x8019E38C` 即 `SVC 0x4C` `session_send_sync`）并阻塞在宿主互斥锁上。

#### 2. AB-BA 死锁路径对比
对比内核锁 `kern->lock()` 与屏幕锁 `scr->screen_mutex` 在两个宿主线程上的加锁顺序：

- **`os_thread`（模拟器主线程）加锁顺序：`kern->lock()` $\rightarrow$ `scr->screen_mutex`**
  1. Guest 触发任何 `SVC` 时，[libmanager.cpp](file:///f:/switch相关项目/switch移植项目/塞班模拟器/src/emu/kernel/src/libmanager.cpp#L1054) `lib_manager::call_svc` 首先获取 **`kern_->lock()`**。
  2. 进入窗口服务（`!Windowserver`）处理绘图或窗口组焦点切换时：
     - [winuser.cpp](file:///f:/switch相关项目/switch移植项目/塞班模拟器/src/emu/services/src/window/classes/winuser.cpp#L1111) `redraw_msg_canvas::add_draw_command` 获取 **`scr->screen_mutex`**；
     - [screen.cpp](file:///f:/switch相关项目/switch移植项目/塞班模拟器/src/emu/services/src/window/screen.cpp#L397) `screen::fire_focus_change_callbacks` 获取 **`scr->screen_mutex`**；
     - [window.cpp](file:///f:/switch相关项目/switch移植项目/塞班模拟器/src/emu/services/src/window/window.cpp#L1726) `window_server::make_mouse_event` 获取 **`scr->screen_mutex`**。
  3. 同样地，在 [scheduler.cpp (window)](file:///f:/switch相关项目/switch移植项目/塞班模拟器/src/emu/services/src/window/scheduler.cpp#L212-L216) 的 `animation_scheduler::invoke_due_animation` 中，也是**先锁 `kern_->lock()`，再锁 `scr->screen_mutex`**。

- **`Timing thread`（`ntimer` 定时器线程）加锁顺序反了：`scr->screen_mutex` $\rightarrow$ `kern->lock()`**
  查看 [window.cpp](file:///f:/switch相关项目/switch移植项目/塞班模拟器/src/emu/services/src/window/window.cpp#L2188-L2202) 中的 `WsDeliverReportVisiblityEvent` 回调：
  ```cpp
  deliver_report_visibility_evt_ = kern->get_ntimer()->register_event("WsDeliverReportVisiblityEvent",
      [this](std::uint64_t userdata, std::uint64_t microsecs_late) {
          epoc::canvas_base *cv = reinterpret_cast<epoc::canvas_base *>(userdata);
          if (cv) {
              const std::lock_guard<std::mutex> guard(cv->scr->screen_mutex); // <--- 先锁了 screen_mutex！
              kern->lock();                                                   // <--- 再锁 kern->lock()！

              if (cv->scr->need_update_visible_regions()) {
                  cv->scr->recalculate_visible_regions();
              }

              cv->report_visiblity_change(true);
              kern->unlock();
          }
      });
  ```
  当 N-Gage 安装窗口弹出/关闭触发可见性延迟上报（`WsDeliverReportVisiblityEvent`）时，一旦 `Timing thread` 先拿到 `cv->scr->screen_mutex` 并等待 `kern->lock()`，而 `os_thread` 持有 `kern->lock()` 并在窗口操作中等待 `scr->screen_mutex`，两个线程就会**永久死锁**。
  此外，`WsDeliverReportVisiblityEvent` 在未持有 `kern->lock()` 的情况下直接访问 `cv->scr`，如果此时 `os_thread` 正在销毁该窗口（`~canvas_base()`），还会触发悬空指针访问。

---

### 根因 3（次生隐患）：内核调度器 `find_lost_ready_thread` 强行清空链表指针破坏就绪队列

在 [scheduler.cpp](file:///f:/switch相关项目/switch移植项目/塞班模拟器/src/emu/kernel/src/scheduler.cpp#L338-L341) 中：
```cpp
lost->scheduler_link.next = nullptr;
lost->scheduler_link.previous = nullptr;

queue_thread_ready(lost);
```
- 如果 `lost` 线程原本还挂在某条包含其他节点的环形链表上，直接将其 `next` / `previous` 置为 `nullptr` 而不把前后节点解链，会让同优先级其他线程的 `scheduler_link.next` 仍然指向 `lost`。
- 更严重的是，在 [scheduler.cpp](file:///f:/switch相关项目/switch移植项目/塞班模拟器/src/emu/kernel/src/scheduler.cpp#L351-L355) 时间片耗尽（`next_thread->time == 0`）分支中：
  ```cpp
  if (next_thread->scheduler_link.next != next_thread || next_thread->scheduler_link.previous != next_thread) {
      readys[next_thread->real_priority] = next_thread->scheduler_link.next;
      next_thread = next_thread->scheduler_link.next;
  }
  ```
  当某个线程的 `scheduler_link.next` 为 `nullptr` 时，`next_thread->scheduler_link.next != next_thread` 条件成立，会把 `readys[pri]` 直接赋值为 `nullptr`，而 `ready_mask` 对应位仍为 `1`，导致该优先级队列断链。

---

## 三、具体改造方向与代码修改清单

### 1. 在 [`src/emu/kernel/src/svc.cpp`](file:///f:/switch相关项目/switch移植项目/塞班模拟器/src/emu/kernel/src/svc.cpp) 实现并注册 `disabled_capabilities`

1. **在 [`src/emu/kernel/src/svc.cpp`](file:///f:/switch相关项目/switch移植项目/塞班模拟器/src/emu/kernel/src/svc.cpp#L1057)（`creator_security_info` 下方）新增实现**：
   ```cpp
   BRIDGE_FUNC(void, disabled_capabilities, eka2l1::ptr<epoc::capability_set> caps_ptr) {
       epoc::capability_set *caps = caps_ptr.get(kern->crr_process());
       if (!caps) {
           return;
       }

       // 将所有 Capability 标记为 Disabled（不强制校验），使 !InstallServer 的
       // missingCaps.Remove(disabledCaps) 清空缺失权限，且 PlatSec::IsCapabilityEnforced 返回 EFalse。
       std::memset(caps->bytes_, 0xFF, sizeof(caps->bytes_));
   }
   ```

2. **在三套 EKA2 系统调用表中补齐映射**：
   - **`svc_register_funcs_v93`**（[`src/emu/kernel/src/svc.cpp`](file:///f:/switch相关项目/switch移植项目/塞班模拟器/src/emu/kernel/src/svc.cpp#L6141)）：
     ```cpp
     BRIDGE_REGISTER(0xB0, creator_security_info),
     BRIDGE_REGISTER(0xB1, disabled_capabilities),
     ```
   - **`svc_register_funcs_v94`**（[`src/emu/kernel/src/svc.cpp`](file:///f:/switch相关项目/switch移植项目/塞班模拟器/src/emu/kernel/src/svc.cpp#L5967)）：
     ```cpp
     BRIDGE_REGISTER(0xB0, message_security_info),
     BRIDGE_REGISTER(0xB1, creator_security_info),
     BRIDGE_REGISTER(0xB2, disabled_capabilities),
     ```
   - **`svc_register_funcs_v10`**（[`src/emu/kernel/src/svc.cpp`](file:///f:/switch相关项目/switch移植项目/塞班模拟器/src/emu/kernel/src/svc.cpp#L5787)）：
     ```cpp
     BRIDGE_REGISTER(0xB1, message_security_info),
     BRIDGE_REGISTER(0xB2, creator_security_info),
     BRIDGE_REGISTER(0xB3, disabled_capabilities),
     ```

---

### 2. 修复 [`src/emu/services/src/window/window.cpp`](file:///f:/switch相关项目/switch移植项目/塞班模拟器/src/emu/services/src/window/window.cpp) 中 `WsDeliverReportVisiblityEvent` 的锁顺序与生命周期校验

将 [`src/emu/services/src/window/window.cpp`](file:///f:/switch相关项目/switch移植项目/塞班模拟器/src/emu/services/src/window/window.cpp#L2188-L2202) 改为**先锁 `kern->lock()`，再锁 `cv->scr->screen_mutex`**，并在释放 `screen_mutex` 后再 `kern->unlock()`：

```cpp
        deliver_report_visibility_evt_ = kern->get_ntimer()->register_event("WsDeliverReportVisiblityEvent",
            [this](std::uint64_t userdata, std::uint64_t microsecs_late) {
                epoc::canvas_base *cv = reinterpret_cast<epoc::canvas_base *>(userdata);
                if (cv) {
                    kern->lock();
                    if (cv->scr) {
                        const std::lock_guard<std::mutex> guard(cv->scr->screen_mutex);

                        if (cv->scr->need_update_visible_regions()) {
                            cv->scr->recalculate_visible_regions();
                        }

                        cv->report_visiblity_change(true);
                    }
                    kern->unlock();
                }
            });
```

---

### 3. 修复 [`src/emu/kernel/src/scheduler.cpp`](file:///f:/switch相关项目/switch移植项目/塞班模拟器/src/emu/kernel/src/scheduler.cpp) 链表摘除与时间片轮转判空

1. 在 [`src/emu/kernel/src/scheduler.cpp`](file:///f:/switch相关项目/switch移植项目/塞班模拟器/src/emu/kernel/src/scheduler.cpp#L338-L341) 把 `lost` 线程重新入队前，如果它原本挂在环形链表上，先将前后节点正确缝合：
   ```cpp
   if (lost->scheduler_link.next && lost->scheduler_link.previous) {
       lost->scheduler_link.next->scheduler_link.previous = lost->scheduler_link.previous;
       lost->scheduler_link.previous->scheduler_link.next = lost->scheduler_link.next;
   }
   lost->scheduler_link.next = nullptr;
   lost->scheduler_link.previous = nullptr;
   ```
2. 在 [`src/emu/kernel/src/scheduler.cpp`](file:///f:/switch相关项目/switch移植项目/塞班模拟器/src/emu/kernel/src/scheduler.cpp#L351-L355) 时间片轮转处增加非空保护：
   ```cpp
   if (next_thread->scheduler_link.next && next_thread->scheduler_link.previous
       && (next_thread->scheduler_link.next != next_thread || next_thread->scheduler_link.previous != next_thread)) {
       readys[next_thread->real_priority] = next_thread->scheduler_link.next;
       next_thread = next_thread->scheduler_link.next;
   }
   ```

---

## 四、后续验证步骤

1. 在 WSL (`AndroidTool` 发行版 `/opt/dkp_root` chroot) 中执行增量编译：
   ```bash
   wsl -d AndroidTool -u root -- bash -lc "chroot /opt/dkp_root /bin/bash -lc 'cd /work/nseka2l1 && bash scripts/build-switch.sh'"
   ```
2. 通过 MTP 将生成的 `dist/switch/nseka2l1.nro` 替换到 Switch SD 卡 `switch/nseka2l1/nseka2l1.nro`（注意先重命名旧 `.nro` 再复制，防止 MTP 静默跳过同名文件）。
3. 启动 N-Gage 安装游戏，确认：
   - `EKA2L1.log` 中不再出现 `Unimplement system call: 0xB1!` 和 `integrityservices\*.log` 回滚错误；
   - 安装进度条走完并正常返回 N-Gage 列表，不再触发 `App stalled 20s`。

