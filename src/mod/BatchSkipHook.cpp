// Strontium - skips the data-driven render preparation of entities that are already culled.
//
// LevelRendererCamera's entity loop (RVA 0x53e0df0 in 1.26.60.05) hands every queue entry to an
// unexported "add to the data-driven batch" function (RVA 0x6eba680). Each added actor later goes
// through the whole preparation (render params, Molang, animation, attachables) in the batch
// function (RVA 0x6eba910), and only near its end is the ShadowContext checked. So switching an
// entry to ShadowOnly does not save that work.
//
// This hook answers "handled" for an actor the queue hook already switched to ShadowOnly, without
// adding it. The caller then moves on to the next entry, as it does for every actor it added.
// It only acts while the game itself produces no shadow-only entries (shadow maps are not in use),
// so nothing that would appear on screen is dropped.
//
// The function has no symbol, so it is found by RVA and only hooked when the game version and the
// exact bytes of the function and its call site match the build it was taken from. Otherwise the
// option does nothing and the reason is shown in /stro status.

#include "mod/Runtime.hpp"

#include <ll/api/Versions.h>
#include <ll/api/memory/Hook.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

namespace sr {
namespace {

// Minecraft.Windows.exe 1.26.60.05.
constexpr std::uintptr_t kAddRva = 0x6eba680;
// bool add(Batch*, Actor&, shared_ptr<renderer> const&, ShadowContext): prologue and first checks.
constexpr unsigned char kAddBytes[] = {
    0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x8B, 0x05, 0x2F, 0xDA, 0x44,
    0x0B, 0x48, 0x31, 0xE0, 0x48, 0x89, 0x44, 0x24, 0x38, 0x4C, 0x8B, 0x51, 0x08, 0x4D, 0x85, 0xD2,
    0x0F, 0x84, 0xFB, 0x00, 0x00, 0x00, 0x49, 0x8B, 0x00, 0x48, 0x85, 0xC0, 0x0F, 0x84, 0xEF, 0x00,
    0x00, 0x00, 0x4D, 0x8B, 0x42, 0x38, 0x4D, 0x8B, 0x5A, 0x40, 0x4D, 0x29, 0xC3, 0x49, 0xC1, 0xEB};
// The push of the 24-byte batch element {renderer data, context, actor} near the end of add().
constexpr std::uintptr_t kPushRva = 0x6eba8b2;
constexpr unsigned char kPushBytes[] = {
    0x48, 0x8B, 0x43, 0x10, 0x48, 0x89, 0x44, 0x24, 0x20, 0x44, 0x88, 0x44, 0x24, 0x28, 0x48, 0x89,
    0x7C, 0x24, 0x30, 0x48, 0x8B, 0x51, 0x20, 0x48, 0x3B, 0x51, 0x28, 0x74, 0x18, 0x48, 0x8B, 0x44,
    0x24, 0x30, 0x48, 0x89, 0x42, 0x10, 0x0F, 0x10, 0x44, 0x24, 0x20, 0x0F, 0x11, 0x02};
// The call site in the entity loop: rdx = actor, rcx = batch, r8 = renderer, call add().
constexpr std::uintptr_t kCallRva = 0x53e17a9;
constexpr unsigned char kCallBytes[] = {0x49, 0x8B, 0x16, 0x48, 0x8D, 0x4D, 0x30, 0x4C, 0x8D, 0x85,
                                        0xB0, 0x01, 0x00, 0x00, 0xE8, 0xC4, 0x8E, 0xAD, 0x01};
// After the call: a true result goes straight to the next queue entry.
constexpr std::uintptr_t kResultRva = 0x53e1800;
constexpr unsigned char kResultBytes[] = {0x40, 0x84, 0xFF, 0x0F, 0x85, 0x21, 0xFE, 0xFF, 0xFF};

using AddFn = bool (*)(void* batch, Actor* actor, void* renderer, std::uint8_t context);

// LeviLamina keeps the address of this variable and writes the next function in the hook chain
// into it, before the hook goes live and again whenever another mod hooks the same function.
// So it must be long-lived storage passed by address, like LL_TYPE_INSTANCE_HOOK's own.
void* gOriginal = nullptr;
void* gTarget = nullptr;
std::mutex gMutex;
bool gAttempted = false;
bool gSharedWithOtherHook = false;
bool gClosed = true; // set by uninstall, cleared by allowBatchSkipHook(): no install after disable
std::atomic<bool> gInstalled{false};
std::string gStatus = "not requested";

constexpr std::uint8_t kShadowOnly = 1;

bool detour(void* batch, Actor* actor, void* renderer, std::uint8_t context) {
    InFlight guard;
    if (context == kShadowOnly && actor && shouldSkipBatchAdd(actor)) {
        runtime().counters.batchSkipped.add();
        return true;
    }
    return reinterpret_cast<AddFn>(gOriginal)(batch, actor, renderer, context);
}

bool readable(std::uintptr_t address, std::size_t size) {
    MEMORY_BASIC_INFORMATION info{};
    if (!VirtualQuery(reinterpret_cast<void const*>(address), &info, sizeof info)) return false;
    if (info.State != MEM_COMMIT || (info.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return false;
    return address + size <= reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize;
}

template <std::size_t N>
bool matches(std::uintptr_t exe, std::uintptr_t imageSize, std::uintptr_t rva, unsigned char const (&bytes)[N]) {
    if (rva + N > imageSize || !readable(exe + rva, N)) return false;
    return std::memcmp(reinterpret_cast<void const*>(exe + rva), bytes, N) == 0;
}

std::string validate(std::uintptr_t exe) {
    auto const version = ll::getGameVersion();
    if (version.major != 1 || version.minor != 26 || version.patch != 60)
        return "disabled: game version " + version.to_string() + " is not 1.26.60";
    auto const* dos = reinterpret_cast<IMAGE_DOS_HEADER const*>(exe);
    auto const* nt = reinterpret_cast<IMAGE_NT_HEADERS64 const*>(exe + dos->e_lfanew);
    std::uintptr_t const size = nt->OptionalHeader.SizeOfImage;
    if (!matches(exe, size, kAddRva, kAddBytes)) {
        // Another mod may already hook it: its 5-byte jmp replaces exactly the first four
        // instructions (push r14, rsi, rdi, rbp). The rest must still be the original code; the
        // hook is then chained (LeviLamina relocates the jmp into the trampoline).
        auto const* code = reinterpret_cast<unsigned char const*>(exe + kAddRva);
        if (!readable(exe + kAddRva, sizeof kAddBytes) || code[0] != 0xE9
            || std::memcmp(code + 5, kAddBytes + 5, sizeof kAddBytes - 5) != 0) {
            char first[8];
            std::snprintf(first, sizeof first, "%02X %02X", code[0], code[1]);
            return std::string("disabled: batch add function bytes differ (starts ") + first + ")";
        }
        gSharedWithOtherHook = true;
    }
    if (!matches(exe, size, kPushRva, kPushBytes)) return "disabled: batch element bytes differ";
    if (!matches(exe, size, kCallRva, kCallBytes)) return "disabled: entity loop call site differs";
    if (!matches(exe, size, kResultRva, kResultBytes)) return "disabled: entity loop result check differs";
    return {};
}

} // namespace

void ensureBatchSkipHook() {
    std::lock_guard lock(gMutex);
    if (gAttempted || gClosed) return;
    gAttempted = true;
    auto const exe = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    if (auto problem = validate(exe); !problem.empty()) {
        gStatus = std::move(problem);
        return;
    }
    gTarget = reinterpret_cast<void*>(exe + kAddRva);
    if (ll::memory::hook(gTarget, reinterpret_cast<void*>(&detour), &gOriginal, ll::memory::HookPriority::Normal) != 0) {
        gStatus = "disabled: hook failed";
        gTarget = nullptr;
        return;
    }
    gInstalled.store(true, std::memory_order_release);
    gStatus = gSharedWithOtherHook ? "active, chained after another mod's hook (bytes and version verified)"
                                   : "active (bytes and version verified)";
}

void allowBatchSkipHook() {
    std::lock_guard lock(gMutex);
    gClosed = false;
    if (!gInstalled.load()) {
        gAttempted = false;
        gStatus = "not requested";
    }
}

bool uninstallBatchSkipHook() {
    std::lock_guard lock(gMutex);
    gClosed = true; // a frame callback still running cannot install it again after this
    if (!gInstalled.load()) return true;
    if (!ll::memory::unhook(gTarget, reinterpret_cast<void*>(&detour))) {
        gStatus = "unhook failed";
        return false; // still installed: a later disable retries
    }
    gInstalled.store(false);
    gTarget = nullptr;
    gStatus = "not requested";
    return true;
}

bool batchSkipHookInstalled() { return gInstalled.load(std::memory_order_acquire); }

std::string batchSkipHookStatus() {
    std::lock_guard lock(gMutex);
    return gStatus;
}

} // namespace sr
