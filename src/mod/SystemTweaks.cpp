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

bool gameInForeground() {
    HWND window = GetForegroundWindow();
    DWORD process = 0;
    GetWindowThreadProcessId(window, &process);
    return process == GetCurrentProcessId() && !IsIconic(window);
}

double foregroundRefreshRate() {
    MONITORINFOEXW monitor{};
    monitor.cbSize = sizeof(monitor);
    auto handle = MonitorFromWindow(GetForegroundWindow(), MONITOR_DEFAULTTONULL);
    if (!handle || !GetMonitorInfoW(handle, &monitor)) return 0;
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (!EnumDisplaySettingsW(monitor.szDevice, ENUM_CURRENT_SETTINGS, &mode)) return 0;
    return mode.dmDisplayFrequency > 1 ? mode.dmDisplayFrequency : 0;
}

} // namespace sr
