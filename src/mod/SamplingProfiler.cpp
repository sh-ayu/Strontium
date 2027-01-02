#include "mod/SamplingProfiler.hpp"
#include "mod/Runtime.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <dbghelp.h>
#include <timeapi.h>
#include <pdh.h>
#include <psapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace sr {
namespace {

constexpr int kMaxThreads = 12;
constexpr int kMaxDepth = 32;

// ---- Unwind tables -------------------------------------------------------------------------
// Each module's RUNTIME_FUNCTION table is read once before sampling, so stack walks never call
// RtlLookupFunctionEntry (which may take the dynamic-function-table lock held by a suspended JIT).

struct Module {
    std::uintptr_t base = 0, end = 0;
    RUNTIME_FUNCTION const* functions = nullptr;
    std::size_t count = 0;
    std::wstring name;
    bool system = false; // under the Windows directory (OS, D3D, GPU driver)
};

std::vector<Module> loadModules() {
    std::vector<Module> modules;
    HMODULE handles[1024];
    DWORD needed = 0;
    if (!EnumProcessModules(GetCurrentProcess(), handles, sizeof handles, &needed)) return modules;
    std::size_t const n = std::min<std::size_t>(needed / sizeof(HMODULE), std::size(handles));
    for (std::size_t i = 0; i < n; ++i) {
        auto const base = reinterpret_cast<std::uintptr_t>(handles[i]);
        auto const* dos = reinterpret_cast<IMAGE_DOS_HEADER const*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) continue;
        auto const* nt = reinterpret_cast<IMAGE_NT_HEADERS64 const*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) continue;
        Module m;
        m.base = base;
        m.end = base + nt->OptionalHeader.SizeOfImage;
        auto const& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
        if (dir.VirtualAddress && dir.Size) {
            m.functions = reinterpret_cast<RUNTIME_FUNCTION const*>(base + dir.VirtualAddress);
            m.count = dir.Size / sizeof(RUNTIME_FUNCTION);
        }
        wchar_t path[MAX_PATH];
        if (GetModuleFileNameW(handles[i], path, MAX_PATH)) {
            std::wstring full = path;
            wchar_t windows[MAX_PATH];
            UINT const wlen = GetWindowsDirectoryW(windows, MAX_PATH);
            m.system = wlen > 0 && wlen < MAX_PATH && full.size() > wlen && _wcsnicmp(full.c_str(), windows, wlen) == 0
                       && (full[wlen] == L'\\' || full[wlen] == L'/');
            auto const slash = full.find_last_of(L"\\/");
            m.name = slash == std::wstring::npos ? full : full.substr(slash + 1);
        }
        modules.push_back(std::move(m));
    }
    std::sort(modules.begin(), modules.end(), [](Module const& a, Module const& b) { return a.base < b.base; });
    return modules;
}

Module const* moduleFor(std::vector<Module> const& modules, std::uintptr_t pc) {
    auto it = std::upper_bound(modules.begin(), modules.end(), pc,
                               [](std::uintptr_t v, Module const& m) { return v < m.base; });
    if (it == modules.begin()) return nullptr;
    --it;
    return pc < it->end ? &*it : nullptr;
}

RUNTIME_FUNCTION const* functionFor(Module const& m, std::uintptr_t pc) {
    if (!m.functions) return nullptr;
    auto const rva = static_cast<DWORD>(pc - m.base);
    std::size_t lo = 0, hi = m.count;
    while (lo < hi) {
        std::size_t const mid = (lo + hi) / 2;
        if (m.functions[mid].EndAddress <= rva) lo = mid + 1;
        else hi = mid;
    }
    if (lo < m.count && m.functions[lo].BeginAddress <= rva && rva < m.functions[lo].EndAddress) return &m.functions[lo];
    return nullptr;
}

// ---- Sampling ------------------------------------------------------------------------------

