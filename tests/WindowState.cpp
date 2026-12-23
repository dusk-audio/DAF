// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#undef NDEBUG

#include "dgl/Application.hpp"
#include "dgl/Display.hpp"
#include "dgl/ExternalEditorWindow.hpp"
#include "dgl/StandaloneWindow.hpp"
#include "dgl/Window.hpp"
#include "FrameClockChecks.hpp"
#include "WithoutDisplayChecks.hpp"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <thread>

#ifdef HAVE_X11
# include <X11/Xatom.h>
# include <X11/Xlib.h>
# include <X11/Xutil.h>
# include <algorithm>
# include <vector>
#elif defined(_WIN32)
# include <windows.h>
#endif

#include "WindowIconChecks.hpp"

namespace {

using namespace DGL_NAMESPACE;

enum class State { Restored, Maximized, Fullscreen, Minimized, PartialMaximize };

class StateWindow : public DGL_NAMESPACE::Window
{
public:
    using Window::Window;

    State state() const noexcept
    {
        if (isMinimized())
            return State::Minimized;
        if (isFullscreen())
            return State::Fullscreen;
        if (isMaximized())
            return State::Maximized;
        return isRestored() ? State::Restored : State::PartialMaximize;
    }

    unsigned notifications = 0;
    State reported = State::Restored;
   #ifdef _WIN32
    unsigned scaleChanges = 0;
    double reportedScale = 0.0;
   #endif

protected:
    void onWindowStateChanged() override
    {
        reported = state();
        ++notifications;
    }

   #ifdef _WIN32
    void onScaleFactorChanged(const double scale) override
    {
        reportedScale = scale;
        ++scaleChanges;
    }
   #endif
};

#ifdef HAVE_X11
// Xvfb has no window manager. Confirm the X11 requests by handling their EWMH and ICCCM messages
// and publishing the properties the server would deliver after the manager applied them.
class WindowManager
{
public:
    explicit WindowManager(const uintptr_t id)
        : display(XOpenDisplay(nullptr)), window(static_cast<::Window>(id))
    {
        assert(display);
        XSelectInput(display, DefaultRootWindow(display), SubstructureNotifyMask);
        XSync(display, False);
    }

    ~WindowManager() { XCloseDisplay(display); }

    struct MaximizeChange {
        Atom flag;
        long operation;
    };
    std::vector<MaximizeChange> maximizeChanges;
    unsigned iconifyRequests = 0;
    unsigned activationRequests = 0;
    bool honorActivation = true;
    bool iconified = false;

    void idle()
    {
        while (XPending(display))
        {
            XEvent event;
            XNextEvent(display, &event);
            if (event.type == MapNotify && event.xmap.window == window && iconified)
                setIconified(false);
            if (event.type != ClientMessage)
                continue;

            const XClientMessageEvent& message = event.xclient;
            if (message.window != window)
                continue;
            if (message.message_type == atom("_NET_WM_STATE"))
            {
                for (int i = 1; i <= 2 && message.data.l[i]; ++i)
                {
                    const Atom flag = static_cast<Atom>(message.data.l[i]);
                    if (flag == atom("_NET_WM_STATE_MAXIMIZED_VERT") || flag == atom("_NET_WM_STATE_MAXIMIZED_HORZ"))
                        maximizeChanges.push_back({flag, message.data.l[0]});
                    const auto found = std::find(styles.begin(), styles.end(), flag);
                    if (message.data.l[0] == 1 && found == styles.end())
                        styles.push_back(flag);
                    else if (message.data.l[0] == 0 && found != styles.end())
                        styles.erase(found);
                }
                publishStyle();
            }
            else if (message.message_type == atom("WM_CHANGE_STATE"))
            {
                assert(message.data.l[0] == IconicState);
                ++iconifyRequests;
                if (!iconified)
                    setIconified(true);
            }
            else if (message.message_type == atom("_NET_ACTIVE_WINDOW"))
            {
                ++activationRequests;
                if (honorActivation)
                    setIconified(false);
            }
        }
    }

    void setFullscreenExternally(const bool fullscreen)
    {
        styles.clear();
        if (fullscreen)
            styles.push_back(atom("_NET_WM_STATE_FULLSCREEN"));
        publishStyle();
    }

    void setIconifiedExternally(const bool value)
    {
        setIconified(value);
        XSync(display, False);
    }

