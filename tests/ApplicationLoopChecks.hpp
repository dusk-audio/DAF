// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#ifndef DAF_TEST_APPLICATION_LOOP_CHECKS_HPP
#define DAF_TEST_APPLICATION_LOOP_CHECKS_HPP

#include "dgl/Application.hpp"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <thread>
#include <vector>

inline void checkApplicationEventLoop(
    const DGL_NAMESPACE::Application::WindowSystem primary = DGL_NAMESPACE::Application::kWindowSystemAuto,
    const DGL_NAMESPACE::Application::WindowSystem secondary = DGL_NAMESPACE::Application::kWindowSystemAuto)
{
    using DGL_NAMESPACE::Application;
    using namespace std::chrono;
    {
        Application app(true, Application::kTypeAuto, primary);
        Application peer(true, Application::kTypeAuto, secondary);
        assert(primary == Application::kWindowSystemAuto || app.getWindowSystem() == primary);
        assert(secondary == Application::kWindowSystemAuto || peer.getWindowSystem() == secondary);
        app.idle();
        peer.idle();
        struct IdleCounter : DGL_NAMESPACE::IdleCallback {
            unsigned count = 0;
            void idleCallback() override { ++count; }
        } counter;
        app.addIdleCallback(&counter);

        bool ran = false;
        milliseconds latency(0);
        std::thread worker([&] {
            assert(!app.isMainThread());
            std::this_thread::sleep_for(milliseconds(350));
            const auto postedAt = steady_clock::now();
            assert(peer.post([&, postedAt] {
                assert(peer.isMainThread());
                latency = duration_cast<milliseconds>(steady_clock::now() - postedAt);
                ran = true;
                app.quit();
            }));
        });

       #ifdef __APPLE__
        const std::clock_t cpuStart = std::clock();
       #endif
        app.exec();
        worker.join();
        app.removeIdleCallback(&counter);
        assert(ran && latency < milliseconds(250));
       #ifdef __APPLE__
        // AppKit can wake for its own sources on an otherwise idle desktop. Check that the app
        // spends most of the wait asleep even when these native sources vary between sessions.
        const std::clock_t cpuEnd = std::clock();
        assert(cpuStart != static_cast<std::clock_t>(-1) && cpuEnd != static_cast<std::clock_t>(-1));
        const double cpuSeconds = static_cast<double>(cpuEnd - cpuStart) / CLOCKS_PER_SEC;
        if (cpuSeconds >= 0.15 || counter.count >= 512)
            std::fprintf(stderr, "Cocoa idle wait used %.3f CPU seconds across %u passes\n", cpuSeconds, counter.count);
        assert(cpuSeconds < 0.15 && counter.count < 512);
       #else
        assert(counter.count < 10);
       #endif
    }

    {
        Application app(true, Application::kTypeAuto, primary);
        std::vector<int> order;
        const auto later = app.addTimer(30, [&] {
            order.push_back(2);
            app.quit();
        });
        uint64_t earlier = 0;
        earlier = app.addTimer(10, [&] {
            order.push_back(1);
            assert(app.removeTimer(earlier));
        });
        assert(earlier && later);
        app.exec();
        assert((order == std::vector<int>{1, 2}));
        assert(app.removeTimer(later));
    }

    {
        // A timer keeps its schedule, however long its callback takes, and only misses the ticks during it.
        Application app(true);
        const milliseconds interval(80);
        std::vector<steady_clock::time_point> ticks, returns;
        const auto start = steady_clock::now();
        const auto timer = app.addTimer(static_cast<uint>(interval.count()), [&] {
            ticks.push_back(steady_clock::now());
            std::this_thread::sleep_for(milliseconds(30));
            returns.push_back(steady_clock::now());
            if (ticks.size() == 13)
                app.quit();
        });
        assert(timer);
        const auto adding = steady_clock::now() - start; // Its schedule begins at some time during this.
        app.exec();
        assert(app.removeTimer(timer));

        // No tick is early. A busy computer can delay any of them, but most come when they are due.
        size_t onTime = 0;
        auto earliest = start + interval;
        auto due = earliest;
        for (size_t i = 0; i < ticks.size(); ++i, earliest += interval)
        {
            assert(ticks[i] >= earliest);
            const auto late = ticks[i] - due;
            if (late >= -adding && late < interval / 4 + adding)
                ++onTime;
            due = start + interval * ((returns[i] - start) / interval + 1);
        }
        if (onTime <= ticks.size() / 2)
            std::fprintf(stderr, "Only %d of %d timer ticks were on time\n", static_cast<int>(onTime), static_cast<int>(ticks.size()));
        assert(onTime > ticks.size() / 2);
    }
}

#endif
