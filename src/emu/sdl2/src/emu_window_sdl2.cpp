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
#include <common/log.h>

#include <SDL2/SDL_syswm.h>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <vector>

namespace eka2l1::sdl {
    emu_window_sdl2::emu_window_sdl2()
        : sdl_window_(nullptr)
        , userdata_(nullptr)
        , should_quit_(false)
        , cursor_visible_(true)
        , controller_(nullptr) {
        std::memset(stick_dpad_state_, 0, sizeof(stick_dpad_state_));
        std::fill(std::begin(stick_owner_), std::end(stick_owner_), -1);
        std::memset(stick_last_release_ms_, 0, sizeof(stick_last_release_ms_));
    }

    emu_window_sdl2::~emu_window_sdl2() {
        shutdown();
    }

    void emu_window_sdl2::init(std::string title, vec2 size, const std::uint32_t flags) {
        Uint32 sdl_flags = SDL_WINDOW_OPENGL | SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE;

        if (flags & drivers::emu_window_flag_fullscreen)
            sdl_flags |= SDL_WINDOW_FULLSCREEN_DESKTOP;

        // Switch 上偶尔会出现 "Could not create GLES window surface"：
        // 上一次异常退出（crash）之后，系统还没来得及回收 applet 的显示/EGL surface，
        // 紧接着再启动一次就会创建失败。创建失败会连锁成
        //   SDL_GL_CreateContext failed -> gladLoadGLES2Loader() failed
        //   -> 所有 GL 函数指针为 NULL -> 下一次 GL 调用直接跳到地址 0（2168-0001）。
        // 大气层崩溃报告里的 PC=0 / Instruction Abort 就是这么来的。
        //
        // 这里重试几次并逐步拉长间隔，绝大多数情况下第二次就能拿到 surface。
        for (int attempt = 0; attempt < 4; attempt++) {
            if (attempt > 0) {
                const std::uint32_t wait_ms = 200 * attempt;
                LOG_WARN(FRONTEND_CMDLINE, "SDL_CreateWindow retry {}/3 after {} ms (last error: {})",
                    attempt, wait_ms, SDL_GetError());
                SDL_Delay(wait_ms);
            }

            sdl_window_ = SDL_CreateWindow(title.c_str(),
                SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                size.x, size.y, sdl_flags);

            if (sdl_window_) {
                break;
            }
        }

        if (!sdl_window_) {
            LOG_ERROR(FRONTEND_CMDLINE, "SDL_CreateWindow failed: {}", SDL_GetError());
        }

        open_controller();
    }

    namespace {
        // 手柄按键 → SDL 键盘码。这样启动器和模拟器都无需感知手柄，
        // 统一走已有的按键处理路径。
        int gamepad_button_to_key(const Uint8 button) {
            switch (button) {
#if defined(__SWITCH__)
            // Switch 物理布局是任天堂式（A 在右、B 在下、Y 在左、X 在上），
            // SDL 用 Xbox 命名，所以物理 A 报上来是 SDL 的 B。
            //
            // 应用内按「手机键盘」映射（用户指定）：
            //   Y=1  X=3  A=5  B=0   ＋=9  －=7   ZL=*  ZR=#   （2/4/6/8 由十字键兼）
            //   L=左软键  R=右软键   十字键=方向键（同时补发 2/4/6/8）
            // 面板四键：A=5 / X=1 / Y=3（B 暂时仍是 0）。
            //
            // 为什么 B 不是 7：**－ 已经占用 7**（见下面 SDL_CONTROLLER_BUTTON_BACK），
            // 两个键都发 7 会让「取消」和「减号」无法区分。
            // 如果确实要 B=7，需要先把 － 改到别的键（例如 8 或 9），确认后我再调。
            case SDL_CONTROLLER_BUTTON_B:        // 物理 A
                return SDLK_5;
            case SDL_CONTROLLER_BUTTON_A:        // 物理 B
                return SDLK_0;
            case SDL_CONTROLLER_BUTTON_Y:        // 物理 X
                return SDLK_1;
            case SDL_CONTROLLER_BUTTON_X:        // 物理 Y
                return SDLK_3;
            case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:    // L
                return SDLK_F1;                  // 左软键
            case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER:   // R
                return SDLK_F2;                  // 右软键
            case SDL_CONTROLLER_BUTTON_START:    // ＋
                return SDLK_9;
            case SDL_CONTROLLER_BUTTON_BACK:     // －
                return SDLK_7;
            // 注意：libnx 的 SDL2 端口**没有** SDL_CONTROLLER_BUTTON_LEFTTRIGGER /
            // RIGHTTRIGGER 这两个枚举，所以 ZL / ZR 在这里无法映射成按键
            // （它们会以轴 SDL_CONTROLLER_AXIS_TRIGGERLEFT/RIGHT 上报）。
            // 键位说明里对应的两行需要按实际情况改写，不能写「ZL:* ZR:#」。
            // 摇杆按下（L3 / R3）：发 Enter，映射到 EStdKeyDevice3
            // （诺基亚方向键中间的确认键）。之前只在菜单里映射了，应用内没生效。
            case SDL_CONTROLLER_BUTTON_LEFTSTICK:
            case SDL_CONTROLLER_BUTTON_RIGHTSTICK:
                return SDLK_RETURN;
#else
            case SDL_CONTROLLER_BUTTON_A:
                return SDLK_RETURN;  // OK / 确认
            case SDL_CONTROLLER_BUTTON_B:
                return SDLK_ESCAPE;  // 结束 / 返回
            case SDL_CONTROLLER_BUTTON_X:
                return SDLK_F1;  // 左软键
            case SDL_CONTROLLER_BUTTON_Y:
                return SDLK_F2;  // 右软键
            case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:
                return SDLK_F3;  // 绿键（拨号）
            case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER:
                return SDLK_F4;  // 红键（挂断）
            case SDL_CONTROLLER_BUTTON_START:
                return SDLK_F5;  // 快捷菜单 OSD
            case SDL_CONTROLLER_BUTTON_BACK:
                return SDLK_BACKSPACE;
#endif
            case SDL_CONTROLLER_BUTTON_DPAD_UP:
                return SDLK_UP;
            case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
                return SDLK_DOWN;
            case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
                return SDLK_LEFT;
            case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
                return SDLK_RIGHT;
            default:
                return 0;
            }
        }
    }

