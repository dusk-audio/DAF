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

// pugl-extra/wayland.c, included by this unity build, calls memfd_create() and
// mkostemp(), which glibc only declares under _GNU_SOURCE. g++ and clang++ pass -D_GNU_SOURCE for
// C++ on Linux themselves, but that is a driver default rather than a guarantee, and the define has
// to be in place before the first system header of the translation unit, hence here.
#if defined(__linux__) && !defined(_GNU_SOURCE)
# define _GNU_SOURCE
#endif

#include "pugl.hpp"

#if defined(DGL_USING_X11) || defined(DGL_USING_WAYLAND) || defined(DAF_OS_WINDOWS)
# include "pugl-extra/HandCursors.h"
#endif

// --------------------------------------------------------------------------------------------------------------------
// include base headers

#ifdef DGL_CAIRO
# include <cairo.h>
#endif
#ifdef DGL_OPENGL
# include "../OpenGL-include.hpp"
#endif
#ifdef DGL_VULKAN
# include <vulkan/vulkan_core.h>
#endif

/* we will include all header files used in pugl in their C++ friendly form, then pugl stuff in custom namespace */
#include <cassert>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <utility>
#include <vector>
#include <ctime>

#if defined(DAF_OS_LINUX) || defined(DAF_OS_MAC)
# include <csignal>
#endif

#if defined(DGL_USING_X11) || defined(DGL_USING_WAYLAND)
# include <climits>
# include <clocale>
# include <poll.h>
#endif

#if defined(DAF_OS_HAIKU)
# include <Application.h>
# include <Window.h>
# ifdef DGL_OPENGL
#  include <GL/gl.h>
#  include <opengl/GLView.h>
# endif
#elif defined(DAF_OS_MAC)
# import <Cocoa/Cocoa.h>
# include <dlfcn.h>
# include <mach/mach_time.h>
# ifdef DGL_CAIRO
#  include <cairo-quartz.h>
# endif
# ifdef DGL_VULKAN
#  import <QuartzCore/CAMetalLayer.h>
#  include <vulkan/vulkan_macos.h>
# endif
#elif defined(DAF_OS_WASM)
# include <emscripten/emscripten.h>
# include <emscripten/html5.h>
# ifdef DGL_OPENGL
#  include <EGL/egl.h>
# endif
#elif defined(DAF_OS_WINDOWS)
# include <system_error>
# include <thread>
# include <wctype.h>
# include <winsock2.h>
# include <windows.h>
# include <windowsx.h>
# include <dxgi.h>
# include <ole2.h>
# include <shellapi.h>
# include <shlobj.h>
# ifdef DGL_CAIRO
#  include <cairo-win32.h>
# endif
# ifdef DGL_OPENGL
#  include <GL/gl.h>
# endif
# ifdef DGL_VULKAN
#  include <vulkan/vulkan.h>
#  include <vulkan/vulkan_win32.h>
# endif
#endif

// DGL_USING_X11 and DGL_USING_WAYLAND come from pugl.hpp, which sets one of them for a single-backend
// build and both for a runtime-backend one. Each block below holds the system headers of one backend.
#if defined(DGL_USING_X11)
# include <dlfcn.h>
# include <errno.h>
# include <fcntl.h>
# include <limits.h>
# include <unistd.h>
# include <sys/select.h>
// # include <sys/time.h>
# include <X11/X.h>
# include <X11/XKBlib.h>
# include <X11/Xatom.h>
# include <X11/Xlib.h>
# include <X11/Xresource.h>
# include <X11/Xutil.h>
# include <X11/keysym.h>
# include <X11/cursorfont.h>
# include <sys/stat.h>
# ifdef HAVE_XCURSOR
#  include <X11/Xcursor/Xcursor.h>
// #  include <X11/cursorfont.h>
# endif
# ifdef HAVE_XRANDR
#  include <X11/extensions/Xrandr.h>
# endif
# ifdef HAVE_XSYNC
#  include <X11/extensions/sync.h>
#  include <X11/extensions/syncconst.h>
# endif
# ifdef DGL_CAIRO
#  include <cairo-xlib.h>
# endif
# ifdef DGL_OPENGL
#  include <GL/glx.h>
# endif
# ifdef DGL_VULKAN
#  include <vulkan/vulkan_xlib.h>
# endif
#endif

