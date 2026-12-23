/*
 * DISTRHO Plugin Framework (DPF)
 * Copyright (C) 2012-2024 Filipe Coelho <falktx@falktx.com>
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

#undef NDEBUG

#include "tests.hpp"
#include <functional>
#include <memory>

#define DAF_TEST_POINT_CPP
#define DAF_TEST_WINDOW_CPP
#include "dgl/src/pugl.cpp"
#include "dgl/src/Application.cpp"
#include "dgl/src/ApplicationPrivateData.cpp"
#include "dgl/src/Geometry.cpp"
#include "dgl/src/SubWidget.cpp"
#include "dgl/src/SubWidgetPrivateData.cpp"
#include "dgl/src/TopLevelWidget.cpp"
#include "dgl/src/TopLevelWidgetPrivateData.cpp"
#include "dgl/src/Widget.cpp"
#include "dgl/src/WidgetPrivateData.cpp"
#include "dgl/src/Window.cpp"

START_NAMESPACE_DGL
static bool forceRealizeFailure = false;
static PuglStatus testRealize(PuglView* const view)
{
    if (forceRealizeFailure)
    {
        forceRealizeFailure = false;
        return PUGL_CREATE_CONTEXT_FAILED;
    }
    return puglRealize(view);
}
END_NAMESPACE_DGL

#ifdef DGL_USE_WEB_VIEW
// macOS dispatches a configure from the hide of an embedded view, which resizes the window's web view;
// the hide here does the same on every platform, and the web view is a handle that is only counted.
START_NAMESPACE_DGL
static std::function<void(PuglView*)> configureOnHide;
static WebViewHandle destroyedWebView = nullptr;
static WebViewHandle timedWebView = nullptr;
static Application* timedWebViewApp = nullptr;
static unsigned webViewIdleCount = 0;
static bool resizedAfterDestroy = false;
static PuglStatus testHide(PuglView* const view)
{
    if (configureOnHide)
        configureOnHide(view);
    return puglHide(view);
}
static void testWebViewDestroy(const WebViewHandle handle)
{
    destroyedWebView = handle;
}
static void testWebViewIdle(const WebViewHandle handle)
{
    if (handle == timedWebView)
    {
        if (++webViewIdleCount == 1)
            timedWebViewApp->idle();
    }
    else
        webViewIdle(handle);
}
static void testWebViewResize(const WebViewHandle handle, uint, uint, double)
{
    if (handle != nullptr && handle == destroyedWebView)
        resizedAfterDestroy = true;
}
END_NAMESPACE_DGL
# define puglHide testHide
# define webViewDestroy testWebViewDestroy
# define webViewIdle testWebViewIdle
# define webViewResize testWebViewResize
#endif

#define puglRealize testRealize
#include "dgl/src/WindowPrivateData.cpp"
#undef puglRealize
#undef puglHide
#undef webViewDestroy
#undef webViewIdle
#undef webViewResize
#include "FrameClockChecks.hpp"

#include "WithoutDisplayChecks.hpp"

#ifdef DGL_OPENGL
// ScopedGraphicsContext creates the renderer's drawing state, which lives with the renderers this test does
// not build; only whether the context is current matters here.
START_NAMESPACE_DGL
void Window::PrivateData::createContextIfNeeded() {}
END_NAMESPACE_DGL
#endif

#ifdef DAF_OS_MAC
using TestNativeDrag = ::PuglFileDrag;
#else
using TestNativeDrag = DGL_NAMESPACE::PuglFileDrag;
#endif

struct DragLifetimeProbe
{
    bool cancelled = false, destroyed = false, retainedDuringClose = false;
};

struct ClosingNativeDrag : TestNativeDrag
{
    DragLifetimeProbe& probe;
    std::function<void()> step;
    explicit ClosingNativeDrag(DragLifetimeProbe& state) : probe(state) {}
    ~ClosingNativeDrag() override { probe.destroyed = true; }
    void cancel() override { probe.cancelled = true; }
    bool idle() override
    {
        step();
        probe.retainedDuringClose = probe.cancelled && !probe.destroyed;
        return false;
    }
};

struct ClosingIdle : DGL_NAMESPACE::IdleCallback
{
    std::function<void()> step;
    void idleCallback() override { step(); }
};

struct PointerProbe : DGL_NAMESPACE::TopLevelWidget
{
    explicit PointerProbe(DGL_NAMESPACE::Window& window) : TopLevelWidget(window) {}

    unsigned presses = 0, releases = 0, scrolls = 0;

    bool onMouse(const MouseEvent& event) override
    {
        if (event.press)
            ++presses;
        else
            ++releases;
        return true;
    }

    bool onScroll(const ScrollEvent&) override
    {
        ++scrolls;
        return true;
    }

    void onDisplay() override {}
};

struct ScrollProbe : DGL_NAMESPACE::SubWidget
{
    using SubWidget::SubWidget;
    ScrollEvent last;

    bool onScroll(const ScrollEvent& event) override
    {
        last = event;
        return true;
    }

    void onDisplay() override {}
};

// --------------------------------------------------------------------------------------------------------------------
// Window befriends the plugin wrappers' PluginWindow, which is how a host-provided scale factor reaches
// Window::PrivateData::setScaleFactor (see UIExporter::notifyScaleFactorChanged). This translation unit
// does not build the real one, so stand in for it with the same call.

START_NAMESPACE_DAF

class PluginWindow : public DGL_NAMESPACE::Window
{
public:
    uint scaleFactorChanges;
    double lastScaleFactor;

    PluginWindow(DGL_NAMESPACE::Application& app, const uint width, const uint height, const double scaleFactor)
        : Window(app, 0, width, height, scaleFactor, true),
          scaleFactorChanges(0),
          lastScaleFactor(0.0) {}

    PluginWindow(DGL_NAMESPACE::Application& app, const uintptr_t parent, const uint width, const uint height,
                 const double scaleFactor, const bool resizable)
        : Window(app, parent, width, height, scaleFactor, resizable),
          scaleFactorChanges(0),
          lastScaleFactor(0.0) {}

   #ifdef DGL_USE_WEB_VIEW
    void installWebView(const DGL_NAMESPACE::WebViewHandle handle)
    {
        USE_NAMESPACE_DGL;
        pData->webViewHandle = handle;
        configureOnHide = [](PuglView* const view) {
            static_cast<Window::PrivateData*>(puglGetHandle(view))->onPuglConfigure(200, 200);
        };
    }
   #endif

    void installNativeDrag(const std::shared_ptr<TestNativeDrag>& drag)
    {
        pData->fileDrag = drag;
    }

    size_t registeredViews() const
    {
       #ifdef DGL_RUNTIME_BACKEND
        USE_NAMESPACE_DGL;
        const PuglWorld* const world = pData->appData->world;
        return world->system == kPuglWindowSystemWayland
            ? static_cast<const pugl_wl::PuglWorld*>(world)->numViews
            : static_cast<const pugl_x11::PuglWorld*>(world)->numViews;
       #else
        return pData->appData->world->numViews;
       #endif
    }

    // ----------------------------------------------------------------------------------------------------------------
    // file drops: what the Window hears of pugl's drop events

    uint dragEnters = 0, dragLeaves = 0, drops = 0;
    bool answerEnter = true, answerDrop = true;
    FileDropEvent lastDrop;
    std::function<void()> duringDrop;

    enum FileDragKind { kDragEnter, kDragMotion, kDragLeave, kDrop };

    // hand the Window a pugl drop event as a backend would, and return whether it accepted
    bool sendFileDrag(const FileDragKind kind, const double x, const double y, const uint32_t mods = 0)
    {
        USE_NAMESPACE_DGL;
        static const char* const files[] = { "/tmp/a.wav", "/tmp/b.mid" };

        PuglEvent event = {};
        event.drop.type = kind == kDragEnter  ? PUGL_DRAG_ENTER
                        : kind == kDragMotion ? PUGL_DRAG_MOTION
                        : kind == kDragLeave  ? PUGL_DRAG_LEAVE
                                              : PUGL_DROP;
        event.drop.time = 1.5;
        event.drop.x = x;
        event.drop.y = y;
        event.drop.mods = mods;
        if (kind != kDragLeave)
        {
            event.drop.numFiles = 2;
            event.drop.files = files;
        }

        // the Window may delete itself from its callback, so nothing of it is touched afterwards
        return Window::PrivateData::puglEventCallback(pData->view, &event) == PUGL_SUCCESS;
    }

    enum PointerKind { kPointerPress, kPointerRelease, kPointerScroll };

    // hand the Window a pugl press, release or scroll as a backend would
    void sendPointer(const PointerKind kind)
    {
        USE_NAMESPACE_DGL;
        PuglEvent event = {};
        if (kind == kPointerScroll)
        {
            event.scroll.type = PUGL_SCROLL;
            event.scroll.x = event.scroll.y = 10.0;
            event.scroll.dy = 1.0;
        }
        else
        {
            event.button.type = kind == kPointerPress ? PUGL_BUTTON_PRESS : PUGL_BUTTON_RELEASE;
            event.button.x = event.button.y = 10.0;
        }
        Window::PrivateData::puglEventCallback(pData->view, &event);
    }

    void sendTouchpadScroll(const double pixelX, const double pixelY)
    {
        USE_NAMESPACE_DGL;
        PuglEvent event = {};
        event.scroll.type = PUGL_SCROLL;
        event.scroll.flags = PUGL_IS_MOMENTUM;
        event.scroll.precise = true;
        event.scroll.pixelX = pixelX;
        event.scroll.pixelY = pixelY;
        Window::PrivateData::puglEventCallback(pData->view, &event);
    }

    void forceAcceptingFileDrops(const bool accepting) { pData->acceptingFileDrops = accepting; }
    void setAutoScale(const double factor) { pData->autoScaling = factor != 1.0; pData->autoScaleFactor = factor; }
    void setWaitingForClipboard(const bool waiting) { pData->waitingForClipboardEvents = waiting; }
    void setModalChild(const bool modal) { pData->modal.child = modal ? pData : nullptr; }
    bool hasModalChild() const { return pData->modal.child != nullptr; }

    enum GeometryState { kNormal, kLiveResize, kMaximized, kFullscreen };

    // hand the Window a pugl configure event as a backend would
    void reportGeometry(const GeometryState state, const uint width, const uint height)
    {
        USE_NAMESPACE_DGL;
        static const PuglViewStyleFlags styles[] = {
            0, PUGL_VIEW_STYLE_RESIZING, PUGL_VIEW_STYLE_TALL | PUGL_VIEW_STYLE_WIDE, PUGL_VIEW_STYLE_FULLSCREEN
        };
        PuglEvent event = {};
        event.configure = {PUGL_CONFIGURE, 0, 0, 0, static_cast<PuglSpan>(width), static_cast<PuglSpan>(height),
                           PUGL_VIEW_STYLE_MAPPED | styles[state]};
        Window::PrivateData::puglEventCallback(pData->view, &event);
    }

    bool setScaleFactorFromHost(const double scaleFactor)
    {
        return pData->setScaleFactor(scaleFactor);
    }

    DGL_NAMESPACE::Size<uint> maximumSizeHint() const
    {
        USE_NAMESPACE_DGL;
        const PuglArea max = puglGetSizeHint(pData->view, PUGL_MAX_SIZE);
        return DGL_NAMESPACE::Size<uint>(max.width, max.height);
    }

    bool followsPuglScaleFactor() const
    {
        return pData->followsPuglScaleFactor;
    }

   #if defined(DGL_USING_X11) || defined(DGL_USING_WAYLAND)
    unsigned closeRequests = 0;
    bool acceptClose = true;

    bool sendCloseRequest()
    {
        USE_NAMESPACE_DGL;
       #ifdef DGL_USING_X11
        if (DGL_VIEW_IS_X11(pData->view))
        {
            Display* const display = static_cast<Display*>(puglGetNativeWorld(puglGetWorld(pData->view)));
            XEvent event = {};
            event.xclient.type = ClientMessage;
            event.xclient.display = display;
            event.xclient.window = getNativeWindowHandle();
            event.xclient.message_type = XInternAtom(display, "WM_PROTOCOLS", False);
            event.xclient.format = 32;
            event.xclient.data.l[0] = static_cast<long>(XInternAtom(display, "WM_DELETE_WINDOW", False));
            event.xclient.data.l[1] = CurrentTime;
            const bool sent = XSendEvent(display, event.xclient.window, False, NoEventMask, &event) != 0;
            XFlush(display);
            return sent;
        }
       #endif
        // Wayland has no client request to synthesize xdg_toplevel.close on the wire.
        const PuglEvent event = {{PUGL_CLOSE, 0}};
        return puglSendEvent(pData->view, &event) == PUGL_SUCCESS;
    }
   #endif

   #ifdef DGL_USING_X11
    bool runsWithoutX11WindowManager() const
    {
        USE_NAMESPACE_DGL;
        if (! DGL_VIEW_IS_X11(pData->view))
            return false;

        Display* const display = static_cast<Display*>(puglGetNativeWorld(puglGetWorld(pData->view)));
        XWindowAttributes root = {};
        return XGetWindowAttributes(display, DefaultRootWindow(display), &root)
            && !(root.all_event_masks & SubstructureRedirectMask);
    }
   #endif

   #ifdef DGL_OPENGL
    bool contextIsCurrent() const
    {
        USE_NAMESPACE_DGL;
        return puglBackendIsCurrent(pData->view, false);
    }
   #endif

protected:
   #if defined(DGL_USING_X11) || defined(DGL_USING_WAYLAND)
    bool onClose() override
    {
        ++closeRequests;
        return acceptClose;
    }
   #endif

    void onScaleFactorChanged(const double scaleFactor) override
    {
        ++scaleFactorChanges;
        lastScaleFactor = scaleFactor;
    }

    // onFileDragMove is left to the default, which keeps the enter's answer
    bool onFileDragEnter(const FileDropEvent& ev) override
    {
        ++dragEnters;
        lastDrop = ev;
        return answerEnter;
    }

    void onFileDragLeave() override
    {
        ++dragLeaves;
    }

    bool onFileDrop(const FileDropEvent& ev) override
    {
        ++drops;
        lastDrop = ev;
        const bool answer = answerDrop;
        // a copy: the step may delete this window, and its members with it
        const std::function<void()> step(duringDrop);
        if (step)
            step();
        return answer;
    }
};

END_NAMESPACE_DAF

// --------------------------------------------------------------------------------------------------------------------

int main()
{
    using DGL_NAMESPACE::Application;
    using DGL_NAMESPACE::ApplicationQuitter;
    using DGL_NAMESPACE::Window;

    checkWindowWithoutDisplay();

   #if defined(DGL_USING_X11) || defined(DGL_USING_WAYLAND)
    {
        Application app(true);
        DAF_NAMESPACE::PluginWindow win(app, 300, 200, 1.0);
        DAF_ASSERT_NOT_EQUAL(win.getNativeWindowHandle(), 0u, "close test opens a native window");
        win.show();
        app.idle();

        const auto requestClose = [&](const unsigned expected) {
            if (!win.sendCloseRequest())
                return false;
            for (unsigned attempt = 0; win.closeRequests < expected && attempt < 200; ++attempt)
            {
                app.idle();
                if (win.closeRequests < expected)
                    d_msleep(5);
            }
            return win.closeRequests == expected;
        };

        win.acceptClose = false;
        DAF_ASSERT_EQUAL(requestClose(1), true, "native close reaches the window exactly once");
        DAF_ASSERT_EQUAL(win.isVisible(), true, "refusing native close keeps the window open");
        DAF_ASSERT_EQUAL(app.isQuitting(), false, "refusing native close keeps the application running");

        win.acceptClose = true;
        DAF_ASSERT_EQUAL(requestClose(2), true, "the next native close reaches the window");
        DAF_ASSERT_EQUAL(win.isVisible(), false, "accepting native close hides the window");
        DAF_ASSERT_EQUAL(app.isQuitting(), true, "accepting close of the last window quits the application");
    }
   #endif

    {
        Application app(true);
        DAF_NAMESPACE::PluginWindow survivor(app, 160, 160, 1.0);
        DAF_ASSERT_EQUAL(survivor.registeredViews(), 1u, "the healthy window registers one view");
        {
            DGL_NAMESPACE::forceRealizeFailure = true;
            DAF_NAMESPACE::PluginWindow failed(app, 160, 160, 1.0);
            DAF_ASSERT_EQUAL(failed.getNativeWindowHandle(), 0u, "failed realization leaves no native window");
            DAF_ASSERT_EQUAL(survivor.registeredViews(), 1u, "failed realization leaves no orphaned view");
        }
        DAF_ASSERT_EQUAL(survivor.registeredViews(), 1u, "destroying a failed window leaves its sibling alone");
        DAF_NAMESPACE::PluginWindow recovered(app, 160, 160, 1.0);
        DAF_ASSERT_NOT_EQUAL(recovered.getNativeWindowHandle(), 0u, "another window can open after failure");
        DAF_ASSERT_EQUAL(survivor.registeredViews(), 2u, "only the two healthy views remain");
    }

    {
        Application app(true);
        DAF_NAMESPACE::PluginWindow parent(app, 160, 160, 1.0);
        {
            DGL_NAMESPACE::forceRealizeFailure = true;
            Window dialog(app, parent);
            dialog.runAsModal(false);
            DAF_ASSERT_EQUAL(parent.hasModalChild(), false, "a dialog that cannot open leaves its parent the input");
        }
        DAF_ASSERT_EQUAL(parent.isVisible(), true, "the parent shows without its dialog");
        parent.close();
    }

    // A host cover holds presses and scrolling back from the widgets, and counts the presses.
    {
        using Covered = DAF_NAMESPACE::PluginWindow;
        Application app(true);
        Covered win(app, 160, 160, 1.0);
        PointerProbe pointer(win);
        win.sendPointer(Covered::kPointerPress);
        win.sendPointer(Covered::kPointerRelease);
        DAF_ASSERT_EQUAL(win.takeHostCoverPresses(), 0u, "an uncovered window holds no press back");
        DAF_ASSERT_EQUAL(pointer.presses, 1u, "an uncovered press reaches the widget");
        DAF_ASSERT_EQUAL(pointer.releases, 1u, "an uncovered release reaches the widget");

        win.setHostCover(0.82f, true);
        win.sendPointer(Covered::kPointerPress);
        win.sendPointer(Covered::kPointerRelease);
        win.sendPointer(Covered::kPointerScroll);
        win.sendPointer(Covered::kPointerPress);
        DAF_ASSERT_EQUAL(win.takeHostCoverPresses(), 2u, "a covered window counts each press it holds back");
        DAF_ASSERT_EQUAL(win.takeHostCoverPresses(), 0u, "taking the presses resets the count");
        DAF_ASSERT_EQUAL(pointer.presses, 1u, "a covered press stays with the host");
        DAF_ASSERT_EQUAL(pointer.releases, 2u, "a covered release still reaches the widget");
        DAF_ASSERT_EQUAL(pointer.scrolls, 0u, "a covered scroll stays with the host");

        win.setWaitingForClipboard(true);
        win.sendPointer(Covered::kPointerPress);
        win.setWaitingForClipboard(false);
        DAF_ASSERT_EQUAL(win.takeHostCoverPresses(), 1u, "a covered press is counted during clipboard retrieval");

        win.setHostCover(0.f, true);
        win.sendPointer(Covered::kPointerPress);
        DAF_ASSERT_EQUAL(win.takeHostCoverPresses(), 1u, "presses stay held back after the dim is gone");

        win.setHostCover(0.f, false);
        win.sendPointer(Covered::kPointerPress);
        win.sendPointer(Covered::kPointerScroll);
        DAF_ASSERT_EQUAL(win.takeHostCoverPresses(), 0u, "a lifted cover lets presses through");
        DAF_ASSERT_EQUAL(pointer.presses, 2u, "a lifted cover delivers presses to the widget");
        DAF_ASSERT_EQUAL(pointer.scrolls, 1u, "a lifted cover delivers scrolls to the widget");
    }

    // A touchpad's distance reaches a widget in the pixels that the widget draws with.
    {
        Application app(true);
        DAF_NAMESPACE::PluginWindow win(app, 300, 200, 0.0);
        DGL_NAMESPACE::TopLevelWidget parent(win);
        ScrollProbe view(&parent);
        DAF_ASSERT_EQUAL(view.last.precise || view.last.isMomentum(), false, "an event is neither by default");

        win.sendTouchpadScroll(30.0, -50.0);
        DAF_ASSERT_EQUAL(view.last.precise && view.last.isMomentum(), true, "the widget learns what kind of scroll it is");
        DAF_ASSERT_EQUAL(view.last.pixels == DGL_NAMESPACE::Point<double>(30.0, -50.0), true, "and its distance");

        win.setAutoScale(2.0);
        win.sendTouchpadScroll(30.0, -50.0);
        DAF_ASSERT_EQUAL(view.last.pixels == DGL_NAMESPACE::Point<double>(15.0, -25.0), true, "auto-scaling applies to it");
        win.sendPointer(DAF_NAMESPACE::PluginWindow::kPointerScroll);
        DAF_ASSERT_EQUAL(view.last.delta == DGL_NAMESPACE::Point<double>(0.0, 1.0), true, "but a notch of a wheel stays one line");
    }

    // Top-level geometry used to save and restore a window across sessions.
    {
        Application app(true);
        DAF_NAMESPACE::PluginWindow win(app, 300, 200, 0.0);
        using DGL_NAMESPACE::Point;
        using DGL_NAMESPACE::Rectangle;
        using DGL_NAMESPACE::Size;

       #if defined(DAF_OS_MAC) || defined(DAF_OS_WINDOWS)
        const bool hasDesktopPosition = true;
       #else
        const bool hasDesktopPosition = app.getWindowSystem() == Application::kWindowSystemX11;
       #endif
        DAF_ASSERT_EQUAL(win.setPosition(112, 140), hasDesktopPosition, "initial placement support");
        win.show();

        Size<uint> normalSize;
        Point<int> position(-1, -1);
        for (unsigned attempt = 0; attempt < 200; ++attempt)
        {
            app.idle();
            if (win.getRestoredSize(normalSize) && (!hasDesktopPosition || win.getPosition(position)))
                break;
            d_msleep(5);
        }

        DAF_ASSERT_EQUAL(win.getRestoredSize(normalSize), true, "normal configure saves the content size");
        DAF_ASSERT_EQUAL(win.getPosition(position), hasDesktopPosition, "top-level desktop position support");
       #ifdef DGL_USING_X11
        if (win.runsWithoutX11WindowManager())
            DAF_ASSERT_EQUAL(position == Point<int>(112, 140), true, "X11 preserves the requested position without a window manager");
       #endif
        Rectangle<int> bounds(-1, -1, 1, 1);
        DAF_ASSERT_EQUAL(win.getRestoredBounds(bounds), hasDesktopPosition, "full restored bounds support");
        DAF_ASSERT_EQUAL(bounds.getPos() == position, true, "bounds carry the position when available");
        DAF_ASSERT_EQUAL(bounds.getWidth(), hasDesktopPosition ? static_cast<int>(normalSize.getWidth()) : 1,
                         "bounds carry the normal width when available");

        win.reportGeometry(DAF_NAMESPACE::PluginWindow::kFullscreen, 1024, 768);
        Size<uint> restoredSize;
        DAF_ASSERT_EQUAL(win.getRestoredSize(restoredSize), true, "normal size is available while fullscreen");
        DAF_ASSERT_EQUAL(restoredSize == normalSize, true, "fullscreen geometry leaves the normal size intact");
        if (hasDesktopPosition)
        {
            Rectangle<int> restoredBounds;
            DAF_ASSERT_EQUAL(win.getRestoredBounds(restoredBounds), true, "normal bounds are available while fullscreen");
            DAF_ASSERT_EQUAL(restoredBounds == bounds, true, "fullscreen geometry leaves the normal bounds intact");
        }

        // Zooming on macOS is animated: a live resize that ends in the maximized state. A Wayland window can get there
        // from a resize by the user as well, without having heard of its end.
        win.reportGeometry(DAF_NAMESPACE::PluginWindow::kNormal, 300, 200);
        win.reportGeometry(DAF_NAMESPACE::PluginWindow::kLiveResize, 304, 202);
        DAF_ASSERT_EQUAL(win.getRestoredSize(restoredSize), true, "the normal size is available during a live resize");
        DAF_ASSERT_EQUAL(restoredSize == Size<uint>(304, 202), true, "the normal size follows a live resize");
        win.reportGeometry(DAF_NAMESPACE::PluginWindow::kMaximized, 1024, 768);
        DAF_ASSERT_EQUAL(win.getRestoredSize(restoredSize), true, "the normal size is available while maximized");
       #ifdef DAF_OS_MAC
        DAF_ASSERT_EQUAL(restoredSize == Size<uint>(300, 200), true, "steps of an animated zoom are not restored");
       #else
        DAF_ASSERT_EQUAL(restoredSize == Size<uint>(304, 202), true, "the last normal size before maximizing is restored");
       #endif
        win.reportGeometry(DAF_NAMESPACE::PluginWindow::kLiveResize, 320, 220);
        win.reportGeometry(DAF_NAMESPACE::PluginWindow::kNormal, 320, 220);
        win.reportGeometry(DAF_NAMESPACE::PluginWindow::kMaximized, 1024, 768);
        DAF_ASSERT_EQUAL(win.getRestoredSize(restoredSize), true, "the normal size is available after a live resize");
        DAF_ASSERT_EQUAL(restoredSize == Size<uint>(320, 220), true, "a finished live resize is restored");
        win.close();
    }

    // Native drag modal loops can close both the Window and its Application.
    {
        DragLifetimeProbe probe;
        std::unique_ptr<Application> app(new Application(false));
        std::unique_ptr<DAF_NAMESPACE::PluginWindow> window(new DAF_NAMESPACE::PluginWindow(*app, 160, 160, 1));
        window->show();
        DAF_ASSERT_EQUAL(window->startFileDrag(nullptr), false, "null file-drag paths are rejected");
        DAF_ASSERT_EQUAL(window->startFileDrag(""), false, "empty file-drag paths are rejected");
        std::shared_ptr<ClosingNativeDrag> drag(new ClosingNativeDrag(probe));
        ClosingIdle closer;
        closer.step = [&] {
            window->close(); window.reset();
            app->removeIdleCallback(&closer); app.reset();
        };
        drag->step = [&] { app->idle(); };
        window->installNativeDrag(drag); drag.reset();
        app->addIdleCallback(&closer);
        DAF_ASSERT_EQUAL(window->startFileDrag("unused.mid"), false, "an active native drag cannot be replaced");
        app->idle();
        DAF_ASSERT_EQUAL(window.get(), nullptr, "nested native dispatch really destroyed the Window");
        DAF_ASSERT_EQUAL(app.get(), nullptr, "nested native dispatch really destroyed the Application");
        DAF_ASSERT_EQUAL(probe.cancelled, true, "Window teardown cancels its native operation");
        DAF_ASSERT_EQUAL(probe.retainedDuringClose, true, "the native operation survives until its active call returns");
        DAF_ASSERT_EQUAL(probe.destroyed, true, "the last active native call releases its operation");
    }
    {
        DragLifetimeProbe probe;
        Application app(false);
        std::unique_ptr<DAF_NAMESPACE::PluginWindow> window(new DAF_NAMESPACE::PluginWindow(app, 160, 160, 1));
        window->show();
        std::shared_ptr<ClosingNativeDrag> drag(new ClosingNativeDrag(probe));
        drag->step = [] {};
        window->installNativeDrag(drag); drag.reset(); app.idle();
        DAF_ASSERT_EQUAL(probe.destroyed, true, "completed native operations are released without closing the Window");
        DAF_ASSERT_EQUAL(probe.cancelled, false, "normal completion is not changed into cancellation");
        window->close(); window.reset();
    }

    // file drops: what a Window hears of pugl's drop events, whatever the backend (each backend's own
    // protocol has a test of its own)
    {
        typedef DAF_NAMESPACE::PluginWindow W;
        Application app(true);
        W win(app, 200, 200, 1.0);

        DAF_ASSERT_EQUAL(win.isAcceptingFileDrops(), false, "a window takes no drops until it asks");
        DAF_ASSERT_EQUAL(win.setAcceptingFileDrops(false), true, "turning drops off always succeeds");
        DAF_ASSERT_EQUAL(win.sendFileDrag(W::kDragEnter, 10, 20), false, "a window that did not ask refuses");
        DAF_ASSERT_EQUAL(win.dragEnters, 0u, "and is not asked");

        win.forceAcceptingFileDrops(true);
        DAF_ASSERT_EQUAL(win.sendFileDrag(W::kDragEnter, 10, 20, 4 /* alt */), true, "the enter's answer is the window's");
        DAF_ASSERT_EQUAL(win.dragEnters, 1u, "the window hears the enter");
        DAF_ASSERT_EQUAL(win.lastDrop.pos.getX(), 10.0, "at the position given");
        DAF_ASSERT_EQUAL(win.lastDrop.pos.getY(), 20.0, "at the position given");
        DAF_ASSERT_EQUAL(win.lastDrop.mod, 4u, "with the modifiers");
        DAF_ASSERT_EQUAL(win.lastDrop.time, 1500u, "with the time in milliseconds");
        DAF_ASSERT_EQUAL(win.lastDrop.numFiles, 2u, "with the files");
        DAF_ASSERT_EQUAL(std::strcmp(win.lastDrop.files[1], "/tmp/b.mid"), 0, "with the files");
        DAF_ASSERT_EQUAL(win.sendFileDrag(W::kDragMotion, 11, 21), true, "a motion keeps the enter's answer by default");

        DAF_ASSERT_EQUAL(win.sendFileDrag(W::kDragLeave, 0, 0), true, "a leave is taken");
        DAF_ASSERT_EQUAL(win.dragLeaves, 1u, "the window hears the leave");
        DAF_ASSERT_EQUAL(win.sendFileDrag(W::kDragLeave, 0, 0), true, "a second leave is taken");
        DAF_ASSERT_EQUAL(win.dragLeaves, 1u, "but only one reaches the window");
        DAF_ASSERT_EQUAL(win.sendFileDrag(W::kDrop, 0, 0), false, "a drop with no enter before it is refused");
        DAF_ASSERT_EQUAL(win.drops, 0u, "without reaching the window");

        win.answerEnter = false;
        DAF_ASSERT_EQUAL(win.sendFileDrag(W::kDragMotion, 12, 22), false, "a motion with no enter is the enter");
        DAF_ASSERT_EQUAL(win.dragEnters, 2u, "the window hears it as one");
        DAF_ASSERT_EQUAL(win.sendFileDrag(W::kDragMotion, 13, 23), false, "a refusal is kept by default too");

        win.answerEnter = true;
        win.sendFileDrag(W::kDragLeave, 0, 0);
        DAF_ASSERT_EQUAL(win.sendFileDrag(W::kDragEnter, 30, 40), true, "a new drag is accepted");
        DAF_ASSERT_EQUAL(win.sendFileDrag(W::kDrop, 31, 41, 4), true, "the drop's answer is the window's");
        DAF_ASSERT_EQUAL(win.drops, 1u, "the window hears the drop");
        DAF_ASSERT_EQUAL(win.lastDrop.pos.getX(), 31.0, "at the position given");
        DAF_ASSERT_EQUAL(win.lastDrop.mod, 4u, "with the modifiers at the drop");
        win.sendFileDrag(W::kDragLeave, 0, 0);
        DAF_ASSERT_EQUAL(win.dragLeaves, 2u, "no leave after a drop");

        win.answerDrop = false;
        win.sendFileDrag(W::kDragEnter, 30, 40);
        DAF_ASSERT_EQUAL(win.sendFileDrag(W::kDrop, 31, 41), false, "a drop the window does not take fails");
        win.answerDrop = true;

        // auto-scaling: mouse events reach top-level widgets divided by the auto-scale factor, and so do drops
        win.setAutoScale(2.0);
        win.sendFileDrag(W::kDragEnter, 100, 50);
        DAF_ASSERT_EQUAL(win.lastDrop.pos.getX(), 50.0, "auto-scaling applies to the position");
        DAF_ASSERT_EQUAL(win.lastDrop.pos.getY(), 25.0, "auto-scaling applies to the position");
        win.sendFileDrag(W::kDragLeave, 0, 0);
        win.setAutoScale(1.0);

        // a modal child has the input, as it has the mouse
        const uint enters = win.dragEnters;
        win.setModalChild(true);
        DAF_ASSERT_EQUAL(win.sendFileDrag(W::kDragEnter, 1, 1), false, "refused under a modal child");
        DAF_ASSERT_EQUAL(win.dragEnters, enters, "without asking the window");
        win.setModalChild(false);

        // getClipboard pumps events while it waits: drags are refused then, a leave still arrives
        DAF_ASSERT_EQUAL(win.sendFileDrag(W::kDragEnter, 1, 1), true, "accepted again");
        win.setWaitingForClipboard(true);
        DAF_ASSERT_EQUAL(win.sendFileDrag(W::kDragMotion, 2, 2), false, "refused while the clipboard is awaited");
        const uint leaves = win.dragLeaves;
        DAF_ASSERT_EQUAL(win.sendFileDrag(W::kDrop, 2, 2), false, "a drop is refused then");
        DAF_ASSERT_EQUAL(win.dragLeaves, leaves + 1, "and ends the drag for the window with a leave");
        win.setWaitingForClipboard(false);

        win.forceAcceptingFileDrops(false);
        DAF_ASSERT_EQUAL(win.sendFileDrag(W::kDragEnter, 1, 1), false, "a window that stopped accepting refuses");
    }

    // a window may delete itself from inside its drop
    {
        typedef DAF_NAMESPACE::PluginWindow W;
        Application app(true);
        std::unique_ptr<W> win(new W(app, 200, 200, 1.0));
        win->forceAcceptingFileDrops(true);
        win->sendFileDrag(W::kDragEnter, 5, 5);
        W* const raw = win.get();
        raw->duringDrop = [&win] { win->close(); win.reset(); };
        DAF_ASSERT_EQUAL(raw->sendFileDrag(W::kDrop, 5, 5), true, "the answer of a window that deleted itself stands");
        DAF_ASSERT_EQUAL(win.get(), nullptr, "the window really went");
    }

   #ifdef DGL_USE_WEB_VIEW
   # if defined(DAF_OS_LINUX) && defined(DGL_USING_X11)
    {
        Application app(true);
        if (app.getWindowSystem() == Application::kWindowSystemX11)
        {
            DAF_NAMESPACE::PluginWindow window(app, 200, 200, 1.0);
            app.idle();
            char webView;
            DGL_NAMESPACE::timedWebView = reinterpret_cast<DGL_NAMESPACE::WebViewHandle>(&webView);
            DGL_NAMESPACE::timedWebViewApp = &app;
            window.installWebView(DGL_NAMESPACE::timedWebView);
            DGL_NAMESPACE::configureOnHide = nullptr;

            ClosingIdle check;
            check.step = [&] {
                if (DGL_NAMESPACE::webViewIdleCount >= 3)
                    app.quit();
            };
            app.addIdleCallback(&check);
            bool timedOut = false;
            const auto watchdog = app.addTimer(500, [&] { timedOut = true; app.quit(); });
            app.exec();
            app.removeTimer(watchdog);
            app.removeIdleCallback(&check);
            DGL_NAMESPACE::timedWebView = nullptr;
            DGL_NAMESPACE::timedWebViewApp = nullptr;
            DAF_ASSERT_EQUAL(timedOut, false, "the standalone event loop services a web view between native events");
        }
    }
   # endif
    // An embedded window destroys its web view before it hides, and nothing the hide sets off reaches it. A
    // Wayland host embeds through an Application of its own on the shared display (see RuntimeBackendWindow),
    // so the destructor is covered where a child can share its parent's Application.
    {
        Application app(true);
        DAF_NAMESPACE::PluginWindow parent(app, 200, 200, 1.0);
        std::unique_ptr<DAF_NAMESPACE::PluginWindow> child;
        if (app.getWindowSystem() != Application::kWindowSystemWayland && parent.getNativeWindowHandle() != 0)
            child.reset(new DAF_NAMESPACE::PluginWindow(app, parent.getNativeWindowHandle(), 200, 200, 1.0, false));
        if (child != nullptr && child->getNativeWindowHandle() != 0)
        {
            static char webView;
            const DGL_NAMESPACE::WebViewHandle handle = reinterpret_cast<DGL_NAMESPACE::WebViewHandle>(&webView);
            child->installWebView(handle);
            child.reset();
            DGL_NAMESPACE::configureOnHide = nullptr;
            DAF_ASSERT_EQUAL(DGL_NAMESPACE::destroyedWebView == handle, true, "an embedded window destroys its web view");
            DAF_ASSERT_EQUAL(DGL_NAMESPACE::resizedAfterDestroy, false, "and the configure its hide sends does not resize it");
        }
    }
   #endif

    // creating and destroying simple window
    {
        Application app(true);
        Window win(app);
    }

    // creating and destroying simple window, with a delay
    {
        Application app(true);
        ApplicationQuitter appQuitter(app);
        Window win(app);
        app.exec();
    }

    // showing and closing simple window, MUST be visible on screen
    {
        Application app(true);
        ApplicationQuitter appQuitter(app);
        Window win(app);
        win.show();
        app.exec();
    }

    // auto-scaling must apply the scale factor exactly once, whatever size the window starts at
    {
        Application app(true);

        // as a plugin UI does it: the window is created at the already-scaled size, then
        // auto-scaling is switched on with the unscaled design size as the minimum
        Window win(app, 0, 360, 360, 1.8, true);
        win.setGeometryConstraints(200, 200, true, true, true);
        DAF_ASSERT_EQUAL(win.getWidth(), 360u, "pre-scaled window keeps its size");
        DAF_ASSERT_EQUAL(win.getHeight(), 360u, "pre-scaled window keeps its size");

        // and a second call leaves it alone rather than scaling again
        win.setGeometryConstraints(200, 200, true, true, true);
        DAF_ASSERT_EQUAL(win.getWidth(), 360u, "repeated call does not scale again");
        DAF_ASSERT_EQUAL(win.getHeight(), 360u, "repeated call does not scale again");
    }

    // a window still at its unscaled design size grows to the scaled minimum instead
    {
        Application app(true);

        Window win(app, 0, 200, 200, 1.8, true);
        win.setGeometryConstraints(200, 200, true, true, true);
        DAF_ASSERT_EQUAL(win.getWidth(), 360u, "unscaled window grows to the scaled minimum");
        DAF_ASSERT_EQUAL(win.getHeight(), 360u, "unscaled window grows to the scaled minimum");
    }

    // a scale factor change from the host is what getScaleFactor() reports afterwards, and notifies once
    {
        Application app(true);

        DAF_NAMESPACE::PluginWindow win(app, 200, 200, 1.0);
        DAF_ASSERT_EQUAL(win.setScaleFactorFromHost(2.0), true, "new scale factor is taken");
        DAF_ASSERT_EQUAL(win.getScaleFactor(), 2.0, "getScaleFactor follows the host");
        DAF_ASSERT_EQUAL(win.scaleFactorChanges, 1u, "onScaleFactorChanged is called");
        DAF_ASSERT_EQUAL(win.lastScaleFactor, 2.0, "onScaleFactorChanged gets the new factor");

        // the same factor again is not a change
        DAF_ASSERT_EQUAL(win.setScaleFactorFromHost(2.0), false, "unchanged scale factor is ignored");
        DAF_ASSERT_EQUAL(win.scaleFactorChanges, 1u, "no notification for an unchanged factor");

        // a window that does not auto-scale leaves its size to the application
        DAF_ASSERT_EQUAL(win.getWidth(), 200u, "non auto-scaling window keeps its size");
        DAF_ASSERT_EQUAL(win.getHeight(), 200u, "non auto-scaling window keeps its size");
    }

    // an auto-scaling window follows a host scale factor change, applying the new factor exactly once
    {
        Application app(true);

        DAF_NAMESPACE::PluginWindow win(app, 360, 360, 1.8);
        win.setGeometryConstraints(200, 200, true, true, true);
        DAF_ASSERT_EQUAL(win.getWidth(), 360u, "pre-scaled window keeps its size");

        win.setScaleFactorFromHost(1.0);
        DAF_ASSERT_EQUAL(win.getWidth(), 200u, "auto-scaling window shrinks to the new factor");
        DAF_ASSERT_EQUAL(win.getHeight(), 200u, "auto-scaling window shrinks to the new factor");

        win.setScaleFactorFromHost(2.5);
        DAF_ASSERT_EQUAL(win.getWidth(), 500u, "auto-scaling window grows to the new factor");
        DAF_ASSERT_EQUAL(win.getHeight(), 500u, "auto-scaling window grows to the new factor");
        DAF_ASSERT_EQUAL(win.scaleFactorChanges, 2u, "each change is notified once");
    }

    // The maximum stays in design units across scale and minimum changes, and can be cleared.
    {
        Application app(true);

        DAF_NAMESPACE::PluginWindow win(app, 240, 180, 1.0);
        win.setGeometryConstraints(120, 90, false, true);
        win.setMaximumSize(420, 320);
        DAF_ASSERT_EQUAL(win.maximumSizeHint().getWidth(), 420u, "maximum width reaches Pugl");
        DAF_ASSERT_EQUAL(win.maximumSizeHint().getHeight(), 320u, "maximum height reaches Pugl");

        win.setScaleFactorFromHost(2.0);
        DAF_ASSERT_EQUAL(win.maximumSizeHint().getWidth(), 840u, "maximum width scales with the window");
        DAF_ASSERT_EQUAL(win.maximumSizeHint().getHeight(), 640u, "maximum height scales with the window");

        win.setGeometryConstraints(460, 90, false, true);
        DAF_ASSERT_EQUAL(win.maximumSizeHint().getWidth(), 920u, "effective maximum cannot fall below minimum");
        DAF_ASSERT_EQUAL(win.maximumSizeHint().getHeight(), 640u, "the unaffected dimension keeps its maximum");
        win.setGeometryConstraints(120, 90, false, true);
        DAF_ASSERT_EQUAL(win.maximumSizeHint().getWidth(), 840u, "lowering minimum recovers the requested maximum");

        win.setMaximumSize(0, 0);
        DAF_ASSERT_EQUAL(win.maximumSizeHint().getWidth(), 0u, "zero clears the maximum width");
        DAF_ASSERT_EQUAL(win.maximumSizeHint().getHeight(), 0u, "zero clears the maximum height");
    }

    // a window that follows pugl's scale factor stops doing so once the host sets one, so a later
    // configure event (Wayland) does not put pugl's factor back
    {
        Application app(true);

        DAF_NAMESPACE::PluginWindow win(app, 200, 200, 0.0);
        DAF_ASSERT_EQUAL(win.followsPuglScaleFactor(), true, "window without a scale factor follows pugl");

        win.setScaleFactorFromHost(win.getScaleFactor() * 2.0);
        DAF_ASSERT_EQUAL(win.followsPuglScaleFactor(), false, "host scale factor stops following pugl");
    }

    // Window sizes are in pixels whatever the backing scale: a size set is the size reported. On macOS pugl
    // converts them to points and back, and when the two directions read the scale from different screens
    // the size came back halved or doubled (360 -> 180), so they must agree, and the factor pugl reports
    // for a window must be a usable one, never 0.
    {
        Application app(true);

        DAF_NAMESPACE::PluginWindow win(app, 300, 300, 0.0);
        DAF_ASSERT_EQUAL(win.getScaleFactor() > 0.0, true, "pugl reports a usable scale factor");
        DAF_ASSERT_EQUAL(win.getWidth(), 300u, "window reports the pixel size it was created with");
        DAF_ASSERT_EQUAL(win.getHeight(), 300u, "window reports the pixel size it was created with");

        win.setSize(422, 254);
        DAF_ASSERT_EQUAL(win.getWidth(), 422u, "window reports the pixel size it was given");
        DAF_ASSERT_EQUAL(win.getHeight(), 254u, "window reports the pixel size it was given");
    }

   #ifdef DGL_OPENGL
    // A graphics context scope opened while the context is current leaves it current: widget destructors
    // open one to delete their GL objects, and when the plugin wrapper has entered the context for the
    // whole UI teardown, everything deleted after them still needs it.
    {
        Application app(true);

        DAF_NAMESPACE::PluginWindow win(app, 200, 200, 1.0);
        {
            const Window::ScopedGraphicsContext outer(win);
            DAF_ASSERT_EQUAL(win.contextIsCurrent(), true, "a scope makes the context current");
            {
                const Window::ScopedGraphicsContext inner(win);
                DAF_ASSERT_EQUAL(win.contextIsCurrent(), true, "a nested scope keeps the context current");
            }
            DAF_ASSERT_EQUAL(win.contextIsCurrent(), true, "a nested scope leaves the context to the outer one");
        }
        DAF_ASSERT_EQUAL(win.contextIsCurrent(), false, "the outer scope leaves the context it entered");
    }

    {
        Application app(true);
        DAF_NAMESPACE::PluginWindow parent(app, 160, 160, 1.0);
        DAF_NAMESPACE::PluginWindow child(app, 160, 160, 1.0);
        for (unsigned parentActive = 0; parentActive < 2; ++parentActive)
        {
            const auto exercise = [&]() -> int {
                Window::ScopedGraphicsContext scope(child, parent);
                DAF_ASSERT_EQUAL(child.contextIsCurrent(), true, "a transient scope enters the child");
                scope.done();
                DAF_ASSERT_EQUAL(parent.contextIsCurrent(), parentActive != 0, "done restores only an active parent");
                scope.reinit();
                DAF_ASSERT_EQUAL(child.contextIsCurrent(), true, "reinit enters the child again");
                scope.done();
                DAF_ASSERT_EQUAL(parent.contextIsCurrent(), parentActive != 0, "repeated done preserves parent state");
                return 0;
            };
            if (parentActive)
            {
                const Window::ScopedGraphicsContext outer(parent);
                if (exercise()) return 1;
            }
            else if (exercise()) return 1;
            DAF_ASSERT_EQUAL(parent.contextIsCurrent(), false, "the parent has no unmatched context entry");
        }
        if (app.getWindowSystem() == Application::kWindowSystemWayland)
        {
            const Window::ScopedGraphicsContext outer(parent);
            {
                const Window::ScopedGraphicsContext inner(child);
                {
                    const Window::ScopedGraphicsContext nested(parent);
                    DAF_ASSERT_EQUAL(parent.contextIsCurrent(), true, "a different-window scope can re-enter its caller");
                }
                DAF_ASSERT_EQUAL(child.contextIsCurrent(), true, "nested destruction restores the child");
            }
            DAF_ASSERT_EQUAL(parent.contextIsCurrent(), true, "different-window scope restores its caller");
        }
    }
   #endif

    {
        Application app(true);
        checkFrameCallbacks(app);
    }

    // TODO

    return 0;
}

// --------------------------------------------------------------------------------------------------------------------