struct Sample {
    std::uint8_t thread = 0;
    std::uint8_t depth = 0;
    FramePhase phase = FramePhase::Count; // Count: not the game thread
    std::uintptr_t pcs[kMaxDepth];
};

// Walks a suspended thread's stack. No allocation, no locks; faults are caught by SEH.
int walkStack(CONTEXT context, std::vector<Module> const& modules, std::uintptr_t* out) {
    int depth = 0;
    __try {
        while (depth < kMaxDepth && context.Rip) {
            out[depth++] = context.Rip;
            Module const* m = moduleFor(modules, context.Rip);
            RUNTIME_FUNCTION const* fn = m ? functionFor(*m, context.Rip) : nullptr;
            if (!fn) {
                if (depth > 1 || !m) break; // unknown code that is not a leaf: stop
                // Leaf function without unwind data: the return address is on top of the stack.
                context.Rip = *reinterpret_cast<DWORD64 const*>(context.Rsp);
                context.Rsp += 8;
                continue;
            }
            void* handlerData = nullptr;
            DWORD64 establisher = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, m->base, context.Rip, const_cast<RUNTIME_FUNCTION*>(fn), &context,
                             &handlerData, &establisher, nullptr);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return depth;
}

std::uint64_t cpuTime(HANDLE thread) {
    FILETIME created, exited, kernel, user;
    if (!GetThreadTimes(thread, &created, &exited, &kernel, &user)) return 0;
    auto value = [](FILETIME t) { return (static_cast<std::uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
    return value(kernel) + value(user);
}

std::string threadName(HANDLE thread, DWORD id) {
    std::string name;
    PWSTR description = nullptr;
    if (SUCCEEDED(GetThreadDescription(thread, &description)) && description) {
        int const size = WideCharToMultiByte(CP_UTF8, 0, description, -1, nullptr, 0, nullptr, nullptr);
        if (size > 1) {
            name.resize(static_cast<std::size_t>(size - 1));
            WideCharToMultiByte(CP_UTF8, 0, description, -1, name.data(), size, nullptr, nullptr);
        }
        LocalFree(description);
    }
    if (name.empty()) name = "thread " + std::to_string(id);
    return name;
}

struct ThreadInfo {
    DWORD id = 0;
    HANDLE handle = nullptr;
    std::string name;
    std::uint64_t cpuStart = 0, cpuEnd = 0;
    std::uint64_t samples = 0;
    bool main = false;
};

// ---- GPU utilisation (PDH) -----------------------------------------------------------------

struct GpuMeter {
    PDH_HQUERY query = nullptr;
    PDH_HCOUNTER counter = nullptr;
    bool ok = false;

    void start() {
        if (PdhOpenQueryW(nullptr, 0, &query) != ERROR_SUCCESS) return;
        if (PdhAddEnglishCounterW(query, L"\\GPU Engine(*engtype_3D)\\Utilization Percentage", 0, &counter) !=
            ERROR_SUCCESS)
            return;
        ok = PdhCollectQueryData(query) == ERROR_SUCCESS;
    }

    // Returns {this process, all processes} 3D engine utilisation in percent.
    std::pair<double, double> stop() {
        std::pair<double, double> result{-1, -1};
        if (!ok || PdhCollectQueryData(query) != ERROR_SUCCESS) {
            if (query) PdhCloseQuery(query);
            return result;
        }
        DWORD bytes = 0, count = 0;
        PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &bytes, &count, nullptr);
        std::vector<std::byte> buffer(bytes);
        auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buffer.data());
        if (PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &bytes, &count, items) == ERROR_SUCCESS) {
            std::wstring const own = L"pid_" + std::to_wstring(GetCurrentProcessId()) + L"_";
            // Engines of one adapter are separate instances; the busiest engine is the meaningful number.
            double mine = 0, all = 0;
            std::map<std::wstring, double> perEngine;
            for (DWORD i = 0; i < count; ++i) {
                if (items[i].FmtValue.CStatus != ERROR_SUCCESS) continue;
                std::wstring name = items[i].szName;
                double const v = items[i].FmtValue.doubleValue;
                if (name.find(own) != std::wstring::npos) mine += v;
                auto const engine = name.find(L"_eng_");
                perEngine[engine == std::wstring::npos ? name : name.substr(engine)] += v;
            }
            for (auto const& [_, v] : perEngine) all = std::max(all, v);
            result = {std::min(mine, 100.0), std::min(all, 100.0)};
        }
        PdhCloseQuery(query);
        return result;
    }
};

