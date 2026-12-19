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

#include <common/cvt.h>
#include <common/platform.h>
#include <common/virtualmem.h>

#if EKA2L1_PLATFORM(WIN32)
#include <Windows.h>
#elif EKA2L1_PLATFORM(SWITCH)
// nseka2l1: libnx/newlib 没有 mmap/mprotect，用堆内存 + 空实现的保护切换来顶替。
// Switch 用户态内存由 libnx 统一管理，模拟器的"预留/提交"语义在这里退化为
// 一次性 malloc；Symbian 应用的 RAM 需求（几十 MB）对 Switch 来说完全可接受。
#include <cstdio>
#include <cstdlib>
#include <cstring>
#elif EKA2L1_PLATFORM(UNIX) || EKA2L1_PLATFORM(DARWIN)
#include <sys/mman.h>
#include <sys/stat.h>

#include <fcntl.h>
#include <unistd.h>
#endif

namespace eka2l1::common {
    void *map_memory(const std::size_t size) {
#if EKA2L1_PLATFORM(WIN32)
        return VirtualAlloc(nullptr, size,
            MEM_RESERVE, PAGE_NOACCESS);
#elif EKA2L1_PLATFORM(SWITCH)
        const std::size_t aligned_size = (size + 0xFFF) & ~static_cast<std::size_t>(0xFFF);
        void *result = std::malloc(aligned_size);

        if (result) {
            std::memset(result, 0, aligned_size);
        }

        return result;
#else
        return mmap(nullptr, size, PROT_NONE,
            MAP_ANONYMOUS | MAP_PRIVATE, 0, 0);
#endif
    }

