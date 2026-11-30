// Strontium - /stro symbols: turns a list of mangled names (generated offline from the SDK
// headers) into an "RVA name" map of this game build, using LeviLamina's own symbol resolution.
// The map is used to put names on /stro sample reports.

#include "mod/SymbolMap.hpp"

#include <ll/api/memory/Symbol.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <fstream>
#include <vector>

namespace sr {
namespace {

bool readable(std::uintptr_t address, std::size_t size) {
    MEMORY_BASIC_INFORMATION info{};
    if (!VirtualQuery(reinterpret_cast<void const*>(address), &info, sizeof info)) return false;
    if (info.State != MEM_COMMIT || (info.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return false;
    auto const regionEnd = reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize;
    return address + size <= regionEnd;
}

// Symbols may resolve to a small forwarding stub outside the executable. Follows the common jump
// forms (jmp [rip+d32], jmp rel32, mov rax imm64 + jmp rax) until the address lands in the exe.
std::uintptr_t followStubs(std::uintptr_t address, std::uintptr_t exe, std::uintptr_t end) {
    for (int hop = 0; hop < 4 && (address < exe || address >= end); ++hop) {
        if (!readable(address, 16)) return address;
        auto const* code = reinterpret_cast<unsigned char const*>(address);
        if (code[0] == 0xFF && code[1] == 0x25) { // jmp qword ptr [rip+disp32]
            std::int32_t disp;
            std::memcpy(&disp, code + 2, 4);
            std::uintptr_t const slot = address + 6 + disp;
            if (!readable(slot, 8)) return address;
            std::memcpy(&address, reinterpret_cast<void const*>(slot), 8);
        } else if (code[0] == 0xE9) { // jmp rel32
            std::int32_t disp;
            std::memcpy(&disp, code + 1, 4);
            address = address + 5 + disp;
        } else if (code[0] == 0x48 && code[1] == 0xB8 && code[10] == 0xFF && code[11] == 0xE0) { // mov rax, imm64; jmp rax
            std::memcpy(&address, code + 2, 8);
        } else {
            return address;
        }
    }
    return address;
}

} // namespace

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
        auto address = reinterpret_cast<std::uintptr_t>(ll::memory::SymbolView(name).resolve(true));
        if (address) address = followStubs(address, exe, end);
        if (!address) {
            ++result.missing;
            continue;
        }
        if (address < exe || address >= end) {
            if (result.samples.size() < 5) {
                char buffer[640];
                std::snprintf(buffer, sizeof buffer, "%p outside exe %p-%p: %s", reinterpret_cast<void*>(address),
                              reinterpret_cast<void*>(exe), reinterpret_cast<void*>(end), name.c_str());
                std::string text = buffer;
                if (readable(address, 16)) { // first bytes, to recognise other stub forms
                    auto const* code = reinterpret_cast<unsigned char const*>(address);
                    text += " bytes:";
                    for (int i = 0; i < 16; ++i) {
                        std::snprintf(buffer, sizeof buffer, " %02x", code[i]);
                        text += buffer;
                    }
                }
                result.samples.push_back(text);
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
