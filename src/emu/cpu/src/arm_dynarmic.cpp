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

#include <common/algorithm.h>
#include <common/configure.h>
#include <common/log.h>

#include <cpu/arm_dynarmic.h>
#include <cpu/arm_utils.h>

#include <dynarmic/interface/A32/coprocessor.h>

#if defined(__SWITCH__)
#include <oaknut/code_block.hpp>
#include <cpu/switch_process_cache.h>
extern "C" int appletGetAppletType(void);
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <exception>
#include <new>
#include <vector>

namespace eka2l1::arm {
    // 诊断用累计计数（口径与 dyncom 那套一致）
    static std::atomic<std::uint64_t> g_dynarmic_instructions{ 0 };
    static std::atomic<std::uint64_t> g_dynarmic_runs{ 0 };

    // 翻译期取指次数。dynarmic 只在「翻译一个基本块」时通过 MemoryReadCode 取指，
    // 所以这个计数直接反映重编译量：游戏内还在猛涨 = 代码缓存一直被清、反复重编译。
    static std::atomic<std::uint64_t> g_dynarmic_code_fetches{ 0 };

    // cpu->run() 里花掉的墙钟微秒，以及其中花在 SVC 处理里的部分。
    //   run_us 很大、svc_us 很小  → 时间在翻译/执行指令
    //   svc_us ≈ run_us           → 时间在服务端（IPC / 文件 / 图形同步）
    static std::atomic<std::uint64_t> g_dynarmic_run_us{ 0 };
    static std::atomic<std::uint64_t> g_dynarmic_svc_us{ 0 };
    static std::atomic<std::uint64_t> g_dynarmic_svc_count{ 0 };

    // 代码缓存失效拆成两类，量纲完全不同，混在一起就判不出来源：
    //   clear: 换地址空间（进程切换），会作废全部基本块
    //   range: guest 主动 IMB_Range（代码改写 / codeseg 卸载），只作废一段
    static std::atomic<std::uint64_t> g_dynarmic_inv_clear{ 0 };
    static std::atomic<std::uint64_t> g_dynarmic_inv_range{ 0 };
    static std::atomic<std::uint64_t> g_dynarmic_inv_clear_us{ 0 };
    static std::atomic<std::uint64_t> g_dynarmic_inv_range_us{ 0 };
    static std::atomic<std::uint64_t> g_dynarmic_code_pages_kept{ 0 };
    static std::atomic<std::uint64_t> g_dynarmic_code_pages_dropped{ 0 };
    static std::atomic<std::uint64_t> g_dynarmic_inv_full{ 0 };

