#pragma once

#include <cstdint>

namespace eka2l1::arm {
    class core;

    // Called after switching the MMU and before loading the new thread context.
    void switch_process_cache(core *cpu, std::uint64_t process_id, bool ngage_player);
}
