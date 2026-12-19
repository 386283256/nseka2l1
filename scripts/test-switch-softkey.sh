#!/usr/bin/env bash
# Host regression test. Run with bash scripts/test-switch-softkey.sh.
set -eu
root="$(cd "$(dirname "$0")/.." && pwd)"
work="$(mktemp -d)"
trap 'rm -f "$work/check" "$work/compat/left_softkey_3845442303.txt" "$work/compat/left_softkey_42.txt" "$work/compat/left_softkey_43.txt"; rmdir "$work/compat" "$work"' EXIT
cd "$work"
mkdir compat
"${CXX:-g++}" -std=c++17 -I"$root/src/emu/services/include" -x c++ -o check - <<'CPP'
#include <services/window/left_softkey.h>
#include <cassert>
#include <cstdio>

using namespace eka2l1::epoc::left_softkey;
int main() {
    constexpr unsigned seven = 0xE534CAFFu;
    static_assert(down_up_only(seven, mode::automatic));
    static_assert(!down_up_only(42, mode::automatic));
    static_assert(!down_up_only(seven, mode::standard));
    static_assert(down_up_only(42, mode::compatible));
    static_assert(cycle(mode::automatic, -1) == mode::compatible);
    static_assert(cycle(mode::compatible, 1) == mode::automatic);
    static_assert(cycle(mode::standard, -1) == mode::automatic);
    preferences first;
    assert(!first.set(0, mode::standard));
    assert(first.get(seven) == mode::automatic);
    assert(first.set(seven, mode::standard));
    assert(first.set(42, mode::compatible));
    assert(first.get(seven) == mode::standard);
    preferences reopened;
    assert(reopened.get(42) == mode::compatible);
    assert(reopened.get(seven) == mode::standard);
    assert(reopened.set(seven, mode::automatic));
    std::ofstream("compat/left_softkey_43.txt") << "invalid";
    preferences restored;
    assert(restored.get(seven) == mode::automatic);
    assert(restored.get(42) == mode::compatible);
    assert(restored.get(43) == mode::automatic);
    std::puts("Switch left softkey tests passed");
}
CPP
./check
