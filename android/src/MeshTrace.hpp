#pragma once
#include <bit>
#include <cstdint>
#include <cstdio>
#include <string>

namespace mobile::gl_stall {
// Observations only. Equal ranges do not imply interchangeable draws.
struct MeshCounts {
    uint32_t main{}, other{}, known{}, same{}, six{}, vertexStable{}, uniformStable{}, textureStable{}, quiet{}, contiguous{};
    void merge(MeshCounts const &m) {
        main += m.main; other += m.other; known += m.known; same += m.same; six += m.six;
        vertexStable += m.vertexStable; uniformStable += m.uniformStable; textureStable += m.textureStable;
        quiet += m.quiet; contiguous += m.contiguous;
    }
    std::string line() const {
        char s[320];
        std::snprintf(s, sizeof s, "gm main=%u other=%u known=%u same=%u six=%u vertexStable=%u uniformStable=%u textureStable=%u quiet=%u contiguous=%u",
                      main, other, known, same, six, vertexStable, uniformStable, textureStable, quiet, contiguous);
        return s;
    }
};
struct MeshTrace {
    struct Range {
        uintptr_t offset;
        uint32_t caller, fb, program, ebo, type, count, mode;
        bool operator==(Range const &) const = default;
    } last{};
    struct Stream {
        uintptr_t start{};
        uint32_t buffer{}, stride{}, mask{}, pending{};
        bool bad{};
        void attribute(uint32_t id, uint32_t vbo, uint32_t step, uintptr_t pos) {
            if (id >= 32 || !vbo || vbo == UINT32_MAX || !step || pending || (mask & (1u << id))) {
                bad = true;
                return;
            }
            if (!mask) { start = pos; buffer = vbo; stride = step; }
            else if (vbo != buffer || stride != step || pos != start + 16u * std::popcount(mask) ||
                     (1u << id) <= mask) bad = true;
            mask |= pending = 1u << id;
        }
        bool valid() const { return mask && !bad && !pending && stride >= 16u * std::popcount(mask); }
    } stream{}, prev{};
    uint32_t ebo{}, instances{};
    bool valid{}, vertex{}, uniform{}, texture{}, pipeline{}, seenVertex{};
    void draw(MeshCounts &m, Range r, uint32_t n) {
        if (r.caller == 0x135f4474) ++m.main; else ++m.other;
        bool ok = r.ebo && r.type && r.count && n && r.program != UINT32_MAX && r.fb != UINT32_MAX;
        if (ok) ++m.known;
        if (valid && ok && last == r) {
            ++m.same;
            if (r.count == 6) ++m.six;
            if (seenVertex && !vertex) ++m.vertexStable;
            if (!uniform) ++m.uniformStable;
            if (!texture) ++m.textureStable;
            if (seenVertex && !vertex && !uniform && !texture && !pipeline) {
                ++m.quiet;
                if (prev.valid() && stream.valid() && prev.buffer == stream.buffer && prev.mask == stream.mask &&
                    prev.stride == stream.stride && stream.start >= prev.start &&
                    stream.start - prev.start == uint64_t(instances) * prev.stride) ++m.contiguous;
            }
        }
        last = r; valid = ok; instances = n; prev = stream; stream = {};
        vertex = uniform = texture = pipeline = false;
    }
};
}

