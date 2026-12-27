#pragma once
// Unexported game functions have no symbol, so each hook keeps a table of their addresses per game
// build. The hook then checks the bytes at those addresses before it uses them.

#include <ll/api/Versions.h>

#include <array>
#include <cstddef>
#include <string>

namespace sr {

// The entry whose `patch` matches the running game (1.26.<patch>), or nullptr.
template <class Build, std::size_t N>
Build const* findGameBuild(std::array<Build, N> const& builds) {
    auto const version = ll::getGameVersion();
    if (version.major != 1 || version.minor != 26) return nullptr;
    for (auto const& build : builds) {
        if (version.patch == build.patch) return &build;
    }
    return nullptr;
}

inline std::string unsupportedGameBuild() {
    return "disabled: game version " + ll::getGameVersion().to_string() + " is not supported";
}

} // namespace sr
