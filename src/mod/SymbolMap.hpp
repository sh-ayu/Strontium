#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

namespace sr {

struct SymbolMapResult {
    std::size_t names = 0;
    std::size_t resolved = 0;
    std::size_t missing = 0; // unknown to the symbol data (declared but not in this build)
    std::size_t outside = 0; // resolved outside the game executable
    std::vector<std::string> samples;
    std::string error;
};

// Reads one mangled name per line from namesPath and writes "rva name" lines (sorted by RVA,
// relative to the game executable) for every name PreLoader can resolve.
SymbolMapResult buildSymbolMap(std::filesystem::path const& namesPath, std::filesystem::path const& mapPath);

} // namespace sr
