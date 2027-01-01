#pragma once
#include "RenderScale.hpp"
inline void renderScaleTests() {
    using namespace mobile;
    const Size full{2712, 1220};
    CHECK(Size::unpack(full.pack()) == full);
    CHECK(!Size::unpack(0).valid());
    CHECK(scaledSize(full, 100) == full);
    CHECK((scaledSize(full, 75) == Size{2034, 914}));
    CHECK((scaledSize(full, 50) == Size{1356, 610}));
    CHECK(scaledSize(full, 49) == full && scaledSize(full, 101) == full);
    CHECK((scaledSize({640, 360}, 50) == Size{640, 360})); // too small to be useful
    for (int p = 50; p < 100; ++p) {
        auto s = scaledSize(full, p);
        CHECK(s.w % 2 == 0 && s.h % 2 == 0 && reducedCopy(full, s));
        CHECK((scaledRect({0, 0, full.w, full.h}, full, s) == Rect{0, 0, s.w, s.h}));
        // Neighbours share their edge, and nothing leaves the buffer.
        for (int x = 1; x < full.w; x += 37) {
            auto a = scaledRect({0, 0, x, 10}, full, s), b = scaledRect({x, 0, full.w - x, 10}, full, s);
            CHECK(a.x + a.w == b.x && b.x + b.w == s.w);
        }
    }
    // Before the buffer really changed, after it was restored, or after a rotation: no conversion.
    CHECK(!reducedCopy(full, full));
    CHECK(!reducedCopy(full, {1220, 2712}));
    CHECK(!reducedCopy(full, {1220, 1100}));
    CHECK(!reducedCopy({}, {100, 100}) && !reducedCopy(full, {}));
    CHECK(!reducedCopy(full, {4096, 1843}));
    const Size half{1356, 610};
    CHECK((scaledRect({-100, -51, 200, 100}, full, half) == Rect{-50, -25, 100, 50}));
    CHECK((scaledClip({10, 10, 0, 5}, full, half) == Rect{5, 5, 0, 0}));
    CHECK((scaledClip({10, 10, 1, 1}, full, half).w == 1));
    // Android may keep reporting the full size. That must neither repeat the change nor hide the way back.
    ScalePlan plan;
    int a = 0, b = 0, changed = 0;
    auto present = [&](const void *w, unsigned calls, Size now, int want) {
        plan.sync(w, calls, now);
        if (!plan.due(want)) return false;
        plan.applied = want;
        ++changed;
        return true;
    };
    CHECK(present(&a, 0, full, 50) && plan.full == full);
    for (int i = 0; i < 100; ++i) present(&a, 0, full, 50);
    CHECK(changed == 1);
    CHECK(present(&a, 0, full, 100) && !present(&a, 0, full, 100));
    CHECK(present(&a, 0, full, 75) && present(&a, 1, full, 75)); // the game asked for its size again
    CHECK(present(&b, 1, {2400, 1080}, 75) && (plan.full == Size{2400, 1080})); // new window
    CHECK(!ScalePlan{}.due(50));
    ScaleCheck check;
    CHECK(!check.valid());
    for (int i = 0; i < 100; ++i) {
        check.add(false, full, full);
        check.add(true, full, half);
    }
    CHECK(check.valid() && check.text() == "OFF 2712x1220 ON 1356x610");
    check.add(true, full, full); // one late frame is fine
    CHECK(check.valid() && check.text().find("(1/101 2712x1220)") != std::string::npos);
    for (int i = 0; i < 3; ++i) check.add(false, full, half);
    CHECK(!check.valid()); // the full size side really ran reduced
    // Settings: old files keep the full size, bad values are refused.
    Settings s;
    CHECK(s.parse(Json::object()) && s.options.renderScale == 100);
    CHECK(s.parse({{"androidRender", {{"clip", true}}}}) && s.options.renderScale == 100);
    CHECK(s.parse({{"androidRender", {{"renderScale", 75}}}}) && s.options.renderScale == 75);
    CHECK(s.encode()["androidRender"]["renderScale"] == 75);
    for (Json bad : {Json(49), Json(101), Json("75"), Json(75.5)})
        CHECK(!s.parse({{"androidRender", {{"renderScale", bad}}}}) && s.options.renderScale == 75);
    CHECK(edit(s, "renderScale", "60") && s.options.renderScale == 60);
    CHECK(!edit(s, "renderScale", "20") && s.options.renderScale == 60);
}
