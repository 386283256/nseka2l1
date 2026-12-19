/*
 * Copyright (c) 2018 EKA2L1 Team.
 * 
 * This file is part of EKA2L1 project 
 * (see bentokun.github.com/EKA2L1).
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

#include <algorithm>
#include <atomic>
#include <chrono>

#include <common/algorithm.h>
#include <common/configure.h>
#include <common/log.h>

#include <functional>
#include <kernel/kernel.h>
#if defined(__SWITCH__)
#include <cpu/switch_process_cache.h>
#include <common/cvt.h>
#endif
#include <kernel/scheduler.h>
#include <kernel/thread.h>
#include <kernel/timing.h>
#include <mem/mem.h>
#include <mem/mmu.h>
#include <mem/process.h>

namespace eka2l1::kernel {
    static std::atomic<std::uint64_t> g_sched_idle_wait_us{ 0 };
    static std::atomic<std::uint64_t> g_sched_idle_waits{ 0 };

    static std::atomic<std::uint64_t> g_sched_sleep_request_us{ 0 };
    static std::atomic<std::uint64_t> g_sched_sleep_requests{ 0 };

    static inline std::uint64_t sched_now_us() {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
                                              .count());
    }

    std::uint64_t scheduler_total_idle_wait_us() {
        return g_sched_idle_wait_us.load(std::memory_order_relaxed);
    }

    std::uint64_t scheduler_total_idle_waits() {
        return g_sched_idle_waits.load(std::memory_order_relaxed);
    }

    std::uint64_t scheduler_total_sleep_request_us() {
        return g_sched_sleep_request_us.load(std::memory_order_relaxed);
    }

    std::uint64_t scheduler_total_sleep_requests() {
        return g_sched_sleep_requests.load(std::memory_order_relaxed);
    }

    thread_scheduler::thread_scheduler(kernel_system *kern, ntimer *timing, arm::core *cpu)
        : kern(kern)
        , timing(timing)
        , run_core(cpu)
        , core_mmu(nullptr)
        , crr_thread(nullptr)
        , crr_process(nullptr) {
        wakeup_evt = timing->get_register_event("SchedulerWakeUpThread");

        if (wakeup_evt == -1) {
            wakeup_evt = timing->register_event("SchedulerWakeUpThread", [kern](std::uint64_t userdata, std::uint64_t cycles_late) {
                kernel::thread *thr = kern->get_by_id<kernel::thread>(static_cast<kernel::uid>(userdata));

                if (thr == nullptr) {
                    return;
                }

                thr->notify_sleep(0);
            });
        }

        // !!!
        std::fill(readys, readys + sizeof(readys) / sizeof(readys[0]), nullptr);
        idle_event.reset();
    }

    thread_scheduler::~thread_scheduler() {
        stop_idling();
    }

    void thread_scheduler::stop_idling() {
        if (kern->should_core_idle_when_inactive()) {
            idle_event.set();
        }
    }

    void thread_scheduler::switch_context(kernel::thread *oldt, kernel::thread *newt) {
        if (oldt) {
            oldt->real_time_active_end();
            run_core->save_context(oldt->ctx);

            if (oldt->state == thread_state::run) {
                oldt->state = thread_state::ready;
#if defined(__SWITCH__)
                // A JIT compilation yield may resume this same thread.
                // Preserve its remaining budget so equal-priority peers still run.
                if (oldt != newt)
#endif
                    oldt->time = oldt->timeslice;
            }

            oldt->decrease_access_count();
        }

        memory_system *mem = kern->get_memory_system();

        if (!core_mmu) {
            core_mmu = mem->get_mmu(run_core);
        }

        if (newt) {
            // cancel wake up
            // timing->unschedule_event(wakeup_evt, newt->unique_id());
            crr_thread = newt;
            crr_thread->state = thread_state::run;
            crr_thread->increase_access_count();
            crr_thread->real_time_active_begin();

            mem::mem_model_process *mm_process = crr_process ? crr_process->get_mem_model() : nullptr;

            if (crr_process != newt->owning_process()) {
                // Call the callbacks and release the process, no longerneed to read it
                kern->call_process_switch_callbacks(run_core, crr_process, newt->owning_process());

                if (crr_process)
                    crr_process->decrease_access_count();

                // Reference the use of the new process here
                crr_process = newt->owning_process();

                if (crr_process) {
                    crr_process->increase_access_count();
                    mm_process = crr_process->get_mem_model();
                } else {
                    mm_process = nullptr;
                }

                // 进程被强制 kill 之后（OSD 的「退出应用」走的就是这条路），
                // 内存模型可能已经被释放，get_mem_model() 返回空。
                // 这里直接解引用就是 2168-0002 Data Abort（PC 落在 switch_context）。
                // 宁可跳过地址空间切换，也不能把整个模拟器带崩。
                if (!mm_process) {
                    LOG_ERROR(KERNEL, "Switching to a process with no memory model (killed?), skip addr space switch");
                } else {
                    core_mmu->set_current_addr_space(mm_process->address_space_id());
                }

                run_core->flush_tlb();

#if defined(__SWITCH__)
                if (mm_process) {
                    // N-Gage keeps PlayServer and its player in different processes.
                    const bool player = crr_process->get_uid() == 0x20003B78u ||
                        common::lowercase_string(crr_process->raw_name()).rfind("ngiplay0x", 0) == 0;
                    arm::switch_process_cache(run_core, crr_process->unique_id(), player);
                } else {
                    run_core->clear_instruction_cache();
                }
#else
                run_core->clear_instruction_cache();
#endif
            }

            // oldt == newt 时（同一个线程继续跑）上面刚 save_context 过，
            // 这里再把同一份 ctx 写回 CPU 纯属浪费 —— 每次调度都要搬
            // 16 个通用寄存器 + 64 个 VFP 寄存器。跳过。
            if (oldt != newt) {
                run_core->load_context(crr_thread->ctx);
            }
            //LOG_TRACE(KERNEL, "Switched to {}", crr_thread->name());
        } else {
            // No current thread is eligible to run. Let the core that this scheduler currently handle sleeps.
            crr_thread = nullptr;

            // Let free access to kernel now
            if (kern->should_core_idle_when_inactive()) {
                kern->unlock();

                const std::uint64_t idle_begin = sched_now_us();

                // 不要无限期空等。
                //
                // 实机日志里这一类连续出现：
                //   Idle 3999 ms with no runnable thread, 17 threads: PlayServer(st=3) ...
                // PlayServer 明明是 ready，却因为「丢链」不在 readys[] 里，
                // 于是模拟器一路睡到下一个定时器事件（4 秒）才醒 —— 表现就是
                // N-Gage 界面每隔几秒僵一次，整机操作都跟不上。
                //
                // 改成 5ms 醒一次：醒来后下面会跑 find_lost_ready_thread() 把
                // 丢失的 ready 线程重新入队，最坏也就多等 5ms。
                idle_event.wait_for(5000);

                const std::uint64_t idle_lasted = sched_now_us() - idle_begin;
                g_sched_idle_wait_us.fetch_add(idle_lasted, std::memory_order_relaxed);
                g_sched_idle_waits.fetch_add(1, std::memory_order_relaxed);

                idle_event.reset();
                kern->lock();

                // 诊断：一段「没有可运行线程」的空等居然持续了几十/几百毫秒，
                // 但 guest 并没有请求睡这么久 —— 这时把所有线程的状态打出来，
                // 一眼就能看出是谁卡住了、卡在哪个状态。每秒最多打一条。
                if (idle_lasted > 50000) {
                    static std::uint64_t last_dump_us = 0;

                    if (sched_now_us() - last_dump_us > 1000000) {
                        last_dump_us = sched_now_us();

                        std::string desc;
                        std::size_t total = 0;

                        for (auto &obj : kern->get_thread_list()) {
                            kernel::thread *thr = reinterpret_cast<kernel::thread *>(obj.get());
                            if (!thr) {
                                continue;
                            }

                            total++;
                            desc += thr->name();
                            desc += "(st=";
                            desc += std::to_string(static_cast<int>(thr->state));
                            desc += ") ";
                        }

                        LOG_WARN(KERNEL, "Idle {} ms with no runnable thread, {} threads: {}",
                            idle_lasted / 1000, total, desc);
                    }
                }
            }
        }
    }

    // A process may still be referenced by IPC, timers or logons long after
    // process::kill has released its address space. Never dispatch it again.
    static bool can_dispatch(kernel::thread *thr) {
        if (!thr || thr->current_state() == thread_state::stop ||
            thr->get_exit_type() != entity_exit_type::pending)
            return false;
        auto *owner = thr->owning_process();
        return owner && owner->get_exit_type() == entity_exit_type::pending &&
            (owner->is_kernel_process() || owner->get_mem_model());
    }

    kernel::thread *thread_scheduler::next_ready_thread() {
        if (ready_mask[0] != 0) {
            // Check the most significant bit and get the non-empty read queue
            int non_empty = common::find_most_significant_bit_one(ready_mask[0]);

            if (non_empty > 0) {
                return readys[non_empty - 1];
            }
        }

        if (ready_mask[1] != 0) {
            const int non_empty = common::find_most_significant_bit_one(ready_mask[1]);

            if (non_empty > 0) {
                return readys[non_empty + 31];
            }
        }

        // 兜底：位图（ready_mask）和 readys[] 可能不同步。
        // 实测游戏内出现过 ready_mask 全 0、但 readys[] 里明明还有一条
        // state == ready 的线程（日志 "Idle 4715 ms with no runnable thread"，
        // 线程状态 st=3 就是 ready）。此时上面的快路径返回 nullptr，
        // switch_context 就把模拟器线程挂到 idle_event 上空等好几秒。
        //
        // 这里直接扫 readys[]，顺便把位图修回来，让后续重新走快路径。
        // 只接受真正 ready/run 的线程，避免调度到还在 wait 的残留项。
        for (int pri = 63; pri >= 0; pri--) {
            kernel::thread *candidate = readys[pri];

            if (!candidate) {
                continue;
            }

            if (candidate->state != thread_state::ready && candidate->state != thread_state::run) {
                continue;
            }

            static std::uint64_t last_report_us = 0;
            if (sched_now_us() - last_report_us > 1000000) {
                last_report_us = sched_now_us();
                LOG_WARN(KERNEL, "Scheduler: ready_mask desynced (readys[{}] = '{}' state {}), repaired",
                    pri, candidate->name(), static_cast<int>(candidate->state));
            }

            ready_mask[pri >> 5] |= (1 << (pri & 31));
            return candidate;
        }

        return nullptr;
    }

    /*
     * 兜底修复「状态是 ready，却不在就绪队列里」的线程。
     *
     * 成因：switch_context() 在 oldt->state == run 时会把它置成 ready
     * （同时把时间片还回去），但**不会**把它重新塞回 readys[]；而
     * dewait() 遇到 state == ready 会直接 return false，也拒绝帮它排队。
     * 于是只要某条路径把它从队列里摘下、状态却留在/变成 ready，
     * 它就再也不会被 next_ready_thread() 看到 —— 模拟器线程一路
     * idle_event.wait()，实测能空等好几秒（日志里
     * "Idle 5194 ms ... Main(st=3, 3=ready)" 就是它），帧率直接掉到个位数。
     */
    kernel::thread *thread_scheduler::find_lost_ready_thread() {
        // 只要「状态是 ready、又不是当前正在跑的线程」，就算丢失。
        //
        // 早先这里还要求 scheduler_link 两个指针都为空（= 完全没进过队列）。
        // 但实机（退出应用再启动新应用时）出现过另一种形态：线程仍然挂在某条
        // 环形链表上，可 readys[] 的头指针已经把它甩掉了 —— 此时 next_ready_thread()
        // 扫不到、旧检查也匹配不上，模拟器就空等十几秒
        // （日志：`Idle 10112 ms with no runnable thread, ... Main(st=3)`）。
        // 调用点已经保证「确实一个可运行线程都找不到」，所以这里放宽是安全的。
        for (auto &obj : kern->get_thread_list()) {
            kernel::thread *thr = reinterpret_cast<kernel::thread *>(obj.get());

            if (!thr) {
                continue;
            }

            // 注意：**不能排除 crr_thread**。
            // 实机日志里空等的正是它自己（`Main(st=3)`）：它状态已经是 ready，
            // 却已经从 readys[] 里掉出去了 —— 调用点本来就在「一个可运行线程都
            // 找不到」的前提下，所以当前线程也在 ready 的话，它同样值得被重新入队。
            if (thr->state == thread_state::ready && can_dispatch(thr)) {
                return thr;
            }
        }

        return nullptr;
    }

    void thread_scheduler::reschedule() {
        kernel::thread *crr_thread = current_thread();
        kernel::thread *next_thread = next_ready_thread();

        if (!next_thread) {
            kernel::thread *lost = find_lost_ready_thread();

            if (lost) {
                static std::uint64_t last_report_us = 0;

                if (sched_now_us() - last_report_us > 1000000) {
                    last_report_us = sched_now_us();
                    LOG_WARN(KERNEL, "Scheduler: thread '{}' is ready but was not queued, requeueing",
                        lost->name());
                }

                // 线程可能还挂在某条已被甩掉的环形链表上，先把它**缝出去**再入队。
                //
                // 注意不能直接把 next/previous 置空：如果它还挂在别的节点之间，
                // 其他线程的 scheduler_link 仍然指着它，链表出现「指向 nullptr 的节点」，
                // 之后时间片轮转那段会把 readys[pri] 整条丢掉（ready_mask 却还是 1），
                // 该优先级队列就彻底断链 —— 实机表现为「某段时间后不再切换线程」。
                if (lost->scheduler_link.next && lost->scheduler_link.previous) {
                    lost->scheduler_link.next->scheduler_link.previous = lost->scheduler_link.previous;
                    lost->scheduler_link.previous->scheduler_link.next = lost->scheduler_link.next;
                }

                lost->scheduler_link.next = nullptr;
                lost->scheduler_link.previous = nullptr;

                queue_thread_ready(lost);
                next_thread = next_ready_thread();
            }
        }

        if (next_thread && next_thread->time == 0) {
            // Restart the time
            kernel::thread *old_friend = next_thread;
            next_thread->time = next_thread->timeslice;

            // 链表指针可能已被置空（历史遗留 / 摘链路径），这里必须先判空：
            // 一旦把 readys[pri] 赋成 nullptr，而 ready_mask 对应位仍然是 1，
            // 这条优先级队列就再也取不到线程了。
            if (next_thread->scheduler_link.next && next_thread->scheduler_link.previous
                && (next_thread->scheduler_link.next != next_thread
                    || next_thread->scheduler_link.previous != next_thread)) {
                // Move it to the end, and get the new thread next to it.
                readys[next_thread->real_priority] = next_thread->scheduler_link.next;
                next_thread = next_thread->scheduler_link.next;
            } else {
                // Deque the thread from ready queue in order to get the next highest priority and ready thread
                dequeue_thread_from_ready(next_thread);

                next_thread = next_ready_thread();
                queue_thread_ready(old_friend);
            }

            if (!next_thread && kern->should_core_idle_when_inactive()) {
                // Use our old outdated friend, it seems only one thread exists
                next_thread = old_friend;
            }
        }

        // Also check the round-robin successor selected above. A late mutex
        // signal can mark an already terminated thread ready again.
        while (next_thread && !can_dispatch(next_thread)) {
            dequeue_thread_from_ready(next_thread);
            next_thread->state = thread_state::stop;
            next_thread = next_ready_thread();
        }
        switch_context(crr_thread, next_thread);
    }

    void thread_scheduler::queue_thread_ready(kernel::thread *thr) {
        // If the ready queue at the target's thread priority is empty, add it
        if (readys[thr->real_priority] == nullptr) {
            readys[thr->real_priority] = thr;
            ready_mask[thr->real_priority >> 5] |= (1 << (thr->real_priority & 31));

            thr->scheduler_link.next = thr;
            thr->scheduler_link.previous = thr;

            // Well no need to idle anymore :D
            if (kern->should_core_idle_when_inactive() && !crr_thread)
                idle_event.set();

            return;
        }

        // Add it to the end.
        // The first thread in the queue has previous link linked to the last element
        thr->scheduler_link.previous = readys[thr->real_priority]->scheduler_link.previous;

        // Since our target thread is the last in the ready queue, the next pointer of our target thread
        // should points to the beginning of the ready queue
        thr->scheduler_link.next = readys[thr->real_priority];

        thr->scheduler_link.previous->scheduler_link.next = thr;
        readys[thr->real_priority]->scheduler_link.previous = thr;

        // Well no need to idle anymore :D
        if (kern->should_core_idle_when_inactive() && !crr_thread)
            idle_event.set();
    }

    void thread_scheduler::dequeue_thread_from_ready(kernel::thread *thr) {
        // Links are authoritative even if the mask is temporarily stale.
        if (!thr->scheduler_link.next || !thr->scheduler_link.previous) {
            if (readys[thr->real_priority] == thr) {
                readys[thr->real_priority] = nullptr;
                ready_mask[thr->real_priority >> 5] &= ~(1u << (thr->real_priority & 31));
            }
            thr->scheduler_link.next = thr->scheduler_link.previous = nullptr;
            return;
        }

        if (thr->scheduler_link.next == thr && thr->scheduler_link.previous == thr) {
            // Only one thread left for the queue. Empty the queue
            thr->scheduler_link.next = nullptr;
            thr->scheduler_link.previous = nullptr;

            readys[thr->real_priority] = nullptr;
            ready_mask[thr->real_priority >> 5] &= ~(1 << (thr->real_priority & 31));

            return;
        }

        // Dequeue
        thr->scheduler_link.next->scheduler_link.previous = thr->scheduler_link.previous;
        thr->scheduler_link.previous->scheduler_link.next = thr->scheduler_link.next;

        if (thr == readys[thr->real_priority]) {
            // The ready queue at the priority has the target thread as first element, before
            // it being removed. So let's set the first element to next robin-rounded thread
            // of the target thread
            readys[thr->real_priority] = thr->scheduler_link.next;
        }

        // Empty the link
        thr->scheduler_link.next = nullptr;
        thr->scheduler_link.previous = nullptr;
    }

    // Put the thread into the ready queue to run in the next core timing yeid
    bool thread_scheduler::schedule(kernel::thread *thr) {
        if (!can_dispatch(thr)) return false;
        if (thr->state == thread_state::run || thr->state == thread_state::ready || thr->state == thread_state::hold_mutex_pending) {
            return false;
        }

        thr->state = thread_state::ready;

        queue_thread_ready(thr);
        kern->prepare_reschedule();

        return true;
    }

    bool thread_scheduler::sleep(kernel::thread *thr, uint32_t sl_time, const bool deque) {
        if (crr_thread != thr) {
            return false;
        }

        if (deque) {
            // It's already waiting
            if (thr->state == thread_state::wait || thr->state == thread_state::ready) {
                return false;
            }

            thr->state = thread_state::wait;
            dequeue_thread_from_ready(thr);
        }

        // Schedule the thread to be waken up
        g_sched_sleep_request_us.fetch_add(sl_time, std::memory_order_relaxed);
        g_sched_sleep_requests.fetch_add(1, std::memory_order_relaxed);

        timing->schedule_event(static_cast<std::uint64_t>(sl_time), wakeup_evt, thr->unique_id());

        return true;
    }

    void thread_scheduler::unschedule_wakeup() {
        timing->unschedule_event(wakeup_evt, crr_thread->unique_id());
    }

    bool thread_scheduler::wait(kernel::thread *thr) {
        // It's already waiting
        if (thr->state == thread_state::wait || thr->state == thread_state::ready
            || thr->state == thread_state::wait_fast_sema || thr->state == thread_state::wait_mutex) {
            return false;
        }

        dequeue_thread_from_ready(thr);
        kern->prepare_reschedule();

        return true;
    }

    bool thread_scheduler::dewait(kernel::thread *thr) {
        if (!can_dispatch(thr)) return false;
        if (thr->scheduler_link.next != nullptr || thr->scheduler_link.previous != nullptr) {
            return false;
        }

        switch (thr->state) {
        case thread_state::ready:
        case thread_state::run:
        case thread_state::stop:
            return false;

        default:
            break;
        }

        thr->state = thread_state::ready;
        thr->time = thr->timeslice;

        queue_thread_ready(thr);

        kern->prepare_reschedule();

        return true;
    }

    void thread_scheduler::unschedule(kernel::thread *thr) {
        if (thr->scheduler_link.next == nullptr && thr->scheduler_link.previous == nullptr) {
            return;
        }

        dequeue_thread_from_ready(thr);
    }

    bool thread_scheduler::stop(kernel::thread *thr) {
        if (wakeup_evt)
            timing->unschedule_event(wakeup_evt, thr->unique_id());

        // A sleeping thread is normally *already* off the ready queue.
        // It still has to enter stop, otherwise a late completion revives it.
        unschedule(thr);
        thr->state = thread_state::stop;

        if (crr_thread == thr) {
            kern->prepare_reschedule();
        }

        return true;
    }
}
