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

#include <cpu/arm_interface.h>
#include <cpu/dyncom/arm_dyncom.h>

#include <dynarmic/interface/A32/a32.h>
#include <dynarmic/interface/A32/config.h>
#include <dynarmic/interface/exclusive_monitor.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <unordered_map>
#include <vector>

namespace eka2l1 {
    class ntimer;

    namespace arm {
        class dynarmic_core_callback;

        class dynarmic_exclusive_monitor : public exclusive_monitor {
        private:
            friend class dynarmic_core;
            Dynarmic::ExclusiveMonitor monitor_;

        public:
            explicit dynarmic_exclusive_monitor(const std::size_t processor_count);

            ~dynarmic_exclusive_monitor() override {
            }

            std::uint8_t exclusive_read8(core *cc, address vaddr) override;
            std::uint16_t exclusive_read16(core *cc, address vaddr) override;
            std::uint32_t exclusive_read32(core *cc, address vaddr) override;
            std::uint64_t exclusive_read64(core *cc, address vaddr) override;
            void clear_exclusive() override;

            bool exclusive_write8(core *cc, address vaddr, std::uint8_t value) override;
            bool exclusive_write16(core *cc, address vaddr, std::uint16_t value) override;
            bool exclusive_write32(core *cc, address vaddr, std::uint32_t value) override;
            bool exclusive_write64(core *cc, address vaddr, std::uint64_t value) override;
        };

        class dynarmic_core : public core {
            friend class dynarmic_core_callback;

            std::unique_ptr<Dynarmic::A32::Jit> jit;
            std::unique_ptr<dynarmic_core_callback> cb;

            /**
             * @brief dynarmic 的内联页表（fastmem-lite）。
             *
             * 1M 项 × 8 字节 = 8MB，覆盖整个 4GB guest 地址空间（4KB 一页）。
             * JIT 生成的访存代码直接 `page_table[addr >> 12] + (addr & 0xFFF)`，
             * 命中时只花几条宿主指令；空项则回落 UserCallbacks（并且由
             * mmu_base 的 set_tlb_page 顺手把页表填上），下次就快了。
             *
             * 原来的实现所有访存都走 C++ 回调（虚函数 + std::function + 页表
             * 查找 + 每次访问一次 set_tlb_page 虚调用），实测 busy 时只有 10 MIPS，
             * 而纯运算的紧循环能跑到 32 MIPS —— 差值全在访存上。
             */
            std::unique_ptr<std::array<std::uint8_t *, Dynarmic::A32::UserConfig::NUM_PAGE_TABLE_ENTRIES>>
                page_table_;

            // 被填过（非空）的页索引。换地址空间时只清这些项，
            // 比每次 memset 8MB 便宜得多。
            std::vector<std::uint32_t> page_table_dirty_;

            // dirty 列表涨到超过表项数（大量重复）时，下次 flush 直接整表清空，
            // 避免 vector 无限增长。
            bool page_table_full_clear_ = false;

            /**
             * @brief 翻译过的 guest 代码页：页号 → 翻译那一刻该页的宿主基址。
             *
             * 换地址空间时（`clear_instruction_cache`）不再无脑 `ClearCache()`：
             * 逐个核对「这页在新进程里是不是还是同一块宿主内存」——
             * 是就保留翻译，不是才作废。
             *
             * 为什么这是安全的：`UserCallbacks::IsReadOnlyMemory` 返回 false，
             * 所以翻译结果只依赖**代码字节**，不依赖数据。宿主指针相同 = 字节相同。
             * 而 Symbian 的 ROM / DLL 代码在 EKA2L1 的 multiple 模型里是全局目录，
             * 所有进程指向同一块宿主内存 —— 这部分翻译本来就该跨进程复用。
             *
             * 实测（2026-11-07 日志）：一次进程切换清空缓存后要重新翻译约
             * 11K 条 guest 指令，而 dynarmic 每发射一个基本块要跑一整套 IR 优化
             * （NamingPass / GetSetElimination / ConstantPropagation / DCE /
             * VerificationPass），单块几十微秒 —— 于是每秒 3~7 次切换就把
             * 95 MIPS 的执行能力打成了 0.5 MIPS。
             */
            std::unordered_map<std::uint32_t, std::uint8_t *> code_pages_;
            bool code_pages_overflow_ = false;

#if defined(__SWITCH__)
            // One bounded extra cache, never one allocation per guest process.
            std::unique_ptr<Dynarmic::A32::Jit> parked_jit_;
            decltype(code_pages_) parked_pages_;
            bool parked_overflow_ = false;
            bool player_active_ = false;
            bool tried_player_cache_ = false;
            std::uint64_t player_id_ = 0;
            std::uint64_t current_process_id_ = 0;
            std::uint64_t run_deadline_us_ = 0;
            std::uint32_t private_pages_ = 0;
            bool ngage_seen_ = false;
            std::atomic<Dynarmic::A32::Jit *> stop_target_{nullptr};
            void validate_code_pages();
#endif
            void note_code_page(std::uint32_t page_base, std::uint8_t *host);

