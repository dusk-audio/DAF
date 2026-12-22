/*
 * Dusk Audio Framework (DAF)
 *
 * Permission to use, copy, modify, and/or distribute this software for any purpose with
 * or without fee is hereby granted, provided that the above copyright notice and this
 * permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES WITH REGARD
 * TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS. IN
 * NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL
 * DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER
 * IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN
 * CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

// What paces a view's frames on X11: the driver's frame counters where it has them, a timer at the
// display's refresh rate where it has none, and nothing at all while the view cannot be seen.
// Needs an X server; CI runs the unit tests under xvfb-run. The display is only switched to another
// mode on Xvfb, never on a server somebody is looking at.

#define DAF_TEST_NO_DGL
#include "tests.hpp"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include <X11/Xlib.h>
#include <X11/Xutil.h>

// --------------------------------------------------------------------------------------------------------------------
// A GL driver's frame counters, as the test wants them

enum FrameCounters {
    kNoCounters,       // the driver has none
    kSyncControl,      // GLX_OML_sync_control, and GLX_SGI_video_sync beside it
    kVideoSync,        // GLX_SGI_video_sync alone, about to wrap around
    kStoppedCounters,  // counters that have stopped, as those of a display that is switched off
    kBrokenCounters    // counters the driver lists but cannot read
};

static FrameCounters frameCounters = kNoCounters;

#ifdef DGL_OPENGL
# include <GL/glx.h>

static constexpr double kCounterRate = 50.0;

static int64_t readFrameCounter()
{
    using namespace std::chrono;
    static const steady_clock::time_point start = steady_clock::now();
    return frameCounters == kStoppedCounters
         ? 7 : static_cast<int64_t>(duration<double>(steady_clock::now() - start).count() * kCounterRate);
}

static Bool testGetSyncValues(Display*, GLXDrawable, int64_t* const ust, int64_t* const msc, int64_t* const sbc)
{
    *ust = *sbc = 0;
    *msc = readFrameCounter();
    return frameCounters != kBrokenCounters;
}

static Bool testGetMscRate(Display*, GLXDrawable, int32_t* const numerator, int32_t* const denominator)
{
    *numerator = static_cast<int32_t>(kCounterRate);
    *denominator = 1;
    return True;
}

static int testGetVideoSync(unsigned* const count)
{
    static const int64_t first = readFrameCounter();
    *count = 0xfffffff8u + static_cast<unsigned>(readFrameCounter() - first);
    return frameCounters == kBrokenCounters ? 1 : 0;
}

static __GLXextFuncPtr testGetProcAddress(const GLubyte* const name)
{
    const char* const function = reinterpret_cast<const char*>(name);
    if (std::strcmp(function, "glXGetSyncValuesOML") == 0)
        return reinterpret_cast<__GLXextFuncPtr>(testGetSyncValues);
    if (std::strcmp(function, "glXGetMscRateOML") == 0)
        return reinterpret_cast<__GLXextFuncPtr>(testGetMscRate);
    if (std::strcmp(function, "glXGetVideoSyncSGI") == 0)
        return reinterpret_cast<__GLXextFuncPtr>(testGetVideoSync);
    return glXGetProcAddress(name);
}

static const char* testQueryExtensionsString(Display*, int)
{
    switch (frameCounters)
    {
    case kNoCounters:
        return "";
    case kVideoSync:
        return "GLX_SGI_video_sync";
    default:
        return "GLX_OML_sync_control GLX_SGI_video_sync";
    }
}

# define glXGetProcAddress testGetProcAddress
# define glXQueryExtensionsString testQueryExtensionsString
#endif

#include "dgl/src/pugl.cpp"

#ifdef DGL_RUNTIME_BACKEND
// A DGL_BACKEND=both build compiles the X11 backend into a namespace of its own, see pugl-dispatch.hpp.
namespace backend = DGL_NAMESPACE::pugl_x11;
#else
namespace backend = DGL_NAMESPACE;
#endif

USE_NAMESPACE_DGL;

// --------------------------------------------------------------------------------------------------------------------

static bool isNear(const double value, const double expected, const double tolerance)
{
    return std::abs(value - expected) <= tolerance;
}

// The timer keeps to the schedule it started with, and skips the ticks it misses.
static int checkTimerSchedule()
{
    backend::PuglInternals view = {};
    view.frameRate = 50.0;

    double time = 0.0;
    DAF_ASSERT_EQUAL(backend::puglX11TakeTimerFrame(&view, 10.0, time), false, "a schedule starts without a frame");
    DAF_ASSERT_EQUAL(isNear(view.frameProbeTime, 10.02, 1e-9), true, "its first tick is a period away");
    DAF_ASSERT_EQUAL(backend::puglX11TakeTimerFrame(&view, 10.023, time), true, "the first tick gives a frame");
    DAF_ASSERT_EQUAL(isNear(time, 10.02, 1e-9), true, "a frame taken late has the time of its tick");
    DAF_ASSERT_EQUAL(isNear(view.frameProbeTime, 10.04, 1e-9), true, "taking it late does not move the next tick");
    DAF_ASSERT_EQUAL(backend::puglX11TakeTimerFrame(&view, 10.115, time), true, "a tick after missed ones gives a frame");
    DAF_ASSERT_EQUAL(isNear(time, 10.10, 1e-9), true, "the frame is the latest tick that has passed");
    DAF_ASSERT_EQUAL(isNear(view.frameProbeTime, 10.12, 1e-9), true, "the missed ticks are not made up for");
    return 0;
}

#ifdef HAVE_XRANDR
static double modeRate(const unsigned long dotClock, const unsigned hTotal, const unsigned vTotal,
                       const XRRModeFlags flags)
{
    XRRModeInfo mode = {};
    mode.dotClock = dotClock;
    mode.hTotal = hTotal;
    mode.vTotal = vTotal;
    mode.modeFlags = flags;
    return backend::puglX11ModeRefreshRate(mode);
}

static int checkModeRates()
{
    DAF_ASSERT_EQUAL(isNear(modeRate(148500000, 2200, 1125, 0), 60.0, 1e-6), true, "1080p60");
    DAF_ASSERT_EQUAL(isNear(modeRate(74250000, 2200, 1125, RR_Interlace), 60.0, 1e-6), true, "1080i60 shows 60 fields");
    DAF_ASSERT_EQUAL(isNear(modeRate(12587500, 400, 262, RR_DoubleScan), 60.05, 0.01), true, "320x240 draws lines twice");
    DAF_ASSERT_EQUAL(d_isZero(modeRate(0, 0, 0, 0)), true, "a mode without timings has no rate");
    DAF_ASSERT_EQUAL(d_isZero(modeRate(148500000, 1, 1, 0)), true, "a rate no display has is not believed");
    return 0;
}
#endif

// --------------------------------------------------------------------------------------------------------------------

static PuglStatus onEvent(PuglView*, const PuglEvent*)
{
    return PUGL_SUCCESS;
}

// A view inside a window of another connection, as in a plug-in host.
struct EmbeddedView
{
    Display* const host;
    ::Window hostWindow;
    PuglWorld* world;
    PuglView* view;

    unsigned frames;
    double first, last, refreshRate;

    explicit EmbeddedView(Display* const hostDisplay)
        : host(hostDisplay),
          hostWindow(XCreateSimpleWindow(host, DefaultRootWindow(host), 20, 20, 300, 200, 0, 0, 0)),
          world(puglNewWorld(PUGL_MODULE, 0)),
          view(world != nullptr ? puglNewView(world) : nullptr),
          frames(0),
          first(0.0),
          last(0.0),
          refreshRate(0.0)
    {
        if (view == nullptr)
            return;
        XMapWindow(host, hostWindow);
        XSync(host, False);
        puglSetMatchingBackendForCurrentBuild(view);
        puglSetEventFunc(view, onEvent);
        puglSetSizeHint(view, PUGL_DEFAULT_SIZE, 100, 80);
        puglSetParent(view, static_cast<PuglNativeView>(hostWindow));
        if (puglRealize(view) != PUGL_SUCCESS || puglShow(view, PUGL_SHOW_PASSIVE) != PUGL_SUCCESS)
        {
            puglFreeView(view);
            view = nullptr;
        }
    }

    ~EmbeddedView()
    {
        if (view != nullptr)
            puglFreeView(view);
        if (world != nullptr)
            puglFreeWorld(world);
        XDestroyWindow(host, hostWindow);
        XSync(host, False);
    }

    void restart(const FrameCounters counters)
    {
        frameCounters = counters;
        puglSetFrameCallbackEnabled(view, false);
        puglSetFrameCallbackEnabled(view, true);
        frames = 0;
    }

    // Take frames as an event loop does, asleep until the next one is due, until there are `count` or time is up.
    bool take(const unsigned count, const double timeout)
    {
        const double deadline = puglGetTime(world) + timeout;
        frames = 0;
        while (frames < count)
        {
            const double remaining = deadline - puglGetTime(world);
            if (remaining <= 0.0)
                return false;
            puglWaitForWorlds(&world, 1, nullptr, remaining);
            puglUpdate(world, 0.0);

            double time = 0.0;
            if (! puglTakeFrame(view, time, refreshRate))
                continue;
            if (frames++ == 0)
                first = time;
            last = time;
        }
        return true;
    }

    // The frames per second over about half a second, or zero when they stop coming.
    double measure()
    {
        return take(26, 3.0) ? (frames - 1) / (last - first) : 0.0;
    }

    // Whether the frames stop within the time the backend takes to notice, and stay away.
    bool stops()
    {
        const double deadline = puglGetTime(world) + 2.0;
        do {
            // Frames that only come more slowly do not stop.
            if (! take(1, 0.3))
                return ! take(1, 0.7);
        } while (puglGetTime(world) < deadline);
        return false;
    }
};

static bool isXvfb(Display* const display)
{
   #ifdef HAVE_XRANDR
    int event = 0, error = 0;
    if (! XRRQueryExtension(display, &event, &error))
        return false;

    XRRScreenResources* const resources = XRRGetScreenResourcesCurrent(display, DefaultRootWindow(display));
    if (resources == nullptr)
        return false;

    bool result = false;
    if (resources->noutput == 1 && resources->ncrtc == 1)
    {
        if (XRROutputInfo* const output = XRRGetOutputInfo(display, resources, resources->outputs[0]))
        {
            result = std::strcmp(output->name, "screen") == 0 && resources->nmode == 1 && resources->modes[0].dotClock == 0;
            XRRFreeOutputInfo(output);
        }
    }
    XRRFreeScreenResources(resources);
    return result;
   #else
    (void)display;
    return false;
   #endif
}

#ifdef HAVE_XRANDR
// Xvfb has one display of no particular rate. Give it a mode of 50 Hz, and take it away again.
struct Xvfb50Hz
{
    Display* const display;
    XRRScreenResources* const resources;
    XRRCrtcInfo* const crtc;
    RRMode mode;
    bool shown;

    explicit Xvfb50Hz(Display* const d)
        : display(d),
          resources(XRRGetScreenResourcesCurrent(d, DefaultRootWindow(d))),
          crtc(XRRGetCrtcInfo(d, resources, resources->crtcs[0])),
          mode(None),
          shown(false)
    {
        char name[] = "daf-50hz";
        XRRModeInfo info = {};
        info.width = 800;
        info.hSyncStart = 840;
        info.hSyncEnd = 880;
        info.hTotal = 1000;
        info.height = 600;
        info.vSyncStart = 601;
        info.vSyncEnd = 604;
        info.vTotal = 700;
        info.dotClock = 35000000;
        info.name = name;
        info.nameLength = sizeof(name) - 1;
        mode = XRRCreateMode(display, DefaultRootWindow(display), &info);
        XRRAddOutputMode(display, resources->outputs[0], mode);
        shown = show(mode);
    }

    ~Xvfb50Hz()
    {
        show(crtc->mode);
        XRRDeleteOutputMode(display, resources->outputs[0], mode);
        XRRDestroyMode(display, mode);
        XSync(display, False);
        XRRFreeCrtcInfo(crtc);
        XRRFreeScreenResources(resources);
    }

    bool show(const RRMode id)
    {
        const Status status = XRRSetCrtcConfig(display, resources, resources->crtcs[0], CurrentTime, crtc->x, crtc->y,
                                               id, crtc->rotation, crtc->outputs, crtc->noutput);
        XSync(display, False);
        return status == RRSetConfigSuccess;
    }
};
#endif

// --------------------------------------------------------------------------------------------------------------------

// Without a compositing manager the server knows what covers a window; with one, no window is ever covered.
static bool serverReportsCoveredWindows(Display* const display)
{
    char name[32];
    std::snprintf(name, sizeof(name), "_NET_WM_CM_S%d", DefaultScreen(display));
    XWindowAttributes root = {};
    XGetWindowAttributes(display, DefaultRootWindow(display), &root);
    return XGetSelectionOwner(display, XInternAtom(display, name, False)) == None
        && !(root.all_event_masks & SubstructureRedirectMask);
}

static int checkTimer(EmbeddedView& embedded)
{
    embedded.restart(kNoCounters);
    const double measured = embedded.measure();
    const double reported = embedded.refreshRate;
    d_stdout("X11Frames: timer measured %.1f Hz with %.1f Hz reported", measured, reported);
    const double expected = reported > 0.0 ? reported : 60.0;
    DAF_ASSERT_EQUAL(isNear(measured, expected, expected * 0.3), true, "a timer paces frames at the display's rate");
    return 0;
}

static int checkHiddenHost(EmbeddedView& embedded)
{
    XUnmapWindow(embedded.host, embedded.hostWindow);
    XSync(embedded.host, False);
    DAF_ASSERT_EQUAL(embedded.stops(), true, "frames stop when the host hides the window around the view");
    XMapWindow(embedded.host, embedded.hostWindow);
    XSync(embedded.host, False);
    DAF_ASSERT_EQUAL(embedded.take(3, 2.0), true, "frames resume when the host shows its window again");
    return 0;
}

static int checkCovered(EmbeddedView& embedded)
{
    XSetWindowAttributes attributes = {};
    attributes.override_redirect = True;
    const ::Window cover = XCreateWindow(embedded.host, DefaultRootWindow(embedded.host), 0, 0, 500, 400, 0,
                                         CopyFromParent, InputOutput, CopyFromParent, CWOverrideRedirect, &attributes);
    XMapRaised(embedded.host, cover);
    XSync(embedded.host, False);
    DAF_ASSERT_EQUAL(embedded.stops(), true, "frames stop while another window covers the view");

    XMoveWindow(embedded.host, cover, 60, 0);
    XSync(embedded.host, False);
    DAF_ASSERT_EQUAL(embedded.take(3, 2.0), true, "frames resume once part of the view shows");
    XDestroyWindow(embedded.host, cover);
    XSync(embedded.host, False);
    return 0;
}

#ifdef HAVE_XRANDR
static int checkDisplayRate(EmbeddedView& embedded)
{
    {
        const Xvfb50Hz display(embedded.host);
        DAF_ASSERT_EQUAL(display.shown, true, "Xvfb shows a 50 Hz mode");
        for (int i = 0; i < 20 && ! isNear(embedded.refreshRate, 50.0, 0.01); ++i)
            embedded.take(6, 1.0);
        DAF_ASSERT_EQUAL(isNear(embedded.refreshRate, 50.0, 0.01), true, "the reported rate follows the display's mode");
        const double measured = embedded.measure();
        d_stdout("X11Frames: timer measured %.1f Hz on a 50 Hz display", measured);
        DAF_ASSERT_EQUAL(isNear(measured, 50.0, 6.0), true, "and the frames follow it");

        const auto* const view = static_cast<backend::PuglView*>(embedded.view);
        XWindowAttributes attributes = {};
        XMoveWindow(embedded.host, embedded.hostWindow, -1000, 20);
        XSync(embedded.host, False);
        XGetWindowAttributes(view->world->impl->display, view->impl->win, &attributes);
        DAF_ASSERT_EQUAL(d_isZero(backend::puglX11RefreshRate(view->world->impl, view->impl->win, attributes)), true,
                         "a window that no display shows has no rate");
        XMoveWindow(embedded.host, embedded.hostWindow, 20, 20);
        XSync(embedded.host, False);
    }
    for (int i = 0; i < 20 && ! d_isZero(embedded.refreshRate); ++i)
        embedded.take(6, 1.0);
    DAF_ASSERT_EQUAL(d_isZero(embedded.refreshRate), true, "a mode without timings leaves the rate unknown");
    return 0;
}
#endif

#ifdef DGL_OPENGL
static int checkCounters(EmbeddedView& embedded)
{
    embedded.restart(kSyncControl);
    double measured = embedded.measure();
    d_stdout("X11Frames: GLX_OML_sync_control measured %.1f Hz with %.1f Hz reported", measured, embedded.refreshRate);
    DAF_ASSERT_EQUAL(isNear(measured, kCounterRate, 6.0), true, "GLX_OML_sync_control paces frames");
    DAF_ASSERT_EQUAL(embedded.refreshRate > 0.0, true, "its rate stands in for a display without one");

    embedded.restart(kVideoSync);
    measured = embedded.measure();
    d_stdout("X11Frames: GLX_SGI_video_sync measured %.1f Hz", measured);
    DAF_ASSERT_EQUAL(isNear(measured, kCounterRate, 6.0), true, "GLX_SGI_video_sync paces frames as it wraps around");

    embedded.restart(kStoppedCounters);
    DAF_ASSERT_EQUAL(embedded.take(1, 0.5), false, "a counter that has stopped gives no frames");

    embedded.restart(kBrokenCounters);
    DAF_ASSERT_EQUAL(embedded.take(10, 3.0), true, "a timer takes over from counters that cannot be read");
    return 0;
}
#endif

int main()
{
    if (checkTimerSchedule())
        return 1;
   #ifdef HAVE_XRANDR
    if (checkModeRates())
        return 1;
   #endif

    Display* const host = XOpenDisplay(nullptr);
    DAF_ASSERT_NOT_EQUAL(host, nullptr, "an X server is reachable");

    const bool changeMode = isXvfb(host);
    int failed = 0;
    {
        EmbeddedView embedded(host);
        DAF_ASSERT_NOT_EQUAL(embedded.view, nullptr, "an embedded view opens");
        failed = checkTimer(embedded) || checkHiddenHost(embedded);
        if (! failed && serverReportsCoveredWindows(host))
            failed = checkCovered(embedded);
       #ifdef HAVE_XRANDR
        if (! failed && changeMode)
            failed = checkDisplayRate(embedded);
       #endif
       #ifdef DGL_OPENGL
        if (! failed)
            failed = checkCounters(embedded);
       #endif
    }
    (void)changeMode;

    XCloseDisplay(host);
    return failed;
}
