/*
 * Copyright (c) 2024 EKA2L1 Team / nseka2l1 port.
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

#include <cstddef>
#include <functional>
#include <string>

#if defined(__SWITCH__)
// SDL_ttf 的字体对象前置声明（全局作用域，和 SDL_ttf.h 里的 struct _TTF_Font 是同一个）
struct _TTF_Font;
#endif

namespace eka2l1::sdl {
#if defined(__SWITCH__)
    /// Switch 数据根目录（SD 卡上的可写目录）
    static constexpr const char *SWITCH_DATA_ROOT = "sdmc:/switch/nseka2l1";

    /// 默认给模拟器线程分配的栈大小（8 MB）
    static constexpr std::size_t SWITCH_THREAD_STACK_SIZE = 8 * 1024 * 1024;

    /**
     * @brief 带显式栈大小的线程封装。
     *
     * 为什么不能用 std::thread：
     * devkitA64 的 libsysbase 里 `__syscall_thread_create` 在
     * `stack_size == 0` 时会兜底成 0x20000（128 KB），而 std::thread
     * 总是以 NULL attr 调 pthread_create，正好走这条兜底路径。
     * 128 KB 对模拟器主循环（解释器递归 + SDL + 内核调度）来说远远不够，
     * 会直接踩栈导致 Data Abort，因此这里显式 pthread_attr_setstacksize。
     */
    class emu_thread {
    public:
        emu_thread() = default;
        ~emu_thread();

        emu_thread(const emu_thread &) = delete;
        emu_thread &operator=(const emu_thread &) = delete;

        /// 启动线程，失败返回 false（可通过 errno 查看原因）
        bool start(std::function<void()> fn, std::size_t stack_size = SWITCH_THREAD_STACK_SIZE);

        /// 等待线程结束；未启动或已 join 时为空操作
        void join();

        /// 放弃这个线程：不等它结束，直接放手（用于「guest 把模拟器线程拖死」）。
        /// 之后可以再次 start()。
        void detach();

        bool joinable() const {
            return joinable_;
        }

    private:
        // newlib 的 pthread_t 就是 struct __pthread_t *，这里用 void * 存，
        // 免得头文件里为了一个指针去拉 pthread.h
        void *handle_ = nullptr;
        bool joinable_ = false;
    };

    /**
     * @brief 初始化 Switch 运行环境。
     *
     * 依次完成：romfs 挂载（打包在 .nro 里的资源）、SD 卡目录创建、
     * 工作目录切换到数据根目录。必须在 SDL_Init 之前调用。
     *
     * @return 成功返回 true。
     */
    bool switch_platform_init();

    /// 释放 romfs 等系统资源
    void switch_platform_exit();

    /// 数据根目录（已保证存在）
    std::string switch_data_root();

    /// 当前显示模式下的建议窗口尺寸
    void switch_window_size(int *width, int *height);

    /**
     * @brief 打开 Switch 系统共享字体（pl:u 服务）。
     *
     * 桌面端 load_launcher_font() 找的是 /usr/share/fonts，Switch 上不存在，
     * 这里改用 libnx 的共享字体。返回的 TTF_Font 由调用方 TTF_CloseFont。
     *
     * @param pt_size 字号
     * @return 成功返回字体对象，失败返回 nullptr。
     */
    _TTF_Font *switch_load_ui_font(int pt_size);

    /**
     * @brief 打开 Switch 的 CJK 补充字体（简体中文优先，其次繁体）。
     *
     * 系统共享字体是拆开存的：Standard 那一支覆盖拉丁/日文假名和常用汉字，
     * 但**简体中文专用字形**（例如「弹」「术」「乐」这类简化字）只存在于
     * ChineseSimplified 那一支里。所以中文要正确显示必须再挂一支 CJK 字体。
     *
     * 注意：这支字体通常**不含拉丁字母**，不能单独当主字体用，
     * 只能作为缺字时的补充（见 main.cpp 的 draw_text_with_cjk_fallback）。
     *
     * @param pt_size 字号
     * @return 成功返回字体对象，失败（系统没装中文共享字体）返回 nullptr。
     */
    _TTF_Font *switch_load_cjk_font(int pt_size);
#endif
}
