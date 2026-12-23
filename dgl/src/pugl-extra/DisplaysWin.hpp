// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

// Included by the Win32 pugl unity build.
struct PuglWinDisplayList {
    std::vector<DGL_NAMESPACE::PuglDisplayInfo> displays;
    PFN_GetDpiForMonitor getDpi;
    PFN_GetScaleFactorForMonitor getScale;
};

static double puglWinGetMonitorScale(const HMONITOR monitor, const PFN_GetScaleFactorForMonitor getScale)
{
    DWORD scale = 100;
    return getScale && SUCCEEDED(getScale(monitor, &scale)) && scale ? scale / 100.0 : 1.0;
}

static DWORD puglWinProcessDpiAwareness(const HMODULE shcore)
{
    const auto getAwareness = shcore
        ? reinterpret_cast<PFN_GetProcessDpiAwareness>(GetProcAddress(shcore, "GetProcessDpiAwareness"))
        : nullptr;
    DWORD awareness = 0;
    return getAwareness && SUCCEEDED(getAwareness(nullptr, &awareness)) ? awareness : 0;
}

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
    // The DPI is exact, but only a per-monitor aware process gets that of the monitor. The other call
    // rounds, for example from 175% to 140%.
    const UINT dpi = puglWinGetMonitorDpi(monitor, list.getDpi);
    display.scaleFactor = dpi != 0 ? dpi / 96.0 : puglWinGetMonitorScale(monitor, list.getScale);
    list.displays.push_back(display);
    return TRUE;
}

static std::vector<DGL_NAMESPACE::PuglDisplayInfo> puglPlatformDisplays(const PuglWorld*)
{
    const HMODULE shcore = LoadLibraryEx(TEXT("Shcore.dll"), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    constexpr DWORD perMonitorAware = 2; // PROCESS_PER_MONITOR_DPI_AWARE
    const auto getDpi = puglWinProcessDpiAwareness(shcore) == perMonitorAware ? puglWinMonitorDpiFunction(shcore)
                                                                              : nullptr;
    const auto getScale = shcore
        ? reinterpret_cast<PFN_GetScaleFactorForMonitor>(GetProcAddress(shcore, "GetScaleFactorForMonitor"))
        : nullptr;
    PuglWinDisplayList list = {{}, getDpi, getScale};
    EnumDisplayMonitors(nullptr, nullptr, puglWinCollectDisplay, reinterpret_cast<LPARAM>(&list));
    if (shcore != nullptr)
        FreeLibrary(shcore);
    return std::move(list.displays);
}
