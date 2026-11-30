#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace sr {

// Game thread only, outside UI rendering.
bool uiProfileRunning();
// Wraps every UI render event listener with a timer. Returns how many were wrapped.
std::size_t startUiProfile();
// Restores the original listeners and returns the report (slowest first).
std::vector<std::string> stopUiProfile();

} // namespace sr