    static inline std::uint64_t now_us() {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
                                              .count());
    }

    // dynarmic 翻译不了、退回 dyncom 解释执行的指令数。
    // 这个数如果和总指令数同一量级，说明「JIT 其实在跑解释器」，
    // 表现就是速度和 dyncom 一模一样（~11 MIPS）—— 调 JIT 参数是白费力气。
    static std::atomic<std::uint64_t> g_dynarmic_interpreted{ 0 };

    // 代码缓存失效次数（imb_range + ClearCache）。
    // 如果这个数在游戏内还在涨，说明 JIT 一直在重编译 —— 那 MIPS 低就不是
    // 执行慢，而是时间花在翻译上（缓存不够 / guest 频繁 IMB_Range）。
    static std::atomic<std::uint64_t> g_dynarmic_invalidations{ 0 };

    std::uint64_t dynarmic_total_instructions() {
        return g_dynarmic_instructions.load(std::memory_order_relaxed);
    }

    std::uint64_t dynarmic_total_runs() {
        return g_dynarmic_runs.load(std::memory_order_relaxed);
    }

    std::uint64_t dynarmic_total_interpreted() {
        return g_dynarmic_interpreted.load(std::memory_order_relaxed);
    }

    std::uint64_t dynarmic_total_invalidations() {
        return g_dynarmic_invalidations.load(std::memory_order_relaxed);
    }

    std::uint64_t dynarmic_total_code_fetches() {
        return g_dynarmic_code_fetches.load(std::memory_order_relaxed);
    }

    std::uint64_t dynarmic_total_run_us() {
        return g_dynarmic_run_us.load(std::memory_order_relaxed);
    }

    std::uint64_t dynarmic_total_svc_us() {
        return g_dynarmic_svc_us.load(std::memory_order_relaxed);
    }

    std::uint64_t dynarmic_total_svc_count() {
        return g_dynarmic_svc_count.load(std::memory_order_relaxed);
    }

    std::uint64_t dynarmic_inv_clear_count() {
        return g_dynarmic_inv_clear.load(std::memory_order_relaxed);
    }

    std::uint64_t dynarmic_inv_range_count() {
        return g_dynarmic_inv_range.load(std::memory_order_relaxed);
    }

    std::uint64_t dynarmic_inv_clear_us() {
        return g_dynarmic_inv_clear_us.load(std::memory_order_relaxed);
    }

    std::uint64_t dynarmic_inv_range_us() {
        return g_dynarmic_inv_range_us.load(std::memory_order_relaxed);
    }

    std::uint64_t dynarmic_code_pages_kept() {
        return g_dynarmic_code_pages_kept.load(std::memory_order_relaxed);
    }

    std::uint64_t dynarmic_code_pages_dropped() {
        return g_dynarmic_code_pages_dropped.load(std::memory_order_relaxed);
    }

    std::uint64_t dynarmic_inv_full_count() {
        return g_dynarmic_inv_full.load(std::memory_order_relaxed);
    }

    class dynarmic_core_cp15 : public Dynarmic::A32::Coprocessor {
        std::uint32_t uprw;
        std::uint32_t data_sync_barrier;
        std::uint32_t data_memory_barrier;

    public:
        using coproc_reg = Dynarmic::A32::CoprocReg;

        explicit dynarmic_core_cp15()
            : uprw(0)
            , data_sync_barrier(0)
            , data_memory_barrier(0) {
        }

        ~dynarmic_core_cp15() override {
        }

        void set_uprw(const std::uint32_t uprw_val) {
            uprw = uprw_val;
        }

        const std::uint32_t get_uprw() const {
            return uprw;
        }

        std::optional<Callback> CompileInternalOperation(bool two, unsigned opc1, coproc_reg CRd,
            coproc_reg CRn, coproc_reg CRm,
            unsigned opc2) override {
            return std::nullopt;
        }

        CallbackOrAccessOneWord CompileSendOneWord(bool two, unsigned opc1, coproc_reg CRn,
            coproc_reg CRm, unsigned opc2) override {
            if (!two && (CRn == coproc_reg::C7) && (opc1 == 0) && (CRm == coproc_reg::C10)) {
                switch (opc2) {
                case 4:
                    return &data_sync_barrier;
                case 5:
                    return &data_memory_barrier;
                default:
                    return CallbackOrAccessOneWord{};
                }
            }

            return CallbackOrAccessOneWord{};
        }

        CallbackOrAccessTwoWords CompileSendTwoWords(bool two, unsigned opc, coproc_reg CRm) override {
            return CallbackOrAccessTwoWords{};
        }

        CallbackOrAccessOneWord CompileGetOneWord(bool two, unsigned opc1, coproc_reg CRn, coproc_reg CRm,
            unsigned opc2) override {
            if ((CRn == coproc_reg::C13) && (CRm == coproc_reg::C0) && (opc1 == 0) && (opc2 == 2)) {
                return &uprw;
            }

            return CallbackOrAccessOneWord{};
        }

        CallbackOrAccessTwoWords CompileGetTwoWords(bool two, unsigned opc, coproc_reg CRm) override {
            return CallbackOrAccessTwoWords{};
        }

        std::optional<Callback> CompileLoadWords(bool two, bool long_transfer, coproc_reg CRd,
            std::optional<std::uint8_t> option) override {
            return std::nullopt;
        }

        std::optional<Callback> CompileStoreWords(bool two, bool long_transfer, coproc_reg CRd,
            std::optional<std::uint8_t> option) override {
            return std::nullopt;
        }
    };

    class dynarmic_core_callback : public Dynarmic::A32::UserCallbacks {
        std::shared_ptr<dynarmic_core_cp15> cp15;

        dynarmic_core &parent;
        std::uint64_t interpreted;

        core::thread_context temp_context;

        /**
         * @brief 取指页缓存。
         *
         * dynarmic 翻译一个基本块时，会为**每条 guest 指令**调一次 MemoryReadCode。
         * 原实现每次都走 read_code → control_multiple::get_host_pointer → 页目录/
         * 页表两级查找 + 几个分支，翻译 20 条指令的块就要做 20 次。
         *
         * 这里按 4KB 页做一张小直接映射表：同一个页里的连续取指只查一次。
         * 失效由 imb_range / clear_instruction_cache / flush_tlb / dirty_tlb_page
         * 统一做（bump 代际号），所以不会读到过期映射。
         */
        struct code_page_entry {
            std::uint32_t page_base = 0xFFFFFFFF;
            std::uint32_t gen = 0;
            std::uint8_t *host = nullptr;
        };

        static constexpr std::size_t CODE_CACHE_WAYS = 8;
        code_page_entry code_cache_[CODE_CACHE_WAYS];
        std::uint32_t code_cache_gen_ = 1;

    public:
        explicit dynarmic_core_callback(dynarmic_core &parent, std::shared_ptr<dynarmic_core_cp15> cp15)
            : cp15(cp15)
            , parent(parent)
            , interpreted(0) {}

        std::shared_ptr<dynarmic_core_cp15> shared_cp15() const {
            return cp15;
        }

        dynarmic_core_cp15 *get_cp15() {
            return cp15.get();
        }

        /// 让所有取指缓存项失效（映射变更 / 代码被改写 / 换地址空间）。
        void invalidate_code_cache() {
            if (++code_cache_gen_ == 0) {
                // 代际回绕：直接清表，避免把 gen==0 的旧项当成有效
                for (auto &entry : code_cache_) {
                    entry.page_base = 0xFFFFFFFF;
                    entry.gen = 0;
                    entry.host = nullptr;
                }

                code_cache_gen_ = 1;
            }
        }

        /**
         * @brief Raise access violation and get feedback on whether we should reaccess the address again.
         * 
         * @param addr          Address where the violation happens.
         * @param is_read       True if the raised exception is from an invalid read. Otherwise, it's from an invalid write.
         * 
         * @returns True if the handler fixed the violation and a re-read/re-write should be reissued.
         */
        bool raise_invalid_access_and_get_feedback(const Dynarmic::A32::VAddr addr, const bool is_read) {
            return parent.exception_handler(is_read ? exception_type_access_violation_read : exception_type_access_violation_write, addr);
        }

        bool handle_read_status(const bool status, const Dynarmic::A32::VAddr addr) {
            if (!status) {
                return raise_invalid_access_and_get_feedback(addr, true);
            }

            return false;
        }

        bool handle_write_status(const bool status, const Dynarmic::A32::VAddr addr) {
            if (!status) {
                return raise_invalid_access_and_get_feedback(addr, false);
            }

            return false;
        }

        /**
         * @brief 显式声明「不把内存读折叠成常量」。
         *
         * dynarmic 的 A32ConstantMemoryReads 只对 IsReadOnlyMemory() 为真的地址
         * 做常量折叠。这里返回 false，基本块的翻译结果就**只依赖代码字节**，
         * 不依赖任何数据内容 —— 这正是 `clear_instruction_cache()` 能按页复用
         * 翻译的前提（宿主页相同 ⇒ 字节相同 ⇒ 翻译仍然正确）。
         */
        bool IsReadOnlyMemory([[maybe_unused]] Dynarmic::A32::VAddr addr) override {
            return false;
        }

        std::optional<std::uint32_t> MemoryReadCode(Dynarmic::A32::VAddr addr) override {
            const auto fetch = g_dynarmic_code_fetches.fetch_add(1, std::memory_order_relaxed);
#if defined(__SWITCH__)
            // Cold translation can otherwise occupy a whole multi-million
            // instruction slice for seconds. Yield at a JIT block boundary.
            if ((fetch & 127u) == 127u && parent.run_deadline_us_ &&
                now_us() >= parent.run_deadline_us_) {
                parent.run_deadline_us_ = 0;
                parent.jit->HaltExecution();
            }
#else
            (void)fetch;
#endif

            const std::uint32_t page_base = addr & 0xFFFFF000u;
            code_page_entry &cached = code_cache_[(addr >> 12) & (CODE_CACHE_WAYS - 1)];

            if (cached.gen == code_cache_gen_ && cached.page_base == page_base) {
                return *reinterpret_cast<const std::uint32_t *>(cached.host + (addr & 0xFFF));
            }

            std::uint32_t code_result = 0;

            bool status = parent.read_code(addr, &code_result);
            if (handle_read_status(status, addr)) {
                status = parent.read_code(addr, &code_result);
            }

            if (!status) {
                return std::nullopt;
            }

            // 顺手把这一页的宿主基址缓存下来，后面同一页的取指就不用再查页表了。
            if (parent.get_host_page) {
                std::uint8_t *host_page = parent.get_host_page(page_base);
                if (host_page) {
                    cached.page_base = page_base;
                    cached.gen = code_cache_gen_;
                    cached.host = host_page;

                    // 记下来：换进程时用它判断这里的翻译还能不能复用
                    parent.note_code_page(page_base, host_page);
                }
            }

            return std::make_optional<std::uint32_t>(code_result);
        }

        uint8_t MemoryRead8(Dynarmic::A32::VAddr addr) override {
            std::uint8_t ret = 0;
            if (handle_read_status(parent.read_8bit(addr, &ret), addr)) {
                parent.read_8bit(addr, &ret);
            }

            return ret;
        }

        uint16_t MemoryRead16(Dynarmic::A32::VAddr addr) override {
            std::uint16_t ret = 0;
            if (handle_read_status(parent.read_16bit(addr, &ret), addr)) {
                parent.read_16bit(addr, &ret);
            }

            return ret;
        }

        uint32_t MemoryRead32(Dynarmic::A32::VAddr addr) override {
            std::uint32_t ret = 0;
            if (handle_read_status(parent.read_32bit(addr, &ret), addr)) {
                parent.read_32bit(addr, &ret);
            }

            return ret;
        }

        uint64_t MemoryRead64(Dynarmic::A32::VAddr addr) override {
            std::uint64_t ret = 0;
            if (handle_read_status(parent.read_64bit(addr, &ret), addr)) {
                parent.read_64bit(addr, &ret);
            }

            return ret;
        }

        void MemoryWrite8(Dynarmic::A32::VAddr addr, uint8_t value) override {
            if (handle_write_status(parent.write_8bit(addr, &value), addr)) {
                parent.write_8bit(addr, &value);
            }
        }

        void MemoryWrite16(Dynarmic::A32::VAddr addr, uint16_t value) override {
            if (handle_write_status(parent.write_16bit(addr, &value), addr)) {
                parent.write_16bit(addr, &value);
            }
        }

        void MemoryWrite32(Dynarmic::A32::VAddr addr, uint32_t value) override {
            if (handle_write_status(parent.write_32bit(addr, &value), addr)) {
                parent.write_32bit(addr, &value);
            }
        }

        void MemoryWrite64(Dynarmic::A32::VAddr addr, uint64_t value) override {
            if (handle_write_status(parent.write_64bit(addr, &value), addr)) {
                parent.write_64bit(addr, &value);
            }
        }

        bool MemoryWriteExclusive8(Dynarmic::A32::VAddr addr, std::uint8_t value, std::uint8_t expected) override {
            return parent.exclusive_write_8bit(addr, value, expected);
        }

        bool MemoryWriteExclusive16(Dynarmic::A32::VAddr addr, std::uint16_t value, std::uint16_t expected) override {
            return parent.exclusive_write_16bit(addr, value, expected);
        }

        bool MemoryWriteExclusive32(Dynarmic::A32::VAddr addr, std::uint32_t value, std::uint32_t expected) override {
            return parent.exclusive_write_32bit(addr, value, expected);
        }

        bool MemoryWriteExclusive64(Dynarmic::A32::VAddr addr, std::uint64_t value, std::uint64_t expected) override {
            return parent.exclusive_write_64bit(addr, value, expected);
        }

        void InterpreterFallback(Dynarmic::A32::VAddr addr, size_t num_insts) override {
            // 采几条样本：dynarmic 翻译不了的指令到底长什么样。
            // 如果 interp% 很高，看这几行就能知道该补哪类指令，而不是盲调 JIT 参数。
            static std::atomic<int> fallback_samples{ 0 };
            if (fallback_samples.fetch_add(1) < 32) {
                std::uint32_t code = 0;
                parent.read_code(addr, &code);

                LOG_INFO(FRONTEND_CMDLINE,
                    "dynarmic fallback #{} at 0x{:08X}: opcode 0x{:08X} ({} insts)",
                    fallback_samples.load(), addr, code, num_insts);
            }

            if (!parent.interpreter) {
                // 第一次真的需要兜底解释器时才构造（它带 128MB 翻译缓存）
                parent.interpreter = std::make_unique<arm::dyncom_core>(parent.monitor_ref, 12);
            }

            if (!parent.interpreter_callback_inited) {
                parent.interpreter->read_code = parent.read_code;
                parent.interpreter->read_8bit = parent.read_8bit;
                parent.interpreter->read_16bit = parent.read_16bit;
                parent.interpreter->read_32bit = parent.read_32bit;
                parent.interpreter->read_64bit = parent.read_64bit;

                parent.interpreter->write_8bit = parent.write_8bit;
                parent.interpreter->write_16bit = parent.write_16bit;
                parent.interpreter->write_32bit = parent.write_32bit;
                parent.interpreter->write_64bit = parent.write_64bit;

                parent.interpreter->exception_handler = parent.exception_handler;
                parent.interpreter->exclusive_write_8bit = parent.exclusive_write_8bit;
                parent.interpreter->exclusive_write_16bit = parent.exclusive_write_16bit;
                parent.interpreter->exclusive_write_32bit = parent.exclusive_write_32bit;
                parent.interpreter->exclusive_write_64bit = parent.exclusive_write_64bit;
                parent.interpreter_callback_inited = true;
            }

            parent.save_context(temp_context);
            parent.interpreter->load_context(temp_context);

            parent.interpreter->run(num_insts);
            parent.interpreter->save_context(temp_context);
            parent.load_context(temp_context);

            interpreted += num_insts;
            g_dynarmic_interpreted.fetch_add(num_insts, std::memory_order_relaxed);
        }

        void ExceptionRaised(uint32_t pc, Dynarmic::A32::Exception exception) override {
            switch (exception) {
            case Dynarmic::A32::Exception::UndefinedInstruction: {
                parent.exception_handler(exception_type_undefined_inst, pc);
                break;
            }

            case Dynarmic::A32::Exception::Breakpoint: {
                parent.exception_handler(exception_type_breakpoint, pc);
                return;
            }

            case Dynarmic::A32::Exception::UnpredictableInstruction:
                parent.exception_handler(exception_type_unpredictable, pc);
                return;

            default: {
                parent.exception_handler(exception_type_unk, pc);
                break;
            }
            }
        }

        void CallSVC(std::uint32_t svc) override {
            // SVC 里可能阻塞（guest 线程 sleep / 等 IPC），所以这里量到的
            // 时间包含「SVC 内部嵌套 reschedule 后空等」的部分 —— 正是我们要分辨的。
            const std::uint64_t begin = now_us();
            parent.system_call_handler(svc);

            g_dynarmic_svc_us.fetch_add(now_us() - begin, std::memory_order_relaxed);
            g_dynarmic_svc_count.fetch_add(1, std::memory_order_relaxed);
        }

        void AddTicks(uint64_t ticks) override {
            parent.ticks_executed += static_cast<std::uint32_t>(ticks - interpreted);
            interpreted = 0;
        }

        std::uint64_t GetTicksRemaining() override {
            return static_cast<std::uint64_t>(common::max<std::int64_t>(static_cast<std::int64_t>(parent.ticks_target)
                    - parent.ticks_executed,
                0));
        }
    };

    std::unique_ptr<Dynarmic::A32::Jit> make_jit(std::unique_ptr<dynarmic_core_callback> &callback,
        std::shared_ptr<dynarmic_core_cp15> cp15, Dynarmic::ExclusiveMonitor *monitor,
        std::array<std::uint8_t *, Dynarmic::A32::UserConfig::NUM_PAGE_TABLE_ENTRIES> *page_table, std::size_t max_mb = 128) {
        Dynarmic::A32::UserConfig config;
        config.callbacks = callback.get();
        config.coprocessors[15] = cp15;
        config.global_monitor = monitor;
        config.define_unpredictable_behaviour = true;
        config.arch_version = Dynarmic::A32::ArchVersion::v6T2;

        // 内联页表（dynarmic 的 "fastmem-lite"）：
        // JIT 直接 `page_table[addr >> 12]` 拿宿主页基址，命中时访存只要几条
        // 宿主指令；表项为空才回落 UserCallbacks（顺带由 mmu_base 的
        // set_tlb_page 把表填上）。这是把 10 MIPS 往上抬的主要手段 ——
        // 纯运算紧循环能跑 32 MIPS，差值全花在每次访存一次 C++ 回调上。
        config.page_table = page_table;

        // 访存可能跨 4KB 页边界。页表只给出「起始页」的宿主地址，
        // 跨页访问必须回落回调，否则会读到相邻页（甚至越界）。
        // 只在真正跨页时检查，正常访问只多两三条指令。
        config.detect_misaligned_access_via_page_table = 8 | 16 | 32 | 64;
        config.only_detect_misalignment_via_page_table_on_page_boundary = true;

        // 代码缓存：原来砍到 32MB 是为了省内存，但实测（6700s 中文固件）
        // 出现「CPU 100% 忙、MIPS 却只有 0.4、同一份 JIT 忽快忽慢 20 倍」——
        // 这是典型的**代码缓存满了在反复 ClearCache 重编译**：
        // 重编译不产生指令计数，所以时间全花掉、MIPS 却很低。
        // 换成 dynarmic 默认的 128MB，装不下就逐级回退。
        static const std::size_t kCacheSizes[] = { 128, 96, 64, 32 };

        std::unique_ptr<Dynarmic::A32::Jit> result;
        std::size_t chosen_mb = 0;

        for (const std::size_t mb : kCacheSizes) {
            if (mb > max_mb) continue;
            config.code_cache_size = mb * 1024 * 1024;

            try {
                result = std::make_unique<Dynarmic::A32::Jit>(config);
                chosen_mb = mb;
                break;
            } catch (const std::exception &e) {
                LOG_WARN(FRONTEND_CMDLINE, "dynarmic: {} MB code cache failed ({}), retrying smaller",
                    mb, e.what());
                result.reset();
            }
        }

        if (!result) {
            return nullptr;
        }

#if defined(__SWITCH__)
        // 打一行 JIT 模式：CodeMemory 双别名常驻（快），
        // SetProcessMemoryPermission 每次发射都要重映射（慢但也能用）。
        LOG_INFO(FRONTEND_CMDLINE,
            "dynarmic ARM64 JIT ready: code cache {} MB, 4KB page table enabled (8MB), libnx JIT mode = {}",
            chosen_mb,
            oaknut::last_jit_type_slot() == 1 ? "CodeMemory" : (oaknut::last_jit_type_slot() == 0 ? "SetProcessMemoryPermission" : "unknown"));
#else
        LOG_INFO(FRONTEND_CMDLINE, "dynarmic JIT ready: code cache {} MB, 4KB page table enabled", chosen_mb);
#endif

        return result;
    }

    dynarmic_core::dynarmic_core(arm::exclusive_monitor *monitor)
        : monitor_ref(monitor)
        , interpreter_callback_inited(false) {
        // 8MB 页表：4GB / 4KB = 1M 项，全部初始化为 nullptr（= 走回调）。
        // 先分配再建 JIT，因为 config.page_table 是构造期读进去的。
        page_table_ = std::make_unique<
            std::array<std::uint8_t *, Dynarmic::A32::UserConfig::NUM_PAGE_TABLE_ENTRIES>>();
        page_table_->fill(nullptr);
        page_table_dirty_.reserve(1 << 16);

        std::shared_ptr<dynarmic_core_cp15> cp15 = std::make_shared<dynarmic_core_cp15>();
        cb = std::make_unique<dynarmic_core_callback>(*this, cp15);

        auto monitor_bb = reinterpret_cast<dynarmic_exclusive_monitor *>(monitor);

        jit = make_jit(cb, cp15, &monitor_bb->monitor_, page_table_.get());

#if defined(__SWITCH__)
        stop_target_.store(jit.get());
#endif
        if (!jit) {
            // 连 32MB 都拿不到：让上层 catch 到并回退 dyncom
            throw std::bad_alloc();
        }
    }

    dynarmic_core::~dynarmic_core() {
    }

    void dynarmic_core::run(const std::uint32_t instruction_count) {
        ticks_executed = 0;
        ticks_target = instruction_count;

        const std::uint64_t begin = now_us();
#if defined(__SWITCH__)
        run_deadline_us_ = begin + 12000;
#endif
        jit->Run();
#if defined(__SWITCH__)
        run_deadline_us_ = 0;
#endif
        g_dynarmic_run_us.fetch_add(now_us() - begin, std::memory_order_relaxed);

        g_dynarmic_runs.fetch_add(1, std::memory_order_relaxed);
        if (ticks_executed)
            g_dynarmic_instructions.fetch_add(ticks_executed, std::memory_order_relaxed);
    }

    void dynarmic_core::stop() {
#if defined(__SWITCH__)
        stop_target_.load()->HaltExecution();
#else
        jit->HaltExecution();
#endif
    }

    void dynarmic_core::step() {
        jit->Step();
    }

    uint32_t dynarmic_core::get_reg(size_t idx) {
        return jit->Regs()[idx];
    }

    uint32_t dynarmic_core::get_sp() {
        return jit->Regs()[13];
    }

    uint32_t dynarmic_core::get_pc() {
        return jit->Regs()[15];
    }

    uint32_t dynarmic_core::get_vfp(size_t idx) {
        return jit->ExtRegs()[idx];
    }

    void dynarmic_core::set_reg(size_t idx, uint32_t val) {
        jit->Regs()[idx] = val;
    }

    void dynarmic_core::set_pc(uint32_t val) {
        jit->Regs()[15] = val;
    }

    void dynarmic_core::set_sp(uint32_t val) {
        jit->Regs()[13] = val;
    }

    void dynarmic_core::set_lr(uint32_t val) {
        jit->Regs()[14] = val;
    }

    void dynarmic_core::set_vfp(size_t idx, uint32_t val) {
        jit->ExtRegs()[idx] = val;
    }

    uint32_t dynarmic_core::get_lr() {
        return jit->Regs()[14];
    }

    uint32_t dynarmic_core::get_cpsr() {
        return jit->Cpsr();
    }

    uint32_t dynarmic_core::get_fpscr() {
        return jit->Fpscr();
    }

    void dynarmic_core::set_cpsr(uint32_t val) {
        jit->SetCpsr(val);
    }

    void dynarmic_core::set_fpscr(uint32_t val) {
        jit->SetFpscr(val);
    }

    void dynarmic_core::save_context(thread_context &ctx) {
        ctx.cpsr = get_cpsr();
        ctx.fpscr = get_fpscr();

        for (uint8_t i = 0; i < 16; i++) {
            ctx.cpu_registers[i] = get_reg(i);
        }

        for (uint8_t i = 0; i < 64; i++) {
            ctx.fpu_registers[i] = get_vfp(i);
        }

        ctx.uprw = cb->get_cp15()->get_uprw();
    }

    void dynarmic_core::load_context(const thread_context &ctx) {
        for (uint8_t i = 0; i < 16; i++) {
            jit->Regs()[i] = ctx.cpu_registers[i];
        }

        for (uint8_t i = 0; i < 64; i++) {
            jit->ExtRegs()[i] = ctx.fpu_registers[i];
        }

        set_cpsr(ctx.cpsr);
        set_fpscr(ctx.fpscr);

        cb->get_cp15()->set_uprw(ctx.uprw);
    }

    bool dynarmic_core::is_thumb_mode() {
        return get_cpsr() & 0x20;
    }

    void dynarmic_core::set_tlb_page(address vaddr, std::uint8_t *ptr, prot protection) {
        (void)protection;

        if (!page_table_ || !ptr) {
            return;
        }

        // mmu_base 传进来的 vaddr 已经是页对齐的（addr & ~offset_mask_），ptr 是页基址。
        const std::size_t index = static_cast<std::size_t>(vaddr) >> 12;
        if (index >= page_table_->size()) {
            return;
        }

        std::uint8_t *&slot = (*page_table_)[index];
        if (slot == nullptr && !page_table_full_clear_) {
            // 记下来，换地址空间时只清这些项
            if (page_table_dirty_.size() < page_table_->size()) {
                page_table_dirty_.push_back(static_cast<std::uint32_t>(index));
            } else {
                // 列表里重复项太多，之后直接整表清
                page_table_full_clear_ = true;
                page_table_dirty_.clear();
                page_table_dirty_.shrink_to_fit();
            }
        }

        slot = ptr;
    }

    void dynarmic_core::dirty_tlb_page(address addr) {
        if (!page_table_) {
            return;
        }

        const std::size_t index = static_cast<std::size_t>(addr) >> 12;
        if (index < page_table_->size()) {
            (*page_table_)[index] = nullptr;
        }

        // 这一页可能装着代码，取指缓存也一起作废。
        cb->invalidate_code_cache();
    }

    void dynarmic_core::flush_tlb() {
        if (!page_table_) {
            return;
        }

        // 换了地址空间：同一个虚拟地址在另一个进程里是另一块宿主内存，
        // 所有页表项都必须作废（否则 JIT 直接读写到上一个进程的内存）。
        if (page_table_full_clear_) {
            page_table_->fill(nullptr);
            page_table_full_clear_ = false;
        } else {
            for (const std::uint32_t index : page_table_dirty_) {
                (*page_table_)[index] = nullptr;
            }
        }

        page_table_dirty_.clear();
        cb->invalidate_code_cache();
    }

    void dynarmic_core::note_code_page(std::uint32_t page_base, std::uint8_t *host) {
        if (code_pages_overflow_) {
            return;
        }

        const std::uint32_t index = page_base >> 12;
        auto iter = code_pages_.find(index);

        if (iter == code_pages_.end()) {
            // 上限 64K 页（256MB 代码）。超过就退化成整块清缓存，
            // 免得这张表自己变成负担。
            if (code_pages_.size() >= (1u << 16)) {
                code_pages_overflow_ = true;
                code_pages_.clear();
                return;
            }

            code_pages_.emplace(index, host);
#if defined(__SWITCH__)
            // N-Gage loads its game image into process-local RAM (e.g. 0x02000000).
            // Count distinct translated pages, not accesses to ordinary data.
            if (page_base >= 0x00400000u && page_base < 0x38000000u)
                ++private_pages_;
#endif
        } else if (iter->second != host) {
            iter->second = host;
        }
    }

