// Strontium - optional distance & crowd-based entity animation throttling hook.
//
// Hooks ClientAnimationComponent::visitApplyContext (RVA 0x1e874f0 in Minecraft.Windows.exe
// 1.26.60.05) on first use when entityCulling.animationThrottle is enabled. Skipping intermediate
// frames leaves AnimationComponent::mBoneOrientations intact (the same early-return mechanism used
// inside 0x6194b40), while Actor::getInterpolatedPosition continues updating world movement every
// frame.

#include "core/AnimThrottle.hpp"
#include "core/Culling.hpp"
#include "mod/GameBuild.hpp"
#include "mod/Runtime.hpp"
#include "mod/LLCompat.h"

#include <ll/api/memory/Hook.h>
#include <mc/world/actor/Actor.h>
#include <mc/world/actor/animation/AnimationComponent.h>
#include <mc/world/actor/animation/AnimationComponentGroupType.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

using llcompat::raw;

namespace sr {
namespace {

struct Build {
    int patch; // 1.26.<patch>
    std::uintptr_t rva; // ClientAnimationComponent::visitApplyContext
    std::array<unsigned char, 31> prologue; // up to mov rcx, [rcx+0xc0]; call; mov rdi, rax
};

constexpr std::array kBuilds{
    // 1.26.60.5
    Build{
        .patch = 60,
        .rva = 0x1e874f0,
        .prologue = {0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x89, 0xD6, 0x48,
                     0x89, 0xCB, 0x48, 0x8B, 0x89, 0xC0, 0x00, 0x00, 0x00, 0xE8, 0xC4, 0x37, 0x30, 0x04,
                     0x48, 0x89, 0xC7},
    },
    // 1.26.70.3
    Build{
        .patch = 70,
        .rva = 0xa25e40,
        .prologue = {0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x89, 0xD6, 0x48,
                     0x89, 0xCB, 0x48, 0x8B, 0x89, 0xC0, 0x00, 0x00, 0x00, 0xE8, 0xA4, 0xC6, 0x4F, 0x02,
                     0x48, 0x89, 0xC7},
    },
};

using VisitApplyContextFn = void (*)(AnimationComponent const* self, void const* visitor);

void* gOriginal = nullptr;
void* gTarget = nullptr;
Build const* gBuild = nullptr;
std::mutex gMutex;
bool gAttempted = false;
bool gClosed = true;
std::atomic<bool> gInstalled{false};
std::string gStatus = "not requested";

void detour(AnimationComponent const* self, void const* visitor) {
    InFlight guard;
    auto& rt = runtime();
    auto const* settings = rt.settings.load(std::memory_order_acquire);
    if (settings && settings->active && !rt.bypass.load(std::memory_order_relaxed)
        && settings->config.entityCulling.enabled && settings->config.entityCulling.animationThrottle && self) {
        auto const wp = currentWorldPassInfo();
        if (wp.active && self->mAnimationComponentInitialized && self->mLastUpdateFrame != -1
            && !raw(self->mBoneOrientations).empty()
            && self->mAnimationComponentGroupType == AnimationComponentGroupType::Client) {
            Actor const* actor = raw(self->mRenderParams).mActor;
            if (actor && !actor->isPlayer()) {
                Actor const* local = rt.localPlayer.load(std::memory_order_relaxed);
                bool const protectedActor =
                    (local && (actor == local || actor == rt.localVehicle.load(std::memory_order_relaxed)
                               || actor->getVehicle() == local))
                    || categorize(static_cast<std::uint32_t>(actor->getEntityTypeId()), false) == ActorCategory::Never;
                if (!protectedActor) {
                    rt.counters.animChecked.add(1);
                    auto const& pos = actor->getPosition();
                    double const dx = static_cast<double>(pos.x) - wp.eyeX;
                    double const dy = static_cast<double>(pos.y) - wp.eyeY;
                    double const dz = static_cast<double>(pos.z) - wp.eyeZ;
                    double const distSq = dx * dx + dy * dy + dz * dz;
                    auto const frame = rt.frame.load(std::memory_order_relaxed);
                    if (shouldSkipAnimationUpdate(
                            distSq,
                            settings->config.entityCulling.animationThrottleDistance,
                            wp.visibleActors,
                            frame,
                            reinterpret_cast<std::uintptr_t>(actor)
                        )) {
                        rt.counters.animSkipped.add(1);
                        return;
                    }
                }
            }
        }
    }
    reinterpret_cast<VisitApplyContextFn>(gOriginal)(self, visitor);
}

bool readable(std::uintptr_t address, std::size_t size) {
    MEMORY_BASIC_INFORMATION info{};
    if (!VirtualQuery(reinterpret_cast<void const*>(address), &info, sizeof info)) return false;
    if (info.State != MEM_COMMIT || (info.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return false;
    auto const base = reinterpret_cast<std::uintptr_t>(info.BaseAddress);
    if (address < base) return false;
    std::size_t const offset = static_cast<std::size_t>(address - base);
    return offset <= info.RegionSize && size <= info.RegionSize - offset;
}

template <std::size_t N>
bool matches(std::uintptr_t exe, std::uintptr_t imageSize, std::uintptr_t rva, std::array<unsigned char, N> const& bytes) {
    if (rva > imageSize || N > imageSize - rva || !readable(exe + rva, N)) return false;
    return std::memcmp(reinterpret_cast<void const*>(exe + rva), bytes.data(), N) == 0;
}

std::string validate(std::uintptr_t exe) {
    gBuild = findGameBuild(kBuilds);
    if (!gBuild) return unsupportedGameBuild();
    auto const& b = *gBuild;
    if (!exe || !readable(exe, sizeof(IMAGE_DOS_HEADER))) return "disabled: exe header unreadable";
    auto const* dos = reinterpret_cast<IMAGE_DOS_HEADER const*>(exe);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0) return "disabled: invalid DOS header";
    auto const ntAddr = exe + static_cast<std::uintptr_t>(dos->e_lfanew);
    if (!readable(ntAddr, sizeof(IMAGE_NT_HEADERS64))) return "disabled: NT header unreadable";
    auto const* nt = reinterpret_cast<IMAGE_NT_HEADERS64 const*>(ntAddr);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return "disabled: invalid NT header";
    std::uintptr_t const size = nt->OptionalHeader.SizeOfImage;
    if (!matches(exe, size, b.rva, b.prologue)) {
        if (b.rva + b.prologue.size() > size
            || !readable(exe + b.rva, b.prologue.size())) {
            return "disabled: visitApplyContext address unreadable";
        }
        auto const* code = reinterpret_cast<unsigned char const*>(exe + b.rva);
        if (code[0] == 0xE9) {
            return "disabled: another mod already hooks visitApplyContext";
        }
        char first[8];
        std::snprintf(first, sizeof first, "%02X %02X", code[0], code[1]);
        return std::string("disabled: visitApplyContext prologue differs (starts ") + first + ")";
    }
    return {};
}

} // namespace

void ensureAnimThrottleHook() {
    std::lock_guard lock(gMutex);
    if (gAttempted || gClosed) return;
    gAttempted = true;
    auto const exe = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    if (auto problem = validate(exe); !problem.empty()) {
        gStatus = std::move(problem);
        return;
    }
    gTarget = reinterpret_cast<void*>(exe + gBuild->rva);
    if (ll::memory::hook(gTarget, reinterpret_cast<void*>(&detour), &gOriginal, ll::memory::HookPriority::Normal) != 0) {
        gStatus = "disabled: hook failed";
        gTarget = nullptr;
        return;
    }
    gInstalled.store(true, std::memory_order_release);
    gStatus = "active (bytes and version verified)";
}

void allowAnimThrottleHook() {
    std::lock_guard lock(gMutex);
    gClosed = false;
    if (!gInstalled.load()) {
        gAttempted = false;
        gStatus = "not requested";
    }
}

bool uninstallAnimThrottleHook() {
    std::lock_guard lock(gMutex);
    gClosed = true;
    if (!gInstalled.load()) return true;
    if (!ll::memory::unhook(gTarget, reinterpret_cast<void*>(&detour))) {
        gStatus = "unhook failed";
        return false;
    }
    gInstalled.store(false);
    gTarget = nullptr;
    gStatus = "not requested";
    return true;
}

bool animThrottleHookInstalled() { return gInstalled.load(std::memory_order_acquire); }

std::string animThrottleHookStatus() {
    std::lock_guard lock(gMutex);
    return gStatus;
}

} // namespace sr