    bool isMapped() const
    {
        XWindowAttributes attrs = {};
        return XGetWindowAttributes(display, window, &attrs) && attrs.map_state == IsViewable;
    }

private:
    Display* const display;
    const ::Window window;
    std::vector<Atom> styles;

    Atom atom(const char* name) const { return XInternAtom(display, name, False); }

    void publishStyle()
    {
        const Atom property = atom("_NET_WM_STATE");
        if (styles.empty())
            XDeleteProperty(display, window, property);
        else
            XChangeProperty(display, window, property, XA_ATOM, 32, PropModeReplace,
                            reinterpret_cast<const unsigned char*>(styles.data()), static_cast<int>(styles.size()));
        XFlush(display);
    }

    void setIconified(const bool value)
    {
        iconified = value;
        const long state[] = {iconified ? IconicState : NormalState, 0};
        const Atom property = atom("WM_STATE");
        XChangeProperty(display, window, property, property, 32, PropModeReplace,
                        reinterpret_cast<const unsigned char*>(state), 2);
        if (iconified)
            XUnmapWindow(display, window);
        else
            XMapWindow(display, window);
        XFlush(display);
    }
};
#else
struct WindowManager {
    explicit WindowManager(uintptr_t) {}
    void idle() {}
};
#endif

template<class Predicate>
void waitFor(Application& app, WindowManager& manager, const char* label, Predicate condition)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    do {
        manager.idle();
        app.idle();
        if (condition())
            return;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    } while (std::chrono::steady_clock::now() < deadline);

    std::fprintf(stderr, "Timed out waiting for %s\n", label);
    std::abort();
}

template<class Request>
void checkTransition(Application& app, WindowManager& manager, StateWindow& window,
                     const char* label, State expected, Request request)
{
    const unsigned previous = window.notifications;
    request();
    waitFor(app, manager, label, [&] {
        return window.notifications > previous && window.reported == expected && window.state() == expected;
    });
}

void checkExternalEditor()
{
    class Editor : public ExternalEditorWindow
    {
    public:
        using ExternalEditorWindow::ExternalEditorWindow;
        DGL_NAMESPACE::Size<uint> configured;
        bool visible = false;

    protected:
        void onContentResized(uint width, uint height) override { configured.setSize(width, height); }
        void onContentVisibilityChanged(bool shown) override { visible = shown; }
    };

    Application app(true);
    DGL_NAMESPACE::Window owner(app);
    owner.show();
    Editor editor(app, &owner);
    assert(editor.getNativeWindowHandle());
    WindowManager manager(editor.getNativeWindowHandle());
    editor.setSize(320, 200);
    editor.show();
    waitFor(app, manager, "external editor visibility and size", [&] {
        return editor.visible && editor.configured == DGL_NAMESPACE::Size<uint>(320, 200);
    });
    {
        DGL_NAMESPACE::Window child(app, editor);
        DGL_NAMESPACE::Window::ScopedGraphicsContext context(child, editor);
        context.done();
        context.reinit();
    }
    unsigned frames = 0;
    assert(editor.setFrameCallback([&](double, double) { ++frames; }));
    waitFor(app, manager, "external editor frames", [&] { return frames >= 2; });
    assert(editor.setFrameCallback({}));
    assert(editor.requestContentSize(320, 200));
    assert(!editor.requestContentSize(380, 240));
    editor.setResizable(true);
    editor.setGeometryConstraints(200, 160, false, false);
    editor.setMaximumSize(480, 360);
    assert(!editor.requestContentSize(180, 180));
    assert(!editor.requestContentSize(600, 400));
    assert(editor.requestContentSize(380, 240));
    waitFor(app, manager, "external editor resize", [&] {
        return editor.configured == DGL_NAMESPACE::Size<uint>(380, 240);
    });
    editor.setGeometryConstraints(320, 200, false, false);
    editor.setMaximumSize(300, 360);
    assert(editor.requestContentSize(320, 240));
    assert(!editor.requestContentSize(321, 240));
    assert(!editor.requestContentSize(320, 361));
    editor.setMaximumSize(0, 0);
    assert(editor.requestContentSize(380, 240));
    assert(editor.getCompletedDisplayCount() == 0);
    editor.close();
    waitFor(app, manager, "external editor hidden", [&] { return !editor.visible; });
    owner.close();
}

