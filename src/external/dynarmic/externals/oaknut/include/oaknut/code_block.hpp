// SPDX-FileCopyrightText: Copyright (c) 2022 merryhime <https://mary.rs>
// SPDX-License-Identifier: MIT

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <new>

#if defined(_WIN32)
#    define NOMINMAX
#    include <windows.h>
#elif defined(__SWITCH__)
// Horizon 强制 W^X：同一段物理内存必须通过「可写别名」写、「可执行别名」执行。
// libnx 的 Jit 提供这对别名（jitGetRwAddr / jitGetRxAddr）。
// 注意：libnx 的头文件里没有 extern "C"，从 C++ 里直接包含会得到 C++ 修饰名，
// 链接时找不到 libnx.a 里的 C 符号，所以这里必须自己包一层。
extern "C" {
#    include <switch/result.h>
#    include <switch/arm/cache.h>
#    include <switch/kernel/jit.h>
}
// libnx 的 types.h 把 BIT(n)/BITL(n) 定义成宏，会和 oaknut 里同名的
// BIT 指令助记符（三参数）撞车，这里用完就撤掉。
#    undef BIT
#    undef BITL
#elif defined(__APPLE__)
#    include <TargetConditionals.h>
#    include <libkern/OSCacheControl.h>
#    include <pthread.h>
#    include <sys/mman.h>
#    include <unistd.h>
#else
#    include <sys/mman.h>
#endif

