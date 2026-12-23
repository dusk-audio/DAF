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

#ifndef DGL_PUGL_HPP_INCLUDED
#define DGL_PUGL_HPP_INCLUDED

#include "../Base.hpp"
#include "../WaylandInput.hpp"
#include "../WindowIcon.hpp"
#include "PuglDisplayInfo.hpp"

// we will include all header files used in pugl.h in their C++ friendly form, then pugl stuff in custom namespace
#include <cstddef>
#include <string>
#include <vector>
// stdbool.h rather than <cstdbool>, which C++17 deprecates and C++20 removes (libstdc++ warns about it)
#include <stdbool.h>
#ifdef DAF_PROPER_CPP11_SUPPORT
# include <cstdint>
#else
# include <stdint.h>
#endif

// custom attributes
#define PUGL_ATTRIBUTES_H
#define PUGL_BEGIN_DECLS
#define PUGL_END_DECLS
#define PUGL_API
#define PUGL_DISABLE_DEPRECATED

// GCC function attributes
#if defined(__GNUC__) && !defined(__clang__)
 #define PUGL_CONST_FUNC __attribute__((const))
 #define PUGL_MALLOC_FUNC __attribute__((malloc))
#else
 #define PUGL_CONST_FUNC
 #define PUGL_MALLOC_FUNC
#endif

#define PUGL_CONST_API PUGL_CONST_FUNC
#define PUGL_MALLOC_API PUGL_MALLOC_FUNC

// we do our own OpenGL inclusion
#define PUGL_NO_INCLUDE_GL_H
#define PUGL_NO_INCLUDE_GLU_H

#ifndef DAF_OS_MAC
START_NAMESPACE_DGL
#endif

#include "pugl/pugl.h"

std::vector<DGL_NAMESPACE::PuglDisplayInfo> puglGetDisplays(const PuglWorld* world);
uint64_t puglGetDisplayRevision(const PuglWorld* world) noexcept;
bool puglWakeWorld(const PuglWorld* world) noexcept;

// Wakes puglWaitForWorlds on the thread that made it, for applications without a world.
struct PuglWaker;
PuglWaker* puglNewWaker();
void puglFreeWaker(PuglWaker* waker);
bool puglWake(const PuglWaker* waker) noexcept;

// Either the worlds or the waker can be missing.
void puglWaitForWorlds(PuglWorld* const* worlds, size_t count, PuglWaker* waker, double timeout);
bool puglSetFrameCallbackEnabled(PuglView* view, bool enabled);
bool puglTakeFrame(PuglView* view, double& time, double& refreshRate);
void puglSetTextInput(PuglView* view, bool enabled, PuglRect cursor);

// Whether the application accepted or coalesced the native request.
using PuglNativeQuitRequestFunc = bool (*)(void*, bool sessionEnding);
void puglSetNativeQuitRequestHandler(PuglWorld* world, PuglNativeQuitRequestFunc request,
                                     void* userData, bool canDefer);
bool puglRespondToNativeQuitRequest(PuglWorld* world, bool accept);

#ifdef DAF_OS_MAC
enum class PuglMacAppAction { About, Settings, Reopen, Count };
using PuglMacAppActionFunc = void (*)(void*, PuglMacAppAction);
using PuglMacOpenFilesFunc = void (*)(void*, const std::vector<std::string>&);
using PuglMacQuitIdleFunc = double (*)(void*);
void puglSetMacAppActionHandler(PuglWorld* world, PuglMacAppAction action,
                                PuglMacAppActionFunc callback, void* userData);
void puglSetMacOpenFilesHandler(PuglWorld* world, PuglMacOpenFilesFunc callback, void* userData);
void puglSetMacQuitIdleHandler(PuglWorld* world, PuglMacQuitIdleFunc callback, void* userData);
void puglMacCollectStartupFiles(PuglWorld* world, int argc, char* argv[]);
#endif

// --------------------------------------------------------------------------------------------------------------------