#ifdef _WIN32
void checkNativeClose()
{
    class CloseWindow : public DGL_NAMESPACE::Window
    {
    public:
        using Window::Window;
        unsigned requests = 0;
        bool accept = false;

    protected:
        bool onClose() override { ++requests; return accept; }
    };

    Application app(true);
    CloseWindow window(app);
    const HWND hwnd = reinterpret_cast<HWND>(window.getNativeWindowHandle());
    assert(hwnd);
    WindowManager manager(window.getNativeWindowHandle());
    window.show();
    waitFor(app, manager, "the close test window to show", [&] { return IsWindowVisible(hwnd); });

    SendMessageW(hwnd, WM_CLOSE, 0, 0);
    waitFor(app, manager, "the refused WM_CLOSE", [&] { return window.requests == 1; });
    assert(window.isVisible() && IsWindowVisible(hwnd) && !app.isQuitting());

    window.accept = true;
    SendMessageW(hwnd, WM_CLOSE, 0, 0);
    waitFor(app, manager, "the accepted WM_CLOSE", [&] { return window.requests == 2; });
    assert(!window.isVisible() && !IsWindowVisible(hwnd) && app.isQuitting());
}

WNDPROC viewProc;
unsigned windowMenus;

LRESULT CALLBACK countWindowMenus(const HWND hwnd, const UINT message, const WPARAM wParam, const LPARAM lParam)
{
    if (message != WM_SYSCOMMAND)
        return CallWindowProcW(viewProc, hwnd, message, wParam, lParam);
    windowMenus += (wParam & 0xFFF0) == SC_KEYMENU;
    return 0;
}

// Alt and Space open the menu of a window, unless a widget has a use for them.
void checkWindowMenu()
{
    class KeyWindow : public DGL_NAMESPACE::StandaloneWindow
    {
    public:
        using StandaloneWindow::StandaloneWindow;
        bool usesKeys = false;

    protected:
        void onDisplay() override {}
        bool onKeyboard(const KeyboardEvent&) override { return usesKeys; }
    };

    Application app(true);
    KeyWindow window(app);
    const HWND hwnd = reinterpret_cast<HWND>(window.getNativeWindowHandle());
    assert(hwnd);
    viewProc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(countWindowMenus)));
    const LPARAM down = 1 | (LPARAM(MapVirtualKeyW(VK_SPACE, MAPVK_VK_TO_VSC)) << 16) | (LPARAM(1) << 29);
    for (const bool usesKeys : {false, true})
    {
        windowMenus = 0;
        window.usesKeys = usesKeys;
        SendMessageW(hwnd, WM_SYSKEYDOWN, VK_SPACE, down);
        SendMessageW(hwnd, WM_SYSCHAR, L' ', down);
        SendMessageW(hwnd, WM_SYSKEYUP, VK_SPACE, down | (LPARAM(3) << 30));
        app.idle();
        assert(windowMenus == (usesKeys ? 0u : 1u));
    }
    SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(viewProc));
}
#endif

#ifdef _WIN32
// A window has the scale of its display before anything shows it, and one inside a plug-in host that of the host.
// This only finds a wrong answer on a display that is not at 100%.
void checkInitialScale()
{
    Application app(true);
    for (const DisplayInfo& display : app.getDisplays())
    {
        if (display.isPrimary)
            assert(DGL_NAMESPACE::Window(app).getScaleFactor() == display.scaleFactor);
    }

    const HWND host = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPEDWINDOW, 0, 0, 400, 300, nullptr, nullptr,
                                      nullptr, nullptr);
    assert(host);
    {
        Application plugIn(false);
        DGL_NAMESPACE::Window embedded(plugIn, reinterpret_cast<uintptr_t>(host), 200, 100, 0.0, false);
        assert(embedded.getScaleFactor() == GetDpiForWindow(host) / 96.0);
    }
    DestroyWindow(host);
}

