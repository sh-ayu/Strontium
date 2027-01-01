#pragma once
#include "RenderView.hpp"
#include "core/Culling.hpp"
#include <algorithm>
#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif

namespace mobile {
// Each lane stores one of +/-u-w, +/-t-w. The minimum over an AABB is
// positive exactly when all eight original vertices fail the same plane.
struct ClipPlanes {
    std::array<double,4> x{}, y{}, z{}, bias{};
    bool prepare(RenderView const &m) {
        if (!m.valid()) return false;
        auto &p = m.projection;
        auto &v = m.view;
        // Cap the unconstrained off-axis terms for the roundoff bound below.
        for (float n : p) if (std::abs(n) > 128) return false;
        for (int i=0; i<4; ++i) {
            auto coefficient = [&](int k) {
                return (i%2 ? -1. : 1.) * p[k+i/2] - p[k+3];
            };
            auto compose = [&](int col) {
                return coefficient(0)*v[col] + coefficient(4)*v[col+1] + coefficient(8)*v[col+2];
            };
            x[i] = compose(0);
            y[i] = compose(4);
            z[i] = compose(8);
            bias[i] = compose(12) + coefficient(12) - .1;
        }
        return true;
    }
    // nullopt means cancellation near a boundary: resolve with the original transform.
    std::optional<bool> classify(sr::Vec3d eye, sr::Box box) const {
        double lo[]{box.min.x-eye.x,box.min.y-eye.y,box.min.z-eye.z};
        double hi[]{box.max.x-eye.x,box.max.y-eye.y,box.max.z-eye.z};
        double scale = 1;
        for (int i=0; i<3; ++i) scale += std::max(std::abs(lo[i]),std::abs(hi[i]));
        // Valid view rows have norm <1.02 and translation <8. With bounded
        // projection the two double evaluation orders differ by much less than this.
        const double tolerance = scale * 1e-10;
        double best = -1e300;
#if defined(__aarch64__) && defined(__ARM_NEON)
        for (int i=0; i<4; i+=2) {
            auto support = [&](const double *coeff, int axis) {
                auto n = vld1q_f64(coeff+i);
                auto point = vbslq_f64(vcltzq_f64(n),vdupq_n_f64(hi[axis]),vdupq_n_f64(lo[axis]));
                return vmulq_f64(n,point);
            };
            auto xy = vaddq_f64(support(x.data(),0),support(y.data(),1));
            auto zw = vaddq_f64(support(z.data(),2),vld1q_f64(bias.data()+i));
            best = std::max(best,vmaxvq_f64(vaddq_f64(xy,zw)));
        }
#else
        for (int i=0; i<4; ++i) {
            auto support = [&](double n, int axis) { return n * (n < 0 ? hi[axis] : lo[axis]); };
            best = std::max(best, support(x[i],0)+support(y[i],1)+support(z[i],2)+bias[i]);
        }
#endif
        if (std::abs(best) <= tolerance) return std::nullopt;
        return best > 0;
    }
};
} // namespace mobile
