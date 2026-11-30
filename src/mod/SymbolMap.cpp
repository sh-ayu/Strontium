// Strontium - /stro symbols: turns a list of mangled names (generated offline from the SDK
// headers) into an "RVA name" map of this game build, using LeviLamina's own symbol resolution.
// The map is used to put names on /stro sample reports.

#include "mod/SymbolMap.hpp"

#include <ll/api/memory/Symbol.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <vector>

namespace sr {

SymbolMapResult buildSymbolMap(std::filesystem::path const& namesPath, std::filesystem::path const& mapPath) {
    SymbolMapResult result;
    std::ifstream in(namesPath, std::ios::binary);
    if (!in) {
        result.error = "cannot read " + namesPath.string();
        return result;
    }
    auto const exe = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    auto const* dos = reinterpret_cast<IMAGE_DOS_HEADER const*>(exe);
    auto const* nt = reinterpret_cast<IMAGE_NT_HEADERS64 const*>(exe + dos->e_lfanew);
    std::uintptr_t const end = exe + nt->OptionalHeader.SizeOfImage;

    std::vector<std::pair<std::uintptr_t, std::string>> entries;
    std::string name;
    while (std::getline(in, name)) {
        if (!name.empty() && name.back() == '\r') name.pop_back();
        if (name.empty()) continue;
        ++result.names;
        auto const address = reinterpret_cast<std::uintptr_t>(ll::memory::SymbolView(name).resolve(true));
        if (!address) {
            ++result.missing;
            continue;
        }
        if (address < exe || address >= end) {
            if (result.samples.size() < 5) {
                char buffer[512];
                std::snprintf(buffer, sizeof buffer, "%p outside exe %p-%p: %s", reinterpret_cast<void*>(address),
                              reinterpret_cast<void*>(exe), reinterpret_cast<void*>(end), name.c_str());
                result.samples.push_back(buffer);
            }
            ++result.outside;
            continue;
        }
        entries.emplace_back(address - exe, std::move(name));
        name.clear();
    }
    std::sort(entries.begin(), entries.end());
    std::ofstream out(mapPath, std::ios::binary | std::ios::trunc);
    char rva[24];
    for (auto const& [offset, symbol] : entries) {
        std::snprintf(rva, sizeof rva, "%llx ", static_cast<unsigned long long>(offset));
        out << rva << symbol << '\n';
    }
    result.resolved = entries.size();
    return result;
}

} // namespace sr
