#pragma once

namespace sr {

// Opts the process out of (or back into the default of) Windows execution-speed throttling (EcoQoS).
bool setPowerThrottlingDisabled(bool disabled);

// Win32 id of the calling thread.
unsigned long currentThreadId();
bool gameInForeground();
double foregroundRefreshRate();

} // namespace sr
