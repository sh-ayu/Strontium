#include "mod/SystemTweaks.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace sr {

bool setPowerThrottlingDisabled(bool disabled) {
    PROCESS_POWER_THROTTLING_STATE state{};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    // ControlMask set + StateMask clear = "never throttle". ControlMask clear = let Windows decide.
    state.ControlMask = disabled ? PROCESS_POWER_THROTTLING_EXECUTION_SPEED : 0;
    state.StateMask = 0;
    return SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof state) != FALSE;
}

unsigned long currentThreadId() { return GetCurrentThreadId(); }

} // namespace sr