#if defined(DGL_USING_WAYLAND)
# include <dlfcn.h>
# include <errno.h>
# include <fcntl.h>
# include <limits.h>
# include <poll.h>
# include <unistd.h>
# include <sys/mman.h>
# include <sys/select.h>
# ifdef __linux__
#  include <sys/timerfd.h>
# endif
// A DGL_BACKEND=both build does not link the Wayland libraries: their functions are reached through
// accessors that wayland-loader.hpp fills when Wayland is first tried, see wayland-loader-names.h, and
// the core protocol is vendored in place of libwayland-client's interface objects.
//
// Those objects carry the names libwayland-client exports, so they must not be exported themselves, in a
// debug build without -fvisibility=hidden included: from a plugin loaded RTLD_GLOBAL ahead of the
// library, they would take the place of the library's own, which would point into the plugin once it
// is unloaded. The pragma marks their declarations and definitions hidden. The types must not be hidden
// along with them, or every structure holding a pointer to one would warn, so they are declared ahead of
// it: wayland-client-core.h has the general ones, and these are the protocol's own objects.
# ifdef DGL_RUNTIME_BACKEND
#  include "pugl-extra/wayland-loader-names.h"
#  include <wayland-client-core.h>
struct wl_buffer;
struct wl_callback;
struct wl_compositor;
struct wl_data_device;
struct wl_data_device_manager;
struct wl_data_offer;
struct wl_data_source;
struct wl_fixes;
struct wl_keyboard;
struct wl_output;
struct wl_pointer;
struct wl_region;
struct wl_registry;
struct wl_seat;
struct wl_shell;
struct wl_shell_surface;
struct wl_shm;
struct wl_shm_pool;
struct wl_subcompositor;
struct wl_subsurface;
struct wl_surface;
struct wl_touch;
#  pragma GCC visibility push(hidden)
#  include "pugl-extra/wayland-protocols/wayland-client-protocol.h"
#  pragma GCC visibility pop
# endif
# include <wayland-client.h>
# include <wayland-cursor.h>
// Newer xkbcommon headers mark each declaration visibility("default") themselves, which would leave
// the accessors exported, see wayland-loader.hpp.
# ifdef DGL_RUNTIME_BACKEND
#  define visibility(name) visibility("hidden")
# endif
# include <xkbcommon/xkbcommon.h>
# include <xkbcommon/xkbcommon-compose.h>
# include <xkbcommon/xkbcommon-keysyms.h>
# ifdef DGL_RUNTIME_BACKEND
#  undef visibility
# endif
/* Wayland protocol bindings, pre-generated and vendored so that neither wayland-scanner nor the
   wayland-protocols data package is needed to build. See pugl-extra/wayland-protocols/README.

   The marshalling code has to stay at global scope with C linkage: it declares the wl_*_interface
   symbols that libwayland-client exports, and defines the xdg, zxdg and wp ones it needs itself.
   Pulling it into the DGL namespace would declare a second, namespaced set of the former that could
   never resolve at link time.

   It is also included *before* the matching client headers on purpose: the generated code declares
   the interfaces it defines, and seeing a later `extern` declaration from the client header first
   would make those definitions extern too.

   What the generated code does *not* do is give those definitions hidden visibility.  wayland-
   scanner emits its own forward declarations without WL_PRIVATE, so by the time the attribute
   appears on the definition it is too late to apply and the compiler ignores it -- which is exactly
   the warning that -Wattributes is silenced for here.  The enclosing extern "C" block keeps the
   linkage external as well, so nothing in this file stops a symbol from being exported.

   Isolation from a host that links its own copy of the same protocol therefore comes entirely from
   the build's global -fvisibility=hidden (see Makefile.base.mk), which release builds set.  DEBUG
   builds do not, so a debug plugin loaded into a host that also uses xdg-shell can have its
   xdg_*_interface symbols interposed by the host's copies. The layouts are generated from the same
   protocol XML, so in practice this is benign, but it is worth knowing when debugging one. The
   visibility pragmas hide the core protocol in a DGL_BACKEND=both build, and text-input and the icon
   protocol in every build. */