// ---- Symbols -------------------------------------------------------------------------------

using LookupFn = char const* const* (*)(void*, std::size_t*, unsigned int*);
using FreeFn = void (*)(char const* const*);

class Symbolizer {
public:
    Symbolizer(std::vector<Module> const& modules, std::filesystem::path const& mapPath) : mModules(modules) {
        // "rva mangled-name" lines written by /stro symbols.
        std::ifstream in(mapPath, std::ios::binary);
        std::string line;
        while (std::getline(in, line)) {
            auto const space = line.find(' ');
            if (space == std::string::npos) continue;
            std::uintptr_t rva = std::strtoull(line.substr(0, space).c_str(), nullptr, 16);
            std::string symbol = line.substr(space + 1);
            if (!symbol.empty() && symbol.back() == '\r') symbol.pop_back();
            mMap.try_emplace(rva, std::move(symbol));
        }
        if (HMODULE pl = GetModuleHandleW(L"PreLoader.dll")) {
            mLookup = reinterpret_cast<LookupFn>(GetProcAddress(pl, "pl_lookup_symbol_disp"));
            mFree = reinterpret_cast<FreeFn>(GetProcAddress(pl, "pl_free_lookup_result"));
        }
        mExe = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    }

    std::uintptr_t screenFill() const {
        for (auto const& [rva, name] : mMap) {
            if (name.starts_with("?fill@ScreenRenderer@@")) return mExe + rva;
        }
        return 0;
    }

    // Start address of the function containing pc (from the unwind table), or pc itself.
    std::uintptr_t functionStart(std::uintptr_t pc) const {
        if (Module const* m = moduleFor(mModules, pc))
            if (auto const* fn = functionFor(*m, pc)) return m->base + fn->BeginAddress;
        return pc;
    }

    std::string const& name(std::uintptr_t start) {
        auto [it, inserted] = mNames.try_emplace(start);
        if (inserted) it->second = resolve(start);
        return it->second;
    }

private:
    std::string resolve(std::uintptr_t start) const {
        Module const* m = moduleFor(mModules, start);
        std::string moduleName = "?";
        if (m) {
            int const size = WideCharToMultiByte(CP_UTF8, 0, m->name.c_str(), -1, nullptr, 0, nullptr, nullptr);
            if (size > 1) {
                moduleName.resize(static_cast<std::size_t>(size - 1));
                WideCharToMultiByte(CP_UTF8, 0, m->name.c_str(), -1, moduleName.data(), size, nullptr, nullptr);
            }
        }
        if (m && m->base == mExe) {
            if (auto it = mMap.find(start - mExe); it != mMap.end()) return readable(it->second);
        }
        if (m && m->base == mExe && mLookup) {
            std::size_t n = 0;
            unsigned int displacement = 0;
            if (auto const* names = mLookup(reinterpret_cast<void*>(start), &n, &displacement)) {
                std::string symbol = n ? names[0] : "";
                if (mFree) mFree(names);
                if (!symbol.empty()) {
                    char readable[1024];
                    DWORD const flags = UNDNAME_NO_MS_KEYWORDS | UNDNAME_NO_ACCESS_SPECIFIERS |
                                        UNDNAME_NO_FUNCTION_RETURNS | UNDNAME_NO_ALLOCATION_MODEL |
                                        UNDNAME_NO_MEMBER_TYPE | UNDNAME_NO_THROW_SIGNATURES;
                    if (UnDecorateSymbolName(symbol.c_str(), readable, sizeof readable, flags)) symbol = readable;
                    if (displacement) symbol += " +0x" + toHex(displacement);
                    return symbol;
                }
            }
        }
        return moduleName + "+0x" + toHex(m ? start - m->base : start);
    }

