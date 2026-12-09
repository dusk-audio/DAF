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

#ifdef DAF_OS_MAC
# include "pugl.hpp"
# include <utility>
#endif

#if defined(__EMSCRIPTEN__)
# include <emscripten/emscripten.h>
#endif

START_NAMESPACE_DGL

/* define webview start */
#if defined(HAVE_X11) && defined(DAF_OS_LINUX) && defined(DGL_USE_WEB_VIEW)
int daf_webview_start(int argc, char* argv[]);
#endif

// --------------------------------------------------------------------------------------------------------------------
// build config sentinels

#define BUILD_CONFIG_SENTINEL(NAME) \
   DAF_JOIN_MACRO(_, NAME)::DAF_JOIN_MACRO(_, NAME)() noexcept : ok(false) {}

#ifdef DAF_DEBUG
BUILD_CONFIG_SENTINEL(fail_to_link_is_mismatch_daf_debug_on)
#else
BUILD_CONFIG_SENTINEL(fail_to_link_is_mismatch_daf_debug_off)
#endif

#ifdef DGL_USE_FILE_BROWSER
BUILD_CONFIG_SENTINEL(fail_to_link_is_mismatch_dgl_use_file_browser_on)
#else
BUILD_CONFIG_SENTINEL(fail_to_link_is_mismatch_dgl_use_file_browser_off)
#endif

#ifdef DGL_USE_WEB_VIEW
BUILD_CONFIG_SENTINEL(fail_to_link_is_mismatch_dgl_use_web_view_on)
#else
BUILD_CONFIG_SENTINEL(fail_to_link_is_mismatch_dgl_use_web_view_off)
#endif

#ifdef DGL_NO_SHARED_RESOURCES
BUILD_CONFIG_SENTINEL(fail_to_link_is_mismatch_dgl_no_shared_resources_on)
#else
BUILD_CONFIG_SENTINEL(fail_to_link_is_mismatch_dgl_no_shared_resources_off)
#endif

#ifdef DGL_RUNTIME_BACKEND
BUILD_CONFIG_SENTINEL(fail_to_link_is_mismatch_dgl_runtime_backend_on)
#else
BUILD_CONFIG_SENTINEL(fail_to_link_is_mismatch_dgl_runtime_backend_off)
#endif

#undef BUILD_CONFIG_SENTINEL

static inline
bool daf_check_build_status() noexcept
{
   return (
     #ifdef DAF_DEBUG
      fail_to_link_is_mismatch_daf_debug_on.ok &&
     #else
      fail_to_link_is_mismatch_daf_debug_off.ok &&
     #endif
     #ifdef DGL_USE_FILE_BROWSER
      fail_to_link_is_mismatch_dgl_use_file_browser_on.ok &&
     #else
      fail_to_link_is_mismatch_dgl_use_file_browser_off.ok &&
     #endif
     #ifdef DGL_USE_WEB_VIEW
      fail_to_link_is_mismatch_dgl_use_web_view_on.ok &&
     #else
      fail_to_link_is_mismatch_dgl_use_web_view_off.ok &&
     #endif
     #ifdef DGL_NO_SHARED_RESOURCES
      fail_to_link_is_mismatch_dgl_no_shared_resources_on.ok &&
     #else
      fail_to_link_is_mismatch_dgl_no_shared_resources_off.ok &&
     #endif
     #ifdef DGL_RUNTIME_BACKEND
      fail_to_link_is_mismatch_dgl_runtime_backend_on.ok &&
     #else
      fail_to_link_is_mismatch_dgl_runtime_backend_off.ok &&
     #endif
      true
   );
}

static void checkBuildConfiguration()
{
   #ifdef DAF_DEBUG
    fail_to_link_is_mismatch_daf_debug_on.ok = true;
   #else
    fail_to_link_is_mismatch_daf_debug_off.ok = true;
   #endif
   #ifdef DGL_USE_FILE_BROWSER
    fail_to_link_is_mismatch_dgl_use_file_browser_on.ok = true;
   #else
    fail_to_link_is_mismatch_dgl_use_file_browser_off.ok = true;
   #endif
   #ifdef DGL_USE_WEB_VIEW
    fail_to_link_is_mismatch_dgl_use_web_view_on.ok = true;
   #else
    fail_to_link_is_mismatch_dgl_use_web_view_off.ok = true;
   #endif
   #ifdef DGL_NO_SHARED_RESOURCES
    fail_to_link_is_mismatch_dgl_no_shared_resources_on.ok = true;
   #else
    fail_to_link_is_mismatch_dgl_no_shared_resources_off.ok = true;
   #endif
   #ifdef DGL_RUNTIME_BACKEND
    fail_to_link_is_mismatch_dgl_runtime_backend_on.ok = true;
   #else
    fail_to_link_is_mismatch_dgl_runtime_backend_off.ok = true;
   #endif
    DAF_SAFE_ASSERT(daf_check_build_status());
}

// --------------------------------------------------------------------------------------------------------------------

#ifdef __EMSCRIPTEN__
static void app_idle(void* const app)
{
    static_cast<Application*>(app)->idle();
}
#endif

Application::Application(const bool isStandalone, const Type type, const WindowSystem windowSystem)
    : pData(new PrivateData(isStandalone, type, windowSystem))
{
   #ifdef DAF_OS_MAC
    pData->registerMacQuitIdleHandler();
   #endif
    checkBuildConfiguration();
}

