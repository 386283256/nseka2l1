/*
 * Copyright (c) 2024 EKA2L1 Team / nseka2l1 port.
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

#include <sdl2/switch_platform.h>

#if defined(__SWITCH__)
#include <common/fileutils.h>
#include <common/log.h>

#include <switch.h>

#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>

#include <sys/stat.h>
#include <sys/types.h>

#include <dirent.h>
#include <pthread.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>

extern "C" {

    alignas(16) u8 __nx_exception_stack[0x2000];
    u64 __nx_exception_stack_size = sizeof(__nx_exception_stack);

    void __libnx_exception_handler(ThreadExceptionDump *ctx) {
        // __start__ is an absolute ELF zero. Use the actual runtime text address.
        u64 base = 0;
        asm volatile("adrp %0, __start__" : "=r"(base));
        FILE *f = std::fopen("sdmc:/switch/nseka2l1/crash_dump.txt", "wb");
        if (f) {
            std::fprintf(f, "error_desc=0x%X\n", ctx->error_desc);
            std::fprintf(f, "base=0x%016llX\n", static_cast<unsigned long long>(base));
            std::fprintf(f, "pc=0x%016llX (off=0x%llX)\n",
                static_cast<unsigned long long>(ctx->pc.x),
                static_cast<unsigned long long>(ctx->pc.x - base));
            std::fprintf(f, "lr=0x%016llX (off=0x%llX)\n",
                static_cast<unsigned long long>(ctx->lr.x),
                static_cast<unsigned long long>(ctx->lr.x - base));
            std::fprintf(f, "far=0x%016llX sp=0x%016llX fp=0x%016llX\n",
                static_cast<unsigned long long>(ctx->far.x),
                static_cast<unsigned long long>(ctx->sp.x),
                static_cast<unsigned long long>(ctx->fp.x));

            u64 fp = ctx->fp.x;
            for (int i = 0; i < 16 && fp != 0 && (fp & 7) == 0; i++) {
                const u64 *frame = reinterpret_cast<const u64 *>(fp);
                const u64 next_fp = frame[0];
                const u64 ret_lr = frame[1];
                std::fprintf(f, "bt[%d]=0x%016llX (off=0x%llX)\n", i,
                    static_cast<unsigned long long>(ret_lr),
                    static_cast<unsigned long long>(ret_lr >= base ? (ret_lr - base) : 0));
                if (next_fp <= fp) {
                    break;
                }
                fp = next_fp;
            }
            std::fflush(f);
            std::fclose(f);
        }
        eka2l1::log::flush_log();
    }
}

namespace eka2l1::sdl {
    namespace {
        bool romfs_mounted = false;
        bool socket_ready = false;
        bool applet_ready = false;

        bool ensure_directory(const std::string &path) {
            struct stat st = {};

            if (stat(path.c_str(), &st) == 0) {
                return S_ISDIR(st.st_mode);
            }

            return mkdir(path.c_str(), 0777) == 0;
        }

        void *emu_thread_trampoline(void *arg) {
            auto *fn = reinterpret_cast<std::function<void()> *>(arg);
            (*fn)();

            delete fn;
            return nullptr;
        }

        /**
         * @brief 把 romfs 里的一个目录递归同步到 SD 卡。
         *
         * EKA2L1 内部读资源用的是相对路径（"resources//sprite_norm.vert"、
         * "compat//panicBlackList.json"），而 .nro 里这些文件打包在 romfs 中。
         * 首次启动必须把它们落到数据目录，否则 graphics driver 初始化时
         * 找不到着色器，会走到 shader 加载失败的空指针路径上直接崩。
         *
         * @param romfs_dir 源目录，必须以 '/' 结尾
         * @param dest_dir  目标目录，必须以 '/' 结尾
         */
        void copy_romfs_tree(const std::string &romfs_dir, const std::string &dest_dir) {
            auto iterator = common::make_directory_iterator(romfs_dir, "");
            if (!iterator || !iterator->is_valid()) {
                std::fprintf(stderr, "nseka2l1: romfs dir %s is not readable\n", romfs_dir.c_str());
                return;
            }

            // 注意：这里刻意不用 dir_iterator::detail 去拿 entry.type。
            // detail=true 依赖 stat() 能正确区分 romfs 里的目录，而 libnx 的
            // romfs devoptab 对目录的 stat 行为没有保证；detail 保持默认 false 时
            // entry.type 更是压根不会被填充。改用 opendir() 探测：
            // 能打开就是目录，打不开就当普通文件。
            common::create_directories(dest_dir);

            int copied = 0;
            common::dir_entry entry = {};
            while (iterator->next_entry(entry) == 0) {
                if (entry.name.empty() || entry.name == "." || entry.name == "..")
                    continue;

                const std::string src = romfs_dir + entry.name;
                const std::string dst = dest_dir + entry.name;

                DIR *probe = opendir(src.c_str());
                if (probe) {
                    closedir(probe);
                    copy_romfs_tree(src + "/", dst + "/");
                } else if (!common::exists(dst)) {
                    // 已存在就不覆盖，方便用户自己替换资源
                    if (common::copy_file(src, dst, false)) {
                        copied++;
                    } else {
                        std::fprintf(stderr, "nseka2l1: failed to copy %s\n", src.c_str());
                        LOG_ERROR(FRONTEND_CMDLINE, "Failed to sync romfs resource {} -> {}", src, dst);
                    }
                }
            }

            if (copied > 0) {
                std::fprintf(stderr, "nseka2l1: synced %d file(s) from %s to %s\n", copied,
                    romfs_dir.c_str(), dest_dir.c_str());
                LOG_INFO(FRONTEND_CMDLINE, "Synced {} file(s) from {} to {}", copied, romfs_dir, dest_dir);
            }
        }
    }

    emu_thread::~emu_thread() {
        // 线程仍在跑时不能直接销毁，至少要 detach，避免资源泄漏
        if (joinable_) {
            pthread_detach(reinterpret_cast<pthread_t>(handle_));
            joinable_ = false;
        }
    }

    bool emu_thread::start(std::function<void()> fn, const std::size_t stack_size) {
        if (joinable_) {
            return false;
        }

        auto *pack = new std::function<void()>(std::move(fn));

        pthread_attr_t attr;
        if (pthread_attr_init(&attr) != 0) {
            delete pack;
            return false;
        }

        // libnx 的 __syscall_thread_create 要求 stack_size 页对齐，
        // 且 size 为 0 时会退化成 128KB。这里向下对齐到 4KB。
        const std::size_t aligned = stack_size & ~static_cast<std::size_t>(0xFFF);

        if (pthread_attr_setstacksize(&attr, aligned) != 0) {
            pthread_attr_destroy(&attr);
            delete pack;
            return false;
        }

        pthread_t tid = nullptr;
        const int res = pthread_create(&tid, &attr, &emu_thread_trampoline, pack);

        pthread_attr_destroy(&attr);

        if (res != 0) {
            delete pack;
            errno = res;
            return false;
        }

        handle_ = reinterpret_cast<void *>(tid);
        joinable_ = true;
        return true;
    }

    void emu_thread::join() {
        if (!joinable_) {
            return;
        }

        pthread_join(reinterpret_cast<pthread_t>(handle_), nullptr);
        joinable_ = false;
        handle_ = nullptr;
    }

    void emu_thread::detach() {
        if (!joinable_) {
            return;
        }

        // 放弃等待：线程可能永远卡在 guest 的循环里，这里只是不再持有它。
        pthread_detach(reinterpret_cast<pthread_t>(handle_));
        joinable_ = false;
        handle_ = nullptr;
    }

    bool switch_platform_init() {
        // 0) applet 服务（读取运行模式、设置 CPU 加速档需要它）
        if (R_SUCCEEDED(appletInitialize())) {
            applet_ready = true;
        }

        // 1) 挂载 .nro 内置的 romfs（存放 scripts/compat/resources）
        if (R_SUCCEEDED(romfsInit())) {
            romfs_mounted = true;
        } else {
            // 此时日志系统还没初始化，直接走 stderr（nxlink 可见）
            std::fprintf(stderr, "nseka2l1: romfsInit() failed, falling back to SD card resources\n");
        }

        // 2) 准备 SD 卡数据目录
        ensure_directory("sdmc:/switch");
        ensure_directory(SWITCH_DATA_ROOT);

        const std::string root = SWITCH_DATA_ROOT;
        ensure_directory(root + "/cache");
        ensure_directory(root + "/compat");
        ensure_directory(root + "/packages");
        ensure_directory(root + "/resources");

        // 3) EKA2L1 大量使用相对路径，直接把工作目录切过去
        if (chdir(root.c_str()) != 0) {
            std::fprintf(stderr, "nseka2l1: failed to chdir to %s: %s\n", root.c_str(), std::strerror(errno));
            return false;
        }

        // 3.5) 日志系统必须在 chdir 之后、且在任何 LOG_* 之前初始化。
        //      log::setup_log() 会以相对路径创建 EKA2L1.log，而 LOG_* 宏依赖
        //      它创建的全局 filterings/spd_logger；setup_log 是幂等的，
        //      stage_one() 里的再次调用会直接返回。
        eka2l1::log::setup_log(nullptr);

        // 3.6) 把 .nro 里 romfs 的资源铺到数据目录。
        //      模拟器内部用相对路径读 "resources//*.vert|frag" 和 "compat//*.json|yml"，
        //      没有这些文件 graphics driver 初始化会失败。
        if (romfs_mounted) {
            copy_romfs_tree("romfs:/resources/", root + "/resources/");
            copy_romfs_tree("romfs:/compat/", root + "/compat/");
            copy_romfs_tree("romfs:/scripts/", root + "/scripts/");
            copy_romfs_tree("romfs:/patch/", root + "/patch/");

            // romfs 根目录下的 panic.json（panic 名称映射表，缺失只影响报错可读性）
            if (!common::exists(root + "/panic.json")) {
                common::copy_file("romfs:/panic.json", root + "/panic.json", false);
            }

            // 着色器是 graphics driver 初始化的硬依赖，缺了会崩，这里显式确认一下
            const std::string probe = root + "/resources/sprite_norm.vert";
            if (!common::exists(probe)) {
                std::fprintf(stderr, "nseka2l1: WARNING shader resource missing: %s\n", probe.c_str());
                LOG_ERROR(FRONTEND_CMDLINE, "Shader resource missing: {} (graphics init will fail)", probe);
            }
        }

        // 4) BSD socket（gdbstub 远程调试、部分 Symbian 网络服务会用到）
        if (R_SUCCEEDED(socketInitializeDefault())) {
            socket_ready = true;
        } else {
            LOG_WARN(FRONTEND_CMDLINE, "socketInitializeDefault() failed, networking disabled");
        }

        // 5) 尽量以最高性能运行（模拟器对 CPU 很敏感）
        //
        // 注意：从相册（applet 模式）启动时，系统把 CPU 锁在 1020MHz，
        // ApmCpuBoostMode_FastLoad 基本无效；只有以「应用程序」方式启动
        // （在游戏上按住 R 再进 hbmenu，或安装成 NSP）才能跑到 1785MHz。
        // 两者差 1.75 倍，对解释器来说就是 1.75 倍帧数，值得在日志里点出来。
        {
            const AppletType applet_type = appletGetAppletType();
            const bool is_applet = (applet_type != AppletType_Application)
                && (applet_type != AppletType_SystemApplication);
            const Result boost_res = appletSetCpuBoostMode(ApmCpuBoostMode_FastLoad);

            if (is_applet) {
                LOG_WARN(FRONTEND_CMDLINE,
                    "Running as a library applet (album mode): CPU is capped at 1020MHz. "
                    "Launch via title override (hold R on a game) or install as NSP for 1785MHz (~1.75x).");
            } else if (R_FAILED(boost_res)) {
                LOG_WARN(FRONTEND_CMDLINE, "appletSetCpuBoostMode failed: 0x{:X}", boost_res);
            } else {
                LOG_INFO(FRONTEND_CMDLINE, "CPU boost mode enabled (application mode, up to 1785MHz)");
            }
        }

        LOG_INFO(FRONTEND_CMDLINE, "Switch platform ready, data root: {}", root);
        return true;
    }

    void switch_platform_exit() {
        appletSetCpuBoostMode(ApmCpuBoostMode_Normal);

        if (socket_ready) {
            socketExit();
            socket_ready = false;
        }

        if (romfs_mounted) {
            romfsExit();
            romfs_mounted = false;
        }

        if (applet_ready) {
            appletExit();
            applet_ready = false;
        }
    }

    std::string switch_data_root() {
        return SWITCH_DATA_ROOT;
    }

    void switch_window_size(int *width, int *height) {
        // 掌机 720p / 底座 1080p
        if (appletGetOperationMode() == AppletOperationMode_Console) {
            *width = 1920;
            *height = 1080;
        } else {
            *width = 1280;
            *height = 720;
        }
    }

    namespace {
        /// pl:u 的共享字体是拆开存的：Standard 一支覆盖拉丁/日文，
        /// 简体中文、繁体中文、韩文各是独立的补充字体。
        struct shared_font_slot {
            PlFontData data = {};
            int state = 0; ///< 0 = 还没尝试过，1 = 可用，-1 = 不可用
        };

        shared_font_slot g_shared_standard;
        shared_font_slot g_shared_chs;
        shared_font_slot g_shared_cht;

        bool ensure_pl_service() {
            static bool pl_ready = false;

            if (pl_ready) {
                return true;
            }

            if (R_FAILED(plInitialize(PlServiceType_User))) {
                std::fprintf(stderr, "nseka2l1: plInitialize() failed, UI text disabled\n");
                return false;
            }

            pl_ready = true;
            return true;
        }

        bool ensure_shared_font(shared_font_slot &slot, const PlSharedFontType type) {
            if (slot.state != 0) {
                return slot.state > 0;
            }

            if (!ensure_pl_service()) {
                slot.state = -1;
                return false;
            }

            if (R_FAILED(plGetSharedFontByType(&slot.data, type))) {
                slot.state = -1;
                return false;
            }

            slot.state = 1;
            return true;
        }

        _TTF_Font *open_shared_font(shared_font_slot &slot, const PlSharedFontType type, const int pt_size) {
            if (!ensure_shared_font(slot, type)) {
                return nullptr;
            }

            // 共享字体常驻内存，这里每次开一个新的 RWops（freesrc=1，TTF 会自己关）
            SDL_RWops *rw = SDL_RWFromConstMem(slot.data.address, static_cast<int>(slot.data.size));
            if (!rw) {
                return nullptr;
            }

            // 注意：TTF_OpenFontRW 失败时会自行关闭 freesrc 的 RWops，不要重复 close
            return TTF_OpenFontRW(rw, 1, pt_size);
        }
    }

    _TTF_Font *switch_load_ui_font(const int pt_size) {
        return open_shared_font(g_shared_standard, PlSharedFontType_Standard, pt_size);
    }

    _TTF_Font *switch_load_cjk_font(const int pt_size) {
        // 简体优先（大部分中文塞班应用是简中的），拿不到再退繁体。
        if (_TTF_Font *font = open_shared_font(g_shared_chs, PlSharedFontType_ChineseSimplified, pt_size)) {
            return font;
        }

        return open_shared_font(g_shared_cht, PlSharedFontType_ChineseTraditional, pt_size);
    }
}