    // Switch 上 libnx 固定报 8 个 pad 槽位，只有真正连着的那个会发按键事件。
    // 只开第 0 个在掌机/双 Joy-Con 场景下可能开错槽位，所以全部开一遍，
    // 事件里不区分 which，谁发都算。
    static std::vector<SDL_GameController *> g_extra_controllers;

    void emu_window_sdl2::open_controller() {
        if (controller_) {
            return;
        }

        const int joystick_count = SDL_NumJoysticks();

        for (int i = 0; i < joystick_count; i++) {
            if (!SDL_IsGameController(i)) {
                continue;
            }

            SDL_GameController *opened = SDL_GameControllerOpen(i);
            if (!opened) {
                continue;
            }

            if (!controller_) {
                controller_ = opened;
                LOG_INFO(FRONTEND_CMDLINE, "Game controller connected: {} (index {})",
                    SDL_GameControllerName(controller_), i);
            } else {
                LOG_INFO(FRONTEND_CMDLINE, "Extra game controller opened: {} (index {})",
                    SDL_GameControllerName(opened), i);
                g_extra_controllers.push_back(opened);
            }
        }
    }

    void emu_window_sdl2::close_controller() {
        for (SDL_GameController *extra : g_extra_controllers) {
            if (extra)
                SDL_GameControllerClose(extra);
        }

        g_extra_controllers.clear();

        if (controller_) {
            SDL_GameControllerClose(controller_);
            controller_ = nullptr;
        }

        std::memset(stick_dpad_state_, 0, sizeof(stick_dpad_state_));
        std::fill(std::begin(stick_owner_), std::end(stick_owner_), -1);
        std::memset(stick_last_release_ms_, 0, sizeof(stick_last_release_ms_));
        std::memset(trigger_state_, 0, sizeof(trigger_state_));
    }

    void emu_window_sdl2::handle_controller_button(const std::uint8_t button, const bool pressed) {
        const int key = gamepad_button_to_key(button);

        if (!key) {
            return;
        }

        if (pressed) {
            if (button_pressed) {
                button_pressed(userdata_, static_cast<std::uint32_t>(key));
            }
        } else if (button_released) {
            button_released(userdata_, static_cast<std::uint32_t>(key));
        }
    }

