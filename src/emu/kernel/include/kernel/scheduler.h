/*
 * Copyright (c) 2018 EKA2L1 Team.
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

#include <cpu/arm_factory.h>

#include <common/configure.h>
#include <common/container.h>
#include <common/queue.h>
#include <common/sync.h>

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <queue>
#include <tuple>
#include <vector>

namespace eka2l1 {
    class ntimer;
    class kernel_system;

    namespace kernel {
        class thread;
        class process;
    }

    struct thread_comparator {
        bool operator()(const kernel::thread *x, const kernel::thread *y) const;
    };

    namespace kernel {
        enum class thread_state;
        using uid = std::uint64_t;

        /**
         * @brief 调度器空闲等待的累计统计（诊断用）。
         *
         * 所有 guest 线程都在 wait（等定时器 / 等信号量）时，模拟器线程会阻塞在
         * thread_scheduler::switch_context 的 idle_event 上。这段时间既不算执行指令，
         * 也不算在 SVC 里，但会被前端算进「busy」—— 所以单看 busy 会误判成
         * 「卡在 loop() 里」。把 idle 单独量出来，才能判断低帧率到底是
         * 「guest 在等」还是「emulator 在干重活」。
         */
        std::uint64_t scheduler_total_idle_wait_us();
        std::uint64_t scheduler_total_idle_waits();

        /**
         * @brief guest 线程主动请求的睡眠时长累计（诊断用）。
         *
         * 和 `scheduler_total_idle_wait_us()` 对比：
         *   - 两者接近 → guest 就是要求睡这么久（定时器准时），慢的原因在别处；
         *   - 实际 idle 远大于请求值 → 定时器投递迟到 / 被别的线程拖住。
         */
        std::uint64_t scheduler_total_sleep_request_us();
        std::uint64_t scheduler_total_sleep_requests();

        class thread_scheduler {
        private:
            kernel::thread *readys[64];
            std::uint32_t ready_mask[2]{ 0, 0 };

            kernel::thread *crr_thread;
            kernel::process *crr_process;

            ntimer *timing;
            kernel_system *kern;
            arm::core *run_core;

            mem::mmu_base *core_mmu;

            int wakeup_evt;
            int yield_evt;
            std::uint32_t ticks_yield;

            common::event idle_event;

        protected:
            kernel::thread *next_ready_thread();

            /// 找出一条「状态是 ready 但不在就绪队列里」的线程（调度器丢线程的兜底）。
            kernel::thread *find_lost_ready_thread();

            void switch_context(kernel::thread *oldt, kernel::thread *newt);
            void call_process_switch_callbacks(kernel::process *old, kernel::process *new_one);

        public:
            // The constructor also register all the needed event
            explicit thread_scheduler(kernel_system *kern, ntimer *timing, arm::core *cpu);
            ~thread_scheduler();

            void stop_idling();

            void queue_thread_ready(kernel::thread *thr);
            void dequeue_thread_from_ready(kernel::thread *thr);

            void reschedule();
            void unschedule_wakeup();
            bool schedule(kernel::thread *thread);
            bool sleep(kernel::thread *thr, uint32_t sl_time, const bool deque = true);
            bool wait(kernel::thread *thr);
            bool dewait(kernel::thread *thr);
            void unschedule(kernel::thread *thr);
            bool stop(kernel::thread *thr);

            bool should_terminate() {
                return false;
            }

            kernel::thread *current_thread() const {
                return crr_thread;
            }

            kernel::process *current_process() const {
                return crr_process;
            }
        };
    }
}
