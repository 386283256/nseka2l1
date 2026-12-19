/*
 * Copyright (c) 2024 EKA2L1 Team / nseka2l1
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

// nseka2l1 — Nintendo Switch 专用。
//
// Switch 上无法构建 libuv（子模块缺失，且 devkitA64 newlib 没有 sys/un.h、
// 也没有 epoll/kqueue），因此 src/bluetooth/protocols 与 src/internet/protocols
// 整体不参与编译。但上层仍有几处会引用它们导出的符号，这里提供空实现，
// 保证链接通过、socket_server / btman_server 等基础服务能正常创建。
//
// 运行时表现：依赖 Symbian socket / 蓝牙联网的应用会收到"不支持"的错误，
// 本地应用（安装、运行、图形、音频）不受影响。

#include <services/bluetooth/btmidman.h>
#include <services/bluetooth/protocols/overall.h>
#include <services/internet/protocols/overall.h>

#include <common/log.h>

namespace eka2l1::epoc::bt {
    void add_bluetooth_stack_protocols(socket_server *sock, epoc::bt::midman *mm, const bool oldarch) {
        (void)sock;
        (void)mm;
        (void)oldarch;

        LOG_WARN(SERVICE_BLUETOOTH,
            "nseka2l1: Bluetooth networking (inet midman) is not available on Nintendo Switch");
    }
}

namespace eka2l1::epoc::internet {
    void add_internet_stack_protocols(socket_server *sock, const bool oldarch) {
        (void)sock;
        (void)oldarch;

        LOG_WARN(SERVICE_INTERNET,
            "nseka2l1: Symbian internet socket stack is not available on Nintendo Switch");
    }
}