    void emu_window_sdl2::handle_controller_axis(const std::uint8_t axis, const std::int16_t value, const SDL_JoystickID which) {
        // ZL / ZR 在 Switch 上不是按键而是「扳机轴」（0 / 32767），
        // 这里按阈值转成 * 和 #。
        if (axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT || axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT) {
            const bool is_left = (axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT);
            const bool pressed = (value > 16384);
            bool &slot = trigger_state_[is_left ? 0 : 1];

            if (pressed == slot)
                return;

            slot = pressed;

            // EQUALS -> '*'，MINUS -> '#'（见 start_one 里的默认键位表）
            const std::uint32_t key = is_left ? SDLK_EQUALS : SDLK_MINUS;

            if (pressed) {
                if (button_pressed)
                    button_pressed(userdata_, key);
            } else if (button_released) {
                button_released(userdata_, key);
            }

            return;
        }

        // 左右摇杆功能相同：都当方向键用
        const bool is_x_axis = (axis == SDL_CONTROLLER_AXIS_LEFTX) || (axis == SDL_CONTROLLER_AXIS_RIGHTX);
        const bool is_y_axis = (axis == SDL_CONTROLLER_AXIS_LEFTY) || (axis == SDL_CONTROLLER_AXIS_RIGHTY);

        if (!is_x_axis && !is_y_axis) {
            return;
        }

        // 槽位：左摇杆 0=上 1=下 2=左 3=右；右摇杆顺延到 4~7
        const bool is_right_stick = (axis == SDL_CONTROLLER_AXIS_RIGHTX)
            || (axis == SDL_CONTROLLER_AXIS_RIGHTY);
        const int slot_base = (is_right_stick ? 4 : 0) + (is_x_axis ? 2 : 0);

        const int neg_slot = slot_base;
        const int pos_slot = slot_base + 1;

        // **迟滞（hysteresis）+ 同手柄归属 + 松开冷却**：
        //   - 按下阈值 20000（~61% 推幅）、松开阈值 6500（~20% 推幅），充分吸收摇杆回弹抖动；
        //   - 只允许按下该方向的同一个控制器实例（which）触发松开，避免多 pad 槽位互相翻转；
        //   - 松开后 100ms 内禁止同方向再次触发，彻底杜绝单次拨动连发两次。
        constexpr std::int16_t PRESS_THRESHOLD = 20000;
        constexpr std::int16_t RELEASE_THRESHOLD = 6500;
        constexpr std::uint32_t STICK_REPRESS_COOLDOWN_MS = 100;

        const std::uint32_t now_ms = SDL_GetTicks();

        const bool neg_held = stick_dpad_state_[neg_slot];
        const bool pos_held = stick_dpad_state_[pos_slot];

        bool want_negative = neg_held
            ? (value < -RELEASE_THRESHOLD)
            : ((value < -PRESS_THRESHOLD) && (now_ms - stick_last_release_ms_[neg_slot] >= STICK_REPRESS_COOLDOWN_MS));

        bool want_positive = pos_held
            ? (value > RELEASE_THRESHOLD)
            : ((value > PRESS_THRESHOLD) && (now_ms - stick_last_release_ms_[pos_slot] >= STICK_REPRESS_COOLDOWN_MS));

        // 已经由某个手柄实例按下时，忽略其他空闲槽位上报的回零事件
        if (neg_held && !want_negative && (which != -1) && (stick_owner_[neg_slot] != -1) && (stick_owner_[neg_slot] != which)) {
            want_negative = true;
        }
        if (pos_held && !want_positive && (which != -1) && (stick_owner_[pos_slot] != -1) && (stick_owner_[pos_slot] != which)) {
            want_positive = true;
        }

        const int neg_key = is_x_axis ? SDLK_LEFT : SDLK_UP;
        const int pos_key = is_x_axis ? SDLK_RIGHT : SDLK_DOWN;

        if (want_negative != stick_dpad_state_[neg_slot]) {
            stick_dpad_state_[neg_slot] = want_negative;

            // 标记这次方向输入来自摇杆：前端据此发「方向键」而不是 2/4/6/8
            stick_arrow_pending_ = true;

            if (want_negative) {
                stick_owner_[neg_slot] = which;
                if (button_pressed) {
                    button_pressed(userdata_, static_cast<std::uint32_t>(neg_key));
                }
            } else {
                stick_owner_[neg_slot] = -1;
                stick_last_release_ms_[neg_slot] = now_ms;
                if (button_released) {
                    button_released(userdata_, static_cast<std::uint32_t>(neg_key));
                }
            }
        }

        if (want_positive != stick_dpad_state_[pos_slot]) {
            stick_dpad_state_[pos_slot] = want_positive;

            stick_arrow_pending_ = true;

            if (want_positive) {
                stick_owner_[pos_slot] = which;
                if (button_pressed) {
                    button_pressed(userdata_, static_cast<std::uint32_t>(pos_key));
                }
            } else {
                stick_owner_[pos_slot] = -1;
                stick_last_release_ms_[pos_slot] = now_ms;
                if (button_released) {
                    button_released(userdata_, static_cast<std::uint32_t>(pos_key));
                }
            }
        }
    }