#if defined(__SWITCH__)
    void switch_process_cache(core *cpu, std::uint64_t process_id, bool ngage_player) {
        if (auto *dyn = dynamic_cast<dynarmic_core *>(cpu))
            dyn->select_process_cache(process_id, ngage_player);
        else
            cpu->clear_instruction_cache();
    }

    void dynarmic_core::select_process_cache(std::uint64_t process_id, bool ngage_player) {
        if (jit->IsExecuting()) {
            // Never replace a JIT underneath an SVC callback.
            clear_instruction_cache();
            return;
        }

        ngage_seen_ |= ngage_player;
        // Several ngiplay instances can coexist with the same executable UID.
        // On switch-out, keep the already warm JIT of the process that actually
        // translated a substantial private image. Helpers share the other JIT.
        if (ngage_seen_ && current_process_id_ && !player_active_ && private_pages_ >= 16) {
            if (!tried_player_cache_) {
                tried_player_cache_ = true;
                const int type = appletGetAppletType();
                if (type == 0 || type == 4) {
                    auto *monitor = static_cast<dynarmic_exclusive_monitor *>(monitor_ref);
                    parked_jit_ = make_jit(cb, cb->shared_cp15(), &monitor->monitor_, page_table_.get(), 64);
                }
                if (!parked_jit_)
                    LOG_WARN(FRONTEND_CMDLINE, "N-Gage: extra JIT unavailable, using shared cache");
            }
            if (parked_jit_) {
                if (player_id_) {
                    // A different game is taking over. Retire the previous image.
                    parked_jit_->ClearCache();
                    parked_pages_.clear();
                    parked_overflow_ = false;
                }
                player_id_ = current_process_id_;
                player_active_ = true;
                LOG_INFO(FRONTEND_CMDLINE, "N-Gage: pinned warm JIT pid={} private_pages={} next={}",
                    player_id_, private_pages_, process_id);
            }
        }
        private_pages_ = 0;
        current_process_id_ = process_id;
        const bool entering_player = player_id_ && process_id == player_id_;
        if (parked_jit_ && player_active_ != entering_player) {
            jit.swap(parked_jit_);
            code_pages_.swap(parked_pages_);
            std::swap(code_pages_overflow_, parked_overflow_);
            player_active_ = entering_player;
            stop_target_.store(jit.get());
            jit->ClearExclusiveState();
        }
        validate_code_pages();
    }

    void dynarmic_core::clear_instruction_cache() {
        // Explicit reset/debugger invalidation applies to both address spaces.
        jit->ClearCache();
        if (parked_jit_) parked_jit_->ClearCache();
        code_pages_.clear();
        parked_pages_.clear();
        code_pages_overflow_ = parked_overflow_ = false;
        player_id_ = current_process_id_ = 0;
        private_pages_ = 0;
        player_active_ = ngage_seen_ = false;
        cb->invalidate_code_cache();
        g_dynarmic_inv_full.fetch_add(1, std::memory_order_relaxed);
    }

    void dynarmic_core::validate_code_pages() {
#else
    void dynarmic_core::clear_instruction_cache() {
#endif
        g_dynarmic_invalidations.fetch_add(1, std::memory_order_relaxed);
        g_dynarmic_inv_clear.fetch_add(1, std::memory_order_relaxed);

        const std::uint64_t begin = now_us();

        // 注意：`code_pages_` 是**跨切换保留**的一张表 —— 它记录的是
        // 「当前代码缓存里，哪些页的翻译还有效」。绝不能在这里 clear()：
        // 一旦 clear，下一次切换看到空表就会以为什么都没翻译过（其实全被保留了），
        // 于是退化成整块 ClearCache()，把上一次保住的东西又全毁掉 ——
        // 实测就是这样一半的切换在整块清、每次重编译 ~5K 条指令。
        bool need_full_clear = code_pages_overflow_ || !get_host_page;

        if (!need_full_clear && code_pages_.empty()) {
            // 表是空的 = 代码缓存里本来就没有有效翻译（比如刚换完、还没跑过），
            // 没什么可清的。
            cb->invalidate_code_cache();
            g_dynarmic_inv_clear_us.fetch_add(now_us() - begin, std::memory_order_relaxed);
            return;
        }

        if (!need_full_clear) {
            // 逐页核对：这页在新地址空间里还是不是同一块宿主内存？
            // 相同 ⇒ 字节相同 ⇒ 之前翻译出来的基本块依然是对的，保留。
            std::vector<std::uint32_t> dirty;
            dirty.reserve(64);

            for (auto iter = code_pages_.begin(); iter != code_pages_.end();) {
                std::uint8_t *host_now = get_host_page(static_cast<address>(iter->first << 12));

                if (host_now != nullptr && host_now == iter->second) {
                    g_dynarmic_code_pages_kept.fetch_add(1, std::memory_order_relaxed);
                    ++iter;
                    continue;
                }

                dirty.push_back(iter->first);
                g_dynarmic_code_pages_dropped.fetch_add(1, std::memory_order_relaxed);

                // 这一页的翻译已经作废了，别再记着它；重新翻译时会自己登记回来。
                iter = code_pages_.erase(iter);
            }

            if (dirty.size() * 2 > (code_pages_.size() + dirty.size())) {
                // 冲突太多（比如两个进程的 EXE 落在同一个基址），
                // 逐段作废比整块清还贵，直接整体清。
                need_full_clear = true;
            } else if (!dirty.empty()) {
                std::sort(dirty.begin(), dirty.end());

                // 相邻/几乎相邻的脏页合并成一段，减少 InvalidateCacheRange 调用次数
                constexpr std::uint32_t MERGE_GAP_PAGES = 32;

                std::size_t cursor = 0;
                while (cursor < dirty.size()) {
                    std::uint32_t range_begin = dirty[cursor];
                    std::uint32_t range_end = range_begin + 1;

                    std::size_t next = cursor + 1;
                    while (next < dirty.size() && dirty[next] <= range_end + MERGE_GAP_PAGES) {
                        range_end = dirty[next] + 1;
                        next++;
                    }

                    jit->InvalidateCacheRange(range_begin << 12, static_cast<std::size_t>(range_end - range_begin) << 12);
                    cursor = next;
                }
            }
        }

        if (need_full_clear) {
            g_dynarmic_inv_full.fetch_add(1, std::memory_order_relaxed);
            jit->ClearCache();

            // 整块清之后这张表就全部过期了
            code_pages_.clear();
            code_pages_overflow_ = false;
        }

        cb->invalidate_code_cache();

        g_dynarmic_inv_clear_us.fetch_add(now_us() - begin, std::memory_order_relaxed);
    }

    void dynarmic_core::imb_range(address addr, std::size_t size) {
        g_dynarmic_invalidations.fetch_add(1, std::memory_order_relaxed);
        g_dynarmic_inv_range.fetch_add(1, std::memory_order_relaxed);

        const std::uint64_t begin = now_us();
        if (size == 0) return;
        jit->InvalidateCacheRange(addr, size);
#if defined(__SWITCH__)
        // The modified range may belong to a DLL shared by both processes.
        if (parked_jit_) parked_jit_->InvalidateCacheRange(addr, size);
#endif
        cb->invalidate_code_cache();
        g_dynarmic_inv_range_us.fetch_add(now_us() - begin, std::memory_order_relaxed);

        // A partial invalidation leaves other blocks on this page live.
        // Keep tracking the mapping until the next process switch.
    }

    std::uint32_t dynarmic_core::get_num_instruction_executed() {
        return ticks_executed;
    }

    dynarmic_exclusive_monitor::dynarmic_exclusive_monitor(const std::size_t processor_count)
        : monitor_(processor_count) {
    }

    std::uint8_t dynarmic_exclusive_monitor::exclusive_read8(core *cc, address vaddr) {
        return monitor_.ReadAndMark<std::uint8_t>(cc->core_number(), vaddr, [&]() -> std::uint8_t {
            // TODO: Access violation if there is
            std::uint8_t val = 0;
            read_8bit(cc, vaddr, &val);

            return val;
        });
    }

    std::uint16_t dynarmic_exclusive_monitor::exclusive_read16(core *cc, address vaddr) {
        return monitor_.ReadAndMark<std::uint16_t>(cc->core_number(), vaddr, [&]() -> std::uint16_t {
            // TODO: Access violation if there is
            std::uint16_t val = 0;
            read_16bit(cc, vaddr, &val);

            return val;
        });
    }

    std::uint32_t dynarmic_exclusive_monitor::exclusive_read32(core *cc, address vaddr) {
        return monitor_.ReadAndMark<std::uint32_t>(cc->core_number(), vaddr, [&]() -> std::uint32_t {
            // TODO: Access violation if there is
            std::uint32_t val = 0;
            read_32bit(cc, vaddr, &val);

            return val;
        });
    }

    std::uint64_t dynarmic_exclusive_monitor::exclusive_read64(core *cc, address vaddr) {
        return monitor_.ReadAndMark<std::uint64_t>(cc->core_number(), vaddr, [&]() -> std::uint64_t {
            // TODO: Access violation if there is
            std::uint64_t val = 0;
            read_64bit(cc, vaddr, &val);

            return val;
        });
    }

    void dynarmic_exclusive_monitor::clear_exclusive() {
        monitor_.Clear();
    }

    bool dynarmic_exclusive_monitor::exclusive_write8(core *cc, address vaddr, std::uint8_t value) {
        return monitor_.DoExclusiveOperation<std::uint8_t>(cc->core_number(), vaddr, [&](std::uint8_t expected) -> bool {
            const std::int32_t res = write_8bit(cc, vaddr, value, expected);

            // TODO: Parse access violation errors
            return res > 0;
        });
    }

    bool dynarmic_exclusive_monitor::exclusive_write16(core *cc, address vaddr, std::uint16_t value) {
        return monitor_.DoExclusiveOperation<std::uint16_t>(cc->core_number(), vaddr, [&](std::uint16_t expected) -> bool {
            const std::int32_t res = write_16bit(cc, vaddr, value, expected);

            // TODO: Parse access violation errors
            return res > 0;
        });
    }

    bool dynarmic_exclusive_monitor::exclusive_write32(core *cc, address vaddr, std::uint32_t value) {
        return monitor_.DoExclusiveOperation<std::uint32_t>(cc->core_number(), vaddr, [&](std::uint32_t expected) -> bool {
            const std::int32_t res = write_32bit(cc, vaddr, value, expected);

            // TODO: Parse access violation errors
            return res > 0;
        });
    }

    bool dynarmic_exclusive_monitor::exclusive_write64(core *cc, address vaddr, std::uint64_t value) {
        return monitor_.DoExclusiveOperation<std::uint64_t>(cc->core_number(), vaddr, [&](std::uint64_t expected) -> bool {
            const std::int32_t res = write_64bit(cc, vaddr, value, expected);

            // TODO: Parse access violation errors
            return res > 0;
        });
    }
}
