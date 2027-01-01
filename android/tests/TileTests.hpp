#pragma once
#include "VisibilityCache.hpp"

// Include after defining the host harness CHECK macro.
inline void runTileTests() {
    auto memo = std::make_unique<mobile::VisibilityCache>();
    int calls = 0;
    auto lookup = [&](int x, int y, int z) {
        ++calls;
        return ((x ^ y ^ z) & 1) != 0;
    };
    memo->begin(1, 2, true);
    int budget = 2;
    CHECK(memo->cell(-1, -1, -1, lookup, &budget));
    CHECK(!memo->cell(-2, -1, -1, lookup, &budget));
    CHECK(budget == 0 && calls == 2 && memo->cursorHits == 1);
    CHECK(memo->cell(-1, -1, -1, lookup, &budget));
    CHECK(!memo->cell(-3, -1, -1, lookup, &budget));
    CHECK(memo->denied == 1 && memo->misses == 2 && calls == 2 && budget == 0);
    budget = 1;
    CHECK(memo->cell(-3, -1, -1, lookup, &budget) && calls == 3);
    memo->begin(1, 2, true);
    CHECK(!memo->denied && !memo->cursorHits && !memo->queries && !memo->misses);
    CHECK(memo->cell(-1, -1, -1, lookup) && !memo->cursorHits);
    auto clear = [](int, int, int) { return false; };
    CHECK(!memo->cell(4095, -1, -1, clear));
    CHECK(memo->cell(-1, -1, -1, lookup) && memo->misses == 3);
    memo->begin(3, 4);
    CHECK(!memo->cell(-1, -1, -1, clear));
    CHECK(!memo->cell(-1, -1, -1, lookup) && !memo->cursorHits);
    auto reference = std::make_unique<mobile::VisibilityCache>();
    for (int pass = 0; pass < 3; ++pass) {
        memo->begin(1, 2, true);
        reference->begin(1, 2);
        int left = 1500, baseline = left;
        bool equal = true;
        for (int i = -2048; i < 2048; ++i) {
            int x = i % 49, y = (i / 49) % 7, z = i / 343;
            equal &= memo->cell(x,y,z,lookup,&left) == reference->cell(x,y,z,lookup,&baseline);
        }
        CHECK(equal && left == baseline && memo->denied == reference->denied &&
              memo->misses == reference->misses && memo->cursorHits > 0);
    }
}
