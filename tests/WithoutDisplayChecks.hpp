// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#ifndef DAF_TEST_WITHOUT_DISPLAY_CHECKS_HPP
#define DAF_TEST_WITHOUT_DISPLAY_CHECKS_HPP

#include "dgl/Display.hpp"
#include "ApplicationLoopChecks.hpp"
#include "ApplicationQuitChecks.hpp"

#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef __linux__
# include <fcntl.h>

// Takes the displays of this environment out of reach for as long as it lives.
class HiddenDisplays
{
public:
    HiddenDisplays()
    {
        for (const char* const name : {"DISPLAY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET", "XDG_RUNTIME_DIR",
                                       "DAF_WINDOW_BACKEND"})
        {
            if (const char* const value = std::getenv(name))
                variables.emplace_back(name, value);
            unsetenv(name);
        }
    }

    ~HiddenDisplays()
    {
        for (const auto& variable : variables)
            setenv(variable.first, variable.second.c_str(), 1);
    }

private:
    std::vector<std::pair<const char*, std::string>> variables;
};

inline unsigned openDescriptors()
{
    unsigned count = 0;
    for (int fd = 0; fd < 1024; ++fd)
        count += fcntl(fd, F_GETFD) != -1;
    return count;
}
#endif

// Once woken, the loop sleeps again until there is more to do. The system can have a lot for it at times, above all in
// a program that has just started, so this waits for a moment that is quiet. A loop that never sleeps runs many
// thousand times in each round.
inline void checkSleepsAfterWake()
{
    using namespace DGL_NAMESPACE;
    Application app(true, Application::kTypeAuto, Application::kWindowSystemNone);
    struct PassCounter : IdleCallback {
        unsigned passes = 0;
        void idleCallback() override { ++passes; }
    } counter;
    app.addIdleCallback(&counter);

    bool sleeps = false;
    unsigned rounds = 0;
    assert(app.post([] {}));
    const uint64_t timer = app.addTimer(200, [&] {
        sleeps = counter.passes < 200;
        if (sleeps || ++rounds == 25)
            return app.quit();
        std::fprintf(stderr, "The loop ran %u times in 200 ms\n", counter.passes);
        counter.passes = 0;
        assert(app.post([] {}));
    });
    app.exec();
    app.removeIdleCallback(&counter);
    assert(sleeps && app.removeTimer(timer));
}

// An application without a display has the same event loop as any other, alone and next to one with a display.
inline void checkApplicationWithoutDisplay()
{
    using DGL_NAMESPACE::Application;
    const Application::WindowSystem none = Application::kWindowSystemNone;

   #ifdef __linux__
    const unsigned descriptors = openDescriptors();
   #endif
    // Only the loop of a program needs waking, and a host runs that of a module.
    for (const bool standalone : {true, false})
    {
        Application app(standalone, Application::kTypeAuto, none);
        assert(app.getWindowSystem() == none && !app.getClassName() && app.getDisplays().empty());

        const double start = app.getTime();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        assert(app.getTime() - start > 0.015 && app.getTime() - start < 10.0);

        unsigned calls = 0;
        assert(app.post([&] { ++calls; }));
        const uint64_t timer = app.addTimer(1, [&] { ++calls; });
        assert(timer && calls == 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        app.idle();
        assert(calls == 2 && app.removeTimer(timer));
    }
   #ifdef __linux__
    assert(openDescriptors() == descriptors);
   #endif

    checkSleepsAfterWake();
    checkApplicationEventLoop(none, none);
    checkApplicationEventLoop(none, Application::kWindowSystemAuto);
    checkApplicationEventLoop(Application::kWindowSystemAuto, none);
    checkApplicationQuitRequests(none);

    // Whichever of the two has its turn first, the other one gives it more to do once that is over.
    {
        Application app(true, Application::kTypeAuto, none), other(true, Application::kTypeAuto, none);
        unsigned served = 0;
        const auto serve = [&] {
            if (++served == 2)
                app.quit();
        };
        assert(app.post([&] { assert(other.post(serve)); }) && other.post([&] { assert(app.post(serve)); }));
        const uint64_t watchdog = app.addTimer(5000, [&] { app.quit(); });
        app.exec();
        assert(served == 2 && app.removeTimer(watchdog));
    }

    // A helper process can come to need a window while its loop runs.
    {
        Application app(true, Application::kTypeAuto, none);
        std::unique_ptr<Application> late;
        std::thread worker;
        const uint64_t watchdog = app.addTimer(5000, [&] { app.quit(); });
        bool served = false;
        assert(app.post([&] {
            late.reset(new Application(true));
            worker = std::thread([&] {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                assert(late->post([&] {
                    served = true;
                    app.quit();
                }));
            });
        }));
        app.exec();
        worker.join();
        assert(served && app.removeTimer(watchdog));
    }

   #ifdef __linux__
    {
        const HiddenDisplays hidden;
        assert(Application(true).getWindowSystem() == none);
        checkApplicationEventLoop();
        checkApplicationQuitRequests();
    }
   #endif
}

#ifdef DGL_WINDOW_HPP_INCLUDED
// A window that cannot open does nothing but end the program that waits for it.
inline void checkWindowWithoutDisplay()
{
    using namespace DGL_NAMESPACE;
    Application other(true, Application::kTypeAuto, Application::kWindowSystemNone);
    Application app(true, Application::kTypeAuto, Application::kWindowSystemNone);
    DGL_NAMESPACE::Window window(app);
    window.setTitle("nowhere");
    window.setResizable(true);
    window.setSize(300, 200);
    window.setGeometryConstraints(100, 100);
    window.focus();
    window.repaint();
    app.idle();
    assert(!app.isQuitting());
    window.show();
    assert(!window.isVisible() && app.isQuitting() && !other.isQuitting());
    app.exec();
    assert(window.getNativeWindowHandle() == 0 && window.getScaleFactor() > 0.0);
    assert(!window.maximize() && !window.setFullscreen(true) && !window.setFrameCallback([](double, double) {}));

    size_t size = 1;
    assert(!window.setClipboard("text/plain", "text", 4) && !window.getClipboard(size) && size == 0);
   #ifdef DGL_USE_FILE_BROWSER
    assert(!window.openFileBrowser({}));
   #endif
   #ifdef DGL_USE_WEB_VIEW
    assert(!window.createWebView("about:blank", {}));
   #endif

    // The handle of a parent makes no difference.
    {
        DGL_NAMESPACE::Window embedded(app, 1, 1.0, true);
        embedded.setSize(200, 100);
        embedded.repaint();
        app.idle();
        assert(!embedded.isVisible() && !embedded.setEmbeddedVisible(true));
    }

    {
        DGL_NAMESPACE::Window dialog(app, window);
        dialog.runAsModal(true);
        assert(!dialog.isVisible());
        dialog.close();
    }
    window.close();
    app.idle();
}
#endif

#endif
