// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

// Included by the Cocoa pugl unity build.
static DGL_NAMESPACE::PuglDisplayInfo::Rectangle puglMacDisplayRectangle(NSScreen* const primary, const NSRect frame)
{
    const NSRect desktop = rectFromScreen(primary, frame);
    const double scale = desktopPositionScale(primary);
    const int left = static_cast<int>(std::lround(NSMinX(desktop) * scale));
    const int top = static_cast<int>(std::lround(NSMinY(desktop) * scale));
    const int right = static_cast<int>(std::lround(NSMaxX(desktop) * scale));
    const int bottom = static_cast<int>(std::lround(NSMaxY(desktop) * scale));
    return {left, top, right - left, bottom - top};
}

static std::vector<DGL_NAMESPACE::PuglDisplayInfo> puglPlatformDisplays(const PuglWorld*)
{
    std::vector<DGL_NAMESPACE::PuglDisplayInfo> displays;
    @autoreleasepool
    {
        NSArray<NSScreen*>* const screens = [NSScreen screens];
        NSScreen* const primary = [screens firstObject];
        displays.reserve([screens count]);
        for (NSScreen* screen in screens)
        {
            DGL_NAMESPACE::PuglDisplayInfo info;
            info.id = [[[screen deviceDescription] objectForKey:@"NSScreenNumber"] unsignedIntValue];
            info.bounds = puglMacDisplayRectangle(primary, [screen frame]);
            info.workArea = puglMacDisplayRectangle(primary, [screen visibleFrame]);
            info.scaleFactor = desktopPositionScale(screen);
            info.isPrimary = screen == primary;
            displays.push_back(info);
        }
    }
    return displays;
}
