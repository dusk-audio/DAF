// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

// Included within the X11 pass of pugl.cpp.

static bool puglX11ReadCardinals(Display* const display, const Window root, const Atom atom,
                                 const long offset, const long count, unsigned long* const values)
{
    Atom actualType = None;
    int format = 0;
    unsigned long length = 0, remaining = 0;
    unsigned char* data = nullptr;
    const bool valid = XGetWindowProperty(display, root, atom, offset, count, False, XA_CARDINAL,
                                           &actualType, &format, &length, &remaining, &data) == Success
                    && actualType == XA_CARDINAL && format == 32 && length == static_cast<unsigned long>(count);
    if (valid)
        std::copy_n(reinterpret_cast<const unsigned long*>(data), count, values);

    XFree(data);
    return valid;
}

static DGL_NAMESPACE::PuglDisplayInfo::Rectangle puglX11WorkArea(const PuglWorldInternals* const impl, const Window root)
{
    unsigned long desktop = 0;
    puglX11ReadCardinals(impl->display, root, impl->atoms.NET_CURRENT_DESKTOP, 0, 1, &desktop);

    // Read only this desktop's entry from the array of four CARDINALs per desktop.
    unsigned long area[4] = {};
    if (desktop > UINT32_MAX / 4 || desktop > static_cast<unsigned long>(LONG_MAX / 4) ||
        !puglX11ReadCardinals(impl->display, root, impl->atoms.NET_WORKAREA,
                               static_cast<long>(desktop * 4), 4, area) ||
        area[0] > INT_MAX || area[1] > INT_MAX ||
        area[2] == 0 || area[2] > INT_MAX || area[3] == 0 || area[3] > INT_MAX)
        return {};

    return {static_cast<int>(area[0]), static_cast<int>(area[1]),
            static_cast<int>(area[2]), static_cast<int>(area[3])};
}

static DGL_NAMESPACE::PuglDisplayInfo::Rectangle
puglX11Intersect(const DGL_NAMESPACE::PuglDisplayInfo::Rectangle& rect,
                const DGL_NAMESPACE::PuglDisplayInfo::Rectangle& clip)
{
    const int x = std::max(rect.x, clip.x);
    const int y = std::max(rect.y, clip.y);
    const int64_t right = std::min(int64_t(rect.x) + rect.width, int64_t(clip.x) + clip.width);
    const int64_t bottom = std::min(int64_t(rect.y) + rect.height, int64_t(clip.y) + clip.height);
    if (right <= x || bottom <= y)
        return {};

    return {x, y, static_cast<int>(right - x), static_cast<int>(bottom - y)};
}

#if defined(HAVE_XRANDR) && defined(X_RRGetScreenResourcesCurrent)
using PuglX11ScreenResources = std::unique_ptr<XRRScreenResources, decltype(&XRRFreeScreenResources)>;
using PuglX11Crtc = std::unique_ptr<XRRCrtcInfo, decltype(&XRRFreeCrtcInfo)>;

/// How often a mode shows a new picture, or zero when it has no usable timings.
static double puglX11ModeRefreshRate(const XRRModeInfo& mode)
{
    const double lines = mode.vTotal * (mode.modeFlags & RR_DoubleScan ? 2.0 : 1.0)
                                     / (mode.modeFlags & RR_Interlace ? 2.0 : 1.0);
    const double pixels = mode.hTotal * lines;
    const double rate = pixels > 0.0 ? mode.dotClock / pixels : 0.0;
    return rate >= 1.0 && rate <= 1000.0 ? rate : 0.0;
}

/// A CRTC that is scanning out part of the screen, or null.
static PuglX11Crtc puglX11ActiveCrtc(Display* const display, XRRScreenResources* const resources, const RRCrtc id)
{
    PuglX11Crtc crtc(XRRGetCrtcInfo(display, resources, id), XRRFreeCrtcInfo);
    if (crtc && (crtc->mode == None || crtc->width == 0 || crtc->height == 0 ||
                 crtc->width > INT_MAX || crtc->height > INT_MAX))
        crtc.reset();
    return crtc;
}
#endif

/// The refresh rate of the display with most of the window, or zero when the server reports none.
static double puglX11RefreshRate(const PuglWorldInternals* const impl, const Window window,
                                 const XWindowAttributes& attrs)
{
   #if defined(HAVE_XRANDR) && defined(X_RRGetScreenResourcesCurrent)
    int x = 0, y = 0;
    Window child = None;
    if (!puglX11HasRandRVersion(impl, 3) ||
        !XTranslateCoordinates(impl->display, window, attrs.root, 0, 0, &x, &y, &child))
        return 0.0;

    const PuglX11ScreenResources resources(XRRGetScreenResourcesCurrent(impl->display, attrs.root),
                                           XRRFreeScreenResources);
    if (!resources)
        return 0.0;

    RRMode shown = None;
    int64_t largest = 0;
    for (int i = 0; i < resources->ncrtc; ++i)
    {
        const PuglX11Crtc crtc = puglX11ActiveCrtc(impl->display, resources.get(), resources->crtcs[i]);
        if (!crtc)
            continue;

        const DGL_NAMESPACE::PuglDisplayInfo::Rectangle overlap = puglX11Intersect(
            {x, y, attrs.width, attrs.height},
            {crtc->x, crtc->y, static_cast<int>(crtc->width), static_cast<int>(crtc->height)});
        const int64_t area = int64_t(overlap.width) * overlap.height;
        if (area > largest)
        {
            largest = area;
            shown = crtc->mode;
        }
    }

    for (int i = 0; i < resources->nmode; ++i)
    {
        if (resources->modes[i].id == shown)
            return puglX11ModeRefreshRate(resources->modes[i]);
    }
   #else
    (void)impl;
    (void)window;
    (void)attrs;
   #endif
    return 0.0;
}