// A supplied seat selects host-managed input. The host keeps both proxies alive until world teardown.
PuglWorld* puglNewWorldWithWaylandDisplay(PuglWorldType type, PuglWorldFlags flags, void* display,
                                        void* inputSeat = nullptr);
DGL_NAMESPACE::WaylandInput puglGetWaylandInput(PuglWorld* world);
bool puglActivateWaylandSurface(PuglWorld* world, void* surface, const char* token);

// DGL outgoing file drag, polled by Window outside its rendering callback.
struct PuglFileDrag
{
    virtual ~PuglFileDrag() {}
    virtual bool idle() = 0;
    virtual void cancel() = 0;
};
PuglFileDrag* puglStartFileDrag(PuglView* view, const char* filename);

// DGL specific, whether a realized top-level view receives files dragged onto it from other applications
// The view then gets PUGL_DRAG_ENTER, PUGL_DRAG_MOTION, PUGL_DRAG_LEAVE and PUGL_DROP, see drop-targets.md.
// Accepting fails with PUGL_UNSUPPORTED for an embedded view and wherever drops cannot be received.
PuglStatus puglSetAcceptsFileDrops(PuglView* view, bool accept);

// DGL specific, expose backend enter
bool puglBackendEnter(PuglView* view);

// DGL specific, expose backend leave
bool puglBackendLeave(PuglView* view);

// DGL specific, whether the view's OpenGL context is the one current on the calling thread.
// Backends without such a context, and platforms where it cannot be asked, answer with fallback.
bool puglBackendIsCurrent(PuglView* view, bool fallback);

// DGL specific, assigns backend that matches current DGL build
void puglSetMatchingBackendForCurrentBuild(PuglView* view, bool externalContent = false);
bool puglFocusExternalContent(PuglView* view);

// bring view window into the foreground, aka "raise" window
void puglRaiseWindow(PuglView* view);

// DGL specific, put an embedded view under all of its siblings, still over its parent, or over them all
// PUGL_UNSUPPORTED for a view that is not embedded. On Wayland the view is ordered among the subsurfaces
// its own world made on the same parent, and the order takes effect when the parent is next committed.
PuglStatus puglSetEmbeddedStacking(PuglView* view, bool top);

// DGL specific, set the icon of a realized view, given in square sizes of 1 to 1024 pixels, or none to clear it
// PUGL_UNSUPPORTED for an embedded view, and wherever a window has no icon of its own.
PuglStatus puglSetIcon(PuglView* view, const DGL_NAMESPACE::WindowIcon* sizes, size_t count);

// Apply the minimum, maximum and fixed aspect together, with a zero maximum clearing the limit.
PuglStatus puglSetGeometryConstraints(PuglView* view, uint width, uint height, bool aspect,
                                      uint maximumWidth, uint maximumHeight, bool scaleWithOutput);

// set view as resizable (or not) during runtime
void puglSetResizable(PuglView* view, bool resizable);

// set window size while also changing default
PuglStatus puglSetSizeAndDefault(PuglView* view, uint width, uint height);

// DGL specific, build-specific drawing prepare
void puglOnDisplayPrepare(PuglView* view);

// DGL specific, build-specific fallback resize
void puglFallbackOnResize(PuglView* view, uint width, uint height);

#if defined(DAF_OS_HAIKU)

// nothing here yet

#elif defined(DAF_OS_MAC)

// Explicit style requests can update a target that is still in transition.
PuglStatus puglMacRequestViewStyle(PuglView* view, PuglViewStyleFlags flags, PuglViewStyleFlags requested);

// macOS specific, add another view's window as child
PuglStatus puglMacOSAddChildWindow(PuglView* view, PuglView* child);

// macOS specific, remove another view's window as child
PuglStatus puglMacOSRemoveChildWindow(PuglView* view, PuglView* child);

// macOS specific, center view based on parent coordinates (if there is one)
void puglMacOSShowCentered(PuglView* view);

// macOS specific, serve what is ready on this thread's run loop, as puglUpdate does where there is a world
void puglMacRunLoopOnce();

