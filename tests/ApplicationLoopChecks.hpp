// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#ifndef DAF_TEST_APPLICATION_LOOP_CHECKS_HPP
#define DAF_TEST_APPLICATION_LOOP_CHECKS_HPP

#include "dgl/Application.hpp"

#include <cassert>
#include <chrono>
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

        app.exec();
        worker.join();
        app.removeIdleCallback(&counter);
        assert(ran && latency < milliseconds(250));
        assert(counter.count < 10);
    }

    {
        Application app(true);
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

}

#endif
