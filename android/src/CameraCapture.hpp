#pragma once
#include "RenderView.hpp"
#include <dlfcn.h>
#include <sys/uio.h>
#include <unistd.h>

namespace mobile {
// Only for the 1.26.71.1 arm64 layout. Copy both stacks in batches, never retain game pointers.
inline bool readCameraPair(uintptr_t a, uintptr_t b, void *out, size_t bytes) {
    iovec remote[]{{reinterpret_cast<void *>(a), bytes}, {reinterpret_cast<void *>(b), bytes}};
    iovec local{out, 2 * bytes};
    return process_vm_readv(getpid(), &local, 1, remote, 2, 0) == static_cast<ssize_t>(2 * bytes);
}

inline bool cameraLayoutMatches(uintptr_t render) {
    Dl_info info{};
    if (!dladdr(reinterpret_cast<void *>(render), &info) || !info.dli_fbase)
        return false;
    auto base = reinterpret_cast<uintptr_t>(info.dli_fbase);
    uint32_t code[4]{};
    // LevelRendererPlayer + world camera, projection stack, and MatrixStack::top.
    return readCameraPair(base + 0xadb9fb0, base + 0x119a770c, code, 4) && code[0] == 0x911c2280 &&
           code[1] == 0x91024000 && readCameraPair(base + 0x119a4c74, base + 0x119a4c7c, code, 8) &&
           code[0] == 0xa9422009 && code[1] == 0xf940040a && code[2] == 0x8b090108 &&
           readCameraPair(base + 0x119a75dc, base + 0x119a75f8, code, 8) &&
           code[0] == 0x3c8d8260 && code[2] == 0x3c8e8261 && code[3] == 0xfd009a66;
}

inline std::optional<RenderView> captureView(uintptr_t player) {
    struct Stack {
        uintptr_t map, end, capacity, start, size;
    };
    static_assert(sizeof(Stack) == 40 && sizeof(RenderView) == 128);
    Stack stacks[2]{};
    auto world = player + 0x708;
    if (!readCameraPair(world + 8, world + 0x90 + 8, stacks, sizeof(Stack)))
        return {};
    uintptr_t slots[2]{}, blocks[2]{}, addresses[2]{};
    for (int i = 0; i < 2; ++i) {
        auto const &s = stacks[i];
        if (!s.map || s.map % 8 || s.end <= s.map || s.end - s.map > 8192 || !s.size || s.size > 256 ||
            s.start > 65535)
            return {};
        auto top = s.start + s.size - 1;
        slots[i] = s.map + (top / 64) * 8;
        if (slots[i] >= s.end)
            return {};
        addresses[i] = (top % 64) * sizeof(Matrix);
    }
    if (!readCameraPair(slots[0], slots[1], blocks, sizeof(uintptr_t)))
        return {};
    for (int i = 0; i < 2; ++i) {
        if (!blocks[i] || blocks[i] % 4)
            return {};
        addresses[i] += blocks[i];
    }
    RenderView result{};
    if (!readCameraPair(addresses[0], addresses[1], &result, sizeof(Matrix)) || !result.valid())
        return {};
    return result;
}
} // namespace mobile