            // 兜底解释器：只有 dynarmic 遇到无法翻译的指令时才会用到。
            // 它自带 128MB 翻译缓存，所以延迟到第一次真正需要时再构造。
            arm::exclusive_monitor *monitor_ref{ nullptr };
            std::unique_ptr<arm::dyncom_core> interpreter;

            std::uint32_t ticks_executed{ 0 };
            std::uint32_t ticks_target{ 0 };

            bool interpreter_callback_inited;

        public:
            explicit dynarmic_core(arm::exclusive_monitor *monitor);
            ~dynarmic_core() override;

            void run(const std::uint32_t instruction_count) override;
            void stop() override;

            void step() override;

            uint32_t get_reg(size_t idx) override;
            uint32_t get_sp() override;
            uint32_t get_pc() override;
            uint32_t get_vfp(size_t idx) override;

            void set_reg(size_t idx, uint32_t val) override;
            void set_pc(uint32_t val) override;
            void set_sp(uint32_t val) override;
            void set_lr(uint32_t val) override;
            void set_vfp(size_t idx, uint32_t val) override;

            uint32_t get_cpsr() override;
            uint32_t get_fpscr() override;
            uint32_t get_lr() override;
            void set_cpsr(uint32_t val) override;
            void set_fpscr(uint32_t val) override;

            void save_context(thread_context &ctx) override;
            void load_context(const thread_context &ctx) override;

            bool is_thumb_mode() override;

            void set_tlb_page(address vaddr, std::uint8_t *ptr, prot protection) override;
            void dirty_tlb_page(address addr) override;
            void flush_tlb() override;

            void clear_instruction_cache() override;
#if defined(__SWITCH__)
            void select_process_cache(std::uint64_t process_id, bool ngage_player);
#endif

            void imb_range(address addr, std::size_t size) override;

            std::uint32_t get_num_instruction_executed() override;

            bool should_clear_old_memory_map() const override {
                return false;
            }
        };

        /// 诊断用（nseka2l1）：进程内累计执行过的指令数与 run() 调用次数。
        /// 和 dyncom 那套计数器的口径一致，方便直接比较两个后端。
        std::uint64_t dynarmic_total_instructions();
        std::uint64_t dynarmic_total_runs();

        /// 诊断用：翻译期间的取指次数（每次翻译一条 guest 指令 +1）。
        /// 这个数在游戏内还猛涨 = JIT 一直在重编译（代码缓存被清 / 新代码）。
        std::uint64_t dynarmic_total_code_fetches();

        /// 诊断用：累计花在 cpu->run() 里的微秒数，以及其中花在 SVC 处理里的微秒数。
        /// 两者的差值就是「翻译 + 真正执行指令」，svc 占比高说明时间在服务端。
        std::uint64_t dynarmic_total_run_us();
        std::uint64_t dynarmic_total_svc_us();
        std::uint64_t dynarmic_total_svc_count();

        /// 代码缓存失效拆成两类 + 各自耗时（微秒），以及换进程时
        /// 「翻译能复用（同一块宿主内存）」和「必须作废」的页数。
        std::uint64_t dynarmic_inv_clear_count();
        std::uint64_t dynarmic_inv_range_count();
        std::uint64_t dynarmic_inv_clear_us();
        std::uint64_t dynarmic_inv_range_us();
        std::uint64_t dynarmic_code_pages_kept();
        std::uint64_t dynarmic_code_pages_dropped();
        std::uint64_t dynarmic_inv_full_count();
    }
}
