#pragma once

#include <atomic>
#include <cstdint>
#include <fstream>
#include <map>
#include <mutex>
#include <string>

namespace eka2l1::epoc::left_softkey {
    enum class mode { automatic, standard, compatible };

    constexpr mode cycle(mode value, int direction) {
        return static_cast<mode>((static_cast<int>(value) + (direction < 0 ? 2 : 1)) % 3);
    }

    constexpr bool down_up_only(std::uint32_t uid, mode value) {
        return value == mode::compatible || (value == mode::automatic && uid == 0xE534CAFFu);
    }

    // The Switch frontend sets the working directory to the app data root.
    // One small file per UID keeps a failed write isolated to that application.
    class preferences {
        std::mutex mutex_;
        std::map<std::uint32_t, mode> cache_;

        static std::string path(std::uint32_t uid) {
            return "compat/left_softkey_" + std::to_string(uid) + ".txt";
        }

    public:
        mode get(std::uint32_t uid) {
            if (!uid) return mode::automatic;
            std::lock_guard<std::mutex> guard(mutex_);
            auto [entry, inserted] = cache_.emplace(uid, mode::automatic);
            if (inserted) {
                std::ifstream in(path(uid));
                std::string token;
                if (in >> token) {
                    if (token == "standard") entry->second = mode::standard;
                    if (token == "compatible") entry->second = mode::compatible;
                }
            }
            return entry->second;
        }

        bool set(std::uint32_t uid, mode value) {
            if (!uid) return false;
            std::lock_guard<std::mutex> guard(mutex_);
            cache_[uid] = value;
            std::ofstream out(path(uid), std::ios::trunc);
            out << (value == mode::standard ? "standard" :
                value == mode::compatible ? "compatible" : "auto") << '\n';
            out.close();
            return !out.fail();
        }
    };

    inline preferences settings;
    inline std::atomic<std::uint32_t> focused_uid{0};
}
