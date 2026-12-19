/*
 * Copyright (c) 2024 EKA2L1 Team.
 *
 * This file is part of EKA2L1 project.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#include <sdl2/emu_window_sdl2.h>
#include <sdl2/gl_context_sdl2.h>

#if defined(__SWITCH__)
#include <sdl2/switch_platform.h>
#include <services/window/left_softkey.h>
extern "C" int appletGetAppletType(void);
#endif

#include <csignal>
#include <exception>

#include <common/algorithm.h>
#include <common/arghandler.h>
#include <common/buffer.h>
#include <common/cvt.h>
#include <common/fileutils.h>
#include <common/log.h>
#include <common/path.h>
#include <common/pystr.h>
#include <common/sync.h>
#include <common/thread.h>
#include <common/version.h>

#include <config/app_settings.h>
#include <config/config.h>

#include <dispatch/dispatcher.h>

#include <drivers/audio/audio.h>
#include <drivers/graphics/graphics.h>
#include <drivers/input/common.h>
#include <drivers/sensor/sensor.h>

#include <kernel/kernel.h>
#include <kernel/libmanager.h>

#include <loader/mbm.h>
#include <loader/mif.h>
#include <loader/svgb.h>
#include <loader/nvg.h>
#include <lunasvg.h>
#include <package/manager.h>
#include <services/applist/applist.h>
#include <services/fbs/fbs.h>
#include <services/fbs/bitmap.h>
#include <services/init.h>
#include <services/window/screen.h>
#include <services/window/window.h>

#include <drivers/itc.h>
#include <drivers/input/common.h>

#include <system/devices.h>
#include <system/epoc.h>
#include <system/installation/rpkg.h>

#include <utils/apacmd.h>
#include <vfs/vfs.h>

#include <cpu/dyncom/arm_dyncom.h>

#if defined(__SWITCH__)
// nseka2l1：Switch 上跑的是 dynarmic，性能统计要把它那份计数器也加进来。
// 这里只做前置声明，避免把 dynarmic 那套重头文件（boost/oaknut）拖进 main.cpp。
namespace eka2l1::arm {
    std::uint64_t dynarmic_total_instructions();
    std::uint64_t dynarmic_total_runs();
    std::uint64_t dynarmic_total_interpreted();
    std::uint64_t dynarmic_total_invalidations();
    std::uint64_t dynarmic_total_code_fetches();
    std::uint64_t dynarmic_total_run_us();
    std::uint64_t dynarmic_total_svc_us();
    std::uint64_t dynarmic_total_svc_count();
    std::uint64_t dynarmic_inv_clear_count();
    std::uint64_t dynarmic_inv_range_count();
    std::uint64_t dynarmic_inv_clear_us();
    std::uint64_t dynarmic_inv_range_us();
    std::uint64_t dynarmic_code_pages_kept();
    std::uint64_t dynarmic_code_pages_dropped();
    std::uint64_t dynarmic_inv_full_count();
}

// 调度器空闲等待统计（kernel/scheduler.h 里声明，这里同样只前置声明）
namespace eka2l1::kernel {
    std::uint64_t scheduler_total_idle_wait_us();
    std::uint64_t scheduler_total_idle_waits();
    std::uint64_t scheduler_total_sleep_request_us();
    std::uint64_t scheduler_total_sleep_requests();
}
#endif

// 图形线程看门狗（drivers/src/graphics/backend/ogl/graphics_ogl.cpp）
namespace eka2l1::drivers {
    std::uint64_t ogl_debug_cmd_count();
    std::uint32_t ogl_debug_last_opcode();
    std::uint64_t ogl_debug_draw_count();
    std::uint64_t ogl_debug_clear_count();
    std::uint64_t ogl_debug_display_count();
}

// 定时器事件迟到统计（kernel/timing.h）。guest 的卡顿如果是「定时器迟到」
// 造成的，这两个数会直接显示出来，不依赖任何猜测。
namespace eka2l1 {
    std::uint64_t ntimer_total_event_late_us();
    std::uint64_t ntimer_total_event_fired();
    std::uint64_t ntimer_total_event_late_over_5ms();
}

#include <gdbstub/gdbstub.h>

#include <atomic>
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>

// 启动图（NOKIA Connecting People）用 stb_image 解码。
// 只在这个 TU 里定义实现；整个 sdl2 前端只有这里用到。
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#include <stb_image.h>

#include <cmath>
#include <ctime>

#if defined(__SWITCH__)
#include <sys/stat.h>
#endif

namespace eka2l1::sdl {
#if defined(__SWITCH__)
    /// 启动耗时打点（定义在后面，stage_two 也要用，先声明）
    static void switch_boot_mark(const char *stage);
#endif
    struct emulator_state {
        std::unique_ptr<system> symsys;
        std::unique_ptr<drivers::graphics_driver> graphics_driver;
        std::unique_ptr<drivers::audio_driver> audio_driver;
        std::unique_ptr<drivers::sensor_driver> sensor_driver;
        std::unique_ptr<config::app_settings> app_settings;
        std::unique_ptr<emu_window_sdl2> window;

        std::atomic<bool> should_emu_quit{false};
        std::atomic<bool> should_emu_pause{false};
        std::atomic<bool> stage_two_inited{false};
        std::atomic<bool> app_exited{false};

        /// 每次 launch 递增。应用退出回调会带上它启动时的代号，
        /// 代号对不上就说明是**上一个应用**迟到的退出通知 —— 必须忽略。
        ///
        /// 实机 bug：数独退出后立刻启动 Marble，数独的退出通知在 Marble 启动之后
        /// 才送到，直接把 app_exited 置真。前端于是弹出「应用已退出」并跳回主界面，
        /// 而 Marble 其实还在后台跑（画面、音乐都还在）—— 表现为「闪屏 + 背景残留」。
        std::atomic<std::uint32_t> app_launch_gen{0};

        // 图形驱动是否已创建好。注意：不能拿 graphics_event 当标志位反复 wait()，
        // common::event 在 POSIX 下是消费型的（wait() 返回后会把 is_set_ 清掉），
        // 第二次 wait() 会永久阻塞。UI 侧一律轮询这个 atomic。
        std::atomic<bool> graphics_ready{false};

        // 模拟器自己往屏幕上画过多少帧。>0 就说明 Symbian 的窗口服务器已经起来了，
        // 等待画面必须停手，否则两边同时 present 会互相覆盖。
        std::atomic<int> emu_frames{0};

        bool app_launch_from_command_line = false;

        // 当前正在运行的应用的可执行路径（UTF-8，例如 "E:\system\programs\Blaster.exe"）。
        // 「退出应用」要按这个路径在进程表里找到对应进程再 kill —— 不能盲目杀
        // 非 Z: 盘的进程，那会把系统服务一起带走。
        std::string running_app_path;

        // 「退出应用」的请求。**必须由模拟器线程执行**：遍历 kernel 进程表 +
        // process::kill 都是内核操作，UI 线程直接做会和 emulator 线程抢内核状态
        // （实机表现：OSD 里点退出就崩）。
        std::atomic<bool> request_quit_app{ false };

        // 应用退出后回收死进程（见 switch_reap_dead_processes）。
        // 同样只能在模拟器线程做。
        std::atomic<bool> request_reap_processes{ false };

        // 应用退出后让窗口服务器丢弃上一个应用的客户端（连同窗口组）。
        // 只能在模拟器线程做。
        std::atomic<bool> request_drop_window_clients{ false };

        // 请求重画一帧（OSD 用）。
        //
        // 必须是「UI 线程置位 → 模拟器线程执行」：合成一帧要读屏幕纹理和 guest 状态，
        // UI 线程直接调 draw_screen_impl 会和模拟器线程抢图形/内核状态，实机上就是
        // 一按 OSD 直接闪退。
        std::atomic<bool> request_screen_redraw{ false };

        // Preserve the frame baseline across the loading screen.
        std::atomic<int> launch_frame_base{0};

        /// 后台索引应用列表。
        ///
        /// 首次取应用列表会触发 applist 扫描 167 个 `_reg.rsc`，実机要 8 秒。
        /// 这段时间以前是**同步阻塞**在 `switch_collect_apps()` 里的 ——
        /// 玩家看到的就是「开机后黑屏/空等 8 秒」。
        ///
        /// 现在改成：UI 线程先画出主界面（列表暂时为空，显示「正在索引」），
        /// 扫描交给模拟器线程（服务是单线程的，只能由它执行），扫完再刷列表。
        std::atomic<bool> request_registry_scan{ false };
        std::atomic<bool> registry_scan_done{ false };

        /// 每完成一次注册表扫描就 +1。
        /// 主界面用它判断「列表需要重刷」——比布尔量更可靠：
        /// 安装/卸载后再扫一次也能触发刷新，而不是只刷新第一次。
        std::atomic<std::uint32_t> registry_scan_gen{ 0 };

        /// 抓一帧画面给 OSD 当半透明背景。
        ///
        /// guest 的画面在 GPU 纹理里（screen_texture），guest 自己并不往宿主缓冲区
        /// 写像素，所以 UI 线程直接读 screen_buffer_ptr() 只能拿到全黑。
        /// 必须由模拟器线程用 read_bitmap 回读一次。
        std::atomic<bool> request_frame_snapshot{ false };
        std::atomic<bool> frame_snapshot_ready{ false };
        std::vector<std::uint8_t> frame_snapshot_pixels;
        int frame_snapshot_w{ 0 };
        int frame_snapshot_h{ 0 };
        int frame_snapshot_bpp{ 0 };

        /// 只清屏、不丢客户端。启动新应用后要先清一次：上一个应用的像素还留在
        /// guest 屏幕缓冲区里，新应用只画自己的窗口区域，其余部分会露出旧画面
        /// （实机截图：数独的菜单叠在弹珠游戏的木纹背景上）。
        std::atomic<bool> request_clear_screen{ false };

        /// 由模拟器线程安全执行应用启动（避免和 symsys->loop() 并发抢内核锁）。
        std::atomic<bool> request_launch_app{ false };
        std::atomic<bool> launch_app_done{ false };
        std::atomic<bool> launch_app_result{ false };
        std::uint32_t request_launch_uid{ 0 };
        std::string request_launch_path;
        int request_launch_drive{ 0 };

        /// 输入事件队列：UI 线程只入队，**投递由模拟器线程做**。
        ///
        /// 窗口服务器的 queue_input_from_driver() 会直接走进 guest 窗口/内核对象，
        /// UI 线程同步调用时一旦和模拟器线程撞锁，就是整机假死
        /// （实机：按左软键 L 之后日志戛然而止，Perf/Alive 全停）。
        std::mutex input_queue_mutex;
        std::vector<drivers::input_event> input_queue;
        std::atomic<bool> input_pending{ false };

        /// 最近一次按键入队的时间（诊断输入延迟用）
        std::atomic<std::uint32_t> last_input_ms{ 0 };

        /// 当前运行应用的 uid（用来按应用保存旋转角度）
        std::atomic<std::uint32_t> running_app_uid{ 0 };

        common::event graphics_event;
        common::event init_event;
        common::event pause_event;
        common::event kill_event;

        config::state conf;
        window_server *winserv = nullptr;
        std::mutex lockdown;
        std::size_t sys_reset_cbh = 0;

        int present_status = 0;
        // UI 界面共用的异步 present 完成标志（绝对不能放在各界面函数的栈上：
        // 界面退出时上一帧 present 可能还在 graphics_driver_thread 队列里，
        // 后台线程写 *status = 0 会直接写坏下一层界面的栈变量或返回地址）。
        int ui_present_status = 0;
        std::atomic<int> host_rotation{0};

        // UI 线程专用的全屏纹理：**整个进程只建一次，各界面反复用**。
        //
        // 为什么不能每个界面 create/destroy：
        // drivers::create_bitmap / destroy_bitmap 走的是 send_sync_command ——
        // 同步命令，UI 线程会阻塞等图形线程处理完。而图形线程此刻可能正卡在
        // eglSwapBuffers 等合成器回收 buffer，合成器又只在主线程泵事件时才跑
        // → 直接死锁（表现：打开系统菜单 / 选完固件按 A 后卡死或闪退）。
        // 这和「UI 线程不能阻塞 wait_for」是同一类坑。
        drivers::handle ui_texture = 0;
        int ui_texture_w = 0;
        int ui_texture_h = 0;
        std::atomic<bool> numeric_keypad_as_dpad{false};
        std::atomic<bool> show_osd_requested{false};

        std::atomic<bool> osd_visible{false};
        std::mutex osd_mutex;
        std::vector<uint8_t> osd_pixels;
        int osd_w = 0, osd_h = 0;
        bool osd_texture_dirty = false;
        drivers::handle osd_texture = 0;

        std::atomic<bool> stretch_to_fill{false};
        std::atomic<bool> show_fps_overlay{false};

        // 帧率角标纹理：同样在启动时预建，运行时只通过 update_bitmap 更新像素
        drivers::handle fps_texture = 0;
        int fps_w = 0, fps_h = 0;
        std::vector<uint8_t> fps_pixels;
        std::mutex fps_mutex;
        std::atomic<bool> fps_texture_dirty{false};
        std::uint32_t fps_last_sample_ms = 0;
        int fps_last_frames = 0;
        int fps_current = 0;

        void stage_one();
        bool stage_two();
        void on_system_reset(system *the_sys);
        void register_draw_callback();

        /** Call after the first device is installed when startup() was skipped (no device at boot). */
        void bootstrap_system_with_device();
    };

    void emulator_state::stage_one() {
        log::setup_log(nullptr);

#if !defined(__SWITCH__)
        // Switch 上 stdout 是调试控制台（通常没接 nxlink），每行一次写系统调用，
        // 纯属浪费；日志只留文件。
        log::toggle_console();
#endif

        conf.deserialize();

#if defined(__SWITCH__)
        // 这个构建没有定义 BUILD_FOR_USER，config 里的默认 log_filter 会落到
        // "*:trace"（全开）。Switch 上日志写 SD 卡，一次应用启动能刷出上万行，
        // 光落盘就得好几秒 —— 换成轻量预设。想还原完整日志就在 config.yml 里
        // 显式写 log_filter: "*:trace"。
        if (conf.log_filter.empty()
            || (conf.log_filter == eka2l1::LOG_FILTER_DEBUG_PRESET)
            || (conf.log_filter == eka2l1::LOG_FILTER_NORMAL_USE_PRESET)) {
            conf.log_filter = eka2l1::LOG_FILTER_SWITCH_PRESET;
        }
#endif

        if (log::filterings) {
            log::filterings->parse_filter_string(conf.log_filter);
            LOG_INFO(FRONTEND_CMDLINE, "Log filter: {}", conf.log_filter);
        }

        if (conf.keybinds.keybinds.empty()) {
            auto add_key = [this](std::uint32_t sdl_keycode, std::uint32_t target_scancode) {
                config::keybind kb;
                kb.source.type = config::KEYBIND_TYPE_KEY;
                kb.source.data.keycode = sdl_keycode;
                kb.target = target_scancode;
                conf.keybinds.keybinds.push_back(kb);
            };

            add_key(SDLK_UP, epoc::std_key_up_arrow);
            add_key(SDLK_DOWN, epoc::std_key_down_arrow);
            add_key(SDLK_LEFT, epoc::std_key_left_arrow);
            add_key(SDLK_RIGHT, epoc::std_key_right_arrow);
            add_key(SDLK_RETURN, epoc::std_key_device_3);     // Enter = OK/Select
            add_key(SDLK_F1, epoc::std_key_device_0);         // F1 = Left Softkey
            add_key(SDLK_F2, epoc::std_key_device_1);         // F2 = Right Softkey
            add_key(SDLK_F3, epoc::std_key_application_0);    // F3 = Green/Call
            add_key(SDLK_F4, epoc::std_key_application_1);    // F4 = Red/End
            add_key(SDLK_BACKSPACE, epoc::std_key_backspace);
            add_key(SDLK_SPACE, epoc::std_key_space);
            add_key(SDLK_0, '0');
            add_key(SDLK_1, '1');
            add_key(SDLK_2, '2');
            add_key(SDLK_3, '3');
            add_key(SDLK_4, '4');
            add_key(SDLK_5, '5');
            add_key(SDLK_6, '6');
            add_key(SDLK_7, '7');
            add_key(SDLK_8, '8');
            add_key(SDLK_9, '9');
            // 注意：**不要**同时给小键盘的 KP_EQUALS / KP_MINUS 绑同一个目标码。
            // init_key_mappings() 里每加一条都会先 delete_key_mapping(target)，
            // 同一目标只能存在一个来源 —— 后来的会把前面的删掉，结果主键盘的
            // '=' / '-' 反而查不到（实机：ZL/ZR 完全没反应）。
            add_key(SDLK_EQUALS, epoc::std_key_nkp_asterisk);
            add_key(SDLK_MINUS, epoc::std_key_hash);
            add_key(SDLK_ESCAPE, epoc::std_key_no);           // Esc = Red/End key

            LOG_INFO(FRONTEND_CMDLINE, "Default keyboard bindings created ({} bindings)", conf.keybinds.keybinds.size());
        }

        // 修正 / 补齐 * 和 # 的绑定。
        //
        // 老默认表里 `SDLK_EQUALS -> '*'` 写的是 ASCII 42，不是 Symbian 的
        // EStdKeyNkpAsterisk(0x85)；窗口服务器的映射表查不到目标码就直接丢键，
        // 实机表现就是「星号键完全没反应」。这里无条件覆盖一次，老配置也能修好。
        {
            auto force_key = [this](std::uint32_t sdl_keycode, std::uint32_t target) {
                for (auto &kb : conf.keybinds.keybinds) {
                    if ((kb.source.type == config::KEYBIND_TYPE_KEY)
                        && (kb.source.data.keycode == sdl_keycode)) {
                        kb.target = target;
                        return;
                    }
                }

                config::keybind kb;
                kb.source.type = config::KEYBIND_TYPE_KEY;
                kb.source.data.keycode = sdl_keycode;
                kb.target = target;
                conf.keybinds.keybinds.push_back(kb);
            };

            // 老配置文件里可能有 KP_EQUALS / KP_MINUS 绑到同一目标 ——
            // 它们会把主键顶掉，这里先清掉。
            conf.keybinds.keybinds.erase(
                std::remove_if(conf.keybinds.keybinds.begin(), conf.keybinds.keybinds.end(),
                    [](const config::keybind &kb) {
                        if (kb.source.type != config::KEYBIND_TYPE_KEY) {
                            return false;
                        }

                        const std::uint32_t code = kb.source.data.keycode;
                        return (code == SDLK_KP_EQUALS) || (code == SDLK_KP_MINUS);
                    }),
                conf.keybinds.keybinds.end());

            force_key(SDLK_EQUALS, epoc::std_key_nkp_asterisk);
            force_key(SDLK_MINUS, epoc::std_key_hash);

            LOG_INFO(FRONTEND_CMDLINE, "Keybinds: '*' -> 0x{:X}, '#' -> 0x{:X} (ensured)",
                static_cast<unsigned>(epoc::std_key_nkp_asterisk),
                static_cast<unsigned>(epoc::std_key_hash));
        }

        LOG_INFO(FRONTEND_CMDLINE, "EKA2L1 SDL2 frontend v0.0.1 ({}-{})", GIT_BRANCH, GIT_COMMIT_HASH);

        // 排查「实际启动的是哪一份 nro」：SD 卡上常同时存在好几份，
        // hbmenu 的快捷方式很可能指向旧的那份。
        //
        // 注意不能用 __DATE__/__TIME__：ccache 会复用目标文件，时间戳是旧的
        // （实测 19:xx 的构建仍然打印 15:55:54）。这里用**手工递增的版本号**，
        // 每次发布 nro 前 +1，才是最可靠的版本依据。
        LOG_INFO(FRONTEND_CMDLINE, "Build: nseka2l1-r7 ({})", __DATE__);
        app_settings = std::make_unique<config::app_settings>(&conf);

        system_create_components comp;
        comp.audio_ = nullptr;
        comp.graphics_ = nullptr;
        comp.conf_ = &conf;
        comp.settings_ = app_settings.get();

        symsys = std::make_unique<eka2l1::system>(comp);

        device_manager *dvcmngr = symsys->get_device_manager();

        if (dvcmngr->total() > 0) {
            symsys->startup();

            if (conf.enable_gdbstub) {
                symsys->get_gdb_stub()->set_server_port(conf.gdb_port);
            }

            if (!symsys->set_device(conf.device)) {
                LOG_ERROR(FRONTEND_CMDLINE, "Failed to set device index {}, falling back to 0", conf.device);
                conf.device = 0;
                symsys->set_device(0);
            }

            symsys->mount(drive_c, drive_media::physical, add_path(conf.storage, "/drives/c/"), io_attrib_internal);
            symsys->mount(drive_d, drive_media::physical, add_path(conf.storage, "/drives/d/"), io_attrib_internal);
            symsys->mount(drive_e, drive_media::physical, add_path(conf.storage, "/drives/e/"), io_attrib_removeable);

            on_system_reset(symsys.get());
        }

        sys_reset_cbh = symsys->add_system_reset_callback([this](system *the_sys) {
            on_system_reset(the_sys);
        });

        stage_two_inited = false;
    }

    void emulator_state::bootstrap_system_with_device() {
        if (symsys->get_kernel_system()) {
            return;
        }

        symsys->startup();

        if (conf.enable_gdbstub) {
            symsys->get_gdb_stub()->set_server_port(conf.gdb_port);
        }

        if (!symsys->set_device(conf.device)) {
            LOG_ERROR(FRONTEND_CMDLINE, "Failed to set device index {}, falling back to 0", conf.device);
            conf.device = 0;
            symsys->set_device(0);
        }

        symsys->mount(drive_c, drive_media::physical, add_path(conf.storage, "/drives/c/"), io_attrib_internal);
        symsys->mount(drive_d, drive_media::physical, add_path(conf.storage, "/drives/d/"), io_attrib_internal);
        symsys->mount(drive_e, drive_media::physical, add_path(conf.storage, "/drives/e/"), io_attrib_removeable);

        on_system_reset(symsys.get());
    }

    bool emulator_state::stage_two() {
        if (!stage_two_inited) {
            device_manager *dvcmngr = symsys->get_device_manager();
            device *dvc = dvcmngr->get_current();

            if (!dvc) {
                LOG_ERROR(FRONTEND_CMDLINE, "No current device available. Stage two aborted.");
                return false;
            }

            LOG_INFO(FRONTEND_CMDLINE, "Device: {} ({})", dvc->model, dvc->firmware_code);

            symsys->mount(drive_z, drive_media::rom,
                add_path(conf.storage, "/drives/z/"), io_attrib_internal | io_attrib_write_protected);

            drivers::player_type player_be = drivers::player_type_tsf;
            if (conf.midi_backend == config::MIDI_BACKEND_MINIBAE)
                player_be = drivers::player_type_minibae;

            audio_driver = drivers::make_audio_driver(drivers::audio_driver_backend::cubeb,
                conf.audio_master_volume, player_be);

            if (audio_driver) {
                audio_driver->set_bank_path(drivers::MIDI_BANK_TYPE_HSB, conf.hsb_bank_path);
                audio_driver->set_bank_path(drivers::MIDI_BANK_TYPE_SF2, conf.sf2_bank_path);
            }

            symsys->set_audio_driver(audio_driver.get());

#if defined(__SWITCH__)
            switch_boot_mark("stage_two: audio driver ready");
#endif

            sensor_driver = drivers::sensor_driver::instantiate();
            symsys->set_sensor_driver(sensor_driver.get());

#if defined(__SWITCH__)
            switch_boot_mark("stage_two: sensor ready");
#endif

            symsys->initialize_user_parties();

#if defined(__SWITCH__)
            switch_boot_mark("stage_two: audio/sensor/user-parties ready");
#endif

            if (!conf.svg_icon_cache_reset) {
                // 原来写的是 Windows 分隔符 "cache\\"，在 Switch/POSIX 上会变成一个
                // 名字里带反斜杠的目录，这里统一用平台无关的相对路径
                common::delete_folder("cache");
                conf.svg_icon_cache_reset = true;
                conf.serialize(false);
            }

            std::vector<std::tuple<std::u16string, std::string, epocver>> dlls_need_to_copy = {
                { u"Z:\\sys\\bin\\goommonitor.dll", "patch\\goommonitor_general.dll", epocver::epoc94 },
                { u"Z:\\sys\\bin\\avkonfep.dll", "patch\\avkonfep_general.dll", epocver::epoc93fp1 }
            };

            io_system *io = symsys->get_io_system();

            for (auto &[org_path, patch_path, ver_required] : dlls_need_to_copy) {
                if (symsys->get_symbian_version_use() < ver_required)
                    continue;

                auto where_to_copy = io->get_raw_path(org_path);
                if (where_to_copy.has_value()) {
                    std::string dest = common::ucs2_to_utf8(where_to_copy.value());
                    std::string backup = dest + ".bak";

                    // 目标已经是打过补丁的那份就跳过。
                    //
                    // 之前每次开机都无条件 copy（overwrite=true）：这两个 DLL 在
                    // Switch 的 FAT 上要几百毫秒，纯属重复劳动。
                    // `*.bak` 存在 = 原始文件已备份过 = 已经打过补丁。
                    if (common::exists(dest) && common::exists(backup)) {
                        continue;
                    }

                    if (common::exists(dest) && !common::exists(backup))
                        common::move_file(dest, backup);
                    common::copy_file(patch_path, dest, true);
                }
            }

#if defined(__SWITCH__)
            switch_boot_mark("stage_two: dll patch done");
            switch_boot_mark("stage_two: device/drivers ready");
#endif

            // 包注册表（SIS）**不在开机路径上加载**。
            //
            // 实测这一句占 2.5 秒，而主界面只依赖 applist（应用列表），
            // 完全用不到 SIS 包注册表 —— 卸载/安装时才需要。
            // 现在改到「后台扫描完成之后」再做，开机首帧能提前 2.5 秒。
            // 需要它的路径（安装/卸载/refresh_launcher_registries）都会自行加载。

#if defined(__SWITCH__)
            switch_boot_mark("stage_two: registries deferred");
#endif

#if defined(__SWITCH__)
            switch_boot_mark("stage_two: done");
#endif

            stage_two_inited = true;
        }

        return true;
    }

    void emulator_state::on_system_reset(system *the_sys) {
        winserv = reinterpret_cast<window_server *>(the_sys->get_kernel_system()->get_by_name<service::server>(
            get_winserv_name_by_epocver(symsys->get_symbian_version_use())));

        if (stage_two_inited) {
            register_draw_callback();
            symsys->initialize_user_parties();
        }
    }

    // 累计「等上一帧 present 完成」的毫秒数与帧数。
    // 游戏内 MIPS 低但 interp 是 0% 时，看这两个数就能判断是不是被 present 串行化卡住。
    static std::atomic<std::uint64_t> g_present_wait_ms{ 0 };
    static std::atomic<std::uint64_t> g_present_frames{ 0 };

    // emulator 线程主循环的调用次数与耗时，用来区分「空转等」和「卡在 loop() 里」。
    static std::atomic<std::uint64_t> g_loop_count{ 0 };
    static std::atomic<std::uint64_t> g_loop_busy_us{ 0 };

    static void draw_screen_impl(emulator_state *state, epoc::screen *scr, const bool is_dsa);

    /// 结束当前前台应用。**只能在模拟器线程调用**（见 request_quit_app 的注释）
    static void switch_terminate_running_app(emulator_state &state);

    /// 回收已经退出、线程也退干净的进程对象。**只能在模拟器线程调用**
    static void switch_reap_dead_processes(emulator_state &state);

    static void draw_screen_callback(void *userdata, epoc::screen *scr, const bool is_dsa) {
        emulator_state *state = reinterpret_cast<emulator_state *>(userdata);
        if (!state || !state->graphics_driver) {
            return;
        }

        // 标记「模拟器已经开始自己画了」，等待画面据此让出屏幕
        state->emu_frames.fetch_add(1, std::memory_order_relaxed);

        try {
            draw_screen_impl(state, scr, is_dsa);
        } catch (const std::exception &e) {
            LOG_ERROR(FRONTEND_CMDLINE, "draw_screen_callback exception: {}", e.what());
        }
    }

#ifdef __SWITCH__
    static void switch_render_fps_overlay(emulator_state &state, int fps);
#endif

    static void draw_screen_impl(emulator_state *state, epoc::screen *scr, const bool is_dsa) {
        // 量一下「等上一帧 present 完成」占了多少时间。
        // 游戏内 MIPS 很低但 interp 又是 0% 时，多半是 guest 在等 present，
        // 而不是 CPU 不够 —— 这个数能直接区分两种情况。
        const std::uint32_t present_wait_begin = SDL_GetTicks();

        state->graphics_driver->wait_for(&state->present_status);

        g_present_wait_ms.fetch_add(SDL_GetTicks() - present_wait_begin, std::memory_order_relaxed);
        g_present_frames.fetch_add(1, std::memory_order_relaxed);

        const int total_rotation = (scr->ui_rotation + state->host_rotation.load()) % 360;

        drivers::graphics_command_builder builder;

        const auto window_width = state->window->window_fb_size().x;
        const auto window_height = state->window->window_fb_size().y;

        eka2l1::vec2 swapchain_size(window_width, window_height);
        builder.set_swapchain_size(swapchain_size);
        builder.backup_state();

        builder.set_feature(drivers::graphics_feature::cull, false);
        builder.set_feature(drivers::graphics_feature::depth_test, false);
        builder.set_feature(drivers::graphics_feature::blend, false);
        builder.set_feature(drivers::graphics_feature::stencil_test, false);
        builder.set_feature(drivers::graphics_feature::clipping, false);

        eka2l1::rect viewport;
        viewport.size = swapchain_size;
        builder.set_viewport(viewport);

        builder.clear({ 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f }, drivers::draw_buffer_bit_color_buffer);

        auto &crr_mode = scr->current_mode();

        // Compute native scale factor using only scr->ui_rotation (what Symbian knows about).
        // host_rotation must NOT affect the internal texture size, or the stride will mismatch.
        eka2l1::vec2 native_size = crr_mode.size;
        if ((scr->ui_rotation % 180) != 0) {
            std::swap(native_size.x, native_size.y);
        }
        float native_mult = static_cast<float>(window_width) / native_size.x;
        if (native_size.y * native_mult > swapchain_size.y) {
            native_mult = static_cast<float>(swapchain_size.y) / native_size.y;
        }
        scr->set_native_scale_factor(state->graphics_driver.get(), native_mult, native_mult);

        // Compute display rect using total_rotation (ui_rotation + host_rotation)
        eka2l1::vec2 size = crr_mode.size;
        if ((total_rotation % 180) != 0) {
            std::swap(size.x, size.y);
        }

        float mult_x = static_cast<float>(window_width) / size.x;
        float mult_y = mult_x;
        float width = size.x * mult_x;
        float height = size.y * mult_y;

        if (height > swapchain_size.y) {
            height = swapchain_size.y;
            mult_x = mult_y = height / size.y;
            width = size.x * mult_y;
        }

        if (state->stretch_to_fill.load(std::memory_order_relaxed)) {
            width = static_cast<float>(swapchain_size.x);
            height = static_cast<float>(swapchain_size.y);
        }

        std::uint32_t x = (swapchain_size.x - static_cast<std::uint32_t>(width)) / 2;
        std::uint32_t y = (swapchain_size.y - static_cast<std::uint32_t>(height)) / 2;

        scr->absolute_pos.x = static_cast<int>(x);
        scr->absolute_pos.y = static_cast<int>(y);

        eka2l1::rect dest;
        dest.top = eka2l1::vec2(x, y);
        dest.size = eka2l1::vec2(static_cast<int>(width), static_cast<int>(height));

        eka2l1::rect src;
        src.size = crr_mode.size;
        src.size *= scr->display_scale_factor;

        drivers::advance_draw_pos_around_origin(dest, total_rotation);
        if (total_rotation % 180 != 0) {
            std::swap(dest.size.x, dest.size.y);
        }

        builder.set_texture_filter(scr->screen_texture, true, drivers::filter_option::linear);
        builder.set_texture_filter(scr->screen_texture, false, drivers::filter_option::linear);

        builder.draw_bitmap(scr->screen_texture, 0, dest, src, eka2l1::vec2(0, 0),
            static_cast<float>(total_rotation), 0);

        if (state->osd_visible.load() && state->osd_texture != 0) {
            builder.set_feature(drivers::graphics_feature::blend, true);
            builder.blend_formula(
                drivers::blend_equation::add, drivers::blend_equation::add,
                drivers::blend_factor::frag_out_alpha, drivers::blend_factor::one_minus_frag_out_alpha,
                drivers::blend_factor::one, drivers::blend_factor::one_minus_frag_out_alpha);

            {
                const std::lock_guard<std::mutex> guard(state->osd_mutex);
                if (state->osd_texture_dirty) {
                    builder.update_bitmap(state->osd_texture,
                        reinterpret_cast<const char *>(state->osd_pixels.data()),
                        state->osd_pixels.size(),
                        eka2l1::vec2(0, 0),
                        eka2l1::vec2(state->osd_w, state->osd_h));
                    state->osd_texture_dirty = false;
                }
            }

            eka2l1::rect osd_dest;
            osd_dest.top = eka2l1::vec2(
                (window_width - state->osd_w) / 2,
                (window_height - state->osd_h) / 2);
            osd_dest.size = eka2l1::vec2(state->osd_w, state->osd_h);

            eka2l1::rect osd_src;
            osd_src.size = eka2l1::vec2(state->osd_w, state->osd_h);

            builder.draw_bitmap(state->osd_texture, 0, osd_dest, osd_src);
            builder.set_feature(drivers::graphics_feature::blend, false);
        }

#ifdef __SWITCH__
        if (state->show_fps_overlay.load(std::memory_order_relaxed) && state->fps_texture != 0) {
            const std::uint32_t now_ms = SDL_GetTicks();
            const int cur_frames = state->emu_frames.load(std::memory_order_relaxed);
            if (state->fps_last_sample_ms == 0) {
                state->fps_last_sample_ms = now_ms;
                state->fps_last_frames = cur_frames;
                switch_render_fps_overlay(*state, state->fps_current);
            } else if (now_ms - state->fps_last_sample_ms >= 500) {
                const std::uint32_t elapsed = std::max<std::uint32_t>(1, now_ms - state->fps_last_sample_ms);
                const int fps = static_cast<int>((static_cast<std::int64_t>(cur_frames - state->fps_last_frames) * 1000) / elapsed);
                state->fps_last_sample_ms = now_ms;
                state->fps_last_frames = cur_frames;
                if (fps != state->fps_current) {
                    state->fps_current = std::max(0, fps);
                    switch_render_fps_overlay(*state, state->fps_current);
                }
            }

            builder.set_feature(drivers::graphics_feature::blend, true);
            builder.blend_formula(
                drivers::blend_equation::add, drivers::blend_equation::add,
                drivers::blend_factor::frag_out_alpha, drivers::blend_factor::one_minus_frag_out_alpha,
                drivers::blend_factor::one, drivers::blend_factor::one_minus_frag_out_alpha);

            {
                const std::lock_guard<std::mutex> guard(state->fps_mutex);
                if (state->fps_texture_dirty.exchange(false)) {
                    builder.update_bitmap(state->fps_texture,
                        reinterpret_cast<const char *>(state->fps_pixels.data()),
                        state->fps_pixels.size(),
                        eka2l1::vec2(0, 0),
                        eka2l1::vec2(state->fps_w, state->fps_h));
                }
            }

            eka2l1::rect fps_dest;
            fps_dest.top = eka2l1::vec2(12, 12);
            fps_dest.size = eka2l1::vec2(state->fps_w, state->fps_h);

            eka2l1::rect fps_src;
            fps_src.size = eka2l1::vec2(state->fps_w, state->fps_h);

            builder.draw_bitmap(state->fps_texture, 0, fps_dest, fps_src);
            builder.set_feature(drivers::graphics_feature::blend, false);
        }
#endif

        builder.load_backup_state();

        state->present_status = -100;
        builder.present(&state->present_status);

        drivers::command_list retrieved = builder.retrieve_command_list();
        state->graphics_driver->submit_command_list(retrieved);
    }

    void emulator_state::register_draw_callback() {
        if (!winserv)
            return;

        epoc::screen *screens = winserv->get_screens();
        while (screens) {
            screens->add_screen_redraw_callback(this, draw_screen_callback);
            screens = screens->next;
        }
    }

    // Input helpers

    static drivers::input_event make_mouse_event_driver(float x, float y, float z, int button, int action, int mouse_id) {
        drivers::input_event evt;
        evt.type_ = drivers::input_event_type::touch;
        evt.mouse_.raw_screen_pos_ = false;
        evt.mouse_.pos_x_ = static_cast<int>(x);
        evt.mouse_.pos_y_ = static_cast<int>(y);
        evt.mouse_.pos_z_ = static_cast<int>(z);
        evt.mouse_.mouse_id = static_cast<std::uint32_t>(mouse_id);
        evt.mouse_.button_ = static_cast<drivers::mouse_button>(button);
        evt.mouse_.action_ = static_cast<drivers::mouse_action>(action);
        return evt;
    }

    static drivers::input_event make_key_event_driver(int key, drivers::key_state state) {
        drivers::input_event evt;
        evt.type_ = drivers::input_event_type::key;
        evt.key_.state_ = state;
        evt.key_.code_ = key;
        return evt;
    }

    void on_mouse_evt(void *userdata, vec3 pos, int button, int action, int mouse_id) {
        auto *emu = reinterpret_cast<emulator_state *>(userdata);
        const float scale = emu->symsys->get_config()->ui_scale;
        auto evt = make_mouse_event_driver(
            static_cast<float>(pos.x) / scale,
            static_cast<float>(pos.y) / scale,
            static_cast<float>(pos.z) / scale,
            button, action, mouse_id);

        const std::lock_guard<std::mutex> guard(emu->lockdown);
        if (emu->winserv)
            emu->winserv->queue_input_from_driver(evt);
    }

    static std::uint32_t remap_arrow_for_rotation(std::uint32_t key, int rotation) {
        if (rotation == 0)
            return key;

        // Map: physical key → game direction after clockwise rotation
        //  90°: Right→Up, Left→Down, Up→Left, Down→Right
        // 180°: Up→Down, Down→Up, Left→Right, Right→Left
        // 270°: Right→Down, Left→Up, Up→Right, Down→Left
        static const std::uint32_t table[3][4] = {
            // 90°:  Up→Left,    Down→Right,  Left→Down,   Right→Up
            { SDLK_LEFT, SDLK_RIGHT, SDLK_DOWN, SDLK_UP },
            // 180°: Up→Down,    Down→Up,     Left→Right,  Right→Left
            { SDLK_DOWN, SDLK_UP, SDLK_RIGHT, SDLK_LEFT },
            // 270°: Up→Right,   Down→Left,   Left→Up,     Right→Down
            { SDLK_RIGHT, SDLK_LEFT, SDLK_UP, SDLK_DOWN },
        };

        int idx = -1;
        switch (key) {
        case SDLK_UP:    idx = 0; break;
        case SDLK_DOWN:  idx = 1; break;
        case SDLK_LEFT:  idx = 2; break;
        case SDLK_RIGHT: idx = 3; break;
        default: return key;
        }

        return table[(rotation / 90) - 1][idx];
    }

    static std::uint32_t remap_numeric_keypad_to_dpad(std::uint32_t key) {
        switch (key) {
        case SDLK_2:
        case SDLK_KP_2:
            return SDLK_UP;
        case SDLK_4:
        case SDLK_KP_4:
            return SDLK_LEFT;
        case SDLK_6:
        case SDLK_KP_6:
            return SDLK_RIGHT;
        case SDLK_8:
        case SDLK_KP_8:
            return SDLK_DOWN;
        default:
            return key;
        }
    }

    // Gamepad-to-keyboard tools often expose =/- but not * / # (Symbian numpad keys).
    static std::optional<std::uint32_t> symbian_scancode_for_equals_minus(std::uint32_t key) {
        switch (key) {
        case SDLK_EQUALS:
        case SDLK_KP_EQUALS:
            return static_cast<std::uint32_t>('*');
        case SDLK_MINUS:
        case SDLK_KP_MINUS:
            return static_cast<std::uint32_t>(epoc::std_key_hash);
        default:
            return std::nullopt;
        }
    }

    static void queue_symbian_key_event(emulator_state *emu, std::uint32_t scancode, drivers::key_state state) {
        drivers::input_event evt;
        evt.type_ = drivers::input_event_type::key_raw;
        evt.key_.state_ = state;
        evt.key_.code_ = static_cast<int>(scancode);

        const std::lock_guard<std::mutex> guard(emu->lockdown);
        if (emu->winserv)
            emu->winserv->queue_input_from_driver(evt);
    }

    // ── ＋ / － 的和弦状态 ────────────────────────────────────────────────
    //
    // 按用户要求，＋ = 数字 9、－ = 数字 7（应用内的手机键盘布局）。
    // 但快捷菜单还得有个入口，所以用**和弦**：＋ 和 － 同时按住 = 打开菜单。
    // 单个按下照常给 guest 发 9 / 7。
    static std::atomic<bool> g_plus_held{ false };
    static std::atomic<bool> g_minus_held{ false };

    // 记录两个键各自按下的时刻（只用于长按判定）
    static std::atomic<std::uint32_t> g_plus_pressed_at{ 0 };
    static std::atomic<std::uint32_t> g_minus_pressed_at{ 0 };

    // 长按 ＋ 打开快捷菜单：按住 700ms 触发一次，松开后才能再次触发。
    //
    // 原来是「＋ 和 － 同按」的和弦，实机上太容易误触：先按 － 再按 ＋ 相隔
    // 不到 300ms 就会被判成和弦，菜单弹出来后应用看起来就像卡死。
    static constexpr std::uint32_t OSD_LONG_PRESS_MS = 700;
    static std::atomic<bool> g_osd_long_press_fired{ false };

    /// OSD 打开时清一下，避免松开事件被 OSD 的模态循环吃掉后状态卡住
    static void reset_plus_minus_chord() {
        g_plus_held.store(false);
        g_minus_held.store(false);
        g_plus_pressed_at.store(0);
        g_minus_pressed_at.store(0);
        g_osd_long_press_fired.store(false);
    }

    /// 主循环每帧调一次：＋ 按住够久就请求打开快捷菜单
    ///
    /// **窗口必须是有界的**（700~1500ms）。之前只看「按住超过 700ms」：
    /// 一旦 ＋ 的松开事件被别处吃掉，标志位就一直为真，几十秒后随便按任何键
    /// 都会突然弹出菜单（实机：按 L 左软键时突然弹 OSD，看起来就是按 L 卡死）。
    static bool switch_osd_long_press_ready(emulator_state &state) {
        if (!g_plus_held.load()) {
            return false;
        }

        // 物理校验：按下/松开事件会被模态界面吃掉，留下「一直按着」的假状态。
        // 这里直接问手柄 —— 没真的按着 ＋ 就把状态清掉，避免之后任何一次按键
        // 触发菜单（实机：按 L 左软键时突然弹出快捷菜单）。
        if (!state.window || !state.window->is_button_down(SDL_CONTROLLER_BUTTON_START)) {
            reset_plus_minus_chord();
            return false;
        }

        const std::uint32_t at = g_plus_pressed_at.load();
        if (at == 0) {
            return false;
        }

        const std::uint32_t held_ms = SDL_GetTicks() - at;
        if ((held_ms < OSD_LONG_PRESS_MS) || (held_ms > 1500)) {
            return false;
        }

        // 一次按住只触发一次
        return !g_osd_long_press_fired.exchange(true);
    }

    static void log_osd_long_press() {
        LOG_INFO(FRONTEND_CMDLINE, "OSD: long press + opens quick menu");
    }

    /// 十字键在 Symbian 里既是方向键、也是 2/4/6/8（S60 很多列表两套都认）
    static std::uint32_t arrow_to_numpad(const std::uint32_t key) {
        switch (key) {
        case SDLK_UP:
            return SDLK_2;
        case SDLK_DOWN:
            return SDLK_8;
        case SDLK_LEFT:
            return SDLK_4;
        case SDLK_RIGHT:
            return SDLK_6;
        default:
            return SDLK_UNKNOWN;
        }
    }

    /// 把输入事件塞进队列。**绝不能在 UI 线程直接调 winserv**：
    /// queue_input_from_driver() 会进 guest 窗口/内核，和模拟器线程撞锁就是整机假死。
    /// 真正的投递在 os_thread 的主循环里做。
    static void enqueue_input_event(emulator_state *emu, const drivers::input_event &evt) {
        if (!emu) {
            return;
        }

        {
            const std::lock_guard<std::mutex> guard(emu->input_queue_mutex);

            // 防止极端情况下（模拟器线程卡住）无限堆积
            if (emu->input_queue.size() > 64) {
                emu->input_queue.erase(emu->input_queue.begin());
            }

            emu->input_queue.push_back(evt);
        }

        emu->last_input_ms.store(SDL_GetTicks());
        emu->input_pending.store(true);
    }

    static void push_guest_key(emulator_state *emu, const std::uint32_t key, const bool pressed) {
        auto evt = make_key_event_driver(static_cast<int>(key),
            pressed ? drivers::key_state::pressed : drivers::key_state::released);

        enqueue_input_event(emu, evt);
    }

    void on_key_press(void *userdata, std::uint32_t key) {
        auto *emu = reinterpret_cast<emulator_state *>(userdata);

        if (key == SDLK_r) {
            emu->host_rotation.store((emu->host_rotation.load() + 90) % 360);
            return;
        }

        // ＋(9) / －(7)：照常发数字；＋ 长按 700ms 打开快捷菜单（由主循环判定）
        if ((key == SDLK_9) || (key == SDLK_7)) {
            const bool is_plus = (key == SDLK_9);

            (is_plus ? g_plus_held : g_minus_held).store(true);
            (is_plus ? g_plus_pressed_at : g_minus_pressed_at).store(SDL_GetTicks());

            if (is_plus) {
                g_osd_long_press_fired.store(false);
            }

            push_guest_key(emu, key, true);
            return;
        }

        // 注意：这里**不能**再走 key_raw 直发 Symbian 键码。
        // 窗口服务器的 key_input_map 是按宿主键码（SDLK_*）建的，
        // 直接塞 0x85 / 0x7F 进去查不到 → 键被丢弃（就是「* 和 # 没反应」）。
        // 统一交给下面的 push_guest_key，由映射表翻成标准键码。

        if (emu->numeric_keypad_as_dpad.load())
            key = remap_numeric_keypad_to_dpad(key);

        // 方向输入分两路：
        //   * **十字键** → 固定发 2/4/6/8（上 2 / 下 8 / 左 4 / 右 6）
        //   * **摇杆**   → 发真正的方向键，并跟随屏幕旋转
        //
        // 注意顺序：**先**做数字映射、**后**做旋转。
        // 之前先旋转再映射，屏幕转过以后按「上」会发成 4/6，
        // 看起来就是 2468 的对应关系错乱。
        const bool from_stick = (emu->window != nullptr) && emu->window->take_stick_arrow_flag();

        if (!from_stick) {
            if (const std::uint32_t numpad = arrow_to_numpad(key); numpad != SDLK_UNKNOWN) {
                push_guest_key(emu, numpad, true);
                return;
            }
        }

        key = remap_arrow_for_rotation(key, emu->host_rotation.load());
        push_guest_key(emu, key, true);
    }

    void on_key_release(void *userdata, std::uint32_t key) {
        auto *emu = reinterpret_cast<emulator_state *>(userdata);

        if ((key == SDLK_9) || (key == SDLK_7)) {
            (key == SDLK_9 ? g_plus_held : g_minus_held).store(false);
            push_guest_key(emu, key, false);
            return;
        }

        if (emu->numeric_keypad_as_dpad.load())
            key = remap_numeric_keypad_to_dpad(key);

        // 和按下时保持完全一致：十字键先映射成 2/4/6/8（不受旋转影响），
        // 摇杆走旋转后的方向键。
        const bool from_stick = (emu->window != nullptr) && emu->window->take_stick_arrow_flag();

        if (!from_stick) {
            if (const std::uint32_t numpad = arrow_to_numpad(key); numpad != SDLK_UNKNOWN) {
                push_guest_key(emu, numpad, false);
                return;
            }
        }

        key = remap_arrow_for_rotation(key, emu->host_rotation.load());
        push_guest_key(emu, key, false);
    }

    // Thread functions

    static void graphics_driver_thread(emulator_state &state) {
        common::set_thread_name("Graphics thread");
        common::set_thread_priority(common::thread_priority_high);

        auto wsi = state.window->get_window_system_info();

        bool use_gles = false;
#if defined(__SWITCH__)
        // Switch 只有 EGL + OpenGL ES（无桌面 GL）
        use_gles = true;
#elif defined(__unix__) && !defined(__ANDROID__)
#if defined(__aarch64__)
        use_gles = true;
#else
        use_gles = (wsi.type == drivers::window_system_type::wayland);
#endif
#endif

        auto sdl_gl_ctx = new gl_context_sdl2(state.window->get_sdl_window(), use_gles);
        wsi.external_gl_context = sdl_gl_ctx;

        state.graphics_driver = drivers::create_graphics_driver(drivers::graphic_api::opengl, wsi);
        state.graphics_driver->update_surface_size(state.window->window_fb_size());

        state.window->resize_hook = [](void *userdata, const vec2 &size) {
            auto *s = reinterpret_cast<emulator_state *>(userdata);
            s->graphics_driver->update_surface_size(size);
        };

        if (state.symsys) {
            state.symsys->set_graphics_driver(state.graphics_driver.get());
        }

        drivers::emu_window *win = state.window.get();
        state.graphics_driver->set_display_hook([win]() {
            win->swap_buffer();
        });

        state.graphics_ready.store(true);
        state.graphics_event.set();
        state.graphics_driver->run();

        if (state.stage_two_inited)
            state.graphics_event.wait();

        state.graphics_ready.store(false);
        state.graphics_driver.reset();
    }

    static void refresh_launcher_registries(emulator_state &state);

#if defined(__SWITCH__)
    static bool switch_launch_app_by_uid(emulator_state &state, const std::uint32_t uid,
        const std::string &cached_app_path, const int cached_land_drive);
#endif

    static void os_thread(emulator_state &state) {
        common::set_thread_name("Symbian OS thread");
        common::set_thread_priority(common::thread_priority_high);

        bool first_time = true;
        bool booted = false;

        while (true) {
            if (state.should_emu_quit)
                break;

            const bool success = state.stage_two();
            if (success)
                booted = true;
            state.init_event.set();

            if (first_time) {
                state.graphics_event.wait();
                first_time = false;
            }

            if (success || state.should_emu_quit)
                break;

            state.init_event.reset();
            state.init_event.wait();
        }

        state.register_draw_callback();

#if defined(__SWITCH__)
        // 每 5 秒打一行性能数字。IPS 是判断「后端有没有变快」的唯一硬指标 ——
        // 帧率会被 vsync 锁在 60，看不出 CPU 侧快了多少。
        // 两个后端的计数器加起来，这样切后端时日志口径不变。
        auto total_instrs = []() {
            return eka2l1::arm::dyncom_total_instructions() + eka2l1::arm::dynarmic_total_instructions();
        };
        auto total_runs = []() {
            return eka2l1::arm::dyncom_total_runs() + eka2l1::arm::dynarmic_total_runs();
        };

        std::uint64_t perf_last_instrs = total_instrs();
        std::uint64_t perf_last_ticks = SDL_GetTicks();
        std::uint64_t perf_last_runs = total_runs();
        std::uint64_t perf_last_interp = eka2l1::arm::dynarmic_total_interpreted();
        std::uint64_t perf_last_inv = eka2l1::arm::dynarmic_total_invalidations();
        std::uint64_t perf_last_present_wait = g_present_wait_ms.load(std::memory_order_relaxed);
        std::uint64_t perf_last_present_frames = g_present_frames.load(std::memory_order_relaxed);
        std::uint64_t perf_last_loops = 0;
        std::uint64_t perf_last_busy_us = 0;
        std::uint64_t perf_last_run_us = eka2l1::arm::dynarmic_total_run_us();
        std::uint64_t perf_last_svc_us = eka2l1::arm::dynarmic_total_svc_us();
        std::uint64_t perf_last_svc_count = eka2l1::arm::dynarmic_total_svc_count();
        std::uint64_t perf_last_idle_us = eka2l1::kernel::scheduler_total_idle_wait_us();
        std::uint64_t perf_last_idle_count = eka2l1::kernel::scheduler_total_idle_waits();
        std::uint64_t perf_last_fetches = eka2l1::arm::dynarmic_total_code_fetches();
        std::uint64_t perf_last_evt_late_us = eka2l1::ntimer_total_event_late_us();
        std::uint64_t perf_last_evt_fired = eka2l1::ntimer_total_event_fired();
        std::uint64_t perf_last_evt_late5 = eka2l1::ntimer_total_event_late_over_5ms();
        std::uint64_t perf_last_sleep_req_us = eka2l1::kernel::scheduler_total_sleep_request_us();
        std::uint64_t perf_last_sleep_reqs = eka2l1::kernel::scheduler_total_sleep_requests();
        std::uint64_t perf_last_inv_clear = eka2l1::arm::dynarmic_inv_clear_count();
        std::uint64_t perf_last_inv_range = eka2l1::arm::dynarmic_inv_range_count();
        std::uint64_t perf_last_inv_clear_us = eka2l1::arm::dynarmic_inv_clear_us();
        std::uint64_t perf_last_inv_range_us = eka2l1::arm::dynarmic_inv_range_us();
        std::uint64_t perf_last_pages_kept = eka2l1::arm::dynarmic_code_pages_kept();
        std::uint64_t perf_last_pages_dropped = eka2l1::arm::dynarmic_code_pages_dropped();
        std::uint64_t perf_last_inv_full = eka2l1::arm::dynarmic_inv_full_count();
        int perf_last_frames = state.emu_frames.load(std::memory_order_relaxed);
        int idle_streak = 0;
#endif

        while (!state.should_emu_quit) {
            // 把 UI 线程攒下的按键投递给窗口服务器。
            //
            // queue_input_from_driver() 会直接走进 guest 窗口/内核对象；UI 线程
            // 同步调用时一旦和这里撞锁，就是整机假死（实机：按 L 左软键后
            // 日志戛然而止，Perf/Alive 全停）。所以改成这里统一投递。
            if (state.input_pending.exchange(false)) {
                std::vector<drivers::input_event> queued;

                {
                    const std::lock_guard<std::mutex> guard(state.input_queue_mutex);
                    queued.swap(state.input_queue);
                }

                // 延迟诊断：UI 线程入队时间 → 这里投递给 guest 的时间差。
                // 只记前 30 次，避免刷屏。若这个差值很小（几毫秒），说明瓶颈在
                // guest 侧处理按键，而不是我们的投递链路。
                {
                    static int latency_samples = 0;
                    const std::uint32_t now_ms = SDL_GetTicks();
                    const std::uint32_t queued_at = state.last_input_ms.load();

                    if ((latency_samples < 30) && (queued_at != 0) && (now_ms >= queued_at)) {
                        LOG_INFO(FRONTEND_CMDLINE, "Input latency: enqueue->dispatch {} ms",
                            now_ms - queued_at);
                        latency_samples++;
                    }
                }

                if (state.winserv) {
                    for (drivers::input_event &one : queued) {
                        state.winserv->queue_input_from_driver(one);
                    }
                }
            }

            // OSD 里点了「退出应用」：真正的 kill 必须在**模拟器线程**里做，
            // 因为要遍历 kernel 进程表并调 process::kill（内核操作）。
            // UI 线程直接干会和这里抢内核状态，实机上就是点一下退出就崩。
            if (state.request_quit_app.exchange(false))
                switch_terminate_running_app(state);

            // 应用退出后回收残留进程对象：实测跑完一个应用，内核里会留下 5 个
            // 已退出但没被释放的 process，下一个应用起在这个脏环境里就起不来。
            if (state.request_reap_processes.exchange(false))
                switch_reap_dead_processes(state);

            // 应用退出后清窗口服务器：应用被 kill 时它的会话没走到 server::detach，
            // 窗口组会一直挂着，下一个应用 Create screen device 就撞脏句柄秒退。
            if (state.request_drop_window_clients.exchange(false)) {
                if (state.winserv) {
                    state.winserv->drop_all_clients();
                } else {
                    LOG_WARN(FRONTEND_CMDLINE, "drop window clients: winserv is null");
                }
            }

            // 后台索引应用列表。
            //
            // applist 是服务，只能在模拟器线程上跑；这里让它和 UI 并行，
            // 玩家不必盯着空屏幕等 8 秒。
            if (state.request_registry_scan.exchange(false)) {
                LOG_INFO(FRONTEND_CMDLINE, "Registry scan: begin (background)");
                log::flush_log();

                const std::uint32_t scan_begin_ms = SDL_GetTicks();

                // 只做 applist 扫描。
                //
                // 之前直接调 refresh_launcher_registries()：它还会跑
                // pkgmngr->load_registries()（安装包注册表），实机把这段
                // 从 8 秒拖到 21.7 秒 —— 而主界面根本不需要包注册表，
                // 卸载/删除时再加载即可。
                {
                    kernel_system *scan_kern = state.symsys ? state.symsys->get_kernel_system() : nullptr;

                    applist_server *scan_svr = scan_kern
                        ? reinterpret_cast<applist_server *>(
                              scan_kern->get_by_name<service::server>(
                                  get_app_list_server_name_by_epocver(scan_kern->get_epoc_version())))
                        : nullptr;

                    if (scan_svr) {
                        if (state.registry_scan_done.load())
                            scan_svr->rescan_registries(state.symsys->get_io_system());
                        else
                            scan_svr->get_registerations(); // Initializes services and scans exactly once.
                    }
                }

                LOG_INFO(FRONTEND_CMDLINE, "Registry scan: done in {} ms",
                    SDL_GetTicks() - scan_begin_ms);
                log::flush_log();

                if (state.symsys) {
                    if (manager::packages *pkgs = state.symsys->get_packages()) {
                        pkgs->load_registries();
                        pkgs->migrate_legacy_registries();
                    }
                }
                state.registry_scan_gen.fetch_add(1);
                state.registry_scan_done.store(true);
            }

            // OSD 请求重画：应用在等输入时不会自己重绘，OSD 就永远合不上屏。
            // 这里在模拟器线程里补一帧（redraw 会触发 draw_screen_callback，
            // 也就是带 OSD 的那次合成）。
            // OSD 背景抓帧：只能在这里（模拟器线程）做 GPU 回读
            if (state.request_frame_snapshot.exchange(false)) {
                if (state.winserv && state.graphics_driver) {
                    // 取**主屏**（number == 0）。
                    //
                    // 之前直接拿链表头：上一个应用退出后它的 screen 对象还挂在链上，
                    // 于是每次回读到的都是那份「旧应用的静态画面」——
                    // 实测连续四次抓帧的校验和完全一样（418632），而游戏画面在变。
                    epoc::screen *scr = state.winserv->get_screens();

                    while (scr && (scr->number != 0)) {
                        scr = scr->next;
                    }

                    if (!scr) {
                        scr = state.winserv->get_screens();
                    }

                    if (scr) {
                        const eka2l1::vec2 sz = scr->current_mode().size;
                        const int bpp = epoc::get_bpp_from_display_mode(scr->disp_mode);

                        if ((sz.x > 0) && (sz.y > 0) && ((bpp == 16) || (bpp == 32))) {
                            const std::size_t pitch = epoc::get_byte_width(sz.x, bpp);

                            state.frame_snapshot_pixels.resize(pitch * sz.y);

                            drivers::read_bitmap(state.graphics_driver.get(), scr->screen_texture,
                                eka2l1::point(0, 0), eka2l1::object_size(sz), bpp,
                                state.frame_snapshot_pixels.data());

                            state.frame_snapshot_w = sz.x;
                            state.frame_snapshot_h = sz.y;
                            state.frame_snapshot_bpp = bpp;
                            state.frame_snapshot_ready.store(true);

                            // 采样校验和：全 0 说明回读没拿到内容（黑屏原因一目了然）
                            std::uint64_t checksum = 0;
                            const std::size_t check_len = std::min<std::size_t>(
                                state.frame_snapshot_pixels.size(), 4096);

                            for (std::size_t i = 0; i < check_len; i++) {
                                checksum += state.frame_snapshot_pixels[i];
                            }

                            // 前 8 个字节的十六进制：直接看出通道顺序（BGRA / RGBA / 预乘）
                            char head[32] = {};
                            const std::size_t head_len = std::min<std::size_t>(
                                state.frame_snapshot_pixels.size(), 8);

                            for (std::size_t i = 0; i < head_len; i++) {
                                std::snprintf(head + i * 3, 4, "%02X ", state.frame_snapshot_pixels[i]);
                            }

                            LOG_INFO(FRONTEND_CMDLINE,
                                "Frame snapshot: scr#{} {}x{} bpp={} bytes={} tex=0x{:X} sum={} head=[{}]",
                                scr->number, sz.x, sz.y, bpp,
                                static_cast<int>(state.frame_snapshot_pixels.size()),
                                scr->screen_texture, checksum, head);
                            log::flush_log();
                        }
                    }
                }
            }

            if (state.request_screen_redraw.exchange(false)) {
                if (state.winserv && state.graphics_driver) {
                    for (epoc::screen *scr = state.winserv->get_screens(); scr; scr = scr->next) {
                        // 只做「合成 + 呈现」（和 guest 自己重绘时走的是同一个回调），
                        // 不走 screen::redraw() —— 后者会遍历整棵 guest 窗口树重新
                        // 提交绘制命令，开销大且容易和正在绘制的应用互相干扰。
                        static bool logged_first = false;
                        if (!logged_first) {
                            logged_first = true;
                            LOG_INFO(FRONTEND_CMDLINE, "OSD: first composite request");
                            log::flush_log();
                        }

                        const std::uint32_t composite_begin = SDL_GetTicks();
                        draw_screen_impl(&state, scr, false);
                        const std::uint32_t composite_ms = SDL_GetTicks() - composite_begin;

                        if (composite_ms > 200) {
                            LOG_WARN(FRONTEND_CMDLINE, "OSD composite took {} ms", composite_ms);
                            log::flush_log();
                        }
                    }
                }
            }

            // 清屏请求（换应用时用）。和「丢客户端」分开：丢客户端会把新应用的
            // 会话也一起清掉，所以启动后只能单独清像素。
            // 注意：只更新屏幕纹理，不能调 scr->redraw(driver) 触发 draw_screen_callback/present()，
            // 否则会和 UI 线程的等待画面并发 present() 死锁，并误增 emu_frames。
            if (state.request_clear_screen.exchange(false)) {
                if (state.winserv) {
                    int cleared = 0;

                    for (epoc::screen *scr = state.winserv->get_screens(); scr; scr = scr->next) {
                        scr->clear();
                        cleared++;

                        if (state.graphics_driver && scr->screen_texture) {
                            drivers::graphics_command_builder builder;
                            scr->redraw(builder, true);
                            drivers::command_list retrieved = builder.retrieve_command_list();
                            state.graphics_driver->submit_command_list(retrieved);
                        }
                    }

                    LOG_WARN(FRONTEND_CMDLINE, "Cleared {} screen buffer(s) on app switch", cleared);
                }
            }

#if defined(__SWITCH__)
            if (state.request_launch_app.exchange(false)) {
                const bool ok = switch_launch_app_by_uid(state, state.request_launch_uid,
                    state.request_launch_path, state.request_launch_drive);
                state.launch_app_result.store(ok);
                state.launch_app_done.store(true);
            }
#endif

#if defined(__SWITCH__)
            const std::uint64_t idle_probe = total_instrs();
            static const std::uint64_t perf_freq = SDL_GetPerformanceFrequency();
            const std::uint64_t loop_begin_us = SDL_GetPerformanceCounter();
#endif
            state.symsys->loop();

#if defined(__SWITCH__)
            // 统计口径：loops = 这个区间调了多少次 loop()，
            // busy = 真正花在 loop() 里的时间。
            //   loops 很多 + busy 很小  → 线程在空转等（guest 没有可运行线程）
            //   loops 很少 + busy 接近区间总长 → 卡在 loop() 内部
            g_loop_count.fetch_add(1, std::memory_order_relaxed);
            g_loop_busy_us.fetch_add((SDL_GetPerformanceCounter() - loop_begin_us) * 1000000 / perf_freq,
                std::memory_order_relaxed);

            // 所有 guest 线程都在等（定时器 / 信号量）时，loop() 里没有可运行线程，
            // CPU 一条指令都不会执行，但这一圈仍然会反复拿 kernel 锁。
            // 空转会跟图形线程 / UI 线程抢核，也让 kernel 锁一直抖 —— 让出 1ms。
            // 注意要连续几圈都空才让出：偶发一圈「没计数」不代表真的空闲，
            // 立刻睡 1ms 会拖慢 IPC 密集的场景。
            if (total_instrs() == idle_probe) {
                if (++idle_streak >= 4) {
                    SDL_Delay(1);
                    idle_streak = 0;
                }
            } else {
                idle_streak = 0;
            }
#endif

            if (state.should_emu_pause && !state.should_emu_quit) {
                state.pause_event.wait();
                state.pause_event.reset();
            }

#if defined(__SWITCH__)
            const std::uint64_t perf_now = SDL_GetTicks();
            if (perf_now - perf_last_ticks >= 5000) {
                const std::uint64_t total = total_instrs();
                const std::uint64_t runs = total_runs();
                const std::uint64_t interp = eka2l1::arm::dynarmic_total_interpreted();
                const int frames = state.emu_frames.load(std::memory_order_relaxed);
                const std::uint64_t elapsed_ms = perf_now - perf_last_ticks;
                const std::uint64_t d_instr = total - perf_last_instrs;
                const std::uint64_t d_runs = runs - perf_last_runs;
                const std::uint64_t d_interp = interp - perf_last_interp;

                const std::uint64_t present_wait = g_present_wait_ms.load(std::memory_order_relaxed);
                const std::uint64_t present_frames = g_present_frames.load(std::memory_order_relaxed);
                const std::uint64_t d_present_frames = present_frames - perf_last_present_frames;
                const std::uint64_t d_present_wait = present_wait - perf_last_present_wait;

                const std::uint64_t inv = eka2l1::arm::dynarmic_total_invalidations();
                const std::uint64_t d_inv = inv - perf_last_inv;

                const std::uint64_t loops = g_loop_count.load(std::memory_order_relaxed);
                const std::uint64_t busy_us = g_loop_busy_us.load(std::memory_order_relaxed);
                const std::uint64_t d_loops = loops - perf_last_loops;
                const std::uint64_t d_busy_us = busy_us - perf_last_busy_us;

                const std::uint64_t run_us = eka2l1::arm::dynarmic_total_run_us();
                const std::uint64_t svc_us = eka2l1::arm::dynarmic_total_svc_us();
                const std::uint64_t svc_count = eka2l1::arm::dynarmic_total_svc_count();
                const std::uint64_t idle_us = eka2l1::kernel::scheduler_total_idle_wait_us();
                const std::uint64_t idle_count = eka2l1::kernel::scheduler_total_idle_waits();
                const std::uint64_t fetches = eka2l1::arm::dynarmic_total_code_fetches();

                const std::uint64_t d_run_us = run_us - perf_last_run_us;
                const std::uint64_t d_svc_us = svc_us - perf_last_svc_us;
                const std::uint64_t d_svc_count = svc_count - perf_last_svc_count;
                const std::uint64_t d_idle_us = idle_us - perf_last_idle_us;
                const std::uint64_t d_idle_count = idle_count - perf_last_idle_count;
                const std::uint64_t d_fetches = fetches - perf_last_fetches;

                const std::uint64_t evt_late_us = eka2l1::ntimer_total_event_late_us();
                const std::uint64_t evt_fired = eka2l1::ntimer_total_event_fired();
                const std::uint64_t evt_late5 = eka2l1::ntimer_total_event_late_over_5ms();
                const std::uint64_t d_evt_late_us = evt_late_us - perf_last_evt_late_us;
                const std::uint64_t d_evt_fired = evt_fired - perf_last_evt_fired;
                const std::uint64_t d_evt_late5 = evt_late5 - perf_last_evt_late5;

                const std::uint64_t sleep_req_us = eka2l1::kernel::scheduler_total_sleep_request_us();
                const std::uint64_t sleep_reqs = eka2l1::kernel::scheduler_total_sleep_requests();
                const std::uint64_t d_sleep_req_us = sleep_req_us - perf_last_sleep_req_us;
                const std::uint64_t d_sleep_reqs = sleep_reqs - perf_last_sleep_reqs;

                const std::uint64_t inv_clear = eka2l1::arm::dynarmic_inv_clear_count();
                const std::uint64_t inv_range = eka2l1::arm::dynarmic_inv_range_count();
                const std::uint64_t inv_clear_us = eka2l1::arm::dynarmic_inv_clear_us();
                const std::uint64_t inv_range_us = eka2l1::arm::dynarmic_inv_range_us();
                const std::uint64_t pages_kept = eka2l1::arm::dynarmic_code_pages_kept();
                const std::uint64_t pages_dropped = eka2l1::arm::dynarmic_code_pages_dropped();
                const std::uint64_t inv_full = eka2l1::arm::dynarmic_inv_full_count();
                const std::uint64_t d_inv_full = inv_full - perf_last_inv_full;
                const std::uint64_t d_inv_clear = inv_clear - perf_last_inv_clear;
                const std::uint64_t d_inv_range = inv_range - perf_last_inv_range;
                const std::uint64_t d_inv_clear_us = inv_clear_us - perf_last_inv_clear_us;
                const std::uint64_t d_inv_range_us = inv_range_us - perf_last_inv_range_us;
                const std::uint64_t d_pages_kept = pages_kept - perf_last_pages_kept;
                const std::uint64_t d_pages_dropped = pages_dropped - perf_last_pages_dropped;

                // 判读顺序（这一行信息足够定位瓶颈，不用再猜）：
                //  1. idle 接近区间长度 → guest 自己在等（定时器/信号量），CPU 再快也没用；
                //  2. idle 小、run 大、svc 也大 → 时间在服务端实现里（IPC/文件/图形同步）；
                //  3. idle 小、run 大、svc 小 → 时间在 JIT 里。再看 fetch：
                //     fetch 跟着 MIPS 一起猛涨 = **一直在重编译**（代码缓存被清 / 新代码），
                //     fetch 很小 = 纯执行，那才是真的指令吞吐上限。
                // interp% 接近 100% 则说明 dynarmic 退了递归解释器，补指令而不是调参数。
                LOG_INFO(FRONTEND_CMDLINE,
                    "Perf: {:.2f} MIPS, {} runs (avg {} instr/run), {} frames, wait {} ms/frame, "
                    "loops {} busy {}ms | run {}ms svc {}ms/{} | idle {}ms/{} | slept {}ms/{} | "
                    "fetch {}, clr {}({}-full)/{}ms pg {}+{}-, imbr {}/{}ms | late {}us/{} (>5ms {}) | interp {:.1f}% in {} ms",
                    static_cast<double>(d_instr) / (static_cast<double>(elapsed_ms) * 1000.0),
                    d_runs, d_runs ? (d_instr / d_runs) : 0,
                    frames - perf_last_frames,
                    d_present_frames ? (d_present_wait / d_present_frames) : 0,
                    d_loops, d_busy_us / 1000,
                    d_run_us / 1000, d_svc_us / 1000, d_svc_count,
                    d_idle_us / 1000, d_idle_count,
                    d_sleep_req_us / 1000, d_sleep_reqs,
                    d_fetches, d_inv_clear, d_inv_full, d_inv_clear_us / 1000, d_pages_kept, d_pages_dropped,
                    d_inv_range, d_inv_range_us / 1000,
                    d_evt_fired ? (d_evt_late_us / d_evt_fired) : 0, d_evt_fired, d_evt_late5,
                    d_instr ? (static_cast<double>(d_interp) * 100.0 / static_cast<double>(d_instr)) : 0.0,
                    elapsed_ms);

                perf_last_instrs = total;
                perf_last_runs = runs;
                perf_last_interp = interp;
                perf_last_inv = inv;
                perf_last_present_wait = present_wait;
                perf_last_present_frames = present_frames;
                perf_last_loops = loops;
                perf_last_busy_us = busy_us;
                perf_last_run_us = run_us;
                perf_last_svc_us = svc_us;
                perf_last_svc_count = svc_count;
                perf_last_idle_us = idle_us;
                perf_last_idle_count = idle_count;
                perf_last_fetches = fetches;
                perf_last_evt_late_us = evt_late_us;
                perf_last_evt_fired = evt_fired;
                perf_last_evt_late5 = evt_late5;
                perf_last_sleep_req_us = sleep_req_us;
                perf_last_sleep_reqs = sleep_reqs;
                perf_last_inv_clear = inv_clear;
                perf_last_inv_range = inv_range;
                perf_last_inv_clear_us = inv_clear_us;
                perf_last_inv_range_us = inv_range_us;
                perf_last_pages_kept = pages_kept;
                perf_last_pages_dropped = pages_dropped;
                perf_last_inv_full = inv_full;
                perf_last_frames = frames;
                perf_last_ticks = perf_now;
            }

            // 每 500ms 采样，日志由定时器统一写入。
            // host 段错误（Switch 弹「软件出现错误，已关闭」）会让进程瞬间消失，
            // 日志尾巴只剩下一条 ERR，看不出 guest 当时在干什么。
            // 有了这条，至少能知道死前最后的 PC / 线程，以及模拟器到底活到哪一步。
            {
                static std::uint64_t alive_next_ms = 0;

                if (perf_now >= alive_next_ms) {
                    alive_next_ms = perf_now + 500;

                    eka2l1::kernel_system *alive_kern =
                        state.symsys ? state.symsys->get_kernel_system() : nullptr;

                    if (alive_kern) {
                        eka2l1::kernel::thread *alive_thr = alive_kern->crr_thread();
                        const std::uint32_t alive_pc = alive_kern->get_cpu()->get_pc();

                        LOG_INFO(FRONTEND_CMDLINE,
                            "Alive: pc=0x{:08X} thr='{}' frames={} draw={} clr={} disp={}", alive_pc,
                            alive_thr ? alive_thr->name() : std::string("-"),
                            state.emu_frames.load(std::memory_order_relaxed),
                            eka2l1::drivers::ogl_debug_draw_count(),
                            eka2l1::drivers::ogl_debug_clear_count(),
                            eka2l1::drivers::ogl_debug_display_count());

                        // 图形线程看门狗：连续 3 秒一条 GL 命令都没推进，说明它卡死在
                        // 某条命令里（EGL swap / glReadPixels）。这时界面的 present 永远
                        // 等不到完成 —— 表现就是「画面黑掉、＋键也呼不出菜单」。
                        static std::uint64_t gfx_last_count = 0;
                        static std::uint32_t gfx_stall_ticks = 0;
                        static int gfx_last_frames = -1;

                        const std::uint64_t gfx_count = eka2l1::drivers::ogl_debug_cmd_count();
                        const int gfx_frames = state.emu_frames.load(std::memory_order_relaxed);

                        // 只有「guest 还在出新帧、但 GL 命令完全不动」才算图形线程真卡住。
                        // 单纯没有新命令（应用在等事件、界面静止）不是故障，
                        // 之前那样每 3 秒刷一条 STUCK 属于误报。
                        if ((gfx_count == gfx_last_count) && (gfx_frames != gfx_last_frames)) {
                            gfx_stall_ticks++;

                            if (gfx_stall_ticks == 6) {
                                LOG_WARN(FRONTEND_CMDLINE,
                                    "Graphics thread STUCK at opcode 0x{:X} for {} ms (frames {} -> {}, cmds {})",
                                    eka2l1::drivers::ogl_debug_last_opcode(), gfx_stall_ticks * 500,
                                    gfx_last_frames, gfx_frames, gfx_count);
                            }
                        } else {
                            gfx_last_count = gfx_count;
                            gfx_last_frames = gfx_frames;
                            gfx_stall_ticks = 0;
                        }

                    }
                }
            }
#endif
        }

        state.kill_event.wait();

        // 只有真正启动过系统才销毁 symsys。没装固件时 stage_two 从未成功，
        // 此时图形线程可能还在初始化并访问 symsys（set_graphics_driver），
        // 直接 reset 会让它踩到空指针（实机 2168-0002 / Fault Address 0x0）。
        if (booted && state.symsys) {
            state.symsys.reset();
        }

        state.graphics_event.set();
    }

    void kill_emulator(emulator_state &state) {
        state.should_emu_quit = true;
        state.should_emu_pause = false;
        state.pause_event.set();

        kernel_system *kern = state.symsys ? state.symsys->get_kernel_system() : nullptr;
        if (kern)
            kern->stop_cores_idling();

        if (state.graphics_driver)
            state.graphics_driver->abort();

        state.init_event.set();
        state.kill_event.set();
    }

    // CLI handlers

    static bool help_handler(common::arg_parser *parser, void *, std::string *) {
        std::cout << parser->get_help_string();
        return false;
    }

    static bool list_devices_handler(common::arg_parser *, void *userdata, std::string *) {
        auto *emu = reinterpret_cast<emulator_state *>(userdata);
        auto &devices = emu->symsys->get_device_manager()->get_devices();

        for (std::size_t i = 0; i < devices.size(); i++) {
            std::cout << i << " : " << devices[i].model << " (" << devices[i].firmware_code << ")" << std::endl;
        }
        return false;
    }

    static bool list_apps_handler(common::arg_parser *, void *userdata, std::string *err) {
        auto *emu = reinterpret_cast<emulator_state *>(userdata);
        kernel_system *kern = emu->symsys->get_kernel_system();

        applist_server *svr = kern ? reinterpret_cast<applist_server *>(
            kern->get_by_name<service::server>(
                get_app_list_server_name_by_epocver(kern->get_epoc_version()))) : nullptr;

        if (!svr) {
            *err = "Can't get app list server!";
            return false;
        }

        auto &regs = svr->get_registerations();
        for (std::size_t i = 0; i < regs.size(); i++) {
            std::string name = common::ucs2_to_utf8(regs[i].mandatory_info.long_caption.to_std_string(nullptr));
            std::cout << i << " : " << name << " (UID: 0x" << std::hex << regs[i].mandatory_info.uid << std::dec << ")" << std::endl;
        }

        return false;
    }

    static void on_app_process_exit(emulator_state *emu, kernel::process *pr,
        const std::uint32_t launch_gen = 0) {
        // 过期通知：这是**上一个**应用迟到的退出，当前应用还在跑。
        // 直接丢掉，否则前端会误判「应用已退出」跳回主界面，而应用仍在后台
        // 渲染出声（实机表现就是这个）。
        // launch_gen == 0 表示调用方没有提供代号（其它启动入口），此时不做过滤。
        if ((launch_gen != 0) && (launch_gen != emu->app_launch_gen.load(std::memory_order_relaxed))) {
            LOG_INFO(FRONTEND_CMDLINE,
                "Ignored stale app-exit notification (gen {} != current {})",
                launch_gen, emu->app_launch_gen.load(std::memory_order_relaxed));
            return;
        }

        if (emu->symsys) {
            if (auto *dispatcher = emu->symsys->get_dispatcher()) {
                dispatcher->get_dsp_manager().stop_all_active_streams();
            }
        }

        // 应用「秒退」是最难查的一类问题：日志里只有一行 Launched app，
        // 然后就回到主界面。这里把退出类型/退出码和已经画过多少帧打出来，
        // 就能区分「进程压根没跑起来」「跑了但立刻 panic」「跑完了正常退出」。
        // pr == nullptr 的通知没法归属到任何进程，而且实测它会**在没有应用真正退出时**
        // 触发：新应用明明还在跑（画面、音乐都在），前端却被置了「已退出」，
        // 于是弹「应用已退出」跳回主界面，背景还留着应用画面。
        // 原来这里只有 `if (pr)` 才打日志、但标志无条件置真 —— 日志里看不到任何痕迹，
        // 极难排查。现在直接忽略，并留一条 WARN。
        if (!pr) {
            LOG_WARN(FRONTEND_CMDLINE,
                "App-exit notification without process (gen={} current={}) -> ignored",
                launch_gen, emu->app_launch_gen.load(std::memory_order_relaxed));
            return;
        }

        LOG_INFO(FRONTEND_CMDLINE,
            "App process exited: exit_type={} exit_reason={} frames_so_far={} gen={}",
            static_cast<int>(pr->get_exit_type()), pr->get_exit_reason(),
            emu->emu_frames.load(std::memory_order_relaxed), launch_gen);


        // 诊断：应用退出后内核里还留着多少进程。如果这个数只涨不降，
        // 说明进程对象没被回收，后面的应用会受它影响。
        if (emu->symsys) {
            if (kernel_system *kern = emu->symsys->get_kernel_system()) {
                LOG_INFO(FRONTEND_CMDLINE, "App exited; {} process(es) still alive in kernel",
                    kern->get_process_list().size());
            }
        }

        // 让模拟器线程在主循环里回收这些残留进程
        emu->request_reap_processes.store(true);

        // 同时把窗口服务器里属于这个应用的客户端丢掉（换应用的关键）
        emu->request_drop_window_clients.store(true);
        emu->app_exited.store(true);
    }

    static bool app_run_handler(common::arg_parser *parser, void *userdata, std::string *err) {
        const char *tok = parser->next_token();
        if (!tok) {
            *err = "No application specified";
            return false;
        }

        std::string tokstr = tok;
        const char *cmdline_peek = parser->peek_token();
        std::string cmdlinestr;

        if (cmdline_peek) {
            cmdlinestr = cmdline_peek;
            if (cmdlinestr.substr(0, 2) == "--") {
                cmdlinestr.clear();
            } else {
                parser->next_token();
            }
        }

        auto *emu = reinterpret_cast<emulator_state *>(userdata);
        kernel_system *kern = emu->symsys->get_kernel_system();

        applist_server *svr = kern ? reinterpret_cast<applist_server *>(
            kern->get_by_name<service::server>(
                get_app_list_server_name_by_epocver(kern->get_epoc_version()))) : nullptr;

        if (!svr) {
            *err = "Can't get app list server!";
            return false;
        }

        // UID-based launch
        if (tokstr.length() > 2 && tokstr.substr(0, 2) == "0x") {
            std::uint32_t uid = common::pystr(tokstr).as_int<std::uint32_t>();
            apa_app_registry *registry = svr->get_registration(uid);

            if (registry) {
                epoc::apa::command_line cmd;
                cmd.launch_cmd_ = epoc::apa::command_create;
                svr->launch_app(*registry, cmd, nullptr, [emu](kernel::process *pr) {
                    on_app_process_exit(emu, pr);
                });
                emu->app_launch_from_command_line = true;
                return true;
            }

            *err = "App with UID " + tokstr + " not found";
            return false;
        }

        // Path-based launch
        if (has_root_dir(tokstr)) {
            process_ptr pr = kern->spawn_new_process(common::utf8_to_ucs2(tokstr), common::utf8_to_ucs2(cmdlinestr));
            if (!pr) {
                *err = "Unable to launch process: " + tokstr;
                return false;
            }
            pr->logon([emu](kernel::process *proc) {
                on_app_process_exit(emu, proc);
            });
            pr->run();
            emu->app_launch_from_command_line = true;
            return true;
        }

        // Name-based launch
        auto &regs = svr->get_registerations();
        for (auto &reg : regs) {
            if (common::ucs2_to_utf8(reg.mandatory_info.long_caption.to_std_string(nullptr)) == tokstr) {
                epoc::apa::command_line cmd;
                cmd.launch_cmd_ = epoc::apa::command_create;
                svr->launch_app(reg, cmd, nullptr, [emu](kernel::process *pr) {
                    on_app_process_exit(emu, pr);
                });
                emu->app_launch_from_command_line = true;
                return true;
            }
        }

        *err = "No app found with name: " + tokstr;
        return false;
    }

    static bool device_set_handler(common::arg_parser *parser, void *userdata, std::string *err) {
        const char *device = parser->next_token();
        if (!device) {
            *err = "No device specified";
            return false;
        }

        auto *emu = reinterpret_cast<emulator_state *>(userdata);
        auto &devices = emu->symsys->get_device_manager()->get_devices();

        for (std::size_t i = 0; i < devices.size(); i++) {
            if (device == devices[i].firmware_code) {
                if (emu->conf.device != static_cast<int>(i)) {
                    emu->conf.device = static_cast<int>(i);
                    emu->symsys->set_device(static_cast<std::uint8_t>(i));
                }
                return true;
            }
        }

        *err = "Device not found: " + std::string(device);
        return false;
    }

    static bool install_device_files(emulator_state &state, const std::string &rpkg_path,
        const std::string &rom_path, std::string *err,
        const std::function<void(int, const std::string &)> &progress_fn = nullptr) {
        device_manager *dvcmngr = state.symsys->get_device_manager();

        const std::string root_z_path = add_path(state.conf.storage, "drives/z/");
        const std::string rom_resident_path = add_path(state.conf.storage, "roms/");

        common::create_directories(root_z_path);
        common::create_directories(rom_resident_path);

        std::string firmware_code;
        int last_reported = -1;

        auto progress_cb = [&](const std::size_t taken, const std::size_t total) {
            const std::size_t safe_total = (total > 0) ? total : 1;

            if (progress_fn) {
                const int scaled = std::min(80, static_cast<int>(taken * 80 / safe_total));
                if (scaled != last_reported) {
                    last_reported = scaled;
                    progress_fn(scaled, fmt::format("正在解包系统固件 ({}%)", scaled * 100 / 80));
                }
            } else {
                const int pct = static_cast<int>(taken * 100 / safe_total);
                std::cout << "\rInstalling... " << pct << "%" << std::flush;
            }
        };

        if (progress_fn) {
            progress_fn(0, "正在准备解包系统固件...");
        }

        device_installation_error ierr = loader::install_rpkg(dvcmngr, rpkg_path, root_z_path,
            firmware_code, progress_cb, nullptr);
        std::cout << std::endl;

        if (ierr != device_installation_none) {
            *err = "RPKG installation failed (error " + std::to_string(static_cast<int>(ierr)) + ")";
            return false;
        }

        if (progress_fn) {
            progress_fn(85, "正在复制 ROM 镜像...");
        }

        const std::string rom_dir = add_path(state.conf.storage, add_path("roms", firmware_code + "/"));
        common::create_directories(rom_dir);
        const std::string rom_dest = add_path(rom_dir, "SYM.ROM");

        if (!common::copy_file(rom_path, rom_dest, true)) {
            if (auto *added = dvcmngr->lastest()) {
                const auto code = added->firmware_code;
                if (common::lowercase_string(code) == firmware_code && dvcmngr->delete_device(code))
                    common::delete_folder(add_path(root_z_path, firmware_code + "/"));
            }
            *err = "Failed to copy ROM file";
            return false;
        }

        dvcmngr->save_devices();
        if (progress_fn) {
            progress_fn(95, "正在初始化系统环境...");
        }

        device *dvc = dvcmngr->lastest();
        if (dvc) {
            std::cout << "Device installed: " << dvc->model << " (" << dvc->firmware_code << ")" << std::endl;
        }
        return true;
    }

    static bool install_handler(common::arg_parser *parser, void *userdata, std::string *err) {
        const char *path = parser->next_token();
        if (!path) {
            *err = "No SIS path given";
            return false;
        }

        std::string path_str(path);
        if (!common::exists(path_str)) {
            *err = "File not found: " + path_str;
            return false;
        }

        auto *emu = reinterpret_cast<emulator_state *>(userdata);
        int result = emu->symsys->install_package(common::utf8_to_ucs2(path_str), drive_e);
        if (result != 0) {
            *err = "SIS installation failed (error " + std::to_string(result) + ")";
            return false;
        }
        std::cout << "SIS package installed successfully." << std::endl;
        return false;
    }

    static bool install_device_handler(common::arg_parser *parser, void *userdata, std::string *err) {
        const char *rpkg_path = parser->next_token();
        if (!rpkg_path) {
            *err = "Usage: --installdevice <RPKG_PATH> <ROM_PATH>";
            return false;
        }
        const char *rom_path = parser->next_token();
        if (!rom_path) {
            *err = "Usage: --installdevice <RPKG_PATH> <ROM_PATH>";
            return false;
        }

        auto *emu = reinterpret_cast<emulator_state *>(userdata);
        std::string ierr;
        std::cout << "Installing RPKG: " << rpkg_path << std::endl;
        if (!install_device_files(*emu, std::string(rpkg_path), std::string(rom_path), &ierr)) {
            *err = ierr;
            return false;
        }
        std::cout << "Done! You can now run the emulator." << std::endl;
        return false;
    }

    static bool mount_card_handler(common::arg_parser *parser, void *userdata, std::string *err) {
        auto *emu = reinterpret_cast<emulator_state *>(userdata);
        const char *path = parser->next_token();
        if (!path) {
            *err = "No folder specified";
            return true;
        }

        io_system *io = emu->symsys->get_io_system();
        io->unmount(drive_e);

        if (common::is_dir(path)) {
            io->mount_physical_path(drive_e, drive_media::physical,
                io_attrib_removeable | io_attrib_write_protected,
                common::utf8_to_ucs2(path));
        } else {
            std::cout << "Mounting ZIP, please wait..." << std::endl;
            auto error = emu->symsys->mount_game_zip(drive_e, drive_media::physical, path, io_attrib_write_protected);
            if (error != zip_mount_error_none) {
                *err = "ZIP mount failed";
                return false;
            }
        }
        return true;
    }

    static TTF_Font *load_launcher_font(int size) {
        static const char *font_paths[] = {
            "/usr/share/fonts/TTF/DejaVuSansMono.ttf",
            "/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
            "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
            "/usr/share/fonts/TTF/DejaVuSans.ttf",
            "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
            nullptr
        };

        for (int i = 0; font_paths[i]; i++) {
            TTF_Font *font = TTF_OpenFont(font_paths[i], size);
            if (font)
                return font;
        }
        return nullptr;
    }

    static void draw_text(SDL_Renderer *renderer, TTF_Font *font,
            const std::string &text, int x, int y, SDL_Color color) {
        if (text.empty()) return;
        SDL_Surface *surface = TTF_RenderUTF8_Blended(font, text.c_str(), color);
        if (!surface) return;
        SDL_Texture *tex = SDL_CreateTextureFromSurface(renderer, surface);
        SDL_Rect dst = { x, y, surface->w, surface->h };
        SDL_FreeSurface(surface);
        SDL_RenderCopy(renderer, tex, nullptr, &dst);
        SDL_DestroyTexture(tex);
    }

    static void draw_text_centered(SDL_Renderer *renderer, TTF_Font *font,
            const std::string &text, int center_x, int y, SDL_Color color) {
        if (text.empty()) return;
        SDL_Surface *surface = TTF_RenderUTF8_Blended(font, text.c_str(), color);
        if (!surface) return;
        SDL_Texture *tex = SDL_CreateTextureFromSurface(renderer, surface);
        SDL_Rect dst = { center_x - surface->w / 2, y, surface->w, surface->h };
        SDL_FreeSurface(surface);
        SDL_RenderCopy(renderer, tex, nullptr, &dst);
        SDL_DestroyTexture(tex);
    }

    static SDL_Texture *load_app_icon(SDL_Renderer *renderer, emulator_state &state,
            applist_server *svr, fbs_server *fbss, apa_app_registry &reg, int icon_size) {
        io_system *io = state.symsys->get_io_system();
        std::string app_name = common::ucs2_to_utf8(reg.mandatory_info.long_caption.to_std_string(nullptr));

        const std::u16string path_ext = common::lowercase_ucs2_string(path_extension(reg.icon_file_path));
        std::string icon_path_utf8 = common::ucs2_to_utf8(reg.icon_file_path);

        LOG_TRACE(FRONTEND_CMDLINE, "Icon for '{}': path='{}' ext='{}' fbss={}",
            app_name, icon_path_utf8,
            common::ucs2_to_utf8(path_ext),
            fbss ? "yes" : "no");

        // Try MIF icon file (SVG-based vector icons)
        if (path_ext == u".mif" && io) {
            symfile file_route = io->open_file(reg.icon_file_path, READ_MODE | BIN_MODE);
            if (file_route) {
                ro_file_stream file_route_stream(file_route.get());
                loader::mif_file file_mif_parser(reinterpret_cast<common::ro_stream *>(&file_route_stream));

                if (file_mif_parser.do_parse()) {
                    std::vector<std::uint8_t> data;
                    int dest_size = 0;
                    if (file_mif_parser.read_mif_entry(0, nullptr, dest_size) && dest_size > 0) {
                        data.resize(dest_size);
                        file_mif_parser.read_mif_entry(0, data.data(), dest_size);

                        common::ro_buf_stream inside_stream(data.data(), data.size());
                        loader::mif_icon_header header;
                        inside_stream.read(&header, sizeof(loader::mif_icon_header));

                        if (header.type == loader::mif_icon_type_svg) {
                            std::string tmp_path = fmt::format("/tmp/eka2l1_icon_{:08X}.svg", reg.mandatory_info.uid);
                            {
                                common::wo_std_file_stream outfile(tmp_path, true);
                                std::vector<loader::svgb_convert_error_description> errors;
                                if (!loader::convert_svgb_to_svg(inside_stream, outfile, errors)) {
                                    if (!errors.empty() && errors[0].reason_ == loader::svgb_convert_error_invalid_file) {
                                        outfile.write(reinterpret_cast<const char *>(data.data()) + sizeof(loader::mif_icon_header),
                                            data.size() - sizeof(loader::mif_icon_header));
                                    }
                                }
                            }
                            auto document = lunasvg::Document::loadFromFile(tmp_path);
                            common::remove(tmp_path);

                            if (document) {
                                auto bitmap = document->renderToBitmap(icon_size, icon_size);
                                if (bitmap.valid()) {
                                    bitmap.convertToRGBA();
                                    SDL_Surface *surf = SDL_CreateRGBSurfaceFrom(
                                        bitmap.data(), bitmap.width(), bitmap.height(), 32, bitmap.stride(),
                                        0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);
                                    if (surf) {
                                        SDL_Texture *tex = SDL_CreateTextureFromSurface(renderer, surf);
                                        SDL_FreeSurface(surf);
                                        LOG_TRACE(FRONTEND_CMDLINE, "  MIF/SVG icon loaded OK");
                                        return tex;
                                    }
                                }
                            }
                        } else {
                            // Try NVG to SVG conversion
                            std::string tmp_path = fmt::format("/tmp/eka2l1_icon_{:08X}.svg", reg.mandatory_info.uid);
                            {
                                inside_stream = common::ro_buf_stream(
                                    data.data() + sizeof(loader::mif_icon_header),
                                    data.size() - sizeof(loader::mif_icon_header));
                                common::wo_std_file_stream outfile(tmp_path, true);
                                std::vector<loader::nvg_convert_error_description> errors_nvg;
                                loader::convert_nvg_to_svg(inside_stream, outfile, errors_nvg);
                            }
                            auto document = lunasvg::Document::loadFromFile(tmp_path);
                            common::remove(tmp_path);

                            if (document) {
                                auto bitmap = document->renderToBitmap(icon_size, icon_size);
                                if (bitmap.valid()) {
                                    bitmap.convertToRGBA();
                                    SDL_Surface *surf = SDL_CreateRGBSurfaceFrom(
                                        bitmap.data(), bitmap.width(), bitmap.height(), 32, bitmap.stride(),
                                        0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);
                                    if (surf) {
                                        SDL_Texture *tex = SDL_CreateTextureFromSurface(renderer, surf);
                                        SDL_FreeSurface(surf);
                                        LOG_TRACE(FRONTEND_CMDLINE, "  MIF/NVG icon loaded OK");
                                        return tex;
                                    }
                                }
                            }
                        }
                        LOG_TRACE(FRONTEND_CMDLINE, "  MIF icon conversion/render failed");
                    } else {
                        LOG_TRACE(FRONTEND_CMDLINE, "  MIF read_entry failed");
                    }
                } else {
                    LOG_TRACE(FRONTEND_CMDLINE, "  MIF parse failed");
                }
            } else {
                LOG_TRACE(FRONTEND_CMDLINE, "  MIF file open failed");
            }
        }

        // Try MBM icon file
        if (path_ext == u".mbm" && io) {
            symfile file_route = io->open_file(reg.icon_file_path, READ_MODE | BIN_MODE);
            if (file_route) {
                ro_file_stream file_route_stream(file_route.get());
                loader::mbm_file file_mbm_parser(reinterpret_cast<common::ro_stream *>(&file_route_stream));

                if (file_mbm_parser.do_read_headers() && !file_mbm_parser.sbm_headers.empty()) {
                    auto *hdr = &file_mbm_parser.sbm_headers[0];
                    int w = hdr->size_pixels.x, h = hdr->size_pixels.y;
                    LOG_TRACE(FRONTEND_CMDLINE, "  MBM icon: {}x{}", w, h);
                    std::vector<std::uint8_t> rgba(w * h * 4);
                    common::wo_buf_stream wstream(rgba.data(), rgba.size());

                    if (epoc::convert_to_rgba8888(fbss, file_mbm_parser, 0, wstream)) {
                        SDL_Surface *surf = SDL_CreateRGBSurfaceFrom(rgba.data(), w, h, 32, w * 4,
                            0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);
                        if (surf) {
                            SDL_Texture *tex = SDL_CreateTextureFromSurface(renderer, surf);
                            SDL_FreeSurface(surf);
                            LOG_TRACE(FRONTEND_CMDLINE, "  MBM icon loaded OK");
                            return tex;
                        }
                    } else {
                        LOG_TRACE(FRONTEND_CMDLINE, "  MBM convert_to_rgba8888 failed");
                    }
                } else {
                    LOG_TRACE(FRONTEND_CMDLINE, "  MBM read_headers failed");
                }
            } else {
                LOG_TRACE(FRONTEND_CMDLINE, "  MBM file open failed");
            }
        }

        // Try get_icon (works for apps with bitmap icons in the applist server)
        if (fbss) {
            std::optional<apa_app_masked_icon_bitmap> icon_pair = svr->get_icon(reg, 0);
            if (icon_pair.has_value() && icon_pair->first) {
                epoc::bitwise_bitmap *bmp = icon_pair->first;
                int w = bmp->header_.size_pixels.x, h = bmp->header_.size_pixels.y;
                LOG_TRACE(FRONTEND_CMDLINE, "  get_icon bitmap: {}x{}", w, h);
                if (w > 0 && h > 0 && w < 512 && h < 512) {
                    std::vector<std::uint8_t> rgba(w * h * 4);
                    common::wo_buf_stream wstream(rgba.data(), rgba.size());

                    if (epoc::convert_to_rgba8888(fbss, bmp, wstream)) {
                        SDL_Surface *surf = SDL_CreateRGBSurfaceFrom(rgba.data(), w, h, 32, w * 4,
                            0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);
                        if (surf) {
                            SDL_Texture *tex = SDL_CreateTextureFromSurface(renderer, surf);
                            SDL_FreeSurface(surf);
                            LOG_TRACE(FRONTEND_CMDLINE, "  get_icon loaded OK");
                            return tex;
                        }
                    } else {
                        LOG_TRACE(FRONTEND_CMDLINE, "  get_icon convert failed");
                    }
                }
            } else {
                LOG_TRACE(FRONTEND_CMDLINE, "  get_icon returned nothing");
            }
        }

        LOG_TRACE(FRONTEND_CMDLINE, "  No icon found for '{}'", app_name);
        return nullptr;
    }

    static SDL_Texture *make_placeholder_icon(SDL_Renderer *renderer, TTF_Font *font,
            const std::string &name, std::uint32_t uid, int size) {
        std::uint32_t hash = uid * 2654435761u;
        Uint8 r = 60 + (hash & 0x7F);
        Uint8 g = 60 + ((hash >> 8) & 0x7F);
        Uint8 b = 60 + ((hash >> 16) & 0x7F);

        SDL_Surface *surf = SDL_CreateRGBSurface(0, size, size, 32, 0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);
        if (!surf) return nullptr;

        SDL_FillRect(surf, nullptr, SDL_MapRGBA(surf->format, r, g, b, 255));

        // Draw border
        SDL_Rect top = { 0, 0, size, 1 }, bot = { 0, size - 1, size, 1 };
        SDL_Rect lft = { 0, 0, 1, size }, rgt = { size - 1, 0, 1, size };
        Uint32 border_col = SDL_MapRGBA(surf->format, r / 2, g / 2, b / 2, 255);
        SDL_FillRect(surf, &top, border_col);
        SDL_FillRect(surf, &bot, border_col);
        SDL_FillRect(surf, &lft, border_col);
        SDL_FillRect(surf, &rgt, border_col);

        // Draw first letter
        if (font && !name.empty()) {
            char letter[2] = { name[0], 0 };
            if (letter[0] >= 'a' && letter[0] <= 'z') letter[0] -= 32;
            SDL_Color white = { 255, 255, 255, 255 };
            SDL_Surface *txt = TTF_RenderUTF8_Blended(font, letter, white);
            if (txt) {
                SDL_Rect dst = { (size - txt->w) / 2, (size - txt->h) / 2, txt->w, txt->h };
                SDL_BlitSurface(txt, nullptr, surf, &dst);
                SDL_FreeSurface(txt);
            }
        }

        SDL_Texture *tex = SDL_CreateTextureFromSurface(renderer, surf);
        SDL_FreeSurface(surf);
        return tex;
    }

    // =========================================================================
    // CJK 文本绘制层
    //
    // Switch 的系统共享字体是拆开存的：Standard 一支有拉丁字母和日文假名，
    // 简体中文的专用字形（「弹」「乐」「术」……）只在 ChineseSimplified 那一支里。
    // 这个 SDL_ttf 构建（2.22）没有 TTF_AddFallbackFont，所以自己按
    // 「主字体有没有这个字形」把字符串切段，缺字的那段换 CJK 字体渲染再贴上去。
    //
    // 界面文案现在全是中文，标题 / 正文 / 小字三种字号都要走这条路，
    // 所以这里提供按字号缓存的字体句柄，以及左对齐 / 居中 / 右对齐三种画法。
    // =========================================================================

    /// 取一个 UTF-8 字符占几个字节（非法首字节按 1 处理，保证不会死循环）
    static int utf8_seq_len(const unsigned char lead) {
        if (lead < 0x80)
            return 1;
        if ((lead & 0xE0) == 0xC0)
            return 2;
        if ((lead & 0xF0) == 0xE0)
            return 3;
        if ((lead & 0xF8) == 0xF0)
            return 4;
        return 1;
    }

    static std::uint32_t utf8_seq_decode(const char *p, const int len) {
        const unsigned char *s = reinterpret_cast<const unsigned char *>(p);

        switch (len) {
        case 2:
            return ((s[0] & 0x1Fu) << 6) | (s[1] & 0x3Fu);
        case 3:
            return ((s[0] & 0x0Fu) << 12) | ((s[1] & 0x3Fu) << 6) | (s[2] & 0x3Fu);
        case 4:
            return ((s[0] & 0x07u) << 18) | ((s[1] & 0x3Fu) << 12) | ((s[2] & 0x3Fu) << 6)
                | (s[3] & 0x3Fu);
        default:
            return s[0];
        }
    }

    /// 按字号缓存的 CJK 补充字体（标题 / 正文 / 小字各一份）
    static std::map<int, TTF_Font *> &cjk_font_cache() {
        static std::map<int, TTF_Font *> cache;
        return cache;
    }

#if defined(__SWITCH__)
    static TTF_Font *open_cjk_font(const int pt_size) {
        return switch_load_cjk_font(pt_size);
    }
#else
    /// 桌面端没有 pl:u 共享字体，按常见路径找一支带 CJK 的字体；
    /// 一个都找不到就返回 nullptr，中文会退化成豆腐块（不影响其它功能）。
    static TTF_Font *open_cjk_font(const int pt_size) {
        static const char *cjk_paths[] = {
            "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
            "/usr/share/fonts/opentype/noto/NotoSansCJKsc-Regular.otf",
            "/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc",
            "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc",
            "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf",
            "/usr/share/fonts/truetype/arphic/uming.ttc",
            nullptr
        };

        for (int i = 0; cjk_paths[i]; i++) {
            if (TTF_Font *font = TTF_OpenFont(cjk_paths[i], pt_size))
                return font;
        }

        return nullptr;
    }
#endif

    static TTF_Font *get_cjk_font_cached(const int pt_size) {
        auto &cache = cjk_font_cache();
        const auto ite = cache.find(pt_size);
        if (ite != cache.end())
            return ite->second;

        TTF_Font *font = open_cjk_font(pt_size);
        cache.emplace(pt_size, font);
        return font;
    }

    /**
     * @brief 主字体（Standard）也按字号缓存。
     *
     * OSD 每次打开都要一支 28pt 的字体，`TTF_OpenFontRW` 会把整支共享字体
     * （几 MB）读进内存再建 FT_Face —— 实机上这就是「按了菜单要等一会儿才弹出来」
     * 的主要固定开销。缓存之后第二次打开是瞬时的。
     */
    static TTF_Font *get_ui_font_cached(const int pt_size) {
        static std::map<int, TTF_Font *> cache;
        const auto ite = cache.find(pt_size);
        if (ite != cache.end())
            return ite->second;

#if defined(__SWITCH__)
        TTF_Font *font = switch_load_ui_font(pt_size);
#else
        TTF_Font *font = load_launcher_font(pt_size);
#endif

        cache.emplace(pt_size, font);
        return font;
    }

    /**
     * @brief 整个进程只初始化一次 SDL_ttf。
     *
     * **不要在 UI 收尾里调 TTF_Quit()。**
     *
     * SDL_ttf 内部维护一条 open_fonts 链表，TTF_Quit() 会遍历它把还开着的字体
     * 逐个 TTF_CloseFont。我们的界面每开一次就 TTF_Init、关一次就
     * 「显式 TTF_CloseFont + TTF_Quit」，实机上表现是：
     *   第一次按 － 打开系统菜单 → 崩溃；重进再按 － → 卡死。
     * 两次行为不一样，是典型的堆被写坏（二次释放）后的表现。
     *
     * 现在改成库常驻：TTF_Init 只在第一次真正调用，TTF_Quit 一处都不调。
     * 字体本身该关还是关（switch_release_cjk_fonts / close_main），
     * 只是不再让 TTF_Quit 去走那条已经被我们动过的链表。
     */
    static bool switch_ensure_ttf() {
        static bool inited = false;
        if (inited)
            return true;

        inited = (TTF_Init() == 0);
        if (!inited)
            LOG_ERROR(FRONTEND_CMDLINE, "TTF_Init failed: {}", TTF_GetError());

        return inited;
    }

    /**
     * @brief CJK 字体缓存：进程内常驻，不再随每次界面收尾销毁。
     *
     * 以前每个界面收尾都把缓存里的中文字体 TTF_CloseFont 掉，下一个界面再重新
     * TTF_OpenFontRW —— 中文字体一支接近 10MB，等于每次切界面都做几次大块
     * malloc/free。配合 TTF_Quit 的链表遍历，实机上就出现「按 － 打开系统菜单
     * 崩溃 / 卡死」（堆被写坏后，下一次大块 malloc 才炸）。
     *
     * 现在 TTF_Init 只做一次、TTF_Quit 一处都不调，字体也留着：
     * 字号只有几档（标题/正文/小字 + 等待画面 + OSD），最多 6 支，
     * 常驻换来的是一整类崩溃消失。
     *
     * 函数名保留是为了不改一堆调用点，现在它是空操作。
     */
    static void switch_release_cjk_fonts() {
    }

    /// 一段用同一支字体渲染的文本
    struct cjk_text_run {
        std::string text;
        bool needs_cjk = false;
    };

    /// 主字体缺的字形挑 CJK 字体，其余一律主字体（主字体缺失时退回 CJK）
    static TTF_Font *pick_cjk_run_font(TTF_Font *font, TTF_Font *cjk, const bool needs_cjk) {
        if (needs_cjk && cjk)
            return cjk;
        return font ? font : cjk;
    }

    static void split_cjk_text_runs(TTF_Font *font, TTF_Font *cjk, const std::string &text,
        std::vector<cjk_text_run> &runs) {
        if (text.empty())
            return;

        if (!font || !cjk) {
            runs.push_back({ text, false });
            return;
        }

        std::string run;
        bool run_needs_cjk = false;

        for (std::size_t i = 0; i < text.size();) {
            const int len = utf8_seq_len(static_cast<unsigned char>(text[i]));
            const std::uint32_t cp = utf8_seq_decode(text.c_str() + i, len);

            // TTF_GlyphIsProvided 只吃 BMP 码点，超出的直接当缺字处理。
            // Switch 的 Standard（日文字体）和 ChineseSimplified（简体中文字体）即使
            // 使用相同 pt_size，英文与中文的视觉字号、字重和基线也明显不统一。
            // 简体中文字体本身完整包含 ASCII 英文/数字/常用符号且与汉字比例协调，
            // 因此只要 cjk 字体提供该字形就统一优先使用 cjk，仅在 cjk 缺字时
            // （如方向箭头等特殊符号）回退到 Standard 主字体。
            const bool needs_cjk = (cp <= 0xFFFF)
                && (TTF_GlyphIsProvided(cjk, static_cast<Uint16>(cp)) != 0);

            if (!run.empty() && (needs_cjk != run_needs_cjk)) {
                runs.push_back({ run, run_needs_cjk });
                run.clear();
            }

            run_needs_cjk = needs_cjk;
            run.append(text, i, static_cast<std::size_t>(len));
            i += static_cast<std::size_t>(len);
        }

        if (!run.empty())
            runs.push_back({ run, run_needs_cjk });
    }

    /// 行高：主字体与 CJK 补充字体取较大者，避免中文那行压到下一行
    static int line_skip_with_cjk(TTF_Font *font, TTF_Font *cjk) {
        int skip = font ? TTF_FontLineSkip(font) : 0;
        if (cjk)
            skip = std::max(skip, TTF_FontLineSkip(cjk));

        return skip > 0 ? skip : 24;
    }

    /// 单行高度：同上，取较大者
    static int font_height_with_cjk(TTF_Font *font, TTF_Font *cjk) {
        int height = font ? TTF_FontHeight(font) : 0;
        if (cjk)
            height = std::max(height, TTF_FontHeight(cjk));

        return height > 0 ? height : 24;
    }

    /// 文本在屏幕上的像素宽度（已考虑 CJK 分段）
    static int measure_cjk_text(TTF_Font *font, TTF_Font *cjk, const std::string &text) {
        std::vector<cjk_text_run> runs;
        split_cjk_text_runs(font, cjk, text, runs);

        int width = 0;
        for (const cjk_text_run &run : runs) {
            TTF_Font *use_font = pick_cjk_run_font(font, cjk, run.needs_cjk);
            if (!use_font)
                continue;

            int w = 0;
            int h = 0;
            if (TTF_SizeUTF8(use_font, run.text.c_str(), &w, &h) == 0)
                width += w;
        }

        return width;
    }

    /**
     * @brief 带 CJK 回退的文本绘制（左对齐），返回画完之后的 x 坐标。
     *
     * 两支字体都没有的字形会退回主字体渲染成豆腐块 —— 和之前的行为一致。
     */
    /// 文本位图缓存。
    ///
    /// `TTF_RenderUTF8_Blended` 是整个菜单里最贵的一步：一帧要画几十段文字
    /// （标题、卡片名、元信息、底栏、提示），实测单帧 25ms，其中绝大部分是它。
    /// 菜单文字高度重复（同样的应用名、同样的按钮文案每帧都画），
    /// 按（字体指针 + 颜色 + 文本）缓存成位图，重复帧直接 blit。
    struct text_surface_cache_entry {
        SDL_Surface *surface = nullptr;
    };

    static std::map<std::string, text_surface_cache_entry> &text_surface_cache() {
        static std::map<std::string, text_surface_cache_entry> cache;
        return cache;
    }

    static void text_surface_cache_clear() {
        auto &cache = text_surface_cache();

        for (auto &entry : cache) {
            if (entry.second.surface) {
                SDL_FreeSurface(entry.second.surface);
            }
        }

        cache.clear();
    }

    static int draw_text_cjk(SDL_Surface *canvas, TTF_Font *font, TTF_Font *cjk,
        const std::string &text, int x, int y, SDL_Color color) {
        if (!canvas || text.empty())
            return x;

        std::vector<cjk_text_run> runs;
        split_cjk_text_runs(font, cjk, text, runs);

        const int max_ascent = std::max(font ? TTF_FontAscent(font) : 0,
            cjk ? TTF_FontAscent(cjk) : 0);

        for (const cjk_text_run &run : runs) {
            TTF_Font *use_font = pick_cjk_run_font(font, cjk, run.needs_cjk);
            if (!use_font)
                continue;

            // 键里带上字体指针和颜色：换了字号/配色就是另一条缓存
            char key_prefix[48];
            std::snprintf(key_prefix, sizeof(key_prefix), "%p|%02X%02X%02X|",
                static_cast<void *>(use_font), color.r, color.g, color.b);

            std::string key = key_prefix;
            key += run.text;

            auto &cache = text_surface_cache();
            auto it = cache.find(key);

            SDL_Surface *s = nullptr;

            if (it != cache.end()) {
                s = it->second.surface;
            } else {
                // 上限保护：菜单文字种类有限，超过就直接整体丢弃重来
                if (cache.size() > 800) {
                    text_surface_cache_clear();
                }

                s = TTF_RenderUTF8_Blended(use_font, run.text.c_str(), color);

                if (s) {
                    SDL_SetSurfaceBlendMode(s, SDL_BLENDMODE_BLEND);
                }

                text_surface_cache()[key] = text_surface_cache_entry{ s };
            }

            if (!s)
                continue;

            const int baseline_offset = (max_ascent > 0) ? (max_ascent - TTF_FontAscent(use_font)) : 0;
            SDL_Rect dst = { x, y + baseline_offset, s->w, s->h };
            SDL_BlitSurface(s, nullptr, canvas, &dst);
            x += s->w;
        }

        return x;
    }

    /// 以 center_x 为中心画一行（CJK 回退）
    static void draw_text_cjk_centered(SDL_Surface *canvas, TTF_Font *font, TTF_Font *cjk,
        const std::string &text, const int center_x, const int y, SDL_Color color) {
        if (!canvas || text.empty())
            return;

        const int width = measure_cjk_text(font, cjk, text);
        draw_text_cjk(canvas, font, cjk, text, center_x - width / 2, y, color);
    }

    /// 右对齐画一行（CJK 回退）
    static void draw_text_cjk_right(SDL_Surface *canvas, TTF_Font *font, TTF_Font *cjk,
        const std::string &text, const int right_x, const int y, SDL_Color color) {
        if (!canvas || text.empty())
            return;

        const int width = measure_cjk_text(font, cjk, text);
        draw_text_cjk(canvas, font, cjk, text, right_x - width, y, color);
    }

    /// 手柄按键 → 菜单用的 SDL 键码
    static SDL_Keycode switch_menu_key_from_button(const Uint8 button) {
        switch (button) {
        case SDL_CONTROLLER_BUTTON_DPAD_UP:
            return SDLK_UP;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
            return SDLK_DOWN;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
            return SDLK_LEFT;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
            return SDLK_RIGHT;
        case SDL_CONTROLLER_BUTTON_BACK:    // 物理 －
            // 启动器里 = 系统菜单；模拟器内由 on_key_press 转成「打开快捷菜单」
            return SDLK_BACKSPACE;
#if defined(__SWITCH__)
        // Switch 的物理按键是任天堂布局：A 在右侧、B 在下侧、Y 在左侧、X 在上侧。
        // SDL 用的是 Xbox 命名（A=下、B=右、X=左、Y=上），所以物理 A 报上来是
        // SDL 的 B。实测：按物理 B 触发 SDLK_RETURN、按物理 A 触发 SDLK_ESCAPE，
        // 玩家会觉得「确认 / 返回反了」。这里按**物理位置**重新映射。
        case SDL_CONTROLLER_BUTTON_B:   // 物理 A（右）：确认 / 启动
            return SDLK_RETURN;
        // 摇杆按下（L3 / R3）也当确认用。
        //
        // 之前这两个键完全没映射，某些应用里「确认」只能用 A，
        // 而 A 在应用内又被映射成数字 5，遇到只认软键/选择键的界面就没有入口。
        // 摇杆按下平时用不到，拿来当确认最合适。
        case SDL_CONTROLLER_BUTTON_LEFTSTICK:
        case SDL_CONTROLLER_BUTTON_RIGHTSTICK:
            return SDLK_RETURN;
        case SDL_CONTROLLER_BUTTON_A:   // 物理 B（下）：返回 / 退出
            return SDLK_ESCAPE;
        case SDL_CONTROLLER_BUTTON_START:   // 物理 ＋
            // 注意：这里**不能**返回 SDLK_ESCAPE。原来 ＋ 和物理 B 一起映射成
            // ESCAPE，在启动器里按 ＋ 等于直接退出进程 —— 玩家以为要看键位说明，
            // 结果整个模拟器没了，看起来就是「按 ＋ 闪退」。
            return SDLK_F1;
        // 物理 X / Y：启动器里对应胶囊工具栏的两个功能按钮
        // （触摸能达到，但座机模式手柄没有触摸，留个等价入口）。
        // 应用内它们仍然是数字 3 / 1，那条路径在 on_key_press，不经过这里。
        case SDL_CONTROLLER_BUTTON_Y:   // 物理 X（上）：安装应用
            return SDLK_F2;
        case SDL_CONTROLLER_BUTTON_X:   // 物理 Y（左）：安装固件
            return SDLK_F3;
#else
        case SDL_CONTROLLER_BUTTON_A:
        case SDL_CONTROLLER_BUTTON_LEFTSTICK:
        case SDL_CONTROLLER_BUTTON_RIGHTSTICK:
            return SDLK_RETURN;
        case SDL_CONTROLLER_BUTTON_X:
            // 切换「只看自己装的应用 / 连固件自带的系统应用一起看」
            return SDLK_TAB;
        case SDL_CONTROLLER_BUTTON_B:
        case SDL_CONTROLLER_BUTTON_START:
            return SDLK_ESCAPE;
#endif
        default:
            return SDLK_UNKNOWN;
        }
    }

    /// OSD 菜单底部固定的三行键位说明（不参与上下选择）
    static const char *const kOsdInfoLines[] = {
        "A:5  B:0  X:3  Y:1    L/R: 左软键 / 右软键",
        "＋:9  －:7  ZL:*  ZR:#",
        "十字键: 方向键(兼 2/4/6/8)      ＋＋－: 打开本菜单",
    };

    /// OSD 菜单的可选项（下标要和 show_osd_menu 里的处理对应）
    enum switch_osd_item {
        // 「2468 当方向键」这一项已移除：十字键本来就固定发 2/4/6/8，
        // 这个开关留着只会让人以为能切换映射。
        switch_osd_rotate = 0,
        switch_osd_scale = 1,
        switch_osd_volume = 2,
        switch_osd_fps = 3,
#if defined(__SWITCH__)
        switch_osd_left_softkey,
#endif
        switch_osd_resume,
        switch_osd_quit_app,
        switch_osd_item_count
    };

    /**
     * @brief 结束当前前台应用（OSD 里的「退出应用」）。
     *
     * 只杀 exe 路径和刚启动的那个应用一致的进程：不能盲杀「非 Z: 盘的进程」，
     * 那会把装在 C:/E: 上的系统服务一起带走。
     */
    static void switch_terminate_running_app(emulator_state &state) {
        kernel_system *kern = state.symsys ? state.symsys->get_kernel_system() : nullptr;
        const std::u16string want = common::utf8_to_ucs2(state.running_app_path);

        // 只取文件名（switch_file_name 定义在 Switch 专用块里，这里自己切一下）
        const std::size_t slash = state.running_app_path.find_last_of("/\\");
        const std::string app_name = (slash == std::string::npos)
            ? state.running_app_path : state.running_app_path.substr(slash + 1);
        const std::u16string want_name = common::utf8_to_ucs2(app_name);

        int killed = 0;

        std::vector<kernel::process *> targets;

        if (kern && !want.empty()) {
            for (auto &obj : kern->get_process_list()) {
                auto *pr = reinterpret_cast<kernel::process *>(obj.get());
                if (!pr || (pr->get_exit_type() != kernel::entity_exit_type::pending))
                    continue;

                const std::u16string exe = pr->get_exe_path();
                const std::size_t exe_slash = exe.find_last_of(u"\\/");
                const std::u16string exe_name = (exe_slash == std::u16string::npos)
                    ? exe : exe.substr(exe_slash + 1);

                // 先按完整路径比；路径对不上（盘符/大小写差异）再退一步只比文件名
                bool match = (common::compare_ignore_case(exe, want) == 0)
                    || (!want_name.empty()
                        && (common::compare_ignore_case(exe_name, want_name) == 0));

                // N-Gage (playserver.exe) 会拉起 ngiplay* / NAF* 等伴随进程；
                // 只杀主进程会导致它们常驻内核，下次重开 N-Gage 时新旧实例冲突卡死。
                if (!match && (common::compare_ignore_case(want_name, u"playserver.exe") == 0)) {
                    const std::string exe_name_l = common::lowercase_string(common::ucs2_to_utf8(exe_name));
                    if ((exe_name_l.rfind("ngiplay", 0) == 0)
                        || (exe_name_l.rfind("nafauthsrvr", 0) == 0)
                        || (exe_name_l.rfind("nafimpssrvr", 0) == 0)
                        || (exe_name_l.rfind("nafservicemanagersrvr", 0) == 0)
                        || (exe_name_l == "ngiinstaller.exe")
                        || (exe_name_l == "accontrol.exe")) {
                        match = true;
                    }
                }

                if (!match)
                    continue;

                pr->increase_access_count();
                targets.push_back(pr);
            }
        }

        for (kernel::process *pr : targets) {
            const std::u16string exe = pr->get_exe_path();
            LOG_INFO(FRONTEND_CMDLINE, "Terminating app process: {}", common::ucs2_to_utf8(exe));
            log::flush_log();

            pr->kill(kernel::entity_exit_type::terminate, u"KERN-EXEC", 3);

            LOG_INFO(FRONTEND_CMDLINE, "  process kill returned: {}",
                common::ucs2_to_utf8(exe));
            log::flush_log();

            pr->decrease_access_count();
            killed++;
        }

        if (killed == 0) {
            LOG_WARN(FRONTEND_CMDLINE,
                "Quit app: no running process matches '{}', only leaving the emulator loop",
                state.running_app_path);
        }

        // 兜底：即使进程表里没找到，也让主循环退回启动器，别卡在应用里
        //
        // 这行是「app_exited 到底被谁置真」的关键取证点：实机上曾出现过
        // 「新应用启动后立刻弹『应用已退出』，但没有任何 App process exited 日志」，
        // 说明置真不是来自退出回调，只可能来自这里或首帧超时。带上路径和帧数就能区分。
        LOG_WARN(FRONTEND_CMDLINE, "app_exited <- quit_app (path='{}' frames={} killed={})",
            state.running_app_path, state.emu_frames.load(std::memory_order_relaxed), killed);

        state.app_exited.store(true);
    }

    /**
     * @brief 回收「已经退出、线程也退干净」的进程对象。
     *
     * 实机日志：跑完一个应用后 `App exited; 5 process(es) still alive in kernel`，
     * 下一个应用在 `(5 process(es) in kernel before launch)` 的环境里起不来 ——
     * 这些进程 exit_type 已经不是 pending，但对象还挂在 kernel 的 processes_ 里。
     *
     * 只在**没有应用在跑**的时候由模拟器线程调用，所以不会有别人还在用这些句柄。
     * 三道保险：非 pending、线程数已归零、不是内核进程。
     */
    static void switch_reap_dead_processes(emulator_state &state) {
        kernel_system *kern = state.symsys ? state.symsys->get_kernel_system() : nullptr;
        if (!kern)
            return;

        std::vector<kernel::process *> dead;

        for (auto &obj : kern->get_process_list()) {
            auto *pr = reinterpret_cast<kernel::process *>(obj.get());
            if (!pr)
                continue;

            if (pr->get_exit_type() == kernel::entity_exit_type::pending)
                continue;   // 还活着

            if (pr->get_thread_count() != 0)
                continue;   // 还有线程没退干净，强删会留下悬空引用

            if (pr->is_kernel_process())
                continue;   // 内核侧进程不动

            dead.push_back(pr);
        }

        if (dead.empty())
            return;

        // **绝对不要在这里 kern->destroy(pr)。**
        //
        // kernel_system::destroy() 是「access_count 归零」时才该走的路径：它不检查
        // 引用计数，直接 erase 并析构对象。而调度器可能还持有 crr_process、或者
        // 就绪队列里还挂着这个进程的 thread 指针 —— 强删之后下一次 reschedule
        // 就是空指针解引用（实机 2168-0002，崩在 switch_context）。
        //
        // 而且「跑完一个应用还剩 4~5 个进程」本来就是正常的：那些是 Symbian 的
        // 系统服务（AknIconSrv / ecomserver 之类），本来就该常驻。
        // 换不了应用的真正原因是窗口服务器的 client 没被销毁（见 window_server::detach）。
        for (kernel::process *pr : dead) {
            LOG_INFO(FRONTEND_CMDLINE, "  leftover dead process: {} (threads={})",
                pr->name(), pr->get_thread_count());
        }
    }

    // Render OSD overlay content to an RGBA pixel buffer (CPU-side, no SDL_Renderer).
    // The graphics thread picks this up in draw_screen_impl and draws it as a GL texture.
    static void render_osd_pixels(emulator_state &state, TTF_Font *font, TTF_Font *font_cjk,
            int menu_w, int menu_h, int pad, const char *rotate_name, const std::string &softkey_label,
            const int selected_item) {
        SDL_Surface *canvas = SDL_CreateRGBSurface(0, menu_w, menu_h, 32,
            0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);
        if (!canvas) return;

        SDL_FillRect(canvas, nullptr, SDL_MapRGBA(canvas->format, 0, 0, 0, 180));

        Uint32 white_col = SDL_MapRGBA(canvas->format, 255, 255, 255, 255);
        SDL_Rect borders[] = {
            { 0, 0, menu_w, 2 },
            { 0, menu_h - 2, menu_w, 2 },
            { 0, 0, 2, menu_h },
            { menu_w - 2, 0, 2, menu_h }
        };
        for (auto &b : borders) SDL_FillRect(canvas, &b, white_col);

        SDL_Color white = { 255, 255, 255, 255 };
        SDL_Color yellow = { 255, 230, 80, 255 };
        SDL_Color green = { 0, 255, 0, 255 };
        const int line_h = line_skip_with_cjk(font, font_cjk) * 3 / 2;

        auto draw_row = [&](int row, const std::string &label_text, const std::string &value_text) {
            const int y = pad + row * line_h;
            draw_text_cjk(canvas, font, font_cjk, label_text, pad, y,
                row == selected_item ? yellow : white);

            if (value_text.empty())
                return;

            const int value_w = measure_cjk_text(font, font_cjk, value_text);
            draw_text_cjk(canvas, font, font_cjk, value_text, menu_w - pad - value_w, y, green);
        };

        char rotate_buf[32];
        snprintf(rotate_buf, sizeof(rotate_buf), "<  %s  >", rotate_name);
        draw_row(switch_osd_rotate, "旋转角度:", rotate_buf);
        draw_row(switch_osd_scale, "画面比例:",
            state.stretch_to_fill.load() ? "<  铺满屏幕  >" : "<  保持比例  >");

        char vol_buf[32];
        snprintf(vol_buf, sizeof(vol_buf), "<  %d%%  >", state.conf.audio_master_volume);
        draw_row(switch_osd_volume, "系统音量:", vol_buf);
        draw_row(switch_osd_fps, "帧率显示:",
            state.show_fps_overlay.load() ? "<  开  >" : "<  关  >");
#if defined(__SWITCH__)
        draw_row(switch_osd_left_softkey, "左软键模式", softkey_label);
#endif
        draw_row(switch_osd_resume, "继续游戏", "");
        draw_row(switch_osd_quit_app, "退出应用", "");

        {
            const std::lock_guard<std::mutex> guard(state.osd_mutex);
            state.osd_w = menu_w;
            state.osd_h = menu_h;
            state.osd_pixels.resize(menu_w * menu_h * 4);
            std::memcpy(state.osd_pixels.data(), canvas->pixels, menu_w * menu_h * 4);
            state.osd_texture_dirty = true;
        }

        SDL_FreeSurface(canvas);
    }

    /// OSD 面板尺寸（show_osd_menu 和启动时预建纹理共用，必须一致）
    static void switch_osd_panel_size(const int win_w, const int win_h, TTF_Font *font,
        TTF_Font *font_cjk, int &menu_w, int &menu_h, int &pad) {
        const int line_h = line_skip_with_cjk(font, font_cjk) * 3 / 2;
        pad = std::max(14, win_h / 25);

        menu_w = std::min(win_w - 24, std::min(win_w * 3 / 4, 560));

        // 上下各留 pad
        menu_h = line_h * switch_osd_item_count + pad * 2;
    }

    static void switch_render_fps_overlay(emulator_state &state, int fps) {
        if ((state.fps_w <= 0) || (state.fps_h <= 0)) {
            return;
        }

        if (!switch_ensure_ttf()) {
            return;
        }

        int win_h = 0;
        if (state.window) {
            int win_w = 0;
            SDL_GetWindowSize(state.window->get_sdl_window(), &win_w, &win_h);
        }
        const int font_size = std::max(14, (win_h > 0 ? win_h : 720) / 32);
        TTF_Font *font = get_ui_font_cached(font_size);
        if (!font) {
            return;
        }

        SDL_Surface *canvas = SDL_CreateRGBSurface(0, state.fps_w, state.fps_h, 32,
            0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);
        if (!canvas) {
            return;
        }

        SDL_FillRect(canvas, nullptr, SDL_MapRGBA(canvas->format, 12, 16, 24, 185));

        char buf[32];
        std::snprintf(buf, sizeof(buf), "FPS: %d", fps);

        const SDL_Color fg = (fps >= 25) ? SDL_Color{ 110, 240, 140, 255 }
            : ((fps >= 15) ? SDL_Color{ 255, 220, 90, 255 } : SDL_Color{ 255, 110, 110, 255 });
        SDL_Surface *txt = TTF_RenderUTF8_Blended(font, buf, fg);
        if (txt) {
            SDL_Rect dst = {
                std::max(0, (state.fps_w - txt->w) / 2),
                std::max(0, (state.fps_h - txt->h) / 2),
                txt->w, txt->h
            };
            SDL_SetSurfaceBlendMode(txt, SDL_BLENDMODE_BLEND);
            SDL_BlitSurface(txt, nullptr, canvas, &dst);
            SDL_FreeSurface(txt);
        }

        {
            const std::lock_guard<std::mutex> guard(state.fps_mutex);
            state.fps_pixels.resize(state.fps_w * state.fps_h * 4);
            std::memcpy(state.fps_pixels.data(), canvas->pixels, state.fps_w * state.fps_h * 4);
            state.fps_texture_dirty.store(true);
        }

        SDL_FreeSurface(canvas);
    }

    /**
     * @brief 启动时（图形线程还闲着）把 OSD 纹理建好。
     *
     * 运行时再 create_bitmap 会发同步命令，UI 线程阻塞等图形线程，而图形线程
     * 可能卡在 eglSwapBuffers 等合成器 —— 合成器只在主线程泵事件时才跑 → 死锁。
     */
    static void switch_precreate_osd_texture(emulator_state &state) {
        if (!state.window || !state.graphics_driver)
            return;

        if (!switch_ensure_ttf())
            return;

        int win_w = 0;
        int win_h = 0;
        SDL_GetWindowSize(state.window->get_sdl_window(), &win_w, &win_h);

        if ((win_w <= 0) || (win_h <= 0))
            return;

        const int font_size = std::max(14, win_h / 25);

        TTF_Font *font = get_ui_font_cached(font_size);
        if (!font)
            return;

        TTF_Font *font_cjk = get_cjk_font_cached(font_size);

        int menu_w = 0;
        int menu_h = 0;
        int pad = 0;
        switch_osd_panel_size(win_w, win_h, font, font_cjk, menu_w, menu_h, pad);

        state.osd_texture = drivers::create_bitmap(state.graphics_driver.get(),
            eka2l1::vec2(menu_w, menu_h), 32);
        state.osd_w = menu_w;
        state.osd_h = menu_h;

        const int fps_font_size = std::max(14, win_h / 32);
        TTF_Font *fps_font = get_ui_font_cached(fps_font_size);
        int fps_tw = 88;
        int fps_th = 24;
        if (fps_font) {
            TTF_SizeUTF8(fps_font, "FPS: 999", &fps_tw, &fps_th);
        }
        state.fps_w = std::max(108, fps_tw + 16);
        state.fps_h = std::max(28, fps_th + 10);
        state.fps_texture = drivers::create_bitmap(state.graphics_driver.get(),
            eka2l1::vec2(state.fps_w, state.fps_h), 32);
        state.fps_pixels.assign(state.fps_w * state.fps_h * 4, 0);

        LOG_INFO(FRONTEND_CMDLINE, "OSD texture pre-created ({}x{})", menu_w, menu_h);
        log::flush_log();
    }

    // OSD settings menu — renders to pixel buffer, drawn by the GL pipeline in draw_screen_impl.
    // 旧的自绘叠加式 OSD（保留代码备查，不再调用）。
    //
    // 它需要把 OSD 面板合成进 guest 帧里，也就是必须让模拟器线程调用
    // draw_screen_impl()；实机上这一步会和 guest/图形线程互锁 —— 按出菜单后
    // 整机不动、日志戛然而止。新版见文件后面的 show_osd_menu()。
    static void switch_set_app_rotation(const std::uint32_t uid, const int rotation);

    [[maybe_unused]] static void switch_osd_menu_legacy(emulator_state &state) {
        static const char *rotate_names[] = { "0", "90", "180", "270" };
        static const int rotate_values[] = { 0, 90, 180, 270 };
        static const int ROTATE_COUNT = 4;

        if (!switch_ensure_ttf()) return;

        SDL_Window *sdl_win = state.window->get_sdl_window();
        int win_w, win_h;
        SDL_GetWindowSize(sdl_win, &win_w, &win_h);

        int font_size = std::max(14, win_h / 25);

        // 字体按字号缓存：TTF_OpenFontRW 会把整支共享字体读进内存再建 FT_Face，
        // 每次打开都重做一遍的话，按菜单要等好几秒才弹出来。
        TTF_Font *font = get_ui_font_cached(font_size);
        if (!font) { return; }

        // 菜单文案是中文，需要 CJK 补充字体（桌面端没有这个机制，返回 nullptr 即可）
        TTF_Font *font_cjk = get_cjk_font_cached(font_size);

        int pad = font_size;
        int menu_w = 0;
        int menu_h = 0;

        switch_osd_panel_size(win_w, win_h, font, font_cjk, menu_w, menu_h, pad);

        if (state.osd_texture == 0 || state.osd_w != menu_w || state.osd_h != menu_h) {
            // **绝对不要在这里 create_bitmap / destroy_bitmap。**
            //
            // 这两个都是同步命令（UI 线程阻塞等图形线程），而图形线程这时可能正卡在
            // eglSwapBuffers 等合成器回收 buffer —— 合成器只在主线程泵事件时才跑，
            // 于是两边互等，整机卡死（实机：游戏里按出快捷菜单就再也不动了，
            // 日志停在 chord 那行，什么都没打印）。
            //
            // 纹理在开机时按当时的窗口尺寸预建（switch_precreate_osd_texture）。
            // 尺寸对不上（比如中途切换了底座/掌机模式）就干脆不开菜单，
            // 让人还能继续玩，而不是把模拟器冻住。
            LOG_WARN(FRONTEND_CMDLINE,
                "OSD skipped: texture {}x{} != panel {}x{} (restart emulator to rebuild it)",
                state.osd_w, state.osd_h, menu_w, menu_h);

            return;
        }

        int rot_idx = 0;
        int cur = state.host_rotation.load();
        for (int i = 0; i < ROTATE_COUNT; i++) {
            if (rotate_values[i] == cur) { rot_idx = i; break; }
        }
        std::string softkey_label;
#if defined(__SWITCH__)
        // Pin the selection while the menu is open, including for child applications.
        namespace softkey = epoc::left_softkey;
        const auto focused_uid = softkey::focused_uid.load();
        const auto softkey_uid = focused_uid ? focused_uid : state.running_app_uid.load();
        auto softkey_mode = softkey::settings.get(softkey_uid);
        auto update_softkey_label = [&](bool saved) {
            if (!softkey_uid) {
                softkey_label = "无应用";
                return;
            }
            const bool compatible = softkey::down_up_only(softkey_uid, softkey_mode);
            const char *name = softkey_mode == softkey::mode::automatic
                ? (compatible ? "自动（兼容）" : "自动（标准）")
                : (compatible ? "兼容" : "标准");
            softkey_label = fmt::format("< {}{} >", name, saved ? "" : " 未保存");
        };
        update_softkey_label(true);
#endif
        int selected_item = 0;

        render_osd_pixels(state, font, font_cjk, menu_w, menu_h, pad, rotate_names[rot_idx], softkey_label, selected_item);
        state.osd_visible.store(true);

        // 让模拟器线程补一帧。
        //
        // OSD 是「画在 guest 帧之上」的，正常靠应用重绘时的 draw_screen_impl 一起合成。
        // 但 N-Gage（以及不少原生应用）在等输入时**完全不重绘**：此时 osd_visible /
        // osd_texture_dirty 都设了，却没有任何人调用合成 —— 画面停在上一帧，按键又被
        // 本模态循环吃掉，表现就是「按 ＋－ 卡住、菜单弹不出来」。
        //
        // 注意：这里**只能置请求**，绝不能直接调 draw_screen_impl —— UI 线程直接合成
        // 会和模拟器线程抢图形/内核状态，实机上就是一按 OSD 直接闪退。
        auto force_present = [&state]() { state.request_screen_redraw.store(true); };

        force_present();

        // Switch 上没有键盘，只能靠手柄；主循环那套映射在这里不走
        // （这里是自己抽事件的模态循环），所以显式补一次打开手柄。
        state.window->ensure_controller();

        // 把队列里剩下的事件丢掉再进模态循环。
        //
        // 打开菜单的是「＋ 和 － 同时按」这个和弦：＋ 的按下已经被 on_key_press
        // 消费掉了，但 － 的按下还在队列里 —— 进到本循环后它会被映射成 BACKSPACE，
        // 而 BACKSPACE 正好是关闭键，于是菜单刚弹出就被自己关掉（用户看到的就是
        // 「按了没反应 / 闪一下就没了」）。这里先清空，和弦的余波不会影响菜单。
        {
            SDL_Event stale;
            while (SDL_PollEvent(&stale)) {
                if (stale.type == SDL_QUIT) {
                    state.should_emu_quit.store(true);
                    return;
                }
            }
        }

        bool running = true;
        bool quit_app = false;
        std::uint32_t osd_stall_begin_ms = 0;
        std::uint32_t osd_refresh_tick = 0;

        LOG_INFO(FRONTEND_CMDLINE, "OSD: menu opened");
        log::flush_log();

        while (running) {
            SDL_Event ev;
            while (SDL_PollEvent(&ev)) {
                if (ev.type == SDL_QUIT) {
                    state.should_emu_quit.store(true);
                    running = false;
                    break;
                }

                if (ev.type == SDL_CONTROLLERDEVICEADDED || ev.type == SDL_JOYDEVICEADDED) {
                    state.window->ensure_controller();
                    continue;
                }

                // 键盘和手柄都接受：手柄按键按物理位置翻成菜单键码
                SDL_Keycode key = SDLK_UNKNOWN;
                if (ev.type == SDL_KEYDOWN && !ev.key.repeat)
                    key = ev.key.keysym.sym;
                else if (ev.type == SDL_CONTROLLERBUTTONDOWN)
                    key = switch_menu_key_from_button(ev.cbutton.button);

                if (key == SDLK_UNKNOWN)
                    continue;

                const auto action = remap_numeric_keypad_to_dpad(key);
#if defined(__SWITCH__)
                if (selected_item == switch_osd_left_softkey &&
                    (action == SDLK_LEFT || action == SDLK_RIGHT || action == SDLK_RETURN || action == SDLK_KP_ENTER)) {
                    if (softkey_uid) {
                        softkey_mode = softkey::cycle(softkey_mode, action == SDLK_LEFT ? -1 : 1);
                        const bool saved = softkey::settings.set(softkey_uid, softkey_mode);
                        update_softkey_label(saved);
                        LOG_INFO(FRONTEND_CMDLINE, "Left softkey uid=0x{:08X} mode={} saved={}",
                            softkey_uid, static_cast<int>(softkey_mode), saved);
                        render_osd_pixels(state, font, font_cjk, menu_w, menu_h, pad,
                            rotate_names[rot_idx], softkey_label, selected_item);
                        force_present();
                    }
                    continue;
                }
#endif
                switch (action) {
                case SDLK_UP:
                    selected_item = (selected_item - 1 + switch_osd_item_count) % switch_osd_item_count;
                    render_osd_pixels(state, font, font_cjk, menu_w, menu_h, pad, rotate_names[rot_idx], softkey_label, selected_item);
                    break;
                case SDLK_DOWN:
                    selected_item = (selected_item + 1) % switch_osd_item_count;
                    render_osd_pixels(state, font, font_cjk, menu_w, menu_h, pad, rotate_names[rot_idx], softkey_label, selected_item);
                    break;
                case SDLK_LEFT:
                    if (selected_item == switch_osd_rotate) {
                        rot_idx = (rot_idx - 1 + ROTATE_COUNT) % ROTATE_COUNT;
                        state.host_rotation.store(rotate_values[rot_idx]);
                        if (state.running_app_uid.load() != 0) {
                            switch_set_app_rotation(state.running_app_uid.load(), rotate_values[rot_idx]);
                        }
                    } else if (selected_item == switch_osd_scale) {
                        state.stretch_to_fill.store(!state.stretch_to_fill.load());
                    } else if (selected_item == switch_osd_volume) {
                        const int vol = std::max(0, state.conf.audio_master_volume - 10);
                        state.conf.audio_master_volume = vol;
                        if (state.audio_driver) {
                            state.audio_driver->master_volume(static_cast<std::uint32_t>(vol));
                        }
                    } else if (selected_item == switch_osd_fps) {
                        const bool next_fps = !state.show_fps_overlay.load();
                        state.show_fps_overlay.store(next_fps);
                        if (next_fps) {
                            state.fps_last_sample_ms = 0;
                            switch_render_fps_overlay(state, state.fps_current);
                        }
                    }
                    render_osd_pixels(state, font, font_cjk, menu_w, menu_h, pad, rotate_names[rot_idx], softkey_label, selected_item);
                    break;
                case SDLK_RIGHT:
                    if (selected_item == switch_osd_rotate) {
                        rot_idx = (rot_idx + 1) % ROTATE_COUNT;
                        state.host_rotation.store(rotate_values[rot_idx]);
                        if (state.running_app_uid.load() != 0) {
                            switch_set_app_rotation(state.running_app_uid.load(), rotate_values[rot_idx]);
                        }
                    } else if (selected_item == switch_osd_scale) {
                        state.stretch_to_fill.store(!state.stretch_to_fill.load());
                    } else if (selected_item == switch_osd_volume) {
                        const int vol = std::min(100, state.conf.audio_master_volume + 10);
                        state.conf.audio_master_volume = vol;
                        if (state.audio_driver) {
                            state.audio_driver->master_volume(static_cast<std::uint32_t>(vol));
                        }
                    } else if (selected_item == switch_osd_fps) {
                        const bool next_fps = !state.show_fps_overlay.load();
                        state.show_fps_overlay.store(next_fps);
                        if (next_fps) {
                            state.fps_last_sample_ms = 0;
                            switch_render_fps_overlay(state, state.fps_current);
                        }
                    }
                    render_osd_pixels(state, font, font_cjk, menu_w, menu_h, pad, rotate_names[rot_idx], softkey_label, selected_item);
                    break;
                case SDLK_F1:   // 物理 ＋（switch_menu_key_from_button 现在返回 F1）
                case SDLK_F5:
                case SDLK_ESCAPE:
                case SDLK_BACKSPACE:    // 物理 －
                    running = false;
                    break;
                case SDLK_RETURN:
                case SDLK_KP_ENTER:
                    if (selected_item == switch_osd_quit_app) {
                        running = false;
                        quit_app = true;
                    } else if (selected_item == switch_osd_scale) {
                        state.stretch_to_fill.store(!state.stretch_to_fill.load());
                        render_osd_pixels(state, font, font_cjk, menu_w, menu_h, pad, rotate_names[rot_idx], softkey_label, selected_item);
                    } else if (selected_item == switch_osd_fps) {
                        const bool next_fps = !state.show_fps_overlay.load();
                        state.show_fps_overlay.store(next_fps);
                        if (next_fps) {
                            state.fps_last_sample_ms = 0;
                            switch_render_fps_overlay(state, state.fps_current);
                        }
                        render_osd_pixels(state, font, font_cjk, menu_w, menu_h, pad, rotate_names[rot_idx], softkey_label, selected_item);
                    } else {
                        running = false;
                    }
                    break;
                default:
                    break;
                }
            }

            // 合成请求节流到 ~5Hz。
            //
            // 原来是每 16ms 请求一次，模拟器线程稍慢一点就会一直挂着未消费的请求，
            // 被下面的看门狗判成「卡住」→ 菜单自己关掉（实机：OSD 弹出后一闪就没）。
            // 现在每 12 帧（约 200ms）才请求一次，看门狗放宽到 8 秒。
            if (++osd_refresh_tick % 12 == 0) {
                force_present();
            }

            // 兜底：模拟器线程 8 秒都没消费掉重绘请求，说明它真的卡住了。
            if (state.request_screen_redraw.load()) {
                if (osd_stall_begin_ms == 0) {
                    osd_stall_begin_ms = SDL_GetTicks();
                } else if (SDL_GetTicks() - osd_stall_begin_ms > 8000) {
                    LOG_WARN(FRONTEND_CMDLINE,
                        "OSD: emulator thread stalled (redraw request pending 8s), closing menu");
                    log::flush_log();
                    break;
                }
            } else {
                osd_stall_begin_ms = 0;
            }

            SDL_Delay(16);
        }

        state.osd_visible.store(false);
        state.conf.serialize(false);

        LOG_INFO(FRONTEND_CMDLINE, "OSD: menu closed");
        log::flush_log();

        // 菜单收起后也补一帧，避免屏幕上留着最后一帧 OSD（应用不重绘时尤其明显）
        force_present();

        // 模态循环里松手的 ＋/－ 事件收不到，退出时清一次和弦状态，
        // 否则「另一次单按」会被误判成和弦，菜单自己又弹出来。
        reset_plus_minus_chord();

        // 关掉 OSD 之后再杀进程：菜单本身要先把纹理撤掉
        // 只置请求：真正遍历进程表 + kill 交给模拟器线程（跨线程做会崩）
        if (quit_app) {
            LOG_INFO(FRONTEND_CMDLINE, "OSD: quit app requested");
            log::flush_log();
            state.request_quit_app.store(true);
        }
    }

    static void utf8_erase_last_char(std::string &s) {
        if (s.empty())
            return;
        std::size_t i = s.size() - 1;
        while (i > 0 && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80)
            i--;
        s.erase(i);
    }

    static std::string fit_utf8_line_to_width(TTF_Font *font, const std::string &text, int max_px) {
        if (!font || text.empty())
            return text;
        int w = 0, h = 0;
        TTF_SizeUTF8(font, text.c_str(), &w, &h);
        if (w <= max_px)
            return text;
        std::string elided = text;
        const std::string prefix = "...";
        while (elided.size() > 1) {
            utf8_erase_last_char(elided);
            std::string trial = prefix + elided;
            TTF_SizeUTF8(font, trial.c_str(), &w, &h);
            if (w <= max_px)
                return trial;
        }
        return prefix;
    }

    static bool path_has_extension_icase(const std::string &path, const std::string &ext) {
        const std::string lower = common::lowercase_string(path);
        return lower.size() >= ext.size() &&
            lower.compare(lower.size() - ext.size(), ext.size(), ext) == 0;
    }

    struct wizard_dirent {
        std::string name;
        bool is_dir;
    };

    static std::string wizard_normalize_dir(std::string p) {
        while (p.size() > 1 && p.back() == '/')
            p.pop_back();
        if (p.empty())
            return "/";
        return p;
    }

    static std::string wizard_parent_dir(const std::string &path) {
        std::string p = wizard_normalize_dir(path);
        if (p == "/")
            return "/";
        const auto pos = p.find_last_of('/');
        if (pos == std::string::npos)
            return "/";
        if (pos == 0)
            return "/";
        return p.substr(0, pos);
    }

    static std::string wizard_join(const std::string &dir, const std::string &name) {
        if (dir.empty() || dir == "/")
            return std::string("/") + name;
        if (dir.back() == '/')
            return dir + name;
        return dir + "/" + name;
    }

    static void wizard_load_listing(const std::string &dir, std::vector<wizard_dirent> &out) {
        out.clear();
        const std::string norm = wizard_normalize_dir(dir);
        if (norm != "/")
            out.push_back({ "..", true });

        // make_directory_iterator treats a path without a trailing slash as "parent + filename filter".
        // Keep directory paths slash-terminated so nested folders are opened directly.
        const std::string iter_dir = (norm == "/" || norm.back() == '/') ? norm : (norm + "/");
        auto iterator = common::make_directory_iterator(iter_dir, "");
        if (!iterator || !iterator->is_valid()) {
            return;
        }

        common::dir_entry ent;
        while (iterator->next_entry(ent) == 0) {
            if (ent.name == "." || ent.name == "..")
                continue;
            const std::string full_path = wizard_join(norm, ent.name);
            const bool isd = (ent.type == common::file_type::FILE_DIRECTORY) || common::is_dir(full_path);
            out.push_back({ ent.name, isd });
        }

        std::sort(out.begin(), out.end(), [](const wizard_dirent &a, const wizard_dirent &b) {
            if (a.name == "..")
                return true;
            if (b.name == "..")
                return false;
            if (a.is_dir != b.is_dir)
                return a.is_dir > b.is_dir;
            return a.name < b.name;
        });
    }

    static bool wizard_try_install(emulator_state &state, const std::string &rpkg_path,
        const std::string &rom_path, std::string &status_msg, Uint32 &status_until_ms) {
        std::string err;
        if (!common::exists(rpkg_path)) {
            status_msg = "RPKG file not found.";
            status_until_ms = SDL_GetTicks() + 5000;
            return false;
        }
        if (!path_has_extension_icase(rpkg_path, ".rpkg")) {
            status_msg = "RPKG must be a .rpkg file.";
            status_until_ms = SDL_GetTicks() + 5000;
            return false;
        }
        if (!common::exists(rom_path)) {
            status_msg = "ROM file not found.";
            status_until_ms = SDL_GetTicks() + 5000;
            return false;
        }
        if (!install_device_files(state, rpkg_path, rom_path, &err)) {
            status_msg = err;
            status_until_ms = SDL_GetTicks() + 8000;
            return false;
        }
        state.bootstrap_system_with_device();
        state.init_event.set();
        return true;
    }

#if defined(__SWITCH__)
    // -------------------------------------------------------------------------
    // Switch 无 UI 启动路径
    //
    // devkitPro 的 SDL2 switch 视频驱动没有实现 CreateWindowFramebuffer，
    // SDL_RENDERER_SOFTWARE 在 Switch 上必然创建失败，所以所有基于
    // SDL_Renderer 的界面（文件选择器 / 设备安装向导 / 应用启动器 / OSD）
    // 在 Switch 上都跑不起来。这里改用「约定目录 + 文本配置」代替 UI：
    //
    //   sdmc:/switch/nseka2l1/firmware/    放 *.rpkg + *.rom，首次启动自动装设备
    //   sdmc:/switch/nseka2l1/packages/    放 *.sis / *.sisx，启动时自动安装
    //   sdmc:/switch/nseka2l1/autorun.txt  第一行写应用 UID(0x...) 或长名称；
    //                                      留空 / 不存在则启动 applist 里的第一个应用
    // -------------------------------------------------------------------------
    static std::string switch_data_path(const std::string &relative) {
        std::string result = SWITCH_DATA_ROOT;
        result += "/";
        result += relative;
        return result;
    }

    /**
     * @brief 启动耗时打点。
     *
     * 日志本身没有时间戳，想知道「开机到主界面」每一段各花多久只能自己记。
     * 第一次调用时的时刻当作零点（main 一进来就调一次），之后每处都打相对毫秒。
     */
    static void switch_boot_mark(const char *stage) {
        static const std::uint32_t t0 = SDL_GetTicks();
        LOG_INFO(FRONTEND_CMDLINE, "[boot] {:>6} ms  {}", SDL_GetTicks() - t0, stage);
    }

    static std::vector<std::string> switch_list_files(const std::string &dir,
        const std::vector<std::string> &exts) {
        std::vector<std::string> result;

        std::string scan_dir = dir;
        if (scan_dir.empty() || scan_dir.back() != '/')
            scan_dir += "/";

        auto iterator = common::make_directory_iterator(scan_dir, "");
        if (!iterator || !iterator->is_valid())
            return result;

        // detail 默认 false 时 entry.type 不会被填充（是未初始化的栈内容），
        // 拿它判断目录会随机漏文件。这里显式打开 detail。
        iterator->detail = true;

        common::dir_entry entry = {};
        while (iterator->next_entry(entry) == 0) {
            if (entry.type == common::file_type::FILE_DIRECTORY)
                continue;

            for (const std::string &ext : exts) {
                if (path_has_extension_icase(entry.name, ext)) {
                    result.push_back(scan_dir + entry.name);
                    break;
                }
            }
        }

        std::sort(result.begin(), result.end());
        return result;
    }

    static bool switch_auto_install_device(emulator_state &state) {
        device_manager *dvcmngr = state.symsys->get_device_manager();
        if (dvcmngr->total() > 0)
            return true;

        const std::string dir = switch_data_path("firmware/");
        const std::vector<std::string> rpkgs = switch_list_files(dir, { ".rpkg" });
        const std::vector<std::string> roms = switch_list_files(dir, { ".rom" });

        if (rpkgs.empty() || roms.empty()) {
            LOG_ERROR(FRONTEND_CMDLINE,
                "No device installed, and {} does not contain both a .rpkg and a .rom file", dir);
            return false;
        }

        LOG_INFO(FRONTEND_CMDLINE, "Auto installing device from {} + {}", rpkgs[0], roms[0]);

        std::string err;
        if (!install_device_files(state, rpkgs[0], roms[0], &err)) {
            LOG_ERROR(FRONTEND_CMDLINE, "Auto device installation failed: {}", err);
            return false;
        }

        state.bootstrap_system_with_device();
        LOG_INFO(FRONTEND_CMDLINE, "Device installed, system bootstrapped");
        return true;
    }

    /// 取文件大小，失败返回 -1
    static long long switch_file_size(const std::string &path) {
        std::ifstream stream(path, std::ios::binary | std::ios::ate);
        if (!stream)
            return -1;

        return static_cast<long long>(stream.tellg());
    }

    /// 取路径里的文件名（不含目录）
    static std::string switch_file_name(const std::string &path) {
        const std::size_t slash = path.find_last_of("/\\");
        return (slash == std::string::npos) ? path : path.substr(slash + 1);
    }

    /**
     * @brief 把 packages/ 里的 SIS 装到 E:。
     *
     * 之前是每次启动都重装一遍。SIS 安装会覆盖目标文件、还会重置
     * `E:\private\<uid>\` 下的数据，而且拖慢启动。这里用
     * `installed/<文件名>.<大小>.done` 当标记：同名同大小就跳过，
     * 换了新版本（大小变了）或者删掉标记才会重装。
     */
    static void switch_auto_install_packages(emulator_state &state) {
        if (!state.symsys->get_kernel_system())
            return;

        const std::vector<std::string> packages = switch_list_files(switch_data_path("packages/"),
            { ".sis", ".sisx" });

        if (packages.empty())
            return;

        const std::string marker_dir = switch_data_path("installed/");
        common::create_directories(marker_dir);

        for (const std::string &path : packages) {
            const long long size = switch_file_size(path);
            const std::string marker = marker_dir + switch_file_name(path) + "."
                + std::to_string(size) + ".done";

            if (common::exists(marker)) {
                LOG_INFO(FRONTEND_CMDLINE, "Package already installed, skipping: {}", path);
                continue;
            }

            LOG_INFO(FRONTEND_CMDLINE, "Installing package: {}", path);
            const int result = state.symsys->install_package(common::utf8_to_ucs2(path), drive_e);

            if (result != 0) {
                LOG_ERROR(FRONTEND_CMDLINE, "Failed to install {} (error {})", path, result);
                continue;
            }

            FILE *f = common::open_c_file(marker, "wb");
            if (f)
                fclose(f);
        }
    }

    /**
     * @brief 给 main() 用的日志包装。
     *
     * main() 在全局作用域，LOG_* 宏展开后引用的是未限定的 log_class /
     * log_class_to_string，直接用会编译不过。凡是 main() 里要写进 EKA2L1.log
     * 的内容都走这个函数。
     */
    static void switch_log_error(const std::string &msg) {
        LOG_ERROR(FRONTEND_CMDLINE, "{}", msg);
    }

    static void switch_log_info(const std::string &msg) {
        LOG_INFO(FRONTEND_CMDLINE, "{}", msg);
    }

    /// 读取 autorun.txt 第一行（去掉首尾空白）；文件不存在或为空则返回空串
    static std::string switch_read_autorun() {
        std::string wanted;
        std::ifstream stream(switch_data_path("autorun.txt"));
        if (!stream)
            return wanted;

        std::getline(stream, wanted);

        const std::size_t first = wanted.find_first_not_of(" \t\r\n");
        const std::size_t last = wanted.find_last_not_of(" \t\r\n");
        wanted = (first == std::string::npos) ? std::string() : wanted.substr(first, last - first + 1);
        return wanted;
    }

    /**
     * @brief 这条登记项的标题是不是「不可用」。
     *
     * 两种情况：
     *   1. 纯空白；
     *   2. 没解析成功的资源键，比如 `qtn_gmt_power_on_password_title`
     *      —— 本地化 rsc 没找到时会直接把键名当标题，显示出来很难看。
     */
    static bool switch_app_name_is_blank(apa_app_registry &reg) {
        const std::string name = common::ucs2_to_utf8(reg.mandatory_info.long_caption.to_std_string(nullptr));

        if (name.find_first_not_of(" \t\r\n") == std::string::npos)
            return true;

        if ((name.rfind("qtn_", 0) == 0) || (name.rfind("txt_", 0) == 0))
            return true;

        return false;
    }

    /**
     * @brief 这条登记项本身是否「像一个能点的应用」。
     *
     * 这里只做与来源无关的基础校验，区分「固件自带」和「用户自己装的」
     * 交给 switch_is_user_installed_app()。
     */
    static bool switch_is_valid_app_entry(apa_app_registry &reg) {
        // uid 为 0 的都是注册表里的空壳
        if (reg.mandatory_info.uid == 0)
            return false;

        // 注册成 DLL 的条目没有可执行体，点了必然启动失败
        if (reg.caps.flags & apa_capability::built_as_dll)
            return false;

        // 标题和执行体同时为空 —— 只有 _reg.rsc 没有 app/exe 的空条目
        if (switch_app_name_is_blank(reg) && reg.mandatory_info.app_path.to_std_string(nullptr).empty())
            return false;

        return true;
    }

    /**
     * @brief 是不是「用户自己装的」应用。
     *
     * 固件自带的应用（电话、设置、信息、Quickoffice……）全部注册在只读的 Z: 上，
     * 而 packages/ 里装进去的 SIS 注册文件落在 c:\private\10003a3f\import\apps\，
     * 也就是 land_drive == C（或 D/E）。用这条区分比 is_hidden 可靠得多：
     * 固件里一堆正常应用也把 is_hidden 标成 1，之前 Live Sudoku 被筛掉就是这个原因。
     */
    static bool switch_is_user_installed_app(apa_app_registry &reg) {
        return reg.land_drive != drive_z;
    }

    /**
     * @brief 判断一个应用登记项是否值得列进主界面 / 能否被启动。
     *
     * get_registerations() 里混着 DLL、插件、后台服务、只有 _reg.rsc 没有可执行体
     * 的空条目（标题为空 → 界面上显示成 0x0000），一个固件能凑出上百条。
     *
     * 规则和 Android / Qt 前端的默认视图一致：非 Z: 的一律列；Z: 盘只列
     * 「预装应用」（uid >= 0x10300000）且没被标成 hidden 的条目 —— 设置 / 电话 /
     * 各种服务器（uid < 0x10300000）在模拟器里点了也没用（多数只画两帧就退），
     * 所以不再提供「显示全部系统应用」的入口。
     */
    static bool switch_is_launchable_app(apa_app_registry &reg) {
        if (!switch_is_valid_app_entry(reg))
            return false;

        // 没有可执行体的登记（纯服务 / 只有图标的占位条目）点了必然失败
        if (reg.mandatory_info.app_path.to_std_string(nullptr).empty())
            return false;

        if (common::lowercase_ucs2_string(
                path_extension(reg.mandatory_info.app_path.to_std_string(nullptr))) == u".dll")
            return false;

        // 标成 hidden 的登记不列 —— 所有盘符都判断。
        // 实测：N-Gage 平台装完会额外注册 4 个 hidden=1 的内部组件
        //   ngiplay0x20003b78.exe / NgiInstaller.exe / AcControl.exe
        // 它们只是平台的零件，不是给玩家点的；Android / Qt 前端也是全局过滤。
        if (reg.caps.is_hidden)
            return false;

        // 没有标题的条目（界面上只能显示成 0xUID）同样不是应用
        if (switch_app_name_is_blank(reg))
            return false;

        // 固件里的核心系统组件（设置 / 电话 / 各种服务器）
        if ((reg.land_drive == drive_z) && (reg.mandatory_info.uid < 0x10300000))
            return false;

        return true;
    }

    static bool switch_auto_launch_app(emulator_state &state) {
        kernel_system *kern = state.symsys->get_kernel_system();
        applist_server *svr = kern ? reinterpret_cast<applist_server *>(
            kern->get_by_name<service::server>(
                get_app_list_server_name_by_epocver(kern->get_epoc_version()))) : nullptr;

        if (!svr) {
            LOG_ERROR(FRONTEND_CMDLINE, "App list server unavailable, nothing to launch");
            return false;
        }

        const std::string wanted = switch_read_autorun();

        emulator_state *emu = &state;

        if (wanted.size() > 2 && wanted[0] == '0' && (wanted[1] == 'x' || wanted[1] == 'X')) {
            const std::uint32_t uid = common::pystr(wanted).as_int<std::uint32_t>();
            apa_app_registry *registry = svr->get_registration(uid);

            if (registry) {
                epoc::apa::command_line cmd;
                cmd.launch_cmd_ = epoc::apa::command_create;
                svr->launch_app(*registry, cmd, nullptr, [emu](kernel::process *pr) {
                    on_app_process_exit(emu, pr);
                });

                LOG_INFO(FRONTEND_CMDLINE, "Auto launched app by UID {}", wanted);
                return true;
            }

            LOG_WARN(FRONTEND_CMDLINE, "App UID {} not found, falling back to the first app", wanted);
        }

        for (auto &reg : svr->get_registerations()) {
            // 不筛的话这里会随手挑到一条 DLL/插件登记，启动必然失败
            if (!switch_is_launchable_app(reg))
                continue;

            const std::string name = common::ucs2_to_utf8(reg.mandatory_info.long_caption.to_std_string(nullptr));

            if (!wanted.empty() && name != wanted)
                continue;

            epoc::apa::command_line cmd;
            cmd.launch_cmd_ = epoc::apa::command_create;

            if (!svr->launch_app(reg, cmd, nullptr, [emu](kernel::process *pr) {
                    on_app_process_exit(emu, pr);
                })) {
                continue;
            }

            LOG_INFO(FRONTEND_CMDLINE, "Auto launched app: {}", name);
            return true;
        }

        LOG_ERROR(FRONTEND_CMDLINE, "No launchable app found (autorun.txt = \"{}\")", wanted);
        return false;
    }

    // =========================================================================
    // Switch 主界面
    //
    // Switch 上拿不到 SDL_Renderer（switch 视频驱动没有 CreateWindowFramebuffer），
    // 所以整屏 UI 先在内存里用 SDL_Surface + SDL_ttf 画成 RGBA 位图，再当作一张
    // 全屏纹理交给 graphics driver 绘制。这条路径与 OSD 菜单完全一致，
    // 不需要第二个 GL 上下文，也不会和图形线程抢窗口。
    // =========================================================================

    // ---------------------------------------------------------------------
    // 游玩统计
    //
    // 主界面卡下方要显示「42 分钟 / 上次游玩: 26-07-16 10时38分」，
    // 这里用一个极小的纯文本存储，不碰配置系统：
    //   playstats.txt      每行 `uid 累计秒数 上次游玩时间戳`
    //   playstats.session  一行 `uid 本次启动时间戳`，回到主界面时结账
    // 文件缺失 / 内容损坏一律当作「没有记录」，绝不影响启动界面。
    // ---------------------------------------------------------------------

    struct switch_play_stat {
        std::uint64_t seconds = 0;
        std::int64_t last_played = 0;
    };

    static std::string switch_play_stats_path() {
        return switch_data_path("playstats.txt");
    }

    static std::string switch_play_session_path() {
        return switch_data_path("playstats.session");
    }

    static std::map<std::uint32_t, switch_play_stat> switch_load_play_stats() {
        std::map<std::uint32_t, switch_play_stat> stats;

        std::ifstream in(switch_play_stats_path());
        if (!in) {
            return stats;
        }

        std::uint32_t uid = 0;
        unsigned long long seconds = 0;
        long long last_played = 0;

        while (in >> uid >> seconds >> last_played) {
            switch_play_stat stat;
            stat.seconds = seconds;
            stat.last_played = last_played;
            stats[uid] = stat;
        }

        return stats;
    }

    static void switch_save_play_stats(const std::map<std::uint32_t, switch_play_stat> &stats) {
        std::ofstream out(switch_play_stats_path(), std::ios::trunc);
        if (!out) {
            return;
        }

        for (const auto &entry : stats) {
            out << entry.first << ' ' << entry.second.seconds << ' '
                << entry.second.last_played << '\n';
        }
    }

    /// 应用启动成功时记下起点（同时先刷新「上次游玩」，防止中途直接关机丢失）
    static void switch_play_stats_begin(const std::uint32_t uid) {
        const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));

        std::map<std::uint32_t, switch_play_stat> stats = switch_load_play_stats();
        stats[uid].last_played = now;
        switch_save_play_stats(stats);

        std::ofstream out(switch_play_session_path(), std::ios::trunc);
        if (!out) {
            return;
        }

        out << uid << ' ' << now << '\n';
    }

    /// 回到主界面：把本次会话时长累加到对应 UID，并刷新「上次游玩」
    static void switch_play_stats_finish() {
        // 本进程第一次回到主界面时如果还有 session 文件，说明上次是「玩到一半
        // 直接关机 / 熄屏断电」：那段时长算不准（可能跨了几个小时），直接丢弃。
        static bool first_time_in_process = true;
        const bool discard_session = first_time_in_process;
        first_time_in_process = false;

        const std::string session_path = switch_play_session_path();

        std::ifstream in(session_path);
        if (!in) {
            return;
        }

        std::uint32_t uid = 0;
        long long start = 0;

        if (!(in >> uid >> start)) {
            in.close();
            common::remove(session_path);
            return;
        }

        in.close();
        common::remove(session_path);

        if (discard_session) {
            return;
        }

        const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
        std::int64_t elapsed = now - static_cast<std::int64_t>(start);

        if (elapsed < 0) {
            elapsed = 0;
        }
        // 改过系统时间时差值会变得离谱，超过 12 小时的不当真
        if (elapsed > 12 * 3600) {
            elapsed = 12 * 3600;
        }

        std::map<std::uint32_t, switch_play_stat> stats = switch_load_play_stats();
        switch_play_stat &stat = stats[uid];
        stat.seconds += static_cast<std::uint64_t>(elapsed);
        stat.last_played = now;

        switch_save_play_stats(stats);
    }

    struct switch_menu_item {
        std::string name;
        std::uint32_t uid = 0;
        std::uint64_t play_seconds = 0;
        std::int64_t last_played = 0;

        /// 启动所需的最小信息（缓存下来，开机不必等注册表扫描就能启动）
        std::string app_path;
        int land_drive = 0;
    };

    /// 应用列表的磁盘缓存（只存菜单需要的字段）。
    ///
    /// 开机时后台要扫 167 个 `_reg.rsc`（约 8 秒）。有了这份缓存，
    /// 主界面可以**立刻**显示上次的应用列表，等后台扫完再静默替换，
    /// 不会出现「开机后空列表干等几秒」。
    static std::string switch_menu_items_cache_path() {
        return switch_data_path("cache/menu_items.bin");
    }

    static bool switch_load_menu_items_cache(std::vector<switch_menu_item> &items) {
        FILE *f = common::open_c_file(switch_menu_items_cache_path(), "rb");

        if (!f) {
            return false;
        }

        char magic[5] = {};
        std::uint32_t count = 0;

        if ((std::fread(magic, 1, 4, f) != 4) || (std::memcmp(magic, "EKM2", 4) != 0)
            || (std::fread(&count, sizeof(count), 1, f) != 1) || (count == 0) || (count > 4096)) {
            std::fclose(f);
            return false;
        }

        items.clear();
        items.reserve(count);

        for (std::uint32_t i = 0; i < count; i++) {
            switch_menu_item item;

            std::uint32_t name_len = 0;

            if ((std::fread(&item.uid, sizeof(item.uid), 1, f) != 1)
                || (std::fread(&name_len, sizeof(name_len), 1, f) != 1) || (name_len > 1024)) {
                items.clear();
                std::fclose(f);
                return false;
            }

            item.name.resize(name_len);

            if ((name_len > 0) && (std::fread(&item.name[0], 1, name_len, f) != name_len)) {
                items.clear();
                std::fclose(f);
                return false;
            }

            if ((std::fread(&item.play_seconds, sizeof(item.play_seconds), 1, f) != 1)
                || (std::fread(&item.last_played, sizeof(item.last_played), 1, f) != 1)) {
                items.clear();
                std::fclose(f);
                return false;
            }

            std::uint32_t path_len = 0;

            if ((std::fread(&path_len, sizeof(path_len), 1, f) != 1) || (path_len > 1024)) {
                items.clear();
                std::fclose(f);
                return false;
            }

            item.app_path.resize(path_len);

            if ((path_len > 0) && (std::fread(&item.app_path[0], 1, path_len, f) != path_len)) {
                items.clear();
                std::fclose(f);
                return false;
            }

            if (std::fread(&item.land_drive, sizeof(item.land_drive), 1, f) != 1) {
                items.clear();
                std::fclose(f);
                return false;
            }

            items.push_back(std::move(item));
        }

        std::fclose(f);

        if (!items.empty()) {
            const std::map<std::uint32_t, switch_play_stat> stats = switch_load_play_stats();
            if (!stats.empty()) {
                for (auto &item : items) {
                    const auto found = stats.find(item.uid);
                    if (found != stats.end()) {
                        item.play_seconds = found->second.seconds;
                        item.last_played = found->second.last_played;
                    }
                }
            }

            std::sort(items.begin(), items.end(),
                [](const switch_menu_item &a, const switch_menu_item &b) {
                    if (a.last_played != b.last_played) {
                        return a.last_played > b.last_played;
                    }
                    return a.name < b.name;
                });
        }

        return !items.empty();
    }

    static void switch_save_menu_items_cache(const std::vector<switch_menu_item> &items) {
        if (items.empty()) {
            return;
        }

        common::create_directories(switch_data_path("cache/"));

        FILE *f = common::open_c_file(switch_menu_items_cache_path(), "wb");

        if (!f) {
            return;
        }

        const std::uint32_t count = static_cast<std::uint32_t>(items.size());
        std::fwrite("EKM2", 1, 4, f);
        std::fwrite(&count, sizeof(count), 1, f);

        for (const switch_menu_item &item : items) {
            const std::uint32_t name_len = static_cast<std::uint32_t>(item.name.size());
            const std::uint32_t path_len = static_cast<std::uint32_t>(item.app_path.size());

            std::fwrite(&item.uid, sizeof(item.uid), 1, f);
            std::fwrite(&name_len, sizeof(name_len), 1, f);

            if (name_len > 0) {
                std::fwrite(item.name.data(), 1, name_len, f);
            }

            std::fwrite(&item.play_seconds, sizeof(item.play_seconds), 1, f);
            std::fwrite(&item.last_played, sizeof(item.last_played), 1, f);

            std::fwrite(&path_len, sizeof(path_len), 1, f);

            if (path_len > 0) {
                std::fwrite(item.app_path.data(), 1, path_len, f);
            }

            std::fwrite(&item.land_drive, sizeof(item.land_drive), 1, f);
        }

        std::fclose(f);
    }

    /// 图标磁盘缓存。
    ///
    /// 图标要从注册表 + MIF/SVG 里解析，开机后必须等 7 秒的注册表扫描。
    /// 把渲染好的小图标按 `cache/icons/<uid>_<size>.bmp` 存一份，
    /// 下次开机**不用等扫描**就能把卡片画完整（不再出现「先文字卡、后补图标」）。
    static std::string switch_icon_cache_path(const std::uint32_t uid, const int size) {
        return switch_data_path(fmt::format("cache/icons/{:08X}_{}.bmp", uid, size));
    }

    static SDL_Surface *switch_icon_load_cached(const std::uint32_t uid, const int size) {
        const std::string path = switch_icon_cache_path(uid, size);
        FILE *f = common::open_c_file(path, "rb");

        if (!f) {
            return nullptr;
        }

        std::fclose(f);

        SDL_Surface *surf = SDL_LoadBMP(path.c_str());

        if (surf) {
            SDL_SetSurfaceBlendMode(surf, SDL_BLENDMODE_BLEND);
        }

        return surf;
    }

    static void switch_icon_save_cached(const std::uint32_t uid, const int size, SDL_Surface *surf) {
        if (!surf) {
            return;
        }

        common::create_directories(switch_data_path("cache/icons/"));
        SDL_SaveBMP(surf, switch_icon_cache_path(uid, size).c_str());
    }

    /// 每个应用各自记住屏幕旋转角度。
    ///
    /// 存储格式极简（`cache/app_rotation.txt`，每行 `uid rotation`），
    /// 因为只需要「按 uid 记住一个 0/90/180/270」。
    static std::map<std::uint32_t, int> &switch_app_rotation_map() {
        static std::map<std::uint32_t, int> map;
        static bool loaded = false;

        if (!loaded) {
            loaded = true;

            std::ifstream in(switch_data_path("cache/app_rotation.txt"));
            unsigned int uid = 0;
            int rot = 0;
            while (in >> uid >> rot) {
                map[static_cast<std::uint32_t>(uid)] = rot;
            }
        }

        return map;
    }

    static int switch_get_app_rotation(const std::uint32_t uid, const int fallback) {
        auto &map = switch_app_rotation_map();
        auto it = map.find(uid);

        if (it == map.end()) {
            return fallback;
        }

        return it->second;
    }

    static void switch_set_app_rotation(const std::uint32_t uid, const int rotation) {
        auto &map = switch_app_rotation_map();
        map[uid] = rotation;

        common::create_directories(switch_data_path("cache/"));

        std::ofstream out(switch_data_path("cache/app_rotation.txt"), std::ios::trunc);
        if (!out) {
            return;
        }

        for (const auto &entry : map) {
            out << entry.first << ' ' << entry.second << '\n';
        }
    }

    /// 收集 applist 里的应用（按名称排序）
    ///
    /// 只列「自己装的（非 Z: 盘）」和「固件预装应用（Z: 盘 uid >= 0x10300000）」，
    /// 和 Android / Qt 前端的默认视图一致。固件核心组件（设置 / 电话 / 各种服务器）
    /// 在模拟器里没有使用价值（多数只画两帧就退回），不再提供显示入口。
    /// 应用列表缓存。
    ///
    /// 注册表扫描实测一次 6.5 秒（167 个 `_reg.rsc`，每个都要 open + 解析 + 找本地化
    /// 资源），而**每次回到主菜单都会重新收集一次** —— 从游戏退回来那几秒全耗在这里。
    /// 除非显式刷新（工具栏「刷新列表」/ 安装 / 卸载），否则直接复用上一次结果。
    static std::vector<switch_menu_item> g_app_list_cache;
    static bool g_app_list_cache_valid = false;

    static void switch_invalidate_app_cache() {
        g_app_list_cache_valid = false;
        g_app_list_cache.clear();
    }

    static void switch_collect_apps(emulator_state &state, std::vector<switch_menu_item> &items) {
        // 命中缓存：直接返回，跳过整轮注册表扫描
        if (g_app_list_cache_valid) {
            items = g_app_list_cache;
            return;
        }

        // 索引还没完成：先用磁盘缓存把上次的列表显示出来。
        //
        // 绝不能让 UI 线程在这里同步等——那一等就是 8 秒（实机开机黑屏的直接原因）。
        // 缓存也读不到时才显示空列表，扫完由主循环重新收集。
        if (!state.registry_scan_done.load()) {
            items.clear();

            if (!switch_load_menu_items_cache(items)) {
                items.clear();

                // **没有磁盘缓存时必须补一次后台扫描。**
                //
                // 现在开机路径已经不再主动扫描（列表优先读 cache/menu_items.bin），
                // 于是「第一次启动 / 清了缓存 / 换了 data 目录」这种情况下列表会
                // 永远是空的，而且没有任何东西会去触发扫描 —— 主界面看起来就是
                // 一个应用都没有的僵局。
                state.request_registry_scan.store(true);
            }

            return;
        }

        items.clear();

        kernel_system *kern = state.symsys ? state.symsys->get_kernel_system() : nullptr;
        if (!kern)
            return;

        applist_server *svr = reinterpret_cast<applist_server *>(
            kern->get_by_name<service::server>(
                get_app_list_server_name_by_epocver(kern->get_epoc_version())));

        if (!svr)
            return;

        // 不能把 get_registerations() 原样全列出来，判定规则见 switch_is_launchable_app()
        int total = 0;
        int skipped = 0;
        int user_count = 0;
        int ware_count = 0;
        std::string ware_names;   // 预装应用名字，拼一行方便和 Android 列表比对

        for (auto &reg : svr->get_registerations()) {
            total++;

            if (!switch_is_launchable_app(reg)) {
                skipped++;
                continue;
            }

            switch_menu_item item;
            item.uid = reg.mandatory_info.uid;

            // 启动所需信息：写进缓存后，开机不必等注册表扫描就能 launch
            item.app_path = common::ucs2_to_utf8(
                reg.mandatory_info.app_path.to_std_string(nullptr));
            item.land_drive = static_cast<int>(reg.land_drive);

            if (switch_app_name_is_blank(reg)) {
                item.name = fmt::format("(0x{:08X})", item.uid);
            } else {
                item.name = common::ucs2_to_utf8(reg.mandatory_info.long_caption.to_std_string(nullptr));
            }

            if (switch_is_user_installed_app(reg)) {
                user_count++;

                // 用户装的包数量很少，逐条打出来，出问题时一眼能看出是
                // 被哪条规则筛掉了（app_path 为空 / 被标成 DLL / 盘符不对）
                LOG_INFO(FRONTEND_CMDLINE,
                    "  [user] 0x{:08X} \"{}\" drive={} hidden={} dll={} path={}",
                    item.uid, item.name, static_cast<int>(reg.land_drive),
                    reg.caps.is_hidden,
                    (reg.caps.flags & apa_capability::built_as_dll) ? "yes" : "no",
                    common::ucs2_to_utf8(reg.mandatory_info.app_path.to_std_string(nullptr)));
            } else {
                ware_count++;
                if (!ware_names.empty())
                    ware_names += ", ";
                ware_names += item.name;
            }

            items.push_back(std::move(item));
        }

        // 挂上「游玩时长 / 上次游玩」，主界面卡下方直接显示
        const std::map<std::uint32_t, switch_play_stat> stats = switch_load_play_stats();
        if (!stats.empty()) {
            for (auto &item : items) {
                const auto found = stats.find(item.uid);
                if (found == stats.end()) {
                    continue;
                }

                item.play_seconds = found->second.seconds;
                item.last_played = found->second.last_played;
            }
        }

        std::sort(items.begin(), items.end(),
            [](const switch_menu_item &a, const switch_menu_item &b) {
                if (a.last_played != b.last_played) {
                    return a.last_played > b.last_played;
                }
                return a.name < b.name;
            });

        LOG_INFO(FRONTEND_CMDLINE,
            "App list: {} shown (user={}, ware={}) of {} registrations, {} invalid",
            items.size(), user_count, ware_count, total, skipped);

        LOG_INFO(FRONTEND_CMDLINE, "  [ware] {}", ware_names.empty() ? "(none)" : ware_names);

        // 缓存起来：从游戏退回主菜单时直接复用，省掉整轮 6.5 秒的注册表扫描
        g_app_list_cache = items;
        g_app_list_cache_valid = true;

        // 落盘一份：下次开机在后台扫描完成前，先用这份把界面填满
        switch_save_menu_items_cache(items);
    }

    /// 主界面卡下方的平台徽标（对应参考图里的「GBA」位置）
    static std::string switch_platform_badge(emulator_state &state) {
        kernel_system *kern = state.symsys ? state.symsys->get_kernel_system() : nullptr;
        if (!kern) {
            return "S60";
        }

        switch (kern->get_epoc_version()) {
        case epocver::epocu6:
            return "UIQ";
        case epocver::epoc6:
            return "S60v1";
        case epocver::epoc7:
            return "S60v2";
        case epocver::epoc80:
        case epocver::epoc81a:
        case epocver::epoc81b:
        case epocver::epoc93fp1:
        case epocver::epoc93fp2:
            return "S60v3";
        case epocver::epoc94:
            return "S60v5";
        case epocver::epoc95:
        case epocver::epoc10:
            return "Symbian";
        default:
            return "S60";
        }
    }

    static applist_server *switch_get_applist(emulator_state &state) {
        kernel_system *kern = state.symsys ? state.symsys->get_kernel_system() : nullptr;
        if (!kern)
            return nullptr;

        return reinterpret_cast<applist_server *>(kern->get_by_name<service::server>(
            get_app_list_server_name_by_epocver(kern->get_epoc_version())));
    }

    static bool switch_launch_app_by_uid(emulator_state &state, const std::uint32_t uid,
        const std::string &cached_app_path = std::string(), const int cached_land_drive = 0) {
        applist_server *svr = switch_get_applist(state);
        if (!svr)
            return false;

        apa_app_registry *registry = nullptr;
        apa_app_registry cached_reg;

        // **有缓存就完全不去问 applist。**
        //
        // 关键教训：`svr->get_registration(uid)` 在注册表还没扫描时会**触发一次懒加载**，
        // 那一等就是 7 秒多 —— 实机日志里 `launch_app()` 只用 962ms，
        // 但整个启动花了 8210ms，差额全部耗在这句查询上。
        // 现在只要缓存里带着 app_path，就直接用缓存拼出注册表对象，跳过查询。
        if (!cached_app_path.empty()) {
            cached_reg.mandatory_info.uid = uid;
            cached_reg.mandatory_info.app_path = common::utf8_to_ucs2(cached_app_path);
            cached_reg.land_drive = static_cast<drive_number>(cached_land_drive);

            registry = &cached_reg;
        } else {
            registry = svr->get_registration(uid);
        }

        if (!registry)
            return false;

        // 记录当前应用 uid，并套用它上次保存的旋转角度（未设置过时默认 0°）
        state.running_app_uid.store(uid);
        state.host_rotation.store(switch_get_app_rotation(uid, 0));

        epoc::apa::command_line cmd;
        cmd.launch_cmd_ = epoc::apa::command_create;

        LOG_INFO(FRONTEND_CMDLINE, "Launching UID 0x{:08X}: drive={} path={}", uid,
            static_cast<int>(registry->land_drive),
            common::ucs2_to_utf8(registry->mandatory_info.app_path.to_std_string(nullptr)));

        // 诊断：启动前内核里已有多少进程。连续启动应用时这个数应该保持稳定，
        // 一直涨就说明上一个应用的进程没被回收。
        if (kernel_system *kern_now = state.symsys ? state.symsys->get_kernel_system() : nullptr) {
            LOG_INFO(FRONTEND_CMDLINE, "  ({} process(es) in kernel before launch)",
                kern_now->get_process_list().size());
        }

        // 有没有「上一个应用」需要清理（必须在覆盖 running_app_path 之前判断）
        const bool had_previous_app = !state.running_app_path.empty();

        // 记下可执行路径：OSD 的「退出应用」要靠它在进程表里定位进程
        state.running_app_path = common::ucs2_to_utf8(registry->mandatory_info.app_path.to_std_string(nullptr));

        // **这里是 Switch 上真正的启动入口**（主界面 → switch_launch_app_by_uid）。
        // 之前只改了桌面启动器的 SDLK_RETURN 分支，那条路在 Switch 上根本不走，
        // 所以：
        //   1. app_exited 没有在启动前重置 —— 上一个应用留下的 true 被带进新应用，
        //      主循环一进去就退出，弹出「应用已退出」并跳回主界面；
        //   2. 退出回调没带代号（gen=0），过期通知过滤也不生效。
        // 实机取证：`Enter run loop: app_exited=true ... gen=0`。
        state.request_quit_app.store(false);
        state.app_exited.store(false);

        // 启动前先把**上一个应用留下的窗口客户端**清掉（当前已在 os_thread 上，直接清理）。
        if (had_previous_app) {
            if (state.winserv) {
                state.winserv->drop_all_clients();
            }
            switch_reap_dead_processes(state);
        }

        const std::uint32_t this_launch_gen = ++state.app_launch_gen;

        const std::uint32_t launch_call_begin_ms = SDL_GetTicks();

        const bool ok = svr->launch_app(*registry, cmd, nullptr,
            [emu = &state, this_launch_gen](kernel::process *pr) {
                on_app_process_exit(emu, pr, this_launch_gen);
            });

        LOG_INFO(FRONTEND_CMDLINE, "  launch_app() returned in {} ms (ok={})",
            SDL_GetTicks() - launch_call_begin_ms, ok ? "yes" : "no");

        if (!ok) {
            LOG_ERROR(FRONTEND_CMDLINE, "launch_app failed for UID 0x{:08X}", uid);
            return false;
        }

        LOG_INFO(FRONTEND_CMDLINE, "Launched app UID 0x{:08X}", uid);

        // 启动成功后立刻清一次 guest 屏幕缓冲区与屏幕纹理（不触发 present）
        if (state.winserv) {
            for (epoc::screen *scr = state.winserv->get_screens(); scr; scr = scr->next) {
                const std::lock_guard<std::mutex> guard(scr->screen_mutex);
                scr->clear();
                if (state.graphics_driver && scr->screen_texture) {
                    drivers::graphics_command_builder builder;
                    scr->redraw(builder, true);
                    drivers::command_list retrieved = builder.retrieve_command_list();
                    state.graphics_driver->submit_command_list(retrieved);
                }
            }
        }

        return true;
    }

    /**
     * @brief 主界面用的一套字体：每种字号都配一支 CJK 补充字体。
     *
     * 界面文案是中文，而 Switch 的 Standard 共享字体缺简体专用字形，
     * 所以标题 / 正文 / 小字三档都要有回退字体，不能只给应用名准备一份。
     */
    struct switch_ui_fonts {
        TTF_Font *title = nullptr;
        TTF_Font *body = nullptr;
        TTF_Font *small = nullptr;
        TTF_Font *cjk_title = nullptr;
        TTF_Font *cjk_body = nullptr;
        TTF_Font *cjk_small = nullptr;

        /// 按画布高度算字号并加载；返回主字体是否可用
        bool load(const int h) {
            const int title_pt = std::max(30, h / 16);
            const int body_pt = std::max(20, h / 30);
            const int small_pt = std::max(15, h / 44);

            // 主字体也走进程级缓存，界面收尾不再 TTF_CloseFont。
            //
            // 之前每个界面自己 open 一支、收尾再 close：一旦某个界面的字体指针
            // 在别处被关掉（或收尾顺序交错），下一屏再拿去 TTF_SizeUTF8 就是
            // use-after-free —— 实机上表现为「刚关掉主界面、准备显示正在启动时
            // 直接闪退（Instruction Abort，PC 跳到野地址）」。
            // 字号只有固定几档，常驻最多 6 支，换来的是整类崩溃消失。
            title = get_ui_font_cached(title_pt);
            body = get_ui_font_cached(body_pt);
            small = get_ui_font_cached(small_pt);

            cjk_title = get_cjk_font_cached(title_pt);
            cjk_body = get_cjk_font_cached(body_pt);
            cjk_small = get_cjk_font_cached(small_pt);

            return title != nullptr && body != nullptr;
        }

        /// 字体都是缓存的（进程常驻），这里只清指针，不能 TTF_CloseFont
        void close_main() {
            title = nullptr;
            body = nullptr;
            small = nullptr;

            cjk_title = nullptr;
            cjk_body = nullptr;
            cjk_small = nullptr;
        }
    };

    // 绘制原语定义在文件后半段，键位说明浮层要用，先声明
    static void switch_fill_round_rect(SDL_Surface *s, int x, int y, int w, int h,
        int radius, Uint32 color);
    static void switch_draw_round_rect_outline(SDL_Surface *s, int x, int y, int w, int h,
        int radius, int thickness, const Uint8 r, const Uint8 g, const Uint8 b, const Uint8 a);
    static void switch_fill_circle(SDL_Surface *s, int cx, int cy, int r, Uint32 color);
    static void switch_draw_circle_ring(SDL_Surface *s, const int cx, const int cy,
        const int radius, const int thickness, const Uint32 color);

    /// 手柄键位说明里的一个按键标记（小圆角方框 + 字母）
    static void switch_draw_key_badge(SDL_Surface *canvas, const switch_ui_fonts &fonts,
        const int cx, const int cy, const int size, const std::string &text) {
        switch_fill_round_rect(canvas, cx - size / 2, cy - size / 2, size, size, size / 3,
            SDL_MapRGBA(canvas->format, 46, 48, 56, 255));
        switch_draw_round_rect_outline(canvas, cx - size / 2, cy - size / 2, size, size, size / 3,
            std::max(2, size / 14), 226, 230, 240, 235);

        if (fonts.small) {
            const int text_h = font_height_with_cjk(fonts.small, fonts.cjk_small);
            draw_text_cjk_centered(canvas, fonts.small, fonts.cjk_small, text,
                cx, cy - text_h / 2, SDL_Color{ 240, 240, 246, 255 });
        }
    }

    /**
     * @brief 手柄键位说明：中间画一只 Switch Pro 轮廓，两侧列按键说明。
     *
     * 参考图那种排布比纯表格直观：玩家一眼能找到按键位置。
     * 任意键关掉（模态浮层）。
     */
    static SDL_Surface *switch_surface_from_rgba(const std::uint8_t *pixels, const int w,
        const int h, const int stride);
    static void switch_blit_scaled_smooth(SDL_Surface *canvas, SDL_Surface *src, const SDL_Rect &dst);

    /// 键位说明里的手柄图（Pro Controller 实物渲染图）。
    ///
    /// 手绘示意图在实机上看不清是手柄 —— 直接改用一张现成的图：
    /// `sdmc:/switch/nseka2l1/resources/help_pad.png`。图不在时自动退回手绘。
    static SDL_Surface *switch_help_pad_surface() {
        static SDL_Surface *cached = nullptr;
        static bool tried = false;

        if (tried) {
            return cached;
        }

        tried = true;

        const std::string path = switch_data_path("resources/help_pad.png");
        FILE *file = common::open_c_file(path, "rb");

        if (!file) {
            LOG_WARN(FRONTEND_CMDLINE, "Help pad image not found: {}", path);
            return nullptr;
        }

        int width = 0;
        int height = 0;
        int channels = 0;
        unsigned char *pixels = stbi_load_from_file(file, &width, &height, &channels, 4);
        std::fclose(file);

        if (!pixels || (width <= 0) || (height <= 0)) {
            if (pixels) {
                stbi_image_free(pixels);
            }

            return nullptr;
        }

        // 提亮：这张 Pro Controller 是黑色的，直接贴到深色界面上几乎看不出按键。
        // 与其垫一块白底（实机反馈「太突兀」），不如把图本身提亮 ——
        // 这样背景仍是深色，图里的按键轮廓却能看清。
        for (int i = 0; i < width * height; i++) {
            std::uint8_t *px = pixels + i * 4;

            for (int c = 0; c < 3; c++) {
                int value = static_cast<int>(px[c] * 3 / 2) + 52;

                if (value > 255) {
                    value = 255;
                }

                px[c] = static_cast<std::uint8_t>(value);
            }
        }

        cached = switch_surface_from_rgba(pixels, width, height, width * 4);
        stbi_image_free(pixels);

        if (cached) {
            SDL_SetSurfaceBlendMode(cached, SDL_BLENDMODE_BLEND);
        }

        LOG_INFO(FRONTEND_CMDLINE, "Help pad image loaded: {} ({}x{})", path, width, height);
        return cached;
    }

    static void switch_draw_help_overlay(SDL_Surface *canvas, const switch_ui_fonts &fonts) {
        const int w = canvas->w;
        const int h = canvas->h;

        // 整屏压暗
        {
            SDL_Rect full = { 0, 0, w, h };
            SDL_SetSurfaceBlendMode(canvas, SDL_BLENDMODE_BLEND);
            SDL_FillRect(canvas, &full, SDL_MapRGBA(canvas->format, 0, 0, 0, 226));
        }

        const SDL_Color col_title = { 246, 246, 250, 255 };
        const SDL_Color col_key = { 232, 236, 244, 255 };
        const SDL_Color col_desc = { 146, 148, 160, 255 };
        const SDL_Color col_dim = { 120, 122, 132, 255 };

        const Uint32 line_color = SDL_MapRGBA(canvas->format, 228, 230, 238, 255);
        const int lw = std::max(2, h / 320);

        draw_text_cjk_centered(canvas, fonts.title, fonts.cjk_title, "手柄键位说明",
            w / 2, std::max(12, h / 32), col_title);

        // ---- 纯文字键位表（不再画手柄、也不再用图片）----
        //
        // 手绘示意图和实物图都被实机判定「看不出/太突兀」，改用最直接的两列表格：
        // 左边按键、右边实际效果，全部按**代码里的真实映射**写。
        {
            struct help_row {
                const char *key;
                const char *desc;
            };

            // 内容严格按 emu_window_sdl2.cpp 的 gamepad_button_to_key()：
            //   物理 A→5  物理 B→0  物理 X→1  物理 Y→3
            //   L→左软键  R→右软键  ＋→9  －→7  摇杆按下→中间确认键
            //   十字键→只发数字 2/8/4/6（**不发方向键**）  摇杆→方向键（跟随旋转）
            static const help_row rows[] = {
                { "十字键", "数字 2/8/4/6（上 / 下 / 左 / 右）" },
                { "左 / 右摇杆", "方向键（跟随屏幕旋转）" },
                { "摇杆按下", "中间确认键" },
                { "物理 A", "数字 5" },
                { "物理 B", "数字 0" },
                { "物理 X", "数字 1" },
                { "物理 Y", "数字 3" },
                { "L / R", "左软键 / 右软键" },
                { "＋ / －", "数字 9 / 7" },
                { "＋ 长按", "打开本菜单" },
                // ZL/ZR 走的是**扳机轴**（handle_controller_axis），
                // 不是按键枚举 —— 之前查按钮映射表没看到，误判成「无映射」。
                { "ZL / ZR", "星号 * / 井号 #" },
            };

            const int row_count = static_cast<int>(sizeof(rows) / sizeof(rows[0]));

            // 行距必须按**字形高度**算，不能只用 line_skip：
            // 中文回退字体的实际高度常大于 line_skip，会导致行与行重叠。
            const int row_h = font_height_with_cjk(fonts.body, fonts.cjk_body) + std::max(10, h / 80);

            // 列宽必须按**实测文字宽度**算。
            // 之前用固定偏移（w/2 加减一个常数），「十字键」「物理 A」这类较宽的
            // 标签就会越过描述列的起点，两列叠在一起（实机截图：字压字）。
            int key_w_max = 0;
            int desc_w_max = 0;

            for (int i = 0; i < row_count; i++) {
                key_w_max = std::max(key_w_max,
                    measure_cjk_text(fonts.body, fonts.cjk_body, rows[i].key));
                desc_w_max = std::max(desc_w_max,
                    measure_cjk_text(fonts.body, fonts.cjk_body, rows[i].desc));
            }

            const int col_gap = std::max(48, w * 5 / 100);
            const int total_w = key_w_max + col_gap + desc_w_max;

            const int block_h = row_h * row_count;
            int y = std::max(h * 22 / 100, (h - block_h) / 2);

            const int key_x = (w - total_w) / 2;
            const int desc_x = key_x + key_w_max + col_gap;

            for (int i = 0; i < row_count; i++) {
                const SDL_Color key_color = (i % 2 == 0)
                    ? SDL_Color{ 236, 238, 246, 255 }
                    : SDL_Color{ 226, 230, 240, 255 };

                draw_text_cjk(canvas, fonts.body, fonts.cjk_body, rows[i].key,
                    key_x, y, key_color);

                draw_text_cjk(canvas, fonts.body, fonts.cjk_body, rows[i].desc,
                    desc_x, y, SDL_Color{ 198, 203, 214, 255 });

                y += row_h;
            }

            if (fonts.small) {
                draw_text_cjk_centered(canvas, fonts.small, fonts.cjk_small, "按任意键返回",
                    w / 2, h * 93 / 100, SDL_Color{ 200, 204, 214, 255 });
            }

            return;
        }

        // **有实物图就直接用图 + 引线标注，并跳过下面整套手绘。**
        //
        // 之前是「先画手绘、再把图盖上去」，透明背景的图会让手绘的扳机条、
        // L/R 文字从缝里透出来，只能垫一块底板遮丑 —— 而底板怎么调都显得突兀。
        // 现在直接不画手绘：图上没有任何矩形底板，背景就是压暗后的游戏画面。
        if (SDL_Surface *pad_img = switch_help_pad_surface()) {
            const int ecx = w / 2;
            // 图放大到 46% 宽（原来 38%，实机反馈「有点小」）
            const int ebw = std::max(420, w * 46 / 100);
            const int ebh = ebw / 2;
            const int eby = h * 32 / 100;

            const float s = std::min(static_cast<float>(ebw) / pad_img->w,
                static_cast<float>(ebh) / pad_img->h);

            const int dw = std::max(1, static_cast<int>(pad_img->w * s));
            const int dh = std::max(1, static_cast<int>(pad_img->h * s));

            SDL_Rect dst = { ecx - dw / 2, eby + (ebh - dh) / 2, dw, dh };
            switch_blit_scaled_smooth(canvas, pad_img, dst);

            const Uint32 col_lead = SDL_MapRGBA(canvas->format, 150, 156, 172, 220);
            const SDL_Color col_lab = { 236, 238, 246, 255 };
            const int body_h = font_height_with_cjk(fonts.body, fonts.cjk_body);

            auto hseg = [&](int x0, int x1, int y) {
                if (x1 < x0) {
                    std::swap(x0, x1);
                }

                switch_fill_round_rect(canvas, x0, y - 1, std::max(1, x1 - x0), 2, 0, col_lead);
            };

            // 标注用「肘形引线」：按键 → 水平段 → 竖直段 → 文字。
            // 文字的 y 是**独立指定**的，不再等于按键的 y —— 否则相邻两条
            // 会挤在同一高度上（实机：说明文字重叠）。
            auto callout = [&](const float nx, const float ny, const int label_y,
                               const char *text, const bool left_side) {
                const int ax = dst.x + static_cast<int>(dst.w * nx);
                const int ay = dst.y + static_cast<int>(dst.h * ny);

                const int v_top = std::min(ay, label_y);
                const int v_len = std::abs(ay - label_y) + 2;

                if (left_side) {
                    const int tx = dst.x - 18;

                    hseg(ax, tx, ay);
                    switch_fill_round_rect(canvas, tx - 2, v_top, 2, v_len, 0, col_lead);
                    hseg(tx - 34, tx, label_y);

                    draw_text_cjk_right(canvas, fonts.body, fonts.cjk_body, text, tx - 40,
                        label_y - body_h / 2, col_lab);
                } else {
                    const int tx = dst.x + dst.w + 18;

                    hseg(ax, tx, ay);
                    switch_fill_round_rect(canvas, tx, v_top, 2, v_len, 0, col_lead);
                    hseg(tx, tx + 34, label_y);

                    draw_text_cjk(canvas, fonts.body, fonts.cjk_body, text, tx + 40,
                        label_y - body_h / 2, col_lab);
                }

                switch_fill_circle(canvas, ax, ay, std::max(3, dh / 60), col_lead);
            };

            // 左右各 5 条，按高度均分，互不重叠
            callout(0.17f, 0.13f, dst.y + dh * 8 / 100, "ZL 星号 *", true);
            callout(0.38f, 0.19f, dst.y + dh * 24 / 100, "－ 系统菜单", true);
            callout(0.11f, 0.23f, dst.y + dh * 40 / 100, "L 左软键", true);
            callout(0.30f, 0.44f, dst.y + dh * 60 / 100, "左摇杆 移动", true);
            callout(0.30f, 0.63f, dst.y + dh * 80 / 100, "十字键 2/4/6/8", true);

            callout(0.83f, 0.13f, dst.y + dh * 8 / 100, "ZR 井号 #", false);
            callout(0.62f, 0.19f, dst.y + dh * 24 / 100, "＋ 长按 快捷菜单", false);
            callout(0.89f, 0.23f, dst.y + dh * 40 / 100, "R 右软键", false);
            callout(0.70f, 0.40f, dst.y + dh * 60 / 100, "A 确认 · B 返回", false);
            callout(0.68f, 0.62f, dst.y + dh * 80 / 100, "右摇杆 方向", false);

            if (fonts.small) {
                draw_text_cjk_centered(canvas, fonts.small, fonts.cjk_small, "按任意键返回",
                    w / 2, h * 93 / 100, SDL_Color{ 200, 204, 214, 255 });
            }

            return;
        }

        // ---- 手柄轮廓 ----
        //
        // 画法：先用「描边色」把机身 + 两侧握把各画一遍（比本体大一圈），再用
        // 「填充色」画一遍本体。几个圆角矩形叠出来的并集天然带一圈干净的外轮廓，
        // 不会出现内部接缝 —— 比逐个描边像得多。
        const int cx = w / 2;
        const int cy = h * 52 / 100;

        const int bw = std::max(380, w * 36 / 100);
        const int bh = bw * 42 / 100;
        const int bx = cx - bw / 2;
        const int by = cy - bh / 2;

        const int grip_w = bw * 19 / 100;
        const int grip_h = bh * 58 / 100;
        const int grip_y = by + bh * 48 / 100;

        const Uint32 pad_fill = SDL_MapRGBA(canvas->format, 28, 29, 34, 255);

        auto pad_shape = [&](const int grow, const Uint32 color) {
            switch_fill_round_rect(canvas, bx - grow, by - grow, bw + grow * 2, bh + grow * 2,
                std::max(10, bh / 3) + grow, color);

            switch_fill_round_rect(canvas, bx + bw * 2 / 100 - grow, grip_y - grow,
                grip_w + grow * 2, grip_h + grow * 2, grip_w / 2 + grow, color);
            switch_fill_round_rect(canvas, bx + bw - bw * 2 / 100 - grip_w - grow, grip_y - grow,
                grip_w + grow * 2, grip_h + grow * 2, grip_w / 2 + grow, color);
        };

        pad_shape(std::max(3, lw + 1), line_color);
        pad_shape(0, pad_fill);

        // 上色：左右两侧按 Joy-Con 配色（左青 / 右红），中间压一块深色屏幕。
        //
        // 之前整机是纯灰的，实机反馈「根本看不出是手柄」—— 加了这两块颜色之后，
        // 「左右各一只手柄夹着屏幕」的轮廓一眼可辨，比继续微调圆角有效得多。
        {
            const int side_w = bw * 21 / 100;
            const int inset = std::max(4, bw / 100);

            switch_fill_round_rect(canvas, bx + inset, by + inset,
                side_w, bh - inset * 2, std::max(10, bh / 6),
                SDL_MapRGBA(canvas->format, 0, 195, 227, 255));      // 左：Joy-Con 青

            switch_fill_round_rect(canvas, bx + bw - inset - side_w, by + inset,
                side_w, bh - inset * 2, std::max(10, bh / 6),
                SDL_MapRGBA(canvas->format, 255, 69, 84, 255));      // 右：Joy-Con 红

            // 中间屏幕：深色，让两侧手柄与机身分开
            switch_fill_round_rect(canvas, bx + side_w + inset * 2, by + inset * 2,
                bw - (side_w + inset * 2) * 2, bh - inset * 4,
                std::max(6, bh / 10), SDL_MapRGBA(canvas->format, 17, 18, 23, 255));
        }

        // 肩键 ZL / ZR：机身顶部两侧，抠掉中间一段做出分体感
        {
            const int trig_h = std::max(10, bh / 12);
            const int trig_y = by - trig_h - std::max(4, bh / 24);

            switch_fill_round_rect(canvas, bx + bw * 7 / 100, trig_y, bw * 24 / 100, trig_h,
                trig_h / 2, line_color);
            switch_fill_round_rect(canvas, bx + bw * 69 / 100, trig_y, bw * 24 / 100, trig_h,
                trig_h / 2, line_color);

            // 下面再压一条深色，做出「按键本体」
            switch_fill_round_rect(canvas, bx + bw * 7 / 100 + 3, trig_y + 3,
                bw * 24 / 100 - 6, trig_h - 3, trig_h / 3, pad_fill);
            switch_fill_round_rect(canvas, bx + bw * 69 / 100 + 3, trig_y + 3,
                bw * 24 / 100 - 6, trig_h - 3, trig_h / 3, pad_fill);

            // 扳机上的文字：之前这块什么都没有，玩家只能靠右侧文字猜。
            if (fonts.small) {
                const int label_h = font_height_with_cjk(fonts.small, fonts.cjk_small);

                draw_text_cjk_centered(canvas, fonts.small, fonts.cjk_small, "ZL",
                    bx + bw * 19 / 100, trig_y + (trig_h - label_h) / 2,
                    SDL_Color{ 236, 238, 246, 255 });
                draw_text_cjk_centered(canvas, fonts.small, fonts.cjk_small, "ZR",
                    bx + bw * 81 / 100, trig_y + (trig_h - label_h) / 2,
                    SDL_Color{ 236, 238, 246, 255 });

                // 肩键 L / R：标在机身顶部的两个圆角上
                draw_text_cjk_centered(canvas, fonts.small, fonts.cjk_small, "L",
                    bx + bw * 12 / 100, by + bh * 4 / 100,
                    SDL_Color{ 190, 194, 206, 255 });
                draw_text_cjk_centered(canvas, fonts.small, fonts.cjk_small, "R",
                    bx + bw * 88 / 100, by + bh * 4 / 100,
                    SDL_Color{ 190, 194, 206, 255 });
            }
        }

        // 摇杆 / 十字键 / ABXY 的位置
        const int lx = bx + bw * 23 / 100;
        const int rx = bx + bw * 77 / 100;
        const int top_y = by + bh * 32 / 100;
        const int bot_y = by + bh * 72 / 100;
        const int stick_r = std::max(14, bh / 6);

        // 摇杆：外圈浅色 + 内圈深色，像真的摇杆帽
        switch_fill_circle(canvas, lx, top_y, stick_r, SDL_MapRGBA(canvas->format, 222, 225, 234, 235));
        switch_fill_circle(canvas, lx, top_y, stick_r * 48 / 100, pad_fill);

        switch_fill_circle(canvas, rx, bot_y, stick_r, SDL_MapRGBA(canvas->format, 222, 225, 234, 235));
        switch_fill_circle(canvas, rx, bot_y, stick_r * 48 / 100, pad_fill);

        // 十字键（下方左侧）
        {
            const int arm = std::max(30, bh / 5);
            const int thick = std::max(12, bh / 13);

            switch_fill_round_rect(canvas, lx - arm / 2, bot_y - thick / 2, arm, thick,
                thick / 3, SDL_MapRGBA(canvas->format, 222, 225, 234, 230));
            switch_fill_round_rect(canvas, lx - thick / 2, bot_y - arm / 2, thick, arm,
                thick / 3, SDL_MapRGBA(canvas->format, 222, 225, 234, 230));
        }

        // ABXY（上方右侧，任天堂布局：A 右 / B 下 / X 上 / Y 左）
        {
            const int br = std::max(13, bh / 10);
            const int gap = br + std::max(6, bh / 22);

            switch_draw_key_badge(canvas, fonts, rx, top_y - gap, br * 2, "X");
            switch_draw_key_badge(canvas, fonts, rx, top_y + gap, br * 2, "B");
            switch_draw_key_badge(canvas, fonts, rx - gap, top_y, br * 2, "Y");
            switch_draw_key_badge(canvas, fonts, rx + gap, top_y, br * 2, "A");
        }

        // ＋ / － / Home
        {
            const int bs = std::max(20, bh / 8);
            switch_draw_key_badge(canvas, fonts, cx + bw / 11, by + bh * 17 / 100, bs, "+");
            switch_draw_key_badge(canvas, fonts, cx - bw / 11, by + bh * 17 / 100, bs, "-");
            switch_fill_circle(canvas, cx, by + bh * 46 / 100, std::max(7, bh / 24),
                SDL_MapRGBA(canvas->format, 222, 225, 234, 210));
        }

        // ---- 两侧文字（左列右对齐、右列左对齐，都贴着手柄外侧）----
        const int row_h = line_skip_with_cjk(fonts.body, fonts.cjk_body);

        const int left_x = bx - std::max(20, w / 50);
        const int right_x = bx + bw + std::max(20, w / 50);

        auto text_right = [&](const int y, const char *str, const SDL_Color &color) {
            const int tw = measure_cjk_text(fonts.body, fonts.cjk_body, str);
            draw_text_cjk(canvas, fonts.body, fonts.cjk_body, str, left_x - tw, y, color);
        };

        auto text_left = [&](const int y, const char *str, const SDL_Color &color) {
            draw_text_cjk(canvas, fonts.body, fonts.cjk_body, str, right_x, y, color);
        };

        // 用 Pro Controller 实物图覆盖手绘示意（图不存在时保持手绘，不影响功能）。
        if (SDL_Surface *pad_img = switch_help_pad_surface()) {
            // 浅色底板 + 覆盖到扳机条之上。
            //
            // 实机截图暴露出两件事：
            //   1. 图片是黑色的，压在深色底板上几乎看不见按键细节 —— 换成浅灰底板；
            //   2. 上面那块底板没盖住手绘的 ZL/ZR 胶囊和 L/R 文字，会露出残影 ——
            //      把底板向上扩到 bh/4，把手绘那圈全部盖掉。
            const int plate_pad = std::max(10, bh / 14);
            const int plate_top = by - bh / 4;

            // **不画任何底板。**
            //
            // 之前垫过浅灰、也垫过深灰，实机反馈都是「一块方块贴在画面上，没融进去」。
            // 这张图本身透明背景，直接贴在压暗后的画面上才自然。
            // 手绘残影的问题从根上解决：下面那些手绘绘制在图片存在时会被跳过。
            (void)plate_pad;
            (void)plate_top;

            const float img_scale = std::min(static_cast<float>(bw) / pad_img->w,
                static_cast<float>(bh) / pad_img->h);

            const int dw = std::max(1, static_cast<int>(pad_img->w * img_scale));
            const int dh = std::max(1, static_cast<int>(pad_img->h * img_scale));

            SDL_Rect dst = { cx - dw / 2, by + (bh - dh) / 2, dw, dh };
            switch_blit_scaled_smooth(canvas, pad_img, dst);

            // ---- 引线标注 ----
            //
            // 参考游戏内的手柄说明图：从按键位置拉一条细线到文字。
            // 之前是「左边一张图 + 右边一列文字」，两者没有对应关系，玩家要自己找。
            const Uint32 col_lead = SDL_MapRGBA(canvas->format, 150, 156, 172, 230);
            const SDL_Color col_lab = { 236, 238, 246, 255 };
            const int body_h = font_height_with_cjk(fonts.body, fonts.cjk_body);

            auto hseg = [&](int x0, int x1, int y) {
                if (x1 < x0) {
                    std::swap(x0, x1);
                }

                switch_fill_round_rect(canvas, x0, y - 1, std::max(1, x1 - x0), 2, 0, col_lead);
            };

            auto dot = [&](int x, int y) {
                switch_fill_circle(canvas, x, y, std::max(3, bh / 60), col_lead);
            };

            auto callout_left = [&](const float nx, const float ny, const char *text) {
                const int ax = dst.x + static_cast<int>(dst.w * nx);
                const int ay = dst.y + static_cast<int>(dst.h * ny);
                const int tx = dst.x - 26;

                hseg(ax, tx, ay);
                dot(ax, ay);

                draw_text_cjk_right(canvas, fonts.body, fonts.cjk_body, text, tx - 6,
                    ay - body_h / 2, col_lab);
            };

            auto callout_right = [&](const float nx, const float ny, const char *text) {
                const int ax = dst.x + static_cast<int>(dst.w * nx);
                const int ay = dst.y + static_cast<int>(dst.h * ny);
                const int tx = dst.x + dst.w + 26;

                hseg(ax, tx, ay);
                dot(ax, ay);

                draw_text_cjk(canvas, fonts.body, fonts.cjk_body, text, tx + 6,
                    ay - body_h / 2, col_lab);
            };

            // 左半（位置按 Pro Controller 正视图的比例）
            callout_left(0.17f, 0.13f, "ZL 星号 *");
            callout_left(0.38f, 0.19f, "－ 系统菜单");
            callout_left(0.30f, 0.44f, "左摇杆 移动");
            callout_left(0.30f, 0.63f, "十字键 2/4/6/8");

            // 右半
            callout_right(0.83f, 0.13f, "ZR 井号 #");
            callout_right(0.62f, 0.19f, "＋ 长按 快捷菜单");
            callout_right(0.70f, 0.40f, "A 确认 · B 返回");
            callout_right(0.68f, 0.62f, "右摇杆 方向");

            // 图片版自带标注，跳过下面的纯文字列
            if (fonts.small) {
                draw_text_cjk_centered(canvas, fonts.small, fonts.cjk_small, "按任意键返回",
                    w / 2, h * 93 / 100, SDL_Color{ 200, 204, 214, 255 });
            }

            return;
        }

        int ly = by - row_h;
        text_right(ly, "－ 系统菜单", col_key);
        ly += row_h + 10;
        text_right(ly, "十字键 / 双摇杆 · 2/4/6/8", col_key);
        ly += row_h + 10;
        text_right(ly, "ZL 星号 *", col_desc);

        int ry = by - row_h;
        text_left(ry, "＋ 长按 快捷菜单", col_key);
        ry += row_h + 10;
        text_left(ry, "A 确认 / 启动", col_key);
        ry += row_h;
        text_left(ry, "B 返回 / 退出", col_key);
        ry += row_h;
        text_left(ry, "X 安装应用 · 数字 3", col_key);
        ry += row_h;
        text_left(ry, "Y 安装固件 · 数字 1", col_key);
        ry += row_h;
        text_left(ry, "ZR 井号 #", col_desc);

        // ---- 底部提示 ----
        const int hint_h = font_height_with_cjk(fonts.small, fonts.cjk_small);
        draw_text_cjk_centered(canvas, fonts.small, fonts.cjk_small,
            "触摸：左右滑动翻卡片 · 点一次选中 · 再点一次启动",
            w / 2, h - hint_h * 2 - std::max(14, h / 40), col_desc);

        draw_text_cjk_centered(canvas, fonts.small, fonts.cjk_small,
            "按任意键返回", w / 2, h - hint_h - std::max(8, h / 60), col_dim);
    }

    /// 把整屏 UI 画进 canvas
    static void switch_menu_render(SDL_Surface *canvas, const switch_ui_fonts &fonts,
        const std::string &subtitle, const std::string &empty_title,
        const std::string &empty_hint, const std::vector<switch_menu_item> &items, const int selected,
        const int scroll, const int rows_visible, const bool include_system, const bool show_help) {
        TTF_Font *font_title = fonts.title;
        TTF_Font *font_body = fonts.body;
        TTF_Font *font_small = fonts.small;
        TTF_Font *cjk_title = fonts.cjk_title;
        TTF_Font *cjk_body = fonts.cjk_body;
        TTF_Font *cjk_small = fonts.cjk_small;

        const int w = canvas->w;
        const int h = canvas->h;

        const Uint32 col_bg = SDL_MapRGBA(canvas->format, 18, 18, 28, 255);
        const Uint32 col_bar = SDL_MapRGBA(canvas->format, 30, 30, 44, 255);
        const Uint32 col_accent = SDL_MapRGBA(canvas->format, 60, 140, 255, 255);
        const Uint32 col_sel = SDL_MapRGBA(canvas->format, 40, 76, 150, 255);
        const Uint32 col_row = SDL_MapRGBA(canvas->format, 26, 26, 38, 255);

        SDL_FillRect(canvas, nullptr, col_bg);

        // 顶部标题栏
        const int bar_h = std::max(72, h / 9);
        SDL_Rect bar = { 0, 0, w, bar_h };
        SDL_FillRect(canvas, &bar, col_bar);

        SDL_Rect accent = { 0, bar_h, w, 2 };
        SDL_FillRect(canvas, &accent, col_accent);

        const SDL_Color col_text = { 235, 235, 245, 255 };
        const SDL_Color col_dim = { 140, 140, 160, 255 };
        const SDL_Color col_sel_text = { 255, 255, 255, 255 };
        const SDL_Color col_accent_text = { 90, 170, 255, 255 };

        const int margin = std::max(28, w / 32);

        // 标题（品牌名保持 ASCII）
        const int title_h = font_title ? font_height_with_cjk(font_title, cjk_title) : bar_h / 2;
        draw_text_cjk(canvas, font_title, cjk_title, "nseka2l1", margin,
            (bar_h - title_h) / 2, col_accent_text);

        // 副标题（设备信息，例如 "Nokia 6730c  (RM-xxx)"）
        if (font_small) {
            const int sub_h = font_height_with_cjk(font_small, cjk_small);
            draw_text_cjk_right(canvas, font_small, cjk_small, subtitle, w - margin,
                (bar_h - sub_h) / 2, col_dim);
        }

        // 列表
        const int row_h = font_body ? std::max(52, line_skip_with_cjk(font_body, cjk_body) * 2) : 56;
        const int list_top = bar_h + 24;
        // 底部是 3 行键位说明（见本函数末尾），
        // 用 FontLineSkip 而不是 FontHeight 算高度，否则最后一行会压到列表上。
        const int footer_h = font_small ? line_skip_with_cjk(font_small, cjk_small) * 3 + 16 : 48;
        const int list_bottom = h - footer_h;

        if (items.empty()) {
            const std::string &line1 = empty_title;
            const std::string &line2 = empty_hint;

            if (font_title) {
                const int line1_h = font_height_with_cjk(font_title, cjk_title);
                draw_text_cjk_centered(canvas, font_title, cjk_title, line1, w / 2,
                    (h - line1_h) / 2 - line1_h, col_dim);
            }

            if (font_small) {
                // 支持用 '\n' 分多行（TTF_RenderUTF8_Blended 不认换行，自己切）
                std::vector<std::string> lines;
                std::size_t start = 0;
                while (start <= line2.size()) {
                    const std::size_t nl = line2.find('\n', start);
                    lines.push_back(line2.substr(start, (nl == std::string::npos) ? std::string::npos : nl - start));
                    if (nl == std::string::npos)
                        break;
                    start = nl + 1;
                }

                int y = h / 2 + 8;
                for (const std::string &one : lines) {
                    if (!one.empty())
                        draw_text_cjk_centered(canvas, font_small, cjk_small, one, w / 2, y, col_dim);

                    y += line_skip_with_cjk(font_small, cjk_small);
                }
            }
        } else {
            for (int i = 0; i < rows_visible; i++) {
                const int index = scroll + i;
                if (index >= static_cast<int>(items.size()))
                    break;

                const int y = list_top + i * row_h;
                const bool is_sel = (index == selected);

                SDL_Rect row = { margin, y, w - margin * 2, row_h - 6 };
                SDL_FillRect(canvas, &row, is_sel ? col_sel : col_row);

                if (is_sel) {
                    SDL_Rect sel_bar = { margin, y, 5, row_h - 6 };
                    SDL_FillRect(canvas, &sel_bar, col_accent);
                }

                const int text_y = y + (row_h - 6 - font_height_with_cjk(font_body, cjk_body)) / 2;

                // 应用名可能带中文（塞班应用的中文长标题，比如「炸弹人」）。
                // Standard 共享字体没有简体专用字形，这里走带 CJK 补充字体的绘制。
                draw_text_cjk(canvas, font_body, cjk_body, items[index].name,
                    margin + 24, text_y, is_sel ? col_sel_text : col_text);

                if (font_small) {
                    const int uid_h = TTF_FontHeight(font_small);
                    draw_text_cjk_right(canvas, font_small, cjk_small,
                        fmt::format("0x{:08X}", items[index].uid), w - margin - 16,
                        y + (row_h - 6 - uid_h) / 2, col_dim);
                }
            }

            // 滚动条
            if (static_cast<int>(items.size()) > rows_visible) {
                const int track_top = list_top;
                const int track_h = list_bottom - list_top;
                const int thumb_h = std::max(24, track_h * rows_visible / static_cast<int>(items.size()));
                const int thumb_y = track_top
                    + (track_h - thumb_h) * scroll
                        / std::max(1, static_cast<int>(items.size()) - rows_visible);

                SDL_Rect thumb = { w - margin + 8, thumb_y, 4, thumb_h };
                SDL_FillRect(canvas, &thumb, col_accent);
            }
        }

        // 底部键位说明
        //
        // 说明分三段：启动器操作 / 模拟器内操作 / 特殊键。
        // 中文比英文宽，这里三行都居中排，并把段落名（启动器 / 游戏内）
        // 放在行首当标签，避免用空格对齐在不同分辨率下错位。
        if (font_small) {
            const int line_skip = line_skip_with_cjk(font_small, cjk_small);
            int hint_y = h - line_skip * 3 - 12;

            auto blit_hint = [&](const std::string &line) {
                draw_text_cjk_centered(canvas, font_small, cjk_small, line, w / 2, hint_y, col_dim);
                hint_y += line_skip;
            };

            if (items.empty()) {
                blit_hint("B: 退出    －: 系统菜单    ＋: 键位说明");
            } else {
                blit_hint(include_system
                    ? "启动器    A: 启动    B: 退出    X/Y: 只看游戏    上下: 选择    －: 菜单    ＋: 说明"
                    : "启动器    A: 启动    B: 退出    X/Y: 含系统应用    上下: 选择    －: 菜单    ＋: 说明");
            }

            blit_hint("游戏内    十字键: 方向键(兼2468)    A:5  B:0  X:3  Y:1    L/R: 左/右软键");
            blit_hint("          ＋:9  －:7  ZL:*  ZR:#    ＋＋－: 快捷菜单");
        }

        // 键位说明浮层画在最上层（＋ 打开，任意键关闭）
        if (show_help)
            switch_draw_help_overlay(canvas, fonts);
    }

    /// 把整张位图作为全屏纹理画出来并 present
    /**
     * @brief 等图形驱动创建完成。
     *
     * 千万不要用 graphics_event.wait() 在这里等第二次：common::event 在 POSIX 下
     * 是**消费型**的（wait() 返回后会把 is_set_ 清掉），一次 set() 只能唤醒一次，
     * 第二次 wait() 会永久阻塞。之前「开机画面停在第一帧再也不动」就是这么来的。
     * UI 侧统一轮询 graphics_ready。
     */
    static bool switch_wait_graphics_ready(emulator_state &state, const int timeout_ms = 15000) {
        for (int waited = 0; waited < timeout_ms; waited += 5) {
            if (state.graphics_ready.load())
                return state.graphics_driver != nullptr;
            if (state.should_emu_quit.load())
                return false;

            SDL_Delay(5);
        }

        LOG_ERROR(FRONTEND_CMDLINE, "Timed out waiting for graphics driver ({} ms)", timeout_ms);
        return false;
    }

    /**
     * @brief 取 UI 用的全屏纹理，**没有才建**，之后一直复用。
     *
     * 只在第一次（图形线程还闲着）或分辨率变了才真的发同步命令。界面之间
     * 切换时不会再 create/destroy —— 那是死锁的来源，见 emulator_state 里
     * ui_texture 的注释。
     */
    static drivers::handle switch_ui_texture(emulator_state &state, const int w, const int h) {
        if (state.ui_texture && (state.ui_texture_w == w) && (state.ui_texture_h == h))
            return state.ui_texture;

        if (state.ui_texture) {
            drivers::graphics_command_builder cleanup;
            cleanup.destroy_bitmap(state.ui_texture);

            drivers::command_list cleanup_list = cleanup.retrieve_command_list();
            state.graphics_driver->submit_command_list(cleanup_list);
            state.ui_texture = 0;
        }

        state.ui_texture = drivers::create_bitmap(state.graphics_driver.get(),
            eka2l1::vec2(w, h), 32);
        state.ui_texture_w = w;
        state.ui_texture_h = h;

        LOG_INFO(FRONTEND_CMDLINE, "UI texture ready ({}x{})", w, h);
        log::flush_log();

        return state.ui_texture;
    }

    /**
     * @brief 把一张全屏纹理画到屏幕上。
     *
     * @param allow_block true  = 先等上一帧的 present 完成（模拟器自己的画面走这条，
     *                            天然按 vsync 限速）；
     *                    false = 上一帧还没完成就**直接跳过这一帧**，绝不阻塞。
     *                            UI 线程必须用这个：一旦卡在 wait_for 里，
     *                            手柄事件就再也没人去 SDL_PollEvent 抽了。
     * @return 这一帧有没有真的提交出去
     */
    static bool switch_present_fullscreen(emulator_state &state, const drivers::handle tex,
        const int tex_w, const int tex_h, int *status_slot = nullptr, const bool allow_block = true) {
        if (!state.graphics_driver || !state.window)
            return false;

        int *status = status_slot ? status_slot
            : (allow_block ? &state.present_status : &state.ui_present_status);

        if (allow_block) {
            state.graphics_driver->wait_for(status);
        } else if (*status == -100) {
            // 上一帧还在队列里 / present 迟迟没回来
            return false;
        }


        drivers::graphics_command_builder builder;

        eka2l1::vec2 win = state.window->window_fb_size();
        if (win.x <= 0 || win.y <= 0) {
            // 没拿到 drawable 尺寸时退回纹理尺寸，至少能画出东西
            win = eka2l1::vec2(tex_w, tex_h);
        }

        builder.set_swapchain_size(win);
        builder.backup_state();

        builder.set_feature(drivers::graphics_feature::cull, false);
        builder.set_feature(drivers::graphics_feature::depth_test, false);
        builder.set_feature(drivers::graphics_feature::stencil_test, false);
        builder.set_feature(drivers::graphics_feature::clipping, false);

        builder.set_feature(drivers::graphics_feature::blend, true);
        builder.blend_formula(drivers::blend_equation::add, drivers::blend_equation::add,
            drivers::blend_factor::frag_out_alpha, drivers::blend_factor::one_minus_frag_out_alpha,
            drivers::blend_factor::one, drivers::blend_factor::one_minus_frag_out_alpha);

        eka2l1::rect viewport;
        viewport.size = win;
        builder.set_viewport(viewport);

        builder.clear({ 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f }, drivers::draw_buffer_bit_color_buffer);

        eka2l1::rect dest;
        dest.top = eka2l1::vec2(0, 0);
        dest.size = eka2l1::vec2(static_cast<int>(win.x), static_cast<int>(win.y));

        eka2l1::rect src;
        src.size = eka2l1::vec2(tex_w, tex_h);

        builder.draw_bitmap(tex, 0, dest, src);

        builder.load_backup_state();

        *status = -100;
        builder.present(status);

        drivers::command_list list = builder.retrieve_command_list();
        state.graphics_driver->submit_command_list(list);

        return true;
    }

    static void switch_blit_scaled_smooth(SDL_Surface *canvas, SDL_Surface *src, const SDL_Rect &dst);

    /// 启动图：优先读 romfs 里那份，其次 SD 卡数据目录（首次启动会同步过去）
    static SDL_Surface *switch_splash_surface() {
        static SDL_Surface *cached = nullptr;
        static bool tried = false;

        if (tried) {
            return cached;
        }

        tried = true;

        // 先试 BMP 缓存。
        //
        // 启动图是 1280×720 的 JPEG，stb 单线程解码在 Switch 上要 1~2 秒，
        // 而这段时间玩家看到的就是黑屏（[boot] platform init → splash shown 的间隔）。
        // 首次解码后存一份 BMP，之后直接加载（几十毫秒）。
        {
            const std::string bmp_path = switch_data_path("resources/splash_cache.bmp");
            SDL_Surface *bmp = SDL_LoadBMP(bmp_path.c_str());

            if (bmp) {
                SDL_SetSurfaceBlendMode(bmp, SDL_BLENDMODE_NONE);
                cached = bmp;

                LOG_INFO(FRONTEND_CMDLINE, "Splash loaded from cache: {} ({}x{})",
                    bmp_path, bmp->w, bmp->h);

                return cached;
            }
        }

        std::string paths[2];
        paths[0] = "romfs:/resources/splash.jpg";
        paths[1] = switch_data_path("resources/splash.jpg");

        for (const std::string &path : paths) {
            FILE *file = common::open_c_file(path, "rb");
            if (!file) {
                continue;
            }

            int width = 0;
            int height = 0;
            int channels = 0;
            unsigned char *pixels = stbi_load_from_file(file, &width, &height, &channels, 4);
            fclose(file);

            if (!pixels || (width <= 0) || (height <= 0)) {
                if (pixels) {
                    stbi_image_free(pixels);
                }
                continue;
            }

            SDL_Surface *surf = SDL_CreateRGBSurface(0, width, height, 32,
                0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);

            if (surf) {
                // **R 和 B 要换一次**再塞进 surface。
                //
                // 图形后端的 32 位位图上传/采样是按 BGRA 来的（用 SDL_MapRGBA 画一个
                // 蓝色徽标，屏幕上会变成橙色 —— 实测），而应用图标那几条来源
                // (convert_to_rgba8888 / lunasvg) 出来的字节顺序刚好和它抵消，
                // 所以界面一直看着正常。stb 给的是标准 RGBA，直接贴上去就会反色
                // （蓝色 NOKIA 变成橙色），这里预先把通道换一次，屏幕颜色才和原图一致。
                for (int y = 0; y < height; y++) {
                    Uint8 *dst_row = static_cast<std::uint8_t *>(surf->pixels) + y * surf->pitch;
                    const unsigned char *src_row = pixels + static_cast<std::size_t>(y) * width * 4;

                    for (int x = 0; x < width; x++) {
                        dst_row[x * 4 + 0] = src_row[x * 4 + 2];   // B
                        dst_row[x * 4 + 1] = src_row[x * 4 + 1];   // G
                        dst_row[x * 4 + 2] = src_row[x * 4 + 0];   // R
                        dst_row[x * 4 + 3] = src_row[x * 4 + 3];   // A
                    }
                }

                SDL_SetSurfaceBlendMode(surf, SDL_BLENDMODE_NONE);
                cached = surf;

                // 顺手存一份 BMP：下次启动直接加载，省掉 JPEG 解码的 1~2 秒
                if (cached) {
                    const std::string bmp_cache_path =
                        switch_data_path("resources/splash_cache.bmp");

                    if (SDL_SaveBMP(cached, bmp_cache_path.c_str()) == 0) {
                        LOG_INFO(FRONTEND_CMDLINE, "Splash cached to {}", bmp_cache_path);
                    }
                }

                LOG_INFO(FRONTEND_CMDLINE, "Splash image loaded: {} ({}x{})", path, width, height);
            }

            stbi_image_free(pixels);

            if (cached) {
                break;
            }
        }

        if (!cached) {
            LOG_WARN(FRONTEND_CMDLINE, "Splash image not found, boot screen stays black");
        }

        return cached;
    }

    /**
     * @brief 可动画的「等待」界面。
     *
     * 首次启动要解 RPKG（几千个文件）再装固件自带的几十个预装 SIS，动辄几分钟。
     * 之前这段重活干完之前窗口都还没创建，玩家看到的就是纯黑屏。
     *
     * 用法：
     *   switch_wait_screen ws;
     *   if (ws.begin(state, "正在安装固件", "...")) {
     *       // 重活放在别的线程，主线程循环 pump() 保持画面在动
     *       while (!done) { ws.pump(); SDL_Delay(80); }
     *       ws.end();
     *   } else {
     *       // 画不出来就直接干活，至少不阻塞
     *   }
     *
     * 注意：pump() 用的是 state_->ui_present_status，不复用 state.present_status，
     * 否则会和模拟器自己的绘制抢同一个等待标志。
     */
    struct switch_wait_screen {
        emulator_state *state_ = nullptr;
        SDL_Surface *canvas_ = nullptr;
        TTF_Font *font_title_ = nullptr;
        TTF_Font *font_small_ = nullptr;
        // 标题 / 副标题都是中文，各配一支 CJK 补充字体（拿不到就退化成豆腐块）
        TTF_Font *cjk_title_ = nullptr;
        TTF_Font *cjk_small_ = nullptr;
        drivers::handle tex_ = 0;
        int w_ = 0;
        int h_ = 0;
        int phase_ = 0;
        std::uint32_t start_ms_ = 0;
        std::string title_;
        std::string subtitle_;

        // 底部的「已用时 m:ss - 请勿断电」只在真正的等待过程显示，
        // 提示类画面（比如「应用退了」）关掉它更合适；
        // 启动应用时把 warn_power_ 设为 false，只显示「已用时 m:ss」不吓人。
        bool show_elapsed_ = true;
        bool warn_power_ = true;

        /// 可选的应用图标（由外部缓存持有，switch_wait_screen 不负责释放）
        SDL_Surface *icon_ = nullptr;

        /// 可选进度条（0..100），启用后替代转圈动画
        bool show_progress_ = false;
        int progress_pct_ = 0;

        /// 只画启动图（开机第一屏），不画任何文字 / 转圈
        bool splash_only_ = false;

        /// 启动图底部的小字说明（例如「正在加载系统资源…」）。
        /// 单独开一屏去提示太突兀，直接压在开机图上更自然。
        std::string splash_footer_;

        void set_splash_footer(const std::string &text) {
            splash_footer_ = text;
        }

        void set_icon(SDL_Surface *icon) {
            icon_ = icon;
        }

        void set_warn_power(const bool warn) {
            warn_power_ = warn;
        }

        void set_subtitle(const std::string &text) {
            subtitle_ = text;
        }

        void set_progress(const int pct) {
            show_progress_ = true;
            progress_pct_ = std::max(0, std::min(100, pct));
        }

        /// present 连续没完成的帧数，用来发现"画面卡在第一帧"
        int stuck_frames_ = 0;

        bool begin(emulator_state &state, const std::string &title, const std::string &subtitle) {
            if (!state.window)
                return false;

            if (!switch_wait_graphics_ready(state))
                return false;

            if (!switch_ensure_ttf())
                return false;

            state_ = &state;
            title_ = title;
            subtitle_ = subtitle;

            const eka2l1::vec2 fb = state.window->window_fb_size();
            w_ = (fb.x > 0) ? fb.x : 1280;
            h_ = (fb.y > 0) ? fb.y : 720;

            const int title_pt = std::max(30, h_ / 18);
            const int small_pt = std::max(18, h_ / 34);

            // 和主界面共用进程级字体缓存：谁都不 TTF_CloseFont，避免悬空字体
            font_title_ = get_ui_font_cached(title_pt);
            font_small_ = get_ui_font_cached(small_pt);
            cjk_title_ = get_cjk_font_cached(title_pt);
            cjk_small_ = get_cjk_font_cached(small_pt);

            if (!font_title_) {
                switch_release_cjk_fonts();
                state_ = nullptr;
                return false;
            }

            canvas_ = SDL_CreateRGBSurface(0, w_, h_, 32,
                0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);

            if (!canvas_) {
                font_title_ = nullptr;
                font_small_ = nullptr;
                cjk_title_ = nullptr;
                cjk_small_ = nullptr;
                state_ = nullptr;
                return false;
            }

            // 复用 UI 那张常驻纹理（不在这里 create/destroy，见 ui_texture 注释）
            tex_ = switch_ui_texture(state, w_, h_);

            if (tex_ == 0) {
                SDL_FreeSurface(canvas_);
                canvas_ = nullptr;
                font_title_ = nullptr;
                font_small_ = nullptr;
                cjk_title_ = nullptr;
                cjk_small_ = nullptr;
                state_ = nullptr;
                return false;
            }

            start_ms_ = SDL_GetTicks();

            // 留一行「进到画第一帧之前」的痕迹：上一版正是在这里闪退，
            // 日志停在菜单关闭之后、没有 Wait screen shown，看不出卡在哪一步。
            LOG_INFO(FRONTEND_CMDLINE, "Wait screen begin: {}x{} pts={}/{} (drawing first frame)",
                w_, h_, title_pt, small_pt);

            pump();

            LOG_INFO(FRONTEND_CMDLINE, "Wait screen shown: {} ({}x{})", title, w_, h_);
            return true;
        }

        /**
         * @brief 开机第一屏：只画 NOKIA 启动图，不显示任何文字。
         *
         * 不需要字体，所以比 begin() 少一整段失败可能（字体服务没起来也能亮屏）。
         */
        bool begin_splash(emulator_state &state) {
            if (!state.window) {
                return false;
            }

            if (!switch_wait_graphics_ready(state)) {
                return false;
            }

            state_ = &state;
            splash_only_ = true;

            const eka2l1::vec2 fb = state.window->window_fb_size();
            w_ = (fb.x > 0) ? fb.x : 1280;
            h_ = (fb.y > 0) ? fb.y : 720;

            canvas_ = SDL_CreateRGBSurface(0, w_, h_, 32,
                0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);

            if (!canvas_) {
                state_ = nullptr;
                return false;
            }

            tex_ = switch_ui_texture(state, w_, h_);
            if (tex_ == 0) {
                SDL_FreeSurface(canvas_);
                canvas_ = nullptr;
                state_ = nullptr;
                return false;
            }

            start_ms_ = SDL_GetTicks();
            pump();

            LOG_INFO(FRONTEND_CMDLINE, "Splash screen shown ({}x{})", w_, h_);
            return true;
        }

        void pump() {
            if (!canvas_ || !state_ || !state_->graphics_driver)
                return;

            // 必须抽事件。Switch 上 SDL 的事件泵内部要跑 appletMainLoop()，
            // 显卡 buffer 只有在那里才会被合成器回收；不抽的话 eglSwapBuffers
            // 会一直等空闲 buffer，图形线程卡在 display() 里出不来，
            // finish() 也就永远不调用 → 画面停在第一帧、转圈不动。
            SDL_PumpEvents();

            const int w = w_;
            const int h = h_;

            if (splash_only_) {
                SDL_FillRect(canvas_, nullptr, SDL_MapRGBA(canvas_->format, 0, 0, 0, 255));

                SDL_Surface *splash = switch_splash_surface();
                if (splash) {
                    // cover：等比放大到铺满，多出来的部分裁掉（上下/左右留黑边也接受）
                    const float scale = std::max(static_cast<float>(w) / splash->w,
                        static_cast<float>(h) / splash->h);
                    const int dw = static_cast<int>(splash->w * scale);
                    const int dh = static_cast<int>(splash->h * scale);

                    SDL_Rect dst = { (w - dw) / 2, (h - dh) / 2, dw, dh };
                    switch_blit_scaled_smooth(canvas_, splash, dst);
                }

                // 底部小字：说清「正在加载系统资源」，不再单独开一屏
                if (!splash_footer_.empty()) {
                    static switch_ui_fonts splash_fonts;
                    static bool splash_fonts_ready = false;

                    if (!splash_fonts_ready) {
                        splash_fonts_ready = splash_fonts.load(h);
                    }

                    if (splash_fonts_ready && splash_fonts.small) {
                        const int text_h = font_height_with_cjk(splash_fonts.small,
                            splash_fonts.cjk_small);
                        const int bar_h = text_h + std::max(16, h / 40);
                        const int bar_y = h - bar_h;

                        // 半透明黑条：保证白字在任何底图上都看得清
                        SDL_SetSurfaceBlendMode(canvas_, SDL_BLENDMODE_BLEND);
                        SDL_Rect bar = { 0, bar_y, w, bar_h };
                        SDL_FillRect(canvas_, &bar,
                            SDL_MapRGBA(canvas_->format, 0, 0, 0, 150));

                        draw_text_cjk_centered(canvas_, splash_fonts.small,
                            splash_fonts.cjk_small, splash_footer_.c_str(), w / 2,
                            bar_y + (bar_h - text_h) / 2,
                            SDL_Color{ 232, 234, 240, 255 });
                    }
                }

                drivers::graphics_command_builder uploader;
                uploader.update_bitmap(tex_, reinterpret_cast<const char *>(canvas_->pixels),
                    static_cast<std::size_t>(canvas_->pitch) * h, eka2l1::vec2(0, 0),
                    eka2l1::vec2(w, h));

                drivers::command_list upload_list = uploader.retrieve_command_list();
                state_->graphics_driver->submit_command_list(upload_list);

                if (!switch_present_fullscreen(*state_, tex_, w, h, &state_->ui_present_status, false)) {
                    if (++stuck_frames_ >= 240) {
                        state_->ui_present_status = 0;
                        stuck_frames_ = 0;
                    }
                } else {
                    stuck_frames_ = 0;
                }

                return;
            }

            SDL_FillRect(canvas_, nullptr, SDL_MapRGBA(canvas_->format, 18, 18, 28, 255));

            auto blit_centered = [&](TTF_Font *font, TTF_Font *cjk, const std::string &text,
                                     int y, SDL_Color color) {
                draw_text_cjk_centered(canvas_, font, cjk, text, w / 2, y, color);
            };

            const SDL_Color col_text = { 235, 235, 245, 255 };
            const SDL_Color col_dim = { 150, 150, 170, 255 };
            const SDL_Color col_accent = { 60, 140, 255, 255 };

            const int title_h = font_height_with_cjk(font_title_, cjk_title_);
            const int card_s = icon_ ? std::max(84, h / 7) : 0;
            const int card_gap = icon_ ? 24 : 0;
            const int title_y = h / 2 - title_h - 8 + (icon_ ? (card_s / 4) : 0);

            if (icon_) {
                const int card_x = w / 2 - card_s / 2;
                const int card_y = title_y - card_s - card_gap;
                const int radius = std::max(14, card_s / 5);

                switch_fill_round_rect(canvas_, card_x - 3, card_y - 3, card_s + 6, card_s + 6,
                    radius + 2, SDL_MapRGBA(canvas_->format, 60, 140, 255, 65));
                switch_fill_round_rect(canvas_, card_x, card_y, card_s, card_s,
                    radius, SDL_MapRGBA(canvas_->format, 34, 38, 54, 255));

                const int pad = std::max(8, card_s / 10);
                SDL_Rect dst = { card_x + pad, card_y + pad, card_s - pad * 2, card_s - pad * 2 };
                switch_blit_scaled_smooth(canvas_, icon_, dst);
            }

            blit_centered(font_title_, cjk_title_, title_, title_y, col_text);

            int after_indicator_y = 0;

            if (show_progress_) {
                const int bar_w = std::min(560, w * 48 / 100);
                const int bar_h = 16;
                const int bar_x = w / 2 - bar_w / 2;
                const int bar_y = title_y + title_h + 28;

                // 轨道底色
                switch_fill_round_rect(canvas_, bar_x, bar_y, bar_w, bar_h, bar_h / 2,
                    SDL_MapRGBA(canvas_->format, 42, 46, 64, 255));

                // 填充进度
                const int fill_w = (bar_w * progress_pct_) / 100;
                if (fill_w >= bar_h) {
                    switch_fill_round_rect(canvas_, bar_x, bar_y, fill_w, bar_h, bar_h / 2,
                        SDL_MapRGBA(canvas_->format, col_accent.r, col_accent.g, col_accent.b, 255));
                } else if (fill_w > 0) {
                    switch_fill_circle(canvas_, bar_x + bar_h / 2, bar_y + bar_h / 2, bar_h / 2,
                        SDL_MapRGBA(canvas_->format, col_accent.r, col_accent.g, col_accent.b, 255));
                }

                const std::string pct_text = fmt::format("{}%", progress_pct_);
                blit_centered(font_small_, cjk_small_, pct_text, bar_y + bar_h + 10, col_text);
                after_indicator_y = bar_y + bar_h + 10 + font_height_with_cjk(font_small_, cjk_small_) + 12;
            } else {
                // 转圈：8 个圆点绕一圈，phase 每帧 +1
                const int cx = w / 2;
                const int cy = title_y + title_h + 44;
                const int radius = 22;
                const int dots = 8;

                for (int i = 0; i < dots; i++) {
                    const int lit = (i - phase_) & (dots - 1);
                    const float ang = static_cast<float>(i) * 6.2831853f / static_cast<float>(dots);

                    const int dx = cx + static_cast<int>(std::cos(ang) * radius);
                    const int dy = cy + static_cast<int>(std::sin(ang) * radius);
                    const int r = (lit == 0) ? 5 : ((lit < 3) ? 4 : 3);
                    const std::uint8_t alpha = (lit == 0) ? 255 : ((lit < 3) ? 165 : 85);

                    switch_fill_circle(canvas_, dx, dy, r,
                        SDL_MapRGBA(canvas_->format, col_accent.r, col_accent.g, col_accent.b, alpha));
                }

                after_indicator_y = cy + radius + 22;
            }

            // 副标题支持 '\n' 手动分行（TTF_RenderUTF8_Blended 不认换行）
            {
                int line_y = after_indicator_y;
                std::size_t start = 0;

                while (start <= subtitle_.size()) {
                    const std::size_t nl = subtitle_.find('\n', start);
                    const std::string one = subtitle_.substr(start,
                        (nl == std::string::npos) ? std::string::npos : nl - start);

                    if (!one.empty())
                        blit_centered(font_small_, cjk_small_, one, line_y, col_dim);

                    line_y += line_skip_with_cjk(font_small_, cjk_small_);

                    if (nl == std::string::npos)
                        break;

                    start = nl + 1;
                }
            }

            // 已用时间，让玩家确认程序还活着（提示类画面不需要）
            if (show_elapsed_) {
                const std::uint32_t elapsed_s = (SDL_GetTicks() - start_ms_) / 1000;
                const std::string elapsed = warn_power_
                    ? fmt::format("已用时 {}:{:02}  -  请勿断电",
                          static_cast<unsigned>(elapsed_s / 60), static_cast<unsigned>(elapsed_s % 60))
                    : fmt::format("已用时 {}:{:02}",
                          static_cast<unsigned>(elapsed_s / 60), static_cast<unsigned>(elapsed_s % 60));
                blit_centered(font_small_, cjk_small_, elapsed, h - 64, col_dim);
            }

            drivers::graphics_command_builder uploader;
            uploader.update_bitmap(tex_, reinterpret_cast<const char *>(canvas_->pixels),
                static_cast<std::size_t>(canvas_->pitch) * h, eka2l1::vec2(0, 0), eka2l1::vec2(w, h));

            drivers::command_list upload_list = uploader.retrieve_command_list();
            state_->graphics_driver->submit_command_list(upload_list);

            // 非阻塞：上一帧没 present 完就跳过。等待画面必须保持"活着"，
            // 否则主线程卡在 wait_for 里，init_event / emu_frames 都检查不到，
            // 表现就是「转圈不动、等 15 分钟也进不去」（踩过）。
            if (!switch_present_fullscreen(*state_, tex_, w, h, &state_->ui_present_status, false)) {
                if (++stuck_frames_ >= 240) {   // 约 4 秒
                    LOG_WARN(FRONTEND_CMDLINE, "Wait screen present stuck for 4s, resetting status");
                    state_->ui_present_status = 0;
                    stuck_frames_ = 0;
                }
            } else {
                stuck_frames_ = 0;
            }

            phase_ = (phase_ + 1) & 7;
        }

        void end() {
            if (!state_)
                return;

            // 纹理是 UI 共用的那张，不能在这里销毁（销毁是同步命令，会和
            // 图形线程的 eglSwapBuffers 互锁），只丢引用。
            tex_ = 0;

            if (canvas_) {
                SDL_FreeSurface(canvas_);
                canvas_ = nullptr;
            }

            // 字体来自进程级缓存，不能在这里关（关掉之后下一屏就是悬空指针）
            font_title_ = nullptr;
            font_small_ = nullptr;
            cjk_title_ = nullptr;
            cjk_small_ = nullptr;

            // CJK 字体是缓存里的，统一释放后再 TTF_Quit，避免留下悬空指针
            cjk_title_ = nullptr;
            cjk_small_ = nullptr;
            switch_release_cjk_fonts();

            state_ = nullptr;
        }

        ~switch_wait_screen() {
            end();
        }
    };

    // =========================================================================
    // 通用列表界面
    //
    // 固件选择 / 固件删除 / 系统菜单三处都是「一列条目 + 上下选 + A 确认 + B 返回」，
    // 用同一套绘制和事件循环，避免再抄三遍。
    // =========================================================================

    struct switch_list_entry {
        std::string title;
        std::string detail;   ///< 右侧灰字（可以为空）
    };

    /**
     * @brief 显示一个模态列表。
     *
     * @return 选中的下标；-1 表示取消 / 用户要求退出。
     */
    static int switch_show_list(emulator_state &state, const std::string &title,
        const std::string &subtitle, const std::vector<switch_list_entry> &entries,
        const std::string &empty_hint, const std::string &footer_hint) {
        LOG_INFO(FRONTEND_CMDLINE, "List screen: opening '{}' ({} entries)", title,
            static_cast<int>(entries.size()));
        log::flush_log();

        if (!state.window)
            return -1;

        if (!switch_wait_graphics_ready(state))
            return -1;

        if (!switch_ensure_ttf())
            return -1;

        const eka2l1::vec2 fb = state.window->window_fb_size();
        const int w = (fb.x > 0) ? fb.x : 1280;
        const int h = (fb.y > 0) ? fb.y : 720;

        switch_ui_fonts fonts;
        if (!fonts.load(h)) {
            fonts.close_main();
            switch_release_cjk_fonts();
            return -1;
        }

        SDL_Surface *canvas = SDL_CreateRGBSurface(0, w, h, 32,
            0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);

        drivers::handle tex = canvas ? switch_ui_texture(state, w, h) : 0;

        if (!canvas || (tex == 0)) {
            LOG_ERROR(FRONTEND_CMDLINE, "List screen: failed to create canvas/texture");
            if (canvas)
                SDL_FreeSurface(canvas);
            fonts.close_main();
            switch_release_cjk_fonts();
            return -1;
        }

        LOG_INFO(FRONTEND_CMDLINE, "List screen: canvas+texture ready ({}x{})", w, h);
        log::flush_log();

        const int margin = std::max(28, w / 32);
        const int bar_h = std::max(72, h / 9);
        const int row_h = std::max(52, line_skip_with_cjk(fonts.body, fonts.cjk_body) * 2);
        const int footer_h = line_skip_with_cjk(fonts.small, fonts.cjk_small) + 24;
        const int rows_visible = std::max(1, (h - footer_h - (bar_h + 24)) / row_h);

        const Uint32 col_bg = SDL_MapRGBA(canvas->format, 18, 18, 28, 255);
        const Uint32 col_bar = SDL_MapRGBA(canvas->format, 30, 30, 44, 255);
        const Uint32 col_accent = SDL_MapRGBA(canvas->format, 60, 140, 255, 255);
        const Uint32 col_sel = SDL_MapRGBA(canvas->format, 40, 76, 150, 255);
        const Uint32 col_row = SDL_MapRGBA(canvas->format, 26, 26, 38, 255);

        const SDL_Color col_text = { 235, 235, 245, 255 };
        const SDL_Color col_dim = { 140, 140, 160, 255 };
        const SDL_Color col_sel_text = { 255, 255, 255, 255 };
        const SDL_Color col_accent_text = { 90, 170, 255, 255 };

        int selected = 0;
        int scroll = 0;
        bool dirty = true;
        bool running = true;
        int present_stuck = 0;

        state.window->ensure_controller();

        while (running) {
            SDL_Event ev;
            while (SDL_PollEvent(&ev)) {
                if (ev.type == SDL_QUIT) {
                    state.should_emu_quit.store(true);
                    running = false;
                    selected = -1;
                    break;
                }

                if (ev.type == SDL_CONTROLLERDEVICEADDED || ev.type == SDL_JOYDEVICEADDED) {
                    state.window->ensure_controller();
                    continue;
                }

                // 触摸：点哪一行就选哪一行并确认
                if (ev.type == SDL_FINGERUP) {
                    const int py = static_cast<int>(ev.tfinger.y * static_cast<float>(h));
                    const int list_top = bar_h + 24;
                    const int count = static_cast<int>(entries.size());

                    if ((py >= list_top) && (py < list_top + rows_visible * row_h)) {
                        const int index = scroll + (py - list_top) / row_h;
                        if (index < count) {
                            selected = index;
                            running = false;
                            break;
                        }
                    }

                    continue;
                }

                SDL_Keycode key = SDLK_UNKNOWN;
                if (ev.type == SDL_KEYDOWN && !ev.key.repeat)
                    key = ev.key.keysym.sym;
                else if (ev.type == SDL_CONTROLLERBUTTONDOWN)
                    key = switch_menu_key_from_button(ev.cbutton.button);

                if (key == SDLK_UNKNOWN)
                    continue;

                const int count = static_cast<int>(entries.size());

                if (key == SDLK_UP) {
                    if (count > 0) {
                        selected = (selected - 1 + count) % count;
                        dirty = true;
                    }
                } else if (key == SDLK_DOWN) {
                    if (count > 0) {
                        selected = (selected + 1) % count;
                        dirty = true;
                    }
                } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                    if (count > 0) {
                        running = false;
                        break;
                    }
                } else if (key == SDLK_ESCAPE || key == SDLK_F1 || key == SDLK_BACKSPACE) {
                    running = false;
                    selected = -1;
                    break;
                }
            }

            if (!running)
                break;

            if (selected < scroll)
                scroll = selected;
            else if (selected >= scroll + rows_visible)
                scroll = selected - rows_visible + 1;

            if (dirty) {
                SDL_FillRect(canvas, nullptr, col_bg);

                SDL_Rect bar = { 0, 0, w, bar_h };
                SDL_FillRect(canvas, &bar, col_bar);

                SDL_Rect accent = { 0, bar_h, w, 2 };
                SDL_FillRect(canvas, &accent, col_accent);

                const int title_h = font_height_with_cjk(fonts.title, fonts.cjk_title);
                draw_text_cjk(canvas, fonts.title, fonts.cjk_title, title, margin,
                    (bar_h - title_h) / 2, col_accent_text);

                if (fonts.small) {
                    const int sub_h = font_height_with_cjk(fonts.small, fonts.cjk_small);
                    draw_text_cjk_right(canvas, fonts.small, fonts.cjk_small, subtitle,
                        w - margin, (bar_h - sub_h) / 2, col_dim);
                }

                if (entries.empty()) {
                    const int hint_h = font_height_with_cjk(fonts.body, fonts.cjk_body);
                    draw_text_cjk_centered(canvas, fonts.body, fonts.cjk_body, empty_hint,
                        w / 2, h / 2 - hint_h, col_dim);
                } else {
                    const int list_top = bar_h + 24;

                    for (int i = 0; i < rows_visible; i++) {
                        const int index = scroll + i;
                        if (index >= static_cast<int>(entries.size()))
                            break;

                        const int y = list_top + i * row_h;
                        const bool is_sel = (index == selected);

                        SDL_Rect row = { margin, y, w - margin * 2, row_h - 6 };
                        SDL_FillRect(canvas, &row, is_sel ? col_sel : col_row);

                        if (is_sel) {
                            SDL_Rect sel_bar = { margin, y, 5, row_h - 6 };
                            SDL_FillRect(canvas, &sel_bar, col_accent);
                        }

                        const int text_y = y
                            + (row_h - 6 - font_height_with_cjk(fonts.body, fonts.cjk_body)) / 2;

                        draw_text_cjk(canvas, fonts.body, fonts.cjk_body, entries[index].title,
                            margin + 24, text_y, is_sel ? col_sel_text : col_text);

                        if (fonts.small && !entries[index].detail.empty()) {
                            draw_text_cjk_right(canvas, fonts.small, fonts.cjk_small,
                                entries[index].detail, w - margin - 16, text_y, col_dim);
                        }
                    }
                }

                if (fonts.small && !footer_hint.empty()) {
                    draw_text_cjk_centered(canvas, fonts.small, fonts.cjk_small, footer_hint,
                        w / 2, h - footer_h + 6, col_dim);
                }

                drivers::graphics_command_builder uploader;
                uploader.update_bitmap(tex, reinterpret_cast<const char *>(canvas->pixels),
                    static_cast<std::size_t>(canvas->pitch) * h, eka2l1::vec2(0, 0), eka2l1::vec2(w, h));

                drivers::command_list upload_list = uploader.retrieve_command_list();
                state.graphics_driver->submit_command_list(upload_list);

                dirty = false;
            }

            // 千万不能在这失败分支里把 status 清成 0：
            // switch_present_fullscreen 就是靠 *status == -100 判断「上一帧还没回来」，
            // 清掉之后下一帧会再提交一次 present，命令队列越堆越多 —— 表现就是卡死。
            // 和主界面一样：连续卡 4 秒才重置。
            if (!switch_present_fullscreen(state, tex, w, h, &state.ui_present_status, false)) {
                if (++present_stuck >= 240) {
                    LOG_WARN(FRONTEND_CMDLINE, "List screen present stuck for 4s, resetting status");
                    state.ui_present_status = 0;
                    present_stuck = 0;
                }
            } else {
                present_stuck = 0;
            }

            SDL_Delay(1);
        }

        // 纹理是 UI 共用的那张，不在这里销毁（同步命令会和图形线程互锁）
        SDL_FreeSurface(canvas);
        fonts.close_main();
        switch_release_cjk_fonts();

        LOG_INFO(FRONTEND_CMDLINE, "List screen: '{}' closed, selection {}", title, selected);
        log::flush_log();

        if (selected >= 0 && selected < static_cast<int>(entries.size()))
            return selected;

        return -1;
    }

    /// 把 guest 当前这一帧画到 canvas 上（按 host_rotation 旋转、等比铺满）。
    ///
    /// 菜单打开期间 guest 是暂停的，所以这张背景不用每帧重采；
    /// 有了它，半透明菜单底下就能看到游戏画面，切换屏幕方向时一眼能看出效果。
    static void switch_blit_guest_backdrop(emulator_state &state, SDL_Surface *canvas) {
        if (!canvas || !state.frame_snapshot_ready.load()) {
            return;
        }

        const std::uint8_t *buffer = state.frame_snapshot_pixels.data();
        if (!buffer) {
            return;
        }

        const eka2l1::vec2 size = { state.frame_snapshot_w, state.frame_snapshot_h };
        if ((size.x <= 1) || (size.y <= 1)) {
            return;
        }

        const int bpp = state.frame_snapshot_bpp;
        if ((bpp != 16) && (bpp != 32)) {
            return;
        }

        const int src_pitch = epoc::get_byte_width(size.x, bpp);

        // 先按原始分辨率转成一张小图（不做旋转、不做放大），
        // 再用双线性缩到画布上 —— 否则 240×320 直接最近邻放大到 960×720
        // 会变成一块块马赛克，看起来就是「放大失真」。
        SDL_Surface *frame = SDL_CreateRGBSurface(0, size.x, size.y, 32,
            0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);

        if (!frame) {
            return;
        }

        for (int y = 0; y < size.y; y++) {
            Uint32 *dst_row = reinterpret_cast<Uint32 *>(static_cast<std::uint8_t *>(frame->pixels)
                + y * frame->pitch);
            const std::uint8_t *src_row = buffer + y * src_pitch;

            for (int x = 0; x < size.x; x++) {
                const std::uint8_t *p = src_row + x * (bpp / 8);

                Uint8 r = 0;
                Uint8 g = 0;
                Uint8 b = 0;

                if (bpp == 16) {
                    const std::uint16_t v = *reinterpret_cast<const std::uint16_t *>(p);
                    r = static_cast<Uint8>(((v >> 11) & 0x1F) * 255 / 31);
                    g = static_cast<Uint8>(((v >> 5) & 0x3F) * 255 / 63);
                    b = static_cast<Uint8>((v & 0x1F) * 255 / 31);
                } else {
                    b = p[0];
                    g = p[1];
                    r = p[2];
                }

                dst_row[x] = (static_cast<Uint32>(255) << 24)
                    | (static_cast<Uint32>(r) << 16)
                    | (static_cast<Uint32>(g) << 8)
                    | static_cast<Uint32>(b);
            }
        }

        // 等比铺满（contain）：不拉伸、不变形，两侧/上下留黑边
        const float scale = std::min(static_cast<float>(canvas->w) / size.x,
            static_cast<float>(canvas->h) / size.y);

        const int dw = std::max(1, static_cast<int>(size.x * scale));
        const int dh = std::max(1, static_cast<int>(size.y * scale));
        const int dx = (canvas->w - dw) / 2;
        const int dy = (canvas->h - dh) / 2;

        // **最近邻**放大，和模拟器自己呈现游戏的清晰度一致。
        //
        // 之前用双线性：240×320 放到 540×720 会把像素糊成一片，看起来就是
        // 「被放大 + 失真」。这里直接复制像素，边缘是硬的、和游戏画面一致。
        for (int y = 0; y < dh; y++) {
            const int sy = y * size.y / dh;
            const Uint32 *src_row = reinterpret_cast<const Uint32 *>(
                static_cast<const std::uint8_t *>(frame->pixels) + sy * frame->pitch);

            Uint32 *dst_row = reinterpret_cast<Uint32 *>(static_cast<std::uint8_t *>(canvas->pixels)
                + (dy + y) * canvas->pitch) + dx;

            for (int x = 0; x < dw; x++) {
                dst_row[x] = src_row[x * size.x / dw];
            }
        }

        SDL_FreeSurface(frame);
    }

    /**
     * @brief 悬浮式快捷菜单（居中小面板，不做全屏列表）。
     *
     * 全部由 **UI 线程** 自己画、自己 present：
     *   canvas -> switch_ui_texture -> switch_present_fullscreen
     * 和 guest 帧没有任何数据交换，所以既不会互锁，也不会有“菜单/游戏交替”的闪屏。
     *
     * @return 选中的下标；-1 表示取消。
     */
    static int switch_show_osd_panel(emulator_state &state,
        const std::vector<switch_list_entry> &entries, const std::string &title) {
        if (!state.window || !switch_wait_graphics_ready(state) || !switch_ensure_ttf()) {
            return -1;
        }

        const eka2l1::vec2 fb = state.window->window_fb_size();
        const int w = (fb.x > 0) ? fb.x : 1280;
        const int h = (fb.y > 0) ? fb.y : 720;

        switch_ui_fonts fonts;
        if (!fonts.load(h)) {
            fonts.close_main();
            return -1;
        }

        SDL_Surface *canvas = SDL_CreateRGBSurface(0, w, h, 32,
            0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);

        drivers::handle tex = canvas ? switch_ui_texture(state, w, h) : 0;
        if (!canvas || (tex == 0)) {
            if (canvas)
                SDL_FreeSurface(canvas);
            fonts.close_main();
            return -1;
        }

        const int title_h = font_height_with_cjk(fonts.title, fonts.cjk_title);
        const int body_h = font_height_with_cjk(fonts.body, fonts.cjk_body);
        const int small_h = font_height_with_cjk(fonts.small, fonts.cjk_small);

        const int pad = std::max(22, w / 44);
        const int row_h = std::max(52, body_h + std::max(26, h / 24));
        const int rows = static_cast<int>(entries.size());

        const int panel_w = std::min(w - pad * 2, std::max(560, w * 52 / 100));
        const int panel_h = pad * 2 + title_h + std::max(14, h / 42) + row_h * rows;
        const int panel_x = (w - panel_w) / 2;
        const int panel_y = (h - panel_h) / 2;

        int selected = 0;
        int present_stuck = 0;
        bool running = true;

        // 背景：把 guest 当前这一帧抓一份（打开菜单期间它是暂停的，只需抓一次）。
        // 半透明菜单底下能看到游戏画面，切换屏幕方向时一眼就知道转没转。
        SDL_Surface *backdrop = SDL_CreateRGBSurface(0, w, h, 32,
            0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);

        if (backdrop) {
            SDL_FillRect(backdrop, nullptr, SDL_MapRGBA(backdrop->format, 8, 8, 12, 255));
            switch_blit_guest_backdrop(state, backdrop);

            // 采样确认「转换后」的背景到底有没有内容（排除转换/坐标算错）
            std::uint64_t backdrop_sum = 0;
            const std::uint8_t *backdrop_bytes = static_cast<const std::uint8_t *>(backdrop->pixels);
            const std::size_t backdrop_sample = std::min<std::size_t>(
                static_cast<std::size_t>(backdrop->pitch) * backdrop->h, 4096);

            for (std::size_t i = 0; i < backdrop_sample; i++) {
                backdrop_sum += backdrop_bytes[i];
            }

            LOG_INFO(FRONTEND_CMDLINE, "OSD backdrop: sum={} ({}x{}, snapshot ready={})",
                backdrop_sum, w, h, state.frame_snapshot_ready.load() ? "yes" : "no");
            log::flush_log();
        }

        while (running) {
            SDL_FillRect(canvas, nullptr, SDL_MapRGBA(canvas->format, 8, 8, 12, 255));

            if (backdrop) {
                SDL_BlitSurface(backdrop, nullptr, canvas, nullptr);
            }

            // 面板本身半透明。
            //
            // 这里**不再**整屏压暗：一旦某个平台的 SDL_FillRect 忽略 alpha
            // （把半透明黑当成纯黑填满），背景就会被整块盖掉——正是「明明是
            // 半透明菜单却是全黑」的现象。压暗改成只靠面板自身的 alpha。
            SDL_SetSurfaceBlendMode(canvas, SDL_BLENDMODE_BLEND);

            // 面板透明度：205/255 ≈ 80%，能透出底下的画面又保证文字可读
            switch_fill_round_rect(canvas, panel_x, panel_y, panel_w, panel_h,
                std::max(16, h / 40), SDL_MapRGBA(canvas->format, 26, 28, 34, 205));

            switch_draw_round_rect_outline(canvas, panel_x, panel_y, panel_w, panel_h,
                std::max(16, h / 40), std::max(2, h / 360), 208, 214, 228, 90);

            draw_text_cjk(canvas, fonts.title, fonts.cjk_title, title,
                panel_x + pad, panel_y + pad, SDL_Color{ 244, 244, 250, 255 });

            const int list_top = panel_y + pad + title_h + std::max(10, h / 60);

            for (int i = 0; i < rows; i++) {
                const int y = list_top + i * row_h;
                const bool sel = (i == selected);

                if (sel) {
                    switch_fill_round_rect(canvas, panel_x + 12, y, panel_w - 24, row_h - 8,
                        std::max(10, row_h / 6), SDL_MapRGBA(canvas->format, 54, 104, 188, 255));
                }

                draw_text_cjk(canvas, fonts.body, fonts.cjk_body, entries[i].title,
                    panel_x + pad, y + (row_h - 8 - body_h) / 2,
                    sel ? SDL_Color{ 255, 255, 255, 255 } : SDL_Color{ 228, 230, 238, 255 });

                if (!entries[i].detail.empty()) {
                    draw_text_cjk_right(canvas, fonts.small, fonts.cjk_small, entries[i].detail,
                        panel_x + panel_w - pad, y + (row_h - 8 - small_h) / 2,
                        sel ? SDL_Color{ 226, 238, 255, 255 } : SDL_Color{ 140, 142, 154, 255 });
                }
            }

            draw_text_cjk_centered(canvas, fonts.small, fonts.cjk_small,
                "↑↓ 选择    A 确认    B 返回", panel_x + panel_w / 2,
                panel_y + panel_h - small_h - std::max(8, h / 70),
                SDL_Color{ 132, 134, 146, 255 });

            drivers::graphics_command_builder uploader;
            uploader.update_bitmap(tex, reinterpret_cast<const char *>(canvas->pixels),
                static_cast<std::size_t>(canvas->pitch) * h, eka2l1::vec2(0, 0),
                eka2l1::vec2(w, h));
            drivers::command_list upload_list = uploader.retrieve_command_list();
            state.graphics_driver->submit_command_list(upload_list);

            if (!switch_present_fullscreen(state, tex, w, h, &state.ui_present_status, false)) {
                if (++present_stuck >= 240) {
                    state.ui_present_status = 0;
                    present_stuck = 0;
                }
            } else {
                present_stuck = 0;
            }

            SDL_Event ev;
            while (SDL_PollEvent(&ev)) {
                if (ev.type == SDL_QUIT) {
                    state.should_emu_quit.store(true);
                    running = false;
                    break;
                }

                if (ev.type == SDL_CONTROLLERDEVICEADDED || ev.type == SDL_JOYDEVICEADDED) {
                    state.window->ensure_controller();
                    continue;
                }

                if (ev.type == SDL_FINGERUP) {
                    const int py = static_cast<int>(ev.tfinger.y * static_cast<float>(h));
                    const int idx = (py - list_top) / row_h;

                    if ((py >= list_top) && (idx >= 0) && (idx < rows)) {
                        selected = idx;
                        running = false;
                    }

                    continue;
                }

                SDL_Keycode key = SDLK_UNKNOWN;
                if (ev.type == SDL_KEYDOWN && !ev.key.repeat)
                    key = ev.key.keysym.sym;
                else if (ev.type == SDL_CONTROLLERBUTTONDOWN)
                    key = switch_menu_key_from_button(ev.cbutton.button);

                if (key == SDLK_UNKNOWN)
                    continue;

                if ((key == SDLK_UP) || (key == SDLK_2) || (key == SDLK_8)) {
                    selected = (selected - 1 + rows) % rows;
                    continue;
                }

                if (key == SDLK_DOWN) {
                    selected = (selected + 1) % rows;
                    continue;
                }

                if ((key == SDLK_RETURN) || (key == SDLK_KP_ENTER)) {
                    running = false;
                    continue;
                }

                // 其它键（B / ESC / ＋ / －）都当取消
                selected = -1;
                running = false;
            }

            SDL_Delay(16);
        }

        SDL_FreeSurface(canvas);
        fonts.close_main();

        return selected;
    }

    /**
     * @brief 游戏内快捷菜单（长按 ＋）：叠加在**实时**游戏画面上。
     *
     * 这是最初那版的做法，也是玩家觉得最好用的：
     *   * 面板像素画进 state.osd_pixels；
     *   * 合成由**模拟器线程**在 guest 每帧重绘时把它叠上去；
     *   * guest 停着重绘时，用 request_screen_redraw 让模拟器线程补一帧。
     *
     * 所以背景一直是活的（旋转、动画都能实时看到），也不会像全屏面板那样
     * 每次切角度都「闪一下」。
     */
    void show_osd_menu(emulator_state &state) {


        // 长按 ＋ 触发菜单时，「9」的按下已经发给 guest，而抬起事件会被下面的
        // 模态循环吃掉。结果 guest 一直以为 9 还按着（还带着重复定时器），
        // 关掉菜单后方向/数字键全被它挡掉 —— 实机表现就是「关掉菜单后 8 键失灵，
        // 再按一下 ＋ 才恢复」。
        //
        // 注意：**必须无条件补发**。调用链里 run loop 先调了
        // reset_plus_minus_chord()（把 g_plus_held 清成 false），再进本函数，
        // 所以按标志位判断永远不成立 —— 这就是上一版没修好的原因。
        // 没按下过时多发一个「抬起」是无害的（窗口服务器只当一次空按键）。
        push_guest_key(&state, SDLK_9, false);
        push_guest_key(&state, SDLK_7, false);

        reset_plus_minus_chord();

        switch_osd_menu_legacy(state);

        // Keep polling SDL until the OS thread acknowledges the request.
    }

    /**
     * @brief 全屏面板式快捷菜单（UI 线程自绘，背景是抓帧快照）。
     *
     * 现在不走了 —— 保留了实现，方便以后做「无 game 背景」的场景（比如启动器）。
     */
    [[maybe_unused]] static void switch_show_osd_menu_panel(emulator_state &state) {
        static const int kRotateValues[] = { 0, 90, 180, 270 };

        int rot_index = 0;
        for (int i = 0; i < 4; i++) {
            if (kRotateValues[i] == state.host_rotation.load()) {
                rot_index = i;
                break;
            }
        }

        while (true) {
            const bool numeric_dpad = state.numeric_keypad_as_dpad.load();

            std::vector<switch_list_entry> entries;
            entries.push_back({ fmt::format("旋转屏幕：{}°", kRotateValues[rot_index]),
                "A: 顺时针 90°" });
            entries.push_back({ "手柄键位说明", "A: 查看" });
            entries.push_back({ "退出应用", "A: 关闭当前应用" });

            // 先让 guest 跑一小会，抓一帧当菜单背景（GPU 回读只能在模拟器线程做），
            // 然后再暂停 —— 不暂停的话 guest 和 UI 会往同一个 swapchain 上轮流写。
            state.should_emu_pause.store(false);
            state.pause_event.set();

            state.frame_snapshot_ready.store(false);
            state.request_frame_snapshot.store(true);

            // 等回读完成（最多 2 秒）。之前只等 300ms，遇到模拟器线程正忙于
            // guest 代码时就直接放弃了 —— 背景自然是黑的。
            int waited_ms = 0;

            while ((waited_ms < 2000) && !state.frame_snapshot_ready.load()
                && !state.should_emu_quit.load()) {
                SDL_Delay(5);
                waited_ms += 5;
            }

            LOG_INFO(FRONTEND_CMDLINE, "OSD: frame snapshot {} after {} ms",
                state.frame_snapshot_ready.load() ? "ready" : "NOT ready", waited_ms);
            log::flush_log();

            state.should_emu_pause.store(true);

            const int choice = switch_show_osd_panel(state, entries, "快捷菜单");

            // 只有真正离开菜单时才恢复 guest；
            // 「旋转 / 切换 2468 / 查看键位说明」都要留在菜单里（会重新抓背景），
            // 中途 unpause 会让游戏画面闪一下。
            const bool stay_in_menu = (choice >= 0) && (choice <= 1);

            if (!stay_in_menu) {
                state.should_emu_pause.store(false);
                state.pause_event.set();
            }

            if (choice == 0) {
                // 旋转后**留在菜单里**，只把背景重新抓一份：
                // 现在面板是半透明的，转完立刻就能从菜单底下看到新的画面方向。
                rot_index = (rot_index + 1) % 4;
                state.host_rotation.store(kRotateValues[rot_index]);

                // 游戏内旋转同样按应用保存，下次启动直接用这个角度
                if (state.running_app_uid.load() != 0) {
                    switch_set_app_rotation(state.running_app_uid.load(),
                        state.host_rotation.load());
                }

                continue;
            }

            if (choice == 1) {
                std::vector<switch_list_entry> rows = {
                    { "A / B", "确定 / 返回；应用内：数字 5 / 0" },
                    { "X / Y", "应用内：数字 3 / 1" },
                    { "L / R", "应用内：左软键 / 右软键" },
                    { "ZL / ZR", "应用内：星号 * / 井号 #" },
                    { "十字键", "移动光标；应用内同时发 2/4/6/8" },
                    { "＋ 长按", "打开本菜单（应用内短按：数字 9）" },
                    { "－", "应用内：数字 7" },
                };

                switch_show_list(state, "手柄键位说明", "", rows, "", "A/B: 返回");
                continue;
            }

            if (choice == 2) {
                LOG_INFO(FRONTEND_CMDLINE, "OSD: quit app requested");
                log::flush_log();
                state.request_quit_app.store(true);

            }

            return;
        }
    }

    // =========================================================================
    // 固件管理（安装 / 删除）
    //
    // 以前是「没有固件就在启动时自动把 firmware/ 里的第一对装上」，玩家没有选择权，
    // 装错了也只能删 SD 卡。现在改成：先进界面 → 列出 firmware/ 里的候选 →
    // 自己挑一个装；已经装过的可以在系统菜单里删掉。
    // =========================================================================

    struct switch_firmware_candidate {
        std::string rpkg;
        std::string rom;
        std::string label;
    };

    static std::string switch_file_stem(const std::string &path) {
        std::string name = switch_file_name(path);
        const std::size_t dot = name.find_last_of('.');
        return (dot == std::string::npos) ? name : name.substr(0, dot);
    }

    /// 扫描 firmware/，把 .rpkg 和 .rom 配成对（同名的优先，否则配第一个 .rom）
    static std::vector<switch_firmware_candidate> switch_scan_firmware_candidates() {
        const std::string dir = switch_data_path("firmware/");
        const std::vector<std::string> rpkgs = switch_list_files(dir, { ".rpkg" });
        const std::vector<std::string> roms = switch_list_files(dir, { ".rom" });

        std::vector<switch_firmware_candidate> result;
        if (rpkgs.empty() || roms.empty())
            return result;

        for (const std::string &rpkg : rpkgs) {
            switch_firmware_candidate cand;
            cand.rpkg = rpkg;
            cand.rom = roms[0];
            cand.label = switch_file_stem(rpkg);

            for (const std::string &rom : roms) {
                if (common::compare_ignore_case(switch_file_stem(rom).c_str(), cand.label.c_str()) == 0) {
                    cand.rom = rom;
                    break;
                }
            }

            result.push_back(cand);
        }

        return result;
    }

    /**
     * @brief 安装一份固件（带等待画面）。
     *
     * 解包 RPKG 是几千个文件的纯 I/O，放到独立线程，主线程刷新画面。
     */
    static bool switch_install_firmware(emulator_state &state,
        const switch_firmware_candidate &cand, std::string *err) {
        std::atomic<bool> done{ false };
        std::atomic<int> pct{ 0 };
        std::mutex stage_mtx;
        std::string stage_text = fmt::format("{}，请稍候", cand.label);
        bool ok = false;

        auto on_progress = [&](const int p, const std::string &msg) {
            pct.store(p);
            const std::lock_guard<std::mutex> guard(stage_mtx);
            stage_text = msg;
        };

        auto do_install = [&]() {
            ok = install_device_files(state, cand.rpkg, cand.rom, err, on_progress);
            if (ok) {
                on_progress(98, "正在启动系统...");
                state.bootstrap_system_with_device();
                on_progress(100, "固件安装完成");
            }

            done.store(true);
        };

        switch_wait_screen ws;
        ws.set_progress(0);
        if (ws.begin(state, "正在安装固件", stage_text)) {
            emu_thread installer;

            if (installer.start(do_install)) {
                while (!done.load() && !state.should_emu_quit.load()) {
                    ws.set_progress(pct.load());
                    {
                        const std::lock_guard<std::mutex> guard(stage_mtx);
                        ws.set_subtitle(stage_text);
                    }
                    ws.pump();
                    SDL_Delay(60);
                }

                installer.join();
            } else {
                do_install();
            }

            ws.end();
        } else {
            do_install();
        }

        return ok;
    }

    /**
     * @brief 固件选择界面：让玩家从 firmware/ 里挑一个装。
     *
     * @return true = 装好了；false = 用户取消 / 没装成。
     */
    static bool switch_pick_and_install_firmware(emulator_state &state) {
        const std::vector<switch_firmware_candidate> candidates = switch_scan_firmware_candidates();

        std::vector<switch_list_entry> entries;
        for (const switch_firmware_candidate &cand : candidates) {
            switch_list_entry entry;
            entry.title = cand.label;
            entry.detail = switch_file_name(cand.rom);
            entries.push_back(std::move(entry));
        }

        const int choice = switch_show_list(state, "选择固件", "sdmc:/switch/nseka2l1/firmware/",
            entries,
            "firmware/ 里没有可用的固件\n请把 .rpkg 和 .rom 各一个放进\nsdmc:/switch/nseka2l1/firmware/",
            "A: 安装    B: 退出");

        if (choice < 0)
            return false;

        std::string err;
        if (!switch_install_firmware(state, candidates[choice], &err)) {
            LOG_ERROR(FRONTEND_CMDLINE, "Firmware install failed: {}", err);

            switch_list_entry entry;
            entry.title = "安装失败";
            entry.detail = err;

            switch_show_list(state, "安装失败", "", { entry },
                "安装失败，请检查 firmware/ 里的文件", "A/B: 返回");
            return false;
        }

        return true;
    }

    /// 递归删除目录。common::remove 底层是 ::remove()/RemoveDirectoryW，
    /// 只能删空目录 —— 固件的 drives/z/ 有几千个文件，必须自己递归。
    static void switch_remove_tree(const std::string &path) {
        if (!common::exists(path))
            return;

        std::string scan_dir = path;
        if (scan_dir.empty() || scan_dir.back() != '/')
            scan_dir += "/";

        auto iterator = common::make_directory_iterator(scan_dir, "");
        if (iterator && iterator->is_valid()) {
            iterator->detail = true;

            common::dir_entry entry = {};
            while (iterator->next_entry(entry) == 0) {
                if (entry.name.empty() || entry.name == "." || entry.name == "..")
                    continue;

                const std::string child = scan_dir + entry.name;

                if (entry.type == common::file_type::FILE_DIRECTORY)
                    switch_remove_tree(child);
                else
                    common::remove(child);
            }
        }

        common::remove(path);
    }

    /// 删除一份已安装的固件（注册表 + 解包出来的数据）
    static bool switch_delete_device(emulator_state &state, device *dvc, std::string *err) {
        if (!dvc)
            return false;

        const std::string code = dvc->firmware_code;
        const std::string model = dvc->model;

        if (!state.symsys->get_device_manager()->delete_device(code)) {
            if (err)
                *err = "删除注册表失败";

            return false;
        }

        // 解包出来的数据：roms/<firmware_code>/ 和 drives/z/
        // （drives/z 是固件的 Z: 盘，跟着固件走；不删会把 SD 卡塞满）
        switch_remove_tree(add_path(state.conf.storage, add_path("roms", code + "/")));
        switch_remove_tree(add_path(state.conf.storage, "drives/z/"));

        LOG_INFO(FRONTEND_CMDLINE, "Device deleted: {} ({})", model, code);
        return true;
    }

    /**
     * @brief 固件管理界面：列出已安装设备，选中即删除（带二次确认）。
     *
     * @return true = 确实删掉了一份（调用方应提示重启）。
     */
    static bool switch_manage_devices(emulator_state &state) {
        device_manager *dvcmngr = state.symsys->get_device_manager();
        if (!dvcmngr)
            return false;

        std::vector<switch_list_entry> entries;
        std::vector<device *> devices;

        for (std::size_t i = 0; i < dvcmngr->total(); i++) {
            device *dvc = dvcmngr->get(static_cast<std::uint8_t>(i));
            if (!dvc)
                continue;

            switch_list_entry entry;
            entry.title = fmt::format("{}  ({})", dvc->model, dvc->firmware_code);
            entry.detail = dvc->manufacturer;

            entries.push_back(std::move(entry));
            devices.push_back(dvc);
        }

        const int choice = switch_show_list(state, "删除固件", "选中后立即删除",
            entries, "还没有已安装的固件", "A: 删除    B: 返回");

        if (choice < 0 || choice >= static_cast<int>(devices.size()))
            return false;

        std::string target = entries[choice].title;
        std::string err;

        const int confirm = switch_show_list(state, "确认删除？", "",
            { { target, "" }, { "取消", "" } },
            "", "A: 确认    B: 返回");

        if (confirm != 0)
            return false;

        if (!switch_delete_device(state, devices[choice], &err)) {
            switch_show_list(state, "删除失败", "", { { err, "" } }, "", "A/B: 返回");
            return false;
        }

        switch_show_list(state, "已删除", "",
            { { target, "" }, { "请重启模拟器后生效", "" } }, "", "A/B: 返回");

        return true;
    }

    /**
     * @brief 启动器里的系统菜单（－ 键打开）。
     *
     * @return true 表示刚做过需要重启才生效的改动（安装 / 删除固件）。
     */
    static bool switch_show_system_menu(emulator_state &state) {
        const std::vector<switch_list_entry> entries = {
            { "安装固件", "从 firmware/ 选择" },
            { "删除固件", "清理已安装设备" },
            { "键位说明", "" },
            { "关闭", "" },
        };

        const int choice = switch_show_list(state, "系统菜单", "", entries, "",
            "A: 确定    B: 返回");

        switch (choice) {
        case 0: {
            if (switch_pick_and_install_firmware(state)) {
                switch_show_list(state, "安装完成", "",
                    { { "请重启模拟器后生效", "" } }, "", "A/B: 返回");
                return true;
            }
            break;
        }

        case 1:
            return switch_manage_devices(state);

        case 2: {
            switch_show_list(state, "键位说明", "",
                {
                    { "A / B", "启动器：确定 / 返回；应用内：数字 5 / 0" },
                    { "X / Y", "启动器：安装应用 / 安装固件；应用内：数字 3 / 1" },
                    { "L / R", "应用内：左软键 / 右软键" },
                    { "十字键 / 左摇杆", "移动光标；应用内同时发 2/4/6/8" },
                    { "＋ / －", "启动器：说明 / 系统菜单；应用内：数字 9 / 7" },
                    { "ZL / ZR", "应用内：星号 * / 井号 #" },
                    { "＋ 长按 0.7 秒", "应用内打开快捷菜单" },
                },
                "", "A/B: 返回");
            break;
        }

        default:
            break;
        }

        return false;
    }

    /**
     * @brief 显示主界面并等待用户选择。
     *
     * @return 选中的应用下标；-1 表示用户要求退出；-2 表示界面根本无法显示
     *         （没有图形驱动 / 字体 / 纹理），调用方应退回无 UI 直接启动。
     */
    // ============ 主界面（深色卡片轮播 + 底部工具栏） ============
    //
    // 布局参考 Switch 首页：
    //   顶部     选中的应用名（大号白字）+ 右侧设备信息
    //   中部     横向封面卡，选中卡蓝色描边 + 外发光，右侧留半张卡提示可滚动
    //   卡下方   平台徽标 / 游玩时长 / 上次游玩
    //   底部     左「L + 品牌」、中胶囊工具栏、右「Wi-Fi + 时钟 / A 选择」
    //
    // 所有内容都直接画在 SDL_Surface 上（Switch 没有 SDL_Renderer），
    // 只在本函数里画一次，由调用方 dirty 时才重绘。

    static int switch_isqrt(const int value) {
        if (value <= 0) {
            return 0;
        }

        int root = static_cast<int>(std::sqrt(static_cast<double>(value)));
        while (root > 0 && root * root > value) {
            root--;
        }

        return root;
    }

    static void switch_fill_circle(SDL_Surface *s, int cx, int cy, int r, Uint32 color) {
        if (r <= 0) {
            return;
        }

        for (int dy = -r; dy <= r; dy++) {
            const int dx = static_cast<int>(std::sqrt(static_cast<double>(r) * r - static_cast<double>(dy) * dy));
            SDL_Rect line = { cx - dx, cy + dy, dx * 2 + 1, 1 };
            SDL_FillRect(s, &line, color);
        }
    }

    static void switch_fill_diamond(SDL_Surface *s, int cx, int cy, int r, Uint32 color) {
        for (int dy = -r; dy <= r; dy++) {
            const int dx = r - std::abs(dy);
            SDL_Rect line = { cx - dx, cy + dy, dx * 2 + 1, 1 };
            SDL_FillRect(s, &line, color);
        }
    }

    /// 取应用名第一个字符（UTF-8 安全），画在磁贴中央
    static std::string switch_first_char_of(const std::string &name) {
        if (name.empty()) {
            return "?";
        }

        std::size_t len = 1;
        const unsigned char c0 = static_cast<unsigned char>(name[0]);

        if ((c0 & 0xE0) == 0xC0) {
            len = 2;
        } else if ((c0 & 0xF0) == 0xE0) {
            len = 3;
        } else if ((c0 & 0xF8) == 0xF0) {
            len = 4;
        }

        std::string one = name.substr(0, std::min(len, name.size()));

        if (one.size() == 1) {
            one[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(one[0])));
        }

        return one;
    }

    /// 图标缓存：按 UID 存（S60v3 之后图标是矢量，每次开菜单重新解析太慢）
    struct switch_icon_cache_entry {
        SDL_Surface *surface = nullptr;
        int size = 0;
        bool failed = false;   ///< 尝试过但拿不到（空 MIF / 全透明），不再重复解析
    };

    static std::map<std::uint32_t, switch_icon_cache_entry> &switch_icon_cache() {
        static std::map<std::uint32_t, switch_icon_cache_entry> cache;
        return cache;
    }

    /// RGBA 像素 → 独立 SDL_Surface（bitmap 的 stride 不一定等于 width*4）
    static SDL_Surface *switch_surface_from_rgba(const std::uint8_t *pixels, const int w,
        const int h, const int stride) {
        if (!pixels || w <= 0 || h <= 0) {
            return nullptr;
        }

        // 这里拷进来的是**标准 RGBA**（lunasvg / fbs convert_to_rgba8888 的输出），
        // 所以掩码必须是「R 在最低字节」。之前误用了 BGRA 掩码 + 直接 memcpy，
        // 结果红蓝互换 —— 实机表现就是 Adobe 的红色图标显示成蓝色。
        SDL_Surface *surf = SDL_CreateRGBSurface(0, w, h, 32,
            0x000000FF, 0x0000FF00, 0x00FF0000, 0xFF000000);

        if (!surf) {
            return nullptr;
        }

        const std::size_t row_bytes = static_cast<std::size_t>(w) * 4;
        for (int y = 0; y < h; y++) {
            std::memcpy(static_cast<std::uint8_t *>(surf->pixels) + y * surf->pitch,
                pixels + static_cast<std::size_t>(y) * stride, row_bytes);
        }

        SDL_SetSurfaceBlendMode(surf, SDL_BLENDMODE_BLEND);
        return surf;
    }

    static int switch_surface_coverage(SDL_Surface *s);

    /// 从 SVG 的 `<image xlink:href="data:image/...;base64,...">` 中提取并解码内嵌位图
    /// （Adobe Illustrator 导出的 SVG Tiny 常把位图内嵌在 `<switch>/<foreignObject>/<image>` 里，
    /// lunasvg 不支持 `<image>`，会渲染出全透明，实测 7Days.mif 就是这种情况）。
    static SDL_Surface *switch_decode_embedded_svg_image(const std::string &svg) {
        const std::size_t data_pos = svg.find("data:");
        if (data_pos == std::string::npos) {
            return nullptr;
        }

        const std::size_t attr_end = svg.find_first_of("\"'<", data_pos);
        const std::size_t b64_marker = svg.find("base64,", data_pos);
        if (b64_marker == std::string::npos
            || (attr_end != std::string::npos && b64_marker >= attr_end)) {
            return nullptr;
        }

        const std::size_t payload_start = b64_marker + 7;
        const std::size_t payload_end = svg.find_first_of("\"'<", payload_start);
        if (payload_end == std::string::npos || payload_end <= payload_start) {
            return nullptr;
        }

        static const signed char kB64Lut[256] = {
            -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
            -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
            -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,
            52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
            -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
            15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
            -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
            41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
            -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
            -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
            -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
            -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
            -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
            -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
            -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
            -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1
        };

        std::vector<std::uint8_t> raw;
        raw.reserve((payload_end - payload_start) * 3 / 4 + 4);

        std::uint32_t acc = 0;
        int bits = 0;

        for (std::size_t i = payload_start; i < payload_end; i++) {
            const unsigned char ch = static_cast<unsigned char>(svg[i]);
            if (ch == '=') {
                break;
            }
            const int val = kB64Lut[ch];
            if (val < 0) {
                continue;
            }
            acc = (acc << 6) | static_cast<std::uint32_t>(val);
            bits += 6;
            if (bits >= 8) {
                bits -= 8;
                raw.push_back(static_cast<std::uint8_t>((acc >> bits) & 0xFF));
            }
        }

        if (raw.empty()) {
            return nullptr;
        }

        int w = 0;
        int h = 0;
        int channels = 0;
        unsigned char *pixels = stbi_load_from_memory(raw.data(), static_cast<int>(raw.size()),
            &w, &h, &channels, 4);
        if (!pixels) {
            return nullptr;
        }

        SDL_Surface *surf = nullptr;
        if (w > 0 && h > 0) {
            surf = switch_surface_from_rgba(pixels, w, h, w * 4);
        }

        stbi_image_free(pixels);
        return surf;
    }

    /// 将 SVG 里的 `<switch>` 替换为 `<g>` 并剔除 `<foreignObject>`。
    /// lunasvg 不支持 `<switch>` 元素，遇到后会把整个子树全部跳过，导致
    /// `NCD_AIF.mif`（Download!）、`MobileDictionary.mif`、`jellychase_aif.mif`、
    /// `ActiveSearch_aif.mif` 等渲染成全透明。
    static std::string switch_unwrap_svg_switch(std::string svg) {
        std::size_t pos = 0;
        while ((pos = svg.find("<foreignObject", pos)) != std::string::npos) {
            const std::size_t gt = svg.find('>', pos);
            if (gt == std::string::npos) {
                break;
            }
            if (gt > pos && svg[gt - 1] == '/') {
                svg.erase(pos, gt - pos + 1);
            } else {
                const std::size_t close = svg.find("</foreignObject>", gt);
                if (close == std::string::npos) {
                    break;
                }
                svg.erase(pos, (close + 16) - pos);
            }
        }

        pos = 0;
        while ((pos = svg.find("<switch", pos)) != std::string::npos) {
            const char next = (pos + 7 < svg.size()) ? svg[pos + 7] : '\0';
            if (next != '>' && next != ' ' && next != '\t' && next != '\r' && next != '\n' && next != '/') {
                pos += 7;
                continue;
            }
            const std::size_t gt = svg.find('>', pos);
            if (gt == std::string::npos) {
                break;
            }
            if (svg[gt - 1] == '/') {
                svg.erase(pos, gt - pos + 1);
            } else {
                svg.replace(pos, gt - pos + 1, "<g>");
                pos += 3;
            }
        }

        pos = 0;
        while ((pos = svg.find("</switch>", pos)) != std::string::npos) {
            svg.replace(pos, 9, "</g>");
            pos += 4;
        }

        return svg;
    }

    /// SVG 文本 → 光栅 surface（lunasvg 支持直接从内存加载，Switch 上不落临时文件）
    static SDL_Surface *switch_render_svg_surface(const std::string &svg, const int icon_size) {
        if (svg.empty() || icon_size <= 0) {
            return nullptr;
        }

        auto render_lunasvg = [&](const std::string &data) -> SDL_Surface * {
            auto document = lunasvg::Document::loadFromData(data.data(), data.size());
            if (!document) {
                return nullptr;
            }
            auto bitmap = document->renderToBitmap(icon_size, icon_size);
            if (!bitmap.valid()) {
                return nullptr;
            }
            bitmap.convertToRGBA();
            SDL_Surface *surf = switch_surface_from_rgba(bitmap.data(), bitmap.width(),
                bitmap.height(), bitmap.stride());
            if (!surf) {
                return nullptr;
            }
            if (switch_surface_coverage(surf) >= 2) {
                return surf;
            }
            SDL_FreeSurface(surf);
            return nullptr;
        };

        if (SDL_Surface *surf = render_lunasvg(svg)) {
            return surf;
        }

        if (svg.find("<switch") != std::string::npos) {
            const std::string unwrapped = switch_unwrap_svg_switch(svg);
            if (SDL_Surface *surf = render_lunasvg(unwrapped)) {
                return surf;
            }
        }

        // lunasvg 失败或渲染结果全透明时，尝试提取内嵌的 base64 PNG/JPEG 位图
        return switch_decode_embedded_svg_image(svg);
    }

    /// 从指定 .mif 里挑第一张「不是全透明」的图标并光栅化（取不到返回 nullptr）
    /// 图标缺失时的兜底：按应用名首字生成一个色块图标。
    ///
    /// 有些老应用的图标文件确实存在（例如 7Days 的 `E:\resource\apps\7days.mif`），
    /// 但文件头是 `42 23 23 34`（"B##4"）那种非 MIF v3 的变体，我们的解析器
    /// 读不了。与其留一张空白卡，不如生成一个稳定的色块 + 首字，辨识度更好，
    /// 也省掉反复失败的解析开销。
    static SDL_Surface *switch_make_letter_icon(const std::string &name, const int size,
        const std::uint32_t uid) {
        if (size <= 0) {
            return nullptr;
        }

        SDL_Surface *surf = SDL_CreateRGBSurface(0, size, size, 32,
            0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);

        if (!surf) {
            return nullptr;
        }

        // 由 uid 派生一个稳定的色相，同一应用每次颜色一致
        const std::uint8_t r = static_cast<std::uint8_t>(64 + ((uid >> 16) & 0x7F));
        const std::uint8_t g = static_cast<std::uint8_t>(64 + ((uid >> 8) & 0x7F));
        const std::uint8_t b = static_cast<std::uint8_t>(64 + (uid & 0x7F));

        SDL_FillRect(surf, nullptr, SDL_MapRGBA(surf->format, r, g, b, 255));

        // 首字（UTF-8 首字符）
        if (!name.empty()) {
            std::string first = name.substr(0, 1);

            if (static_cast<unsigned char>(name[0]) >= 0xE0) {
                first = name.substr(0, 3);
            } else if (static_cast<unsigned char>(name[0]) >= 0xC0) {
                first = name.substr(0, 2);
            }

            static TTF_Font *letter_font = nullptr;
            static bool letter_font_tried = false;

            if (!letter_font_tried) {
                letter_font_tried = true;

                switch_ui_fonts fonts;
                if (fonts.load(720)) {
                    // 借用标题字体的路径；这里只取一次，字体对象常驻
                    letter_font = fonts.title;
                    fonts.title = nullptr;
                    fonts.close_main();
                }
            }

            if (letter_font) {
                const int font_size = size * 2 / 3;
                TTF_SetFontSize(letter_font, font_size);

                SDL_Surface *text = TTF_RenderUTF8_Blended(letter_font, first.c_str(),
                    SDL_Color{ 248, 248, 252, 255 });

                if (text) {
                    SDL_SetSurfaceBlendMode(text, SDL_BLENDMODE_BLEND);

                    SDL_Rect dst = { (size - text->w) / 2, (size - text->h) / 2, text->w, text->h };
                    SDL_BlitSurface(text, nullptr, surf, &dst);
                    SDL_FreeSurface(text);
                }
            }
        }

        return surf;
    }

    static SDL_Surface *switch_load_mif_icon_at(io_system *io, const std::u16string &path,
        const int icon_size) {
        if (!io || path.empty()) {
            return nullptr;
        }

        symfile file_route = io->open_file(path, READ_MODE | BIN_MODE);
        if (!file_route) {
            // 这一句原来是**静默返回**的：7Days / Dictionary / Download! 打出
            // `[icon] missing (ext='.mif')` 之后一条 MIF 日志都没有，就是因为
            // 文件根本没打开成功（路径不对），而不是解析失败。
            LOG_WARN(FRONTEND_CMDLINE, "  [mif] open failed: {}",
                common::ucs2_to_utf8(path));

            return nullptr;
        }

        ro_file_stream file_route_stream(file_route.get());
        loader::mif_file file_mif_parser(reinterpret_cast<common::ro_stream *>(&file_route_stream));

        if (!file_mif_parser.do_parse()) {
            LOG_INFO(FRONTEND_CMDLINE, "  [mif] parse failed: {}", common::ucs2_to_utf8(path));
            return nullptr;
        }

        // 关键：**entry 0 不一定是图标**。
        // 实机数据里 Download! 的 downloadmgruilib.mif 就是 idx0 = (offset 0, len 0)
        // 的空占位，真图标在 idx2；还有的 MIF 是 [空, 掩码, 图标, 掩码] 这种排布。
        // 所以这里逐个条目试，取第一张「不是全透明」的图。
        std::vector<std::uint8_t> data;
        std::string diag_detail;

        for (std::size_t idx = 0; idx < 256; idx++) {
            int dest_size = 0;

            if (!file_mif_parser.read_mif_entry(idx, nullptr, dest_size)) {
                break;   // 越界：条目已经遍历完
            }

            if (dest_size <= 0) {
                continue;   // 空条目
            }

            data.resize(dest_size);
            file_mif_parser.read_mif_entry(idx, data.data(), dest_size);

            common::ro_buf_stream inside_stream(data.data(), data.size());
            loader::mif_icon_header header;

            if (inside_stream.read(&header, sizeof(loader::mif_icon_header))
                != sizeof(loader::mif_icon_header)) {
                continue;
            }

            // BMP 条目要调色板，这里没有，交给别的路径
            if (header.type == loader::mif_icon_type_bmp) {
                // 取证：BMP 条目的真实布局。
                //
                // 项目里（含 Qt 前端）**没有任何** BMP 图标的解码实现，全靠
                // SVG/NVG 那一条。要写解码器，必须先看清条目里的头字段，
                // 否则只能靠猜偏移量——猜错会解出花屏。
                // 这里把关键字段和前 32 字节打进日志，一次实测就能反推出布局。
                {
                    std::string hex;

                    const std::size_t head_len = sizeof(loader::mif_icon_header);
                    const std::size_t dump_len = std::min<std::size_t>(32,
                        (data.size() > head_len) ? (data.size() - head_len) : 0);

                    for (std::size_t b = 0; b < dump_len; b++) {
                        char cell[4];
                        std::snprintf(cell, sizeof(cell), "%02X ",
                            data[head_len + b]);
                        hex += cell;
                    }

                    LOG_WARN(FRONTEND_CMDLINE,
                        "[mif-bmp] {} idx={} depth={} mask_depth={} data_off={} data_len={} entry_len={} head={}",
                        common::ucs2_to_utf8(path), idx, header.depth, header.mask_depth,
                        header.data_offset, header.data_length,
                        static_cast<int>(data.size()), hex);
                }

                continue;
            }

            common::wo_growable_buf_stream out;
            int conv_err = -1;

            if (header.type == loader::mif_icon_type_svg) {
                std::vector<loader::svgb_convert_error_description> errors;

                if (!loader::convert_svgb_to_svg(inside_stream, out, errors)) {
                    if (!errors.empty()) {
                        conv_err = static_cast<int>(errors[0].reason_);
                        if (errors[0].reason_ == loader::svgb_convert_error_invalid_file) {
                            out.write(reinterpret_cast<const char *>(data.data())
                                    + sizeof(loader::mif_icon_header),
                                data.size() - sizeof(loader::mif_icon_header));
                        }
                    }
                }
            } else {
                inside_stream = common::ro_buf_stream(data.data() + sizeof(loader::mif_icon_header),
                    data.size() - sizeof(loader::mif_icon_header));

                std::vector<loader::nvg_convert_error_description> errors_nvg;
                if (!loader::convert_nvg_to_svg(inside_stream, out, errors_nvg) && !errors_nvg.empty()) {
                    conv_err = static_cast<int>(errors_nvg[0].reason_);
                }
            }

            SDL_Surface *surface = switch_render_svg_surface(out.content(), icon_size);
            if (!surface) {
                continue;
            }

            if (switch_surface_coverage(surface) < 2) {
                if (diag_detail.size() < 240) {
                    char buf[96];
                    std::snprintf(buf, sizeof(buf), " [#%zu t=%d blank out=%zu]",
                        idx, static_cast<int>(header.type), out.content().size());
                    diag_detail += buf;
                }
                SDL_FreeSurface(surface);
                continue;
            }

            return surface;
        }

        LOG_WARN(FRONTEND_CMDLINE, "  [mif] no usable entry: {}{}",
            common::ucs2_to_utf8(path), diag_detail);
        return nullptr;
    }

    /// 从指定 .mbm 里挑一块最大的帧并转成 surface（取不到返回 nullptr）
    static SDL_Surface *switch_load_mbm_icon_at(io_system *io, fbs_server *fbss,
        const std::u16string &path) {
        if (!io || !fbss || path.empty()) {
            return nullptr;
        }

        symfile file_route = io->open_file(path, READ_MODE | BIN_MODE);
        if (!file_route) {
            return nullptr;
        }

        ro_file_stream file_route_stream(file_route.get());
        loader::mbm_file file_mbm_parser(reinterpret_cast<common::ro_stream *>(&file_route_stream));

        if (!file_mbm_parser.do_read_headers() || file_mbm_parser.sbm_headers.empty()) {
            return nullptr;
        }

        // MBM 里是 [图标, 掩码] 成对存放的，而且多数还有 44×44 / 64×64 等多种尺寸。
        // 取面积最大的一帧最稳：掩码通常和图标同尺寸，取到掩码会画成一块纯色方块。
        std::size_t best = file_mbm_parser.sbm_headers.size();
        int best_area = 0;

        for (std::size_t i = 0; i < file_mbm_parser.sbm_headers.size(); i++) {
            const int w = file_mbm_parser.sbm_headers[i].size_pixels.x;
            const int h = file_mbm_parser.sbm_headers[i].size_pixels.y;

            if ((w < 8) || (h < 8) || (w > 512) || (h > 512)) {
                continue;
            }

            if (w * h > best_area) {
                best_area = w * h;
                best = i;
            }
        }

        if (best >= file_mbm_parser.sbm_headers.size()) {
            return nullptr;
        }

        const int w = file_mbm_parser.sbm_headers[best].size_pixels.x;
        const int h = file_mbm_parser.sbm_headers[best].size_pixels.y;

        std::vector<std::uint8_t> rgba(static_cast<std::size_t>(w) * h * 4);
        common::wo_buf_stream wstream(rgba.data(), rgba.size());

        if (!epoc::convert_to_rgba8888(fbss, file_mbm_parser, best, wstream)) {
            return nullptr;
        }

        return switch_surface_from_rgba(rgba.data(), w, h, w * 4);
    }

    /**
     * @brief 图标的「不透明覆盖率」（百分数）。
     *
     * 有些 MIF 能解析出一张合法但全是透明的图（SIS 里常见的空壳图标、只有掩码的
     * 条目、SVG 里全是 lunasvg 不支持的图元），画到卡片上就是一块纯色。
     * 用它判定「等于没图标」，好继续往下试别的文件 / 退回首字占位。
     */
    static int switch_surface_coverage(SDL_Surface *s) {
        if (!s || !s->pixels) {
            return 0;
        }

        if (SDL_MUSTLOCK(s) && SDL_LockSurface(s) != 0) {
            return 0;
        }

        const int step_x = std::max(1, s->w / 32);
        const int step_y = std::max(1, s->h / 32);

        int covered = 0;
        int total = 0;

        for (int y = 0; y < s->h; y += step_y) {
            for (int x = 0; x < s->w; x += step_x) {
                Uint8 *base = static_cast<Uint8 *>(s->pixels) + y * s->pitch
                    + x * s->format->BytesPerPixel;
                Uint32 pixel = 0;

                switch (s->format->BytesPerPixel) {
                case 1:
                    pixel = *base;
                    break;
                case 2:
                    pixel = *reinterpret_cast<Uint16 *>(base);
                    break;
                case 3:
#if SDL_BYTEORDER == SDL_BIG_ENDIAN
                    pixel = (static_cast<Uint32>(base[0]) << 16)
                        | (static_cast<Uint32>(base[1]) << 8) | base[2];
#else
                    pixel = base[0] | (static_cast<Uint32>(base[1]) << 8)
                        | (static_cast<Uint32>(base[2]) << 16);
#endif
                    break;
                default:
                    pixel = *reinterpret_cast<Uint32 *>(base);
                    break;
                }

                Uint8 pr = 0, pg = 0, pb = 0, pa = 0;
                SDL_GetRGBA(pixel, s->format, &pr, &pg, &pb, &pa);
                total++;

                if (pa > 16) {
                    covered++;
                }
            }
        }

        if (SDL_MUSTLOCK(s)) {
            SDL_UnlockSurface(s);
        }

        return total ? (covered * 100 / total) : 0;
    }

    /**
     * @brief Switch 主界面用的应用图标（SDL_Surface 版，桌面端 load_app_icon 是 Texture）。
     *
     * S60v3 之后的应用图标基本都在 .mif（SVG / NVG 矢量）里，桌面端只查 applist
     * 位图的那条路径拿不到，所以这里按下面的顺序找：
     *   1. 注册表登记的图标文件（.mif / .mbm）
     *   2. 同目录的替代文件名：
     *      SIS 里很常见「resource/apps/xxx.mif 只有 48 字节的头，真图标在 xxx.mbm」，
     *      也有反过来的（登记成 .mbm，图标其实在 xxx_icon.mif）
     *   3. applist 位图（老应用 / 系统应用的兜底）
     * 结果按 UID 缓存，避免每次开菜单都重新解析一遍。
     */
    static SDL_Surface *switch_load_app_icon_surface(emulator_state &state, applist_server *svr,
        fbs_server *fbss, apa_app_registry &reg, const int icon_size) {
        const std::uint32_t uid = reg.mandatory_info.uid;

        auto &cache = switch_icon_cache();
        const auto cached = cache.find(uid);
        if ((cached != cache.end()) && cached->second.surface && (cached->second.size == icon_size)) {
            return cached->second.surface;
        }

        // **失败也要缓存。**
        //
        // 有些应用的 MIF 里一个可用条目都没有（日志里 ActiveSearch_aif.mif 每帧刷
        // 一次 "no usable entry"）。每次重绘都重开文件、重解析一遍，主界面和
        // N-Gage 列表都会白白卡一下。
        if ((cached != cache.end()) && !cached->second.surface
            && cached->second.failed && (cached->second.size == icon_size)) {
            return nullptr;
        }

        SDL_Surface *result = nullptr;
        io_system *io = state.symsys ? state.symsys->get_io_system() : nullptr;

        const std::u16string icon_path = reg.icon_file_path;
        const std::u16string path_ext = common::lowercase_ucs2_string(path_extension(icon_path));

        // 取到的图标如果整张透明（空壳 MIF / 只有掩码的条目），当作没取到继续往下试
        auto accept = [&](SDL_Surface *surface, const char *kind, const std::u16string &used) {
            if (!surface) {
                return static_cast<SDL_Surface *>(nullptr);
            }

            const int coverage = switch_surface_coverage(surface);
            if (coverage < 2) {
                LOG_INFO(FRONTEND_CMDLINE, "  [icon] blank {} ({}%): {}", kind, coverage,
                    common::ucs2_to_utf8(used));
                SDL_FreeSurface(surface);
                return static_cast<SDL_Surface *>(nullptr);
            }

            return surface;
        };

        // 1) 注册表登记的那个文件
        if (path_ext == u".mif") {
            result = accept(switch_load_mif_icon_at(io, icon_path, icon_size), "mif", icon_path);
        } else if (path_ext == u".mbm") {
            result = accept(switch_load_mbm_icon_at(io, fbss, icon_path), "mbm", icon_path);
        }

        // 2) 同目录的替代文件（空 MIF + 真图标在 .mbm 之类的常见组合）
        if (!result && !icon_path.empty()) {
            if (path_ext != u".mbm") {
                const std::u16string sibling_mbm = replace_extension(icon_path, u".mbm");
                result = accept(switch_load_mbm_icon_at(io, fbss, sibling_mbm), "mbm", sibling_mbm);
            }

            if (!result) {
                const std::u16string sibling_mif = replace_extension(icon_path, u"_icon.mif");
                result = accept(switch_load_mif_icon_at(io, sibling_mif, icon_size), "mif", sibling_mif);
            }

            // 2b) S60 上 .aif 很常见（application icon file），而我们的 MIF 解析器
            //     只认 MIF 头。实测 7Days / Dictionary 的 icon_file_path 就是 .aif，
            //     于是「第 1 步跳过 → 第 2 步拼成 X_icon.mif（不存在）→ 全空」。
            //     这里补两种最常见的真实文件名：`X_aif.mif` 和把 .aif 直接当 MIF 试。
            if (!result && (path_ext == u".aif")) {
                const std::u16string sibling_aif_mif = replace_extension(icon_path, u"_aif.mif");
                result = accept(switch_load_mif_icon_at(io, sibling_aif_mif, icon_size),
                    "mif", sibling_aif_mif);

                if (!result) {
                    // 部分机型的 .aif 本身就是 MIF 容器（magic 相同）
                    result = accept(switch_load_mif_icon_at(io, icon_path, icon_size),
                        "mif", icon_path);
                }

                if (!result) {
                    const std::u16string sibling_aif_mbm = replace_extension(icon_path, u".mbm");
                    result = accept(switch_load_mbm_icon_at(io, fbss, sibling_aif_mbm),
                        "mbm", sibling_aif_mbm);
                }
            }
        }

        // 3) applist 位图（系统应用/老格式的兜底）
        if (!result && fbss && svr) {
            std::optional<apa_app_masked_icon_bitmap> icon_pair = svr->get_icon(reg, 0);

            if (icon_pair.has_value() && icon_pair->first) {
                epoc::bitwise_bitmap *bmp = icon_pair->first;
                const int w = bmp->header_.size_pixels.x;
                const int h = bmp->header_.size_pixels.y;

                // 1×1 / 2×2 这种占位位图画出来就是一片空白，直接当没有
                if ((w >= 8) && (h >= 8) && (w <= 512) && (h <= 512)) {
                    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(w) * h * 4);
                    common::wo_buf_stream wstream(rgba.data(), rgba.size());

                    if (epoc::convert_to_rgba8888(fbss, bmp, wstream)) {
                        result = accept(switch_surface_from_rgba(rgba.data(), w, h, w * 4),
                            "applist", std::u16string());
                    }
                }
            }
        }

        if (!result) {
            switch_icon_cache_entry &miss = cache[uid];
            miss.surface = nullptr;
            miss.size = icon_size;
            miss.failed = true;

            return nullptr;
        }

        switch_icon_cache_entry &entry = cache[uid];
        if (entry.surface && (entry.surface != result)) {
            SDL_FreeSurface(entry.surface);
        }

        entry.surface = result;
        entry.size = icon_size;
        entry.failed = false;

        return result;
    }

    // ---------------------------------------------------------------------
    // 基础图元
    //
    // canvas 统一由 SDL_CreateRGBSurface(0, w, h, 32, 0xFF, 0xFF00, 0xFF0000, 0xFF000000)
    // 创建（R 在最低字节）。半透明合成按 surface 自带的掩码打包，换布局也不用改这里。
    // ---------------------------------------------------------------------

    /// 在 [x, x+span_w) × y 这一段上叠加一层半透明颜色（按 surface 的掩码打包）
    static void switch_blend_span(SDL_Surface *s, int x, int y, int span_w,
        const Uint8 r, const Uint8 g, const Uint8 b, const Uint8 a) {
        if (!s || span_w <= 0 || a == 0 || y < 0 || y >= s->h) {
            return;
        }

        if (x < 0) {
            span_w += x;
            x = 0;
        }
        if (x + span_w > s->w) {
            span_w = s->w - x;
        }
        if (span_w <= 0) {
            return;
        }

        const SDL_PixelFormat *fmt = s->format;

        if ((a >= 255) || (fmt->BitsPerPixel != 32)) {
            SDL_Rect line = { x, y, span_w, 1 };
            SDL_FillRect(s, &line, SDL_MapRGBA(s->format, r, g, b, 255));
            return;
        }

        Uint32 *px = reinterpret_cast<Uint32 *>(static_cast<Uint8 *>(s->pixels) + y * s->pitch) + x;
        const int ia = 255 - a;

        for (int i = 0; i < span_w; i++) {
            const Uint32 old = px[i];
            const int old_r = static_cast<int>((old & fmt->Rmask) >> fmt->Rshift);
            const int old_g = static_cast<int>((old & fmt->Gmask) >> fmt->Gshift);
            const int old_b = static_cast<int>((old & fmt->Bmask) >> fmt->Bshift);

            const int nr = (old_r * ia + r * a) / 255;
            const int ng = (old_g * ia + g * a) / 255;
            const int nb = (old_b * ia + b * a) / 255;

            px[i] = (old & fmt->Amask)
                | (static_cast<Uint32>(nr) << fmt->Rshift)
                | (static_cast<Uint32>(ng) << fmt->Gshift)
                | (static_cast<Uint32>(nb) << fmt->Bshift);
        }
    }

    /// 圆角矩形第 row 行左右各要缩进多少像素
    static int switch_rrect_inset(const int row, const int height, const int radius) {
        if (radius <= 0) {
            return 0;
        }

        int dy = 0;
        if (row < radius) {
            dy = radius - row - 1;
        } else if (row >= height - radius) {
            dy = row - (height - radius);
        } else {
            return 0;
        }

        dy = std::min(dy, radius);
        const int dx = switch_isqrt(radius * radius - dy * dy);

        return radius - dx;
    }

    /// 不透明圆角矩形
    static void switch_fill_round_rect(SDL_Surface *s, int x, int y, int w, int h,
        int radius, Uint32 color) {
        if (!s || w <= 0 || h <= 0) {
            return;
        }

        radius = std::max(0, std::min(radius, std::min(w, h) / 2));

        for (int row = 0; row < h; row++) {
            const int inset = switch_rrect_inset(row, h, radius);
            SDL_Rect line = { x + inset, y + row, w - inset * 2, 1 };
            SDL_FillRect(s, &line, color);
        }
    }

    /// 半透明圆角矩形（压在封面上做未选中压暗 / 光晕）
    static void switch_fill_round_rect_blend(SDL_Surface *s, int x, int y, int w, int h,
        int radius, const Uint8 r, const Uint8 g, const Uint8 b, const Uint8 a) {
        if (!s || w <= 0 || h <= 0) {
            return;
        }

        radius = std::max(0, std::min(radius, std::min(w, h) / 2));

        for (int row = 0; row < h; row++) {
            const int inset = switch_rrect_inset(row, h, radius);
            switch_blend_span(s, x + inset, y + row, w - inset * 2, r, g, b, a);
        }
    }

    /// 圆角矩形描边（thickness 像素）
    static void switch_draw_round_rect_outline(SDL_Surface *s, int x, int y, int w, int h,
        int radius, int thickness, const Uint8 r, const Uint8 g, const Uint8 b, const Uint8 a) {
        if (!s || w <= 0 || h <= 0 || thickness <= 0) {
            return;
        }

        radius = std::max(0, std::min(radius, std::min(w, h) / 2));
        thickness = std::max(1, std::min(thickness, std::min(w, h) / 2));

        const int inner_h = h - thickness * 2;
        const int inner_radius = std::max(0, radius - thickness);

        for (int row = 0; row < h; row++) {
            const int outer = switch_rrect_inset(row, h, radius);
            const int inner_row = row - thickness;

            if (inner_row < 0 || inner_row >= inner_h) {
                // 上下两条边：整行都在环上
                switch_blend_span(s, x + outer, y + row, w - outer * 2, r, g, b, a);
                continue;
            }

            const int inner = thickness + switch_rrect_inset(inner_row, inner_h, inner_radius);
            const int ring = inner - outer;
            if (ring <= 0) {
                continue;
            }

            switch_blend_span(s, x + outer, y + row, ring, r, g, b, a);
            switch_blend_span(s, x + w - inner, y + row, ring, r, g, b, a);
        }
    }

    /// 圆环（齿轮 / 图标用）
    static void switch_draw_circle_ring(SDL_Surface *s, const int cx, const int cy, const int radius,
        const int thickness, const Uint32 color) {
        if (radius <= 0) {
            return;
        }

        const int inner_radius = std::max(0, radius - std::max(1, thickness));

        for (int dy = -radius; dy <= radius; dy++) {
            const int outer_dx = switch_isqrt(radius * radius - dy * dy);

            int inner_dx = 0;
            if (inner_radius > 0 && std::abs(dy) <= inner_radius) {
                inner_dx = switch_isqrt(inner_radius * inner_radius - dy * dy);
            }

            if (inner_dx <= 0) {
                SDL_Rect line = { cx - outer_dx, cy + dy, outer_dx * 2 + 1, 1 };
                SDL_FillRect(s, &line, color);
                continue;
            }

            SDL_Rect left = { cx - outer_dx, cy + dy, outer_dx - inner_dx, 1 };
            SDL_Rect right = { cx + inner_dx + 1, cy + dy, outer_dx - inner_dx, 1 };
            SDL_FillRect(s, &left, color);
            SDL_FillRect(s, &right, color);
        }
    }

    /// 任意斜率粗线（背景暗纹 / 箭头）
    static void switch_draw_thick_line(SDL_Surface *s, int x0, int y0, int x1, int y1,
        const int thickness, const Uint32 color) {
        const int t = std::max(1, thickness);
        const int dx = std::abs(x1 - x0);
        const int dy = -std::abs(y1 - y0);
        const int sx = (x0 < x1) ? 1 : -1;
        const int sy = (y0 < y1) ? 1 : -1;

        int err = dx + dy;
        int guard = 0;

        while (guard++ < 4096) {
            SDL_Rect stamp = { x0 - t / 2, y0 - t / 2, t, t };
            SDL_FillRect(s, &stamp, color);

            if (x0 == x1 && y0 == y1) {
                break;
            }

            const int e2 = err * 2;
            if (e2 >= dy) {
                err += dy;
                x0 += sx;
            }
            if (e2 <= dx) {
                err += dx;
                y0 += sy;
            }
        }
    }

    /// 双线性放大贴图。
    ///
    /// SDL_BlitScaled 走 SDL_SoftStretch，是最近邻：塞班图标只有 44~48 像素，
    /// 放到 130 像素的卡片上会变成一块块马赛克。这里自己做双线性 + 逐像素
    /// alpha 合成，只在脏帧重绘时跑，几万像素的代价可以接受。
    static void switch_blit_scaled_smooth(SDL_Surface *canvas, SDL_Surface *src,
        const SDL_Rect &dst) {
        if (!canvas || !src || !src->pixels || dst.w <= 0 || dst.h <= 0) {
            return;
        }

        // 1:1 且都是 32 位：走 SDL 自己的 blit（带 alpha）。
        // 主界面图标本来就是按显示尺寸光栅化的，再走「每像素 4 次采样 + 浮点加权」
        // 的双线性纯属白烧 CPU —— 菜单重绘慢主要就慢在这里。
        if ((dst.w == src->w) && (dst.h == src->h) && (src->format->BytesPerPixel == 4)
            && (canvas->format->BitsPerPixel == 32)) {
            SDL_Rect target = dst;
            SDL_SetSurfaceBlendMode(src, SDL_BLENDMODE_BLEND);
            SDL_BlitSurface(src, nullptr, canvas, &target);
            return;
        }

        if (SDL_MUSTLOCK(src) && SDL_LockSurface(src) != 0) {
            return;
        }

        const int sw = src->w;
        const int sh = src->h;
        const int sbpp = src->format->BytesPerPixel;

        auto sample = [&](int sx, int sy, Uint8 &r, Uint8 &g, Uint8 &b, Uint8 &a) {
            sx = std::max(0, std::min(sw - 1, sx));
            sy = std::max(0, std::min(sh - 1, sy));

            Uint8 *base = static_cast<Uint8 *>(src->pixels) + sy * src->pitch + sx * sbpp;
            Uint32 pixel = 0;

            switch (sbpp) {
            case 1:
                pixel = *base;
                break;
            case 2:
                pixel = *reinterpret_cast<Uint16 *>(base);
                break;
            case 3:
#if SDL_BYTEORDER == SDL_BIG_ENDIAN
                pixel = (static_cast<Uint32>(base[0]) << 16)
                    | (static_cast<Uint32>(base[1]) << 8) | base[2];
#else
                pixel = base[0] | (static_cast<Uint32>(base[1]) << 8)
                    | (static_cast<Uint32>(base[2]) << 16);
#endif
                break;
            default:
                pixel = *reinterpret_cast<Uint32 *>(base);
                break;
            }

            SDL_GetRGBA(pixel, src->format, &r, &g, &b, &a);
        };

        auto sample_bilinear = [&](int x, int y, Uint8 &r, Uint8 &g, Uint8 &b, Uint8 &a) {
            const float fx = ((x + 0.5f) * sw / dst.w) - 0.5f;
            const float fy = ((y + 0.5f) * sh / dst.h) - 0.5f;

            const int x0 = static_cast<int>(std::floor(fx));
            const int y0 = static_cast<int>(std::floor(fy));
            const float tx = fx - x0;
            const float ty = fy - y0;

            Uint8 r00, g00, b00, a00;
            Uint8 r10, g10, b10, a10;
            Uint8 r01, g01, b01, a01;
            Uint8 r11, g11, b11, a11;

            sample(x0, y0, r00, g00, b00, a00);
            sample(x0 + 1, y0, r10, g10, b10, a10);
            sample(x0, y0 + 1, r01, g01, b01, a01);
            sample(x0 + 1, y0 + 1, r11, g11, b11, a11);

            const float w00 = (1.0f - tx) * (1.0f - ty);
            const float w10 = tx * (1.0f - ty);
            const float w01 = (1.0f - tx) * ty;
            const float w11 = tx * ty;

            r = static_cast<Uint8>(r00 * w00 + r10 * w10 + r01 * w01 + r11 * w11);
            g = static_cast<Uint8>(g00 * w00 + g10 * w10 + g01 * w01 + g11 * w11);
            b = static_cast<Uint8>(b00 * w00 + b10 * w10 + b01 * w01 + b11 * w11);
            a = static_cast<Uint8>(a00 * w00 + a10 * w10 + a01 * w01 + a11 * w11);
        };

        for (int y = 0; y < dst.h; y++) {
            for (int x = 0; x < dst.w; x++) {
                Uint8 r = 0, g = 0, b = 0, a = 0;
                sample_bilinear(x, y, r, g, b, a);

                if (a == 0) {
                    continue;
                }

                switch_blend_span(canvas, dst.x + x, dst.y + y, 1, r, g, b, a);
            }
        }

        if (SDL_MUSTLOCK(src)) {
            SDL_UnlockSurface(src);
        }
    }

    /// 图标平均色（0xRRGGBB）；取不到时返回 fallback
    static Uint32 switch_surface_average_color_impl(SDL_Surface *s, const Uint32 fallback) {
        if (!s || !s->pixels) {
            return fallback;
        }

        if (SDL_MUSTLOCK(s) && SDL_LockSurface(s) != 0) {
            return fallback;
        }

        Uint64 tr = 0;
        Uint64 tg = 0;
        Uint64 tb = 0;
        Uint64 count = 0;

        const int step_x = std::max(1, s->w / 16);
        const int step_y = std::max(1, s->h / 16);

        for (int y = 0; y < s->h; y += step_y) {
            for (int x = 0; x < s->w; x += step_x) {
                Uint8 *base = static_cast<Uint8 *>(s->pixels) + y * s->pitch + x * s->format->BytesPerPixel;
                Uint32 pixel = 0;

                switch (s->format->BytesPerPixel) {
                case 1:
                    pixel = *base;
                    break;
                case 2:
                    pixel = *reinterpret_cast<Uint16 *>(base);
                    break;
                case 3:
#if SDL_BYTEORDER == SDL_BIG_ENDIAN
                    pixel = (static_cast<Uint32>(base[0]) << 16)
                        | (static_cast<Uint32>(base[1]) << 8) | base[2];
#else
                    pixel = base[0] | (static_cast<Uint32>(base[1]) << 8)
                        | (static_cast<Uint32>(base[2]) << 16);
#endif
                    break;
                default:
                    pixel = *reinterpret_cast<Uint32 *>(base);
                    break;
                }

                Uint8 pr = 0;
                Uint8 pg = 0;
                Uint8 pb = 0;
                Uint8 pa = 255;
                SDL_GetRGBA(pixel, s->format, &pr, &pg, &pb, &pa);

                if (pa < 40) {
                    continue;
                }

                tr += pr;
                tg += pg;
                tb += pb;
                count++;
            }
        }

        if (SDL_MUSTLOCK(s)) {
            SDL_UnlockSurface(s);
        }

        if (count == 0) {
            return fallback;
        }

        return (static_cast<Uint32>(tr / count) << 16) | (static_cast<Uint32>(tg / count) << 8)
            | static_cast<Uint32>(tb / count);
    }

    /// 平均色带缓存：主界面每次重绘都要用，每张卡重扫一遍图标会把菜单拖到 10~20fps。
    /// 图标 surface 由 switch_icon_cache() 常驻，指针可以安全当 key。
    static Uint32 switch_surface_average_color(SDL_Surface *s, const Uint32 fallback) {
        if (!s) {
            return fallback;
        }

        static std::map<SDL_Surface *, Uint32> cache;
        const auto ite = cache.find(s);
        if (ite != cache.end()) {
            return ite->second;
        }

        const Uint32 value = switch_surface_average_color_impl(s, fallback);
        cache.emplace(s, value);

        return value;
    }

    /// 主界面布局：渲染和按键处理共用一套数字，滚动步数不会对不上
    struct switch_home_layout {
        int margin = 0;
        int card = 0;
        int gap = 0;
        int step = 0;
        int row_top = 0;
        int visible = 1;
        int meta_y = 0;
        int pill_x = 0;
        int pill_y = 0;
        int pill_w = 0;
        int pill_h = 0;
    };

    static switch_home_layout switch_home_layout_for(const int w, const int h) {
        switch_home_layout lay;

        lay.margin = std::max(28, w / 40);
        lay.card = std::max(96, h * 29 / 100);
        lay.gap = std::max(12, lay.card / 12);
        lay.step = lay.card + lay.gap;
        lay.row_top = h * 24 / 100;
        lay.visible = std::max(1, (w - 2 * lay.margin + lay.gap) / lay.step);
        lay.meta_y = lay.row_top + lay.card + std::max(10, h / 60);

        lay.pill_h = std::max(52, h / 9);
        // 胶囊整体上提：原来贴着底边（h/18 ≈ 40px），现在留出 h/7 的空间，
        // 底下那行键位提示也能和它拉开距离。
        lay.pill_y = h - lay.pill_h - std::max(60, h / 7);
        lay.pill_w = std::min(w * 46 / 100, w - 2 * lay.margin - 260);
        lay.pill_w = std::max(lay.pill_w, lay.pill_h * 4);
        lay.pill_x = (w - lay.pill_w) / 2;

        return lay;
    }

    /// 「42 分钟」/「3 小时 12 分」
    static std::string switch_format_play_time(const std::uint64_t seconds) {
        const std::uint64_t minutes = seconds / 60;

        if (minutes == 0) {
            return "不到 1 分钟";
        }

        if (minutes < 60) {
            return fmt::format("{} 分钟", minutes);
        }

        const std::uint64_t hours = minutes / 60;
        const std::uint64_t rest = minutes % 60;

        if (rest == 0) {
            return fmt::format("{} 小时", hours);
        }

        return fmt::format("{} 小时 {} 分", hours, rest);
    }

    /// 「26-07-16 10时38分」
    static std::string switch_format_last_played(const std::int64_t epoch) {
        if (epoch <= 0) {
            return std::string();
        }

        const std::time_t when = static_cast<std::time_t>(epoch);
        const std::tm lt = *std::localtime(&when);

        char buffer[64] = {};
        if (std::strftime(buffer, sizeof(buffer), "%y-%m-%d %H时%M分", &lt) == 0) {
            return std::string();
        }

        return std::string(buffer);
    }

    /// 按像素宽度截断（带 CJK 回退的度量），超长补 "..."
    static std::string switch_elide_text(TTF_Font *font, TTF_Font *cjk,
        const std::string &text, const int max_px) {
        if (!font || text.empty() || max_px <= 0) {
            return text;
        }

        if (measure_cjk_text(font, cjk, text) <= max_px) {
            return text;
        }

        std::string elided = text;
        while (!elided.empty()) {
            utf8_erase_last_char(elided);
            if (measure_cjk_text(font, cjk, elided + "...") <= max_px) {
                return elided + "...";
            }
        }

        return std::string("...");
    }

    /// 底部工具栏的 6 个图标（纯几何拼出来的装饰）
    /// s = 图标半径，整块图形控制在 2s × 2s 以内
    static void switch_draw_toolbar_icon(SDL_Surface *canvas, const switch_ui_fonts &fonts,
        const int index, const int cx, const int cy, const int s, const Uint32 color) {
        const int big = s * 2;
        const SDL_Color icon_color = { 205, 205, 212, 255 };

        switch (index) {
        case 0: {
            // 四宫格
            const int q = big * 3 / 8;
            const int gap = big / 4;

            for (int row = 0; row < 2; row++) {
                for (int col = 0; col < 2; col++) {
                    const int x = cx - big / 2 + col * (q + gap);
                    const int y = cy - big / 2 + row * (q + gap);
                    switch_fill_round_rect(canvas, x, y, q, q, std::max(2, q / 3), color);
                }
            }
            break;
        }

        case 1: {
            // 文件夹
            switch_fill_round_rect(canvas, cx - big / 2, cy - big / 2, big * 2 / 3, big / 6,
                std::max(2, big / 12), color);
            switch_fill_round_rect(canvas, cx - big / 2, cy - big / 2 + big / 6, big,
                big * 7 / 10, std::max(2, big / 12), color);
            break;
        }

        case 2: {
            // 卡带 / 库：三条圆角横条
            for (int k = 0; k < 3; k++) {
                const int bar_w = big - k * (big / 8);
                switch_fill_round_rect(canvas, cx - bar_w / 2, cy - big / 2 + k * (big / 3),
                    bar_w, big / 5, std::max(2, big / 10), color);
            }
            break;
        }

        case 3: {
            // 齿轮：圆环 + 8 颗齿
            const int radius = big * 2 / 5;
            const int tooth = std::max(2, big / 6);

            switch_draw_circle_ring(canvas, cx, cy, radius, std::max(2, big / 5), color);

            for (int a = 0; a < 8; a++) {
                const double angle = a * 3.14159265358979 / 4.0;
                const int ox = static_cast<int>(std::cos(angle) * (radius + tooth / 2));
                const int oy = static_cast<int>(std::sin(angle) * (radius + tooth / 2));
                SDL_Rect tick = { cx + ox - tooth / 2, cy + oy - tooth / 2, tooth, tooth };
                SDL_FillRect(canvas, &tick, color);
            }
            break;
        }

        case 4: {
            // 「?」帮助
            const int glyph_h = font_height_with_cjk(fonts.body, fonts.cjk_body);
            draw_text_cjk_centered(canvas, fonts.body, fonts.cjk_body, "?", cx,
                cy - glyph_h / 2, icon_color);
            break;
        }

        default: {
            // 返回箭头
            const int thick = std::max(2, big / 7);
            const int len = big * 3 / 5;

            switch_draw_thick_line(canvas, cx + len, cy, cx - len, cy, thick, color);
            switch_draw_thick_line(canvas, cx - len, cy, cx - len / 2, cy - len * 2 / 3, thick, color);
            switch_draw_thick_line(canvas, cx - len, cy, cx - len / 2, cy + len * 2 / 3, thick, color);
            break;
        }
        }
    }

    /// Wi-Fi 图标（三条上半圆弧 + 圆点）
    static void switch_draw_wifi_icon(SDL_Surface *canvas, const int cx, const int cy,
        const int size, const Uint32 color) {
        const int base_y = cy + size / 3;

        for (int k = 0; k < 3; k++) {
            const int radius = size / 5 + k * size / 5;
            const int thickness = std::max(2, size / 10);
            const int inner_radius = std::max(0, radius - thickness);

            for (int dy = -radius; dy <= -1; dy++) {
                const int outer_dx = switch_isqrt(radius * radius - dy * dy);

                int inner_dx = 0;
                if (inner_radius > 0 && std::abs(dy) <= inner_radius) {
                    inner_dx = switch_isqrt(inner_radius * inner_radius - dy * dy);
                }

                if (inner_dx <= 0) {
                    SDL_Rect line = { cx - outer_dx, base_y + dy, outer_dx * 2 + 1, 1 };
                    SDL_FillRect(canvas, &line, color);
                    continue;
                }

                SDL_Rect left = { cx - outer_dx, base_y + dy, outer_dx - inner_dx, 1 };
                SDL_Rect right = { cx + inner_dx + 1, base_y + dy, outer_dx - inner_dx, 1 };
                SDL_FillRect(canvas, &left, color);
                SDL_FillRect(canvas, &right, color);
            }
        }

        switch_fill_circle(canvas, cx, base_y, std::max(2, size / 10), color);
    }

    /// 一张封面卡：底色取图标平均色，图标居中放大，选中加描边与发光
    static void switch_draw_home_card(SDL_Surface *canvas, const switch_ui_fonts &fonts,
        SDL_Surface *icon, const switch_menu_item &item, const int x, const int y,
        const int size, const bool selected) {
        const int radius = std::max(8, size / 16);

        Uint8 base_r = 58;
        Uint8 base_g = 58;
        Uint8 base_b = 62;

        const Uint32 avg = switch_surface_average_color(icon, 0);
        if (avg != 0) {
            base_r = static_cast<Uint8>(((avg >> 16) & 0xFF) * 42 / 100 + 20);
            base_g = static_cast<Uint8>(((avg >> 8) & 0xFF) * 42 / 100 + 20);
            base_b = static_cast<Uint8>((avg & 0xFF) * 42 / 100 + 22);
        } else {
            const std::uint32_t mix = item.uid * 2654435761u;
            base_r = static_cast<Uint8>(58 + ((mix >> 16) & 0x3F));
            base_g = static_cast<Uint8>(58 + ((mix >> 8) & 0x3F));
            base_b = static_cast<Uint8>(58 + (mix & 0x3F));
        }

        switch_fill_round_rect(canvas, x, y, size, size, radius,
            SDL_MapRGBA(canvas->format, base_r, base_g, base_b, 255));

        if (icon) {
            const int inner = size * 62 / 100;
            SDL_Rect dst = { x + (size - inner) / 2, y + (size - inner) / 2, inner, inner };

            switch_blit_scaled_smooth(canvas, icon, dst);
        } else if (fonts.title) {
            const int glyph_h = font_height_with_cjk(fonts.title, fonts.cjk_title);
            const SDL_Color glyph_color = { 235, 235, 240, 255 };

            draw_text_cjk_centered(canvas, fonts.title, fonts.cjk_title,
                switch_first_char_of(item.name), x + size / 2, y + size / 2 - glyph_h / 2,
                glyph_color);
        }

        if (selected) {
            const int glow_step = std::max(2, size / 48);

            for (int ring = 3; ring >= 1; ring--) {
                const int off = glow_step * ring;
                switch_draw_round_rect_outline(canvas, x - off, y - off, size + off * 2,
                    size + off * 2, radius + off, 1, 150, 205, 255,
                    static_cast<Uint8>(18 + (3 - ring) * 20));
            }

            switch_draw_round_rect_outline(canvas, x, y, size, size, radius,
                std::max(2, size / 52), 214, 236, 255, 255);
        } else {
            switch_fill_round_rect_blend(canvas, x, y, size, size, radius, 0, 0, 0, 58);
            switch_draw_round_rect_outline(canvas, x, y, size, size, radius, 1, 255, 255, 255, 24);
        }
    }

    /// 选中卡下方的元信息：平台徽标 + 游玩时长 + 上次游玩
    static void switch_draw_home_meta(SDL_Surface *canvas, const switch_ui_fonts &fonts,
        const switch_menu_item &item, const std::string &platform, const int x, const int y) {
        if (!fonts.small) {
            return;
        }

        const int line_h = font_height_with_cjk(fonts.small, fonts.cjk_small);
        const int badge_h = line_h + 2;
        const int text_w = measure_cjk_text(fonts.small, fonts.cjk_small, platform);
        const int badge_w = text_w + badge_h + 6;

        switch_fill_round_rect(canvas, x, y, badge_w, badge_h, std::max(3, badge_h / 3),
            SDL_MapRGBA(canvas->format, 52, 108, 196, 255));

        const SDL_Color badge_text = { 255, 255, 255, 255 };
        draw_text_cjk(canvas, fonts.small, fonts.cjk_small, platform,
            x + (badge_w - text_w) / 2, y + 1, badge_text);

        const SDL_Color play_color = { 238, 238, 242, 255 };
        const SDL_Color idle_color = { 148, 148, 156, 255 };

        if (item.play_seconds > 0) {
            draw_text_cjk(canvas, fonts.small, fonts.cjk_small,
                switch_format_play_time(item.play_seconds), x + badge_w + 12, y + 1, play_color);
        } else {
            draw_text_cjk(canvas, fonts.small, fonts.cjk_small, "尚未游玩",
                x + badge_w + 12, y + 1, idle_color);
        }

        if (item.last_played > 0) {
            const std::string last = switch_format_last_played(item.last_played);
            if (!last.empty()) {
                draw_text_cjk(canvas, fonts.small, fonts.cjk_small, "上次游玩: " + last,
                    x, y + badge_h + 8, idle_color);
            }
        }
    }

    /**
     * @brief 底部工具栏 6 个按钮的图标定义。
     *
     * 关卡优先级（从高到低）：
     *   1. sdmc:/switch/nseka2l1/icons/<name>.png        玩家自备 PNG
     *   2. romfs:/resources/icons/<name>.png             随 nro 打包的图标
     *   3. sdmc:/switch/nseka2l1/resources/icons/<name>.png  首次启动同步到 SD 的那份
     *   4. sdmc:/switch/nseka2l1/icons/<name>.svg        玩家自备矢量
     *   5. 内置 SVG                                       兜底（只有「帮助」还靠它）
     *
     * 所有来源最后统一染色成工具栏浅灰 (205,205,212)，只保留 alpha ——
     * 所以白色 / 黑色 / 彩色的图标丢进来都能用。
     */
    struct switch_toolbar_icon_def {
        const char *png;    ///< PNG 文件名（resources/icons/ 下），nullptr = 没有
        const char *file;   ///< 自备 SVG 文件名（icons/<file>）
        const char *svg;    ///< 内置矢量兜底
    };

    static const switch_toolbar_icon_def kSwitchToolbarIcons[5] = {
        { "apps.png", "apps.svg",
            "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 24 24\" fill=\"none\" "
            "stroke=\"#CDCDD4\" stroke-width=\"1.8\" stroke-linecap=\"round\" "
            "stroke-linejoin=\"round\"><rect x=\"3.6\" y=\"3.6\" width=\"6.8\" height=\"6.8\" "
            "rx=\"2\"/><rect x=\"13.6\" y=\"3.6\" width=\"6.8\" height=\"6.8\" rx=\"2\"/>"
            "<rect x=\"3.6\" y=\"13.6\" width=\"6.8\" height=\"6.8\" rx=\"2\"/>"
            "<rect x=\"13.6\" y=\"13.6\" width=\"6.8\" height=\"6.8\" rx=\"2\"/></svg>" },

        { "install.png", "install.svg",
            "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 24 24\" fill=\"none\" "
            "stroke=\"#CDCDD4\" stroke-width=\"1.8\" stroke-linecap=\"round\" "
            "stroke-linejoin=\"round\"><circle cx=\"12\" cy=\"12\" r=\"8.6\"/>"
            "<path d=\"M12 7.8v8.4M7.8 12h8.4\"/></svg>" },

        { "firmware.png", "firmware.svg",
            "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 24 24\" fill=\"none\" "
            "stroke=\"#CDCDD4\" stroke-width=\"1.8\" stroke-linecap=\"round\" "
            "stroke-linejoin=\"round\"><path d=\"M12 3.4 21 8l-9 4.6L3 8z\"/>"
            "<path d=\"M3 12.2l9 4.6 9-4.6M3 16.4l9 4.6 9-4.6\"/></svg>" },

        { "settings.png", "settings.svg",
            "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 24 24\" fill=\"none\" "
            "stroke=\"#CDCDD4\" stroke-width=\"1.8\" stroke-linecap=\"round\" "
            "stroke-linejoin=\"round\"><circle cx=\"12\" cy=\"12\" r=\"3.4\"/>"
            "<path d=\"M12 2.8v2.6M12 18.6v2.6M2.8 12h2.6M18.6 12h2.6"
            "M5.5 5.5l1.9 1.9M16.6 16.6l1.9 1.9M18.5 5.5l-1.9 1.9M7.4 16.6l-1.9 1.9\"/></svg>" },

        { nullptr, "help.svg",
            "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 24 24\" fill=\"none\" "
            "stroke=\"#CDCDD4\" stroke-width=\"1.8\" stroke-linecap=\"round\" "
            "stroke-linejoin=\"round\"><circle cx=\"12\" cy=\"12\" r=\"8.6\"/>"
            "<path d=\"M9.5 9.4a2.6 2.6 0 1 1 3.5 2.4c-.9.4-1.3 1-1.3 2v.3\"/>"
            "<circle cx=\"11.9\" cy=\"17.2\" r=\"0.9\" fill=\"#CDCDD4\" stroke=\"none\"/></svg>" },

    };

    /// 工具栏按钮标题（焦点选中时显示在胶囊上方）
    static const char *const kSwitchToolbarTitles[5] = {
        "应用", "安装应用", "安装固件", "系统菜单", "键位说明"
    };

    /// PNG → surface（内存布局按 BGRA，和 UI 画布 / 应用图标统一）
    static SDL_Surface *switch_load_png_surface(const std::string &path) {
        FILE *file = common::open_c_file(path, "rb");
        if (!file) {
            return nullptr;
        }

        int width = 0;
        int height = 0;
        int channels = 0;
        unsigned char *pixels = stbi_load_from_file(file, &width, &height, &channels, 4);
        std::fclose(file);

        if (!pixels || (width <= 0) || (height <= 0)) {
            if (pixels) {
                stbi_image_free(pixels);
            }
            return nullptr;
        }

        SDL_Surface *surf = SDL_CreateRGBSurface(0, width, height, 32,
            0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);

        if (surf) {
            for (int y = 0; y < height; y++) {
                Uint8 *dst_row = static_cast<Uint8 *>(surf->pixels) + y * surf->pitch;
                const unsigned char *src_row = pixels + static_cast<std::size_t>(y) * width * 4;

                for (int x = 0; x < width; x++) {
                    dst_row[x * 4 + 0] = src_row[x * 4 + 2];
                    dst_row[x * 4 + 1] = src_row[x * 4 + 1];
                    dst_row[x * 4 + 2] = src_row[x * 4 + 0];
                    dst_row[x * 4 + 3] = src_row[x * 4 + 3];
                }
            }

            SDL_SetSurfaceBlendMode(surf, SDL_BLENDMODE_BLEND);
        }

        stbi_image_free(pixels);
        return surf;
    }

    /// 工具栏图标的 surface（按 index + 尺寸缓存）
    static SDL_Surface *switch_toolbar_icon_surface(const int index, const int size) {
        static std::map<int, SDL_Surface *> cache;

        if ((index < 0) || (index >= 5) || (size <= 0)) {
            return nullptr;
        }

        const int key = index * 4096 + size;
        const auto found = cache.find(key);
        if (found != cache.end()) {
            return found->second;
        }

        SDL_Surface *surf = nullptr;

        // 1~3) PNG：玩家覆盖 → romfs → 同步到 SD 的那份
        if (kSwitchToolbarIcons[index].png) {
            const std::string file_name = kSwitchToolbarIcons[index].png;
            const std::string candidates[3] = {
                switch_data_path("icons/") + file_name,
                "romfs:/resources/icons/" + file_name,
                switch_data_path("resources/icons/") + file_name,
            };

            for (const std::string &one : candidates) {
                surf = switch_load_png_surface(one);
                if (surf) {
                    break;
                }
            }
        }

        // 4~5) 自备 SVG → 内置 SVG
        if (!surf) {
            std::string svg_text;

            const std::string path = switch_data_path("icons/") + kSwitchToolbarIcons[index].file;
            FILE *file = common::open_c_file(path, "rb");

            if (file) {
                char chunk[4096];
                std::size_t got = 0;

                while ((got = std::fread(chunk, 1, sizeof(chunk), file)) > 0) {
                    svg_text.append(chunk, got);
                }

                std::fclose(file);
            }

            if (svg_text.empty()) {
                svg_text = kSwitchToolbarIcons[index].svg;
            }

            surf = switch_render_svg_surface(svg_text, size);
        }

        // 统一染色：不管原图是什么颜色，都按工具栏的浅灰重上色，只保留 alpha。
        if (surf && (surf->format->BitsPerPixel == 32)) {
            if ((SDL_MUSTLOCK(surf) == 0) || (SDL_LockSurface(surf) == 0)) {
                for (int y = 0; y < surf->h; y++) {
                    Uint32 *row = reinterpret_cast<Uint32 *>(
                        static_cast<Uint8 *>(surf->pixels) + y * surf->pitch);

                    for (int x = 0; x < surf->w; x++) {
                        Uint8 r = 0, g = 0, b = 0, a = 0;
                        SDL_GetRGBA(row[x], surf->format, &r, &g, &b, &a);

                        if (a == 0) {
                            continue;
                        }

                        row[x] = SDL_MapRGBA(surf->format, 205, 205, 212, a);
                    }
                }

                if (SDL_MUSTLOCK(surf)) {
                    SDL_UnlockSurface(surf);
                }
            }
        }

        if (surf) {
            cache[key] = surf;
        }

        return surf;
    }

    /// 应用列表抽屉的几何（绘制与命中测试共用，避免两边算错）
    struct switch_drawer_layout {
        int panel_x = 0;
        int panel_y = 0;
        int panel_w = 0;
        int panel_h = 0;
        int head_h = 0;
        int row_h = 0;
        int rows = 1;
    };

    static switch_drawer_layout switch_drawer_layout_for(const int w, const int h) {
        switch_drawer_layout lay;

        const int margin = std::max(24, w / 40);
        lay.panel_x = margin;
        lay.panel_y = std::max(28, h / 14);
        lay.panel_w = w - margin * 2;
        lay.panel_h = h - lay.panel_y - std::max(16, h / 40);

        lay.head_h = std::max(64, h / 10);
        lay.row_h = std::max(56, h / 11);
        lay.rows = std::max(1, (lay.panel_h - lay.head_h - 12) / lay.row_h);

        return lay;
    }

    /// 工具栏第 1 个按钮打开的应用列表抽屉
    static void switch_draw_app_drawer(SDL_Surface *canvas, const switch_ui_fonts &fonts,
        const std::vector<switch_menu_item> &items, const std::vector<SDL_Surface *> &icons,
        const int selected, const int scroll) {
        const int w = canvas->w;
        const int h = canvas->h;

        const switch_drawer_layout lay = switch_drawer_layout_for(w, h);

        // 背景压暗，突出抽屉
        {
            SDL_Rect full = { 0, 0, w, h };
            SDL_SetSurfaceBlendMode(canvas, SDL_BLENDMODE_BLEND);
            SDL_FillRect(canvas, &full, SDL_MapRGBA(canvas->format, 0, 0, 0, 132));
        }

        switch_fill_round_rect(canvas, lay.panel_x, lay.panel_y, lay.panel_w, lay.panel_h,
            std::max(14, h / 44), SDL_MapRGBA(canvas->format, 32, 32, 36, 252));

        // 抽屉顶部把手
        switch_fill_round_rect(canvas, lay.panel_x + lay.panel_w / 2 - std::max(26, w / 50),
            lay.panel_y + std::max(10, h / 72), std::max(52, w / 25), std::max(5, h / 140),
            std::max(2, h / 280), SDL_MapRGBA(canvas->format, 96, 96, 104, 255));

        const int title_h = font_height_with_cjk(fonts.title, fonts.cjk_title);
        const int body_h = font_height_with_cjk(fonts.body, fonts.cjk_body);
        const int small_h = font_height_with_cjk(fonts.small, fonts.cjk_small);

        draw_text_cjk(canvas, fonts.title, fonts.cjk_title, "应用",
            lay.panel_x + std::max(20, w / 50), lay.panel_y + std::max(18, h / 40),
            SDL_Color{ 244, 244, 248, 255 });

        const std::string count_text = fmt::format("{} 个", static_cast<int>(items.size()));
        draw_text_cjk_right(canvas, fonts.small, fonts.cjk_small, count_text,
            lay.panel_x + lay.panel_w - std::max(20, w / 50), lay.panel_y + std::max(18, h / 40) + title_h - small_h,
            SDL_Color{ 138, 138, 148, 255 });

        if (items.empty()) {
            draw_text_cjk_centered(canvas, fonts.body, fonts.cjk_body,
                "还没有已安装的应用", lay.panel_x + lay.panel_w / 2,
                lay.panel_y + lay.panel_h / 2, SDL_Color{ 150, 150, 160, 255 });
            return;
        }

        const int list_top = lay.panel_y + lay.head_h;

        for (int i = 0; i < lay.rows; i++) {
            const int index = scroll + i;
            if (index >= static_cast<int>(items.size())) {
                break;
            }

            const int y = list_top + i * lay.row_h;
            const bool is_sel = (index == selected);
            const int row_x = lay.panel_x + 12;
            const int row_w = lay.panel_w - 24;

            if (is_sel) {
                switch_fill_round_rect(canvas, row_x, y + 4, row_w, lay.row_h - 10,
                    std::max(8, lay.row_h / 7), SDL_MapRGBA(canvas->format, 46, 86, 158, 255));
            }

            const int icon_box = lay.row_h - 22;
            const int icon_x = row_x + 12;
            const int icon_y = y + (lay.row_h - icon_box) / 2;

            if ((index < static_cast<int>(icons.size())) && icons[index]) {
                SDL_Rect dst = { icon_x, icon_y, icon_box, icon_box };
                switch_blit_scaled_smooth(canvas, icons[index], dst);
            } else {
                const std::string one = switch_first_char_of(items[index].name);
                draw_text_cjk_centered(canvas, fonts.body, fonts.cjk_body, one,
                    icon_x + icon_box / 2, icon_y + (icon_box - body_h) / 2,
                    SDL_Color{ 210, 210, 220, 255 });
            }

            const int text_x = icon_x + icon_box + std::max(14, lay.row_h / 4);
            const int name_y = y + (lay.row_h - body_h) / 2;

            const int time_w = (items[index].play_seconds > 0)
                ? measure_cjk_text(fonts.small, fonts.cjk_small,
                      switch_format_play_time(items[index].play_seconds)) + std::max(12, lay.row_h / 5)
                : 0;

            const std::string shown = switch_elide_text(fonts.body, fonts.cjk_body, items[index].name,
                std::max(80, row_x + row_w - text_x - time_w - 16));

            draw_text_cjk(canvas, fonts.body, fonts.cjk_body, shown, text_x, name_y,
                is_sel ? SDL_Color{ 255, 255, 255, 255 } : SDL_Color{ 232, 232, 238, 255 });

            if (time_w > 0) {
                draw_text_cjk_right(canvas, fonts.small, fonts.cjk_small,
                    switch_format_play_time(items[index].play_seconds),
                    row_x + row_w - 12, name_y + body_h - small_h,
                    SDL_Color{ 168, 186, 218, 255 });
            }
        }

        // 底部操作提示
        draw_text_cjk_centered(canvas, fonts.small, fonts.cjk_small,
            "↑↓ 选择    A 启动    B / ← 收起",
            lay.panel_x + lay.panel_w / 2,
            lay.panel_y + lay.panel_h - small_h - std::max(10, h / 60),
            SDL_Color{ 132, 132, 142, 255 });
    }

    /// 底部：左 L + 品牌、中胶囊工具栏、右时钟 / A 选择、最底一行键位提示
    static void switch_draw_home_bottom_bar(SDL_Surface *canvas, const switch_ui_fonts &fonts,
        const switch_home_layout &lay, const int focus_area, const int toolbar_focus) {
        const int w = canvas->w;
        const int h = canvas->h;

        const Uint32 col_pill = SDL_MapRGBA(canvas->format, 56, 56, 60, 255);
        const Uint32 col_icon = SDL_MapRGBA(canvas->format, 205, 205, 212, 255);
        const Uint32 col_white = SDL_MapRGBA(canvas->format, 238, 238, 242, 255);

        // ---- 中间胶囊 ----
        switch_fill_round_rect(canvas, lay.pill_x, lay.pill_y, lay.pill_w, lay.pill_h,
            lay.pill_h / 2, col_pill);
        switch_blend_span(canvas, lay.pill_x + lay.pill_h / 2, lay.pill_y + 1,
            lay.pill_w - lay.pill_h, 255, 255, 255, 18);

        {
            // 图标边长 = 胶囊高度的 2/3（比原来的一倍大再翻一倍）
            const int icon_s = std::max(8, lay.pill_h / 3);
            const int box = icon_s * 2;
            const int slot = lay.pill_w / 6;

            for (int k = 0; k < 5; k++) {
                const int cx = lay.pill_x + lay.pill_w * (k + 1) / 6;
                const int cy = lay.pill_y + lay.pill_h / 2;

                // 焦点在工具栏时：实心高亮块 + 高亮描边 + 上方标题气泡
                if ((focus_area == 1) && (k == toolbar_focus)) {
                    // 高亮块不能压到相邻按钮：宽度上限取一格的 2/3
                    const int pad_x = std::min(box / 2 + std::max(6, box / 5), slot / 2 - 4);
                    const int pad_y = std::max(4, box / 8);
                    const int hl_h = box + pad_y * 2;

                    // 外发光（两圈低透明度，做出“亮起来”的感觉）
                    for (int g = 2; g >= 1; g--) {
                        const int grow = g * std::max(2, h / 240);

                        switch_fill_round_rect(canvas, cx - pad_x - grow, cy - hl_h / 2 - grow,
                            (pad_x + grow) * 2, hl_h + grow * 2, (hl_h + grow * 2) / 2,
                            SDL_MapRGBA(canvas->format, 72, 138, 226, 40));
                    }

                    switch_fill_round_rect(canvas, cx - pad_x, cy - hl_h / 2,
                        pad_x * 2, hl_h, hl_h / 2,
                        SDL_MapRGBA(canvas->format, 54, 104, 188, 255));

                    switch_draw_round_rect_outline(canvas, cx - pad_x, cy - hl_h / 2,
                        pad_x * 2, hl_h, hl_h / 2, std::max(2, h / 300), 236, 246, 255, 245);

                    // 选中按钮的名字：胶囊上方一个小气泡
                    if ((k < 5) && fonts.small) {
                        const char *title = kSwitchToolbarTitles[k];
                        const int title_h = font_height_with_cjk(fonts.small, fonts.cjk_small);
                        const int title_w = measure_cjk_text(fonts.small, fonts.cjk_small, title);
                        const int bubble_h = title_h + std::max(10, h / 72);
                        const int bubble_y = lay.pill_y - bubble_h - std::max(10, h / 60);

                        switch_fill_round_rect(canvas, cx - title_w / 2 - std::max(12, h / 60),
                            bubble_y, title_w + std::max(24, h / 30), bubble_h, bubble_h / 2,
                            SDL_MapRGBA(canvas->format, 54, 104, 188, 255));

                        draw_text_cjk_centered(canvas, fonts.small, fonts.cjk_small, title,
                            cx, bubble_y + (bubble_h - title_h) / 2, SDL_Color{ 255, 255, 255, 255 });
                    }
                }

                // 矢量图标按屏幕尺寸的 2 倍光栅化再缩下来，边缘更干净
                SDL_Surface *glyph = switch_toolbar_icon_surface(k, std::max(32, box * 2));

                if (glyph) {
                    SDL_Rect dst = { cx - box / 2, cy - box / 2, box, box };
                    switch_blit_scaled_smooth(canvas, glyph, dst);
                } else {
                    // SVG 渲染失败时退回到原来的几何图标，至少还有东西可看
                    switch_draw_toolbar_icon(canvas, fonts, k, cx, cy, icon_s, col_icon);
                }
            }
        }

        // ---- 左下：L 键 + 品牌 ----
        const int btn = lay.pill_h * 55 / 100;
        const int btn_x = lay.margin;
        const int btn_y = lay.pill_y + (lay.pill_h - btn) / 2;

        switch_draw_round_rect_outline(canvas, btn_x, btn_y, btn, btn, std::max(4, btn / 4), 2,
            236, 236, 240, 235);

        if (fonts.body) {
            const int key_h = font_height_with_cjk(fonts.body, fonts.cjk_body);
            draw_text_cjk_centered(canvas, fonts.body, fonts.cjk_body, "L",
                btn_x + btn / 2, btn_y + (btn - key_h) / 2, SDL_Color{ 240, 240, 244, 255 });

            const std::string brand = "nseka2l1";
            const int brand_x = btn_x + btn + std::max(12, btn / 3);
            const int brand_h = font_height_with_cjk(fonts.body, fonts.cjk_body);
            const int brand_y = lay.pill_y + (lay.pill_h - brand_h) / 2;

            draw_text_cjk(canvas, fonts.body, fonts.cjk_body, brand, brand_x, brand_y,
                SDL_Color{ 244, 244, 248, 255 });

            const int brand_w = measure_cjk_text(fonts.body, fonts.cjk_body, brand);
            switch_fill_diamond(canvas, brand_x + brand_w + std::max(6, h / 90),
                brand_y + brand_h / 3, std::max(2, h / 150), col_icon);
        }

        // ---- 右下：Wi-Fi + 时钟，再下面 A 选择 ----
        const int small_h = font_height_with_cjk(fonts.small, fonts.cjk_small);
        const int right = w - lay.margin;

        {
            const std::time_t now = std::time(nullptr);
            const std::tm lt = *std::localtime(&now);

            char clock[16] = {};
            std::snprintf(clock, sizeof(clock), "%02d:%02d:%02d", lt.tm_hour, lt.tm_min, lt.tm_sec);

            const int clock_w = measure_cjk_text(fonts.small, fonts.cjk_small, clock);
            const int clock_y = lay.pill_y + lay.pill_h / 2 - small_h - small_h / 3;

            draw_text_cjk(canvas, fonts.small, fonts.cjk_small, clock, right - clock_w,
                clock_y, SDL_Color{ 232, 232, 236, 255 });

            const int wifi_size = small_h + small_h / 2;
            switch_draw_wifi_icon(canvas, right - clock_w - wifi_size / 2 - small_h / 2,
                clock_y + small_h / 2, wifi_size, col_white);
        }

        {
            const std::string action = "选择";
            const int action_w = measure_cjk_text(fonts.small, fonts.cjk_small, action);
            const int action_y = lay.pill_y + lay.pill_h / 2 + small_h / 2;

            const int radius = std::max(6, small_h * 2 / 3);
            // 这里**不要**再画键位提示：底部已经有一行完整的（最下方
            // 「←→ 选择 ↑↓ 工具栏 A 启动 X 装应用 Y 装固件 － 系统菜单」）。
            // 我上一版在这加了一行，正好压在左下角的 L + 品牌标识上，
            // 实机截图里就是「nseka2l1」和提示文字叠在一起。
            const int circle_cx = right - action_w - radius - std::max(6, small_h / 3);

            switch_fill_circle(canvas, circle_cx, action_y + small_h / 2, radius,
                SDL_MapRGBA(canvas->format, 226, 226, 232, 255));

            const int letter_h = font_height_with_cjk(fonts.small, fonts.cjk_small);
            draw_text_cjk_centered(canvas, fonts.small, fonts.cjk_small, "A", circle_cx,
                action_y + small_h / 2 - letter_h / 2, SDL_Color{ 38, 38, 42, 255 });

            draw_text_cjk(canvas, fonts.small, fonts.cjk_small, action,
                circle_cx + radius + std::max(5, small_h / 4), action_y,
                SDL_Color{ 232, 232, 236, 255 });
        }

        // ---- 最底部：键位提示（左） ----
        if (fonts.small) {
            const int hint_y = h - small_h - std::max(6, h / 90);
            draw_text_cjk(canvas, fonts.small, fonts.cjk_small,
                "←→ 选择    ↓ 工具栏    A 启动    ＋ 应用菜单    X 装应用    Y 装固件    － 系统菜单",
                lay.margin, hint_y, SDL_Color{ 130, 130, 138, 255 });
        }
    }

    /// 把整屏主界面画进 canvas
    static void switch_menu_render_home(SDL_Surface *canvas, const switch_ui_fonts &fonts,
        const std::string &subtitle, const std::string &platform, const std::string &empty_title,
        const std::string &empty_hint, const std::vector<switch_menu_item> &items, const int selected,
        const int scroll, const int tiles_visible, const std::vector<SDL_Surface *> &icons,
        const int strip_offset, const bool show_help, const int focus_area, const int toolbar_focus,
        const bool drawer_open, const int drawer_selected, const int drawer_scroll) {
        const int w = canvas->w;
        const int h = canvas->h;

        const switch_home_layout lay = switch_home_layout_for(w, h);

        const Uint32 col_bg = SDL_MapRGBA(canvas->format, 43, 43, 45, 255);

        const SDL_Color col_title = { 246, 246, 250, 255 };
        const SDL_Color col_dim = { 148, 148, 156, 255 };

        SDL_FillRect(canvas, nullptr, col_bg);

        TTF_Font *font_title = fonts.title;
        TTF_Font *font_small = fonts.small;
        TTF_Font *cjk_title = fonts.cjk_title;
        TTF_Font *cjk_small = fonts.cjk_small;

        const int small_h = font_height_with_cjk(font_small, cjk_small);
        const int title_h = font_height_with_cjk(font_title, cjk_title);

        if (items.empty()) {
            if (font_title) {
                draw_text_cjk_centered(canvas, font_title, cjk_title, empty_title, w / 2,
                    h * 34 / 100, col_dim);
            }

            if (font_small) {
                std::vector<std::string> lines;
                std::size_t start = 0;

                while (start <= empty_hint.size()) {
                    const std::size_t nl = empty_hint.find('\n', start);
                    lines.push_back(empty_hint.substr(start,
                        (nl == std::string::npos) ? std::string::npos : nl - start));

                    if (nl == std::string::npos) {
                        break;
                    }

                    start = nl + 1;
                }

                int y = h * 46 / 100;
                for (const std::string &one : lines) {
                    if (!one.empty()) {
                        draw_text_cjk_centered(canvas, font_small, cjk_small, one, w / 2, y, col_dim);
                    }

                    y += line_skip_with_cjk(font_small, cjk_small);
                }
            }
        } else {
            // ---- 顶部：选中的应用名 + 设备信息 ----
            int title_y = lay.row_top - title_h - std::max(14, h / 34);
            if (title_y < std::max(10, h / 40)) {
                title_y = std::max(10, h / 40);
            }

            const int title_max_w = w - lay.margin * 2 - 300;
            const std::string shown_title = switch_elide_text(font_title, cjk_title,
                items[selected].name, std::max(120, title_max_w));

            draw_text_cjk(canvas, font_title, cjk_title, shown_title, lay.margin, title_y,
                col_title);

            if (font_small) {
                draw_text_cjk_right(canvas, font_small, cjk_small, subtitle, w - lay.margin,
                    title_y + title_h - small_h, col_dim);
            }

            // ---- 封面卡 ----
            // 多画一张：右边露半张卡，告诉玩家这一行还能往右翻。
            // strip_offset 是拖动时的像素偏移（跟手），松手时会归零并落到最近一张卡。
            const int draw_count = std::min<int>(tiles_visible + 1,
                static_cast<int>(items.size()) - scroll);

            for (int i = 0; i < draw_count; i++) {
                const int index = scroll + i;
                if (index < 0 || index >= static_cast<int>(items.size())) {
                    break;
                }

                SDL_Surface *icon = (index < static_cast<int>(icons.size())) ? icons[index] : nullptr;
                const int x = lay.margin + i * lay.step + strip_offset;

                // 焦点在工具栏时卡片不再画高亮：否则看起来「焦点还在应用上」
                const bool card_focused = (index == selected) && (focus_area == 0);

                switch_draw_home_card(canvas, fonts, icon, items[index], x, lay.row_top,
                    lay.card, card_focused);
            }

            // ---- 选中卡的元信息 ----
            int meta_x = lay.margin + (selected - scroll) * lay.step;
            meta_x = std::min(meta_x, w - lay.margin - 300);
            meta_x = std::max(meta_x, lay.margin);

            switch_draw_home_meta(canvas, fonts, items[selected], platform, meta_x, lay.meta_y);
        }

        switch_draw_home_bottom_bar(canvas, fonts, lay, focus_area, toolbar_focus);

        if (drawer_open) {
            switch_draw_app_drawer(canvas, fonts, items, icons, drawer_selected, drawer_scroll);
        }

        if (show_help) {
            switch_draw_help_overlay(canvas, fonts);
        }
    }

    static void refresh_launcher_registries(emulator_state &state);

    /// 安装 packages/ 里的 SIS：列文件 → 选一个 → 后台线程安装
    static bool switch_install_packages_ui(emulator_state &state) {
        if (!state.symsys || !state.symsys->get_kernel_system()) {
            switch_show_list(state, "还没有系统", "",
                { { "请先安装固件", "胶囊工具栏第 3 个按钮" } }, "", "A/B: 返回");
            return false;
        }

        const std::vector<std::string> packages = switch_list_files(switch_data_path("packages/"),
            { ".sis", ".sisx" });

        if (packages.empty()) {
            switch_show_list(state, "安装应用", "",
                {},
                "packages/ 里没有安装包\n把 .sis / .sisx 放进\nsdmc:/switch/nseka2l1/packages/",
                "A/B: 返回");
            return false;
        }

        const bool allow_batch = (packages.size() > 1);
        std::vector<switch_list_entry> entries;
        if (allow_batch) {
            entries.push_back({ fmt::format("全部安装 ({} 个)", packages.size()), "一键顺序安装列表中的全部安装包" });
        }
        for (const std::string &path : packages) {
            switch_list_entry entry;
            entry.title = switch_file_name(path);
            entry.detail = fmt::format("{} KB", switch_file_size(path) / 1024);
            entries.push_back(std::move(entry));
        }

        const int choice = switch_show_list(state, "安装应用", "sdmc:/switch/nseka2l1/packages/",
            entries, "", "A: 安装    B: 返回");

        if (choice < 0 || choice >= static_cast<int>(entries.size())) {
            return false;
        }

        const bool batch_mode = allow_batch && (choice == 0);
        std::vector<std::string> targets;
        if (batch_mode) {
            targets = packages;
        } else {
            const int pkg_idx = allow_batch ? (choice - 1) : choice;
            if ((pkg_idx < 0) || (pkg_idx >= static_cast<int>(packages.size()))) {
                return false;
            }
            targets.push_back(packages[pkg_idx]);
        }

        const int drive_choice = switch_show_list(state, "选择安装位置",
            batch_mode ? fmt::format("共 {} 个安装包", targets.size()) : switch_file_name(targets[0]),
            {
                { "E: 存储卡 (推荐)", "容量更大，适合大多数应用与游戏" },
                { "C: 机身内存", "部分老软件必须装在 C 盘才能运行" }
            },
            "", "A: 确认安装    B: 取消");

        if (drive_choice < 0) {
            return false;
        }
        const drive_number target_drive = (drive_choice == 1) ? drive_c : drive_e;

        std::atomic<bool> done{false};
        std::atomic<int> cur_idx{0};
        std::atomic<int> ok_count{0};
        std::atomic<int> fail_count{0};
        int last_err = 0;

        auto do_install = [&]() {
            for (std::size_t i = 0; i < targets.size(); i++) {
                cur_idx.store(static_cast<int>(i));
                const int r = state.symsys->install_package(common::utf8_to_ucs2(targets[i]), target_drive);
                if (r == 0) {
                    ok_count.fetch_add(1);
                } else {
                    fail_count.fetch_add(1);
                    last_err = r;
                    LOG_ERROR(FRONTEND_CMDLINE, "Install package failed: {} (error {})", targets[i], r);
                }
            }
            done.store(true);
        };

        emu_thread installer;
        const bool threaded = installer.start(do_install);

        if (threaded) {
            switch_wait_screen ws;
            const std::string title = batch_mode ? "正在批量安装" : "正在安装应用";
            if (ws.begin(state, title, switch_file_name(targets[0]))) {
                int last_shown = -1;
                while (!done.load() && !state.should_emu_quit.load()) {
                    if (batch_mode) {
                        const int idx = std::min<int>(cur_idx.load(), static_cast<int>(targets.size()) - 1);
                        if (idx != last_shown) {
                            last_shown = idx;
                            ws.set_progress((idx * 100) / static_cast<int>(targets.size()));
                            ws.set_subtitle(fmt::format("({}/{}) {}", idx + 1, targets.size(),
                                switch_file_name(targets[idx])));
                        }
                    }
                    ws.pump();
                    SDL_Delay(50);
                }

                ws.end();
            }

            installer.join();
        } else {
            do_install();
        }

        if (ok_count.load() == 0) {
            switch_show_list(state, "安装失败", "",
                { { "错误码 " + std::to_string(last_err), switch_file_name(targets[0]) } }, "", "A/B: 返回");
            return false;
        }

        if (fail_count.load() > 0) {
            switch_show_list(state, "部分安装失败", "",
                { { fmt::format("成功 {} 个，失败 {} 个", ok_count.load(), fail_count.load()),
                    "失败项请检查安装包是否损坏或选 C 盘重试" } }, "", "A/B: 继续");
        }

        // 装完：不再同步扫描（会卡住界面 7~8 秒），
        // 交给模拟器线程后台做，顺便把列表/图标缓存预热出来。
        switch_invalidate_app_cache();
        state.request_registry_scan.store(true);

        const std::string marker_dir = switch_data_path("installed/");
        common::create_directories(marker_dir);

        for (const std::string &path : targets) {
            FILE *marker = common::open_c_file(marker_dir + switch_file_name(path) + "."
                + std::to_string(switch_file_size(path)) + ".done", "wb");
            if (marker) {
                fclose(marker);
            }
            LOG_INFO(FRONTEND_CMDLINE, "Installed package from menu: {}", path);
        }
        return true;
    }

    static int switch_show_main_menu(emulator_state &state, std::vector<switch_menu_item> &items) {
        /// 悬浮应用菜单（定义在渲染段，事件段要用，先声明）
        ///
        /// **必须给一个默认实现**：它原来是个空的 std::function，如果在渲染段
        /// 第一次赋值之前就被事件段调用（比如某一帧 dirty=false、或者渲染帧被跳过），
        /// 调用空 std::function 会直接抛出/跳飞，实机表现就是「按一下方向键闪退」。
        std::function<int(const std::string &, const std::vector<std::string> &)> show_app_popup =
            [](const std::string &, const std::vector<std::string> &) -> int { return -1; };
        if (!state.window)
            return -2;

        // 图形线程是异步初始化的，必须等它把 graphics_driver 建好，
        // 否则下面 create_bitmap 会拿到空 driver。
        // 注意用轮询而不是 graphics_event.wait()：后者在 POSIX 下是消费型的，
        // 第二次调用会永久阻塞（开机画面卡住就是这么踩到的）。
        if (!switch_wait_graphics_ready(state))
            return -2;

        if (!switch_ensure_ttf()) {
            LOG_ERROR(FRONTEND_CMDLINE, "TTF_Init failed for main menu: {}", TTF_GetError());
            return -2;
        }

        const eka2l1::vec2 fb = state.window->window_fb_size();
        const int w = (fb.x > 0) ? fb.x : 1280;
        const int h = (fb.y > 0) ? fb.y : 720;

        // 三档字号各配一支 CJK 补充字体：标题 / 正文 / 小字都是中文文案，
        // 只挂正文那一支的话标题和底部键位说明会变成豆腐块。
        switch_ui_fonts fonts;
        if (!fonts.load(h)) {
            LOG_ERROR(FRONTEND_CMDLINE, "Failed to open Switch shared font, main menu unavailable");
            fonts.close_main();
            switch_release_cjk_fonts();
            return -2;
        }

        if (!fonts.cjk_body) {
            LOG_WARN(FRONTEND_CMDLINE,
                "Switch CJK shared font unavailable, Chinese glyphs may show as boxes");
        }

        SDL_Surface *canvas = SDL_CreateRGBSurface(0, w, h, 32,
            0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);

        if (!canvas) {
            LOG_ERROR(FRONTEND_CMDLINE, "Failed to create menu canvas: {}", SDL_GetError());
            fonts.close_main();
            switch_release_cjk_fonts();
            return -2;
        }

        drivers::handle tex = switch_ui_texture(state, w, h);
        if (tex == 0) {
            LOG_ERROR(FRONTEND_CMDLINE, "Failed to create menu texture");
            SDL_FreeSurface(canvas);
            fonts.close_main();
            switch_release_cjk_fonts();
            return -2;
        }

        device_manager *dvcmngr = state.symsys ? state.symsys->get_device_manager() : nullptr;
        const bool has_device = dvcmngr && (dvcmngr->total() > 0);

        std::string subtitle = "未安装固件";
        if (has_device) {
            if (device *dvc = dvcmngr->get_current())
                subtitle = fmt::format("{}  ({})", dvc->model, dvc->firmware_code);
        }

        // 空列表分两种情况：没固件 / 没装游戏
        const std::string empty_title = has_device ? "还没有已安装的应用" : "还没有已安装的固件";
        const std::string empty_hint = has_device
            ? "点下方工具栏的「安装应用」，选 .sis / .sisx 安装"
            : "点下方工具栏第 3 个按钮「固件」安装\n"
              "固件放在 sdmc:/switch/nseka2l1/firmware/（.rpkg + .rom）";

        // 卡片布局与 switch_menu_render_home 共用同一套计算，滚动步数不会对不上
        const switch_home_layout home_layout = switch_home_layout_for(w, h);
        const int rows_visible = home_layout.visible;

        // 图标按需加载：只做「当前可见卡片 + 两侧各一张预取」。
        //
        // 以前一进菜单就把全部 19 个 MIF/SVG 都解析一遍：S60v3 的图标是矢量，
        // 每个都要 MIF → SVGB → SVG → lunasvg 光栅化，实测首开菜单有几秒的固定
        // 开销，而玩家一眼只能看到 3~4 张卡。改成滚到哪儿加载哪儿，第二次回来
        // 还有 switch_icon_cache() 兜着，等于零成本。
        std::vector<SDL_Surface *> menu_icons(items.size(), nullptr);

        applist_server *svr_icons = switch_get_applist(state);
        kernel_system *kern_icons = state.symsys ? state.symsys->get_kernel_system() : nullptr;
        fbs_server *fbss_icons = kern_icons ? reinterpret_cast<fbs_server *>(
            kern_icons->get_by_name<service::server>(
                epoc::get_fbs_server_name_by_epocver(kern_icons->get_epoc_version()))) : nullptr;

        // 图标真正显示出来的尺寸是卡片内 62%，直接按这个尺寸光栅化，省一次放大
        const int icon_px = std::max(64, home_layout.card * 62 / 100);
        int icon_loaded = 0;

        auto load_icon_at = [&](const int index) {
            if ((index < 0) || (index >= static_cast<int>(items.size())) || menu_icons[index]) {
                return;
            }

            // 1) 先试磁盘缓存：不依赖注册表，开机第一帧就能画完整卡片
            if (SDL_Surface *cached_icon = switch_icon_load_cached(items[index].uid, icon_px)) {
                menu_icons[index] = cached_icon;
                icon_loaded++;
                return;
            }

            // 2) 没有缓存，且注册表还没扫完：什么也不做。
            //    这里**绝不能**去查 applist —— 扫描线程正持有它的锁，
            //    UI 线程会被堵住十几秒（之前首帧被拖到 26 秒就是这个原因）。
            if (!state.registry_scan_done.load()) {
                return;
            }

            apa_app_registry *reg = svr_icons ? svr_icons->get_registration(items[index].uid) : nullptr;
            if (!reg) {
                return;
            }

            menu_icons[index] = switch_load_app_icon_surface(state, svr_icons, fbss_icons, *reg, icon_px);

            // 解析成功后落盘一份，下次开机直接用
            if (menu_icons[index]) {
                switch_icon_save_cached(items[index].uid, icon_px, menu_icons[index]);
            }

            if (menu_icons[index]) {
                icon_loaded++;
            } else {
                // 读不到真图标：用「首字色块」兜底，避免列表里出现空白卡
                menu_icons[index] = switch_make_letter_icon(items[index].name, icon_px,
                    items[index].uid);

                if (menu_icons[index]) {
                    icon_loaded++;
                }

                LOG_INFO(FRONTEND_CMDLINE, "  [icon] missing for 0x{:08X} \"{}\" (ext='{}')",
                    items[index].uid, items[index].name,
                    common::ucs2_to_utf8(common::lowercase_ucs2_string(
                        path_extension(reg->icon_file_path))));
            }
        };

        // 卡片下方那枚平台徽标（参考图里是 GBA，这里按固件版本显示 S60v3 / S60v5 ...）
        const std::string platform_badge = switch_platform_badge(state);

        int selected = 0;
        int scroll = 0;
        bool running = true;
        bool dirty = true;
        bool show_help = false;
        std::time_t last_clock_second = 0;

        // 焦点：0 = 卡片行，1 = 底部胶囊工具栏（十字键 ↓ 进入）
        int focus_area = 0;
        int toolbar_focus = 0;

        // 应用列表抽屉（工具栏第 1 个按钮打开）
        bool drawer_open = false;
        int drawer_selected = 0;
        int drawer_scroll = 0;

        bool diag_done = false;
        int frames_presented = 0;
        int present_stuck = 0;

        // 触摸：按下位置 + 是否已经当成滑动处理过
        float touch_last_x = -1.0f;
        bool touch_dragged = false;

        // 滑动跟手：记录按下时的手指位置和当时的选中下标，
        // 拖动过程中按「移动了几张卡宽」实时换算，而不是一次滑动只翻一张。
        float touch_anchor_x = -1.0f;
        int touch_anchor_index = 0;

        // 卡片条已经向左滚过的像素（自由滚动 + 惯性，不吸附）。
        float scroll_px = 0.0f;
        float scroll_vel = 0.0f;          // 松手后的惯性速度（px/s）
        float strip_offset_f = 0.0f;      // 传给渲染器的像素偏移（= -滚动的余数）

        // 视图对齐用：只有「按键改了选中项」才去动滚动位置。
        // 否则滑动后 selected 还停在 0，会被下面的对齐逻辑一路拽回第一张
        // （实机表现：滑到后面又弹回开头）。
        int last_reveal_selected = 0;
        bool view_scrolled_by_touch = false;
        std::uint32_t last_touch_scroll_ms = 0;

        // 只跟踪**一根**手指。
        //
        // 实机问题：拖动过程中会混进额外的 FINGERDOWN（合成器把触摸同时报成
        // 鼠标事件、或多指被拆成两个设备）。锚点一旦被重置到 x=0，后续 MOTION
        // 算出的位移就会变成「从屏幕左边拖过来」，视图被一路压到 0 ——
        // 表现就是「滑动之后必回退到第一张」。
        bool touch_active = false;
        SDL_FingerID touch_finger = 0;
        std::uint32_t touch_down_ms = 0;
        float touch_anchor_offset = 0.0f;
        std::uint32_t last_scroll_tick = SDL_GetTicks();

        // 刚滑动完的那一次点击只「选中」，不直接启动（避免手一滑就把应用打开了）
        bool tap_requires_confirm = false;

        // 胶囊工具栏 5 个按钮 -> 返回值（0 表示就地处理，不离开菜单）
        //   0 刷新列表 / 1 安装应用 / 2 安装固件 / 3 系统菜单 / 4 帮助
        auto toolbar_action = [&](const int index) -> int {
            switch (index) {
            case 0: {
                // 应用列表抽屉：就地展开，不离开主界面
                const int rows = switch_drawer_layout_for(w, h).rows;
                drawer_open = true;
                drawer_selected = selected;
                drawer_scroll = std::max(0, std::min(selected, static_cast<int>(items.size()) - rows));
                dirty = true;
                return 0;
            }
            case 1:
                return -5;
            case 2:
                return -6;
            case 3:
                return -4;
            case 4:
                show_help = !show_help;
                dirty = true;
                return 0;
            default:
                return -1;
            }
        };

        auto hit_toolbar = [&](const int px, const int py) -> int {
            if ((py < home_layout.pill_y - 6)
                || (py > home_layout.pill_y + home_layout.pill_h + 6)) {
                return -1;
            }

            for (int k = 0; k < 5; k++) {
                const int cx = home_layout.pill_x + home_layout.pill_w * (k + 1) / 6;
                if (std::abs(px - cx) <= home_layout.pill_h / 3) {
                    return k;
                }
            }

            return -1;
        };

        // 诊断：确认手柄有没有被识别成 GameController（决定 CONTROLLERBUTTONDOWN 会不会来）
        {
            const int joy_count = SDL_NumJoysticks();
            LOG_INFO(FRONTEND_CMDLINE, "Main menu: {} joystick(s) detected", joy_count);

            for (int i = 0; i < joy_count; i++) {
                LOG_INFO(FRONTEND_CMDLINE, "  [{}] {} (is_game_controller={})", i, SDL_JoystickNameForIndex(i),
                    SDL_IsGameController(i) ? "yes" : "no");
            }
        }

        // 关键：SDL_CONTROLLERBUTTONDOWN 只会为「已经 SDL_GameControllerOpen 过」的
        // 手柄产生。窗口 init() 里虽然试过一次，但那一刻 Switch 的 joystick 子系统
        // 还没把 8 个 pad 枚举出来（SDL_NumJoysticks() == 0），打开失败；之后
        // 补开的路径是 poll_events() 里的 SDL_CONTROLLERDEVICEADDED —— 而主界面
        // 是自己 SDL_PollEvent 抽事件的，根本不走 poll_events()。
        // 结果就是：菜单画出来了，但一个按键都收不到（日志停在 MENU DIAG 之后）。
        state.window->ensure_controller();
        LOG_INFO(FRONTEND_CMDLINE, "Main menu: controller opened = {}",
            state.window->has_controller() ? "yes" : "no");

        bool logged_first_input = false;
        int events_logged = 0;

        SDL_ShowWindow(state.window->get_sdl_window());

        while (running) {
            SDL_Event ev;
            while (SDL_PollEvent(&ev)) {
                // 前 10 个事件原样记下来：能直接看出「有没有事件进来」
                // （完全没有 → 手柄没打开 / 事件被别的线程抽走了；
                //   有 JOYBUTTONDOWN 但没有 CONTROLLERBUTTONDOWN → 映射没生效）
                if (events_logged < 10) {
                    LOG_INFO(FRONTEND_CMDLINE, "Main menu event: type={}", static_cast<int>(ev.type));
                    events_logged++;
                }

                if (ev.type == SDL_QUIT) {
                    running = false;
                    selected = -1;
                    break;
                }

                // 手柄热插拔 / 枚举延迟：重新尝试打开
                if (ev.type == SDL_CONTROLLERDEVICEADDED || ev.type == SDL_JOYDEVICEADDED) {
                    state.window->ensure_controller();
                    LOG_INFO(FRONTEND_CMDLINE, "Main menu: device added event (type {}), controller opened = {}",
                        static_cast<int>(ev.type), state.window->has_controller() ? "yes" : "no");
                    continue;
                }

                // ---- 触摸已禁用 ----
                //
                // 主界面改成「纯按键」操作：十字键移动、A 启动、B 返回。
                // 触摸相关的一套逻辑（滑动/点击/工具栏点按）全部不再生效，
                // 避免再出现滑动相关的手感问题。
                if ((ev.type == SDL_FINGERDOWN) || (ev.type == SDL_FINGERMOTION)
                    || (ev.type == SDL_FINGERUP)) {
                    continue;
                }

                // ---- 以下为原触摸实现（已不生效，保留备查） ----
                if (ev.type == SDL_FINGERDOWN || ev.type == SDL_FINGERMOTION
                    || ev.type == SDL_FINGERUP) {
                    const int px = static_cast<int>(ev.tfinger.x * static_cast<float>(w));
                    const int py = static_cast<int>(ev.tfinger.y * static_cast<float>(h));

                    if (ev.type == SDL_FINGERDOWN) {
                        // 已经有一根手指在拖了：忽略后续的 DOWN（否则锚点被重置，
                        // 位移从错误基准算起，视图会瞬间被拉回开头）
                        if (touch_active) {
                            continue;
                        }

                        touch_active = true;
                        touch_finger = ev.tfinger.fingerId;

                        touch_last_x = ev.tfinger.x * static_cast<float>(w);
                        touch_anchor_x = touch_last_x;
                        touch_anchor_index = selected;
                        touch_anchor_offset = scroll_px;
                        touch_dragged = false;
                        scroll_vel = 0.0f;
                        touch_down_ms = SDL_GetTicks();
                        last_scroll_tick = touch_down_ms;

                        LOG_INFO(FRONTEND_CMDLINE, "Menu touch: down at {} (scroll {:.0f})",
                            static_cast<int>(touch_last_x), scroll_px);
                        continue;
                    }

                    if (ev.type == SDL_FINGERMOTION) {
                        if (!touch_active || (ev.tfinger.fingerId != touch_finger)) {
                            continue;
                        }

                        const float now_x = ev.tfinger.x * static_cast<float>(w);
                        const float dx = now_x - touch_anchor_x;
                        const int step = std::max(24, home_layout.step);
                        const int count = static_cast<int>(items.size());

                        const float max_scroll = std::max(0.0f,
                            static_cast<float>(step) * (count - 1));

                        // 跟手：手指往左推，卡片条往左滚。**没有任何速度/惯性**，
                        // 松手即停 —— 之前「滑到哪都弹回第一张」就是惯性速度算反造成的，
                        // 干脆不做惯性。
                        float want = touch_anchor_offset - dx;
                        want = std::max(0.0f, std::min(max_scroll, want));

                        if (std::fabs(want - scroll_px) > 0.5f) {
                            scroll_px = want;
                            dirty = true;
                        }

                        if (std::fabs(dx) > 6.0f) {
                            touch_dragged = true;
                            view_scrolled_by_touch = true;
                        }

                        touch_last_x = now_x;
                        continue;
                    }

                    // FINGERUP：**不吸附**，保留松手时的速度继续惯性滑动，
                    // 停在哪里就是哪里（Switch 系统主界面的手感）。
                    if (!touch_active || (ev.tfinger.fingerId != touch_finger)) {
                        continue;
                    }

                    touch_active = false;

                    // 手指停下来超过 120ms 才松开：不算甩动，直接停住
                    if (SDL_GetTicks() - last_scroll_tick > 120) {
                        scroll_vel = 0.0f;
                    }

                    LOG_INFO(FRONTEND_CMDLINE, "Menu touch: up, scroll {:.0f}, vel {:.0f}",
                        scroll_px, scroll_vel);

                    if (touch_dragged) {
                        touch_dragged = false;
                        tap_requires_confirm = true;
                        last_touch_scroll_ms = SDL_GetTicks();
                        last_scroll_tick = SDL_GetTicks();
                        continue;
                    }

                    if (show_help) {
                        show_help = false;
                        dirty = true;
                        continue;
                    }

                    // 抽屉打开时：点条目 = 选中/启动，点别处 = 收起
                    if (drawer_open) {
                        const switch_drawer_layout dlay = switch_drawer_layout_for(w, h);
                        const int list_top = dlay.panel_y + dlay.head_h;

                        if ((px >= dlay.panel_x) && (px <= dlay.panel_x + dlay.panel_w)
                            && (py >= list_top) && (py <= dlay.panel_y + dlay.panel_h)) {
                            const int row = (py - list_top) / dlay.row_h;
                            const int index = drawer_scroll + row;

                            if ((row >= 0) && (row < dlay.rows)
                                && (index < static_cast<int>(items.size()))) {
                                if (index == drawer_selected) {
                                    selected = index;
                                    running = false;
                                    break;
                                }

                                drawer_selected = index;
                                dirty = true;
                            }

                            continue;
                        }

                        drawer_open = false;
                        dirty = true;
                        continue;
                    }

                    const int hit = hit_toolbar(px, py);
                    if (hit >= 0) {
                        const int action = toolbar_action(hit);
                        if (action != 0) {
                            selected = action;
                            running = false;
                        }
                        break;
                    }

                    if ((py >= home_layout.row_top)
                        && (py <= home_layout.row_top + home_layout.card)) {
                        for (int i = 0; i <= rows_visible; i++) {
                            const int index = scroll + i;
                            if (index >= static_cast<int>(items.size())) {
                                break;
                            }

                            const int left = home_layout.margin + i * home_layout.step
                                - static_cast<int>(scroll_px);
                            if ((px < left) || (px > left + home_layout.card)) {
                                continue;
                            }

                            if (index == selected) {
                                // 刚滑动过：这一下只确认选中，不启动
                                if (tap_requires_confirm) {
                                    tap_requires_confirm = false;
                                    dirty = true;
                                } else {
                                    // 再点一次已选中的卡 = 启动
                                    running = false;
                                    selected = index;
                                }
                            } else {
                                selected = index;
                                tap_requires_confirm = false;
                                dirty = true;
                            }

                            // 点击改了选中项：同步对齐基准，避免下一帧被「可见范围」
                            // 逻辑再拉回去
                            last_reveal_selected = selected;
                            view_scrolled_by_touch = false;

                            break;
                        }
                    }

                    continue;
                }

                SDL_Keycode key = SDLK_UNKNOWN;
                if (ev.type == SDL_KEYDOWN && !ev.key.repeat)
                    key = ev.key.keysym.sym;
                else if (ev.type == SDL_CONTROLLERBUTTONDOWN)
                    key = switch_menu_key_from_button(ev.cbutton.button);

                if (key == SDLK_UNKNOWN)
                    continue;

                if (!logged_first_input) {
                    logged_first_input = true;
                    LOG_INFO(FRONTEND_CMDLINE, "Main menu: first input accepted (event type {}, key {})",
                        static_cast<int>(ev.type), static_cast<int>(key));
                }

                const int count = static_cast<int>(items.size());

                // 注意：左右翻卡片只在「焦点在卡片行」时生效。
                // 之前这段没有守卫，焦点已经切到工具栏了，按 ←→ 还会顺带动一下卡片，
                // 看起来就是「焦点跑了，卡片也跟着动」。
                // 按键改了选中项之后把它带进可见范围。
                //
                // 只由按键路径调用：拖动不改 selected，所以拖动期间视图绝不会被拽动。
                auto ensure_selected_visible = [&]() {
                    if (count <= 0) {
                        return;
                    }

                    const int step_px = std::max(24, home_layout.step);
                    const int vis = std::max(0, static_cast<int>(scroll_px / step_px));
                    const int tiles = std::max(1, rows_visible);

                    if (view_scrolled_by_touch) {
                        // 刚拖动过：先把选中项收进可见区（不动视图），
                        // 让方向键从「你正在看的那几张」继续。
                        selected = std::max(vis, std::min(vis + tiles - 1, selected));
                        view_scrolled_by_touch = false;
                    } else if (selected < vis) {
                        scroll_px = static_cast<float>(selected * step_px);
                    } else if (selected >= vis + tiles) {
                        scroll_px = static_cast<float>((selected - tiles + 1) * step_px);
                    }
                };

                if ((focus_area == 0) && !drawer_open && !show_help) {
                    if (key == SDLK_LEFT) {
                        // 原生主菜单是横向磁贴，左右键是主操作（十字键左右）
                        if (count > 0) {
                            selected = (selected - 1 + count) % count;
                            ensure_selected_visible();
                            dirty = true;
                        }
                    } else if (key == SDLK_RIGHT) {
                        if (count > 0) {
                            selected = (selected + 1) % count;
                            ensure_selected_visible();
                            dirty = true;
                        }
                    }
                }

                // ＋（START）：对**当前选中的应用**弹出操作菜单（旋转 / 卸载）。
                // 主界面不再用它打开键位说明。
                if ((key == SDLK_F1) && (focus_area == 0) && !drawer_open
                    && (selected >= 0) && (selected < static_cast<int>(items.size()))) {
                    static const int kRots[] = { 0, 90, 180, 270 };
                    const int cur_app_rot = switch_get_app_rotation(items[selected].uid, 0);

                    int rot_index = 0;
                    for (int i = 0; i < 4; i++) {
                        if (kRots[i] == cur_app_rot) {
                            rot_index = i;
                            break;
                        }
                    }

                    std::vector<std::string> app_actions = {
                        fmt::format("旋转屏幕（当前 {}°）", kRots[rot_index]),
                        fmt::format("卸载应用：{}", items[selected].name),
                    };

                    int act = show_app_popup(items[selected].name, app_actions);

                    // 旋转后**重新打开菜单**，可以连续调角度，不用每次退出再按 ＋
                    // 只写入当前选中应用的独立配置，不影响全局或其他应用。
                    while (act == 0) {
                        rot_index = (rot_index + 1) % 4;
                        app_actions[0] = fmt::format("旋转屏幕（当前 {}°）", kRots[rot_index]);

                        act = show_app_popup(items[selected].name, app_actions);
                    }

                    if (kRots[rot_index] != cur_app_rot) {
                        switch_set_app_rotation(items[selected].uid, kRots[rot_index]);
                        LOG_INFO(FRONTEND_CMDLINE, "App menu: UID 0x{:08X} rotate to {}",
                            items[selected].uid, kRots[rot_index]);
                        log::flush_log();
                    }

                    if (act == 1) {
                        manager::packages *pkgs = state.symsys ? state.symsys->get_packages() : nullptr;
                        auto *obj = pkgs ? pkgs->package(items[selected].uid) : nullptr;
                        if (pkgs && !obj) {
                            pkgs->load_registries();
                            obj = pkgs->package(items[selected].uid);
                        }

                        if (obj) {
                            LOG_INFO(FRONTEND_CMDLINE, "App menu: uninstalling 0x{:08X} \"{}\"",
                                items[selected].uid, items[selected].name);

                            pkgs->uninstall_package(*obj);
                            pkgs->remove_registeration(*obj);
                        } else {
                            LOG_WARN(FRONTEND_CMDLINE,
                                "App menu: no package for 0x{:08X} (Z: builtin app, not removable)",
                                items[selected].uid);
                            switch_show_list(state, "无法卸载", "",
                                { { "系统内置应用不可卸载", items[selected].name } }, "", "A/B: 返回");
                        }

                        // 卸载后列表变了：必须让缓存失效，否则还显示刚删掉的应用
                        switch_invalidate_app_cache();

                        items.clear();
                        switch_collect_apps(state, items);

                        if (!items.empty()) {
                            selected = std::max(0, std::min(static_cast<int>(items.size()) - 1, selected));
                        } else {
                            selected = 0;
                        }

                        menu_icons.assign(items.size(), nullptr);
                        scroll = 0;
                        scroll_px = 0.0f;
                        strip_offset_f = 0.0f;
                        last_reveal_selected = selected;
                    }

                    dirty = true;
                    continue;
                }

                // 物理 X / Y：安装应用 / 安装固件（等价于点胶囊工具栏对应按钮）
                if (key == SDLK_F2) {
                    selected = -5;
                    running = false;
                    break;
                }

                if (key == SDLK_F3) {
                    selected = -6;
                    running = false;
                    break;
                }

                // 说明浮层是模态的：任意其它键先把它关掉，这一下不再触发别的动作
                if (show_help) {
                    show_help = false;
                    dirty = true;
                    continue;
                }

                // ---- 应用列表抽屉打开时：↑↓ 选，A 启动，其它键收起 ----
                if (drawer_open) {
                    const int drawer_count = static_cast<int>(items.size());
                    const int drawer_rows = switch_drawer_layout_for(w, h).rows;

                    if (key == SDLK_UP) {
                        if (drawer_selected > 0) {
                            drawer_selected--;
                            dirty = true;
                        }
                    } else if (key == SDLK_DOWN) {
                        if (drawer_selected + 1 < drawer_count) {
                            drawer_selected++;
                            dirty = true;
                        }
                    } else if (key == SDLK_PAGEUP) {
                        drawer_selected = std::max(0, drawer_selected - drawer_rows);
                        dirty = true;
                    } else if (key == SDLK_PAGEDOWN) {
                        drawer_selected = std::min(std::max(0, drawer_count - 1),
                            drawer_selected + drawer_rows);
                        dirty = true;
                    } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                        if (drawer_count > 0) {
                            selected = drawer_selected;
                            running = false;
                        }
                        break;
                    } else {
                        drawer_open = false;
                        dirty = true;
                    }

                    continue;
                }

                // ---- 焦点在底部工具栏：←→ 选按钮，A 执行，↑ 回卡片 ----
                if (focus_area == 1) {
                    if (key == SDLK_LEFT) {
                        toolbar_focus = (toolbar_focus + 4) % 5;
                        dirty = true;
                    } else if (key == SDLK_RIGHT) {
                        toolbar_focus = (toolbar_focus + 1) % 5;
                        dirty = true;
                    } else if (key == SDLK_UP) {
                        focus_area = 0;
                        dirty = true;
                    } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                        const int action = toolbar_action(toolbar_focus);
                        if (action != 0) {
                            selected = action;
                            running = false;
                            break;
                        }
                    } else if (key == SDLK_ESCAPE) {
                        focus_area = 0;
                        dirty = true;
                    }

                    continue;
                }

                // 卡片行按 ↓：跳到工具栏（需求：十字键下跳到工具栏）
                if (key == SDLK_DOWN) {
                    focus_area = 1;
                    dirty = true;
                    continue;
                }

                if (key == SDLK_UP) {
                    if (count > 0) {
                        selected = (selected - 1 + count) % count;
                        dirty = true;
                    }
                } else if (key == SDLK_PAGEUP) {
                    selected = std::max(0, selected - rows_visible);
                    dirty = true;
                } else if (key == SDLK_PAGEDOWN) {
                    selected = std::min(std::max(0, count - 1), selected + rows_visible);
                    dirty = true;
                } else if (key == SDLK_TAB) {
                    // 列表范围切换已取消：核心系统组件在模拟器里点了只会退回，
                    // 这里留一个空分支只为让键盘 TAB 不产生任何动作。
                    continue;
                } else if (key == SDLK_BACKSPACE) {
                    // － 键：打开系统菜单（安装 / 删除固件）
                    running = false;
                    selected = -4;
                    break;
                } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                    if (count > 0) {
                        running = false;
                        break;
                    }
                } else if (key == SDLK_ESCAPE) {
                    running = false;
                    selected = -1;
                    break;
                }
            }

            if (!running)
                break;

            // 保证选中项可见
            if (selected < scroll)
                scroll = selected;
            else if (selected >= scroll + rows_visible)
                scroll = selected - rows_visible + 1;

            // 只加载可见范围内的图标（两侧各预取一张）
            //
            // **注册表还没扫完时一个都不加载**：图标要走 applist 的查询接口，
            // 而扫描线程正占着它的锁，UI 线程在这里会被堵住十几秒
            // （实机：主界面首帧从 9.2s 拖到 26.3s，就是这么来的）。
            {
                const int last = static_cast<int>(items.size()) - 1;

                for (int i = std::max(0, scroll - 1);
                     i <= std::min(last, scroll + rows_visible + 1); i++) {
                    load_icon_at(i);
                }
            }

            // 抽屉里的滚动跟随
            if (drawer_open) {
                const int drawer_rows = switch_drawer_layout_for(w, h).rows;

                if (drawer_selected < drawer_scroll) {
                    drawer_scroll = drawer_selected;
                } else if (drawer_selected >= drawer_scroll + drawer_rows) {
                    drawer_scroll = drawer_selected - drawer_rows + 1;
                }

                drawer_scroll = std::max(0, std::min(drawer_scroll,
                    std::max(0, static_cast<int>(items.size()) - drawer_rows)));
            }

            // 右下角时钟精确到秒：不重绘的话会停在打开菜单那一刻
            const std::time_t now_second = std::time(nullptr);
            if (now_second != last_clock_second) {
                last_clock_second = now_second;
                dirty = true;
            }

            // 惯性滑动：松手后按当前速度继续滑，逐渐减速，不吸附
            if (std::fabs(scroll_vel) > 12.0f) {
                const std::uint32_t now_ms = SDL_GetTicks();
                float dt = std::max<std::uint32_t>(1, now_ms - last_scroll_tick) / 1000.0f;
                last_scroll_tick = now_ms;

                if (dt > 0.05f) {
                    dt = 0.05f;
                }

                const int step_px = std::max(24, home_layout.step);
                const int count = static_cast<int>(items.size());
                const float max_scroll = std::max(0.0f, static_cast<float>(step_px) * (count - 1));

                scroll_px += scroll_vel * dt;
                scroll_vel *= 0.90f;

                if (scroll_px < 0.0f) {
                    scroll_px = 0.0f;
                    scroll_vel = 0.0f;
                } else if (scroll_px > max_scroll) {
                    scroll_px = max_scroll;
                    scroll_vel = 0.0f;
                }

                dirty = true;
            }

            // 逐帧只做「像素滚动 → 渲染参数」的换算。
            //
            // 不用速度、不做惯性，所以这里不会出现任何「被拽回去」的路径：
            // scroll_px 只由拖动（以及按键翻页）改变。
            {
                const int step_px = std::max(24, home_layout.step);
                const int vis_scroll = std::max(0, static_cast<int>(scroll_px / step_px));

                scroll = vis_scroll;
                strip_offset_f = -static_cast<float>(scroll_px - vis_scroll * step_px);
            }

            // 悬浮式应用菜单（半透明面板 + 当前主界面画面作背景）。
            // 返回选中下标，-1 表示取消。
            show_app_popup = [&](const std::string &title,
                                 const std::vector<std::string> &labels) -> int {
                SDL_Surface *backdrop = SDL_CreateRGBSurface(0, w, h, 32,
                    0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);

                if (backdrop) {
                    SDL_BlitSurface(canvas, nullptr, backdrop, nullptr);
                }

                const int pad = std::max(20, h / 36);
                const int title_h = font_height_with_cjk(fonts.title, fonts.cjk_title);
                const int body_h = font_height_with_cjk(fonts.body, fonts.cjk_body);
                const int row_h = std::max(52, body_h + std::max(24, h / 26));

                const int panel_w = std::min(w - pad * 2, std::max(520, w * 46 / 100));
                const int panel_h = pad * 2 + title_h + row_h * static_cast<int>(labels.size());
                const int px = (w - panel_w) / 2;
                const int py = (h - panel_h) / 2;

                int sel = 0;
                int popup_stuck = 0;

                for (;;) {
                    if (backdrop) {
                        SDL_BlitSurface(backdrop, nullptr, canvas, nullptr);
                    }

                    switch_fill_round_rect(canvas, px, py, panel_w, panel_h,
                        std::max(14, h / 48), SDL_MapRGBA(canvas->format, 24, 26, 32, 214));

                    draw_text_cjk(canvas, fonts.title, fonts.cjk_title, title,
                        px + pad, py + pad, SDL_Color{ 244, 244, 250, 255 });

                    const int list_top = py + pad + title_h + std::max(8, h / 60);

                    for (int i = 0; i < static_cast<int>(labels.size()); i++) {
                        const int y = list_top + i * row_h;

                        if (i == sel) {
                            switch_fill_round_rect(canvas, px + 10, y, panel_w - 20, row_h - 8,
                                std::max(8, row_h / 6), SDL_MapRGBA(canvas->format, 54, 104, 188, 235));
                        }

                        draw_text_cjk(canvas, fonts.body, fonts.cjk_body, labels[i],
                            px + pad, y + (row_h - 8 - body_h) / 2,
                            SDL_Color{ 236, 238, 246, 255 });
                    }

                    drivers::graphics_command_builder uploader;
                    uploader.update_bitmap(tex, reinterpret_cast<const char *>(canvas->pixels),
                        static_cast<std::size_t>(canvas->pitch) * h, eka2l1::vec2(0, 0),
                        eka2l1::vec2(w, h));
                    drivers::command_list upload_list = uploader.retrieve_command_list();
                    state.graphics_driver->submit_command_list(upload_list);

                    if (!switch_present_fullscreen(state, tex, w, h, &state.ui_present_status, false)) {
                        if (++popup_stuck >= 240) {
                            state.ui_present_status = 0;
                            popup_stuck = 0;
                        }
                    } else {
                        popup_stuck = 0;
                    }

                    bool done = false;
                    SDL_Event ev;

                    while (SDL_PollEvent(&ev)) {
                        if (ev.type == SDL_QUIT) {
                            state.should_emu_quit.store(true);
                            if (backdrop) {
                                SDL_FreeSurface(backdrop);
                            }
                            return -1;
                        }

                        SDL_Keycode key = SDLK_UNKNOWN;

                        if ((ev.type == SDL_KEYDOWN) && !ev.key.repeat) {
                            key = ev.key.keysym.sym;
                        } else if (ev.type == SDL_CONTROLLERBUTTONDOWN) {
                            key = switch_menu_key_from_button(ev.cbutton.button);
                        }

                        if (key == SDLK_UNKNOWN) {
                            continue;
                        }

                        if ((key == SDLK_UP) || (key == SDLK_DOWN)) {
                            const int count = static_cast<int>(labels.size());
                            if (count > 0) {
                                sel = (sel + ((key == SDLK_DOWN) ? 1 : count - 1)) % count;
                            }
                        } else if ((key == SDLK_RETURN) || (key == SDLK_KP_ENTER)) {
                            done = true;
                            break;
                        } else {
                            if (backdrop) {
                                SDL_FreeSurface(backdrop);
                            }
                            return -1;   // B / ESC：取消
                        }
                    }

                    if (done) {
                        break;
                    }

                    SDL_Delay(16);
                }

                if (backdrop) {
                    SDL_FreeSurface(backdrop);
                }

                return sel;
            };

            // 后台索引完成：自动把列表补上（不打断玩家操作，也不改变选中项）
            {
                // 已改为开机时同步加载（见 main 里「正在加载系统资源」那段），
                // 这里不再做空闲预热 —— 否则会和玩家按 A 启动应用抢 applist 的锁。
#if 0
                // 菜单打开满 2 秒 → 主动预热一次注册表扫描。
                //
                // 必须放在**菜单的逐帧循环里**：上一版放在「每次进入菜单」的
                // 循环体里，一进去就判断 `>2000ms`，永远不成立，所以预热一次都
                // 没触发（日志验证：warmup=0）。结果第一次开 N-Gage 仍然要
                // 自己触发 5.8 秒的懒加载。
                {
                    static std::uint32_t menu_open_ms = SDL_GetTicks();

                    // 阈值从 2s 提到 5s：
                    // 实测 2s 太积极 —— 玩家进菜单很快就按 A，一按就和后台扫描
                    // 抢同一个 applist 锁，主界面直接僵住十几秒。
                    // 5s 基本能保证「要么玩家已经开玩了，要么是真的在发呆」。
                    if (!state.registry_scan_done.load() && !state.request_registry_scan.load()
                        && (SDL_GetTicks() - menu_open_ms > 5000)) {
                        LOG_INFO(FRONTEND_CMDLINE, "Registry warm-up: request scan after idle");
                        state.request_registry_scan.store(true);
                    }
                }
#endif

                // 用「扫描代号」而不是布尔量：安装/卸载后的重扫也能触发刷新
                static std::uint32_t menu_seen_scan_gen = 0;
                const std::uint32_t gen_now = state.registry_scan_gen.load();

                if (gen_now != menu_seen_scan_gen) {
                    menu_seen_scan_gen = gen_now;

                    std::vector<switch_menu_item> scanned;
                    switch_invalidate_app_cache();
                    switch_collect_apps(state, scanned);

                    // 如果扫描结果和缓存列表**完全一致**（uid 顺序都一样），
                    // 就什么都不做 —— 否则会白刷一次屏，看起来像“过几秒又刷新了”。
                    bool identical = (scanned.size() == items.size());

                    for (std::size_t i = 0; identical && (i < scanned.size()); i++) {
                        identical = (scanned[i].uid == items[i].uid)
                            && (scanned[i].name == items[i].name);
                    }

                    if (!identical && !scanned.empty()) {
                        // 保留旧图标：按 uid 复用，避免“图标消失再重新出现”
                        std::vector<std::uint32_t> old_uids;
                        old_uids.reserve(items.size());

                        for (const switch_menu_item &old_item : items) {
                            old_uids.push_back(old_item.uid);
                        }

                        std::vector<SDL_Surface *> old_icons;
                        old_icons.swap(menu_icons);

                        items = std::move(scanned);

                        std::vector<SDL_Surface *> new_icons(items.size(), nullptr);

                        for (std::size_t i = 0; i < items.size(); i++) {
                            for (std::size_t j = 0; j < old_uids.size(); j++) {
                                if ((old_uids[j] == items[i].uid) && (j < old_icons.size())
                                    && old_icons[j]) {
                                    new_icons[i] = old_icons[j];
                                    old_icons[j] = nullptr;
                                    break;
                                }
                            }
                        }

                        for (SDL_Surface *leftover : old_icons) {
                            if (leftover) {
                                SDL_FreeSurface(leftover);
                            }
                        }

                        menu_icons.swap(new_icons);

                        if (!items.empty()) {
                            selected = std::max(0,
                                std::min(static_cast<int>(items.size()) - 1, selected));
                        }

                        dirty = true;
                    }
                }
            }

            if (dirty) {
                const std::uint32_t render_begin_ms = SDL_GetTicks();

                switch_menu_render_home(canvas, fonts, subtitle, platform_badge,
                    empty_title, empty_hint, items, selected, scroll, rows_visible, menu_icons,
                    static_cast<int>(strip_offset_f), show_help, focus_area, toolbar_focus,
                    drawer_open, drawer_selected, drawer_scroll);

                // 主界面重绘耗时：超过 20ms 就记一笔，能直接判断「菜单卡」是不是
                // 卡在这张 CPU 画布上（翻卡/开关抽屉时尤其明显）
                const std::uint32_t render_ms = SDL_GetTicks() - render_begin_ms;
                if (render_ms > 20) {
                    LOG_INFO(FRONTEND_CMDLINE,
                        "Menu render took {} ms ({} items, focus={}, drawer={})",
                        render_ms, static_cast<int>(items.size()), focus_area,
                        drawer_open ? "open" : "closed");
                }

                // ---- 一次性诊断：黑屏到底卡在哪一环 ----
                // ① 画布上有没有真正画出东西（CPU 侧）
                // ② 纹理有没有创建成功
                // ③ present 有没有跑完（下一帧 wait_for 才等得到，这里先记初始值）
                if (!diag_done) {
                    diag_done = true;

                    const std::size_t total_px = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
                    const std::uint32_t bg = SDL_MapRGBA(canvas->format, 43, 43, 45, 255);
                    const std::uint32_t *px = reinterpret_cast<const std::uint32_t *>(canvas->pixels);
                    std::size_t non_bg = 0;
                    for (std::size_t i = 0; i < total_px; i++) {
                        if (px[i] != bg)
                            non_bg++;
                    }

                    const eka2l1::vec2 win_sz = state.window->window_size();
                    const eka2l1::vec2 fb_sz = state.window->window_fb_size();

                    LOG_INFO(FRONTEND_CMDLINE,
                        "MENU DIAG: canvas={}x{} pitch={} texture={} non_bg_px={} ({}%)",
                        w, h, canvas->pitch, tex, non_bg,
                        total_px ? static_cast<int>(non_bg * 100 / total_px) : 0);
                    LOG_INFO(FRONTEND_CMDLINE, "MENU DIAG: window={}x{} drawable={}x{} items={}",
                        win_sz.x, win_sz.y, fb_sz.x, fb_sz.y, static_cast<int>(items.size()));
                }

                drivers::graphics_command_builder uploader;
                uploader.update_bitmap(tex, reinterpret_cast<const char *>(canvas->pixels),
                    static_cast<std::size_t>(canvas->pitch) * h, eka2l1::vec2(0, 0), eka2l1::vec2(w, h));

                drivers::command_list upload_list = uploader.retrieve_command_list();
                state.graphics_driver->submit_command_list(upload_list);

                dirty = false;
            }

            // 用独立的 ui_present_status 槽位，避免和模拟器自己的绘制抢 present_status。
            // 非阻塞：这一帧提交不出去就先跳过，绝不把 UI 线程卡在 wait_for 里
            // （卡住的直接后果就是没人 SDL_PollEvent，按键全部失灵）。
            if (!switch_present_fullscreen(state, tex, w, h, &state.ui_present_status, false)) {
                if (++present_stuck == 240) {   // 约 4 秒
                    LOG_WARN(FRONTEND_CMDLINE,
                        "Main menu present has not completed for 4s (status={}), resetting",
                        state.ui_present_status);
                    state.ui_present_status = 0;
                    present_stuck = 0;
                }
            } else {
                present_stuck = 0;
                frames_presented++;

                // 第一帧上屏 = 玩家真正「看到主界面」的时刻
                if (frames_presented == 1) {
                    switch_boot_mark("main menu first frame");
                }
            }

            SDL_Delay(1);
        }

        LOG_INFO(FRONTEND_CMDLINE, "Main menu closed after presenting {} frame(s)", frames_presented);

        // 图标 surface 由 switch_icon_cache() 持有，这里**不能**释放（否则下次
        // 开菜单会拿到已释放的指针）。缓存随进程常驻，和字体是同一套约定。

        // 退出流程里「下一步可能就崩」，先把这行刷到 SD 卡，否则日志会停在半路
        log::flush_log();

        // 纹理是 UI 共用的那张，不在这里销毁（同步命令会和图形线程互锁）
        SDL_FreeSurface(canvas);
        fonts.close_main();
        switch_release_cjk_fonts();

        LOG_INFO(FRONTEND_CMDLINE, "Main menu resources released");
        log::flush_log();

        // 负数返回码原样交给调用方：
        //   -4 系统菜单 / -5 安装应用 / -6 安装固件 / -7 刷新列表 / -1 退出
        // 这里**必须**逐个透传 —— 漏掉任何一个都会被当成“退出”，
        // 表现就是点工具栏按钮直接闪回 hbmenu。
        if ((selected <= -4) && (selected >= -7)) {
            return selected;
        }

        return (selected >= 0 && selected < static_cast<int>(items.size())) ? selected : -1;
    }

    /// 主界面 → 启动选中的应用；autorun.txt 有内容时直接启动
    /**
     * @brief 应用启动后、画出第一帧之前，先顶一个提示画面。
     *
     * Dyncom 解释器跑 avkon 那套启动流程要好几秒（要加载 aknskins / avkon /
     * apparc / cone 等一堆 DLL，还要起 AknIconSrv / ecomserver / cdlserver），
     * 这段时间屏幕上还留着主界面最后一帧，玩家会以为「按了没反应」。
     * 顶一个「正在启动 xxx」画面至少让人知道在加载。
     */
    static void switch_wait_for_first_frame(emulator_state &state, const std::string &app_name,
        const std::uint32_t timeout_ms = 20000) {
        const int frames_before = state.launch_frame_base.load();
        const std::uint32_t start = SDL_GetTicks();

        // **先静默等 350ms**：快应用的首帧 350ms 内就出来了，
        // 这时弹提示反而会闪一下（用户反馈「关掉提示后黑屏几秒」和「弹提示太突兀」
        // 其实是同一个问题的两端 —— 关键是只在真的慢时才提示）。
        while ((SDL_GetTicks() - start < 350) && !state.app_exited.load() && !state.should_emu_quit.load()) {
            if (state.emu_frames.load(std::memory_order_relaxed) != frames_before) {
                return;   // 已经出帧，不需要任何提示
            }

            SDL_Delay(10);
        }

        eka2l1::sdl::switch_wait_screen ws;

        if (!ws.begin(state, fmt::format("正在启动 {}", app_name),
                "正在加载系统组件，请稍候"))
            return;

        while (!state.app_exited.load() && !state.should_emu_quit.load()) {
            // 应用开始自己画了，把屏幕交还给它
            if (state.emu_frames.load(std::memory_order_relaxed) != frames_before)
                break;

            if (SDL_GetTicks() - start > timeout_ms)
                break;

            ws.pump();
            SDL_Delay(16);
        }

        ws.end();
    }

    static bool switch_launch_via_menu(emulator_state &state) {
        state.launch_frame_base.store(state.emu_frames.load());
        if (!switch_read_autorun().empty())
            return switch_auto_launch_app(state);

        // 上一次玩的时长在这里结账：switch_play_stats_begin() 是上次启动时写的，
        // 中间隔着整个游戏会话，回到主界面才能算出真实时长。
        switch_play_stats_finish();

        // 注意这里是个循环：启动失败时要回到主界面，而不是把整个程序退掉。
        // （原来直接 return launch 的结果，选到不可启动的条目会直接退出模拟器。）
        // 记下当前扫描代号：只要后台扫描完成（开机补齐 / 安装后重扫 / 卸载后重扫），
        // 代号就会变，这里据此刷新列表。
        std::uint32_t seen_scan_gen = state.registry_scan_gen.load();

        while (true) {
            std::vector<switch_menu_item> items;
            switch_collect_apps(state, items);



            if (state.registry_scan_gen.load() != seen_scan_gen) {
                seen_scan_gen = state.registry_scan_gen.load();
                switch_invalidate_app_cache();
                switch_collect_apps(state, items);
            }

            switch_boot_mark("app list collected");

            const int choice = switch_show_main_menu(state, items);

            if (choice == -2) {
                // 界面画不出来（没字体 / 没图形驱动），退回无 UI 直接启动，
                // 至少让用户还能跑到应用
                LOG_WARN(FRONTEND_CMDLINE, "Main menu unavailable, falling back to direct launch");
                return switch_auto_launch_app(state);
            }

            if (choice == -4) {
                // － 键 / 工具栏第 4 个按钮：系统菜单（安装 / 删除固件）。
                // 装完或删完都重新收集一次列表。
                switch_show_system_menu(state);
                continue;
            }

            if (choice == -5) {
                // 工具栏第 2 个按钮：安装 packages/ 里的 .sis / .sisx
                switch_install_packages_ui(state);

                // 装完列表变了：让缓存失效，下次重新扫描
                switch_invalidate_app_cache();
                continue;
            }

            if (choice == -6) {
                // 工具栏第 3 个按钮：安装 firmware/ 里的固件
                if (switch_pick_and_install_firmware(state)) {
                    switch_show_list(state, "安装完成", "",
                        { { "请重启模拟器后生效", "" } }, "", "A/B: 返回");
                }

                continue;
            }

            if (choice == -7) {
                // 工具栏第 1 个按钮：重新扫描应用列表
                LOG_INFO(FRONTEND_CMDLINE, "App list refresh requested from toolbar");

                // 开机不再自动扫描了，所以用户主动刷新时必须真的扫一遍
                refresh_launcher_registries(state);
                switch_invalidate_app_cache();
                continue;
            }

            if (choice < 0)
                return false;

            // 列表可能来自磁盘缓存（后台扫描还没结束）。
            // 只有在**缓存里没有 app_path**（老缓存）时才需要等扫描；
            // 有新缓存的话下面会直接用缓存路径启动，完全不用等。
            if (!state.registry_scan_done.load() && items[choice].app_path.empty()) {
                switch_wait_screen wait_scan;

                if (wait_scan.begin(state, "正在索引应用", "首次启动需要几秒钟\n索引完成后会自动进入")) {
                    const std::uint32_t wait_begin_ms = SDL_GetTicks();

                    while (!state.registry_scan_done.load() && !state.should_emu_quit.load()
                        && (SDL_GetTicks() - wait_begin_ms < 12000)) {
                        wait_scan.pump();
                        SDL_Delay(50);
                    }

                    wait_scan.end();
                }
            }

            // 先把「正在启动」画面顶上去，再在**后台线程**里做 launch。
            //
            // 实机日志显示 launch_app（读 exe + 解析依赖 DLL）要 30~45 秒，而它以前
            // 是同步跑在 UI 线程上的：这段时间没人刷屏，屏幕就停在上一个应用 / 主界面
            // 的最后一帧 —— 用户看到的就是「打开新应用有上一个应用界面的残留」。
            bool launched = false;
            const std::uint32_t launch_start_ms = SDL_GetTicks();
            const int frames_before = state.emu_frames.load(std::memory_order_relaxed);

            eka2l1::sdl::switch_wait_screen launch_ws;
            launch_ws.set_warn_power(false);
            if (const auto it_icon = switch_icon_cache().find(items[choice].uid);
                it_icon != switch_icon_cache().end() && it_icon->second.surface) {
                launch_ws.set_icon(it_icon->second.surface);
            }

            const bool launch_ws_ok = launch_ws.begin(state,
                fmt::format("正在启动 {}", items[choice].name),
                "正在加载应用与依赖组件...");

            state.launch_frame_base.store(frames_before);
            state.request_launch_uid = items[choice].uid;
            state.request_launch_path = items[choice].app_path;
            state.request_launch_drive = items[choice].land_drive;
            state.launch_app_result.store(false);
            state.launch_app_done.store(false);
            state.request_launch_app.store(true);

            while (!state.launch_app_done.load() && !state.should_emu_quit.load()) {
                if (launch_ws_ok) {
                    launch_ws.pump();
                }
                SDL_Delay(30);
            }
            launched = state.launch_app_result.load();

            LOG_INFO(FRONTEND_CMDLINE, "  launch: took {} ms",
                SDL_GetTicks() - launch_start_ms);

            // 启动耗时写一行：下次看日志就知道「慢在哪一步、是不是只在第一次慢」
            LOG_INFO(FRONTEND_CMDLINE, "Launch of 0x{:08X} \"{}\" took {} ms (ok={})",
                items[choice].uid, items[choice].name, SDL_GetTicks() - launch_start_ms,
                launched ? "yes" : "no");

            if (launched) {
                // 记下本次会话起点（时长在下次回到主界面时结账）
                switch_play_stats_begin(items[choice].uid);

                // 继续复用同一个等待画面直到应用产出第一帧，避免二次切屏闪烁与计时重置
                if (launch_ws_ok) {
                    launch_ws.set_subtitle("正在初始化画面，请稍候...");
                    while (!state.app_exited.load() && !state.should_emu_quit.load()) {
                        if (state.emu_frames.load(std::memory_order_relaxed) != frames_before) {
                            break;
                        }
                        if (SDL_GetTicks() - launch_start_ms > 20000) {
                            break;
                        }
                        launch_ws.pump();
                        SDL_Delay(16);
                    }
                    launch_ws.end();
                } else {
                    switch_wait_for_first_frame(state, items[choice].name);
                }
                return true;
            }

            if (launch_ws_ok) {
                launch_ws.end();
            }

            // 启动失败：提示一下再回主界面
            LOG_ERROR(FRONTEND_CMDLINE, "Failed to launch app UID 0x{:08X} ({})",
                items[choice].uid, items[choice].name);

            {
                eka2l1::sdl::switch_wait_screen notice;
                if (notice.begin(state, "启动失败", "该条目无法启动，请换一个应用")) {
                    for (int i = 0; i < 18; i++) {   // 约 1.5 秒
                        notice.pump();
                        SDL_Delay(80);
                    }

                    notice.end();
                }
            }
        }
    }
#endif

    static bool wizard_event_to_key(const SDL_Event &ev, SDL_Keycode &key) {
        if (ev.type == SDL_KEYDOWN && !ev.key.repeat) {
            key = ev.key.keysym.sym;
            return true;
        }

        return false;
    }

    static void remap_numeric_navigation_key(SDL_Keycode &key) {
        switch (key) {
        case SDLK_2:
        case SDLK_KP_2:
            key = SDLK_UP;
            break;
        case SDLK_4:
        case SDLK_KP_4:
            key = SDLK_LEFT;
            break;
        case SDLK_6:
        case SDLK_KP_6:
            key = SDLK_RIGHT;
            break;
        case SDLK_8:
        case SDLK_KP_8:
            key = SDLK_DOWN;
            break;
        default:
            break;
        }
    }

    static void remap_numeric_file_picker_key(SDL_Keycode &key) {
        switch (key) {
        case SDLK_1:
        case SDLK_KP_1:
            key = SDLK_PAGEUP;
            break;
        case SDLK_2:
        case SDLK_KP_2:
            key = SDLK_UP;
            break;
        case SDLK_3:
        case SDLK_KP_3:
            key = SDLK_PAGEDOWN;
            break;
        case SDLK_8:
        case SDLK_KP_8:
            key = SDLK_DOWN;
            break;
        default:
            break;
        }
    }

    static std::string wizard_default_start_dir(const std::string &selected_path = "") {
        if (!selected_path.empty()) {
            const std::string parent = wizard_parent_dir(selected_path);
            if (common::is_dir(parent))
                return parent;
        }
        if (common::is_dir("/storage"))
            return "/storage";
        if (common::is_dir("/roms"))
            return "/roms";
        if (common::is_dir("/rom"))
            return "/rom";
        return "/";
    }

    static bool path_has_any_extension_icase(const std::string &path, const std::vector<std::string> &exts) {
        if (exts.empty())
            return true;
        for (const std::string &ext : exts) {
            if (path_has_extension_icase(path, ext))
                return true;
        }
        return false;
    }

    static void refresh_launcher_registries(emulator_state &state) {
        // 分段计时：这一步在开机时占 6~7 秒，但到底是「包管理器加载注册表」
        // 还是「applist 扫描 rsc」占的，之前没有数据。分开打出来，
        // 下一轮才知道该缓存哪一半。
        const std::uint32_t begin_ms = SDL_GetTicks();

        manager::packages *pkgmngr = state.symsys->get_packages();
        if (pkgmngr) {
            pkgmngr->load_registries();
            pkgmngr->migrate_legacy_registries();
        }

        const std::uint32_t after_pkg_ms = SDL_GetTicks();

        kernel_system *kern = state.symsys->get_kernel_system();
        applist_server *svr = kern ? reinterpret_cast<applist_server *>(
            kern->get_by_name<service::server>(
                get_app_list_server_name_by_epocver(kern->get_epoc_version()))) : nullptr;
        if (svr) {
            svr->rescan_registries(state.symsys->get_io_system());
        }

        const std::uint32_t after_scan_ms = SDL_GetTicks();

        LOG_INFO(FRONTEND_CMDLINE,
            "Registries refresh: pkg={} ms, applist scan={} ms, total={} ms",
            after_pkg_ms - begin_ms, after_scan_ms - after_pkg_ms, after_scan_ms - begin_ms);

        // 同步扫描已经完成：后续收集列表可以直接用注册表（此时是权威数据），
        // 并把磁盘缓存刷新成最新。
        state.registry_scan_done.store(true);
    }

    static bool package_installed_file_matches_app(const package::object &pkg, apa_app_registry &reg) {
        const std::u16string app_path = reg.mandatory_info.app_path.to_std_string(nullptr);

        for (const package::file_description &desc : pkg.file_descriptions) {
            if (!reg.rsc_path.empty() && common::compare_ignore_case(desc.target, reg.rsc_path) == 0)
                return true;
            if (!reg.localised_info_rsc_path.empty() && common::compare_ignore_case(desc.target, reg.localised_info_rsc_path) == 0)
                return true;
            if (!app_path.empty() && common::compare_ignore_case(desc.target, app_path) == 0)
                return true;
        }

        return false;
    }

    static bool uninstall_app_from_launcher(emulator_state &state, apa_app_registry &reg,
            std::string &status_msg, Uint32 &status_until_ms) {
        if (reg.land_drive == drive_z) {
            status_msg = "ROM applications cannot be deleted.";
            status_until_ms = SDL_GetTicks() + 5000;
            return false;
        }

        manager::packages *pkgmngr = state.symsys->get_packages();
        if (!pkgmngr) {
            status_msg = "Package manager is unavailable.";
            status_until_ms = SDL_GetTicks() + 5000;
            return false;
        }

        package::object *pkg = pkgmngr->package(reg.mandatory_info.uid);
        if (!pkg) {
            for (auto it = pkgmngr->begin(); it != pkgmngr->end(); ++it) {
                if (package_installed_file_matches_app(it->second, reg)) {
                    pkg = &it->second;
                    break;
                }
            }
        }

        if (!pkg) {
            status_msg = "Unable to find installed package for this app.";
            status_until_ms = SDL_GetTicks() + 6000;
            return false;
        }

        if (pkg->is_preinstalled() && !pkg->deletable_preinstalled) {
            status_msg = "This preinstalled package cannot be deleted.";
            status_until_ms = SDL_GetTicks() + 6000;
            return false;
        }

        if (!pkgmngr->uninstall_package(*pkg)) {
            status_msg = "Failed to delete application package.";
            status_until_ms = SDL_GetTicks() + 6000;
            return false;
        }

        // 卸载后：交给后台重扫（不阻塞界面），扫完主界面按代号自动刷新
        switch_invalidate_app_cache();
        state.request_registry_scan.store(true);

        status_msg = "Application deleted.";
        status_until_ms = SDL_GetTicks() + 4000;
        return true;
    }

    static bool show_file_picker(SDL_Window *win, SDL_Renderer *renderer, TTF_Font *font_title,
            TTF_Font *font_body, const char *title, const std::vector<std::string> &allowed_exts,
            std::string &selected_path, const bool numeric_navigation = false) {
        std::string browse_cwd = wizard_default_start_dir(selected_path);
        std::vector<wizard_dirent> listing;
        wizard_load_listing(browse_cwd, listing);
        int sel = 0;
        int scroll = 0;
        int win_w = 0, win_h = 0;
        std::string picker_status;
        Uint32 picker_status_until = 0;

        const SDL_Color color_bg = { 30, 30, 42, 255 };
        const SDL_Color color_title = { 120, 200, 255, 255 };
        const SDL_Color color_label = { 200, 200, 200, 255 };
        const SDL_Color color_sel = { 80, 120, 200, 255 };
        const SDL_Color color_dir = { 180, 220, 255, 255 };
        const SDL_Color color_file = { 220, 220, 220, 255 };
        const SDL_Color color_hint = { 150, 150, 170, 255 };
        const SDL_Color color_err = { 255, 100, 100, 255 };

        bool picking = true;
        while (picking) {
            if (listing.empty()) {
                sel = 0;
                scroll = 0;
            } else {
                if (sel < 0)
                    sel = 0;
                if (sel >= static_cast<int>(listing.size()))
                    sel = static_cast<int>(listing.size()) - 1;
            }

            SDL_Event ev;
            while (SDL_PollEvent(&ev)) {
                if (ev.type == SDL_QUIT)
                    return false;

                SDL_Keycode key = SDLK_UNKNOWN;
                if (!wizard_event_to_key(ev, key))
                    continue;
                if (numeric_navigation)
                    remap_numeric_file_picker_key(key);

                if (key == SDLK_ESCAPE)
                    return false;

                if (key == SDLK_BACKSPACE || key == SDLK_LEFT) {
                    browse_cwd = wizard_parent_dir(browse_cwd);
                    wizard_load_listing(browse_cwd, listing);
                    sel = 0;
                    scroll = 0;
                    continue;
                }

                if (key == SDLK_UP) {
                    if (sel > 0)
                        sel--;
                    continue;
                }
                if (key == SDLK_DOWN) {
                    if (!listing.empty() && sel < static_cast<int>(listing.size()) - 1)
                        sel++;
                    continue;
                }
                if (key == SDLK_PAGEUP) {
                    sel = std::max(0, sel - 10);
                    continue;
                }
                if (key == SDLK_PAGEDOWN) {
                    if (!listing.empty())
                        sel = std::min(static_cast<int>(listing.size()) - 1, sel + 10);
                    continue;
                }

                if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                    if (listing.empty() || sel < 0 || sel >= static_cast<int>(listing.size()))
                        continue;

                    const wizard_dirent &ent = listing[static_cast<std::size_t>(sel)];
                    const std::string full = wizard_join(browse_cwd, ent.name);
                    if (ent.is_dir || common::is_dir(full)) {
                        browse_cwd = (ent.name == "..") ? wizard_parent_dir(browse_cwd) : wizard_normalize_dir(full);
                        wizard_load_listing(browse_cwd, listing);
                        sel = 0;
                        scroll = 0;
                        continue;
                    }

                    if (!path_has_any_extension_icase(full, allowed_exts)) {
                        picker_status = "Selected file extension is not supported.";
                        picker_status_until = SDL_GetTicks() + 4000;
                        continue;
                    }

                    selected_path = full;
                    return true;
                }
            }

            SDL_GetWindowSize(win, &win_w, &win_h);
            const int margin = std::max(16, win_w / 48);
            const int line_skip = TTF_FontLineSkip(font_body) + 4;
            int y = margin;

            const int header_used = TTF_FontLineSkip(font_title) + line_skip * 3 + margin;
            const int footer_used = line_skip * 3 + margin;
            const int list_area_h = std::max(line_skip * 4, win_h - header_used - footer_used);
            const int list_rows = std::max(1, list_area_h / line_skip);

            if (!listing.empty()) {
                while (sel >= scroll + list_rows)
                    scroll++;
                while (sel < scroll)
                    scroll--;
            } else {
                scroll = 0;
            }

            SDL_SetRenderDrawColor(renderer, color_bg.r, color_bg.g, color_bg.b, 255);
            SDL_RenderClear(renderer);

            draw_text_centered(renderer, font_title, title, win_w / 2, y, color_title);
            y += TTF_FontLineSkip(font_title) + 8;

            std::string cwd_show = fit_utf8_line_to_width(font_body, browse_cwd, win_w - 2 * margin);
            draw_text(renderer, font_body, std::string("Folder: ") + cwd_show, margin, y, color_label);
            y += line_skip + 8;

            const int list_top = y;
            for (int r = 0; r < list_rows && scroll + r < static_cast<int>(listing.size()); r++) {
                const int idx = scroll + r;
                const wizard_dirent &ent = listing[static_cast<std::size_t>(idx)];
                const bool is_sel = (idx == sel);
                if (is_sel) {
                    SDL_Rect hi = { margin - 4, y - 2, win_w - 2 * margin + 8, line_skip + 2 };
                    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
                    SDL_SetRenderDrawColor(renderer, color_sel.r, color_sel.g, color_sel.b, 120);
                    SDL_RenderFillRect(renderer, &hi);
                    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
                }
                std::string line = (ent.is_dir ? std::string("[+] ") : std::string("    ")) + ent.name;
                line = fit_utf8_line_to_width(font_body, line, win_w - 2 * margin - 8);
                draw_text(renderer, font_body, line, margin, y, ent.is_dir ? color_dir : color_file);
                y += line_skip;
            }

            y = list_top + list_area_h + 8;
            draw_text_centered(renderer, font_body,
                numeric_navigation
                    ? "Up/Down/2/8: move   1/3: page   Enter: open/select   Left/Backspace: parent   Esc: back"
                    : "Up/Down: move   Enter: open folder or select file   Left/Backspace: parent   Esc: back",
                win_w / 2, y, color_hint);

            if (!picker_status.empty() && SDL_GetTicks() < picker_status_until) {
                y += line_skip;
                draw_text_centered(renderer, font_body, picker_status, win_w / 2, y, color_err);
            } else if (!picker_status.empty() && SDL_GetTicks() >= picker_status_until) {
                picker_status.clear();
            }

            SDL_RenderPresent(renderer);
            SDL_Delay(16);
        }

        return false;
    }

    static bool apply_device_selection(emulator_state &state, const int index) {
        device_manager *dvcmngr = state.symsys->get_device_manager();
        if (index < 0 || index >= static_cast<int>(dvcmngr->total())) {
            return false;
        }

        if (state.conf.device != index) {
            state.conf.device = index;
            state.conf.serialize(false);
        }

        return state.symsys->set_device(static_cast<std::uint8_t>(index));
    }

    bool show_device_setup_wizard(emulator_state &state);

    bool show_device_selector(emulator_state &state) {
        device_manager *dvcmngr = state.symsys->get_device_manager();
        if (dvcmngr->total() <= 1) {
            return true;
        }

        if (TTF_Init() != 0) {
            LOG_ERROR(FRONTEND_CMDLINE, "TTF_Init failed for device selector: {}", TTF_GetError());
            return false;
        }

        SDL_Window *win = SDL_CreateWindow("EKA2L1 — Select device",
            SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
            800, 600, SDL_WINDOW_SHOWN | SDL_WINDOW_FULLSCREEN_DESKTOP);
        if (!win) {
            LOG_ERROR(FRONTEND_CMDLINE, "SDL_CreateWindow failed: {}", SDL_GetError());
            TTF_Quit();
            return false;
        }

        SDL_Renderer *renderer = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
        if (!renderer) {
            SDL_DestroyWindow(win);
            TTF_Quit();
            return false;
        }

        SDL_RaiseWindow(win);
        SDL_ShowWindow(win);

        int win_w, win_h;
        SDL_GetWindowSize(win, &win_w, &win_h);

        const int title_size = std::max(22, win_h / 28);
        const int body_size = std::max(16, win_h / 38);
        TTF_Font *font_title = load_launcher_font(title_size);
        TTF_Font *font_body = load_launcher_font(body_size);
        if (!font_title || !font_body) {
            if (font_title)
                TTF_CloseFont(font_title);
            if (font_body)
                TTF_CloseFont(font_body);
            SDL_DestroyRenderer(renderer);
            SDL_DestroyWindow(win);
            TTF_Quit();
            return false;
        }

        const SDL_Color color_bg = { 30, 30, 42, 255 };
        const SDL_Color color_title = { 120, 200, 255, 255 };
        const SDL_Color color_label = { 200, 200, 200, 255 };
        const SDL_Color color_sel = { 80, 120, 200, 255 };
        const SDL_Color color_file = { 220, 220, 220, 255 };
        const SDL_Color color_hint = { 150, 150, 170, 255 };
        const SDL_Color color_err = { 255, 100, 100, 255 };
        const SDL_Color color_ok = { 100, 255, 140, 255 };
        const SDL_Color color_add = { 180, 220, 255, 255 };

        auto cleanup = [&]() {
            TTF_CloseFont(font_title);
            TTF_CloseFont(font_body);
            SDL_DestroyRenderer(renderer);
            SDL_DestroyWindow(win);
            TTF_Quit();
        };

        int selected = state.conf.device;
        if (selected < 0 || selected >= static_cast<int>(dvcmngr->total())) {
            selected = 0;
        }

        int scroll = 0;
        std::string status_msg;
        Uint32 status_until_ms = 0;
        bool running = true;
        bool accepted = false;

        while (running) {
            const int item_count = static_cast<int>(dvcmngr->total()) + 1;
            if (selected < 0) {
                selected = 0;
            }
            if (selected >= item_count) {
                selected = item_count - 1;
            }

            SDL_Event ev;
            while (SDL_PollEvent(&ev)) {
                if (ev.type == SDL_QUIT) {
                    running = false;
                    break;
                }

                SDL_Keycode key = SDLK_UNKNOWN;
                if (!wizard_event_to_key(ev, key)) {
                    continue;
                }
                remap_numeric_navigation_key(key);

                if (key == SDLK_ESCAPE) {
                    running = false;
                    break;
                }

                if (key == SDLK_UP) {
                    if (selected > 0) {
                        selected--;
                    }
                    continue;
                }

                if (key == SDLK_DOWN) {
                    if (selected < item_count - 1) {
                        selected++;
                    }
                    continue;
                }

                if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                    if (selected < static_cast<int>(dvcmngr->total())) {
                        if (selected == state.conf.device &&
                            dvcmngr->get_current_index() == selected) {
                            accepted = true;
                            running = false;
                        } else if (apply_device_selection(state, selected)) {
                            accepted = true;
                            running = false;
                        } else {
                            status_msg = "Failed to switch device.";
                            status_until_ms = SDL_GetTicks() + 5000;
                        }
                    } else if (show_device_setup_wizard(state)) {
                        const int new_idx = static_cast<int>(dvcmngr->total()) - 1;
                        if (new_idx >= 0 && apply_device_selection(state, new_idx)) {
                            accepted = true;
                            running = false;
                        } else {
                            status_msg = "Device installed but failed to activate.";
                            status_until_ms = SDL_GetTicks() + 5000;
                        }
                    }
                    continue;
                }
            }

            SDL_GetWindowSize(win, &win_w, &win_h);
            const int margin = std::max(24, win_w / 40);
            const int line_skip = TTF_FontLineSkip(font_body) + 8;
            const int row_h = line_skip + 10;
            const int list_top = margin + TTF_FontLineSkip(font_title) + line_skip * 3;
            const int list_bottom = win_h - margin - line_skip * 3;
            const int rows_visible = std::max(1, (list_bottom - list_top) / row_h);

            if (selected < scroll) {
                scroll = selected;
            }
            if (selected >= scroll + rows_visible) {
                scroll = selected - rows_visible + 1;
            }

            int y = margin;
            SDL_SetRenderDrawColor(renderer, color_bg.r, color_bg.g, color_bg.b, 255);
            SDL_RenderClear(renderer);

            draw_text_centered(renderer, font_title, "Select Symbian device", win_w / 2, y, color_title);
            y += TTF_FontLineSkip(font_title) + 12;
            draw_text_centered(renderer, font_body,
                "Multiple firmwares are installed. Choose one to use, or add another.",
                win_w / 2, y, color_hint);
            y += line_skip * 2;

            auto &devices = dvcmngr->get_devices();
            for (int row = 0; row < rows_visible; ++row) {
                const int item = scroll + row;
                if (item >= item_count) {
                    break;
                }

                const int row_y = list_top + row * row_h;
                const bool focused = (item == selected);
                SDL_Rect bg = { margin, row_y - 4, win_w - 2 * margin, row_h };
                SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
                SDL_SetRenderDrawColor(renderer, focused ? color_sel.r : 45, focused ? color_sel.g : 45,
                    focused ? color_sel.b : 58, focused ? 170 : 180);
                SDL_RenderFillRect(renderer, &bg);
                SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);

                std::string line;
                SDL_Color text_color = color_file;
                if (item < static_cast<int>(devices.size())) {
                    const auto &dvc = devices[static_cast<std::size_t>(item)];
                    line = dvc.model + " (" + dvc.firmware_code + ")";
                    if (item == state.conf.device) {
                        line += "  [last used]";
                    }
                } else {
                    line = "+ Add new device";
                    text_color = color_add;
                }

                line = fit_utf8_line_to_width(font_body, line, win_w - 2 * margin - 16);
                draw_text(renderer, font_body, line, margin + 12, row_y, focused ? color_label : text_color);
            }

            y = list_bottom + 8;
            draw_text_centered(renderer, font_body,
                "Arrows/2468: navigate   Enter: select or add device   Esc: exit",
                win_w / 2, y, color_hint);

            if (!status_msg.empty() && SDL_GetTicks() < status_until_ms) {
                y += line_skip;
                draw_text_centered(renderer, font_body,
                    fit_utf8_line_to_width(font_body, status_msg, win_w - 2 * margin),
                    win_w / 2, y, color_err);
            } else if (!status_msg.empty() && SDL_GetTicks() >= status_until_ms) {
                status_msg.clear();
            }

            SDL_RenderPresent(renderer);
            SDL_Delay(16);
        }

        cleanup();
        return accepted;
    }

    // First-launch menu: main form with two "..." file selectors, then Install.
    bool show_device_setup_wizard(emulator_state &state) {
        if (TTF_Init() != 0) {
            LOG_ERROR(FRONTEND_CMDLINE, "TTF_Init failed for device wizard: {}", TTF_GetError());
            return false;
        }

        SDL_Window *win = SDL_CreateWindow("EKA2L1 — Install device",
            SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
            800, 600, SDL_WINDOW_SHOWN | SDL_WINDOW_FULLSCREEN_DESKTOP);
        if (!win) {
            LOG_ERROR(FRONTEND_CMDLINE, "SDL_CreateWindow failed: {}", SDL_GetError());
            TTF_Quit();
            return false;
        }

        SDL_Renderer *renderer = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
        if (!renderer) {
            SDL_DestroyWindow(win);
            TTF_Quit();
            return false;
        }

        SDL_RaiseWindow(win);
        SDL_ShowWindow(win);

        int win_w, win_h;
        SDL_GetWindowSize(win, &win_w, &win_h);

        const int title_size = std::max(22, win_h / 28);
        const int body_size = std::max(16, win_h / 38);
        TTF_Font *font_title = load_launcher_font(title_size);
        TTF_Font *font_body = load_launcher_font(body_size);
        if (!font_title || !font_body) {
            if (font_title)
                TTF_CloseFont(font_title);
            if (font_body)
                TTF_CloseFont(font_body);
            SDL_DestroyRenderer(renderer);
            SDL_DestroyWindow(win);
            TTF_Quit();
            return false;
        }

        std::string rom_path;
        std::string rpkg_path;
        int selected_control = 0;
        std::string status_msg;
        Uint32 status_until_ms = 0;

        const SDL_Color color_bg = { 30, 30, 42, 255 };
        const SDL_Color color_title = { 120, 200, 255, 255 };
        const SDL_Color color_label = { 200, 200, 200, 255 };
        const SDL_Color color_sel = { 80, 120, 200, 255 };
        const SDL_Color color_dir = { 180, 220, 255, 255 };
        const SDL_Color color_file = { 220, 220, 220, 255 };
        const SDL_Color color_hint = { 150, 150, 170, 255 };
        const SDL_Color color_err = { 255, 100, 100, 255 };
        const SDL_Color color_ok = { 100, 255, 140, 255 };
        const SDL_Color color_exit = { 255, 120, 120, 255 };
        const SDL_Color color_disabled = { 90, 90, 100, 255 };

        auto cleanup = [&]() {
            TTF_CloseFont(font_title);
            TTF_CloseFont(font_body);
            SDL_DestroyRenderer(renderer);
            SDL_DestroyWindow(win);
            TTF_Quit();
        };

        bool running = true;

        while (running) {
            if (selected_control < 0)
                selected_control = 0;
            if (selected_control > 3)
                selected_control = 3;

            SDL_Event ev;
            while (SDL_PollEvent(&ev)) {
                if (ev.type == SDL_QUIT) {
                    running = false;
                    break;
                }

                SDL_Keycode key = SDLK_UNKNOWN;
                if (!wizard_event_to_key(ev, key))
                    continue;
                remap_numeric_navigation_key(key);

                if (key == SDLK_ESCAPE) {
                    running = false;
                    break;
                }

                const SDL_Keymod mod = SDL_GetModState();
                const bool ctrl = (mod & KMOD_CTRL) != 0;
                if (ctrl && key == SDLK_v) {
                    char *clip = SDL_GetClipboardText();
                    if (clip) {
                        const std::string p(clip);
                        SDL_free(clip);
                        if (selected_control == 0 && common::exists(p) && !common::is_dir(p))
                            rom_path = p;
                        else if (selected_control == 1 && path_has_extension_icase(p, ".rpkg") && common::exists(p))
                            rpkg_path = p;
                    }
                    continue;
                }

                if (key == SDLK_UP || key == SDLK_LEFT) {
                    if (selected_control > 0)
                        selected_control--;
                    continue;
                }

                if (key == SDLK_DOWN || key == SDLK_RIGHT || key == SDLK_TAB) {
                    if (selected_control < 3)
                        selected_control++;
                    continue;
                }

                if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                    if (selected_control == 0) {
                        if (show_file_picker(win, renderer, font_title, font_body, "Select ROM file", {}, rom_path, true)) {
                            status_msg = "ROM selected.";
                            status_until_ms = SDL_GetTicks() + 3000;
                            selected_control = 1;
                        }
                    } else if (selected_control == 1) {
                        if (show_file_picker(win, renderer, font_title, font_body, "Select RPKG file", { ".rpkg" }, rpkg_path, true)) {
                            status_msg = "RPKG selected.";
                            status_until_ms = SDL_GetTicks() + 3000;
                            selected_control = 2;
                        }
                    } else if (selected_control == 2) {
                        if (wizard_try_install(state, rpkg_path, rom_path, status_msg, status_until_ms)) {
                            cleanup();
                            return true;
                        }
                    } else {
                        running = false;
                        break;
                    }
                }
            }

            SDL_GetWindowSize(win, &win_w, &win_h);
            const int margin = std::max(24, win_w / 40);
            const int line_skip = TTF_FontLineSkip(font_body) + 8;
            int y = margin;

            SDL_SetRenderDrawColor(renderer, color_bg.r, color_bg.g, color_bg.b, 255);
            SDL_RenderClear(renderer);

            draw_text_centered(renderer, font_title, "Install Symbian device", win_w / 2, y, color_title);
            y += TTF_FontLineSkip(font_title) + 18;
            draw_text_centered(renderer, font_body,
                "Select ROM and RPKG files before installing. Esc exits if you do not want to install.",
                win_w / 2, y, color_hint);
            y += line_skip * 2;

            const int row_h = line_skip + 12;
            const int button_w = std::max(70, win_w / 10);
            const int label_w = std::max(90, win_w / 8);
            const int value_x = margin + label_w;
            const int ellipsis_x = win_w - margin - button_w;
            const int value_w = ellipsis_x - value_x - 12;

            auto draw_selector_row = [&](int idx, const char *label, const std::string &path, int row_y) {
                const bool focused = (selected_control == idx);
                SDL_Rect row = { margin, row_y - 4, win_w - 2 * margin, row_h };
                SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
                SDL_SetRenderDrawColor(renderer, focused ? color_sel.r : 45, focused ? color_sel.g : 45,
                    focused ? color_sel.b : 58, focused ? 150 : 180);
                SDL_RenderFillRect(renderer, &row);
                SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);

                draw_text(renderer, font_body, label, margin + 10, row_y, color_label);
                const std::string shown = path.empty() ? "(not selected)" : fit_utf8_line_to_width(font_body, path, value_w);
                draw_text(renderer, font_body, shown, value_x, row_y, path.empty() ? color_hint : color_file);

                SDL_Rect button = { ellipsis_x, row_y - 2, button_w, row_h - 4 };
                SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
                SDL_SetRenderDrawColor(renderer, focused ? 90 : 65, focused ? 140 : 65, focused ? 220 : 80, 220);
                SDL_RenderFillRect(renderer, &button);
                SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
                SDL_SetRenderDrawColor(renderer, 145, 145, 170, 255);
                SDL_RenderDrawRect(renderer, &button);
                draw_text_centered(renderer, font_body, "...", ellipsis_x + button_w / 2, row_y, color_file);
            };

            draw_selector_row(0, "ROM:", rom_path, y);
            y += row_h + 10;
            draw_selector_row(1, "RPKG:", rpkg_path, y);
            y += row_h + 24;

            const int button_h = line_skip + 8;
            const int button_y = y;
            const int action_w = std::min(180, (win_w - 3 * margin) / 2);
            const int install_x = (win_w - (action_w * 2 + margin)) / 2;
            const int exit_x = install_x + action_w + margin;

            auto draw_button = [&](const char *text, int x, bool focused, bool enabled,
                    SDL_Color base, SDL_Color focused_base, SDL_Color text_color) {
                SDL_Rect rect = { x, button_y, action_w, button_h };
                SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
                if (!enabled) {
                    SDL_SetRenderDrawColor(renderer, 55, 55, 70, 200);
                } else if (focused) {
                    SDL_SetRenderDrawColor(renderer, focused_base.r, focused_base.g, focused_base.b, 235);
                } else {
                    SDL_SetRenderDrawColor(renderer, base.r, base.g, base.b, 220);
                }
                SDL_RenderFillRect(renderer, &rect);
                SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);

                if (focused && enabled)
                    SDL_SetRenderDrawColor(renderer, 255, 255, 255, 255);
                else
                    SDL_SetRenderDrawColor(renderer, 140, 140, 160, 255);
                SDL_RenderDrawRect(renderer, &rect);
                draw_text_centered(renderer, font_body, text, x + action_w / 2,
                    button_y + 4, enabled ? text_color : color_disabled);
            };

            const bool can_install = !rpkg_path.empty() && !rom_path.empty();
            draw_button("Install", install_x, selected_control == 2, can_install,
                { 25, 110, 45, 255 }, { 40, 190, 75, 255 }, color_ok);
            draw_button("Exit", exit_x, selected_control == 3, true,
                { 115, 35, 35, 255 }, { 210, 55, 55, 255 }, color_exit);

            y += button_h + 8;
            draw_text_centered(renderer, font_body,
                "Arrows/2468: navigate   Enter: choose or confirm",
                win_w / 2, y, color_hint);
            y += line_skip;
            draw_text_centered(renderer, font_body,
                "Inside file picker: Enter opens folders/selects files, Left/Backspace goes up, Esc goes back",
                win_w / 2, y, color_hint);

            if (!status_msg.empty() && SDL_GetTicks() < status_until_ms) {
                y += line_skip;
                std::string err_fit = fit_utf8_line_to_width(font_body, status_msg, win_w - 2 * margin);
                draw_text_centered(renderer, font_body, err_fit, win_w / 2, y, color_err);
            } else if (!status_msg.empty() && SDL_GetTicks() >= status_until_ms) {
                status_msg.clear();
            }

            SDL_RenderPresent(renderer);
            SDL_Delay(16);
        }

        cleanup();
        return false;
    }

    static bool install_sis_from_launcher(emulator_state &state, const std::string &sis_path,
            std::string &status_msg, Uint32 &status_until_ms) {
        if (!common::exists(sis_path) || common::is_dir(sis_path)) {
            status_msg = "SIS/SISX file not found.";
            status_until_ms = SDL_GetTicks() + 5000;
            return false;
        }

        if (!path_has_any_extension_icase(sis_path, { ".sis", ".sisx" })) {
            status_msg = "Please select a .sis or .sisx file.";
            status_until_ms = SDL_GetTicks() + 5000;
            return false;
        }

        const int result = state.symsys->install_package(common::utf8_to_ucs2(sis_path), drive_e);
        if (result != 0) {
            status_msg = "SIS installation failed (error " + std::to_string(result) + ").";
            status_until_ms = SDL_GetTicks() + 8000;
            return false;
        }

        // 装完应用：后台重扫（不阻塞界面），列表在几秒后自动补上新应用
        switch_invalidate_app_cache();
        state.request_registry_scan.store(true);

        status_msg = "SIS package installed successfully.";
        status_until_ms = SDL_GetTicks() + 5000;
        return true;
    }

    static bool show_sis_install_dialog(emulator_state &state, SDL_Window *win, SDL_Renderer *renderer,
            TTF_Font *font_title, TTF_Font *font_body) {
        int selected_control = 0;
        std::string sis_path;
        std::string status_msg;
        Uint32 status_until_ms = 0;
        int win_w = 0, win_h = 0;

        const SDL_Color color_bg = { 30, 30, 42, 255 };
        const SDL_Color color_title = { 120, 200, 255, 255 };
        const SDL_Color color_label = { 200, 200, 200, 255 };
        const SDL_Color color_sel = { 80, 120, 200, 255 };
        const SDL_Color color_file = { 220, 220, 220, 255 };
        const SDL_Color color_hint = { 150, 150, 170, 255 };
        const SDL_Color color_err = { 255, 100, 100, 255 };
        const SDL_Color color_ok = { 100, 255, 140, 255 };
        const SDL_Color color_exit = { 255, 120, 120, 255 };
        const SDL_Color color_disabled = { 90, 90, 100, 255 };

        bool running = true;
        bool installed_any = false;
        while (running) {
            if (selected_control < 0)
                selected_control = 0;
            if (selected_control > 3)
                selected_control = 3;

            SDL_Event ev;
            while (SDL_PollEvent(&ev)) {
                if (ev.type == SDL_QUIT)
                    return false;

                SDL_Keycode key = SDLK_UNKNOWN;
                if (!wizard_event_to_key(ev, key))
                    continue;

                if (key == SDLK_ESCAPE)
                    return installed_any;

                if (key == SDLK_UP || key == SDLK_LEFT) {
                    if (selected_control > 0)
                        selected_control--;
                    continue;
                }

                if (key == SDLK_DOWN || key == SDLK_RIGHT || key == SDLK_TAB) {
                    if (selected_control < 3)
                        selected_control++;
                    continue;
                }

                const SDL_Keymod mod = SDL_GetModState();
                if ((mod & KMOD_CTRL) && key == SDLK_v) {
                    char *clip = SDL_GetClipboardText();
                    if (clip) {
                        const std::string p(clip);
                        SDL_free(clip);
                        if (path_has_any_extension_icase(p, { ".sis", ".sisx" }) && common::exists(p) && !common::is_dir(p))
                            sis_path = p;
                    }
                    continue;
                }

                if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                    if (selected_control == 0) {
                        if (show_file_picker(win, renderer, font_title, font_body,
                                "Select SIS/SISX file", { ".sis", ".sisx" }, sis_path, true)) {
                            status_msg = "SIS/SISX selected.";
                            status_until_ms = SDL_GetTicks() + 3000;
                            selected_control = 1;
                        }
                    } else if (selected_control == 1) {
                        if (install_sis_from_launcher(state, sis_path, status_msg, status_until_ms)) {
                            installed_any = true;
                            sis_path.clear();
                            selected_control = 0;
                        }
                    } else {
                        return installed_any;
                    }
                }
            }

            SDL_GetWindowSize(win, &win_w, &win_h);
            const int margin = std::max(24, win_w / 40);
            const int line_skip = TTF_FontLineSkip(font_body) + 8;
            int y = margin;

            SDL_SetRenderDrawColor(renderer, color_bg.r, color_bg.g, color_bg.b, 255);
            SDL_RenderClear(renderer);

            draw_text_centered(renderer, font_title, "Install SIS/SISX package", win_w / 2, y, color_title);
            y += TTF_FontLineSkip(font_title) + 18;
            draw_text_centered(renderer, font_body,
                "Select a .sis or .sisx package, then choose Install.",
                win_w / 2, y, color_hint);
            y += line_skip * 2;

            const int row_h = line_skip + 12;
            const int browse_w = std::max(70, win_w / 10);
            const int label_w = std::max(110, win_w / 7);
            const int value_x = margin + label_w;
            const int browse_x = win_w - margin - browse_w;
            const int value_w = browse_x - value_x - 12;

            SDL_Rect row = { margin, y - 4, win_w - 2 * margin, row_h };
            SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
            SDL_SetRenderDrawColor(renderer, selected_control == 0 ? color_sel.r : 45,
                selected_control == 0 ? color_sel.g : 45,
                selected_control == 0 ? color_sel.b : 58,
                selected_control == 0 ? 150 : 180);
            SDL_RenderFillRect(renderer, &row);
            SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);

            draw_text(renderer, font_body, "SIS/SISX:", margin + 10, y, color_label);
            const std::string shown = sis_path.empty() ? "(not selected)" : fit_utf8_line_to_width(font_body, sis_path, value_w);
            draw_text(renderer, font_body, shown, value_x, y, sis_path.empty() ? color_hint : color_file);

            SDL_Rect browse_button = { browse_x, y - 2, browse_w, row_h - 4 };
            SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
            SDL_SetRenderDrawColor(renderer, selected_control == 0 ? 90 : 65,
                selected_control == 0 ? 140 : 65,
                selected_control == 0 ? 220 : 80, 220);
            SDL_RenderFillRect(renderer, &browse_button);
            SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
            SDL_SetRenderDrawColor(renderer, 145, 145, 170, 255);
            SDL_RenderDrawRect(renderer, &browse_button);
            draw_text_centered(renderer, font_body, "...", browse_x + browse_w / 2, y, color_file);

            y += row_h + 24;

            const int button_h = line_skip + 8;
            const int action_w = std::min(180, (win_w - 3 * margin) / 2);
            const int install_x = (win_w - (action_w * 2 + margin)) / 2;
            const int exit_x = install_x + action_w + margin;
            const int button_y = y;

            auto draw_button = [&](const char *text, int x, bool focused, bool enabled,
                    SDL_Color base, SDL_Color focused_base, SDL_Color text_color) {
                SDL_Rect rect = { x, button_y, action_w, button_h };
                SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
                if (!enabled) {
                    SDL_SetRenderDrawColor(renderer, 55, 55, 70, 200);
                } else if (focused) {
                    SDL_SetRenderDrawColor(renderer, focused_base.r, focused_base.g, focused_base.b, 235);
                } else {
                    SDL_SetRenderDrawColor(renderer, base.r, base.g, base.b, 220);
                }
                SDL_RenderFillRect(renderer, &rect);
                SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);

                SDL_SetRenderDrawColor(renderer, focused && enabled ? 255 : 140,
                    focused && enabled ? 255 : 140,
                    focused && enabled ? 255 : 160, 255);
                SDL_RenderDrawRect(renderer, &rect);
                draw_text_centered(renderer, font_body, text, x + action_w / 2,
                    button_y + 4, enabled ? text_color : color_disabled);
            };

            const bool can_install = !sis_path.empty();
            draw_button("Install", install_x, selected_control == 1, can_install,
                { 25, 110, 45, 255 }, { 40, 190, 75, 255 }, color_ok);
            draw_button("Exit", exit_x, selected_control == 2, true,
                { 115, 35, 35, 255 }, { 210, 55, 55, 255 }, color_exit);

            y += button_h + 8;
            draw_text_centered(renderer, font_body,
                "Up/Down/Left/Right: navigate   Enter: choose or confirm   Esc: back",
                win_w / 2, y, color_hint);

            if (!status_msg.empty() && SDL_GetTicks() < status_until_ms) {
                y += line_skip;
                std::string msg_fit = fit_utf8_line_to_width(font_body, status_msg, win_w - 2 * margin);
                draw_text_centered(renderer, font_body, msg_fit, win_w / 2, y,
                    status_msg.find("successfully") != std::string::npos ? color_ok : color_err);
            } else if (!status_msg.empty() && SDL_GetTicks() >= status_until_ms) {
                status_msg.clear();
            }

            SDL_RenderPresent(renderer);
            SDL_Delay(16);
        }

        return installed_any;
    }

    static bool show_delete_app_dialog(emulator_state &state, SDL_Window *win, SDL_Renderer *renderer,
            TTF_Font *font_title, TTF_Font *font_body, apa_app_registry &reg, const std::string &app_name) {
        int selected_control = 1;
        std::string status_msg;
        Uint32 status_until_ms = 0;
        int win_w = 0, win_h = 0;

        const SDL_Color color_bg = { 30, 30, 42, 255 };
        const SDL_Color color_title = { 255, 160, 120, 255 };
        const SDL_Color color_text = { 220, 220, 230, 255 };
        const SDL_Color color_hint = { 150, 150, 170, 255 };
        const SDL_Color color_err = { 255, 100, 100, 255 };
        const SDL_Color color_ok = { 100, 255, 140, 255 };
        const SDL_Color color_disabled = { 90, 90, 100, 255 };

        while (true) {
            SDL_Event ev;
            while (SDL_PollEvent(&ev)) {
                if (ev.type == SDL_QUIT)
                    return false;

                SDL_Keycode key = SDLK_UNKNOWN;
                if (!wizard_event_to_key(ev, key))
                    continue;

                if (key == SDLK_ESCAPE)
                    return false;

                if (key == SDLK_LEFT || key == SDLK_RIGHT || key == SDLK_UP || key == SDLK_DOWN || key == SDLK_TAB) {
                    selected_control = selected_control == 0 ? 1 : 0;
                    continue;
                }

                if (key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_SPACE) {
                    if (selected_control == 0) {
                        if (uninstall_app_from_launcher(state, reg, status_msg, status_until_ms))
                            return true;
                    } else {
                        return false;
                    }
                }
            }

            SDL_GetWindowSize(win, &win_w, &win_h);
            const int margin = std::max(24, win_w / 40);
            const int line_skip = TTF_FontLineSkip(font_body) + 8;
            int y = margin;

            SDL_SetRenderDrawColor(renderer, color_bg.r, color_bg.g, color_bg.b, 255);
            SDL_RenderClear(renderer);

            draw_text_centered(renderer, font_title, "Delete application?", win_w / 2, y, color_title);
            y += TTF_FontLineSkip(font_title) + 18;

            const std::string shown_name = fit_utf8_line_to_width(font_body, app_name, win_w - 2 * margin);
            draw_text_centered(renderer, font_body, shown_name, win_w / 2, y, color_text);
            y += line_skip;
            draw_text_centered(renderer, font_body,
                "This will uninstall the selected package and remove its installed files.",
                win_w / 2, y, color_hint);
            y += line_skip * 2;

            const int button_h = line_skip + 8;
            const int action_w = std::min(190, (win_w - 3 * margin) / 2);
            const int delete_x = (win_w - (action_w * 2 + margin)) / 2;
            const int cancel_x = delete_x + action_w + margin;
            const int button_y = y;

            auto draw_button = [&](const char *text, int x, bool focused, bool enabled,
                    SDL_Color base, SDL_Color focused_base, SDL_Color text_color) {
                SDL_Rect rect = { x, button_y, action_w, button_h };
                SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
                if (!enabled) {
                    SDL_SetRenderDrawColor(renderer, 55, 55, 70, 200);
                } else if (focused) {
                    SDL_SetRenderDrawColor(renderer, focused_base.r, focused_base.g, focused_base.b, 235);
                } else {
                    SDL_SetRenderDrawColor(renderer, base.r, base.g, base.b, 220);
                }
                SDL_RenderFillRect(renderer, &rect);
                SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);

                SDL_SetRenderDrawColor(renderer, focused && enabled ? 255 : 140,
                    focused && enabled ? 255 : 140,
                    focused && enabled ? 255 : 160, 255);
                SDL_RenderDrawRect(renderer, &rect);
                draw_text_centered(renderer, font_body, text, x + action_w / 2,
                    button_y + 4, enabled ? text_color : color_disabled);
            };

            draw_button("Delete", delete_x, selected_control == 0, true,
                { 115, 35, 35, 255 }, { 210, 55, 55, 255 }, color_err);
            draw_button("Cancel", cancel_x, selected_control == 1, true,
                { 60, 70, 95, 255 }, { 95, 125, 190, 255 }, color_text);

            y += button_h + 8;
            draw_text_centered(renderer, font_body,
                "Left/Right: choose   Enter/Space: confirm   Esc: cancel",
                win_w / 2, y, color_hint);

            if (!status_msg.empty() && SDL_GetTicks() < status_until_ms) {
                y += line_skip;
                const std::string msg_fit = fit_utf8_line_to_width(font_body, status_msg, win_w - 2 * margin);
                draw_text_centered(renderer, font_body, msg_fit, win_w / 2, y,
                    status_msg.find("deleted") != std::string::npos ? color_ok : color_err);
            } else if (!status_msg.empty() && SDL_GetTicks() >= status_until_ms) {
                status_msg.clear();
            }

            SDL_RenderPresent(renderer);
            SDL_Delay(16);
        }
    }

    static bool launcher_action_key_pressed() {
        const Uint8 *keys = SDL_GetKeyboardState(nullptr);
        return keys[SDL_SCANCODE_RETURN] || keys[SDL_SCANCODE_KP_ENTER] ||
            keys[SDL_SCANCODE_SPACE] || keys[SDL_SCANCODE_F1] || keys[SDL_SCANCODE_F5];
    }

    static bool launcher_is_action_key(SDL_Keycode key) {
        return key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_SPACE ||
            key == SDLK_F1 || key == SDLK_F5;
    }

    bool show_app_launcher(emulator_state &state, const bool wait_for_action_key_release = false) {
        kernel_system *kern = state.symsys->get_kernel_system();
        if (!kern) return false;

        applist_server *svr = reinterpret_cast<applist_server *>(
            kern->get_by_name<service::server>(
                get_app_list_server_name_by_epocver(kern->get_epoc_version())));
        if (!svr) {
            LOG_ERROR(FRONTEND_CMDLINE, "App list server not available");
            return false;
        }

        fbs_server *fbss = reinterpret_cast<fbs_server *>(
            kern->get_by_name<service::server>(
                epoc::get_fbs_server_name_by_epocver(kern->get_epoc_version())));

        auto &regs = svr->get_registerations();
        if (regs.empty()) return false;

        struct app_entry {
            std::string name;
            std::uint32_t uid;
            int reg_index;
            SDL_Texture *icon = nullptr;
        };

        std::vector<app_entry> apps;
        for (std::size_t i = 0; i < regs.size(); i++) {
            if (regs[i].caps.is_hidden) continue;
            if ((regs[i].land_drive == drive_z) && (regs[i].mandatory_info.uid < 0x10300000)) continue;

            app_entry entry;
            entry.name = common::ucs2_to_utf8(regs[i].mandatory_info.long_caption.to_std_string(nullptr));
            entry.uid = regs[i].mandatory_info.uid;
            entry.reg_index = static_cast<int>(i);

            // Trim whitespace-only names
            bool has_visible = false;
            for (char c : entry.name) { if (c != ' ') { has_visible = true; break; } }
            if (!has_visible)
                entry.name = fmt::format("(0x{:08X})", entry.uid);

            apps.push_back(std::move(entry));
        }

        if (apps.empty()) return false;

        if (TTF_Init() != 0) {
            LOG_ERROR(FRONTEND_CMDLINE, "TTF_Init failed: {}", TTF_GetError());
            return false;
        }

        SDL_Window *win = SDL_CreateWindow("EKA2L1 - App Launcher",
            SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
            800, 600, SDL_WINDOW_SHOWN | SDL_WINDOW_FULLSCREEN_DESKTOP);
        if (!win) { TTF_Quit(); return false; }

        SDL_Renderer *renderer = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
        if (!renderer) { SDL_DestroyWindow(win); TTF_Quit(); return false; }

        int win_w, win_h;
        SDL_GetWindowSize(win, &win_w, &win_h);

        const int icon_size = std::max(48, win_h / 8);
        const int cell_pad = 12;
        const int name_font_size = std::max(10, icon_size / 5);
        const int title_font_size = std::max(16, win_h / 30);

        TTF_Font *font_name = load_launcher_font(name_font_size);
        TTF_Font *font_title = load_launcher_font(title_font_size);
        TTF_Font *font_icon = load_launcher_font(icon_size / 2);

        if (!font_name) {
            SDL_DestroyRenderer(renderer);
            SDL_DestroyWindow(win);
            TTF_Quit();
            return false;
        }

        int name_line_h = TTF_FontLineSkip(font_name);
        int cell_w = icon_size + cell_pad * 2;
        int cell_h = icon_size + name_line_h * 2 + cell_pad * 2;
        int title_h = font_title ? TTF_FontLineSkip(font_title) + 16 : 40;
        int hint_h = name_line_h + 10;

        int grid_top = title_h;
        int grid_bottom = win_h - hint_h;
        int grid_area_h = grid_bottom - grid_top;

        int cols = std::max(1, win_w / cell_w);
        int rows_visible = std::max(1, grid_area_h / cell_h);

        // Center the grid horizontally
        int grid_left = (win_w - cols * cell_w) / 2;

        // Load icons
        LOG_INFO(FRONTEND_CMDLINE, "Loading icons for {} apps...", apps.size());
        for (auto &app : apps) {
            app.icon = load_app_icon(renderer, state, svr, fbss, regs[app.reg_index], icon_size);
            if (!app.icon)
                app.icon = make_placeholder_icon(renderer, font_icon, app.name, app.uid, icon_size);
        }
        LOG_INFO(FRONTEND_CMDLINE, "Icon loading complete");

        const SDL_Color color_bg = { 25, 25, 35, 255 };
        const SDL_Color color_title = { 100, 180, 255, 255 };
        const SDL_Color color_normal = { 190, 190, 190, 255 };
        const SDL_Color color_sel_text = { 255, 255, 255, 255 };
        const SDL_Color color_hint = { 128, 128, 128, 255 };
        const SDL_Color color_sel_bg = { 50, 80, 140, 255 };

        int selected = 0;
        int scroll_row = 0;
        bool running = true;
        bool app_selected = false;
        bool ignore_action_keys = wait_for_action_key_release;
        int total_count = static_cast<int>(apps.size());

        auto destroy_app_icons = [&]() {
            for (auto &app : apps) {
                if (app.icon) {
                    SDL_DestroyTexture(app.icon);
                    app.icon = nullptr;
                }
            }
        };

        auto reload_apps_in_place = [&]() -> bool {
            destroy_app_icons();
            apps.clear();

            auto &fresh_regs = svr->get_registerations();
            for (std::size_t i = 0; i < fresh_regs.size(); i++) {
                if (fresh_regs[i].caps.is_hidden) continue;
                if ((fresh_regs[i].land_drive == drive_z) && (fresh_regs[i].mandatory_info.uid < 0x10300000)) continue;

                app_entry entry;
                entry.name = common::ucs2_to_utf8(fresh_regs[i].mandatory_info.long_caption.to_std_string(nullptr));
                entry.uid = fresh_regs[i].mandatory_info.uid;
                entry.reg_index = static_cast<int>(i);

                bool has_visible = false;
                for (char c : entry.name) { if (c != ' ') { has_visible = true; break; } }
                if (!has_visible)
                    entry.name = fmt::format("(0x{:08X})", entry.uid);

                apps.push_back(std::move(entry));
            }

            total_count = static_cast<int>(apps.size());
            selected = std::min(selected, total_count - 1);
            if (selected < 0)
                selected = 0;
            scroll_row = std::max(0, std::min(scroll_row, selected / cols));

            LOG_INFO(FRONTEND_CMDLINE, "Reloading icons for {} apps...", apps.size());
            for (auto &app : apps) {
                app.icon = load_app_icon(renderer, state, svr, fbss, fresh_regs[app.reg_index], icon_size);
                if (!app.icon)
                    app.icon = make_placeholder_icon(renderer, font_icon, app.name, app.uid, icon_size);
            }
            LOG_INFO(FRONTEND_CMDLINE, "Icon reload complete");
            return true;
        };

        if (ignore_action_keys)
            SDL_FlushEvents(SDL_KEYDOWN, SDL_KEYUP);

        while (running) {
            if (ignore_action_keys && !launcher_action_key_pressed())
                ignore_action_keys = false;

            SDL_Event event;
            while (SDL_PollEvent(&event)) {
                switch (event.type) {
                case SDL_QUIT:
                    running = false;
                    break;
                case SDL_KEYDOWN:
                    if (ignore_action_keys && launcher_is_action_key(event.key.keysym.sym))
                        break;

                    switch (event.key.keysym.sym) {
                    case SDLK_RIGHT:
                    case SDLK_6:
                    case SDLK_KP_6:
                        if (selected < total_count - 1) selected++;
                        break;
                    case SDLK_LEFT:
                    case SDLK_4:
                    case SDLK_KP_4:
                        if (selected > 0) selected--;
                        break;
                    case SDLK_DOWN:
                    case SDLK_8:
                    case SDLK_KP_8:
                        if (selected + cols < total_count) selected += cols;
                        else selected = total_count - 1;
                        break;
                    case SDLK_UP:
                    case SDLK_2:
                    case SDLK_KP_2:
                        if (selected - cols >= 0) selected -= cols;
                        else selected = 0;
                        break;
                    case SDLK_PAGEDOWN:
                        selected = std::min(total_count - 1, selected + cols * rows_visible);
                        break;
                    case SDLK_PAGEUP:
                        selected = std::max(0, selected - cols * rows_visible);
                        break;
                    case SDLK_F1:
                    case SDLK_F5:
                        if (show_sis_install_dialog(state, win, renderer, font_title ? font_title : font_name, font_name)) {
                            running = reload_apps_in_place();
                            ignore_action_keys = true;
                            SDL_FlushEvents(SDL_KEYDOWN, SDL_KEYUP);
                        }
                        break;
                    case SDLK_SPACE: {
                        auto &app = apps[selected];
                        auto &reg = regs[app.reg_index];
                        if (show_delete_app_dialog(state, win, renderer, font_title ? font_title : font_name,
                                font_name, reg, app.name)) {
                            running = reload_apps_in_place();
                            ignore_action_keys = true;
                            SDL_FlushEvents(SDL_KEYDOWN, SDL_KEYUP);
                        }
                        break;
                    }
                    case SDLK_RETURN:
                    case SDLK_KP_ENTER: {
                        auto &app = apps[selected];
                        auto &reg = regs[app.reg_index];
                        epoc::apa::command_line cmd;
                        cmd.launch_cmd_ = epoc::apa::command_create;
                        state.app_exited.store(false);

                        // 每次启动都换一个「代号」，退出回调带着它回来。
                        // 这样上一个应用迟到的退出通知会被识别并丢弃。
                        const std::uint32_t this_launch_gen = ++state.app_launch_gen;

                        svr->launch_app(reg, cmd, nullptr, [&state, this_launch_gen](kernel::process *pr) {
                            on_app_process_exit(&state, pr, this_launch_gen);
                        });
                        app_selected = true;
                        running = false;
                        break;
                    }
                    case SDLK_ESCAPE:
                        running = false;
                        break;
                    default:
                        break;
                    }
                    break;
                default:
                    break;
                }
            }

            if (!running || apps.empty())
                break;

            // Keep selected item visible
            int sel_row = selected / cols;
            if (sel_row < scroll_row)
                scroll_row = sel_row;
            if (sel_row >= scroll_row + rows_visible)
                scroll_row = sel_row - rows_visible + 1;

            SDL_SetRenderDrawColor(renderer, color_bg.r, color_bg.g, color_bg.b, 255);
            SDL_RenderClear(renderer);

            // Title
            std::string title = "EKA2L1 - Select Application (" + std::to_string(total_count) + ")";
            draw_text_centered(renderer, font_title ? font_title : font_name, title,
                win_w / 2, 8, color_title);

            // Grid
            for (int row = scroll_row; row < scroll_row + rows_visible; row++) {
                for (int col = 0; col < cols; col++) {
                    int idx = row * cols + col;
                    if (idx >= total_count) break;

                    int cx = grid_left + col * cell_w + cell_pad;
                    int cy = grid_top + (row - scroll_row) * cell_h + cell_pad;
                    bool is_sel = (idx == selected);

                    if (is_sel) {
                        SDL_SetRenderDrawColor(renderer, color_sel_bg.r, color_sel_bg.g, color_sel_bg.b, 255);
                        SDL_Rect sel_rect = { cx - 4, cy - 4, cell_w - cell_pad + 8, cell_h - cell_pad + 8 };
                        SDL_RenderFillRect(renderer, &sel_rect);
                    }

                    // Icon
                    if (apps[idx].icon) {
                        SDL_Rect icon_rect = { cx, cy, icon_size, icon_size };
                        SDL_RenderCopy(renderer, apps[idx].icon, nullptr, &icon_rect);
                    }

                    // Name (truncate if too long)
                    std::string display_name = apps[idx].name;
                    int max_text_w = cell_w - cell_pad;
                    int text_w = 0, text_h = 0;
                    TTF_SizeUTF8(font_name, display_name.c_str(), &text_w, &text_h);
                    while (text_w > max_text_w && display_name.size() > 3) {
                        display_name.pop_back();
                        display_name.back() = '.';
                        TTF_SizeUTF8(font_name, display_name.c_str(), &text_w, &text_h);
                    }

                    int text_x = cx + (icon_size - text_w) / 2;
                    int text_y = cy + icon_size + 4;
                    draw_text(renderer, font_name, display_name, text_x, text_y,
                        is_sel ? color_sel_text : color_normal);
                }
            }

            // Scrollbar
            int total_rows = (total_count + cols - 1) / cols;
            if (total_rows > rows_visible) {
                int bar_x = win_w - 6;
                int bar_h = grid_area_h;
                int thumb_h = std::max(16, bar_h * rows_visible / total_rows);
                int thumb_y = grid_top + (bar_h - thumb_h) * scroll_row / std::max(1, total_rows - rows_visible);

                SDL_SetRenderDrawColor(renderer, 50, 50, 50, 255);
                SDL_Rect bar_rect = { bar_x, grid_top, 4, bar_h };
                SDL_RenderFillRect(renderer, &bar_rect);

                SDL_SetRenderDrawColor(renderer, 120, 120, 120, 255);
                SDL_Rect thumb_rect = { bar_x, thumb_y, 4, thumb_h };
                SDL_RenderFillRect(renderer, &thumb_rect);
            }

            // Hints
            draw_text_centered(renderer, font_name,
                "Arrows/2468: Navigate   Enter: Launch   Space: Delete   F1/F5: Install SIS   Esc: Quit",
                win_w / 2, win_h - hint_h, color_hint);

            SDL_RenderPresent(renderer);
            SDL_Delay(16);
        }

        // Cleanup
        for (auto &app : apps) {
            if (app.icon) SDL_DestroyTexture(app.icon);
        }
        if (font_icon) TTF_CloseFont(font_icon);
        if (font_title && font_title != font_name) TTF_CloseFont(font_title);
        TTF_CloseFont(font_name);
        TTF_Quit();
        SDL_DestroyRenderer(renderer);
        SDL_DestroyWindow(win);

        return app_selected;
    }

    /**
     * @brief 退出流程专用日志：写一行 + 立刻刷盘。
     *
     * main() 在全局作用域，LOG_* 宏展开后引用的 log_class_to_string 没有限定，
     * 直接用编译不过；这里包一层。顺带 flush —— 退出流程下一步可能就是崩溃，
     * 靠 500ms 定时 flush 会丢掉最后半秒，日志停在半路看不出死在哪。
     */
    static void shutdown_log(const char *msg) {
        if (log::spd_logger)
            log::spd_logger->info("{}", msg);

        log::flush_log();
    }

}  // namespace eka2l1::sdl

int main(int argc, char *argv[]) {
#if defined(__SWITCH__)
    // 启动耗时打点的零点（后面的 [boot] 行都是相对这里）
    eka2l1::sdl::switch_boot_mark("main entry");

    // 必须在 SDL_Init 之前完成 romfs 挂载与工作目录切换
    if (!eka2l1::sdl::switch_platform_init()) {
        return 1;
    }

    eka2l1::sdl::switch_boot_mark("platform init done");

    // 预先建好默认数据盘宿主目录（conf.storage 默认为 "data"）。
    //
    // 若 drives/c 等目录不存在，guest 往 C: 写文件（DRM 的 rights.db、安装器临时文件）会失败。
    // 安装器完整性服务与临时目录由下方 stage_one() 后的 boot_io->create_directories() 统一创建。
    {
        // 逐级创建（等价 mkdir -p）：目录树上任何一级不存在都会失败
        auto make_dirs = [](const std::string &path) {
            std::string current;

            for (const char ch : path) {
                current += ch;

                if ((ch == '/') || (ch == '\\')) {
                    if (current.size() > 1) {
                        ::mkdir(current.c_str(), 0777);
                    }
                }
            }

            if (::mkdir(path.c_str(), 0777) != 0 && errno != EEXIST) {
                eka2l1::sdl::switch_boot_mark((std::string("mkdir failed: ") + path).c_str());
            }
        };

        for (const char *sub : { "data/drives/c", "data/drives/d", "data/drives/e", "data/drives/z" }) {
            make_dirs(eka2l1::sdl::switch_data_path(sub));
        }
    }
#endif

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) != 0) {
        std::cerr << "SDL_Init failed: " << SDL_GetError() << std::endl;
        return 1;
    }

    eka2l1::sdl::emulator_state state;
    state.stage_one();

#if defined(__SWITCH__)
    {
        using namespace eka2l1;
        const int atype = appletGetAppletType();
        LOG_INFO(FRONTEND_CMDLINE, "Switch AppletType: {} ({})", atype,
            (atype == 0 || atype == 4)
                ? "Full RAM / Title Override"
                : "Applet Mode / Limited RAM");

        std::set_terminate([]() {
            std::string what_msg = "unknown";
            if (auto eptr = std::current_exception()) {
                try {
                    std::rethrow_exception(eptr);
                } catch (const std::exception &ex) {
                    what_msg = ex.what();
                } catch (...) {
                    what_msg = "non-std exception";
                }
            }
            LOG_CRITICAL(FRONTEND_CMDLINE, "FATAL: std::terminate called: {}", what_msg);
            eka2l1::log::flush_log();
            std::signal(SIGABRT, SIG_DFL);
            std::abort();
        });

        auto crash_sig = +[](int sig) {
            LOG_CRITICAL(FRONTEND_CMDLINE, "FATAL: received signal {}", sig);
            eka2l1::log::flush_log();
            std::signal(sig, SIG_DFL);
            std::raise(sig);
        };
        std::signal(SIGABRT, crash_sig);
        std::signal(SIGSEGV, crash_sig);
        std::signal(SIGILL, crash_sig);
        std::signal(SIGFPE, crash_sig);
        std::signal(SIGBUS, crash_sig);
    }
#endif

#if defined(__SWITCH__)
    // ------------------------------------------------------------------
    // Switch：窗口 + 图形线程必须赶在「解 RPKG / 装固件 / 首启动装预装包」
    // 之前就起来。那几步是串行的重活（几千个文件、几十个 SIS），之前窗口
    // 还没创建，屏幕上什么都没有，玩家看到的就是纯黑屏，很容易以为死机。
    // ------------------------------------------------------------------
    state.window = std::make_unique<eka2l1::sdl::emu_window_sdl2>();

    state.window->raw_mouse_event = eka2l1::sdl::on_mouse_evt;
    state.window->button_pressed = eka2l1::sdl::on_key_press;
    state.window->button_released = eka2l1::sdl::on_key_release;

    state.window->init("nseka2l1", eka2l1::vec2(1280, 720),
        eka2l1::drivers::emu_window_flag_maximum_size);
    {
        int switch_w = 1280;
        int switch_h = 720;
        eka2l1::sdl::switch_window_size(&switch_w, &switch_h);

        SDL_SetWindowSize(state.window->get_sdl_window(), switch_w, switch_h);
    }
    state.window->set_userdata(&state);
    state.window->close_hook = [](void *userdata) {
        auto *s = reinterpret_cast<eka2l1::sdl::emulator_state *>(userdata);
        s->should_emu_quit.store(true);
    };

    state.graphics_event.reset();

    eka2l1::sdl::emu_thread graphics_thread_obj;

    if (!graphics_thread_obj.start([&state]() { eka2l1::sdl::graphics_driver_thread(state); })) {
        std::fprintf(stderr, "nseka2l1: failed to spawn graphics thread (errno=%d)\n", errno);
        SDL_Quit();
        return 1;
    }

    // 图形线程刚起来、还闲着的时候，先把 UI 全屏纹理和 OSD 纹理建好。
    //
    // create_bitmap / destroy_bitmap 是**同步**命令（UI 线程阻塞等图形线程），
    // 一旦等到运行期再建，图形线程很可能正卡在 eglSwapBuffers 等合成器回收
    // buffer，而合成器只在主线程泵事件时才跑 → 互锁（表现为打开菜单卡死 / 闪退）。
    if (eka2l1::sdl::switch_wait_graphics_ready(state)) {
        const eka2l1::vec2 boot_fb = state.window->window_fb_size();
        eka2l1::sdl::switch_ui_texture(state,
            (boot_fb.x > 0) ? boot_fb.x : 1280,
            (boot_fb.y > 0) ? boot_fb.y : 720);

        eka2l1::sdl::switch_precreate_osd_texture(state);
    }

    // 没有固件也**先进主界面**：这时系统还没起来，菜单里只有空列表和底部工具栏，
    // 用胶囊工具栏第 3 个按钮（固件）去装。装好后 bootstrap_system_with_device()
    // 已经把内核建起来，接着往下走正常的启动流程。
    if (state.symsys->get_device_manager()->total() == 0) {
        eka2l1::sdl::shutdown_log("No device installed, showing main menu before firmware setup");

        bool device_ready = false;

        while (!device_ready && !state.should_emu_quit.load()) {
            std::vector<eka2l1::sdl::switch_menu_item> no_items;
            const int action = eka2l1::sdl::switch_show_main_menu(state, no_items);

            if (action == -1) {
                break;
            }

            if (action == -6) {
                eka2l1::sdl::switch_pick_and_install_firmware(state);
            } else if (action == -4) {
                eka2l1::sdl::switch_show_system_menu(state);
            } else if (action == -2) {
                break;
            } else {
                // 没系统时「安装应用 / 刷新列表」没有意义，直接回菜单
                continue;
            }

            device_ready = (state.symsys->get_device_manager()->total() > 0);
        }

        if (!device_ready) {
            eka2l1::sdl::shutdown_log("No firmware installed, exiting from main menu");

            state.should_emu_quit.store(true);
            state.graphics_event.set();
            if (state.graphics_driver)
                state.graphics_driver->abort();
            graphics_thread_obj.join();
            state.window.reset();
            SDL_Quit();
            eka2l1::sdl::switch_platform_exit();
            return 0;
        }
    }
#endif

#if defined(__SWITCH__)
    // stage_two() 里 load_registries() 会在首启动时装固件自带的预装 SIS。
    // 装过之后 manager 会跳过（见 packages::load_registries 里的
    // stubs_already_present 判断），所以这里的提示文案不能再写死 "First boot"，
    // 否则每次启动都像在重装。
    // 开机第一屏：只有 NOKIA 启动图，不显示任何文字（加载完直接进主界面）
    eka2l1::sdl::switch_wait_screen boot_ws;
    const bool boot_ws_ok = boot_ws.begin_splash(state);

    eka2l1::sdl::switch_boot_mark("splash shown");

    // devkitA64 的 pthread 默认栈只有 128KB，模拟器主循环远远不够
    eka2l1::sdl::emu_thread os_thread_obj;

    if (!os_thread_obj.start([&state]() { eka2l1::sdl::os_thread(state); })) {
        std::fprintf(stderr, "nseka2l1: failed to spawn emulator thread (errno=%d)\n", errno);
        SDL_Quit();
        return 1;
    }

    // 等系统起来。这里不能一直刷等待画面：stage_two 里 start_bootload() 之后
    // 模拟器会自己往这块屏幕上画开机动画，两边同时 present 会互相覆盖。
    // 所以只在开头刷新若干帧，之后静默等待。
    if (boot_ws_ok) {
        // init_event 是消费型的：wait_for 返回 true 时信号已经被吃掉，
        // 后面绝不能再调一次 wait()，否则永久阻塞。用 init_done 记住。
        bool init_done = false;

        while (!state.should_emu_quit.load()) {
            if (state.init_event.wait_for(100000)) {   // 100ms
                init_done = true;
                break;
            }

            // 模拟器已经接管画面，别再抢 present 了
            if (state.emu_frames.load(std::memory_order_relaxed) > 0)
                break;

            boot_ws.pump();
        }

        boot_ws.end();

        // 还没起来就纯等，屏幕停在最后一帧
        if (!init_done && !state.should_emu_quit.load()) {
            state.init_event.wait();
        }
    } else {
        state.init_event.wait();
    }

    eka2l1::sdl::switch_boot_mark("system booted (stage_two done)");

#if defined(__SWITCH__)
    // **开机就把系统需要的资源加载完**（应用列表 / 注册表扫描）。
    //
    // 之前是「列表走磁盘缓存、扫描丢后台」，结果第一次进 N-Gage 时它自己去查
    // 应用列表，触发 5.8 秒懒加载；如果又把扫描提到菜单空闲时预热，玩家按 A
    // 启动应用就会和扫描抢 applist 的锁，主界面僵住十几秒。
    //
    // 现在改成开机阶段同步做完，并且**在第一屏给出说明**，玩家知道在读资源。
    if (state.stage_two_inited && !state.registry_scan_done.load()) {
        eka2l1::sdl::switch_wait_screen res_ws;

        // 不再单独开一屏，而是把说明压回**启动图底部**的小字。
        const bool res_ok = res_ws.begin_splash(state);

        if (res_ok) {
            res_ws.set_splash_footer("正在加载系统资源（索引已安装应用）…");
            res_ws.pump();
        }

        // Serialize registry updates with guest IPC on the OS thread.
        state.request_registry_scan.store(true);
        while (!state.registry_scan_done.load() && !state.should_emu_quit.load()) {
            SDL_PumpEvents();
            SDL_Delay(10);
        }

        if (res_ok) {
            res_ws.end();
        }
    }
#endif

#if defined(__SWITCH__)
    // 用 **guest 的 io 系统**建安装器需要的目录。
    //
    // 宿主侧的 mkdir 会踩到「数据根目录到底在哪一层」的坑（我们试过两次都建到了
    // 错误位置）。io_system 用的是和 guest 完全相同的驱动器映射，不会再错位。
    if (state.symsys) {
        eka2l1::io_system *boot_io = state.symsys->get_io_system();

        if (boot_io) {
            boot_io->create_directories(u"C:\\sys\\install\\integrityservices");
            boot_io->create_directories(u"C:\\system\\temp");
        }
    }
#endif
#else
    std::thread os_thread_obj(eka2l1::sdl::os_thread, std::ref(state));
    state.init_event.wait();
#endif

#if defined(__SWITCH__)
    // 图形线程比系统先起来（首次装固件时就是这样），dispatcher 创建时可能还没拿到
    // driver。系统就绪后再补一次，保证窗口服务器用的是当前这个 driver。
    if (state.graphics_driver && state.symsys) {
        state.symsys->set_graphics_driver(state.graphics_driver.get());
    }

    // 首次启动即创建 firmware/ 和 packages/，方便玩家直接拷贝固件与安装包
    eka2l1::common::create_directories(eka2l1::sdl::switch_data_path("firmware/"));
    eka2l1::common::create_directories(eka2l1::sdl::switch_data_path("packages/"));

    // 不再自动安装 packages/ 里的 SIS：改成主界面胶囊工具栏的「安装应用」由玩家触发。
#endif

    eka2l1::common::arg_parser parser(argc, const_cast<const char **>(argv));

    parser.add("--help, -h", "Display help", eka2l1::sdl::help_handler);
    parser.add("--listapp", "List installed applications", eka2l1::sdl::list_apps_handler);
    parser.add("--listdevices", "List installed devices", eka2l1::sdl::list_devices_handler);
    parser.add("--app, -a, --run", "Run an app by name, UID (0x...), or virtual path", eka2l1::sdl::app_run_handler);
    parser.add("--device, -dvc", "Set device by firmware code", eka2l1::sdl::device_set_handler);
    parser.add("--install, -i", "Install a SIS package", eka2l1::sdl::install_handler);
    parser.add("--installdevice", "Install device from RPKG + ROM files", eka2l1::sdl::install_device_handler);
    parser.add("--mount, -m", "Mount a folder/zip as Game Card ROM on E:", eka2l1::sdl::mount_card_handler);

    if (argc > 1) {
        std::string err;
        state.should_emu_quit = !parser.parse(&state, &err);

        if (state.should_emu_quit) {
            state.graphics_event.set();
            state.kill_event.set();
            state.init_event.set();

            if (!err.empty())
                std::cerr << err << std::endl;

            os_thread_obj.join();
            SDL_Quit();
            return err.empty() ? 0 : 1;
        }
    }

#if !defined(__SWITCH__)
    // 桌面端保持原顺序：os_thread 先起，窗口和图形线程后建。
    // Create the emulator window and graphics driver once; they persist across app launches
    // so that GPU resources (textures, bitmaps) remain valid.
    state.window = std::make_unique<eka2l1::sdl::emu_window_sdl2>();

    state.window->raw_mouse_event = eka2l1::sdl::on_mouse_evt;
    state.window->button_pressed = eka2l1::sdl::on_key_press;
    state.window->button_released = eka2l1::sdl::on_key_release;

    state.window->init("EKA2L1", eka2l1::vec2(800, 600), eka2l1::drivers::emu_window_flag_maximum_size);
    state.window->set_userdata(&state);
    state.window->close_hook = [](void *userdata) {
        auto *s = reinterpret_cast<eka2l1::sdl::emulator_state *>(userdata);
        s->should_emu_quit.store(true);
    };

    state.graphics_event.reset();
    std::thread graphics_thread_obj(eka2l1::sdl::graphics_driver_thread, std::ref(state));

    // Hide the emulator window until an app is actually running
    SDL_HideWindow(state.window->get_sdl_window());
#endif

#if !defined(__SWITCH__)
    if (argc == 1 && state.symsys->get_device_manager()->total() == 0) {
        if (!eka2l1::sdl::show_device_setup_wizard(state)) {
            eka2l1::sdl::kill_emulator(state);
            if (state.graphics_driver)
                state.graphics_driver->abort();
            state.graphics_event.set();
            graphics_thread_obj.join();
            state.window.reset();
            os_thread_obj.join();
            SDL_Quit();
            return 0;
        }
    } else if (argc == 1 && state.symsys->get_device_manager()->total() > 1) {
        if (!eka2l1::sdl::show_device_selector(state)) {
            eka2l1::sdl::kill_emulator(state);
            if (state.graphics_driver)
                state.graphics_driver->abort();
            state.graphics_event.set();
            graphics_thread_obj.join();
            state.window.reset();
            os_thread_obj.join();
            SDL_Quit();
            return 0;
        }
    }
#else
    // 没有设备（没装固件）时不退出，照样进主界面把提示画出来，
    // 用户能直接看到该往哪个目录放固件，而不是黑屏闪退。
    // 注意：main() 在全局作用域，LOG_* 宏里的 log_class 需要 eka2l1:: 限定，
    // 这里直接用 fprintf 更省事。
    if (state.symsys->get_device_manager()->total() == 0) {
        std::fprintf(stderr,
            "nseka2l1: no firmware installed, put one .rpkg and one .rom into "
            "sdmc:/switch/nseka2l1/firmware/\n");
    }
#endif

#if !defined(__SWITCH__)
    bool first_launch = true;
#endif

    while (true) {
        // 必须在启动应用之前清这个标志。应用有可能在 launch 期间就退出
        // （进程起不来 / 秒 panic），如果等 launch 返回后再清，就会把
        // 「已经退出」的信号擦掉，主循环以为应用还在跑，一直空转到 90 秒超时。
        state.app_exited.store(false);

#if defined(__SWITCH__)
        // 主界面：自绘全屏 UI（SDL_Renderer 在 Switch 上不可用）。
        // 应用退出后会回到主界面，而不是直接结束进程。
        if (!eka2l1::sdl::switch_launch_via_menu(state))
            break;
#else
        if (!state.app_launch_from_command_line || !first_launch) {
            if (!eka2l1::sdl::show_app_launcher(state)) {
                break;
            }
        }
        first_launch = false;
#endif

        // Show the emulator window for the running app
        SDL_ShowWindow(state.window->get_sdl_window());
        SDL_RaiseWindow(state.window->get_sdl_window());

#if defined(__SWITCH__)
        // 保险：应用启动后如果一直不出画面（Dyncom 跑不动 / 启动失败），
        // 不要变成永久黑屏，超时后退回主界面并留下日志。
        constexpr std::uint32_t APP_FIRST_FRAME_TIMEOUT_MS = 90000;
        const int frames_at_launch = state.launch_frame_base.load();
        std::uint32_t last_frame_ticks = SDL_GetTicks();
        bool timeout_reported = false;
#endif

        // 取证：进入运行循环那一刻两个标志的真实值。
        // 实机出现过「三个置真点都没有日志、但确实弹了应用已退出」，说明标志在
        // **进入循环之前**就已经是 true。这里把入口状态钉死，配合循环退出点的日志，
        // 就能确定它到底是在哪一段被翻起来的。
        LOG_WARN(eka2l1::FRONTEND_CMDLINE, "Enter run loop: app_exited={} should_quit={} frames={} gen={}",
            state.app_exited.load(std::memory_order_relaxed),
            state.should_emu_quit.load(std::memory_order_relaxed),
            state.emu_frames.load(std::memory_order_relaxed),
            state.app_launch_gen.load(std::memory_order_relaxed));

        // 应用卡死哨兵：帧数和模拟器主循环计数都不再增长 = guest 把模拟器线程拖住了
        // （例如天地道按左软键后死循环）。这时 UI 线程还活着，可以主动询问玩家。
        int stall_last_frames = state.emu_frames.load(std::memory_order_relaxed);
        std::uint64_t stall_last_loops = eka2l1::sdl::g_loop_count.load(std::memory_order_relaxed);
        std::uint32_t stall_since = SDL_GetTicks();
        bool stall_prompted = false;

        // 刚进运行循环的前 25 秒不判卡死：大型应用（尤其上一个应用退出后
        // 内核里还留着残留进程时）首次初始化可能要十几秒，期间一条指令都不
        // 前进也可能是正常的（在等设备/字体/音频服务就绪）。
        const std::uint32_t run_loop_begin_ms = SDL_GetTicks();

        while (!state.should_emu_quit && !state.app_exited.load()) {
            state.window->poll_events();

            {
                const int now_frames = state.emu_frames.load(std::memory_order_relaxed);
                const std::uint64_t now_loops = eka2l1::sdl::g_loop_count.load(std::memory_order_relaxed);

                // Only atomic counters are safe to inspect from the UI.
                if ((now_frames != stall_last_frames) || (now_loops != stall_last_loops)) {
                    stall_last_frames = now_frames;
                    stall_last_loops = now_loops;
                    stall_since = SDL_GetTicks();
                    stall_prompted = false;
                } else if (!stall_prompted && (SDL_GetTicks() - stall_since > 20000)
                    && (SDL_GetTicks() - run_loop_begin_ms > 25000)) {
                    stall_prompted = true;

                    // 只记日志，**不弹任何面板**。
                    //
                    // 之前这里会弹「应用无响应」让玩家二选一，但：
                    //   * 大型应用首次初始化十几秒很正常，弹窗只是打断；
                    //   * 真卡死时玩家也可以用 OSD 的「退出应用」处理。
                    // 现在检测只用来写日志 + 更新下面的“是否已卡死”标志，
                    // 供 OSD 的退出流程决定「杀进程」还是「重建内核」。
                    // 把关键计数一并打出来，用来区分「guest 不画」和「宿主卡住」：
                    //   frames 不涨 + loops 不涨  → 模拟器线程卡在宿主代码里
                    //   frames 不涨 + loops 在涨  → guest 不产出画面（在等事件）
                    //   gl=... 不涨               → 图形线程没有消费命令
                    eka2l1::sdl::switch_log_error(fmt::format(
                        "App stalled 20s: frames={} loops={} gl_cmds={} last_opcode=0x{:X}",
                        state.emu_frames.load(std::memory_order_relaxed),
                        eka2l1::sdl::g_loop_count.load(std::memory_order_relaxed),
                        eka2l1::drivers::ogl_debug_cmd_count(),
                        eka2l1::drivers::ogl_debug_last_opcode()));

                    auto &flight = eka2l1::hle::svc_in_flight();
                    eka2l1::sdl::switch_log_error(fmt::format("Last SVC={} IPC={}",
                        flight.svc_number.load(), flight.ipc_ord.load()));
                }
            }

            // ＋（START）呼出 OSD 快捷菜单（旋转角度 / 2468 当方向键 / 键位说明）。
            // 早期这段只在桌面端，Switch 上按 ＋ 只会把标志置位、什么都不弹 ——
            // 因为 OSD 已经改成「画进像素缓冲、由图形线程合成」，不再依赖
            // SDL_Renderer，Switch 也能用了。
            // ＋ 长按 700ms 打开快捷菜单（比原来的「＋－和弦」难误触）
            if (!state.show_osd_requested.load() && eka2l1::sdl::switch_osd_long_press_ready(state)) {
                state.show_osd_requested.store(true);
                eka2l1::sdl::log_osd_long_press();
            }

            if (state.show_osd_requested.load()) {
                state.show_osd_requested.store(false);
                eka2l1::sdl::reset_plus_minus_chord();
                eka2l1::sdl::show_osd_menu(state);
            }

#if defined(__SWITCH__)
            if (state.emu_frames.load(std::memory_order_relaxed) != frames_at_launch)
                last_frame_ticks = SDL_GetTicks();
            else if (!timeout_reported && (SDL_GetTicks() - last_frame_ticks > APP_FIRST_FRAME_TIMEOUT_MS)) {
                timeout_reported = true;

                eka2l1::sdl::switch_log_error(fmt::format(
                    "App produced no frame in {} s, requesting termination",
                    APP_FIRST_FRAME_TIMEOUT_MS / 1000));

                state.request_quit_app.store(true);
            }
#endif

            SDL_Delay(1);
        }

        LOG_WARN(eka2l1::FRONTEND_CMDLINE, "Run loop exit: app_exited={} should_quit={} frames={} frames_at_launch={}",
            state.app_exited.load(std::memory_order_relaxed),
            state.should_emu_quit.load(std::memory_order_relaxed),
            state.emu_frames.load(std::memory_order_relaxed), frames_at_launch);

        if (!state.app_exited.load())
            break;

#if defined(__SWITCH__)
        // Never detach an OS thread referencing state or replace its kernel.
        eka2l1::sdl::reset_plus_minus_chord();
        state.request_screen_redraw.store(false);
        state.show_osd_requested.store(false);
        {
            const std::lock_guard<std::mutex> guard(state.input_queue_mutex);
            state.input_queue.clear();
            state.input_pending.store(false);
        }

        // 应用一帧都没画就退了 —— 这不是正常退出，而多半是进程起不来 /
        // 秒 panic。给个明确提示，别让人以为是自己按错了键。
        if (state.emu_frames.load(std::memory_order_relaxed) == frames_at_launch) {
            eka2l1::sdl::switch_wait_screen notice;
            notice.show_elapsed_ = false;

            if (notice.begin(state, "应用已退出",
                    "退出前没有绘制任何画面。\n具体原因请查看 EKA2L1.log。")) {
                for (int i = 0; i < 30; i++) {   // 约 2.4 秒
                    notice.pump();
                    SDL_Delay(80);
                }

                notice.end();
            }
        }
#endif

        // App exited: reset host rotation and hide emulator window
        state.should_emu_quit.store(false);
        state.window->reset_quit();
        state.host_rotation.store(0);
#if !defined(__SWITCH__)
        // Switch 上屏幕只有这一块，隐藏窗口等于黑屏，退出应用后要直接回主界面
        SDL_HideWindow(state.window->get_sdl_window());
#endif
    }

    // Final cleanup: tear down graphics driver, OS thread, window
    // kill_emulator() 内部已经调用过 graphics_driver->abort()；这里不要再碰
    // graphics_driver——图形线程退出时会自己 reset 这个 unique_ptr，并发读会踩空。
    //
    // 退出流程以前在 Switch 上会「闪退」（按 ＋ 直接退出进程时最明显），但日志
    // 停在最后一次按键、看不出死在哪一步 —— 因为平时日志靠 500ms 定时 flush。
    // 这里每走完一步就 log + flush，下次崩了能直接定位。
    eka2l1::sdl::shutdown_log("Shutdown: killing emulator");
    eka2l1::log::flush_log();

    eka2l1::sdl::kill_emulator(state);

    state.graphics_event.set();
    graphics_thread_obj.join();

    eka2l1::sdl::shutdown_log("Shutdown: graphics thread joined");
    eka2l1::log::flush_log();

    state.window.reset();
    os_thread_obj.join();

    eka2l1::sdl::shutdown_log("Shutdown: emulator thread joined");
    eka2l1::log::flush_log();

    SDL_Quit();

    eka2l1::sdl::shutdown_log("Shutdown: SDL quit");
    eka2l1::log::flush_log();

#if defined(__SWITCH__)
    eka2l1::sdl::switch_platform_exit();
    eka2l1::log::shutdown_log();
#else
    eka2l1::log::shutdown_log();
#endif

    return 0;
}