# if defined(__GNUC__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wattributes"
# endif
extern "C" {
# ifdef DGL_RUNTIME_BACKEND
#  pragma GCC visibility push(hidden)
#  include "pugl-extra/wayland-protocols/wayland-protocol.c"
#  pragma GCC visibility pop
# endif
# include "pugl-extra/wayland-protocols/xdg-activation-v1-protocol.c"
# include "pugl-extra/wayland-protocols/xdg-shell-protocol.c"
# include "pugl-extra/wayland-protocols/xdg-decoration-unstable-v1-protocol.c"
# include "pugl-extra/wayland-protocols/viewporter-protocol.c"
# include "pugl-extra/wayland-protocols/fractional-scale-v1-protocol.c"
# include "pugl-extra/wayland-protocols/xdg-foreign-unstable-v2-protocol.c"
/* These two also redeclare wl_seat_interface, wl_surface_interface and wl_buffer_interface. The
   Wayland-only build imports those from libwayland-client, so hide only the new symbols. */
# pragma GCC visibility push(hidden)
extern const struct wl_interface zwp_text_input_v3_interface;
extern const struct wl_interface zwp_text_input_manager_v3_interface;
extern const struct wl_interface xdg_toplevel_icon_v1_interface;
extern const struct wl_interface xdg_toplevel_icon_manager_v1_interface;
# pragma GCC visibility pop
# include "pugl-extra/wayland-protocols/text-input-unstable-v3-protocol.c"
# include "pugl-extra/wayland-protocols/xdg-toplevel-icon-v1-protocol.c"
}
# if defined(__GNUC__)
#  pragma GCC diagnostic pop
# endif
# include "pugl-extra/wayland-protocols/xdg-activation-v1-client-protocol.h"
# include "pugl-extra/wayland-protocols/xdg-shell-client-protocol.h"
# include "pugl-extra/wayland-protocols/xdg-decoration-unstable-v1-client-protocol.h"
# include "pugl-extra/wayland-protocols/viewporter-client-protocol.h"
# include "pugl-extra/wayland-protocols/fractional-scale-v1-client-protocol.h"
# include "pugl-extra/wayland-protocols/xdg-foreign-unstable-v2-client-protocol.h"
# include "pugl-extra/wayland-protocols/text-input-unstable-v3-client-protocol.h"
# include "pugl-extra/wayland-protocols/xdg-toplevel-icon-v1-client-protocol.h"
# ifdef DGL_CAIRO
#  include <cairo.h>
# endif
# ifdef DGL_OPENGL
#  include <EGL/egl.h>
#  include <EGL/eglext.h>
#  include <wayland-egl.h>
# endif
# ifdef DGL_RUNTIME_BACKEND
#  include "pugl-extra/wayland-loader.hpp"
# endif
// NOTE: no vulkan/vulkan_wayland.h here on purpose. There is no wayland_vulkan backend to include
// below, so the header would only be dead weight ahead of the diagnostic in the backend arm.
#endif

#ifdef DGL_USE_FILE_BROWSER
# define DGL_FILE_BROWSER_DIALOG_HPP_INCLUDED
# define FILE_BROWSER_DIALOG_DGL_NAMESPACE
# define FILE_BROWSER_DIALOG_NAMESPACE DGL_NAMESPACE
START_NAMESPACE_DGL
# include "../../daf/extra/FileBrowserDialogImpl.hpp"
END_NAMESPACE_DGL
# include "../../daf/extra/FileBrowserDialogImpl.cpp"
#endif

#ifdef DGL_USE_WEB_VIEW
# define DGL_WEB_VIEW_HPP_INCLUDED
# define WEB_VIEW_NAMESPACE DGL_NAMESPACE
# define WEB_VIEW_DGL_NAMESPACE
START_NAMESPACE_DGL
# include "../../daf/extra/WebViewImpl.hpp"
END_NAMESPACE_DGL
# include "../../daf/extra/WebViewImpl.cpp"
#endif

