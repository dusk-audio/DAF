// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#undef NDEBUG

#include "dgl/Application.hpp"
#include "dgl/Window.hpp"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

#ifdef HAVE_X11
# include <X11/Xatom.h>
# include <X11/Xlib.h>
# include <X11/Xutil.h>
# include <algorithm>
# include <vector>
#endif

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

protected:
    void onWindowStateChanged() override
    {
        reported = state();
        ++notifications;
    }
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

    unsigned maximizeAdds = 0;
    unsigned maximizeRemoves = 0;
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
                    {
                        if (message.data.l[0] == 1)
                            ++maximizeAdds;
                        else if (message.data.l[0] == 0)
                            ++maximizeRemoves;
                    }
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

} // namespace

int main()
{
    Application app(true);
    StateWindow window(app);
    assert(window.getNativeWindowHandle());
    WindowManager manager(window.getNativeWindowHandle());
    window.setResizable(true);
    window.setSize(400, 300);
    window.show();

    Rectangle<int> normal;
    waitFor(app, manager, "the normal window bounds", [&] { return window.getRestoredBounds(normal); });
    assert(window.isRestored());

    checkTransition(app, manager, window, "maximize", State::Maximized, [&] { assert(window.maximize()); });
    Rectangle<int> saved;
    assert(window.getRestoredBounds(saved) && saved == normal);
    checkTransition(app, manager, window, "restore from maximize", State::Restored, [&] { assert(window.restore()); });

    checkTransition(app, manager, window, "fullscreen", State::Fullscreen, [&] { assert(window.setFullscreen(true)); });
    assert(window.getRestoredBounds(saved) && saved == normal);
    checkTransition(app, manager, window, "leave fullscreen", State::Restored, [&] { assert(window.setFullscreen(false)); });

    checkTransition(app, manager, window, "minimize", State::Minimized, [&] { assert(window.minimize()); });
    assert(window.getRestoredBounds(saved) && saved == normal);
    checkTransition(app, manager, window, "restore from minimize", State::Restored, [&] { assert(window.restore()); });

#ifdef HAVE_X11
    // Queue both requests before processing any of the window manager's confirmations.
    const unsigned oldAdds = manager.maximizeAdds;
    const unsigned oldRemoves = manager.maximizeRemoves;
    const unsigned oldActivations = manager.activationRequests;
    assert(window.maximize());
    assert(window.restore());
    waitFor(app, manager, "back-to-back maximize and restore requests", [&] {
        return manager.maximizeAdds == oldAdds + 2 && manager.maximizeRemoves == oldRemoves + 2
            && window.isRestored();
    });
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

    checkTransition(app, manager, window, "window manager fullscreen", State::Fullscreen, [&] {
        manager.setFullscreenExternally(true);
    });
    checkTransition(app, manager, window, "window manager restore", State::Restored, [&] {
        manager.setFullscreenExternally(false);
    });
#endif

    window.close();
}