    void emu_window_sdl2::poll_events() {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            switch (event.type) {
            case SDL_QUIT:
                should_quit_ = true;
                if (close_hook)
                    close_hook(userdata_);
                break;

            case SDL_WINDOWEVENT:
                if (event.window.event == SDL_WINDOWEVENT_RESIZED ||
                    event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
                    if (resize_hook) {
                        int w, h;
                        SDL_GL_GetDrawableSize(sdl_window_, &w, &h);
                        resize_hook(userdata_, vec2(w, h));
                    }
                }
                break;

            case SDL_KEYDOWN:
                if (!event.key.repeat && button_pressed) {
                    button_pressed(userdata_, static_cast<std::uint32_t>(event.key.keysym.sym));
                }
                break;

            case SDL_KEYUP:
                if (!event.key.repeat && button_released) {
                    button_released(userdata_, static_cast<std::uint32_t>(event.key.keysym.sym));
                }
                break;

            case SDL_MOUSEBUTTONDOWN:
                if (raw_mouse_event) {
                    int button = 0;
                    if (event.button.button == SDL_BUTTON_RIGHT) button = 1;
                    else if (event.button.button == SDL_BUTTON_MIDDLE) button = 2;
                    raw_mouse_event(userdata_, vec3(event.button.x, event.button.y, 0), button, 0, 0);
                }
                break;

            case SDL_MOUSEBUTTONUP:
                if (raw_mouse_event) {
                    int button = 0;
                    if (event.button.button == SDL_BUTTON_RIGHT) button = 1;
                    else if (event.button.button == SDL_BUTTON_MIDDLE) button = 2;
                    raw_mouse_event(userdata_, vec3(event.button.x, event.button.y, 0), button, 2, 0);
                }
                break;

            case SDL_MOUSEMOTION:
                if (raw_mouse_event) {
                    int button = -1;
                    if (event.motion.state & SDL_BUTTON_LMASK) button = 0;
                    else if (event.motion.state & SDL_BUTTON_RMASK) button = 1;
                    raw_mouse_event(userdata_, vec3(event.motion.x, event.motion.y, 0), button, 1, 0);
                }
                break;

            case SDL_CONTROLLERBUTTONDOWN:
                handle_controller_button(event.cbutton.button, true);
                break;

            case SDL_CONTROLLERBUTTONUP:
                handle_controller_button(event.cbutton.button, false);
                break;

            case SDL_CONTROLLERAXISMOTION:
                handle_controller_axis(event.caxis.axis, event.caxis.value, event.caxis.which);
                break;

            case SDL_CONTROLLERDEVICEADDED:
                open_controller();
                break;

            case SDL_CONTROLLERDEVICEREMOVED:
                close_controller();
                break;

            default:
                break;
            }
        }

