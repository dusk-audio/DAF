// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#ifndef DAF_TEST_APPLICATION_QUIT_CHECKS_HPP
#define DAF_TEST_APPLICATION_QUIT_CHECKS_HPP

#include "dgl/Application.hpp"

#include <cassert>
#include <chrono>
#include <thread>

#ifdef _WIN32
# include <windows.h>
#elif defined(__linux__) || defined(__APPLE__)
# include <cerrno>
# include <csignal>
# include <sys/wait.h>
# include <unistd.h>
#endif

#ifdef _WIN32
static BOOL CALLBACK findQuitListener(HWND window, LPARAM context)
{
    wchar_t className[64] = {};
    if (GetClassNameW(window, className, 64) && lstrcmpW(className, L"DAFDisplayNotifications") == 0)
    {
        *reinterpret_cast<HWND*>(context) = window;
        return FALSE;
    }
    return TRUE;
}

static HWND quitListener()
{
    HWND listener = nullptr;
    EnumThreadWindows(GetCurrentThreadId(), findQuitListener, reinterpret_cast<LPARAM>(&listener));
    assert(listener);
    return listener;
}
#endif

inline void checkApplicationQuitRequests(
    const DGL_NAMESPACE::Application::WindowSystem system = DGL_NAMESPACE::Application::kWindowSystemAuto)
{
    using DGL_NAMESPACE::Application;
    {
        Application app(true, Application::kTypeAuto, system);
        unsigned requests = 0;
        app.setQuitRequestCallback([&] {
            assert(app.isMainThread());
            ++requests;
        });

        app.requestQuit();
        app.requestQuit();
        assert(requests == 0);
        app.idle();
        assert(requests == 1 && !app.isQuitting());
        app.requestQuit();
        app.idle();
        assert(requests == 1);
        app.respondToQuitRequest(false);
        assert(!app.isQuitting());

        app.requestQuit();
        app.idle();
        assert(requests == 2 && !app.isQuitting());
        app.respondToQuitRequest(true);
        assert(app.isQuitting());
    }

#ifdef _WIN32
    // Windows asks only a program with a top-level window whether the session may end.
    if (system != Application::kWindowSystemNone)
    {
        Application app(true, Application::kTypeAuto, system);
        const HWND listener = quitListener();
        assert(SendMessageW(listener, WM_QUERYENDSESSION, 0, ENDSESSION_LOGOFF) == TRUE);
        SendMessageW(listener, WM_ENDSESSION, FALSE, ENDSESSION_LOGOFF);
        assert(!app.isQuitting());

        unsigned requests = 0;
        app.setQuitRequestCallback([&] { ++requests; });
        assert(SendMessageW(listener, WM_QUERYENDSESSION, 0, ENDSESSION_CRITICAL) == TRUE);
        assert(SendMessageW(listener, WM_QUERYENDSESSION, 0, ENDSESSION_LOGOFF) == FALSE);
        assert(SendMessageW(listener, WM_QUERYENDSESSION, 0, ENDSESSION_LOGOFF) == FALSE);
        assert(requests == 0);
        app.idle();
        assert(requests == 1 && !app.isQuitting());
        app.respondToQuitRequest(false);
        SendMessageW(listener, WM_ENDSESSION, FALSE, ENDSESSION_LOGOFF);
        assert(!app.isQuitting());
        SendMessageW(listener, WM_ENDSESSION, TRUE, ENDSESSION_CRITICAL);
        assert(app.isQuitting());
        assert(SendMessageW(listener, WM_QUERYENDSESSION, 0, ENDSESSION_LOGOFF) == TRUE);
        assert(requests == 1);
    }
#elif defined(__linux__) || defined(__APPLE__)
    struct PreviousHandlers {
        struct sigaction interrupt = {};
        struct sigaction termination = {};
        ~PreviousHandlers()
        {
            sigaction(SIGINT, &interrupt, nullptr);
            sigaction(SIGTERM, &termination, nullptr);
        }
    } old;
    struct sigaction hostHandler = {};
    sigemptyset(&hostHandler.sa_mask);
    hostHandler.sa_handler = +[](int) {};
    assert(sigaction(SIGINT, &hostHandler, &old.interrupt) == 0);
    assert(sigaction(SIGTERM, &hostHandler, &old.termination) == 0);
    const auto checkHostHandlers = [&] {
        struct sigaction current = {};
        assert(sigaction(SIGINT, nullptr, &current) == 0 && current.sa_handler == hostHandler.sa_handler);
        assert(sigaction(SIGTERM, nullptr, &current) == 0 && current.sa_handler == hostHandler.sa_handler);
    };
    {
        Application plugin(false);
        checkHostHandlers();
    }
    {
        Application app(true, Application::kTypeAuto, system);
        unsigned requests = 0;
        app.setQuitRequestCallback([&] {
            assert(app.isMainThread());
            if (++requests == 1)
            {
                app.respondToQuitRequest(false);
                assert(!app.isQuitting());
                assert(kill(getpid(), SIGTERM) == 0);
            }
            else
                app.respondToQuitRequest(true);
        });

        const pid_t child = fork();
        assert(child >= 0);
        if (child == 0)
        {
            struct sigaction interrupt = {}, termination = {};
            const bool restored = sigaction(SIGINT, nullptr, &interrupt) == 0
                && sigaction(SIGTERM, nullptr, &termination) == 0
                && interrupt.sa_handler == hostHandler.sa_handler
                && termination.sa_handler == hostHandler.sa_handler;
            const bool sent = kill(getpid(), SIGTERM) == 0;
            _exit(restored && sent ? 0 : 1);
        }
        int status = 0;
        pid_t waited;
        do { waited = waitpid(child, &status, 0); }
        while (waited == -1 && errno == EINTR);
        assert(waited == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
        app.idle();
        assert(requests == 0);

        const auto watchdog = app.addTimer(2500, [&] { app.quit(); });
        std::thread worker([] {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            assert(kill(getpid(), SIGINT) == 0);
        });
        app.exec();
        worker.join();
        assert(app.removeTimer(watchdog));
        assert(requests == 2 && app.isQuitting());
    }
    checkHostHandlers();
    {
        Application stopped(true, Application::kTypeAuto, system);
        Application active(true, Application::kTypeAuto, system);
        stopped.quit();

        unsigned requests = 0;
        active.setQuitRequestCallback([&] {
            ++requests;
            assert(active.isMainThread());
            active.respondToQuitRequest(true);
        });
        const auto watchdog = active.addTimer(2500, [&] { active.quit(); });
        assert(kill(getpid(), SIGTERM) == 0);
        active.exec();
        assert(active.removeTimer(watchdog));
        assert(requests == 1 && active.isQuitting());
    }
    checkHostHandlers();
#endif
}

#endif
