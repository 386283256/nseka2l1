/*
 * Copyright (c) 2020 EKA2L1 Team.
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

#include <common/queue.h>
#include <common/sync.h>
#include <common/time.h>

#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace eka2l1 {
    using mhz_change_callback = std::function<void()>;
    using timed_callback = std::function<void(uint64_t, int)>;

    enum {
        MAX_SLICE_LENGTH = 20000,
        INITIAL_SLICE_LENGTH = 20000
    };

    enum realtime_level {
        realtime_level_low = 0,
        realtime_level_mid = 1,
        realtime_level_high = 2
    };

    struct event_type {
        timed_callback callback;
        std::string name;
    };

    struct event {
        int event_type;
        uint64_t event_time;
        uint64_t event_user_data;
    };

    namespace common {
        class chunkyseri;
    }

    class ntimer;

    /**
     * @brief 定时器事件的实际触发延迟（诊断用）。
     *
     * 每次 `ntimer::advance()` 触发一个到期事件时，记下
     * `now - event_time`（微秒）。guest 的低帧率如果是「定时器迟到」造成的
     * —— 例如宿主条件变量/时钟粒度粗，或者定时器线程被别的东西拖住 ——
     * 这两个数会直接暴露出来（平均延迟几十毫秒就是它）。
     */
    std::uint64_t ntimer_total_event_late_us();
    std::uint64_t ntimer_total_event_fired();
    std::uint64_t ntimer_total_event_late_over_5ms();

    /**
     * @brief Nanokernel timer.
     */
    class ntimer {
    private:
        std::vector<event> events_;
        std::mutex lock_;

        common::event new_event_evt_;
        common::event pause_evt_;

        std::unique_ptr<common::teletimer> teletimer_;
        std::unique_ptr<std::thread> timer_thread_; ///< Timer thread to executes callbacks

        std::vector<event_type> event_types_;
        std::uint32_t CPU_HZ_;

        std::atomic<bool> should_stop_;
        std::atomic<bool> should_paused_;

        common::high_resolution_timer_period_guard res_guard_;
        realtime_level acc_level_;

    protected:
        void loop();
        void wipeout();

    public:
        explicit ntimer(const std::uint32_t cpu_hz);
        ~ntimer();

        void reset();

        inline int64_t ms_to_cycles(int ms) {
            return CPU_HZ_ / 1000 * ms;
        }

        inline int64_t ms_to_cycles(uint64_t ms) {
            return CPU_HZ_ / 1000 * ms;
        }

        inline int64_t ms_to_cycles(float ms) {
            return (int64_t)(CPU_HZ_ * ms * (0.001f));
        }

        inline int64_t ms_to_cycles(double ms) {
            return (int64_t)(CPU_HZ_ * ms * (0.001));
        }

        inline int64_t us_to_cycles(float us) {
            return (int64_t)(CPU_HZ_ * us * (0.000001f));
        }

        inline int64_t us_to_cycles(int us) {
            return (CPU_HZ_ / 1000000 * (int64_t)us);
        }

        inline int64_t us_to_cycles(int64_t us) {
            return (CPU_HZ_ / 1000000 * us);
        }

        inline int64_t us_to_cycles(uint64_t us) {
            return (int64_t)(CPU_HZ_ / 1000000 * us);
        }

        inline int64_t cycles_to_us(int64_t cycles) {
            return cycles / (CPU_HZ_ / 1000000);
        }

        inline int64_t ns_to_cycles(uint64_t us) {
            return (int64_t)(CPU_HZ_ / 1000000000 * us);
        }

        const std::uint64_t ticks();
        const std::uint64_t microseconds();

        bool is_paused() const;
        void set_paused(const bool should_pause);

        /**
         * @brief       Advance the timer.
         * @returns     Nanoseconds to next timer.
         */
        std::optional<std::uint64_t> advance();

        int register_event(const std::string &name, timed_callback callback);
        int get_register_event(const std::string &name);
        void unregister_all_events();
        void remove_event(int event_type);

        void schedule_event(int64_t us_into_future, int event_type, std::uint64_t userdata);
        bool unschedule_event(int event_type, uint64_t userdata);

        bool set_clock_frequency_mhz(const std::uint32_t cpu_mhz);
        std::uint32_t get_clock_frequency_mhz();

        void set_realtime_level(const realtime_level lvl);
        realtime_level get_realtime_level() const {
            return acc_level_;
        }
    };

    realtime_level get_realtime_level_from_string(const char *c);
    const char *get_string_of_realtime_level(const realtime_level lvl);
}