Application::Application(int argc, char* argv[], const WindowSystem windowSystem)
    : pData(new PrivateData(true, kTypeAuto, windowSystem))
{
   #if defined(HAVE_X11) && defined(DAF_OS_LINUX) && defined(DGL_USE_WEB_VIEW)
    if (argc >= 2 && std::strcmp(argv[1], "dpf-ld-linux-webview") == 0)
        std::exit(daf_webview_start(argc, argv));
   #elif defined(DAF_OS_MAC)
    pData->registerMacQuitIdleHandler();
    puglMacCollectStartupFiles(pData->world, argc, argv);
   #else
    // unused
    (void)argc;
    (void)argv;
   #endif

    checkBuildConfiguration();
}

Application::Application(const ExternalWaylandDisplay display)
    : pData(new PrivateData(display))
{
    checkBuildConfiguration();
}

Application::~Application()
{
    delete pData;
}

#ifdef DAF_OS_MAC
void Application::PrivateData::registerMacQuitIdleHandler()
{
    if (isStandalone && world != nullptr)
        puglSetMacQuitIdleHandler(world, [](void* const handle) {
            PrivateData* const app = static_cast<PrivateData*>(handle);
            const auto running = app->alive;
            if (app->isQuittingInNextCycle.exchange(false))
                app->quit();
            if (*running)
                app->dispatchQuitRequest();
            if (*running)
                app->triggerIdleCallbacks();
            return *running ? app->nextDeadline() : -1.0;
        }, this);
}

void Application::PrivateData::setMacActionCallback(Application& app, const unsigned action,
                                                    std::function<void()> callback)
{
    static_assert(sizeof(macActionCallbacks) / sizeof(macActionCallbacks[0])
                  == static_cast<unsigned>(PuglMacAppAction::Count), "Cocoa application action count");
    if (!isStandalone || world == nullptr)
        return;

    const bool enabled = bool(callback);
    macActionCallbacks[action] = enabled
        ? std::make_shared<std::function<void()>>(std::move(callback)) : nullptr;
    puglSetMacAppActionHandler(world, static_cast<PuglMacAppAction>(action), enabled
        ? +[](void* const data, const PuglMacAppAction fired) {
            Application& owner = *static_cast<Application*>(data);
            const auto actionCallback = owner.pData->macActionCallbacks[static_cast<unsigned>(fired)];
            owner.post([actionCallback] { (*actionCallback)(); });
        } : nullptr, &app);
}
#endif

void Application::setAboutCallback(std::function<void()> callback)
{
   #ifdef DAF_OS_MAC
    pData->setMacActionCallback(*this, static_cast<unsigned>(PuglMacAppAction::About), std::move(callback));
   #else
    (void)callback;
   #endif
}

void Application::setSettingsCallback(std::function<void()> callback)
{
   #ifdef DAF_OS_MAC
    pData->setMacActionCallback(*this, static_cast<unsigned>(PuglMacAppAction::Settings), std::move(callback));
   #else
    (void)callback;
   #endif
}

void Application::setOpenFilesCallback(std::function<void(const std::vector<std::string>&)> callback)
{
   #ifdef DAF_OS_MAC
    if (!pData->isStandalone || pData->world == nullptr)
        return;

    const bool enabled = bool(callback);
    pData->macOpenFilesCallback = enabled
        ? std::make_shared<std::function<void(const std::vector<std::string>&)>>(std::move(callback)) : nullptr;
    puglSetMacOpenFilesHandler(pData->world, enabled
        ? +[](void* const data, const std::vector<std::string>& files) {
            Application& app = *static_cast<Application*>(data);
            const auto openCallback = app.pData->macOpenFilesCallback;
            app.post([openCallback, files] { (*openCallback)(files); });
        } : nullptr, this);
   #else
    (void)callback;
   #endif
}

void Application::setReopenCallback(std::function<void()> callback)
{
   #ifdef DAF_OS_MAC
    pData->setMacActionCallback(*this, static_cast<unsigned>(PuglMacAppAction::Reopen), std::move(callback));
   #else
    (void)callback;
   #endif
}

void Application::idle()
{
    pData->idle(0);
}

void Application::exec()
{
    DAF_SAFE_ASSERT_RETURN(pData->isStandalone,);

#if defined(__EMSCRIPTEN__)
    emscripten_set_main_loop_arg(app_idle, this, 0, true);
#else
    pData->exec(-1.0);
#endif
}

void Application::exec(const uint idleTimeInMs)
{
    DAF_SAFE_ASSERT_RETURN(pData->isStandalone,);

#if defined(__EMSCRIPTEN__)
    (void)idleTimeInMs;
    emscripten_set_main_loop_arg(app_idle, this, 0, true);
#else
    pData->exec(idleTimeInMs / 1000.0);
#endif
}

void Application::quit()
{
    pData->quit();
}

bool Application::isQuitting() const noexcept
{
    return pData->isQuitting || pData->isQuittingInNextCycle;
}

bool Application::isStandalone() const noexcept
{
    return pData->isStandalone;
}

double Application::getTime() const
{
    return pData->getTime();
}

Application::Type Application::getType() const noexcept
{
    return pData->isModern ? kTypeModern : kTypeClassic;
}

bool Application::setClipboardCallbacks(const ClipboardCallbacks& callbacks) noexcept
{
    if ((callbacks.get == nullptr) != (callbacks.set == nullptr))
        return false;
    pData->clipboardCallbacks = callbacks;
    return true;
}

void Application::addIdleCallback(IdleCallback* const callback)
{
    DAF_SAFE_ASSERT_RETURN(callback != nullptr,)

    pData->idleCallbacks.push_back(callback);
}

void Application::removeIdleCallback(IdleCallback* const callback)
{
    DAF_SAFE_ASSERT_RETURN(callback != nullptr,)

    pData->idleCallbacks.remove(callback);
}

void Application::setClassName(const char* const name)
{
    pData->setClassName(name);
}

// --------------------------------------------------------------------------------------------------------------------

END_NAMESPACE_DGL
