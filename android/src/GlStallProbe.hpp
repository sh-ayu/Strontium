#pragma once
#include "ViewportLog.hpp"
#include <atomic>
#include <string>
#include <vector>
namespace mobile {
// Swaps the pointers for one diagnostic run. Returns a line for the report header.
std::string beginGlStall(uintptr_t base);
// Restores the pointers. Safe to call when nothing is active.
void endGlStall();
// Consumes the finished run.
std::string glStallReport(std::vector<std::string> &rows);
// Records the sizes passed to glViewport during an A/B run. Returns false when the slot is not as expected.
bool beginViewports(uintptr_t base);
// Restores the pointer. Safe to call when nothing is active.
void endViewports();
ViewportLog viewportLog();
// Replaces one import slot of the game for good. Refuses while a recording above is using the slots.
bool replaceImport(uintptr_t base, uintptr_t rva, void *wrapper, std::atomic<void *> &next);
} // namespace mobile
