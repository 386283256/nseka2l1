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
#include <common/platform.h>
#include <cpu/arm_factory.h>

#include <cpu/dyncom/arm_dyncom.h>

#if EKA2L1_ARCH(ARM)
#include <cpu/12l1r/arm_12l1r.h>
#else
// Switch(aarch64) 走 dynarmic 的 ARM64 后端；R12L1 生成的是 A32 代码，
// AArch64 用户态无法执行，因此非 ARM32 宿主一律不编 R12L1。
#include <cpu/arm_dynarmic.h>
#endif

#if defined(__SWITCH__)
#include <common/log.h>
#include <exception>
#endif

#include <cpu/12l1r/exclusive_monitor.h>

namespace eka2l1::arm {
    core_instance create_core(exclusive_monitor *monitor, arm_emulator_type arm_type) {
#if defined(__SWITCH__)
        // R12L1 生成 A32 代码，AArch64 用户态跑不了；配置里写了就改用 dynarmic
        if (arm_type == arm_emulator_type::r12l1) {
            arm_type = arm_emulator_type::dynarmic;
        }
#endif

        switch (arm_type) {
        case arm_emulator_type::unicorn:
            return nullptr;

#if EKA2L1_ARCH(ARM)
        case arm_emulator_type::r12l1:
            return std::make_unique<r12l1_core>(monitor, 12);
#else
        case arm_emulator_type::dynarmic:
#if defined(__SWITCH__)
            // JIT 内存由 libnx 的 Jit 提供，需要 hbloader 把相关 syscall 标记为可用。
            // 若拿不到（比如以 NSP 方式安装运行），静默回落到解释器，而不是直接崩掉。
            try {
                return std::make_unique<dynarmic_core>(monitor);
            } catch (const std::exception &e) {
                LOG_ERROR(FRONTEND_CMDLINE,
                    "dynarmic unavailable on this environment ({}), falling back to dyncom interpreter", e.what());
                return std::make_unique<dyncom_core>(monitor, 12);
            }
#else
            return std::make_unique<dynarmic_core>(monitor);
#endif
#endif

        case arm_emulator_type::dyncom:
            return std::make_unique<dyncom_core>(monitor, 12);

        default:
            break;
        }

        return nullptr;
    }

    exclusive_monitor_instance create_exclusive_monitor(arm_emulator_type arm_type, const std::size_t core_count) {
#if defined(__SWITCH__)
        if (arm_type == arm_emulator_type::r12l1) {
            arm_type = arm_emulator_type::dynarmic;
        }
#endif

        switch (arm_type) {
        case arm_emulator_type::unicorn:
            return nullptr;

        case arm_emulator_type::dyncom:
            return std::make_unique<r12l1::exclusive_monitor>(core_count);

#if EKA2L1_ARCH(ARM)
        case arm_emulator_type::r12l1:
            return std::make_unique<r12l1::exclusive_monitor>(core_count);
#else
        case arm_emulator_type::dynarmic:
            return std::make_unique<dynarmic_exclusive_monitor>(core_count);
#endif

        default:
            break;
        }

        return nullptr;
    }
}