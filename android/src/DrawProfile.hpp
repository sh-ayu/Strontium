#pragma once
#include "MeshTrace.hpp"
#include "UniformTrace.hpp"
#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace mobile::gl_stall {
struct DrawKey {
    uint32_t api{}, caller{}, fb{}, program{}, count{}, mode{}, instances{};
    bool operator==(DrawKey const &) const = default;
};
struct DrawCounters {
    MeshCounts mesh;
    UniformCounts uniforms;
    std::array<uint32_t, 65> calls{};
    uint32_t overflow{}, binds{}, repeats{}, adjacent{};
};
struct DrawFrame : DrawCounters {
    std::array<DrawKey, 2048> keys{};
    size_t used{};
    uintptr_t endOffset{};
    uint32_t previousType{}, previousArray{};
    void record(DrawKey key, uintptr_t offset, uint32_t type, uint32_t buffer) {
        ++calls[key.api];
        if (used == keys.size()) { ++overflow; return; }
        unsigned width = type == 0x1401 ? 1 : type == 0x1403 ? 2 : type == 0x1405 ? 4 : 0;
        if (width && used && buffer != UINT32_MAX && key.program != UINT32_MAX && key.fb != UINT32_MAX &&
            type == previousType && previousArray == buffer && offset == endOffset && keys[used-1] == key)
            ++adjacent;
        endOffset = offset + uintptr_t(width) * key.count;
        previousType = type;
        previousArray = buffer;
        keys[used++] = key;
    }
};
struct DrawProfile : DrawCounters {
    struct Entry { DrawKey key{}; uint32_t hits{}; };
    std::vector<Entry> table;
    explicit DrawProfile(size_t capacity = 16384) : table(capacity ? capacity : 1) {}
    void add(DrawKey key, uint32_t n = 1) {
        uint32_t h = key.api;
        for (auto x : {key.caller, key.fb, key.program, key.count, key.mode, key.instances})
            h = (h ^ x) * 16777619u;
        h ^= h >> 16;
        for (unsigned i = 0; i < 32; ++i) {
            auto &e = table[(h + i) % table.size()];
            if (!e.hits || e.key == key) {
                e.key = key;
                e.hits += n;
                return;
            }
        }
        overflow += n;
    }
    void merge(DrawFrame const &frame) {
        for (size_t i = 0; i < frame.used; ++i) add(frame.keys[i]);
        mesh.merge(frame.mesh);
        uniforms.merge(frame.uniforms);
        adjacent += frame.adjacent;
        for (size_t i = 0; i < calls.size(); ++i) calls[i] += frame.calls[i];
        overflow += frame.overflow;
        binds += frame.binds;
        repeats += frame.repeats;
    }
    void emit(std::vector<std::string> &out, const char *const *labels) const {
        char line[192];
        std::snprintf(line, sizeof line, "gd overflow=%u arrayBinds=%u repeated=%u adjacent=%u", overflow, binds, repeats, adjacent);
        out.emplace_back(line);
        for (size_t i = 0; i < calls.size(); ++i)
            if (calls[i]) out.emplace_back(std::string("gd api=") + labels[i] + " total=" + std::to_string(calls[i]));
        for (auto const &e : table) if (e.hits) {
            auto k = e.key;
            std::snprintf(line, sizeof line, "gd api=%s r=%x fb=%u program=%u count=%u mode=%u instances=%u draws=%u",
                          labels[k.api], k.caller, k.fb, k.program, k.count, k.mode, k.instances, e.hits);
            out.emplace_back(line);
        }
    }
};
struct DrawState {
    static constexpr uint32_t unknown = UINT32_MAX;
    uint32_t fb = unknown, program = unknown, array = unknown;
    void framebuffer(uint32_t target, uint32_t value) {
        if (target == 0x8d40 || target == 0x8ca9) fb = value;
    }
    void buffer(DrawCounters &p, uint32_t target, uint32_t value) {
        if (target != 0x8892) return;
        ++p.binds;
        if (array != unknown && array == value) ++p.repeats;
        array = value;
    }
};
}
