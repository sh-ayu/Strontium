#pragma once
// Draws the game into a smaller window buffer. Android enlarges it to the screen.
// The game keeps its full size coordinates; only rectangles on the window are converted.
#include <cstdint>
#include <cstdlib>
#include <string>
namespace mobile {
struct Size {
    int w{}, h{};
    bool operator==(Size const &) const = default;
    bool valid() const { return w > 0 && h > 0 && w <= 16384 && h <= 16384; }
    uint64_t pack() const { return uint64_t(uint32_t(w)) << 32 | uint32_t(h); }
    static Size unpack(uint64_t v) { return {int(v >> 32), int(uint32_t(v))}; }
};
struct Rect {
    int x{}, y{}, w{}, h{};
    bool operator==(Rect const &) const = default;
};
constexpr int MinScale = 50, FullScale = 100;
// Same size means "leave it alone".
inline Size scaledSize(Size full, int percent) {
    if (!full.valid() || percent < MinScale || percent >= FullScale) return full;
    Size s{full.w * percent / 100 & ~1, full.h * percent / 100 & ~1};
    return s.w < 320 || s.h < 240 ? full : s;
}
// The window changes size a little after it is asked to, and can also be resized by the system.
// Convert only for a real buffer that is a reduced copy of the size the game knows.
inline bool reducedCopy(Size full, Size real) {
    if (!full.valid() || !real.valid() || real.w >= full.w || real.h >= full.h) return false;
    auto a = int64_t(real.w) * full.h, b = int64_t(real.h) * full.w;
    return std::llabs(a - b) * 100 <= b;
}
// Converts edges, not sizes, so that neighbouring rectangles still meet.
inline Rect scaledRect(Rect r, Size full, Size real) {
    auto edge = [](int64_t v, int from, int to) {
        auto n = v * to * 2 + from;
        auto d = int64_t(from) * 2;
        return int(n >= 0 ? n / d : -((-n + d - 1) / d));
    };
    int x = edge(r.x, full.w, real.w), y = edge(r.y, full.h, real.h);
    return {x, y, edge(int64_t(r.x) + r.w, full.w, real.w) - x, edge(int64_t(r.y) + r.h, full.h, real.h) - y};
}
// Every pixel the game asked for must stay inside, or thin clipped items could disappear.
inline Rect scaledClip(Rect r, Size full, Size real) {
    if (r.w <= 0 || r.h <= 0) return {scaledRect(r, full, real).x, scaledRect(r, full, real).y, 0, 0};
    auto out = scaledRect(r, full, real);
    if (out.w < 1) out.w = 1;
    if (out.h < 1) out.h = 1;
    return out;
}

// Decides when the window buffer has to change. The size Android reports for a window is not used to
// notice changes: on a 13T it keeps returning the full size after the buffer was made smaller.
struct ScalePlan {
    const void *window{};
    unsigned seen{};
    int applied = FullScale;
    Size full;
    // `calls` counts the game's own size requests, which replace ours. Returns true for a new full size.
    bool sync(const void *w, unsigned calls, Size now) {
        if (w == window && calls == seen) return false;
        window = w;
        seen = calls;
        full = now;
        applied = FullScale;
        return true;
    }
    bool due(int want) const { return full.valid() && want != applied; }
};
// What an A/B run really drew, per side. A pipeline delay or a single odd frame does not spoil a run.
struct ScaleCheck {
    struct Side {
        size_t frames{}, wrong{};
        Size last, odd;
    } off, on;
    void add(bool reduced, Size full, Size real) {
        auto &s = reduced ? on : off;
        ++s.frames;
        if (reduced ? reducedCopy(full, real) : real == full) s.last = real;
        else {
            ++s.wrong;
            s.odd = real;
        }
    }
    bool valid() const {
        auto good = [](Side const &s) { return s.frames && s.wrong * 50 <= s.frames; };
        return good(off) && good(on);
    }
    std::string text() const {
        auto one = [](const char *name, Side const &s) {
            auto size = [](Size v) { return std::to_string(v.w) + "x" + std::to_string(v.h); };
            auto out = std::string(name) + " " + size(s.last);
            if (s.wrong) out += " (" + std::to_string(s.wrong) + "/" + std::to_string(s.frames) + " " + size(s.odd) + ")";
            return out;
        };
        return one("OFF", off) + " " + one("ON", on);
    }
};

// Android side, in RenderScale.cpp.
bool installRenderScale(uintptr_t base);
// Any thread. Applied after the next present.
void setRenderScale(int percent);
// Render thread, after the game presented its main window.
void applyRenderScale(void *glContext, void *surface);
// Full size and the size last seen while drawing to the window. Empty until known.
struct ScaleState {
    Size full, real;
    int changes{}, refused{}, waits{}; // since the start: size requests, refusals, presents spent waiting
};
ScaleState renderScaleState();
} // namespace mobile