#ifdef HAVE_XRANDR
static std::vector<DGL_NAMESPACE::PuglDisplayInfo> puglX11RandRDisplays(const PuglWorldInternals* const impl,
                                                                      const Window root)
{
    std::vector<DGL_NAMESPACE::PuglDisplayInfo> displays;
    Display* const display = impl->display;

   #ifdef X_RRGetMonitors
    if (puglX11HasRandRVersion(impl, 5))
    {
        int count = 0;
        const std::unique_ptr<XRRMonitorInfo, decltype(&XRRFreeMonitors)> monitors(
            XRRGetMonitors(display, root, True, &count), XRRFreeMonitors);
        if (monitors)
        {
            for (int i = 0; i < count; ++i)
            {
                const XRRMonitorInfo& monitor = monitors.get()[i];
                if (monitor.width > 0 && monitor.height > 0)
                {
                    DGL_NAMESPACE::PuglDisplayInfo info;
                    info.id = monitor.name;
                    info.bounds = {monitor.x, monitor.y, monitor.width, monitor.height};
                    info.isPrimary = monitor.primary != False;
                    displays.push_back(info);
                }
            }
        }
    }
   #endif

   #if defined(X_RRGetScreenResourcesCurrent) && defined(X_RRGetOutputPrimary)
    if (displays.empty() && puglX11HasRandRVersion(impl, 3))
    {
        // RandR before 1.5 has no monitor objects. Use the active scanout rectangles without re-probing outputs.
        const PuglX11ScreenResources resources(XRRGetScreenResourcesCurrent(display, root), XRRFreeScreenResources);
        if (resources)
        {
            const RROutput primary = XRRGetOutputPrimary(display, root);
            for (int i = 0; i < resources->ncrtc; ++i)
            {
                const PuglX11Crtc crtc = puglX11ActiveCrtc(display, resources.get(), resources->crtcs[i]);
                if (!crtc)
                    continue;

                DGL_NAMESPACE::PuglDisplayInfo info;
                info.id = resources->crtcs[i];
                info.bounds = {crtc->x, crtc->y, static_cast<int>(crtc->width), static_cast<int>(crtc->height)};
                for (int output = 0; output < crtc->noutput; ++output)
                    info.isPrimary = info.isPrimary || crtc->outputs[output] == primary;

                displays.push_back(info);
            }
        }
    }
   #endif

    return displays;
}
#endif

static std::vector<DGL_NAMESPACE::PuglDisplayInfo> puglPlatformDisplays(const PuglWorld* const world)
{
    const PuglWorldInternals* const impl = world->impl;
    Display* const display = impl->display;
    const Window root = DefaultRootWindow(display);
    const struct DisplayQuery {
        PuglX11ErrorTrap trap;
        explicit DisplayQuery(Display* const connection) { puglX11BeginErrorTrap(&trap, connection); }
        ~DisplayQuery() { puglX11EndErrorTrap(&trap); }
    } query(display);

   #ifdef HAVE_XRANDR
    std::vector<DGL_NAMESPACE::PuglDisplayInfo> displays = puglX11RandRDisplays(impl, root);
   #else
    std::vector<DGL_NAMESPACE::PuglDisplayInfo> displays;
   #endif
    if (displays.empty())
    {
        // Each X screen has its own coordinate space. Top-level windows use the default root.
        XWindowAttributes attrs = {};
        if (XGetWindowAttributes(display, root, &attrs) && attrs.width > 0 && attrs.height > 0)
        {
            DGL_NAMESPACE::PuglDisplayInfo info;
            info.id = root;
            info.bounds = {0, 0, attrs.width, attrs.height};
            displays.push_back(info);
        }
    }

    const DGL_NAMESPACE::PuglDisplayInfo::Rectangle workArea = puglX11WorkArea(impl, root);
    bool hasPrimary = false;
    for (DGL_NAMESPACE::PuglDisplayInfo& info : displays)
    {
        info.scaleFactor = impl->scaleFactor;
        info.workArea = puglX11Intersect(info.bounds, workArea);
        hasPrimary = hasPrimary || info.isPrimary;
    }
    if (!hasPrimary && !displays.empty())
        displays.front().isPrimary = true;

    return displays;
}