// The user drags a window to a display with another scale. Windows runs a loop of its own until the drag ends.
void checkScaleDuringDrag(const bool closesWindow)
{
    static std::atomic<bool> dragging, reported, redrawn;
    static std::unique_ptr<DGL_NAMESPACE::StandaloneWindow> window;
    static WNDPROC proc;
    static bool drawn, closes;
    dragging = reported = redrawn = drawn = false;
    closes = closesWindow;

    class ScaledWindow : public DGL_NAMESPACE::StandaloneWindow
    {
    public:
        explicit ScaledWindow(Application& app) : StandaloneWindow(app), contentScale(getScaleFactor()) { done(); }

    protected:
        void onScaleFactorChanged(const double scale) override
        {
            contentScale = scale;
            reported = dragging.load();
            if (closes)
            {
                window->close();
                window.reset();
                return;
            }
            Window::setSize(700, 500);
            repaint();
        }

        void onDisplay() override
        {
            drawn = true;
            if (reported && dragging && contentScale == getScaleFactor())
                redrawn = true;
        }

    private:
        double contentScale;
    };

    Application app(true);
    window.reset(new ScaledWindow(app));
    window->setSize(400, 300);
    window->show();
    WindowManager manager(window->getNativeWindowHandle());
    waitFor(app, manager, "the first draw", [] { return drawn; });

    const HWND hwnd = reinterpret_cast<HWND>(window->getNativeWindowHandle());
    proc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(
        +[](HWND handle, UINT message, WPARAM wParam, LPARAM lParam) -> LRESULT {
            if (message == WM_ENTERSIZEMOVE || message == WM_EXITSIZEMOVE)
                dragging = message == WM_ENTERSIZEMOVE;
            return CallWindowProcW(proc, handle, message, wParam, lParam);
        })));

    const unsigned dpi = GetDpiForWindow(hwnd) * 3 / 2;
    // The Move entry of the window menu, which ends with the Enter key
    PostMessageW(hwnd, WM_SYSCOMMAND, SC_MOVE, 0);
    std::thread display([hwnd, dpi] {
        const auto wait = [](const std::atomic<bool>& condition) {
            for (int i = 0; i < 300 && !condition; ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
        };
        wait(dragging);
        RECT frame = {};
        GetWindowRect(hwnd, &frame);
        frame.right += 200;
        frame.bottom += 150;
        SendMessageW(hwnd, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&frame));
        wait(closes ? reported : redrawn);
        PostMessageW(hwnd, WM_KEYDOWN, VK_RETURN, 0);
    });
    waitFor(app, manager, "the scale during a drag", [] { return closes ? reported.load() : redrawn.load(); });
    display.join();

    if (!closesWindow)
    {
        assert(window->getScaleFactor() == dpi / 96.0);
        RECT client = {};
        assert(GetClientRect(hwnd, &client) && client.right == 700 && client.bottom == 500);
        window->close();
        window.reset();
    }
    assert(!window);
}