    static std::string readable(std::string const& symbol) {
        char out[1024];
        DWORD const flags = UNDNAME_NO_MS_KEYWORDS | UNDNAME_NO_ACCESS_SPECIFIERS | UNDNAME_NO_FUNCTION_RETURNS |
                            UNDNAME_NO_ALLOCATION_MODEL | UNDNAME_NO_MEMBER_TYPE | UNDNAME_NO_THROW_SIGNATURES;
        if (UnDecorateSymbolName(symbol.c_str(), out, sizeof out, flags)) return out;
        return symbol;
    }

    static std::string toHex(std::uintptr_t v) {
        char buffer[32];
        std::snprintf(buffer, sizeof buffer, "%llx", static_cast<unsigned long long>(v));
        return buffer;
    }

    std::vector<Module> const& mModules;
    LookupFn mLookup = nullptr;
    FreeFn mFree = nullptr;
    std::uintptr_t mExe = 0;
    std::unordered_map<std::uintptr_t, std::string> mNames;
    std::unordered_map<std::uintptr_t, std::string> mMap;
};

std::string utf8(std::wstring const& w) {
    std::string s;
    int const size = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (size > 1) {
        s.resize(static_cast<std::size_t>(size - 1));
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), size, nullptr, nullptr);
    }
    return s;
}

