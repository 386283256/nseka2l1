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

#pragma once

#include <drivers/graphics/emu_window.h>
#include <SDL2/SDL.h>

namespace eka2l1::sdl {
    class emu_window_sdl2 : public drivers::emu_window {
    public:
        emu_window_sdl2();
        ~emu_window_sdl2() override;

        void init(std::string title, vec2 size, const std::uint32_t flags) override;
        void poll_events() override;
        void shutdown() override;
        void set_fullscreen(const bool is_fullscreen) override;
        bool should_quit() override;
        void reset_quit();
        void change_title(std::string title) override;

        void swap_buffer() override;

        vec2 window_size() override;
        vec2 window_fb_size() override;
        vec2d get_mouse_pos() override;

        bool get_mouse_button_hold(const int mouse_btt) override;
        void set_userdata(void *userdata) override;
        void *get_userdata() override;

        bool set_cursor(drivers::cursor *cur) override;
        void cursor_visiblity(const bool visi) override;
        bool cursor_visiblity() override;

        drivers::window_system_info get_window_system_info() override;

        SDL_Window *get_sdl_window() { return sdl_window_; }

        /**
         * @brief 主动把手柄打开。
         *
         * `SDL_CONTROLLERBUTTONDOWN` 只会为「已打开」的手柄产生，而打开动作原本
         * 只在 `init()` 和 `poll_events()` 的 `SDL_CONTROLLERDEVICEADDED` 分支里做。
         * Switch 主界面是自己 `SDL_PollEvent` 抽事件、不走 `poll_events()` 的，
         * 加上 `init()` 时 Switch 的 joystick 子系统还没把 8 个 pad 枚举出来，
         * 结果 controller_ 一直是空 → 主界面一个按键都收不到。
         */
        void ensure_controller() { open_controller(); }
        bool has_controller() const { return controller_ != nullptr; }

        /// 手柄某个按键当前是否真的按着（用于「长按」这类判定，
        /// 不能只信按下/松开事件 —— 事件可能被某个模态界面吃掉）
        bool is_button_down(const int button) const {
            if (!controller_) {
                return false;
            }

            return SDL_GameControllerGetButton(controller_,
                static_cast<SDL_GameControllerButton>(button)) != 0;
        }

    private:
        SDL_Window *sdl_window_;
        void *userdata_;
        bool should_quit_;
        bool cursor_visible_;

        /// 手柄：Switch 上主要靠它操作，键位在 poll_events 中映射成 SDL keycode
        SDL_GameController *controller_;
        /// 摇杆虚拟方向键状态：左摇杆 0~3、右摇杆 4~7（各为 上/下/左/右）
        bool stick_dpad_state_[8] = { false, false, false, false, false, false, false, false };
        /// 当前按下该摇杆方向的控制器实例 ID（-1 表示未按下），防止多手柄槽位互相干扰
        SDL_JoystickID stick_owner_[8] = { -1, -1, -1, -1, -1, -1, -1, -1 };
        /// 上次松开该摇杆方向的时间戳（ms），用于防回弹抖动
        std::uint32_t stick_last_release_ms_[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };

        /// 当前这次方向输入是「摇杆」产生还是「十字键」产生。
        /// 十字键在应用内发 2/4/6/8，摇杆则发真正的方向键 —— 前端需要区分。
        bool stick_arrow_pending_ = false;

    public:
        /// 取走并清除「这次输入来自摇杆」的标记
        bool take_stick_arrow_flag() {
            const bool value = stick_arrow_pending_;
            stick_arrow_pending_ = false;
            return value;
        }

    private:
        bool trigger_state_[2] = { false, false };  ///< ZL / ZR（Switch 上以扳机轴上报，映射成 * / #）

        void open_controller();
        void close_controller();
        void handle_controller_button(const std::uint8_t button, const bool pressed);
        void handle_controller_axis(const std::uint8_t axis, const std::int16_t value, const SDL_JoystickID which = -1);
    };
}