#if defined(DGL_USING_X11) && defined(DGL_X11_WINDOW_ICON_NAME)
extern const ulong* DGL_X11_WINDOW_ICON_NAME;
#endif

#ifndef DAF_OS_MAC
START_NAMESPACE_DGL
#endif

// Receiving file drops, the part the backends share; once, ahead of the passes, see drop-targets.md
#if defined(DGL_USING_X11) || defined(DGL_USING_WAYLAND) || defined(DAF_OS_MAC) || defined(DAF_OS_WINDOWS)
# include "FileDrop.hpp"
#endif

// --------------------------------------------------------------------------------------------------------------------
// pugl and the DGL extensions that reach into it, once per windowing system compiled in

#if defined(DGL_RUNTIME_BACKEND)
# include "pugl-dispatch.hpp"
#else
# if defined(DGL_USING_X11)
#  define DGL_PUGL_X11
# elif defined(DGL_USING_WAYLAND)
#  define DGL_PUGL_WAYLAND
# endif
# include "pugl-platform.hpp"
#endif

// --------------------------------------------------------------------------------------------------------------------
// DGL specific, display configuration

std::vector<DGL_NAMESPACE::PuglDisplayInfo> puglGetDisplays(const PuglWorld* const world)
{
    if (world == nullptr)
        return {};

   #ifdef DGL_RUNTIME_BACKEND
    return puglIsWayland(world) ? pugl_wl::puglPlatformDisplays(asWayland(world))
                               : pugl_x11::puglPlatformDisplays(asX11(world));
   #else
    return puglPlatformDisplays(world);
   #endif
}

uint64_t puglGetDisplayRevision(const PuglWorld* const world) noexcept
{
    if (world == nullptr)
        return 0;

   #ifdef DGL_RUNTIME_BACKEND
    return puglIsWayland(world) ? pugl_wl::puglPlatformDisplayRevision(asWayland(world))
                               : pugl_x11::puglPlatformDisplayRevision(asX11(world));
   #else
    return puglPlatformDisplayRevision(world);
   #endif
}

bool puglSetFrameCallbackEnabled(PuglView* const view, const bool enabled)
{
   #if defined(DGL_RUNTIME_BACKEND)
    return puglIsWayland(view) ? pugl_wl::puglPlatformSetFrameCallback(asWayland(view), enabled)
                               : pugl_x11::puglPlatformSetFrameCallback(asX11(view), enabled);
   #elif defined(DGL_USING_X11) || defined(DGL_USING_WAYLAND) || defined(DAF_OS_MAC) || defined(DAF_OS_WINDOWS)
    return puglPlatformSetFrameCallback(view, enabled);
   #else
    (void)view;
    return !enabled;
   #endif
}

bool puglTakeFrame(PuglView* const view, double& time, double& refreshRate)
{
   #if defined(DGL_RUNTIME_BACKEND)
    return puglIsWayland(view) ? pugl_wl::puglPlatformTakeFrame(asWayland(view), time, refreshRate)
                               : pugl_x11::puglPlatformTakeFrame(asX11(view), time, refreshRate);
   #elif defined(DGL_USING_X11) || defined(DGL_USING_WAYLAND) || defined(DAF_OS_MAC) || defined(DAF_OS_WINDOWS)
    return puglPlatformTakeFrame(view, time, refreshRate);
   #else
    (void)view;
    (void)time;
    (void)refreshRate;
    return false;
   #endif
}

bool puglWakeWorld(const PuglWorld* const world) noexcept
{
    if (world == nullptr)
        return false;

   #if defined(DGL_RUNTIME_BACKEND)
    return puglIsWayland(world) ? pugl_wl::puglPlatformWake(asWayland(world))
                               : pugl_x11::puglPlatformWake(asX11(world));
   #elif defined(DGL_USING_X11) || defined(DGL_USING_WAYLAND) || defined(DAF_OS_MAC) || defined(DAF_OS_WINDOWS)
    return puglPlatformWake(world);
   #else
    return true;
   #endif
}