// Game thread, split by the frame section it was in (set by the timing hooks). For each section:
//  - owner: the first non-Windows module from the leaf up, i.e. whose code (or whose calls into
//    Windows, D3D or the GPU driver) the time went to. A mod's hook that calls back into the game
//    counts as the game for that part.
//  - leaf module: where the CPU actually was (shows driver / D3D time).
//  - mods on the stack: every non-game, non-Windows module anywhere on the stack. Strontium's own
//    timing hooks sit on most stacks, so its figure there is not its cost.
void writePhaseReport(std::ofstream& out, ProfileResult& result, std::vector<Sample> const& samples,
                      std::vector<Module> const& modules, Symbolizer& symbols) {
    constexpr std::size_t kPhases = static_cast<std::size_t>(FramePhase::Count);
    auto const exe = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    struct PhaseCounts {
        std::uint64_t samples = 0;
        std::map<std::string, std::uint64_t> owner, leaf, onStack;
        std::unordered_map<std::uintptr_t, std::uint64_t> exclusive, inclusive;
    };
    // Attribute each sampled fill once, walking outward past the game's UI wrappers.
    // This is sampled stack presence, not a count of draw calls.
    auto const fill = symbols.screenFill();
    std::map<std::string, std::uint64_t> fillCallers;
    std::uint64_t fillSamples = 0;
    std::array<PhaseCounts, kPhases> phases;
    std::uint64_t total = 0;
    auto moduleName = [&](Module const* m) {
        return m ? (m->base == exe ? std::string("game") : utf8(m->name)) : std::string("unknown code");
    };
    for (auto const& s : samples) {
        if (s.phase == FramePhase::Count) continue;
        ++total;
        auto& p = phases[static_cast<std::size_t>(s.phase)];
        ++p.samples;
        ++p.leaf[moduleName(moduleFor(modules, s.pcs[0]))];
        Module const* owner = nullptr;
        for (int d = 0; d < s.depth && !owner; ++d) {
            Module const* m = moduleFor(modules, s.pcs[d]);
            if (m && !m->system) owner = m;
        }
        ++p.owner[owner ? moduleName(owner) : std::string("Windows/driver only")];
        std::vector<Module const*> seen;
        std::uintptr_t starts[kMaxDepth];
        for (int d = 0; d < s.depth; ++d) {
            starts[d] = symbols.functionStart(s.pcs[d]);
            Module const* m = moduleFor(modules, s.pcs[d]);
            if (m && !m->system && m->base != exe && std::find(seen.begin(), seen.end(), m) == seen.end()) {
                seen.push_back(m);
                ++p.onStack[moduleName(m)];
            }
            bool dup = false;
            for (int e = 0; e < d && !dup; ++e) dup = starts[e] == starts[d];
            if (!dup) ++p.inclusive[starts[d]];
        }
        if (fill && s.phase == FramePhase::Ui) {
            for (int d = 0; d < s.depth; ++d) {
                if (starts[d] != fill) continue;
                ++fillSamples;
                std::string caller = "game or unresolved";
                for (int j = d + 1; j < s.depth; ++j) {
                    auto const* m = moduleFor(modules, s.pcs[j]);
                    if (!m || m->system || m->base == exe) continue;
                    caller = symbols.name(starts[j]);
                    break;
                }
                ++fillCallers[caller];
                break;
            }
        }
        ++p.exclusive[starts[0]];
    }
    if (total == 0) {
        out << "\n== Game thread by frame section ==\nNo samples were tagged (the game thread was not sampled).\n";
        return;
    }
    char line[2048];
    out << "\n== Game thread by frame section (" << total << " samples; % of the game thread) ==\n";
    auto sortedMap = [](std::map<std::string, std::uint64_t> const& m) {
        std::vector<std::pair<std::string, std::uint64_t>> v(m.begin(), m.end());
        std::sort(v.begin(), v.end(), [](auto const& a, auto const& b) { return a.second > b.second; });
        return v;
    };
    auto topFns = [](std::unordered_map<std::uintptr_t, std::uint64_t> const& map, std::size_t n) {
        std::vector<std::pair<std::uintptr_t, std::uint64_t>> v(map.begin(), map.end());
        std::sort(v.begin(), v.end(), [](auto const& a, auto const& b) { return a.second > b.second; });
        if (v.size() > n) v.resize(n);
        return v;
    };
    std::vector<std::size_t> order(kPhases);
    for (std::size_t i = 0; i < kPhases; ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return phases[a].samples > phases[b].samples; });
    std::string sectionSummary = "Game thread:";
    for (std::size_t i : order) {
        auto const& p = phases[i];
        if (p.samples == 0) continue;
        double const share = 100.0 * p.samples / total;
        std::snprintf(line, sizeof line, " %s %.0f%%", kFramePhaseNames[i], share);
        sectionSummary += line;
        std::snprintf(line, sizeof line, "\n### %s: %.1f%% (%llu samples)\n", kFramePhaseNames[i], share,
                      static_cast<unsigned long long>(p.samples));
        out << line;
        auto section = [&](char const* title, std::map<std::string, std::uint64_t> const& m, std::size_t n) {
            out << "  " << title << ":";
            std::size_t k = 0;
            for (auto const& [name, count] : sortedMap(m)) {
                if (k++ == n) break;
                std::snprintf(line, sizeof line, " %s %.1f%%,", name.c_str(), 100.0 * count / p.samples);
                out << line;
            }
            out << "\n";
        };
        section("owner (% of this section)", p.owner, 10);
        section("leaf module", p.leaf, 10);
        section("mods on the stack", p.onStack, 12);
        auto const phase = static_cast<FramePhase>(i);
        if (phase == FramePhase::Ui) {
            if (fill) {
                out << "  ScreenRenderer::fill samples: " << fillSamples << "/" << p.samples << "\n";
                section("fill by nearest external caller (% of UI)", fillCallers, 12);
            } else {
                out << "  ScreenRenderer::fill unavailable in symbol map\n";
            }
        }
        out << "  -- self time (% of this section) --\n";
        for (auto const& [fn, n] : topFns(p.exclusive, 15)) {
            std::snprintf(line, sizeof line, "  %6.2f%%  %s\n", 100.0 * n / p.samples, symbols.name(fn).c_str());
            out << line;
        }
        out << "  -- inclusive (% of this section) --\n";
        for (auto const& [fn, n] : topFns(p.inclusive, 25)) {
            std::snprintf(line, sizeof line, "  %6.2f%%  %s\n", 100.0 * n / p.samples, symbols.name(fn).c_str());
            out << line;
        }

        if (phase == FramePhase::EndFrame || phase == FramePhase::Ui) {
            std::string summary = std::string(kFramePhaseNames[i]) + " by owner:";
            std::size_t k = 0;
            for (auto const& [name, count] : sortedMap(p.owner)) {
                if (k++ == 4) break;
                std::snprintf(line, sizeof line, " %s %.0f%%", name.c_str(), 100.0 * count / p.samples);
                summary += line;
            }
            result.summary.push_back(summary);
        }
    }
    result.summary.push_back(sectionSummary);
}

} // namespace

