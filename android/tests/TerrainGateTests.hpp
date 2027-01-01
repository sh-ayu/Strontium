#pragma once
#include "MenuSchema.hpp"
#include "TerrainGate.hpp"
inline void terrainGateTests() {
    using namespace mobile;
    TerrainGate gate;
    CHECK(!gate.accepts(8, 0));
    gate.publish(8, 1000, 96);
    CHECK(gate.accepts(8, 1249) && !gate.accepts(8, 1250) && !gate.accepts(16, 1001) && !gate.accepts(0, 1001));
    gate.close();
    CHECK(!gate.accepts(8, 1001));
    gate.publish(0, 2000, 96);
    CHECK(!gate.accepts(0, 2001));
    // The removed deep terrain option may still be in a saved file. It must load and do nothing.
    Settings old;
    CHECK(old.parse(Json::parse(R"({"terrain":{"foliageDistance":96,"maxBelowDepth":48}})")) &&
          old.value.terrain.foliageDistance == 96 && !old.value.terrain.maxBelowDepth);
    CHECK(!edit(old, "maxBelowDepth", "48"));
}