    bool unmap_memory(void *ptr, const std::size_t size) {
#if EKA2L1_PLATFORM(WIN32)
        const auto result = VirtualFree(ptr, 0, MEM_RELEASE);

        if (!result) {
#elif EKA2L1_PLATFORM(SWITCH)
        std::free(ptr);

        if (!ptr) {
#else
        const int result = munmap(ptr, size);

        if (result == -1) {
#endif
            return false;
        }

        return true;
    }

    bool commit(void *ptr, const std::size_t size, const prot commit_prot) {
#if EKA2L1_PLATFORM(WIN32)
        DWORD oldprot = 0;

        const auto res = VirtualAlloc(ptr, size, MEM_COMMIT,
            translate_protection(commit_prot));

        if (!res) {
#elif EKA2L1_PLATFORM(SWITCH)
        // 内存来自 malloc，已经可读写；这里只需保证内容干净
        if (!ptr) {
#else
        const int result = mprotect(ptr, size, translate_protection(commit_prot));

        if (result == -1) {
#endif
            return false;
        }

        return true;
    }

    bool decommit(void *ptr, const std::size_t size) {
#if EKA2L1_PLATFORM(WIN32)
        const auto res = VirtualFree(ptr, size, MEM_DECOMMIT);

        if (!res) {
#elif EKA2L1_PLATFORM(SWITCH)
        // 无法真正归还页，保持可用即可
        if (!ptr) {
#else
        const auto result = mprotect(ptr, size, PROT_NONE);

        if (result == -1) {
#endif
            return false;
        }

        return true;
    }

    bool change_protection(void *ptr, const std::size_t size,
        const prot new_prot) {
#if EKA2L1_PLATFORM(WIN32)
        DWORD oldprot = 0;
        const auto res = VirtualProtect(ptr, size,
            translate_protection(new_prot), &oldprot);

        if (!res) {
#elif EKA2L1_PLATFORM(SWITCH)
        // Switch 上不做内存保护切换（没有 mprotect），直接视为成功
        (void)size;
        (void)new_prot;

        if (!ptr) {
#else
        const int result = mprotect(ptr, size, translate_protection(new_prot));

        if (result == -1) {
#endif
            return false;
        }

        return true;
    }

    bool is_memory_wx_exclusive() {
#if EKA2L1_PLATFORM(UWP) || EKA2L1_PLATFORM(IOS) || EKA2L1_PLATFORM(ANDROID) || EKA2L1_PLATFORM(SWITCH)
        return true;
#else
        return false;
#endif
    }

    int get_host_page_size() {
#if EKA2L1_PLATFORM(WIN32)
        SYSTEM_INFO system_info = {};
        GetSystemInfo(&system_info);

        return system_info.dwPageSize;
#elif EKA2L1_PLATFORM(SWITCH)
        return 0x1000;
#else
        return sysconf(_SC_PAGESIZE);
#endif
    }

    void *map_file(const std::string &file_name, const prot perm, const std::size_t size, const bool is_private) {
#if EKA2L1_PLATFORM(WIN32)
        DWORD desired_access = 0;
        DWORD share_mode = 0;
        DWORD page_type = 0;
        DWORD map_type = 0;
        DWORD open_type = 0;

        switch (perm) {
        case prot_read: {
            desired_access = GENERIC_READ;
            share_mode = FILE_SHARE_READ;
            page_type = PAGE_READONLY;
            open_type = OPEN_ALWAYS;
            map_type = FILE_MAP_READ;

            break;
        }

        case prot_write: {
            desired_access = GENERIC_WRITE;
            share_mode = FILE_SHARE_WRITE;
            page_type = PAGE_READWRITE;
            open_type = OPEN_ALWAYS;
            map_type = FILE_MAP_WRITE;

            break;
        }

        case prot_read_write: {
            desired_access = GENERIC_WRITE | GENERIC_READ;
            share_mode = FILE_SHARE_WRITE | FILE_SHARE_READ;
            page_type = PAGE_READWRITE;
            open_type = OPEN_ALWAYS;
            map_type = FILE_MAP_WRITE | FILE_MAP_READ;

            break;
        }

        default: {
            return nullptr;
        }
        }

        if (is_private) {
            map_type = FILE_MAP_COPY;
        }

        const std::wstring filename_w = common::utf8_to_wstr(file_name);
        HANDLE file_handle = CreateFileW(filename_w.c_str(), desired_access, share_mode,
            NULL, open_type, NULL, NULL);

        if (file_handle == INVALID_HANDLE_VALUE) {
            return nullptr;
        }

        std::size_t map_size = size;
        if (map_size == 0) {
            DWORD size_high = 0;
            DWORD size_low = GetFileSize(file_handle, &size_high);

            map_size = (static_cast<std::size_t>(size_high) << 32) | size_low;
        }

        HANDLE map_file_handle = CreateFileMappingW(file_handle, NULL, page_type,
            map_size >> 32, static_cast<DWORD>(map_size), NULL);

        if (!map_file_handle || map_file_handle == INVALID_HANDLE_VALUE) {
            return nullptr;
        }

        auto map_ptr = MapViewOfFile(map_file_handle, map_type, 0, 0, 0);
#elif EKA2L1_PLATFORM(SWITCH)
        // Switch 上直接把文件读进内存（ROM 镜像通常几十 MB）
        std::FILE *file = std::fopen(file_name.c_str(), "rb");

        if (!file) {
            return nullptr;
        }

        std::fseek(file, 0, SEEK_END);
        const long file_size = std::ftell(file);
        std::fseek(file, 0, SEEK_SET);

        std::size_t map_size = size ? size : static_cast<std::size_t>(file_size);
        if (map_size == 0) {
            std::fclose(file);
            return nullptr;
        }

        void *map_ptr = std::malloc((map_size + 0xFFF) & ~static_cast<std::size_t>(0xFFF));
        if (!map_ptr) {
            std::fclose(file);
            return nullptr;
        }

        std::memset(map_ptr, 0, (map_size + 0xFFF) & ~static_cast<std::size_t>(0xFFF));

        const std::size_t read_size = std::fread(map_ptr, 1, map_size, file);
        std::fclose(file);

        if (read_size != map_size) {
            std::free(map_ptr);
            return nullptr;
        }
#else
        int open_mode = 0;
        const int prot_mode = translate_protection(perm);

        switch (perm) {
        case prot_read: {
            open_mode = O_RDONLY;
            break;
        }

        case prot_write: {
            open_mode = O_WRONLY | O_CREAT;
            break;
        }

        case prot_read_write: {
            open_mode = O_RDWR | O_CREAT;
            break;
        }

        default: {
            return nullptr;
        }
        }

        int file_handle = open(file_name.c_str(), open_mode, 0);

        if (file_handle == -1) {
            return nullptr;
        }

        std::size_t map_size = size;

        if (perm == prot_read || (perm == prot_read_write && size == 0)) {
            struct stat file_stat;
            stat(file_name.c_str(), &file_stat);

            map_size = file_stat.st_size;
        }

        auto map_ptr = mmap(nullptr, map_size, prot_mode, MAP_PRIVATE, file_handle, 0);
#endif

        return map_ptr;
    }

    bool unmap_file(void *ptr) {
#if EKA2L1_PLATFORM(WIN32)
        UnmapViewOfFile(ptr);
#elif EKA2L1_PLATFORM(SWITCH)
        std::free(ptr);
#endif

        return true;
    }

    void *align_address_to_host_page(void *original) {
        return reinterpret_cast<void *>(reinterpret_cast<std::uint64_t>(original) & ~(get_host_page_size() - 1));
    }
}
