#pragma once
// Include only in Hooks.cpp. The reporting function is also used by Runtime.cpp.
#include "World.hpp"
#include "TerrainOrder.hpp"
#include <pl/memory/Hook.hpp>
#include <algorithm>

namespace mobile {
namespace terrain_probe {
using Sort = void (*)(uintptr_t, uintptr_t, uintptr_t, unsigned);
inline Sort original{};
inline uintptr_t returnSite{};
struct Window {
    uint64_t orderedSkips{}, lists{}, entries{}, sampled{}, duplicates{}, differentPriority{}, truncated{}, unreadable{}, sortNs{};
    int tid{};
};
inline Window window;
inline std::atomic_flag busy = ATOMIC_FLAG_INIT;
inline std::atomic_bool installed{};

inline void observe(uintptr_t first, size_t count, uint64_t ns, bool skipped) {
    // The native sort just finished. Only the order changed. Copy at most 4 KiB.
    std::array<Candidate, 256> data;
    auto n = std::min(count, data.size());
    auto bytes = n * sizeof(Candidate);
    iovec dest{data.data(), bytes}, src{reinterpret_cast<void *>(first), bytes};
    bool ok = process_vm_readv(getpid(), &dest, 1, &src, 1, 0) == ssize_t(bytes);
    size_t duplicates = 0, different = 0;
    if (ok) {
        std::sort(data.begin(), data.begin() + n, [](auto &a, auto &b) {
            return a.xyz == b.xyz ? a.priority < b.priority : a.xyz < b.xyz;
        });
        for (size_t i = 1; i < n; ++i) {
            if (data[i].xyz != data[i-1].xyz) continue;
            ++duplicates;
            different += data[i].priority != data[i-1].priority;
        }
    }
    auto tid = gettid();
    if (busy.test_and_set(std::memory_order_acquire)) return;
    auto &w = window;
    ++w.lists;
    w.orderedSkips += skipped;
    w.entries += count;
    w.sampled += ok ? n : 0;
    w.truncated += count > n;
    w.unreadable += !ok;
    w.duplicates += duplicates;
    w.differentPriority += different;
    w.sortNs += ns;
    w.tid = w.tid && w.tid != tid ? -1 : tid;
    busy.clear(std::memory_order_release);
}

__attribute__((noinline)) inline void sortHook(uintptr_t first, uintptr_t last, uintptr_t depth, unsigned leftmost) {
    const bool diag = measuring.load(std::memory_order_relaxed);
    const bool fast = terrainFast.load(std::memory_order_relaxed);
    if ((!diag && !fast) || !first || first % alignof(Candidate) ||
        uintptr_t(__builtin_extract_return_addr(__builtin_return_address(0))) != returnSite ||
        leftmost != 1 || last <= first || (last-first) % sizeof(Candidate)) {
        original(first, last, depth, leftmost);
        return;
    }
    const auto count = (last-first)/sizeof(Candidate);
    auto start = diag ? Clock::now() : Clock::time_point{};
    const bool skipped = fast && alreadyOrdered(reinterpret_cast<const void *>(first), count);
    if (!skipped) original(first, last, depth, leftmost);
    if (!diag) return;
    auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start).count();
    if (measuring.load(std::memory_order_relaxed)) observe(first, count, ns, skipped);
}
} // namespace terrain_probe

inline bool installTerrainProbe(uintptr_t base) {
    using namespace terrain_probe;
    if (installed.load()) return true;
    if (!base || address[Level] != base + targets[Level].rva) return false;
    constexpr std::array<uint32_t, 8> entry{0xd101c3ff,0xa9017bfd,0xa9026ffc,0xa90367fa,
                                          0xa9045ff8,0xa90557f6,0xa9064ff4,0x910043fd};
    constexpr std::array<uint32_t, 11> caller{0xf9423660,0xf9423a61,0xeb01001f,0x54000f20,
        0xcb000028,0x52800fc9,0x52800023,0x9344fd08,0xdac01108,0xcb080522,0x94000152};
    auto addressSort = base + 0xadf0ebc;
    auto actual = entry;
    auto call = caller;
    if (!read(addressSort, actual) || actual != entry || !read(base + 0xadf094c, call) || call != caller)
        return false;
    constexpr std::array<uint32_t, 4> pair{0xb85fc289,0xb9400e68,0x6b08013f,0x540019ea};
    constexpr std::array<uint32_t, 5> insertion{0xb9401d8b,0xb9400d8a,0x6b0a017f,0xaa0903ea,0x54fffeea};
    constexpr std::array<uint32_t, 4> limits{0xf100151f,0x540015e0,0xf1005d1f,0x54001bcd};
    auto a = pair;
    auto b = insertion;
    auto c = limits;
    if (!read(base + 0xadf1228, a) || a != pair || !read(base + 0xadf12fc, b) || b != insertion ||
        !read(base + 0xadf0f34, c) || c != limits) return false;
    returnSite = base + 0xadf0978;
    if (pl::memory::hook(reinterpret_cast<Ptr>(addressSort), reinterpret_cast<Ptr>(sortHook),
                         reinterpret_cast<Ptr *>(&original), pl::memory::HookPriority::Normal) != 0) return false;
    installed.store(true);
    return true;
}

std::string terrainReport() {
    using namespace terrain_probe;
    if (!installed.load()) return "terrainSort unavailable";
    if (busy.test_and_set(std::memory_order_acquire)) return "terrainSort busy";
    auto w = window;
    window = {};
    busy.clear(std::memory_order_release);
    return "terrainSort tid=" + std::to_string(w.tid) + " lists=" + std::to_string(w.lists) +
           " entries=" + std::to_string(w.entries) + " sampled=" + std::to_string(w.sampled) +
           " duplicates=" + std::to_string(w.duplicates) + " priorityChanges=" + std::to_string(w.differentPriority) +
           " truncated=" + std::to_string(w.truncated) + " unreadable=" + std::to_string(w.unreadable) +
           " sortUs=" + std::to_string(w.sortNs/1000) + " orderedSkips=" + std::to_string(w.orderedSkips);
}
} // namespace mobile