        // ZL / ZR 兜底轮询。
        //
        // 在 Switch 上它们是「扳机轴」而不是按键，但实测有些固件/连接方式下
        // SDL 根本不发 CONTROLLERAXISMOTION（只在 GetAxis 查询时才看得到），
        // 于是 * / # 永远收不到。这里每帧主动读一次轴值，走同一套状态机。
        // **只轮询主控制器**。
        //
        // Switch 上 SDL 会枚举出 8 个 pad 槽位、全部能打开，但物理上是同一只手柄；
        // 如果对每个 pad 都轮询一遍，trigger_state_ 会被「这个 pad 按下 / 那个 pad
        // 没按」反复翻转，表现就是「按一下 ZL 连续触发好几次」。
        if (controller_) {
            handle_controller_axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT,
                SDL_GameControllerGetAxis(controller_, SDL_CONTROLLER_AXIS_TRIGGERLEFT));
            handle_controller_axis(SDL_CONTROLLER_AXIS_TRIGGERRIGHT,
                SDL_GameControllerGetAxis(controller_, SDL_CONTROLLER_AXIS_TRIGGERRIGHT));
        }
    }

    void emu_window_sdl2::shutdown() {
        close_controller();

        if (sdl_window_) {
            SDL_DestroyWindow(sdl_window_);
            sdl_window_ = nullptr;
        }
    }

    void emu_window_sdl2::set_fullscreen(const bool is_fullscreen) {
        if (sdl_window_) {
            SDL_SetWindowFullscreen(sdl_window_, is_fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
        }
    }

    bool emu_window_sdl2::should_quit() {
        return should_quit_;
    }

    void emu_window_sdl2::reset_quit() {
        should_quit_ = false;
    }

    void emu_window_sdl2::change_title(std::string title) {
        if (sdl_window_) {
            SDL_SetWindowTitle(sdl_window_, title.c_str());
        }
    }

    void emu_window_sdl2::swap_buffer() {
        // The gl_context (EGL/GLX) handles the actual buffer swap via
        // eglSwapBuffers/glXSwapBuffers. Nothing to do here.
    }

    vec2 emu_window_sdl2::window_size() {
        int w = 0, h = 0;
        if (sdl_window_)
            SDL_GetWindowSize(sdl_window_, &w, &h);
        return vec2(w, h);
    }

    vec2 emu_window_sdl2::window_fb_size() {
        int w = 0, h = 0;
        if (sdl_window_)
            SDL_GL_GetDrawableSize(sdl_window_, &w, &h);
        return vec2(w, h);
    }

    vec2d emu_window_sdl2::get_mouse_pos() {
        int x = 0, y = 0;
        SDL_GetMouseState(&x, &y);
        return vec2d({ static_cast<double>(x), static_cast<double>(y) });
    }

    bool emu_window_sdl2::get_mouse_button_hold(const int mouse_btt) {
        Uint32 state = SDL_GetMouseState(nullptr, nullptr);
        switch (mouse_btt) {
        case 0: return (state & SDL_BUTTON_LMASK) != 0;
        case 1: return (state & SDL_BUTTON_RMASK) != 0;
        case 2: return (state & SDL_BUTTON_MMASK) != 0;
        default: return false;
        }
    }

    void emu_window_sdl2::set_userdata(void *userdata) {
        userdata_ = userdata;
    }

    void *emu_window_sdl2::get_userdata() {
        return userdata_;
    }

    bool emu_window_sdl2::set_cursor(drivers::cursor *cur) {
        return true;
    }

    void emu_window_sdl2::cursor_visiblity(const bool visi) {
        cursor_visible_ = visi;
        SDL_ShowCursor(visi ? SDL_ENABLE : SDL_DISABLE);
    }

    bool emu_window_sdl2::cursor_visiblity() {
        return cursor_visible_;
    }

    drivers::window_system_info emu_window_sdl2::get_window_system_info() {
        drivers::window_system_info wsi;

        if (!sdl_window_) {
            wsi.type = drivers::window_system_type::headless;
            return wsi;
        }

        SDL_SysWMinfo wminfo;
        SDL_VERSION(&wminfo.version);

        if (!SDL_GetWindowWMInfo(sdl_window_, &wminfo)) {
            LOG_ERROR(FRONTEND_CMDLINE, "SDL_GetWindowWMInfo failed: {}", SDL_GetError());
            wsi.type = drivers::window_system_type::headless;
            return wsi;
        }

        switch (wminfo.subsystem) {
#if defined(SDL_VIDEO_DRIVER_X11)
        case SDL_SYSWM_X11:
            wsi.type = drivers::window_system_type::x11;
            wsi.display_connection = wminfo.info.x11.display;
            wsi.render_window = reinterpret_cast<void *>(wminfo.info.x11.window);
            wsi.render_surface = wsi.render_window;
            break;
#endif
#if defined(SDL_VIDEO_DRIVER_WAYLAND)
        case SDL_SYSWM_WAYLAND:
            wsi.type = drivers::window_system_type::wayland;
            wsi.display_connection = wminfo.info.wl.display;
            wsi.render_window = wminfo.info.wl.surface;
            wsi.render_surface = wsi.render_window;
            break;
#endif
#if defined(SDL_VIDEO_DRIVER_WINDOWS)
        case SDL_SYSWM_WINDOWS:
            wsi.type = drivers::window_system_type::windows;
            wsi.render_window = reinterpret_cast<void *>(wminfo.info.win.window);
            wsi.render_surface = wsi.render_window;
            break;
#endif
#if defined(SDL_VIDEO_DRIVER_COCOA)
        case SDL_SYSWM_COCOA:
            wsi.type = drivers::window_system_type::macOS;
            wsi.render_window = reinterpret_cast<void *>(wminfo.info.cocoa.window);
            wsi.render_surface = wsi.render_window;
            break;
#endif
        default:
            wsi.type = drivers::window_system_type::headless;
            break;
        }

        int w = 0, h = 0;
        SDL_GL_GetDrawableSize(sdl_window_, &w, &h);
        wsi.surface_width = static_cast<std::uint32_t>(w);
        wsi.surface_height = static_cast<std::uint32_t>(h);
        wsi.render_surface_scale = 1.0f;

        int window_w = 0;
        SDL_GetWindowSize(sdl_window_, &window_w, nullptr);
        if (window_w > 0)
            wsi.render_surface_scale = static_cast<float>(w) / static_cast<float>(window_w);

        return wsi;
    }
}
