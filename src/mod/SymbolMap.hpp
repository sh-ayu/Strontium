#pragma once

#include <cstddef>
#include <filesystem>
#include <string>

namespace sr {

struct SymbolMapResult {
    std::size_t names = 0;
    std::size_t resolved = 0;
    std::string error;
};

// Reads one mangled name per line from namesPath and writes "rva name" lines (sorted by RVA,
// relative to the game executable) for every name PreLoader can resolve.
SymbolMapResult buildSymbolMap(std::filesystem::path const& namesPath, std::filesystem::path const& mapPath);

} // namespace sr