// 把系统共享字体的原始 TTF 内存暴露给 FBS 的字体库（services 层不认识 SDL/libnx，
// 所以这里用 C 链接 + 裸指针）。
//
// 为什么需要：中文固件里的 CJK 字体是 .ccc（s60sc.ccc），EKA2L1 的 GDR 适配器
// 解析不了（实测 valid=false faces=0），于是应用内汉字只能靠日文字体兜底，
// 简体特有的字（弹 / 选 / 项 …）永远是方块。系统共享字体是完整 TTF，
// 覆盖整个 GB18030，可以作为字形回退的最终保障。
extern "C" std::uint8_t *nseka2l1_get_shared_cjk_font(std::uint64_t *size_out) {
    if (!size_out) {
        return nullptr;
    }

    *size_out = 0;

    if (eka2l1::sdl::ensure_shared_font(eka2l1::sdl::g_shared_chs, PlSharedFontType_ChineseSimplified)) {
        *size_out = eka2l1::sdl::g_shared_chs.data.size;
        return reinterpret_cast<std::uint8_t *>(eka2l1::sdl::g_shared_chs.data.address);
    }

    if (eka2l1::sdl::ensure_shared_font(eka2l1::sdl::g_shared_cht, PlSharedFontType_ChineseTraditional)) {
        *size_out = eka2l1::sdl::g_shared_cht.data.size;
        return reinterpret_cast<std::uint8_t *>(eka2l1::sdl::g_shared_cht.data.address);
    }

    if (eka2l1::sdl::ensure_shared_font(eka2l1::sdl::g_shared_standard, PlSharedFontType_Standard)) {
        *size_out = eka2l1::sdl::g_shared_standard.data.size;
        return reinterpret_cast<std::uint8_t *>(eka2l1::sdl::g_shared_standard.data.address);
    }

    return nullptr;
}

// -----------------------------------------------------------------------------
// glad 在桌面 GL 路径上会引用 dlopen 系列符号；Switch 上不存在动态加载，
// 这里提供空实现，保证链接通过（GLES 路径不会走到这些函数）。
// -----------------------------------------------------------------------------
extern "C" {
    void *dlopen(const char *file, int mode) {
        (void)file;
        (void)mode;
        return nullptr;
    }

    void *dlsym(void *handle, const char *name) {
        (void)handle;
        (void)name;
        return nullptr;
    }

    int dlclose(void *handle) {
        (void)handle;
        return 0;
    }

    char *dlerror() {
        return const_cast<char *>("dlopen is not supported on Nintendo Switch");
    }
}

#endif