#if defined(DGL_RUNTIME_BACKEND)
namespace puglUnixWake = pugl_x11;
#elif defined(DGL_USING_X11) || defined(DGL_USING_WAYLAND)
namespace puglUnixWake = DGL_NAMESPACE;
#endif

struct PuglWaker
{
   #if defined(DGL_USING_X11) || defined(DGL_USING_WAYLAND)
    int fds[2];
   #elif defined(DAF_OS_MAC)
    CFRunLoopRef runLoop;
    CFRunLoopSourceRef source;
   #elif defined(DAF_OS_WINDOWS)
    HANDLE event;
   #else
    mutable std::mutex mutex;
    mutable std::condition_variable changed;
    mutable bool woken = false;
   #endif
};

PuglWaker* puglNewWaker()
{
    std::unique_ptr<PuglWaker> waker(new PuglWaker());

   #if defined(DGL_USING_X11) || defined(DGL_USING_WAYLAND)
    if (!puglUnixWake::puglCreateWakePipe(waker->fds))
        return nullptr;
   #elif defined(DAF_OS_MAC)
    CFRunLoopSourceContext context = {};
    context.perform = [](void*) { puglMacWakeDispatched = true; };
    waker->source = CFRunLoopSourceCreate(nullptr, 0, &context);
    if (waker->source == nullptr)
        return nullptr;

    waker->runLoop = CFRunLoopGetCurrent();
    CFRetain(waker->runLoop);
    CFRunLoopAddSource(waker->runLoop, waker->source, kCFRunLoopCommonModes);
   #elif defined(DAF_OS_WINDOWS)
    waker->event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (waker->event == nullptr)
        return nullptr;
   #endif

    return waker.release();
}

void puglFreeWaker(PuglWaker* const waker)
{
    if (waker == nullptr)
        return;

   #if defined(DGL_USING_X11) || defined(DGL_USING_WAYLAND)
    close(waker->fds[0]);
    close(waker->fds[1]);
   #elif defined(DAF_OS_MAC)
    CFRunLoopSourceInvalidate(waker->source);
    CFRelease(waker->source);
    CFRelease(waker->runLoop);
   #elif defined(DAF_OS_WINDOWS)
    CloseHandle(waker->event);
   #endif
    delete waker;
}

bool puglWake(const PuglWaker* const waker) noexcept
{
   #if defined(DGL_USING_X11) || defined(DGL_USING_WAYLAND)
    return puglUnixWake::puglSignalWakePipe(waker->fds[1]);
   #elif defined(DAF_OS_MAC)
    CFRunLoopSourceSignal(waker->source);
    CFRunLoopWakeUp(waker->runLoop);
    return true;
   #elif defined(DAF_OS_WINDOWS)
    return SetEvent(waker->event) != FALSE;
   #else
    const std::lock_guard<std::mutex> lock(waker->mutex);
    waker->woken = true;
    waker->changed.notify_one();
    return true;
   #endif
}