ProfileResult runSamplingProfile(double seconds, std::filesystem::path const& outputDir,
                                 std::function<bool()> const& stop) {
    ProfileResult result;
    auto const modules = loadModules();
    DWORD const self = GetCurrentThreadId();
    DWORD const pid = GetCurrentProcessId();

    // 1. Find the busiest threads over half a second.
    std::vector<ThreadInfo> candidates;
    if (HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0); snap != INVALID_HANDLE_VALUE) {
        THREADENTRY32 entry{sizeof entry};
        for (BOOL more = Thread32First(snap, &entry); more; more = Thread32Next(snap, &entry)) {
            if (entry.th32OwnerProcessID != pid || entry.th32ThreadID == self) continue;
            HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE,
                                  entry.th32ThreadID);
            if (!h) continue;
            candidates.push_back({entry.th32ThreadID, h, {}, cpuTime(h)});
        }
        CloseHandle(snap);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    for (auto& t : candidates) t.cpuEnd = cpuTime(t.handle);
    std::sort(candidates.begin(), candidates.end(), [](ThreadInfo const& a, ThreadInfo const& b) {
        return a.cpuEnd - a.cpuStart > b.cpuEnd - b.cpuStart;
    });
    std::vector<ThreadInfo> threads;
    for (auto& t : candidates) {
        bool const busy = threads.size() < kMaxThreads && (t.cpuEnd - t.cpuStart) > 5'000 * 10; // > 1% of 0.5 s
        if (busy) threads.push_back(t);
        else CloseHandle(t.handle);
    }
    for (auto& t : threads) {
        t.name = threadName(t.handle, t.id);
        t.cpuStart = cpuTime(t.handle);
    }

    // 2. Sample.
    DWORD const gameThreadId = runtime().phaseThread.load(std::memory_order_relaxed);
    std::size_t const capacity = static_cast<std::size_t>(seconds * 1100) * std::max<std::size_t>(1, threads.size());
    std::vector<Sample> samples;
    samples.reserve(capacity);
    GpuMeter gpu;
    gpu.start();
    timeBeginPeriod(1);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    auto const begin = std::chrono::steady_clock::now();
    auto const deadline = begin + std::chrono::duration<double>(seconds);
    while (std::chrono::steady_clock::now() < deadline && !stop()) {
        for (std::size_t i = 0; i < threads.size() && samples.size() < capacity; ++i) {
            HANDLE h = threads[i].handle;
            if (SuspendThread(h) == static_cast<DWORD>(-1)) continue;
            CONTEXT context{};
            context.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
            Sample& s = samples.emplace_back(); // capacity reserved: no allocation while suspended
            s.thread = static_cast<std::uint8_t>(i);
            // Read while the thread is suspended, so it matches the stack below.
            if (threads[i].id == gameThreadId) s.phase = runtime().phase.load(std::memory_order_relaxed);
            s.depth = GetThreadContext(h, &context) ? static_cast<std::uint8_t>(walkStack(context, modules, s.pcs)) : 0;
            ResumeThread(h);
            if (s.depth == 0) samples.pop_back();
            else ++threads[i].samples;
        }
        Sleep(1);
    }
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
    timeEndPeriod(1);
    double const elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
    auto const [gpuMine, gpuAll] = gpu.stop();
    for (auto& t : threads) {
        t.cpuEnd = cpuTime(t.handle);
        CloseHandle(t.handle);
    }

    // 3. Aggregate per thread: exclusive (leaf) and inclusive (anywhere on the stack).
    Symbolizer symbols(modules, outputDir.parent_path() / "symbols" / "map.txt");
    struct Counts {
        std::unordered_map<std::uintptr_t, std::uint64_t> exclusive, inclusive;
        // Caller chains (up to 4 frames above the leaf), keyed by leaf function.
        std::unordered_map<std::uintptr_t, std::map<std::vector<std::uintptr_t>, std::uint64_t>> callers;
        // Direct callees of each function, for walking hot paths top-down.
        std::unordered_map<std::uintptr_t, std::unordered_map<std::uintptr_t, std::uint64_t>> children;
    };
    std::vector<Counts> perThread(threads.size());
    for (auto const& s : samples) {
        auto& c = perThread[s.thread];
        std::uintptr_t starts[kMaxDepth];
        for (int d = 0; d < s.depth; ++d) starts[d] = symbols.functionStart(s.pcs[d]);
        ++c.exclusive[starts[0]];
        std::vector<std::uintptr_t> chain;
        for (int d = 1; d < s.depth && d <= 4; ++d) chain.push_back(starts[d]);
        ++c.callers[starts[0]][chain];
        for (int d = 1; d < s.depth; ++d) {
            if (starts[d] != starts[d - 1]) ++c.children[starts[d]][starts[d - 1]];
        }
        for (int d = 0; d < s.depth; ++d) {
            bool seen = false;
            for (int e = 0; e < d && !seen; ++e) seen = starts[e] == starts[d];
            if (!seen) ++c.inclusive[starts[d]];
        }
    }

    // 4. Report.
    std::error_code ec;
    std::filesystem::create_directories(outputDir, ec);
    SYSTEMTIME now;
    GetLocalTime(&now);
    char fileName[64];
    std::snprintf(fileName, sizeof fileName, "profile-%04u%02u%02u-%02u%02u%02u.txt", now.wYear, now.wMonth, now.wDay,
                  now.wHour, now.wMinute, now.wSecond);
    result.reportPath = outputDir / fileName;
    std::ofstream out(result.reportPath, std::ios::binary);
    char line[2048];
    std::snprintf(line, sizeof line, "Strontium sampling profile: %.1f s, %zu samples, %zu threads\n", elapsed,
                  samples.size(), threads.size());
    out << line;
    if (gpuMine >= 0) {
        std::snprintf(line, sizeof line, "GPU 3D engine: this process %.0f%%, busiest engine (all processes) %.0f%%\n",
                      gpuMine, gpuAll);
        out << line;
        std::snprintf(line, sizeof line, "GPU 3D %.0f%% (this game), %.0f%% (busiest engine)", gpuMine, gpuAll);
        result.summary.push_back(line);
    } else {
        out << "GPU utilisation: unavailable\n";
    }
    out << "\n== Threads (CPU over the run) ==\n";
    for (auto const& t : threads) {
        double const cpu = (t.cpuEnd - t.cpuStart) / 1e7 / elapsed * 100.0;
        std::snprintf(line, sizeof line, "%6.1f%% CPU  %6llu samples  %s (id %lu)\n", cpu,
                      static_cast<unsigned long long>(t.samples), t.name.c_str(), t.id);
        out << line;
        if (result.summary.size() < 6) {
            std::snprintf(line, sizeof line, "%s: %.0f%% CPU", t.name.c_str(), cpu);
            result.summary.push_back(line);
        }
    }
    auto top = [](std::unordered_map<std::uintptr_t, std::uint64_t> const& map, std::size_t n) {
        std::vector<std::pair<std::uintptr_t, std::uint64_t>> v(map.begin(), map.end());
        std::sort(v.begin(), v.end(), [](auto const& a, auto const& b) { return a.second > b.second; });
        if (v.size() > n) v.resize(n);
        return v;
    };
    for (std::size_t i = 0; i < threads.size(); ++i) {
        auto const total = std::max<std::uint64_t>(1, threads[i].samples);
        out << "\n== " << threads[i].name << " (id " << threads[i].id << ") ==\n-- exclusive (self time) --\n";
        for (auto const& [fn, n] : top(perThread[i].exclusive, 30)) {
            std::snprintf(line, sizeof line, "%6.2f%%  %s\n", 100.0 * n / total, symbols.name(fn).c_str());
            out << line;
        }
        out << "-- inclusive (self + callees) --\n";
        for (auto const& [fn, n] : top(perThread[i].inclusive, 60)) {
            std::snprintf(line, sizeof line, "%6.2f%%  %s\n", 100.0 * n / total, symbols.name(fn).c_str());
            out << line;
        }
        // Who calls the hottest leaves.
        out << "-- callers of the top self-time functions --\n";
        for (auto const& [fn, n] : top(perThread[i].exclusive, 12)) {
            std::snprintf(line, sizeof line, "%6.2f%%  %s\n", 100.0 * n / total, symbols.name(fn).c_str());
            out << line;
            std::vector<std::pair<std::vector<std::uintptr_t>, std::uint64_t>> chains(
                perThread[i].callers[fn].begin(), perThread[i].callers[fn].end()
            );
            std::sort(chains.begin(), chains.end(), [](auto const& a, auto const& b) { return a.second > b.second; });
            for (std::size_t k = 0; k < chains.size() && k < 4; ++k) {
                std::snprintf(line, sizeof line, "        %5.2f%%  <- ", 100.0 * chains[k].second / total);
                out << line;
                for (std::size_t d = 0; d < chains[k].first.size(); ++d) {
                    if (d) out << "  <-  ";
                    out << symbols.name(chains[k].first[d]);
                }
                out << "\n";
            }
        }
        // Top-down hot path from the busiest function: follow the heaviest child at each level.
        out << "-- hot path (heaviest child at each level) --\n";
        if (!perThread[i].inclusive.empty()) {
            auto const root = top(perThread[i].inclusive, 1)[0].first;
            std::uintptr_t node = root;
            std::unordered_set<std::uintptr_t> visited;
            for (int level = 0; level < 40 && visited.insert(node).second; ++level) {
                std::snprintf(line, sizeof line, "%6.2f%%  %*s%s\n", 100.0 * perThread[i].inclusive[node] / total, level,
                              "", symbols.name(node).c_str());
                out << line;
                auto const& kids = perThread[i].children[node];
                if (kids.empty()) break;
                // Show siblings above 2% so branches are visible too.
                std::vector<std::pair<std::uintptr_t, std::uint64_t>> sorted(kids.begin(), kids.end());
                std::sort(sorted.begin(), sorted.end(), [](auto const& a, auto const& b) { return a.second > b.second; });
                for (std::size_t k = 1; k < sorted.size() && k < 6; ++k) {
                    if (100.0 * sorted[k].second / total < 2.0) break;
                    std::snprintf(line, sizeof line, "        %*s(also %.2f%% %s)\n", level, "",
                                  100.0 * sorted[k].second / total, symbols.name(sorted[k].first).c_str());
                    out << line;
                }
                node = sorted[0].first;
            }
        }
    }
    writePhaseReport(out, result, samples, modules, symbols);
    return result;
}

} // namespace sr