// The scale changes while the user holds an edge of the window: the size that the user gave it stays.
void checkScaleWhileResizing()
{
    class ResizedWindow : public DGL_NAMESPACE::StandaloneWindow
    {
    public:
        bool scaled;
        explicit ResizedWindow(Application& app) : StandaloneWindow(app), scaled(false) { done(); }

    protected:
        void onScaleFactorChanged(double) override
        {
            Window::setSize(700, 500);
            scaled = true;
        }

        void onDisplay() override {}
    };

    Application app(true);
    ResizedWindow window(app);
    window.setResizable(true);
    window.setSize(400, 300);
    window.show();
    WindowManager manager(window.getNativeWindowHandle());

    const HWND hwnd = reinterpret_cast<HWND>(window.getNativeWindowHandle());
    const unsigned dpi = GetDpiForWindow(hwnd) * 3 / 2;
    RECT frame = {};
    assert(GetWindowRect(hwnd, &frame));
    frame.right += 50;
    // What Windows sends when the mouse stands still after the last step
    SendMessageW(hwnd, WM_ENTERSIZEMOVE, 0, 0);
    SendMessageW(hwnd, WM_SIZING, WMSZ_RIGHT, reinterpret_cast<LPARAM>(&frame));
    SendMessageW(hwnd, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&frame));
    waitFor(app, manager, "the scale while an edge is held", [&window] { return window.scaled; });
    assert(SetWindowPos(hwnd, nullptr, 0, 0, frame.right - frame.left, frame.bottom - frame.top,
                        SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
    SendMessageW(hwnd, WM_EXITSIZEMOVE, 0, 0);

    RECT client = {};
    assert(GetClientRect(hwnd, &client) && client.right == 450 && client.bottom == 300);
    window.close();
}

// A plug-in keeps timers and hands work to its own thread through hidden windows, or timers that have no
// window, and counts on the loop of its host for them.
void checkPlugInMessages(const Application::WindowSystem system)
{
    static unsigned timers, threadTimers;
    static Application* loop;
    static std::chrono::steady_clock::time_point posted, arrived;
    timers = threadTimers = 0;

    WNDCLASSW type = {};
    type.lpfnWndProc = +[](HWND window, UINT message, WPARAM wParam, LPARAM lParam) -> LRESULT {
        if (message == WM_TIMER)
            ++timers;
        if (message == WM_APP)
        {
            arrived = std::chrono::steady_clock::now();
            loop->quit();
        }
        return DefWindowProcW(window, message, wParam, lParam);
    };
    type.hInstance = GetModuleHandleW(nullptr);
    type.lpszClassName = L"DAFTestPlugIn";
    assert(RegisterClassW(&type));
    const HWND window = CreateWindowExW(0, type.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                                        type.hInstance, nullptr);
    assert(window);

    {
        Application app(true, Application::kTypeAuto, system);
        const UINT_PTR threadTimer = SetTimer(nullptr, 0, 10, +[](HWND, UINT, UINT_PTR, DWORD) { ++threadTimers; });
        assert(threadTimer && SetTimer(window, 1, 10, nullptr));
        // Code written for a program of its own does this when its window goes.
        PostQuitMessage(0);
        app.addTimer(600, [&] { app.quit(); });
        app.exec();
        assert(KillTimer(nullptr, threadTimer) && KillTimer(window, 1));
        if (timers < 8 || threadTimers < 8)
            std::fprintf(stderr, "A plug-in got %u window timers and %u thread timers\n", timers, threadTimers);
        assert(timers >= 8 && threadTimers >= 8);
    }

    // The message is all that wakes the loop.
    {
        Application app(true, Application::kTypeAuto, system);
        loop = &app;
        arrived = {};
        std::thread worker([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            posted = std::chrono::steady_clock::now();
            assert(PostMessageW(window, WM_APP, 0, 0));
        });
        const uint64_t watchdog = app.addTimer(5000, [&] { app.quit(); });
        app.exec();
        worker.join();
        assert(arrived >= posted && arrived - posted < std::chrono::milliseconds(250));
        assert(app.removeTimer(watchdog));
    }

    // One that another thread sends is never in the queue. The second application has the loop wait on.
    {
        Application app(true, Application::kTypeAuto, system), other(true, Application::kTypeAuto, system);
        loop = &app;
        arrived = {};
        other.addTimer(5000, [] {});
        std::thread worker([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            SendMessageW(window, WM_APP, 0, 0);
        });
        app.exec();
        const auto returned = std::chrono::steady_clock::now();
        worker.join();
        assert(arrived != std::chrono::steady_clock::time_point() && returned - arrived < std::chrono::seconds(1));
    }

    assert(DestroyWindow(window) && UnregisterClassW(type.lpszClassName, type.hInstance));
}
#endif

} // namespace