namespace oaknut {

#if defined(__SWITCH__)
/// 最近一次 CodeBlock 申请到的 libnx JIT 模式，仅用于诊断日志：
///   -1 = 还没申请过，0 = JitType_SetProcessMemoryPermission，1 = JitType_CodeMemory
inline int &last_jit_type_slot()
{
    static int value = -1;
    return value;
}
#endif

class CodeBlock {
public:
    explicit CodeBlock(std::size_t size)
        : m_size(size)
    {
#if defined(_WIN32)
        m_memory = (std::uint32_t*)VirtualAlloc(nullptr, size, MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        m_wmem = m_memory;
#elif defined(__SWITCH__)
        // 两种 libnx JIT 模式都给出 rw/rx 两个不同地址：
        //   JitType_CodeMemory                 —— 两个别名同时有效（优先，需 syscall 0x4B/0x4C 被 hint）
        //   JitType_SetProcessMemoryPermission —— 交替映射（需 0x73/0x77/0x78 被 hint + 自身进程句柄）
        // 两者都满足 oaknut 的 PointerCodeGeneratorPolicy(wmem, xmem) 设计：
        // 写指令走 rw 别名，对外的 CodePtr 一律用 rx 别名，二者偏移恒定。
        if (R_FAILED(jitCreate(&m_jit, size)))
            throw std::bad_alloc{};

        m_wmem = static_cast<std::uint32_t*>(jitGetRwAddr(&m_jit));
        m_memory = static_cast<std::uint32_t*>(jitGetRxAddr(&m_jit));

        if (m_wmem == nullptr || m_memory == nullptr)
            throw std::bad_alloc{};

        last_jit_type_slot() = static_cast<int>(m_jit.type);
#elif defined(__APPLE__)
#    if TARGET_OS_IPHONE
        m_memory = (std::uint32_t*)mmap(nullptr, size, PROT_READ | PROT_EXEC, MAP_ANON | MAP_PRIVATE, -1, 0);
#    else
        m_memory = (std::uint32_t*)mmap(nullptr, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_PRIVATE | MAP_JIT, -1, 0);
#    endif
        m_wmem = m_memory;
#elif defined(__NetBSD__)
        m_memory = (std::uint32_t*)mmap(nullptr, size, PROT_MPROTECT(PROT_READ | PROT_WRITE | PROT_EXEC), MAP_ANON | MAP_PRIVATE, -1, 0);
        m_wmem = m_memory;
#elif defined(__OpenBSD__)
        m_memory = (std::uint32_t*)mmap(nullptr, size, PROT_READ | PROT_EXEC, MAP_ANON | MAP_PRIVATE, -1, 0);
        m_wmem = m_memory;
#else
        m_memory = (std::uint32_t*)mmap(nullptr, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_PRIVATE, -1, 0);
        m_wmem = m_memory;
#endif

        if (m_memory == nullptr)
            throw std::bad_alloc{};
    }

    ~CodeBlock()
    {
        if (m_memory == nullptr)
            return;

#if defined(_WIN32)
        VirtualFree((void*)m_memory, 0, MEM_RELEASE);
#elif defined(__SWITCH__)
        jitClose(&m_jit);
#else
        munmap(m_memory, m_size);
#endif
    }

    CodeBlock(const CodeBlock&) = delete;
    CodeBlock& operator=(const CodeBlock&) = delete;
    CodeBlock(CodeBlock&&) = delete;
    CodeBlock& operator=(CodeBlock&&) = delete;

    /// 执行地址（可执行别名）。oaknut 里所有 CodePtr 都用它，保证地址稳定。
    std::uint32_t* ptr() const
    {
        return m_memory;
    }

    /// 写入地址（可写别名）。仅在真正写指令时使用。
    std::uint32_t* wptr() const
    {
        return m_wmem;
    }

    void protect()
    {
#if defined(_WIN32)
        // Nothing to do
#elif defined(__SWITCH__)
        // JitType_CodeMemory 下两个别名始终有效，而 jitTransitionToExecutable() 会刷整块
        // 代码缓存（几十 MB），每发射一个基本块都做一次代价太大 —— 缓存一致性交给
        // invalidate() 按范围处理。只有交替映射模式才必须在这里切换状态。
        if (m_jit.type == JitType_SetProcessMemoryPermission)
            jitTransitionToExecutable(&m_jit);
#elif defined(__APPLE__) && !TARGET_OS_IPHONE
        pthread_jit_write_protect_np(1);
#elif defined(__APPLE__) || defined(__NetBSD__) || defined(__OpenBSD__)
        mprotect(m_memory, m_size, PROT_READ | PROT_EXEC);
#endif
    }

    void unprotect()
    {
#if defined(_WIN32)
        // Nothing to do
#elif defined(__SWITCH__)
        if (m_jit.type == JitType_SetProcessMemoryPermission)
            jitTransitionToWritable(&m_jit);
#elif defined(__APPLE__) && !TARGET_OS_IPHONE
        pthread_jit_write_protect_np(0);
#elif defined(__APPLE__) || defined(__NetBSD__) || defined(__OpenBSD__)
        mprotect(m_memory, m_size, PROT_READ | PROT_WRITE);
#endif
    }

    /// @param mem 执行别名（rx）中的地址
    void invalidate(std::uint32_t* mem, std::size_t size)
    {
#if defined(_WIN32)
        FlushInstructionCache(GetCurrentProcess(), mem, size);
#elif defined(__SWITCH__)
        // 数据写在 rw 别名上，指令从 rx 别名取，两个别名指向同一批物理页。
        const std::uintptr_t rx = reinterpret_cast<std::uintptr_t>(mem);
        const std::uintptr_t rw = reinterpret_cast<std::uintptr_t>(m_wmem) + (rx - reinterpret_cast<std::uintptr_t>(m_memory));

        if (m_jit.type == JitType_CodeMemory) {
            // 两个别名同时有效：把脏数据刷到 PoC，再让 I-cache 失效。
            armDCacheFlush(reinterpret_cast<void*>(rw), size);
            armICacheInvalidate(reinterpret_cast<void*>(rx), size);
        } else {
            // 交替映射模式：此刻处于可写态（rw 有效、rx 未映射），
            // 只刷 D-cache；随后的 protect() 会 unmap/map 整块，天然保证一致性。
            armDCacheFlush(reinterpret_cast<void*>(rw), size);
        }
#elif defined(__APPLE__)
        sys_icache_invalidate(mem, size);
#else
        static std::size_t icache_line_size = 0x10000, dcache_line_size = 0x10000;

        std::uint64_t ctr;
        __asm__ volatile("mrs %0, ctr_el0"
                         : "=r"(ctr));

        const std::size_t isize = icache_line_size = std::min<std::size_t>(icache_line_size, 4 << ((ctr >> 0) & 0xf));
        const std::size_t dsize = dcache_line_size = std::min<std::size_t>(dcache_line_size, 4 << ((ctr >> 16) & 0xf));

        const std::uintptr_t end = (std::uintptr_t)mem + size;

        for (std::uintptr_t addr = ((std::uintptr_t)mem) & ~(dsize - 1); addr < end; addr += dsize) {
            __asm__ volatile("dc cvau, %0"
                             :
                             : "r"(addr)
                             : "memory");
        }
        __asm__ volatile("dsb ish\n"
                         :
                         :
                         : "memory");

        for (std::uintptr_t addr = ((std::uintptr_t)mem) & ~(isize - 1); addr < end; addr += isize) {
            __asm__ volatile("ic ivau, %0"
                             :
                             : "r"(addr)
                             : "memory");
        }
        __asm__ volatile("dsb ish\nisb\n"
                         :
                         :
                         : "memory");
#endif
    }

    void invalidate_all()
    {
        invalidate(m_memory, m_size);
    }

protected:
    /// 执行地址（rx 别名；非 W^X 平台与 m_wmem 相同）
    std::uint32_t* m_memory;
    /// 写入地址（rw 别名）
    std::uint32_t* m_wmem = nullptr;
    std::size_t m_size = 0;
#if defined(__SWITCH__)
    Jit m_jit{};
#endif
};

}  // namespace oaknut