// macOS specific, an autorelease pool for as long as it lives
class PuglMacPool
{
public:
    PuglMacPool();
    ~PuglMacPool();

private:
    void* const pool;
    PuglMacPool(const PuglMacPool&) = delete;
    PuglMacPool& operator=(const PuglMacPool&) = delete;
};

#elif defined(DAF_OS_WASM)

// nothing here yet

#elif defined(DAF_OS_WINDOWS)

// win32 specific, call ShowWindow with SW_RESTORE
void puglWin32RestoreWindow(PuglView* view);

// win32 specific, set the icon of a realized view from an icon resource of this process's executable
PuglStatus puglWin32SetIconFromExecutable(PuglView* view, uint id);

// win32 specific, center view based on parent coordinates (if there is one)
void puglWin32ShowCentered(PuglView* view);

// win32 specific, dispatch what is queued for this thread, whichever window it is for, and return whether
// there was anything
// For the loop of a program. The thread of a module belongs to its host.
bool puglWin32DispatchThread();

// win32 specific, whether this thread is sending a key some view declined on to its host right now
// A host that hands such a key back through the plugin format (IPlugView::onKeyDown, effEditKeyDown)
// would otherwise offer the UI the key it just declined, and could send it on again.
bool puglWin32IsForwardingKey();

// win32 specific, hand the keyboard focus back to the window that had it before this view took it
// Falls back to the top-level window the view sits in when that window is gone or refuses it.
void puglWin32ReturnFocus(PuglView* view);

// win32 specific, whether a mouse button is held down right now
bool puglWin32IsMouseButtonDown();

// win32 specific, whether the top-level window this view sits in is the active window
bool puglWin32IsInActiveWindow(const PuglView* view);

// On Unix, HAVE_X11 and HAVE_WAYLAND can both be defined: the two sets of development files
// coexist happily and most desktop distributions ship both. The order of the arms below is
// therefore a deliberate policy, not an accident:
//
//   X11 is the primary backend whenever it is present, unless the build asked for both.
//
// The reason is that a plugin UI is not free to pick its own windowing system. Hosts embed plugin
// UIs into their own window, and the only embedding contract that every plugin format has is the
// X11 one; of the formats DAF targets, only CLAP has a Wayland window API at all. Standalone
// builds have no such constraint, but they run perfectly well on a Wayland session through
// XWayland, so there is nothing to gain from splitting the backend choice between plugin and
// standalone builds of the same source tree.
//
// Consequently the Wayland-only arm below is reachable only on a build where X11 is absent entirely
// (no libx11-dev), which is the case this backend exists to serve. The build system mirrors this
// exactly -- see DGL_BACKEND_WAYLAND in Makefile.base.mk and the X11_FOUND branch in
// cmake/DAF-plugin.cmake, both of which refuse to define HAVE_WAYLAND when X11 is in play, unless
// DGL_BACKEND=both asked for it.
//
// DGL_BACKEND=both defines DGL_RUNTIME_BACKEND as well. Both backends are compiled in, each in a
// namespace of its own, and puglNewWorld picks one when it opens the world. Everything below is
// then declared for both, and code that has to differ per backend asks DGL_VIEW_IS_X11 or
// DGL_VIEW_IS_WAYLAND at runtime instead of testing DGL_USING_X11 or DGL_USING_WAYLAND alone.
// See dgl/src/runtime-backend.md and pugl-dispatch.hpp.

#elif defined(DGL_RUNTIME_BACKEND)

#if ! defined(HAVE_X11) || ! defined(HAVE_WAYLAND)
# error "DGL_RUNTIME_BACKEND needs both HAVE_X11 and HAVE_WAYLAND, see DGL_BACKEND=both"
#endif

#define DGL_USING_X11
#define DGL_USING_WAYLAND

// DGL specific, whether a world, or the world a view belongs to, runs on X11 rather than Wayland
// puglNewWorld decides once per world, and every view created in it stays on the same backend.
bool puglWorldIsX11(const PuglWorld* world);
bool puglViewIsX11(const PuglView* view);

