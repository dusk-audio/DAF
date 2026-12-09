// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

// Included by the Win32 pugl unity build.
typedef HRESULT (WINAPI* PuglWinMonitorDpiFunction)(HMONITOR, int, UINT*, UINT*);

struct PuglWinDisplayList {
    std::vector<DGL_NAMESPACE::PuglDisplayInfo> displays;
    PuglWinMonitorDpiFunction getDpi;
    PFN_GetScaleFactorForMonitor getScale;
};

static BOOL CALLBACK puglWinCollectDisplay(const HMONITOR monitor,
                                           HDC,
                                           LPRECT,
                                           const LPARAM data)
{
    MONITORINFO info = {};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfo(monitor, &info))
        return TRUE;

    const RECT& bounds = info.rcMonitor;
    const RECT& work = info.rcWork;
    if (bounds.right <= bounds.left || bounds.bottom <= bounds.top)
        return TRUE;

    PuglWinDisplayList& list = *reinterpret_cast<PuglWinDisplayList*>(data);
    DGL_NAMESPACE::PuglDisplayInfo display;
    display.id = reinterpret_cast<uintptr_t>(monitor);
    display.bounds = {bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top};
    if (work.right > work.left && work.bottom > work.top)
        display.workArea = {work.left, work.top, work.right - work.left, work.bottom - work.top};
    display.isPrimary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
    // Effective DPI retains custom scale values when the process is per-monitor aware.
    UINT dpiX = 0;
    UINT dpiY = 0;
    constexpr int effectiveDpi = 0; // MDT_EFFECTIVE_DPI
    display.scaleFactor = list.getDpi && SUCCEEDED(list.getDpi(monitor, effectiveDpi, &dpiX, &dpiY)) && dpiX
                        ? dpiX / 96.0
                        : puglWinGetMonitorScale(monitor, list.getScale);
    list.displays.push_back(display);
    return TRUE;
}

static std::vector<DGL_NAMESPACE::PuglDisplayInfo> puglPlatformDisplays(const PuglWorld*)
{
    const HMODULE shcore = LoadLibraryEx(TEXT("Shcore.dll"), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    constexpr DWORD perMonitorAware = 2; // PROCESS_PER_MONITOR_DPI_AWARE
    const auto getDpi = puglWinProcessDpiAwareness(shcore) == perMonitorAware
                      ? reinterpret_cast<PuglWinMonitorDpiFunction>(GetProcAddress(shcore, "GetDpiForMonitor"))
                      : nullptr;
    PuglWinDisplayList list = {{}, getDpi, puglWinMonitorScaleFunction(shcore)};
    EnumDisplayMonitors(nullptr, nullptr, puglWinCollectDisplay, reinterpret_cast<LPARAM>(&list));
    if (shcore != nullptr)
        FreeLibrary(shcore);
    return std::move(list.displays);
}
