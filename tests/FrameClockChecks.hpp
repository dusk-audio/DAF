// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#pragma once

#include "dgl/Application.hpp"
#include "dgl/Window.hpp"

#include <atomic>
// A release build checks as well.
#undef NDEBUG
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <thread>

#ifdef _WIN32
# include <windows.h>
#endif

// Whether the frames of about a second come at the rate that is reported with them.
static bool measureFrameCadence(DGL_NAMESPACE::Application& app)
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
    assert(window.setFrameCallback(sample));

    // Let each native frame wake the normal event loop. Polling with sleep_for
    // can wait nearly an entire refresh on Windows, delaying the next request.
    const auto watchdog = app.addTimer(4000, [&] { app.quit(); });
    assert(watchdog != 0);
    app.exec();
    assert(app.removeTimer(watchdog));

    const double elapsed = last - first;
    if (elapsed < measurementSeconds)
        std::fprintf(stderr, "Frame pacing timed out after %u callbacks across %.3f seconds. Is the screen locked?\n",
                     frames, elapsed);
    assert(elapsed >= measurementSeconds);

    // Only a display that is not real may have no refresh rate, Xvfb's for one. Frames then come at 60 Hz.
   #if !defined(_WIN32)
    assert(refreshRate > 0.0 || app.getWindowSystem() == DGL_NAMESPACE::Application::kWindowSystemX11);
   #endif
    const double expected = refreshRate > 0.0 ? refreshRate : 60.0;
    const double measured = (frames - 1) / elapsed;
    std::fprintf(stderr, "Frame pacing measured %.1f Hz with %.1f Hz reported\n", measured, refreshRate);
    return std::abs(measured - expected) <= expected * 0.30;
}

static void checkFrameCadence(DGL_NAMESPACE::Application& app)
{
    // Other programs can hold up a busy machine for a while, but not every time.
    bool paced = false;
    for (int attempt = 0; attempt < 3 && !paced; ++attempt)
        paced = measureFrameCadence(app);
    assert(paced);
}

#ifdef _WIN32
// A window that another one hides entirely gets no frames, and nobody tells it when that ends: the
// callbacks have to come back by themselves, to an event loop that is asleep.
static void checkCoveredWindow(DGL_NAMESPACE::Application& app)
{
    using Clock = std::chrono::steady_clock;
    using std::chrono::milliseconds;
    using std::chrono::seconds;

    DGL_NAMESPACE::Window window(app);
    window.setSize(160, 120);
    window.show();
    const HWND hwnd = reinterpret_cast<HWND>(window.getNativeWindowHandle());
    assert(SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE));

    unsigned frames = 0;
    std::atomic<bool> covered(false), uncover(false), uncovered(false);
    bool resumed = false;
    assert(window.setFrameCallback([&](double, double) {
        ++frames;
        if (uncovered)
        {
            resumed = true;
            app.quit();
        }
    }));
    const auto framesWithin = [&](const milliseconds timeout) {
        const unsigned before = frames;
        const auto deadline = Clock::now() + timeout;
        while (frames == before && Clock::now() < deadline)
        {
            app.idle();
            std::this_thread::sleep_for(milliseconds(1));
        }
        return frames != before;
    };
    assert(framesWithin(seconds(3)));

    RECT bounds;
    assert(GetWindowRect(hwnd, &bounds));
    std::thread other([&] {
        const HWND cover = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP,
                                           bounds.left - 8, bounds.top - 8, bounds.right - bounds.left + 16,
                                           bounds.bottom - bounds.top + 16, nullptr, nullptr, nullptr, nullptr);
        assert(cover != nullptr);
        ShowWindow(cover, SW_SHOWNOACTIVATE);
        covered = true;
        const auto pumpUntil = [](const std::function<bool()>& done) {
            while (!done())
            {
                MSG message;
                while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
                    DispatchMessageW(&message);
                std::this_thread::sleep_for(milliseconds(5));
            }
        };
        pumpUntil([&] { return uncover.load(); });
        const auto asleep = Clock::now() + milliseconds(300);
        pumpUntil([&] { return Clock::now() >= asleep; });
        DestroyWindow(cover);
        uncovered = true;
    });
    while (!covered)
        std::this_thread::sleep_for(milliseconds(1));

    const auto deadline = Clock::now() + seconds(3);
    bool stopped = false;
    while (!stopped && Clock::now() < deadline)
        stopped = !framesWithin(milliseconds(300));
    // Frames that only come more slowly do not stop.
    stopped = stopped && !framesWithin(milliseconds(700));

    const auto watchdog = app.addTimer(4000, [&] { app.quit(); });
    uncover = true;
    app.exec();
    other.join();
    assert(app.removeTimer(watchdog));
    assert(stopped);
    assert(resumed);
    window.close();
}
#endif

static void checkFrameCallbacks(DGL_NAMESPACE::Application& app)
{
    checkFrameCadence(app);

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
   #ifdef _WIN32
    checkCoveredWindow(app);
   #endif
}
