/*
 * Copyright (c) 2021 EKA2L1 Team
 * 
 * This file is part of EKA2L1 project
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

#include <cpu/dyncom/arm_dyncom.h>
#include <cpu/dyncom/arm_dyncom_interpreter.h>
#include <cpu/dyncom/arm_dyncom_trans.h>

#include <common/log.h>

#include <atomic>

namespace eka2l1::arm {
    static std::atomic<std::uint64_t> g_total_instructions{ 0 };
    static std::atomic<std::uint64_t> g_total_runs{ 0 };
    static std::atomic<std::uint64_t> g_total_context_loads{ 0 };

    std::uint64_t dyncom_total_instructions() {
        return g_total_instructions.load(std::memory_order_relaxed);
    }

    std::uint64_t dyncom_total_runs() {
        return g_total_runs.load(std::memory_order_relaxed);
    }

    std::uint64_t dyncom_total_context_loads() {
        return g_total_context_loads.load(std::memory_order_relaxed);
    }

    dyncom_core::dyncom_core(arm::exclusive_monitor *monitor, const std::size_t page_bits)
        : monitor_(monitor)
        , state_(nullptr)
        , ticks_executed_(0)
        , mem_cache_(page_bits) {
        state_ = std::make_unique<ARMul_State>(this, USER32MODE);
    }

    dyncom_core::~dyncom_core() {
    }

    void dyncom_core::run(const std::uint32_t instruction_count) {
        ticks_executed_ = 0;
        state_->NumInstrsToExecute = instruction_count;

        InterpreterMainLoop(state_.get(), ticks_executed_);

        g_total_runs.fetch_add(1, std::memory_order_relaxed);

        if (ticks_executed_)
            g_total_instructions.fetch_add(ticks_executed_, std::memory_order_relaxed);
    }

    void dyncom_core::stop() {
        state_->NumInstrsToExecute = 0;
    }

    void dyncom_core::step() {
        ticks_executed_ = 0;
        state_->NumInstrsToExecute = 1;

        InterpreterMainLoop(state_.get(), ticks_executed_);

        if (ticks_executed_)
            g_total_instructions.fetch_add(ticks_executed_, std::memory_order_relaxed);
    }

    std::uint32_t dyncom_core::get_reg(size_t idx) {
        return state_->Reg[idx];
    }

    std::uint32_t dyncom_core::get_sp() {
        return state_->Reg[13];
    }

    uint32_t dyncom_core::get_pc() {
        return state_->Reg[15];
    }

    uint32_t dyncom_core::get_vfp(size_t idx) {
        return state_->ExtReg[idx];
    }

    void dyncom_core::set_reg(size_t idx, uint32_t val) {
        state_->Reg[idx] = val;
    }

    void dyncom_core::set_pc(uint32_t val) {
        state_->Reg[15] = val;
    }

    void dyncom_core::set_sp(uint32_t val) {
        state_->Reg[13] = val;
    }

    void dyncom_core::set_lr(uint32_t val) {
        state_->Reg[14] = val;
    }

    void dyncom_core::set_vfp(size_t idx, uint32_t val) {
        state_->ExtReg[idx] = val;
    }

    uint32_t dyncom_core::get_cpsr() {
        return state_->Cpsr;
    }

    uint32_t dyncom_core::get_fpscr() {
        return state_->VFP[1];
    }

    uint32_t dyncom_core::get_lr() {
        return state_->Reg[14];
    }

    void dyncom_core::set_cpsr(uint32_t val) {
        state_->Cpsr = val;
    }

    void dyncom_core::set_fpscr(uint32_t val) {
        state_->VFP[1] = val;
    }

    bool dyncom_core::is_thumb_mode() {
        return get_cpsr() & 0x20;
    }

    void dyncom_core::save_context(thread_context &ctx) {
        ctx.cpsr = state_->Cpsr;

        for (uint8_t i = 0; i < 16; i++) {
            ctx.cpu_registers[i] = get_reg(i);
        }

        for (std::uint8_t i = 0; i < 64; i++) {
            ctx.fpu_registers[i] = state_->ExtReg[i];
        }

        ctx.fpscr = state_->VFP[1];
        ctx.uprw = state_->CP15[CP15_THREAD_UPRW];
    }

    void dyncom_core::load_context(const thread_context &ctx) {
        // 这里原本有一句 clear_instruction_cache()，是从 Citra 带过来的。
        //
        // 问题在于 load_context() 是**每次调度**都会调的（thread_scheduler::
        // switch_context 只要挑到可运行线程就会调一次，哪怕还是同一个线程），
        // 于是整个「PC -> 已翻译基本块」的缓存每 10ms 时间片就被清空一次，
        // 解释器退化成「边翻译边执行」，同一段代码被反复翻译。
        //
        // 翻译结果只依赖两件事：PC 的值、以及该 PC 上的指令字节。线程切换不会
        // 改变这两者，所以不需要失效。真正需要失效的地方是「地址空间换了」和
        // 「代码被改写」，分别由 scheduler 的进程切换分支和 imb_range() 负责。
        // dynarmic 后端的 load_context 也从来不清缓存，行为是一致的。

        for (uint8_t i = 0; i < 16; i++) {
            state_->Reg[i] = ctx.cpu_registers[i];
        }

        g_total_context_loads.fetch_add(1, std::memory_order_relaxed);

        for (std::uint8_t i = 0; i < 64; i++) {
            state_->ExtReg[i] = ctx.fpu_registers[i];
        }

        set_cpsr(ctx.cpsr);
        state_->CP15[CP15_THREAD_UPRW] = ctx.uprw;

        state_->VFP[1] = ctx.fpscr;
    }

    void dyncom_core::set_tlb_page(address vaddr, std::uint8_t *ptr, prot protection) {
        mem_cache_.add(vaddr, ptr, protection);
    }

    void dyncom_core::dirty_tlb_page(address addr) {
        mem_cache_.make_dirty(addr);
    }

    void dyncom_core::flush_tlb() {
        mem_cache_.flush();
    }

    void dyncom_core::clear_instruction_cache() {
        state_->instruction_cache.clear();
        state_->trans_cache_buf_top = 0;
        state_->invalidate_inst_lookup();
    }

    void dyncom_core::imb_range(address addr, std::size_t size) {
        clear_instruction_cache();
    }

    std::uint32_t dyncom_core::get_num_instruction_executed() {
        return ticks_executed_;
    }
}