int main()
{
    checkApplicationEventLoop();
    checkApplicationQuitRequests();
    checkApplicationWithoutDisplay();
    checkWindowWithoutDisplay();
    checkExternalEditor();
   #ifdef _WIN32
    checkWindowMenu();
    checkNativeClose();
    checkInitialScale();
    for (const bool closesWindow : {false, true})
        checkScaleDuringDrag(closesWindow);
    checkScaleWhileResizing();
    for (const auto system : {Application::kWindowSystemAuto, Application::kWindowSystemNone})
        checkPlugInMessages(system);
   #endif
    Application app(true);
    const auto displays = app.getDisplays();
    assert(!displays.empty());
    unsigned primaryCount = 0;
    for (const DisplayInfo& display : displays)
    {
        assert(display.hasPosition && display.bounds.getWidth() > 0 && display.bounds.getHeight() > 0);
        assert(display.scaleFactor > 0.0);
       #if defined(_WIN32) || defined(__APPLE__)
        assert(display.workArea.getWidth() > 0 && display.workArea.getHeight() > 0);
       #endif
        primaryCount += display.isPrimary;
    }
    assert(primaryCount == 1);
    checkFrameCallbacks(app);
    WindowIconChecks::check(app);

    StateWindow window(app);
    assert(window.getNativeWindowHandle());
    WindowManager manager(window.getNativeWindowHandle());
    window.setResizable(true);
    window.setSize(400, 300);
    window.show();

    DGL_NAMESPACE::Rectangle<int> normal;
    waitFor(app, manager, "the normal window bounds", [&] { return window.getRestoredBounds(normal); });
    assert(window.isRestored());

#ifdef _WIN32
    const HWND hwnd = reinterpret_cast<HWND>(window.getNativeWindowHandle());
    RECT original = {};
    assert(GetWindowRect(hwnd, &original));
    const double initialScale = window.getScaleFactor();
    const unsigned initialDpi = static_cast<unsigned>(std::lround(initialScale * 96.0));
    const unsigned testDpi = initialDpi * 3 / 2;
    const double scaleRatio = static_cast<double>(testDpi) / initialDpi;

    // The old maximum must not clamp the larger frame recommended at the new DPI.
    window.setGeometryConstraints(120, 90, false, true, false);
    window.setMaximumSize(static_cast<unsigned>(std::ceil(window.getWidth() / initialScale)),
                          static_cast<unsigned>(std::ceil(window.getHeight() / initialScale)));
    RECT suggested = original;
    OffsetRect(&suggested, 12, 18);
    suggested.right = suggested.left + static_cast<LONG>(std::lround((original.right - original.left) * scaleRatio));
    suggested.bottom = suggested.top + static_cast<LONG>(std::lround((original.bottom - original.top) * scaleRatio));
    const unsigned previousScaleChanges = window.scaleChanges;

    // Windows asks for the size first, and gives the one that the window is about to have. The content keeps its
    // proportions, whatever the frame of the new DPI is.
    RECT content = {};
    assert(GetClientRect(hwnd, &content));
    SIZE size = {original.right - original.left + 40, original.bottom - original.top + 30};
    RECT scaled = {0, 0, MulDiv(content.right + 40, testDpi, initialDpi),
                   MulDiv(content.bottom + 30, testDpi, initialDpi)};
    assert(AdjustWindowRectExForDpi(&scaled, GetWindowLongW(hwnd, GWL_STYLE), FALSE,
                                    GetWindowLongW(hwnd, GWL_EXSTYLE), testDpi));
    assert(SendMessageW(hwnd, WM_GETDPISCALEDSIZE, testDpi, reinterpret_cast<LPARAM>(&size)));
    assert(size.cx == scaled.right - scaled.left && size.cy == scaled.bottom - scaled.top);

    SendMessageW(hwnd, WM_DPICHANGED, MAKEWPARAM(testDpi, testDpi), reinterpret_cast<LPARAM>(&suggested));
    app.idle();
    RECT applied = {};
    assert(GetWindowRect(hwnd, &applied) && EqualRect(&applied, &suggested));
    assert(window.scaleChanges == previousScaleChanges + 1);
    assert(window.getScaleFactor() == testDpi / 96.0 && window.reportedScale == window.getScaleFactor());

    SendMessageW(hwnd, WM_DPICHANGED, MAKEWPARAM(initialDpi, initialDpi), reinterpret_cast<LPARAM>(&original));
    app.idle();
    assert(GetWindowRect(hwnd, &applied) && EqualRect(&applied, &original));
    assert(window.scaleChanges == previousScaleChanges + 2);
    assert(window.getScaleFactor() == initialDpi / 96.0);

    WINDOWINFO info = {};
    info.cbSize = sizeof(info);
    assert(GetWindowInfo(hwnd, &info));
    const LONG frameWidth = (info.rcWindow.right - info.rcWindow.left) - (info.rcClient.right - info.rcClient.left);
    const LONG frameHeight = (info.rcWindow.bottom - info.rcWindow.top) - (info.rcClient.bottom - info.rcClient.top);

    window.setGeometryConstraints(240, 180, false, false);
    window.setMaximumSize(800, 600);
    MINMAXINFO limits = {};
    SendMessageW(hwnd, WM_GETMINMAXINFO, 0, reinterpret_cast<LPARAM>(&limits));
    assert(limits.ptMinTrackSize.x == 240 + frameWidth && limits.ptMinTrackSize.y == 180 + frameHeight);
    assert(limits.ptMaxTrackSize.x == 800 + frameWidth && limits.ptMaxTrackSize.y == 600 + frameHeight);
    window.setMaximumSize(0, 0);
#endif

    checkTransition(app, manager, window, "maximize", State::Maximized, [&] { assert(window.maximize()); });
    DGL_NAMESPACE::Rectangle<int> saved;
    assert(window.getRestoredBounds(saved) && saved == normal);
    checkTransition(app, manager, window, "restore from maximize", State::Restored, [&] { assert(window.restore()); });

    checkTransition(app, manager, window, "fullscreen", State::Fullscreen, [&] { assert(window.setFullscreen(true)); });
    assert(window.getRestoredBounds(saved) && saved == normal);
    checkTransition(app, manager, window, "leave fullscreen", State::Restored, [&] { assert(window.setFullscreen(false)); });

    checkTransition(app, manager, window, "minimize", State::Minimized, [&] { assert(window.minimize()); });
    assert(window.getRestoredBounds(saved) && saved == normal);
    checkTransition(app, manager, window, "restore from minimize", State::Restored, [&] { assert(window.restore()); });

#ifdef __APPLE__
    // Queue an explicit exit while AppKit is still entering fullscreen.
    checkTransition(app, manager, window, "queued fullscreen enter", State::Fullscreen, [&] {
        assert(window.setFullscreen(true));
        assert(!window.maximize());
        assert(window.setFullscreen(false));
    });
    waitFor(app, manager, "queued fullscreen exit", [&] {
        return window.reported == State::Restored && window.isRestored();
    });
#endif

#ifdef HAVE_X11
    // Queue both requests before processing any of the window manager's confirmations.
    manager.maximizeChanges.clear();
    const unsigned oldActivations = manager.activationRequests;
    assert(window.maximize());
    assert(window.restore());
    waitFor(app, manager, "back-to-back maximize and restore requests", [&] {
        return manager.maximizeChanges.size() == 4 && window.isRestored();
    });
    const auto& maximizeChanges = manager.maximizeChanges;
    assert(maximizeChanges[0].operation == 1 && maximizeChanges[1].operation == 1);
    assert(maximizeChanges[2].operation == 0 && maximizeChanges[3].operation == 0);
    assert(maximizeChanges[0].flag != maximizeChanges[1].flag);
    assert(maximizeChanges[2].flag != maximizeChanges[3].flag);
    assert(manager.activationRequests == oldActivations);

    // Exercise both an EWMH window manager and one that only reacts to the ICCCM map request.
    for (const bool honorActivation : {true, false})
    {
        manager.honorActivation = honorActivation;
        const unsigned oldIconifies = manager.iconifyRequests;
        const unsigned previousActivations = manager.activationRequests;
        assert(window.minimize());
        assert(window.restore());
        waitFor(app, manager, "back-to-back minimize and restore requests", [&] {
            return manager.iconifyRequests == oldIconifies + 1
                && manager.activationRequests == previousActivations + 1
                && !manager.iconified && window.isRestored();
        });
    }

    // The server has deiconified the window. The app has yet to dispatch that notification.
    checkTransition(app, manager, window, "minimize before a delayed ICCCM restore", State::Minimized, [&] {
        assert(window.minimize());
    });
    manager.setIconifiedExternally(false);
    assert(window.isMinimized());
    const unsigned staleIconifies = manager.iconifyRequests;
    assert(window.minimize());
    assert(window.restore());
    waitFor(app, manager, "restore after a new iconify with cached minimized state", [&] {
        return manager.iconifyRequests == staleIconifies + 1 && !manager.iconified && window.isRestored();
    });

    checkTransition(app, manager, window, "minimize before duplicate iconify", State::Minimized, [&] {
        assert(window.minimize());
    });
    const unsigned duplicateIconifies = manager.iconifyRequests;
    assert(window.minimize());
    assert(window.restore());
    assert(window.restore());
    waitFor(app, manager, "restore after an ignored duplicate iconify", [&] {
        return manager.iconifyRequests == duplicateIconifies + 1 && !manager.iconified && window.isRestored();
    });
    checkTransition(app, manager, window, "window manager minimizes after completed restore", State::Minimized, [&] {
        manager.setIconifiedExternally(true);
    });
    assert(!manager.isMapped());
    checkTransition(app, manager, window, "restore after window manager minimize", State::Restored, [&] {
        assert(window.restore());
    });

    checkTransition(app, manager, window, "window manager fullscreen", State::Fullscreen, [&] {
        manager.setFullscreenExternally(true);
    });
    checkTransition(app, manager, window, "window manager restore", State::Restored, [&] {
        manager.setFullscreenExternally(false);
    });
#endif

    window.close();
}