void puglWaitForWorlds(PuglWorld* const* const worlds, const size_t count, PuglWaker* const waker, double timeout)
{
    if ((count == 0 && waker == nullptr) || timeout == 0.0)
        return;

   #if defined(DGL_USING_X11) || defined(DGL_USING_WAYLAND)
    std::vector<pollfd> fds;
    for (size_t i = 0; i < count; ++i)
    {
       #ifdef DGL_RUNTIME_BACKEND
        const double backendTimeout = puglIsWayland(worlds[i])
            ? pugl_wl::puglPlatformCollectWaitFds(asWayland(worlds[i]), fds)
            : pugl_x11::puglPlatformCollectWaitFds(asX11(worlds[i]), fds);
       #else
        const double backendTimeout = puglPlatformCollectWaitFds(worlds[i], fds);
       #endif
        if (backendTimeout >= 0.0 && (timeout < 0.0 || backendTimeout < timeout))
            timeout = backendTimeout;
    }
    if (waker != nullptr)
        fds.push_back({waker->fds[0], POLLIN, 0});
    if (timeout != 0.0)
    {
        const int milliseconds = timeout < 0.0 ? -1
            : static_cast<int>(std::min<double>(INT_MAX, std::ceil(timeout * 1000.0)));
        poll(fds.data(), static_cast<nfds_t>(fds.size()), milliseconds);
    }
    if (waker != nullptr)
        puglUnixWake::puglDrainWakePipe(waker->fds[0]);
   #elif defined(DAF_OS_MAC)
    puglPlatformWait(worlds, count, timeout);
   #elif defined(DAF_OS_WINDOWS)
    puglPlatformWait(waker != nullptr ? waker->event : nullptr, timeout);
   #else
    // These backends do not expose a shared native wait.
    if (count != 0)
    {
        puglUpdate(worlds[0], timeout < 0.0 ? 0.03 : timeout);
        return;
    }

    std::unique_lock<std::mutex> lock(waker->mutex);
    const auto woken = [waker] { return waker->woken; };
    if (timeout < 0.0)
        waker->changed.wait(lock, woken);
    else
        waker->changed.wait_for(lock, std::chrono::duration<double>(timeout), woken);
    waker->woken = false;
   #endif
}

#ifdef DAF_OS_MAC
void puglMacRunLoopOnce()
{
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.0, true);

    NSApplication* const app = puglMacExistingApplication();
    while (NSEvent* const event = [app nextEventMatchingMask:NSEventMaskAny
                                                   untilDate:[NSDate distantPast]
                                                      inMode:NSDefaultRunLoopMode
                                                     dequeue:YES])
        [app sendEvent:event];
}

PuglMacPool::PuglMacPool()
    : pool([NSAutoreleasePool new]) {}

PuglMacPool::~PuglMacPool()
{
    [static_cast<NSAutoreleasePool*>(pool) drain];
}
#endif

void puglSetNativeQuitRequestHandler(PuglWorld* const world, const PuglNativeQuitRequestFunc request,
                                     void* const userData, const bool canDefer)
{
   #if defined(DAF_OS_MAC) || defined(DAF_OS_WINDOWS)
    if (world != nullptr)
        puglPlatformSetNativeQuitRequestHandler(world, request, userData, canDefer);
   #else
    (void)world;
    (void)request;
    (void)userData;
    (void)canDefer;
   #endif
}

bool puglRespondToNativeQuitRequest(PuglWorld* const world, const bool accept)
{
   #ifdef DAF_OS_MAC
    return world != nullptr && puglPlatformRespondToNativeQuitRequest(world, accept);
   #else
    (void)world;
    (void)accept;
    return false;
   #endif
}

// --------------------------------------------------------------------------------------------------------------------
// DGL specific, borrowed Wayland connection

PuglWorld* puglNewWorldWithWaylandDisplay(const PuglWorldType type,
                                        const PuglWorldFlags flags,
                                        void* const display,
                                        void* const inputSeat)
{
    if (display == nullptr)
    {
        d_stderr2("DGL: cannot borrow a null Wayland display");
        return nullptr;
    }

   #ifdef DGL_USING_WAYLAND
    #ifdef DGL_RUNTIME_BACKEND
    if (const char* const failure = dglWaylandLoad())
    {
        d_stderr2("DGL: cannot borrow the Wayland display: %s", failure);
        return nullptr;
    }
    namespace backend = pugl_wl;
    #else
    namespace backend = DGL_NAMESPACE;
    #endif

    struct HostConnection {
        wl_display* display;
        wl_seat* seat;
    } host = {static_cast<wl_display*>(display), static_cast<wl_seat*>(inputSeat)};
    backend::PuglWorld* const world = backend::puglNewWorldWithInit(
        type, flags,
        [](PuglWorldType worldType, PuglWorldFlags, void* context) {
            const auto* const host = static_cast<const HostConnection*>(context);
            return backend::puglWaylandInitWorldInternals(
                host->display, false, worldType, host->seat);
        }, &host);
    #ifdef DGL_RUNTIME_BACKEND
    if (world != nullptr)
        world->system = kPuglWindowSystemWayland;
    #endif
    return world;
   #else
    (void)type;
    (void)flags;
    (void)inputSeat;
    d_stderr2("DGL: this build cannot borrow a Wayland display");
    return nullptr;
   #endif
}

