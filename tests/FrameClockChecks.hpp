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

static void checkFrameCallbacks(DGL_NAMESPACE::Application& app, const bool requireRefreshRate)
{
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono;

    DGL_NAMESPACE::Window window(app);
    window.setSize(160, 120);
    window.show();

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
        window.repaint();
    };
    if (!window.setFrameCallback(sample))
    {
        assert(!requireRefreshRate);
        std::puts("Frame pacing unavailable on this display");
        window.close();
        return;
    }

    const auto pump = [&](const milliseconds timeout, const std::function<bool()>& done) {
        const auto deadline = Clock::now() + timeout;
        do {
            app.idle();
            if (done())
                return;
            std::this_thread::sleep_for(milliseconds(1));
        } while (Clock::now() < deadline);
    };
    pump(seconds(4), [&] { return last - first >= 1.0; });
    assert(last - first >= 1.0);
    assert(!requireRefreshRate || refreshRate > 0.0);
    if (refreshRate > 0.0)
    {
        const double measured = (frames - 1) / (last - first);
        std::printf("Frame pacing measured %.1f Hz with %.1f Hz reported\n", measured, refreshRate);
        assert(std::abs(measured - refreshRate) <= refreshRate * 0.30);
    }

    const unsigned beforeStop = frames;
    assert(window.setFrameCallback([&](double, double) {
        ++frames;
        assert(window.setFrameCallback({}));
    }));
    pump(seconds(2), [&] { return frames >= beforeStop + 1; });
    assert(frames == beforeStop + 1);
    pump(milliseconds(150), [&] { return frames > beforeStop + 1; });
    assert(frames == beforeStop + 1);

    assert(window.setFrameCallback(sample));
    pump(seconds(3), [&] { return frames >= beforeStop + 3; });
    assert(frames >= beforeStop + 3);

    window.hide();
    const unsigned beforeHide = frames;
    pump(milliseconds(150), [&] { return frames > beforeHide; });
    assert(frames == beforeHide);
    window.close();
}
