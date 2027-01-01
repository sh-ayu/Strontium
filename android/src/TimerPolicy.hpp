#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
namespace mobile {
inline std::atomic<int64_t> timerUntil{}, sampleUntil{};
// Publish deadline and cadence together. Zero still disables both modes.
inline int64_t sampleLease(int64_t now, bool eight) { return (now + 50) * 2 + eight; }
inline std::atomic<uint64_t> timerSkipped{};
// 0 outside the measured part of a timer A/B run, 1 while OFF and 2 while ON is measured.
inline std::atomic<unsigned> benchSide{};
inline std::atomic<uint64_t> timerIssued{};
// Only the whole-frame timer has a verified no-query sentinel at the consumer.
struct TimerSampler {
    uintptr_t owner{};
    int64_t last{};
    int64_t issued{};
    bool eight{};
    unsigned phase{};
    bool skip(uintptr_t p, uintptr_t lr, uint32_t view, uint32_t forced, int64_t now, int64_t until, bool useEight = false) {
        if (!p || lr != 0x135f1a74 || view != 256 || forced || now >= until) {
            phase = 0;
            return false;
        }
        if (owner != p || now < last || now - last >= 50 || eight != useEight ||
            (useEight && now - issued >= 100)) phase = 0;
        eight = useEight;
        owner = p;
        last = now;
        if ((phase++ & (eight ? 7u : 3u)) != 0) return true;
        issued = now;
        return false;
    }
};
inline std::atomic<uint64_t> timerDeferrals{};
inline int64_t timerMillis() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
inline bool optionalPoll(uintptr_t lr) {
    return lr == 0x135f23d4 || lr == 0x135f59b0 || lr == 0x135f5ae0;
}
struct TimerRing {
    uint32_t capacity, published, writer, reader;
    bool shortQueue() const {
        if (capacity < 16 || capacity > 4096 || published >= capacity ||
            writer >= capacity || reader >= capacity) return false;
        auto pending = (published + capacity - reader) % capacity;
        auto used = (writer + capacity - reader) % capacity;
        return pending && pending <= 2 && used >= pending && used + 8 < capacity;
    }
};
struct TimerDelay {
    uintptr_t owner{};
    uint32_t head{};
    int64_t since{};
    // Let the original loop consume the rest of an available batch instead of
    // restarting the delay for each entry. A failed poll terminates the batch.
    uintptr_t draining{};
    void result(uintptr_t object, bool consumed) { draining = consumed ? object : 0; }
    bool defer(uintptr_t object, TimerRing ring, int64_t now) {
        if (draining == object || !ring.shortQueue()) return false;
        if (owner != object || head != ring.reader) {
            owner = object;
            head = ring.reader;
            since = now;
        }
        return now >= since && now - since < 12;
    }
};
}