// --------------------------------------------------------------------------------------------------------------------
// DGL specific, host Wayland input

DGL_NAMESPACE::WaylandInput puglGetWaylandInput(PuglWorld* const world)
{
    DGL_NAMESPACE::WaylandInput input = {};
   #ifdef DGL_USING_WAYLAND
    if (world == nullptr)
        return input;
    #ifdef DGL_RUNTIME_BACKEND
    if (world->system != kPuglWindowSystemWayland)
        return input;
    namespace backend = pugl_wl;
    #else
    namespace backend = DGL_NAMESPACE;
    #endif
    auto* const impl = static_cast<backend::PuglWorld*>(world)->impl;
    if (!impl->hostManagedInput)
        return input;
    input.keyboard = &backend::puglWaylandKeyboardListener;
    input.pointer = &backend::puglWaylandPointerListener;
    input.data = impl;
    input.consumed = [](void* data) {
        return static_cast<backend::PuglWorldInternals*>(data)->lastEventConsumed;
    };
    input.hasKeyboardFocus = [](void* data) {
        return static_cast<backend::PuglWorldInternals*>(data)->keyboardFocus != nullptr;
    };
    input.releaseFocus = [](void* data) {
        auto* const impl = static_cast<backend::PuglWorldInternals*>(data);
        impl->selectedView = nullptr;
        backend::puglWaylandUpdateHostFocus(impl);
    };
    input.reset = [](void* data) {
        backend::puglWaylandResetHostInput(static_cast<backend::PuglWorldInternals*>(data));
    };
   #else
    (void)world;
   #endif
    return input;
}

// --------------------------------------------------------------------------------------------------------------------
// DGL specific, foreign Wayland activation

bool puglActivateWaylandSurface(PuglWorld* const world, void* const surface, const char* const token)
{
   #ifdef DGL_USING_WAYLAND
    if (world == nullptr || surface == nullptr || token == nullptr || *token == '\0')
        return false;
    #ifdef DGL_RUNTIME_BACKEND
    if (world->system != kPuglWindowSystemWayland)
        return false;
    namespace backend = pugl_wl;
    #else
    namespace backend = DGL_NAMESPACE;
    #endif
    auto* const impl = static_cast<backend::PuglWorld*>(world)->impl;
    if (impl->activation == nullptr)
        return false;
    xdg_activation_v1_activate(impl->activation, token, static_cast<wl_surface*>(surface));
    int result;
    do {
        result = wl_display_flush(impl->display);
    } while (result < 0 && errno == EINTR);
    return result >= 0 || errno == EAGAIN;
   #else
    (void)world;
    (void)surface;
    (void)token;
    return false;
   #endif
}

// --------------------------------------------------------------------------------------------------------------------
// DGL specific, build-specific drawing prepare

void puglOnDisplayPrepare(PuglView*)
{
  #ifdef DGL_OPENGL
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
   #ifndef DGL_USE_OPENGL3
    glLoadIdentity();
   #endif
  #endif
}

// --------------------------------------------------------------------------------------------------------------------
// DGL specific, build-specific fallback resize

void puglFallbackOnResize(PuglView* const view, const uint width, const uint height)
{
  #ifdef DGL_OPENGL
   #if defined(DGL_USE_OPENGL3)
    glViewport(0, 0, static_cast<GLsizei>(width), static_cast<GLsizei>(height));
   #else
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glViewport(0, 0, static_cast<GLsizei>(width), static_cast<GLsizei>(height));
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, static_cast<GLdouble>(width), static_cast<GLdouble>(height), 0.0, 0.0, 1.0);
    glViewport(0, 0, static_cast<GLsizei>(width), static_cast<GLsizei>(height));
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
   #endif
  #else
    // unused
    (void)view;
    (void)width;
    (void)height;
  #endif
}

#ifndef DAF_OS_MAC
END_NAMESPACE_DGL
#endif