// DGL specific, a world on X11 (x11 true) or Wayland, whichever the selection rule would pick
// For an Application that asks for one. Null, with a message saying why, when that system cannot be used.
PuglWorld* puglNewWorldOnSystem(PuglWorldType type, PuglWorldFlags flags, bool x11);

#define DGL_VIEW_IS_X11(view)     puglViewIsX11(view)
#define DGL_VIEW_IS_WAYLAND(view) (! puglViewIsX11(view))

#elif defined(HAVE_X11)

#define DGL_USING_X11
#define DGL_VIEW_IS_X11(view)     true
#define DGL_VIEW_IS_WAYLAND(view) false

#elif defined(HAVE_WAYLAND)

#define DGL_USING_WAYLAND
#define DGL_VIEW_IS_X11(view)     false
#define DGL_VIEW_IS_WAYLAND(view) true

#endif

#ifdef DGL_USING_X11

// X11 specific, update world without triggering exposure events
PuglStatus puglX11UpdateWithoutExposures(PuglWorld* world);

// X11 specific, set the icon that DGL was built with, see X11_WINDOW_ICON_NAME in Makefile.base.mk
void puglX11SetBuildIcon(const PuglView* view);

// X11 specific, set dialog window type
void puglX11SetWindowType(const PuglView* view, bool isStandalone);

// Explicit style requests are made even while earlier requests await a configure.
PuglStatus puglX11RequestViewStyle(PuglView* view, PuglViewStyleFlags flags, PuglViewStyleFlags requested);

// X11 specific, hand a key event no widget used to the window this view is embedded in
// Core X11 delivers a key to the child under the pointer, so without this an embedded UI
// swallows host shortcuts whenever the pointer rests on it.
void puglX11ForwardKeyToParent(const PuglView* view, bool press, bool repeat, uint keycode, uint mods, uint time);

#endif // DGL_USING_X11

#ifdef DGL_USING_WAYLAND

// Wayland specific, update world without triggering exposure events
PuglStatus puglWaylandUpdateWithoutExposures(PuglWorld* world);

// Wayland specific, set the xdg-shell application id
// This is the closest analogue to puglX11SetWindowType: Wayland has no window-type atoms, the
// compositor keys window rules and icon matching off the app id instead.
void puglWaylandSetAppId(PuglView* view, const char* appId);

// Wayland specific, activate a shown view with a copied, single-use launcher token
PuglStatus puglWaylandActivate(PuglView* view, const char* token);

// The host commits the parent after changing a subsurface's logical rectangle.
PuglStatus puglWaylandSetEmbeddedGeometry(PuglView* view, int x, int y, unsigned width, unsigned height);

bool puglWaylandHasServerSideDecorations(const PuglView* view);
PuglStatus puglWaylandBeginInteractiveMove(PuglView* view, uint32_t serial);
PuglStatus puglWaylandBeginInteractiveResize(PuglView* view, unsigned edge, uint32_t serial);
PuglStatus puglWaylandShowWindowMenu(PuglView* view, uint32_t serial, int x, int y);
PuglStatus puglWaylandSetWindowGeometryInsets(PuglView* view, unsigned left, unsigned top,
                                             unsigned right, unsigned bottom);

// Explicit style requests are made even while earlier requests await a configure.
PuglStatus puglWaylandRequestViewStyle(PuglView* view, PuglViewStyleFlags flags, PuglViewStyleFlags mask);

// Wayland specific, get this view's xdg-foreign handle, or null if it has none
// The handle is asked for while realizing and arrives in a later event, so it is null until the
// compositor answers, and stays null on a compositor without xdg-foreign.
const char* puglWaylandGetExportedHandle(const PuglView* view);

#endif // DGL_USING_WAYLAND

// --------------------------------------------------------------------------------------------------------------------

#ifndef DAF_OS_MAC
END_NAMESPACE_DGL
#endif

#endif // DGL_PUGL_HPP_INCLUDED
