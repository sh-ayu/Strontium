// Strontium - detects Arke (LiteLDev's shader-pack renderer) with a shader pack enabled.
//
// Arke hooks the same unexported batch add function as the preparation skip (found in arke.dll as
// RVA 0x6eba680). With a shader pack on, Arke draws its own shadows, which may need entities that
// are hidden from the camera, so the preparation skip stands down while Arke is enabled.
// Arke's own config.json is polled from the config watcher thread (not the game thread).

#include "mod/Runtime.hpp"

#include <nlohmann/json.hpp>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace sr {
namespace {
std::atomic<bool> gArkeActive{false};
} // namespace

void pollArkeState() {
    HMODULE module = GetModuleHandleW(L"arke.dll");
    if (!module) {
        gArkeActive.store(false, std::memory_order_relaxed);
        return;
    }
    wchar_t buffer[MAX_PATH * 2];
    DWORD const length = GetModuleFileNameW(module, buffer, static_cast<DWORD>(std::size(buffer)));
    bool active = true; // when in doubt, assume shaders are on (the skip stays off)
    if (length > 0 && length < std::size(buffer)) {
        auto const config = std::filesystem::path(buffer).parent_path() / "config.json";
        std::ifstream in(config, std::ios::binary);
        if (in) {
            std::stringstream text;
            text << in.rdbuf();
            try {
                auto const json = nlohmann::json::parse(text.str());
                if (auto it = json.find("enabled"); it != json.end() && it->is_boolean()) active = it->get<bool>();
            } catch (...) {
            }
        }
    }
    gArkeActive.store(active, std::memory_order_relaxed);
}

bool arkeShadersActive() { return gArkeActive.load(std::memory_order_relaxed); }

} // namespace sr
