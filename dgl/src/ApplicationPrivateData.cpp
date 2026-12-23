/*
 * DISTRHO Plugin Framework (DPF)
 * Copyright (C) 2012-2025 Filipe Coelho <falktx@falktx.com>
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

#include "ApplicationPrivateData.hpp"
#include "../Display.hpp"
#include "../Window.hpp"

#include "pugl.hpp"

#if defined(DAF_OS_LINUX) || defined(DAF_OS_MAC)
# include "ApplicationSignals.hpp"
#endif

#include <algorithm>
#include <ctime>
#include <utility>

START_NAMESPACE_DGL

typedef std::list<DGL_NAMESPACE::Window*>::iterator WindowListIterator;

static d_ThreadHandle getCurrentThreadHandle() noexcept
{
   #ifdef DAF_OS_WINDOWS
    return GetCurrentThreadId();
   #else
    return pthread_self();
   #endif
}

static bool isThisTheMainThread(const d_ThreadHandle mainThreadHandle) noexcept
{
   #ifdef DAF_OS_WINDOWS
    return getCurrentThreadHandle() == mainThreadHandle;
   #else
    return pthread_equal(getCurrentThreadHandle(), mainThreadHandle) != 0;
   #endif
}

thread_local Application::PrivateData* Application::PrivateData::standaloneWorlds = nullptr;

bool Application::isMainThread() const noexcept
{
    return isThisTheMainThread(pData->mainThreadHandle);
}

bool Application::post(std::function<void()> callback)
{
    if (!callback)
        return false;

    const std::lock_guard<std::mutex> lock(pData->postMutex);
    pData->posts.push_back(std::move(callback));
    if (pData->isStandalone && !pData->wake())
    {
        pData->posts.pop_back();
        return false;
    }
    return true;
}

void Application::setQuitRequestCallback(std::function<void()> callback)
{
    DAF_SAFE_ASSERT_RETURN(isMainThread(),);
    pData->quitRequestCallback = callback
        ? std::make_shared<std::function<void()>>(std::move(callback)) : nullptr;
    pData->updateNativeQuitRequestHandler();
}

void Application::requestQuit()
{
    pData->requestQuit();
}

void Application::respondToQuitRequest(const bool accept)
{
    DAF_SAFE_ASSERT_RETURN(isMainThread(),);
    pData->respondToQuitRequest(accept);
}

uint64_t Application::addTimer(const uint intervalInMs, std::function<void()> callback)
{
    DAF_SAFE_ASSERT_RETURN(isMainThread(), 0);
    if (!intervalInMs || !callback || !pData->nextTimer)
        return 0;

    const uint64_t id = pData->nextTimer++;
    const std::chrono::milliseconds interval(intervalInMs);
    pData->timers.push_back(std::make_shared<PrivateData::Timer>(
        PrivateData::Timer{id, interval, PrivateData::Clock::now() + interval,
                           std::move(callback), true, false}));
    if (pData->isStandalone)
        pData->wake();
    return id;
}

bool Application::removeTimer(const uint64_t timer)
{
    DAF_SAFE_ASSERT_RETURN(isMainThread(), false);
    auto& timers = pData->timers;
    const auto found = std::find_if(timers.begin(), timers.end(),
        [timer](const std::shared_ptr<PrivateData::Timer>& entry) {
            return entry->id == timer;
        });
    if (found == timers.end())
        return false;

    (*found)->active = false;
    timers.erase(found);
    return true;
}

// --------------------------------------------------------------------------------------------------------------------

const char* Application::getClassName() const noexcept
{
    return pData->world != nullptr ? puglGetWorldString(pData->world, PUGL_CLASS_NAME) : nullptr;
}

WaylandInput Application::getWaylandInput() const noexcept
{
    return puglGetWaylandInput(pData->world);
}

static Rectangle<int> displayRectangle(const PuglDisplayInfo::Rectangle& rect)
{
    return Rectangle<int>(rect.x, rect.y, rect.width, rect.height);
}

std::vector<DisplayInfo> Application::getDisplays() const
{
    const auto nativeDisplays = puglGetDisplays(pData->world);
    std::vector<DisplayInfo> displays;
    displays.reserve(nativeDisplays.size());
    for (const PuglDisplayInfo& native : nativeDisplays)
    {
        DisplayInfo info;
        info.bounds = displayRectangle(native.bounds);
        info.workArea = displayRectangle(native.workArea);
        info.scaleFactor = native.scaleFactor;
        info.isPrimary = native.isPrimary;
        info.hasPosition = native.hasPosition;
        displays.push_back(info);
    }
    return displays;
}

void Application::setDisplayChangeCallback(std::function<void()> callback)
{
    const bool registered = bool(pData->displayChangeCallback);
    pData->displaySnapshot = callback ? puglGetDisplays(pData->world) : std::vector<PuglDisplayInfo>();
    pData->displayChangeCallback = callback
        ? std::make_shared<std::function<void()>>(std::move(callback))
        : nullptr;
    pData->displayRevision = puglGetDisplayRevision(pData->world);

    if (!registered && pData->displayChangeCallback)
        pData->idleCallbacks.push_back(pData);
    else if (registered && !pData->displayChangeCallback)
        pData->idleCallbacks.remove(pData);
}

bool Application::activateWaylandSurface(void* const surface, const char* const token) noexcept
{
    return puglActivateWaylandSurface(pData->world, surface, token);
}

Application::WindowSystem Application::getWindowSystem() const noexcept
{
    if (pData->world == nullptr)
        return kWindowSystemNone;

   #if defined(DGL_RUNTIME_BACKEND)
    return puglWorldIsX11(pData->world) ? kWindowSystemX11 : kWindowSystemWayland;
   #elif defined(DGL_USING_X11)
    return kWindowSystemX11;
   #elif defined(DGL_USING_WAYLAND)
    return kWindowSystemWayland;
   #else
    return kWindowSystemAuto;
   #endif
}

// --------------------------------------------------------------------------------------------------------------------

// A world on the windowing system the application asked for, see Application::WindowSystem
static PuglWorld* newWorld(const bool standalone, const Application::WindowSystem windowSystem)
{
    if (windowSystem == Application::kWindowSystemNone)
        return nullptr;

    const PuglWorldType type = standalone ? PUGL_PROGRAM : PUGL_MODULE;
    const PuglWorldFlags flags = standalone ? PUGL_WORLD_THREADS : 0;

   #if defined(DGL_RUNTIME_BACKEND)
    if (windowSystem != Application::kWindowSystemAuto)
        return puglNewWorldOnSystem(type, flags, windowSystem == Application::kWindowSystemX11);
   #elif defined(DGL_USING_X11) || defined(DGL_USING_WAYLAND)
   # ifdef DGL_USING_X11
    const Application::WindowSystem missing = Application::kWindowSystemWayland;
   # else
    const Application::WindowSystem missing = Application::kWindowSystemX11;
   # endif
    if (windowSystem == missing)
    {
        d_stderr2("DGL: the application asked for %s, which this build does not have, see DGL_BACKEND",
                  missing == Application::kWindowSystemX11 ? "X11" : "Wayland");
        return nullptr;
    }
   #else
    // a single windowing system, nothing to choose
    (void)windowSystem;
   #endif

    PuglWorld* const world = puglNewWorld(type, flags);
   #ifndef DGL_RUNTIME_BACKEND
    // puglNewWorld says so itself where it has two systems to try
    if (world == nullptr)
        d_stderr2("DGL: no display to open a window on");
   #endif
    return world;
}

// --------------------------------------------------------------------------------------------------------------------

Application::PrivateData::PrivateData(const bool standalone, const Type type, const WindowSystem windowSystem)
    : PrivateData(newWorld(standalone, windowSystem), standalone) {}

Application::PrivateData::PrivateData(const ExternalWaylandDisplay display)
    : PrivateData(puglNewWorldWithWaylandDisplay(PUGL_MODULE, 0, display.display, display.inputSeat), false) {}

Application::PrivateData::PrivateData(PuglWorld* const nativeWorld, const bool standalone)
    : world(nativeWorld),
      isModern(false),
      isStandalone(standalone),
      isStarting(true),
      isQuitting(false),
      isQuittingInNextCycle(false),
      needsRepaint(false),
      visibleWindows(0),
      mainThreadHandle(getCurrentThreadHandle()),
      windows(),
      idleCallbacks()
{
    if (world != nullptr)
    {
       #ifdef __EMSCRIPTEN__
        puglSetWorldString(world, PUGL_CLASS_NAME, "canvas");
       #else
        puglSetWorldString(world, PUGL_CLASS_NAME, DAF_MACRO_AS_STRING(DGL_NAMESPACE));
       #endif
    }
    else if (isStandalone)
    {
        for (PrivateData* entry = standaloneWorlds; entry && !waker; entry = entry->nextStandalone)
            waker = entry->waker;
        if (!waker)
            waker.reset(puglNewWaker(), puglFreeWaker);
    }

    if (isStandalone)
    {
        nextStandalone = standaloneWorlds;
        standaloneWorlds = this;
        updateNativeQuitRequestHandler();
       #if defined(DAF_OS_LINUX) || defined(DAF_OS_MAC)
        applicationSignals().attach(this, [](void* const handle) {
            return static_cast<PrivateData*>(handle)->requestQuit();
        });
       #endif
    }
}

Application::PrivateData::~PrivateData()
{
    *alive = false;
    if (isStandalone)
    {
       #if defined(DAF_OS_LINUX) || defined(DAF_OS_MAC)
        applicationSignals().detach(this);
       #endif
        if (world != nullptr)
            puglSetNativeQuitRequestHandler(world, nullptr, nullptr, false);

        for (PrivateData** entry = &standaloneWorlds; *entry; entry = &(*entry)->nextStandalone)
        {
            if (*entry == this)
            {
                *entry = nextStandalone;
                break;
            }
        }
    }

    DAF_SAFE_ASSERT(isStarting || isQuitting);
    DAF_SAFE_ASSERT(visibleWindows == 0);

    windows.clear();
    idleCallbacks.clear();

    if (world != nullptr)
        puglFreeWorld(world);
}

// --------------------------------------------------------------------------------------------------------------------

void Application::PrivateData::oneWindowShown() noexcept
{
    if (++visibleWindows == 1)
    {
        isQuitting = false;
        isStarting = false;
    }
}

void Application::PrivateData::oneWindowClosed() noexcept
{
    DAF_SAFE_ASSERT_RETURN(visibleWindows != 0,);

    if (--visibleWindows != 0)
        return;

   #ifdef DAF_OS_MAC
    if (macActionCallbacks[static_cast<unsigned>(PuglMacAppAction::Reopen)])
        return;
   #endif
    isQuitting = true;
}

// --------------------------------------------------------------------------------------------------------------------

void Application::PrivateData::idle(const uint timeoutInMs)
{
   #ifdef DAF_OS_MAC
    // The callbacks may call Cocoa, and nothing else drains what that leaves on a standalone's thread.
    const PuglMacPool pool;
   #endif

    const auto running = alive;
    needsTimedIdle = false;
    if (isQuittingInNextCycle.exchange(false))
    {
        quit();
        if (!*running)
            return;
    }

    if (world != nullptr)
    {
        const double timeoutInSeconds = timeoutInMs != 0
                                      ? static_cast<double>(timeoutInMs) / 1000.0
                                      : 0.0;

        puglUpdate(world, timeoutInSeconds);
    }
   #ifdef DAF_OS_MAC
    else if (isStandalone)
        puglMacRunLoopOnce();
   #endif

    if (*running)
        dispatchQuitRequest();
    if (*running)
        triggerIdleCallbacks();
}

bool Application::PrivateData::wake() const noexcept
{
    return world != nullptr ? puglWakeWorld(world) : waker != nullptr && puglWake(waker.get());
}

void Application::PrivateData::exec(const double maximumWait)
{
    if (world == nullptr && waker == nullptr)
        return;

    static thread_local bool dispatching = false;
    DAF_SAFE_ASSERT_RETURN(!dispatching,);
    struct Scope {
        bool& active;
        ~Scope() { active = false; }
    } scope{dispatching};
    dispatching = true;

    const auto running = alive;
    struct Entry {
        PrivateData* app;
        std::shared_ptr<bool> alive;
    };
    std::vector<Entry> apps;
    std::vector<PuglWorld*> worlds;
    while (*running && !isQuitting)
    {
        PrivateData* const previousHead = standaloneWorlds;
        apps.clear();
        apps.push_back({this, running});
        for (PrivateData* entry = standaloneWorlds; entry; entry = entry->nextStandalone)
            if (entry != this)
                apps.push_back({entry, entry->alive});

        for (const Entry& entry : apps)
        {
            if (*entry.alive && !entry.app->isQuitting)
                entry.app->idle(0);
            if (!*running || isQuitting)
                return;
        }

        // Include applications created by a callback in the next dispatch cycle.
        if (standaloneWorlds != previousHead)
            continue;

       #ifdef DAF_OS_WINDOWS
        // This is the only loop of the thread, so that the windows of plug-ins depend on it. What their
        // messages do can concern any application here. One that another thread sends is not in the queue,
        // and can end this loop all the same.
        if (puglWin32DispatchThread() || !*running || isQuitting)
            continue;
       #endif

        double timeout = maximumWait;
        PuglWaker* threadWaker = nullptr;
        worlds.clear();
        for (PrivateData* entry = standaloneWorlds; entry; entry = entry->nextStandalone)
        {
            if (entry->isQuitting)
                continue;

            if (entry->world != nullptr)
                worlds.push_back(entry->world);
            else if (entry->waker != nullptr)
                threadWaker = entry->waker.get();
            const double next = entry->nextDeadline();
            if (next >= 0.0 && (timeout < 0.0 || next < timeout))
                timeout = next;
        }
        puglWaitForWorlds(worlds.data(), worlds.size(), threadWaker, timeout);
    }
}

double Application::PrivateData::nextDeadline() const
{
    if (isQuittingInNextCycle || quitRequestState == QuitRequestState::Queued)
        return 0.0;
    {
        const std::lock_guard<std::mutex> lock(postMutex);
        if (!posts.empty())
            return 0.0;
    }

    const auto now = Clock::now();
    constexpr double timedIdlePeriodSeconds = 0.03;
    double seconds = needsTimedIdle ? timedIdlePeriodSeconds : -1.0;
    for (const auto& timer : timers)
    {
        if (timer->running)
            continue;

        const double delay = std::max(0.0, std::chrono::duration<double>(timer->deadline - now).count());
        if (seconds < 0.0 || delay < seconds)
            seconds = delay;
    }
    return seconds;
}

void Application::PrivateData::dispatchPostedWork()
{
    const auto running = alive;
    size_t count;
    {
        const std::lock_guard<std::mutex> lock(postMutex);
        count = posts.size();
    }

    while (count-- != 0 && *running)
    {
        std::function<void()> callback;
        {
            const std::lock_guard<std::mutex> lock(postMutex);
            if (posts.empty())
                break;

            callback = std::move(posts.front());
            posts.pop_front();
        }
        callback();
    }
}

static std::chrono::steady_clock::time_point nextTimerTick(
    const std::chrono::steady_clock::time_point deadline,
    const std::chrono::steady_clock::time_point now,
    const std::chrono::milliseconds interval)
{
    return deadline + interval * ((now - deadline) / interval + 1);
}

void Application::PrivateData::dispatchTimers()
{
    const auto running = alive;
    const auto now = Clock::now();
    auto pending = timers;
    std::stable_sort(pending.begin(), pending.end(),
        [](const std::shared_ptr<Timer>& a, const std::shared_ptr<Timer>& b) {
            return a->deadline < b->deadline;
        });
    for (const auto& timer : pending)
    {
        if (!*running)
            return;
        if (!timer->active || timer->running || timer->deadline > now)
            continue;

        struct Scope {
            Timer& timer;
            ~Scope() { timer.running = false; }
        } scope{*timer};
        timer->running = true;
        timer->callback();
        if (timer->active)
            timer->deadline = nextTimerTick(timer->deadline, Clock::now(), timer->interval);
    }
}

void Application::PrivateData::idleCallback()
{
    const uint64_t revision = puglGetDisplayRevision(world);
    if (displayRevision == revision)
        return;

    displayRevision = revision;
    auto displays = puglGetDisplays(world);
    if (displays == displaySnapshot)
        return;

    displaySnapshot = std::move(displays);
    const auto callback = displayChangeCallback;
    (*callback)();
}

void Application::PrivateData::triggerIdleCallbacks()
{
    const auto running = alive;
    dispatchPostedWork();
    if (*running)
        dispatchTimers();
    if (*running)
        idleCallbacks.trigger();
}

void Application::PrivateData::repaintIfNeeeded()
{
    if (needsRepaint)
    {
        needsRepaint = false;

        for (WindowListIterator it = windows.begin(), ite = windows.end(); it != ite; ++it)
        {
            DGL_NAMESPACE::Window* const window(*it);
            window->repaint();
        }
    }
}

void Application::PrivateData::updateNativeQuitRequestHandler()
{
    if (isStandalone && world != nullptr)
        puglSetNativeQuitRequestHandler(world, [](void* const handle, const bool sessionEnding) {
            PrivateData& app = *static_cast<PrivateData*>(handle);
            if (sessionEnding)
            {
                app.quit();
                return true;
            }
            return app.requestQuit();
        }, this, quitRequestCallback != nullptr);
}

bool Application::PrivateData::requestQuit()
{
    if (isQuitting || isQuittingInNextCycle)
        return false;

    QuitRequestState state = QuitRequestState::Idle;
    if (quitRequestState.compare_exchange_strong(state, QuitRequestState::Queued) && isStandalone)
        wake();
    return !isQuitting && !isQuittingInNextCycle;
}

void Application::PrivateData::dispatchQuitRequest()
{
    QuitRequestState state = QuitRequestState::Queued;
    if (isQuitting || !quitRequestState.compare_exchange_strong(state, QuitRequestState::Pending))
        return;

    const auto callback = quitRequestCallback;
    if (callback)
        (*callback)();
    else
        respondToQuitRequest(true);
}

void Application::PrivateData::respondToQuitRequest(const bool accept)
{
    QuitRequestState state = QuitRequestState::Pending;
    if (!quitRequestState.compare_exchange_strong(state, QuitRequestState::Idle))
        return;

    const auto running = alive;
    const bool handled = world != nullptr && puglRespondToNativeQuitRequest(world, accept);
    if (accept && !handled && *running)
        quit();
}

void Application::PrivateData::quit()
{
    if (! isThisTheMainThread(mainThreadHandle))
    {
        if (!isQuittingInNextCycle.exchange(true))
            wake();
        return;
    }

    if (isQuitting.exchange(true))
        return;

    quitRequestState = QuitRequestState::Idle;
    const auto running = alive;
    if (world != nullptr)
        puglRespondToNativeQuitRequest(world, true);
    if (!*running)
        return;

   #ifndef DAF_TEST_APPLICATION_CPP
    // A window can be gone once it is closed, and another one with it.
    const std::list<DGL_NAMESPACE::Window*> windowsToClose(windows.rbegin(), windows.rend());
    for (DGL_NAMESPACE::Window* const window : windowsToClose)
    {
        if (std::find(windows.begin(), windows.end(), window) != windows.end())
            window->close();
    }
   #endif
}

double Application::PrivateData::getTime() const
{
    return world != nullptr ? puglGetTime(world)
                            : std::chrono::duration<double>(Clock::now() - startTime).count();
}

void Application::PrivateData::setClassName(const char* const name)
{
    DAF_SAFE_ASSERT_RETURN(name != nullptr && name[0] != '\0',);

    if (world != nullptr)
        puglSetWorldString(world, PUGL_CLASS_NAME, name);
}

// --------------------------------------------------------------------------------------------------------------------

END_NAMESPACE_DGL
