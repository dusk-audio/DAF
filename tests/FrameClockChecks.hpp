// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#pragma once

#include "dgl/Application.hpp"
#include "dgl/Window.hpp"

#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <thread>

static bool checkFrameCadence(DGL_NAMESPACE::Application& app, const bool requireRefreshRate)
{
    DGL_NAMESPACE::Window window(app);
    window.setSize(160, 120);
    window.show();

    constexpr double measurementSeconds = 1.0;
    unsigned frames = 0;
    double first = 0.0, last = 0.0, refreshRate = 0.0;
    const auto sample = [&](const double time, const double rate) {
        assert(app.isMainThread());
        assert(time > last && std::isfinite(time));
        assert(rate >= 0.0 && std::isfinite(rate));
        if (frames == 0)
            first = time;
        last = time;
        refreshRate = rate;
        ++frames;
        if (last - first >= measurementSeconds)
            app.quit();
        else
            window.repaint();
    };
    if (!window.setFrameCallback(sample))
    {
        assert(!requireRefreshRate);
        std::puts("Frame pacing unavailable on this display");
        window.close();
        return false;
    }

    // Let each native frame wake the normal event loop. Polling with sleep_for
    // can wait nearly an entire refresh on Windows, delaying the next request.
    const auto watchdog = app.addTimer(4000, [&] { app.quit(); });
    assert(watchdog != 0);
    app.exec();
    assert(app.removeTimer(watchdog));

    const double elapsed = last - first;
    if (elapsed < measurementSeconds)
        std::fprintf(stderr, "Frame pacing timed out after %u callbacks across %.3f seconds\n", frames, elapsed);
    assert(elapsed >= measurementSeconds);
   #ifdef _WIN32
    assert(refreshRate > 0.0);
   #endif
    assert(!requireRefreshRate || refreshRate > 0.0);
    if (refreshRate > 0.0)
    {
        const double measured = (frames - 1) / elapsed;
        std::fprintf(stderr, "Frame pacing measured %.1f Hz with %.1f Hz reported\n", measured, refreshRate);
        assert(std::abs(measured - refreshRate) <= refreshRate * 0.30);
    }
    return true;
}

static void checkFrameCallbacks(DGL_NAMESPACE::Application& app, const bool requireRefreshRate)
{
    if (!checkFrameCadence(app, requireRefreshRate))
        return;

    using Clock = std::chrono::steady_clock;
    using namespace std::chrono;

    DGL_NAMESPACE::Window window(app);
    window.setSize(160, 120);
    window.show();
    unsigned frames = 0;
    const auto pump = [&](const milliseconds timeout, const std::function<bool()>& done) {
        const auto deadline = Clock::now() + timeout;
        do {
            app.idle();
            if (done())
                return;
            std::this_thread::sleep_for(milliseconds(1));
        } while (Clock::now() < deadline);
    };

    assert(window.setFrameCallback([&](double, double) {
        ++frames;
        assert(window.setFrameCallback({}));
    }));
    pump(seconds(2), [&] { return frames >= 1; });
    assert(frames == 1);
    pump(milliseconds(150), [&] { return frames > 1; });
    assert(frames == 1);

    assert(window.setFrameCallback([&](double, double) { ++frames; }));
    pump(seconds(3), [&] { return frames >= 3; });
    assert(frames >= 3);

    window.hide();
    const unsigned beforeHide = frames;
    pump(milliseconds(150), [&] { return frames > beforeHide; });
    assert(frames == beforeHide);

   #ifdef _WIN32
    window.show();
    const double shownAt = app.getTime();
    assert(window.setFrameCallback([&](double time, double) {
        assert(time > shownAt);
        ++frames;
    }));
    pump(seconds(3), [&] { return frames >= beforeHide + 2; });
    assert(frames >= beforeHide + 2);
   #endif

    window.close();
}
