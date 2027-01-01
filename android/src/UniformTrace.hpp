#pragma once
#include <array>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <string>

namespace mobile::gl_stall {
struct UniformCounts {
    struct Bin { uint32_t calls{}, compared{}, equal{}; };
    std::array<Bin, 5> bins{};
    uint32_t replay{}, consecutive{}, candidateBytes{};
    uint32_t sameRangeEqual{}, sameRangeUnknown{};
    void merge(UniformCounts const &o) {
        for (size_t i=0; i<bins.size(); ++i) {
            bins[i].calls += o.bins[i].calls;
            bins[i].compared += o.bins[i].compared;
            bins[i].equal += o.bins[i].equal;
        }
        replay += o.replay;
        consecutive += o.consecutive;
        candidateBytes += o.candidateBytes;
        sameRangeEqual += o.sameRangeEqual;
        sameRangeUnknown += o.sameRangeUnknown;
    }
    std::string line() const {
        std::string s = "gu sameRangeEqual=" + std::to_string(sameRangeEqual) +
                        " sameRangeUnknown=" + std::to_string(sameRangeUnknown);
        const char *labels[]{"mat4","mat3","vec4","int","intv"};
        for (size_t i=0; i<bins.size(); ++i) {
            auto b = bins[i];
            s += std::string(" ") + labels[i] + "=" + std::to_string(b.calls) + "/" +
                 std::to_string(b.compared) + "/" + std::to_string(b.equal);
        }
        return s + " replay=" + std::to_string(replay) + " consecutive=" +
               std::to_string(consecutive) + " candidateBytes=" + std::to_string(candidateBytes);
    }
};
// Diagnostic only. Limit comparisons to scalar uploads within one program run.
struct UniformTrace {
    struct Entry { uint32_t location{}, kind{}, generation{}; unsigned char bytes[64]{}; };
    std::array<Entry, 128> entries{};
    uint32_t generation{1};
    bool touched{}, unknown{}, changed{};
    uint32_t previousCall{}, previousLocation{}, previousProgram{}, previousSite{};
    void invalidate() {
        previousSite = 0;
        if (!++generation) { entries = {}; generation = 1; }
    }
    void observe(UniformCounts &stats, unsigned kind, uint32_t program, uint32_t loc,
                 uint32_t count, const void *value, bool transpose = false,
                 uint32_t site = 0, uint32_t call = 0) {
        // Return PCs in the 1.26.71.1 uniform command decoder. Diagnostic only:
        // consecutive observed GL calls cannot prove a single decoder invocation.
        constexpr uint32_t sites[]{0x135f6600, 0x135f6530, 0x135f65dc, 0, 0x135f6610};
        bool replay = site && site == sites[kind];
        if (replay) ++stats.replay;
        constexpr unsigned widths[]{64,36,16,4,4};
        auto &b = stats.bins[kind];
        ++b.calls;
        touched = true;
        if (!program || program == UINT32_MAX || loc > INT32_MAX || count != 1 || !value || transpose) {
            unknown = true;
            invalidate();
            return;
        }
        auto &e = entries[loc % entries.size()];
        if (e.generation == generation && e.location == loc && e.kind == kind) {
            ++b.compared;
            if (!std::memcmp(e.bytes, value, widths[kind])) {
                ++b.equal;
                if (replay && previousSite == site && previousProgram == program &&
                    previousLocation == loc && call && previousCall == call - 1) {
                    ++stats.consecutive;
                    stats.candidateBytes += widths[kind];
                }
            }
            else changed = true;
        } else unknown = true;
        previousCall = call;
        previousProgram = program;
        previousLocation = loc;
        previousSite = replay ? site : 0;
        std::memcpy(e.bytes, value, widths[kind]);
        e.location = loc; e.kind = kind; e.generation = generation;
    }
    void finish(UniformCounts &stats, bool same) {
        if (same && touched) {
            if (unknown) ++stats.sameRangeUnknown;
            else if (!changed) ++stats.sameRangeEqual;
        }
        touched = unknown = changed = false;
    }
};
}
