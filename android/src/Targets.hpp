#pragma once
#include <array>
#include <cstring>
#include <cstdint>
#include <string_view>
namespace mobile {
constexpr std::string_view Build = "fe42af0577971740c92ff18cd32978ef4287d824";
template <size_t N> constexpr auto decode(std::string_view hex) {
    std::array<unsigned char, N> out{};
    auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    for (size_t i = 0; i < N; ++i)
        out[i] = static_cast<unsigned char>(digit(hex[i * 2]) * 16 + digit(hex[i * 2 + 1]));
    return out;
}
enum Target {
#define TARGET(name, rva, kind, tail, bytes) name,
#include "Targets.inc"
#undef TARGET
    Count
};
enum Requirement { Required, Optional };
struct Definition {
    const char *name;
    uintptr_t rva;
    Requirement kind;
    size_t tail;
    std::array<unsigned char, 64> bytes;
};
constexpr Definition targets[] = {
#define TARGET(name, rva, kind, tail, bytes) {#name, rva, kind, tail, decode<64>(bytes)},
#include "Targets.inc"
#undef TARGET
};
// Pair a 48-byte prologue with 16 bytes at a per-target offset to distinguish repeated ECS accessors.
struct Scanner {
    static constexpr size_t DetourBytes = 20;
    uint32_t detoured{};
    std::array<unsigned, Count> hits{};
    std::array<uintptr_t, Count> offsets{};
    std::array<unsigned, 65536> buckets{};
    static unsigned hash(const unsigned char *p) {
        uint32_t w;
        std::memcpy(&w, p, 4);
        return (w ^ (w >> 16)) & 65535;
    }
    Scanner() {
        static_assert(Count <= 32);
        for (unsigned i = 0; i < Count; i++)
            buckets[hash(targets[i].bytes.data() + 36)] |= 1u << i;
    }
    void scan(const unsigned char *p, size_t len, uintptr_t base) {
        for (size_t j = 0; j + 64 <= len; j += 4) {
            auto bits = buckets[hash(p + j + 36)];
            for (unsigned i = 0; bits; ++i, bits >>= 1)
                if ((bits & 1) && j + targets[i].tail + 16 <= len &&
                    !std::memcmp(p + j, targets[i].bytes.data(), 48) &&
                    !std::memcmp(p + j + targets[i].tail, targets[i].bytes.data() + 48, 16)) {
                    ++hits[i];
                    offsets[i] = base + j;
                }
        }
    }
    // Another mod may already have detoured this function, which rewrites its first instructions. Only call this
    // after the build-id matched: it accepts the known address when every signature byte past the detour is intact.
    void acceptDetoured(const unsigned char *p, size_t len, uintptr_t base) {
        for (unsigned i = 0; i < Count; ++i) {
            auto &t = targets[i];
            if (hits[i] || t.rva < base || t.rva - base > len || len - (t.rva - base) < t.tail + 16)
                continue;
            auto at = p + (t.rva - base);
            if (!std::memcmp(at + DetourBytes, t.bytes.data() + DetourBytes, 48 - DetourBytes) &&
                !std::memcmp(at + t.tail, t.bytes.data() + 48, 16)) {
                hits[i] = 1;
                offsets[i] = t.rva;
                detoured |= 1u << i;
            }
        }
    }
    bool valid(unsigned i) const { return hits[i] == 1 && offsets[i] == targets[i].rva; }
};
bool resolve();
extern uintptr_t address[Count];
template <class Fn> Fn game(Target id) { return reinterpret_cast<Fn>(address[id]); }
} // namespace mobile
