// Camera validation adapted from Neat for Android. Pure functions, no game memory access.
#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string_view>

namespace mobile {

struct Vec3 {
    float x, y, z;
};

inline float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
using Matrix = std::array<float, 16>;
struct RenderView {
    Matrix view, projection; // GLM column-major, origin relative to the world camera

    bool valid() const {
        for (auto const &m : {&view, &projection})
            for (float v : *m)
                if (!std::isfinite(v))
                    return false;
        auto const &p = projection;
        if (!(p[0] > 0.01f && p[0] < 100 && p[5] > 0.01f && p[5] < 100) || std::abs(p[11] + 1) > 0.001f ||
            std::abs(p[15]) > 0.001f || std::abs(p[3]) + std::abs(p[7]) > 0.001f)
            return false;
        auto const &v = view;
        Vec3 right{v[0], v[4], v[8]}, up{v[1], v[5], v[9]}, back{v[2], v[6], v[10]};
        return std::abs(dot(right, right) - 1) < 0.03f && std::abs(dot(up, up) - 1) < 0.03f &&
               std::abs(dot(back, back) - 1) < 0.03f && dot(cross(right, up), back) > 0.98f &&
               std::abs(v[3]) + std::abs(v[7]) + std::abs(v[11]) + std::abs(v[15] - 1) < 0.001f &&
               std::abs(v[12]) + std::abs(v[13]) + std::abs(v[14]) < 8;
    }
};
} // namespace mobile
