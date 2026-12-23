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

// The per-platform half of the pugl unity build, included by pugl.cpp inside the DGL namespace: pugl
// itself for one windowing system, plus the DGL extensions that reach into its internals.
//
// Linux arms test DGL_PUGL_X11 and DGL_PUGL_WAYLAND, which pugl.cpp defines for the backend being
// compiled. A single-backend build includes this file once with one of them defined. A
// runtime-backend build includes it twice, once per backend, each time inside a namespace of its own
// (see pugl-dispatch.hpp), which is why nothing here may assume it is compiled only once.

// --------------------------------------------------------------------------------------------------------------------

#if defined(DAF_OS_HAIKU)
# include "pugl-extra/haiku.cpp"
# include "pugl-extra/haiku_stub.cpp"
# ifdef DGL_OPENGL
#  include "pugl-extra/haiku_gl.cpp"
# endif
#elif defined(DAF_OS_MAC)
# ifndef DAF_MACOS_NAMESPACE_MACRO
#  ifndef DAF_MACOS_NAMESPACE_TIME
#   define DAF_MACOS_NAMESPACE_TIME __apple_build_version__
#  endif
#  define DAF_MACOS_NAMESPACE_MACRO_HELPER(NS, SEP, TIME, INTERFACE) NS ## SEP ## TIME ## SEP ## INTERFACE
#  define DAF_MACOS_NAMESPACE_MACRO(NS, TIME, INTERFACE) DAF_MACOS_NAMESPACE_MACRO_HELPER(NS, _, TIME, INTERFACE)
#  define PuglCairoView      DAF_MACOS_NAMESPACE_MACRO(DGL_NAMESPACE, DAF_MACOS_NAMESPACE_TIME, PuglCairoView)
#  define PuglOpenGLView     DAF_MACOS_NAMESPACE_MACRO(DGL_NAMESPACE, DAF_MACOS_NAMESPACE_TIME, PuglOpenGLView)
#  define PuglStubView       DAF_MACOS_NAMESPACE_MACRO(DGL_NAMESPACE, DAF_MACOS_NAMESPACE_TIME, PuglStubView)
#  define PuglVulkanView     DAF_MACOS_NAMESPACE_MACRO(DGL_NAMESPACE, DAF_MACOS_NAMESPACE_TIME, PuglVulkanView)
#  define PuglWindow         DAF_MACOS_NAMESPACE_MACRO(DGL_NAMESPACE, DAF_MACOS_NAMESPACE_TIME, PuglWindow)
#  define PuglWindowDelegate DAF_MACOS_NAMESPACE_MACRO(DGL_NAMESPACE, DAF_MACOS_NAMESPACE_TIME, PuglWindowDelegate)
#  define PuglApplicationDelegate DAF_MACOS_NAMESPACE_MACRO(DGL_NAMESPACE, DAF_MACOS_NAMESPACE_TIME, PuglApplicationDelegate)
#  define PuglWrapperView    DAF_MACOS_NAMESPACE_MACRO(DGL_NAMESPACE, DAF_MACOS_NAMESPACE_TIME, PuglWrapperView)
# endif
# pragma clang diagnostic push
# pragma clang diagnostic ignored "-Wdeprecated-declarations"
# import "pugl-upstream/src/mac.m"
# include "pugl-extra/DisplaysMac.hpp"
# import "pugl-upstream/src/mac_stub.m"
# ifdef DGL_CAIRO
#  import "pugl-upstream/src/mac_cairo.m"
# endif
# ifdef DGL_OPENGL
#  import "pugl-upstream/src/mac_gl.m"
# endif
# ifdef DGL_VULKAN
#  import "pugl-upstream/src/mac_vulkan.m"
# endif
# pragma clang diagnostic pop
#elif defined(DAF_OS_WASM)
# include "pugl-extra/wasm.c"
# include "pugl-extra/wasm_stub.c"
# ifdef DGL_OPENGL
#  include "pugl-extra/wasm_gl.c"
# endif
#elif defined(DAF_OS_WINDOWS)
# include "pugl-upstream/src/win.c"
# include "pugl-extra/DisplaysWin.hpp"
# include "pugl-upstream/src/win_stub.c"
# ifdef DGL_CAIRO
#  include "pugl-upstream/src/win_cairo.c"
# endif
# ifdef DGL_OPENGL
#  include "pugl-upstream/src/win_gl.c"
# endif
# ifdef DGL_VULKAN
#  include "pugl-upstream/src/win_vulkan.c"
# endif
#elif defined(DGL_PUGL_X11)
# if defined(__GNUC__) && (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 6))
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wsign-conversion"
# endif
// Nothing in DGL reads PUGL_REFRESH_RATE, and the XRRGetScreenInfo query that fills it in on realize
// can make the X server re-probe its outputs, delaying every UI open by up to hundreds of ms.
# define USE_XRANDR 0
# include "pugl-upstream/src/x11.c"
# include "pugl-extra/DisplaysX11.hpp"
# if defined(__GNUC__) && (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 6))
#  pragma GCC diagnostic pop
# endif
# include "pugl-upstream/src/x11_stub.c"
# ifdef DGL_CAIRO
#  include "pugl-upstream/src/x11_cairo.c"
# endif
# ifdef DGL_OPENGL
#  include "pugl-upstream/src/x11_gl.c"
# endif
# ifdef DGL_VULKAN
#  include "pugl-upstream/src/x11_vulkan.c"
# endif
#elif defined(DGL_PUGL_WAYLAND)
# include "pugl-extra/wayland.c"
# include "pugl-extra/DisplaysWayland.hpp"
# include "pugl-extra/wayland_stub.c"
# ifdef DGL_CAIRO
#  include "pugl-extra/wayland_cairo.c"
# endif
# ifdef DGL_OPENGL
#  include "pugl-extra/wayland_gl.c"
# endif
# ifdef DGL_VULKAN
// There is no wayland_vulkan.c, but puglSetMatchingBackendForCurrentBuild below calls
// puglVulkanBackend() whenever DGL_VULKAN is set. Say so here rather than leaving the build to fail
// at link time with an undefined reference. Reachable via the CMake UI_TYPE vulkan option.
#  error "Vulkan is not implemented on the DGL Wayland backend"
# endif
#endif

#include "pugl-upstream/src/common.c"

#if defined(DAF_OS_HAIKU) || defined(DAF_OS_WASM)
static std::vector<DGL_NAMESPACE::PuglDisplayInfo> puglPlatformDisplays(const PuglWorld*)
{
    return {};
}
#endif

static uint64_t puglPlatformDisplayRevision(const PuglWorld* const world) noexcept
{
   #if defined(DAF_OS_HAIKU) || defined(DAF_OS_WASM)
    (void)world;
    return 0;
   #else
    return world->impl->displayRevision;
   #endif
}

#if defined(DAF_OS_HAIKU) || defined(DAF_OS_WASM)
PuglStatus puglSetViewStyle(PuglView*, PuglViewStyleFlags)
{
    return PUGL_UNSUPPORTED;
}
#endif
#include "pugl-upstream/src/internal.c"

// --------------------------------------------------------------------------------------------------------------------
// DGL specific, expose backend enter

bool puglBackendEnter(PuglView* const view)
{
    return view->backend->enter(view, nullptr) == PUGL_SUCCESS;
}

// --------------------------------------------------------------------------------------------------------------------
// DGL specific, expose backend leave

bool puglBackendLeave(PuglView* const view)
{
    return view->backend->leave(view, nullptr) == PUGL_SUCCESS;
}

// --------------------------------------------------------------------------------------------------------------------
// DGL specific, text-input session and candidate rectangle

void puglSetTextInput(PuglView* const view, const bool enabled, const PuglRect cursor)
{
    const PuglRect previous = view->textInputCursor;
    const bool wasEnabled = view->textInputEnabled;
    if (enabled == wasEnabled && cursor.x == previous.x && cursor.y == previous.y
        && cursor.width == previous.width && cursor.height == previous.height)
        return;

    view->textInputCursor = cursor;
    view->textInputEnabled = enabled;
    if (enabled != wasEnabled)
        ++view->textInputGeneration;
   #if defined(DAF_OS_MAC) || defined(DAF_OS_WINDOWS) || defined(DGL_PUGL_X11) || defined(DGL_PUGL_WAYLAND)
    puglPlatformUpdateTextInput(view, wasEnabled);
   #endif
}

// --------------------------------------------------------------------------------------------------------------------
// DGL specific, whether the view's OpenGL context is the one current on the calling thread

bool puglBackendIsCurrent(PuglView* const view, const bool fallback)
{
   #if defined(DGL_OPENGL) && (defined(DAF_OS_MAC) || defined(DAF_OS_WINDOWS) || defined(DGL_PUGL_X11) || defined(DGL_PUGL_WAYLAND))
    if (view == nullptr || view->impl == nullptr)
        return false;
    if (view->backend != puglGlBackend())
        return fallback;

   #if defined(DAF_OS_MAC)
    PuglOpenGLView* const drawView = (PuglOpenGLView*)view->impl->drawView;
    return drawView != nil && [NSOpenGLContext currentContext] == [drawView openGLContext];
   #elif defined(DAF_OS_WINDOWS)
    const PuglWinGlSurface* const surface = static_cast<const PuglWinGlSurface*>(view->impl->surface);
    return surface != nullptr && surface->hglrc != nullptr && wglGetCurrentContext() == surface->hglrc;
   #elif defined(DGL_PUGL_X11)
    const PuglX11GlSurface* const surface = static_cast<const PuglX11GlSurface*>(view->impl->surface);
    return surface != nullptr && surface->ctx != nullptr && glXGetCurrentContext() == surface->ctx;
   #else
    const PuglWaylandGlSurface* const surface = static_cast<const PuglWaylandGlSurface*>(view->impl->surface);
    return surface != nullptr && surface->context != EGL_NO_CONTEXT && eglGetCurrentContext() == surface->context;
   #endif
   #else
    (void)view;
    return fallback;
   #endif
}

// --------------------------------------------------------------------------------------------------------------------
// DGL specific, assigns backend that matches current DGL build

void puglSetMatchingBackendForCurrentBuild(PuglView* const view, const bool externalContent)
{
    if (externalContent)
    {
        puglSetBackend(view, puglStubBackend());
        return;
    }

   #ifdef DGL_CAIRO
    puglSetBackend(view, puglCairoBackend());
   #endif
   #ifdef DGL_OPENGL
    puglSetBackend(view, puglGlBackend());
   #endif
   #ifdef DGL_VULKAN
    puglSetBackend(view, puglVulkanBackend());
   #endif

    if (view->backend != nullptr)
    {
       #if defined(DGL_USE_GLES2)
        puglSetViewHint(view, PUGL_CONTEXT_API, PUGL_OPENGL_ES_API);
        puglSetViewHint(view, PUGL_CONTEXT_PROFILE, PUGL_OPENGL_CORE_PROFILE);
        puglSetViewHint(view, PUGL_CONTEXT_VERSION_MAJOR, 2);
       #elif defined(DGL_USE_GLES3)
        puglSetViewHint(view, PUGL_CONTEXT_API, PUGL_OPENGL_ES_API);
        puglSetViewHint(view, PUGL_CONTEXT_PROFILE, PUGL_OPENGL_CORE_PROFILE);
        puglSetViewHint(view, PUGL_CONTEXT_VERSION_MAJOR, 3);
       #elif defined(DGL_USE_OPENGL3)
        // 3.2, not 3.0: GLX and WGL ignore the profile below 3.2, so asking for 3.0 got a compatibility
        // context everywhere but macOS, and DGL's shaders are GLSL 1.50, which needs 3.2 to begin with
        puglSetViewHint(view, PUGL_CONTEXT_API, PUGL_OPENGL_API);
        puglSetViewHint(view, PUGL_CONTEXT_PROFILE, PUGL_OPENGL_CORE_PROFILE);
        puglSetViewHint(view, PUGL_CONTEXT_VERSION_MAJOR, 3);
        puglSetViewHint(view, PUGL_CONTEXT_VERSION_MINOR, 2);
       #elif defined(DGL_OPENGL)
        puglSetViewHint(view, PUGL_CONTEXT_API, PUGL_OPENGL_API);
        puglSetViewHint(view, PUGL_CONTEXT_PROFILE, PUGL_OPENGL_COMPATIBILITY_PROFILE);
        puglSetViewHint(view, PUGL_CONTEXT_VERSION_MAJOR, 2);
       #endif
    }
    else
    {
        puglSetBackend(view, puglStubBackend());
    }
}

bool puglFocusExternalContent(PuglView* const view)
{
   #ifdef DAF_OS_WINDOWS
    const HWND window = view->impl->hwnd;
    if (IsChild(window, GetFocus()))
        return true;

    for (HWND child = GetWindow(window, GW_CHILD); child != nullptr; child = GetWindow(child, GW_HWNDNEXT))
    {
        if (IsWindowVisible(child) && IsWindowEnabled(child))
        {
            SetFocus(child);
            return GetFocus() == child;
        }
    }
   #elif defined(DAF_OS_MAC)
    PuglWrapperView* const parent = view->impl->wrapperView;
    NSWindow* const window = [parent window];
    NSResponder* const responder = [window firstResponder];
    if (responder != parent && [responder isKindOfClass:[NSView class]]
        && [(NSView*)responder isDescendantOf:parent])
        return true;

    for (NSView* child in [[parent subviews] reverseObjectEnumerator])
    {
        if (child != view->impl->drawView && ![child isHidden] && [window makeFirstResponder:child])
            return true;
    }
   #elif defined(DGL_PUGL_X11)
    Display* const display = view->world->impl->display;
    const Window parent = view->impl->win;
    PuglX11ErrorTrap trap;
    puglX11BeginErrorTrap(&trap, display);

    Window current = None;
    int revert = 0;
    XGetInputFocus(display, &current, &revert);
    bool focused = false;
    while (current != None && current != PointerRoot && current != parent)
    {
        Window root = None, ancestor = None;
        Window* children = nullptr;
        unsigned count = 0;
        if (!XQueryTree(display, current, &root, &ancestor, &children, &count))
            break;
        if (children != nullptr)
            XFree(children);
        focused = ancestor == parent;
        if (focused || ancestor == root)
            break;
        current = ancestor;
    }
    if (!focused)
    {
        Window root = None, ancestor = None;
        Window* children = nullptr;
        unsigned count = 0;
        if (XQueryTree(display, parent, &root, &ancestor, &children, &count))
        {
            while (count != 0)
            {
                const Window child = children[--count];
                XWindowAttributes attrs = {};
                if (XGetWindowAttributes(display, child, &attrs)
                    && attrs.c_class == InputOutput && attrs.map_state == IsViewable)
                {
                    XSetInputFocus(display, child, RevertToPointerRoot, CurrentTime);
                    focused = true;
                    break;
                }
            }
        }
        if (children != nullptr)
            XFree(children);
    }
    return !puglX11EndErrorTrap(&trap) && focused;
   #else
    (void)view;
   #endif

    return false;
}

// --------------------------------------------------------------------------------------------------------------------
// bring view window into the foreground, aka "raise" window

void puglRaiseWindow(PuglView* const view)
{
    // this does the same as puglShow(view, PUGL_SHOW_FORCE_RAISE) + puglShow(view, PUGL_SHOW_RAISE)
   #if defined(DAF_OS_HAIKU)
   #elif defined(DAF_OS_MAC)
    NSWindow* const window = [view->impl->wrapperView window];
    [window orderFrontRegardless];
    [window orderFront:view->impl->wrapperView];
   #elif defined(DAF_OS_WASM)
    // nothing
   #elif defined(DAF_OS_WINDOWS)
    const HWND window = view->impl->hwnd;
    SetForegroundWindow(window);
    if (IsWindow(window))
        SetActiveWindow(window);
   #elif defined(DGL_PUGL_X11)
    XRaiseWindow(view->world->impl->display, view->impl->win);
   #elif defined(DGL_PUGL_WAYLAND)
    // nothing: a Wayland client cannot raise itself, stacking is entirely the compositor's business
   #endif
}

// --------------------------------------------------------------------------------------------------------------------
// DGL specific, put an embedded view under all of its siblings, still over its parent, or over them all

PuglStatus puglSetEmbeddedStacking(PuglView* const view, const bool top)
{
    if (!view->parent)
        return PUGL_UNSUPPORTED;

   #if defined(DAF_OS_HAIKU)
    (void)top;
    return PUGL_UNSUPPORTED;
   #elif defined(DAF_OS_MAC)
    NSView* const child = view->impl->wrapperView;
    NSView* const parent = child != nil ? [child superview] : nil;
    if (parent == nil)
        return PUGL_FAILURE;

    // setSubviews: moves the subviews it keeps rather than removing and adding them again, which would
    // take the view out of the responder chain on the way.
    NSMutableArray* const order = [[parent subviews] mutableCopy];
    [order removeObject:child];
    if (top)
        [order addObject:child];
    else
        [order insertObject:child atIndex:0];
    [parent setSubviews:order];
    [order release];
    return PUGL_SUCCESS;
   #elif defined(DAF_OS_WASM)
    (void)top;
    return PUGL_UNSUPPORTED;
   #elif defined(DAF_OS_WINDOWS)
    if (!view->impl->hwnd)
        return PUGL_FAILURE;

    return SetWindowPos(view->impl->hwnd, top ? HWND_TOP : HWND_BOTTOM, 0, 0, 0, 0,
                        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER)
         ? PUGL_SUCCESS : PUGL_FAILURE;
   #elif defined(DGL_PUGL_X11)
    if (!view->impl->win)
        return PUGL_FAILURE;

    Display* const display = view->world->impl->display;
    if (top)
        XRaiseWindow(display, view->impl->win);
    else
        XLowerWindow(display, view->impl->win);
    XFlush(display);
    return PUGL_SUCCESS;
   #elif defined(DGL_PUGL_WAYLAND)
    return puglWaylandSetEmbeddedStacking(view, top);
   #endif
}

// --------------------------------------------------------------------------------------------------------------------
// DGL specific, set the icon of a realized view, given in square sizes of 1 to 1024 pixels, or none to clear it

#ifdef DAF_OS_WINDOWS
// The window does not own the icons it was given, so the view keeps them until it has others.
static void puglWin32SetIcons(PuglView* const view, const HICON largeIcon, const HICON smallIcon)
{
    PuglInternals* const impl = view->impl;

    SendMessageW(impl->hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(largeIcon));
    SendMessageW(impl->hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(smallIcon));

    puglWinForgetIcons(impl);
    impl->largeIcon = largeIcon;
    impl->smallIcon = smallIcon;
}

// The standard icon sizes, 32 and 16 pixels at a scale of 1. GetSystemMetrics() only knows the main display's.
static int puglWin32IconSize(const PuglView* const view, const int size)
{
    return static_cast<int>(size * (std::max)(1.0, view->impl->scaleFactor) + 0.5);
}

static HICON puglWin32CreateIcon(const DGL_NAMESPACE::WindowIcon& source)
{
    const int width  = static_cast<int>(source.width);
    const int height = static_cast<int>(source.height);

    BITMAPV5HEADER header = {};
    header.bV5Size        = sizeof(header);
    header.bV5Width       = width;
    header.bV5Height      = -height; // the first row is the top one
    header.bV5Planes      = 1;
    header.bV5BitCount    = 32;
    header.bV5Compression = BI_BITFIELDS;
    header.bV5RedMask     = 0x00FF0000;
    header.bV5GreenMask   = 0x0000FF00;
    header.bV5BlueMask    = 0x000000FF;
    header.bV5AlphaMask   = 0xFF000000;

    void* bits = nullptr;
    const HBITMAP color = CreateDIBSection(nullptr, reinterpret_cast<const BITMAPINFO*>(&header), DIB_RGB_COLORS,
                                           &bits, nullptr, 0);
    if (color == nullptr)
        return nullptr;

    uint32_t* target = static_cast<uint32_t*>(bits);
    const uchar* pixel = source.pixels;
    for (size_t i = static_cast<size_t>(source.width) * source.height; i > 0; --i, pixel += 4)
        *target++ = static_cast<uint32_t>(pixel[3]) << 24 | static_cast<uint32_t>(pixel[0]) << 16
                  | static_cast<uint32_t>(pixel[1]) << 8 | pixel[2];

    // Not everything that draws an icon looks at its alpha channel, so it also has a mask, with a bit for each pixel
    // that is transparent. The rows are padded to 16 bits.
    const size_t maskRow = (source.width + 15) / 16 * 2;
    std::vector<uchar> maskBits(maskRow * source.height, 0);
    for (size_t y = 0; y < source.height; ++y)
    {
        for (size_t x = 0; x < source.width; ++x)
        {
            uchar& group = maskBits[y * maskRow + x / 8];
            if (source.pixels[(y * source.width + x) * 4 + 3] == 0)
                group = static_cast<uchar>(group | 0x80 >> (x % 8));
        }
    }
    const HBITMAP mask = CreateBitmap(width, height, 1, 1, maskBits.data());

    ICONINFO info = {};
    info.fIcon    = TRUE;
    info.hbmMask  = mask;
    info.hbmColor = color;
    const HICON icon = mask != nullptr ? CreateIconIndirect(&info) : nullptr;

    if (mask != nullptr)
        DeleteObject(mask);
    DeleteObject(color);
    return icon;
}

// The smallest size that is not smaller than wanted, or else the largest one. Windows scales it.
static const DGL_NAMESPACE::WindowIcon& puglWin32PickIcon(const DGL_NAMESPACE::WindowIcon* const sizes,
                                                         const size_t count, const int wanted)
{
    size_t best = 0;
    for (size_t i = 1; i < count; ++i)
    {
        const bool bestFits = static_cast<int>(sizes[best].width) >= wanted;
        const bool thisFits = static_cast<int>(sizes[i].width) >= wanted;
        if (bestFits != thisFits ? thisFits
                                 : thisFits ? sizes[i].width < sizes[best].width
                                            : sizes[i].width > sizes[best].width)
            best = i;
    }
    return sizes[best];
}

PuglStatus puglWin32SetIconFromExecutable(PuglView* const view, const uint id)
{
    if (view->parent)
        return PUGL_UNSUPPORTED;
    if (!view->impl->hwnd)
        return PUGL_FAILURE;

    const HINSTANCE module = GetModuleHandleW(nullptr);
    const int largeSize = puglWin32IconSize(view, 32);
    const int smallSize = puglWin32IconSize(view, 16);
    const HICON largeIcon = static_cast<HICON>(LoadImageW(module, MAKEINTRESOURCEW(id), IMAGE_ICON,
                                                          largeSize, largeSize, LR_DEFAULTCOLOR));
    const HICON smallIcon = static_cast<HICON>(LoadImageW(module, MAKEINTRESOURCEW(id), IMAGE_ICON,
                                                          smallSize, smallSize, LR_DEFAULTCOLOR));
    if (largeIcon == nullptr && smallIcon == nullptr)
        return PUGL_FAILURE;

    puglWin32SetIcons(view, largeIcon, smallIcon);
    return PUGL_SUCCESS;
}
#endif

PuglStatus puglSetIcon(PuglView* const view, const DGL_NAMESPACE::WindowIcon* const sizes, const size_t count)
{
    if (view->parent)
        return PUGL_UNSUPPORTED;

   #if defined(DAF_OS_WINDOWS)
    if (!view->impl->hwnd)
        return PUGL_FAILURE;

    HICON largeIcon = nullptr;
    HICON smallIcon = nullptr;
    if (count != 0)
    {
        largeIcon = puglWin32CreateIcon(puglWin32PickIcon(sizes, count, puglWin32IconSize(view, 32)));
        smallIcon = puglWin32CreateIcon(puglWin32PickIcon(sizes, count, puglWin32IconSize(view, 16)));
        if (largeIcon == nullptr || smallIcon == nullptr)
        {
            if (largeIcon != nullptr)
                DestroyIcon(largeIcon);
            if (smallIcon != nullptr)
                DestroyIcon(smallIcon);
            return PUGL_FAILURE;
        }
    }
    puglWin32SetIcons(view, largeIcon, smallIcon);
    return PUGL_SUCCESS;
   #elif defined(DGL_PUGL_X11)
    if (!view->impl->win)
        return PUGL_FAILURE;

    Display* const display = view->world->impl->display;
    const Atom property = XInternAtom(display, "_NET_WM_ICON", False);

    // A property has to fit in one request, or the server answers with an error. Every server takes one
    // of 256 KiB, nearly all of them 16 MiB. The largest sizes are the ones to leave out.
    std::vector<const DGL_NAMESPACE::WindowIcon*> order;
    for (size_t i = 0; i < count; ++i)
        order.push_back(&sizes[i]);
    std::sort(order.begin(), order.end(),
              [](const DGL_NAMESPACE::WindowIcon* const a, const DGL_NAMESPACE::WindowIcon* const b) {
                  return a->width < b->width;
              });

    const long extendedLimit = XExtendedMaxRequestSize(display);
    const size_t limit = static_cast<size_t>(extendedLimit != 0 ? extendedLimit : XMaxRequestSize(display)) - 16;

    // Xlib takes 32 bit items as longs, whatever the size of a long is
    std::vector<ulong> data;
    for (size_t i = 0; i < order.size(); ++i)
    {
        const size_t pixels = static_cast<size_t>(order[i]->width) * order[i]->height;
        if (data.size() + 2 + pixels > limit)
            break;

        data.push_back(order[i]->width);
        data.push_back(order[i]->height);
        const uchar* pixel = order[i]->pixels;
        for (size_t p = 0; p < pixels; ++p, pixel += 4)
            data.push_back(static_cast<ulong>(pixel[3]) << 24 | static_cast<ulong>(pixel[0]) << 16
                           | static_cast<ulong>(pixel[1]) << 8 | pixel[2]);
    }

    if (data.empty())
        XDeleteProperty(display, view->impl->win, property);
    else
        XChangeProperty(display, view->impl->win, property, XA_CARDINAL, 32, PropModeReplace,
                        reinterpret_cast<const uchar*>(data.data()), static_cast<int>(data.size()));
    XFlush(display);
    return data.empty() && count != 0 ? PUGL_FAILURE : PUGL_SUCCESS;
   #elif defined(DGL_PUGL_WAYLAND)
    return puglWaylandSetIcon(view, sizes, count);
   #else
    // macOS shows the icon of the application, and the other systems have none
    (void)sizes;
    (void)count;
    return PUGL_UNSUPPORTED;
   #endif
}

// --------------------------------------------------------------------------------------------------------------------
// Apply the minimum, maximum and fixed aspect together

PuglStatus puglSetGeometryConstraints(PuglView* const view, const uint width, const uint height, const bool aspect,
                                      const uint maximumWidth, const uint maximumHeight, const bool scaleWithOutput)
{
   #ifdef DGL_PUGL_WAYLAND
    const bool maximumChanged = view->sizeHints[PUGL_MAX_SIZE].width != maximumWidth
                             || view->sizeHints[PUGL_MAX_SIZE].height != maximumHeight;
    view->impl->geometryHintScale = scaleWithOutput ? view->impl->scale : 0.0;
   #else
    (void)scaleWithOutput;
   #endif
    view->sizeHints[PUGL_MIN_SIZE].width = static_cast<PuglSpan>(width);
    view->sizeHints[PUGL_MIN_SIZE].height = static_cast<PuglSpan>(height);
    view->sizeHints[PUGL_MAX_SIZE].width = static_cast<PuglSpan>(maximumWidth);
    view->sizeHints[PUGL_MAX_SIZE].height = static_cast<PuglSpan>(maximumHeight);

    if (aspect)
    {
        view->sizeHints[PUGL_FIXED_ASPECT].width = static_cast<PuglSpan>(width);
        view->sizeHints[PUGL_FIXED_ASPECT].height = static_cast<PuglSpan>(height);
    }

   #if defined(DAF_OS_HAIKU)
   #elif defined(DAF_OS_MAC)
    if (view->impl->window)
    {
        if (const PuglStatus status = puglUpdateSizeHints(view))
            return status;
    }
   #elif defined(DAF_OS_WASM)
    return puglUpdateSizeHints(view);
   #elif defined(DAF_OS_WINDOWS)
    // nothing
   #elif defined(DGL_PUGL_X11)
    if (view->impl->win)
    {
        if (const PuglStatus status = puglUpdateSizeHints(view))
            return status;

        XFlush(view->world->impl->display);
    }
   #elif defined(DGL_PUGL_WAYLAND)
    // xdg_toplevel has min/max size but no aspect ratio, see puglUpdateSizeHints in wayland.c
    if (view->impl->xdgToplevel)
    {
        if (const PuglStatus status = puglUpdateSizeHints(view))
            return status;

        // The compositor takes the new bounds on the next surface commit.
        if (maximumChanged)
            puglWaylandQueueFullExpose(view);
        wl_display_flush(view->world->impl->display);
    }
   #endif

    return PUGL_SUCCESS;
}

// --------------------------------------------------------------------------------------------------------------------
// set view as resizable (or not) during runtime

void puglSetResizable(PuglView* const view, const bool resizable)
{
    puglSetViewHint(view, PUGL_RESIZABLE, resizable ? PUGL_TRUE : PUGL_FALSE);

   #if defined(DAF_OS_HAIKU)
   #elif defined(DAF_OS_MAC)
    if (PuglWindow* const window = view->impl->window)
    {
        const NSWindowStyleMask style = [window styleMask];
        [window setStyleMask:resizable ? style | NSWindowStyleMaskResizable : style & ~NSWindowStyleMaskResizable];
    }
    // FIXME use [view setAutoresizingMask:NSViewNotSizable] ?
   #elif defined(DAF_OS_WASM)
    puglUpdateSizeHints(view);
   #elif defined(DAF_OS_WINDOWS)
    // Exiting fullscreen rebuilds the normal frame from the resizable hint above.
    if (view->impl->fullscreen)
        return;

    if (const HWND hwnd = view->impl->hwnd)
    {
        const LONG style = GetWindowLong(hwnd, GWL_STYLE);
        const LONG updated = resizable ? style |  (WS_SIZEBOX | WS_MAXIMIZEBOX)
                                       : style & ~(WS_SIZEBOX | WS_MAXIMIZEBOX);
        if (updated != style)
        {
            SetWindowLong(hwnd, GWL_STYLE, updated);
            SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE
                       | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER);
        }
    }
   #elif defined(DGL_PUGL_X11)
    puglUpdateSizeHints(view);
   #elif defined(DGL_PUGL_WAYLAND)
    puglUpdateSizeHints(view);
   #endif
}

// --------------------------------------------------------------------------------------------------------------------
// set window size while also changing default

PuglStatus puglSetSizeAndDefault(PuglView* const view, const uint width, const uint height)
{
    // set default size first
    view->sizeHints[PUGL_DEFAULT_SIZE].width = view->sizeHints[PUGL_CURRENT_SIZE].width = width;
    view->sizeHints[PUGL_DEFAULT_SIZE].height = view->sizeHints[PUGL_CURRENT_SIZE].height = height;

   #if defined(DAF_OS_HAIKU)
   #elif defined(DAF_OS_MAC)
    // matches upstream pugl
    if (view->impl->wrapperView)
    {
        // nothing to do for PUGL_DEFAULT_SIZE hint

        if (const PuglStatus status = puglSetWindowSize(view, width, height))
            return status;
    }
   #elif defined(DAF_OS_WASM)
    if (const PuglStatus status = puglUpdateSizeHints(view))
        return status;

    emscripten_set_canvas_element_size(view->world->strings[PUGL_CLASS_NAME], width, height);
   #elif defined(DAF_OS_WINDOWS)
    // matches upstream pugl, except we re-enter context after resize
    if (view->impl->hwnd)
    {
        // nothing to do for PUGL_DEFAULT_SIZE hint

        if (const PuglStatus status = puglSetWindowSize(view, width, height))
            return status;

        // make sure to return context back to ourselves
        puglBackendEnter(view);
    }
   #elif defined(DGL_PUGL_X11)
    // matches upstream pugl, adds flush at the end
    if (view->impl->win)
    {
        if (const PuglStatus status = puglUpdateSizeHints(view))
            return status;

        if (const PuglStatus status = puglSetWindowSize(view, width, height))
            return status;

        // flush size changes
        XFlush(view->world->impl->display);
    }
   #elif defined(DGL_PUGL_WAYLAND)
    if (view->impl->wlSurface)
    {
        if (const PuglStatus status = puglUpdateSizeHints(view))
            return status;

        if (const PuglStatus status = puglSetWindowSize(view, width, height))
            return status;

        wl_display_flush(view->world->impl->display);
    }
   #endif

    return PUGL_SUCCESS;
}

// --------------------------------------------------------------------------------------------------------------------

#if defined(DAF_OS_HAIKU)

// --------------------------------------------------------------------------------------------------------------------

#elif defined(DAF_OS_MAC)

// --------------------------------------------------------------------------------------------------------------------
// macOS specific, add another view's window as child

PuglStatus
puglMacOSAddChildWindow(PuglView* const view, PuglView* const child)
{
    if (NSWindow* const viewWindow = view->impl->window ? view->impl->window
                                                        : [view->impl->wrapperView window])
    {
        if (NSWindow* const childWindow = child->impl->window ? child->impl->window
                                                              : [child->impl->wrapperView window])
        {
            [viewWindow addChildWindow:childWindow ordered:NSWindowAbove];
            return PUGL_SUCCESS;
        }
    }

    return PUGL_FAILURE;
}

// --------------------------------------------------------------------------------------------------------------------
// macOS specific, remove another view's window as child

PuglStatus
puglMacOSRemoveChildWindow(PuglView* const view, PuglView* const child)
{
    if (NSWindow* const viewWindow = view->impl->window ? view->impl->window
                                                        : [view->impl->wrapperView window])
    {
        if (NSWindow* const childWindow = child->impl->window ? child->impl->window
                                                              : [child->impl->wrapperView window])
        {
            [viewWindow removeChildWindow:childWindow];
            return PUGL_SUCCESS;
        }
    }

    return PUGL_FAILURE;
}

// --------------------------------------------------------------------------------------------------------------------
// macOS specific, center view based on parent coordinates (if there is one)

void puglMacOSShowCentered(PuglView* const view)
{
    if (puglShow(view, PUGL_SHOW_RAISE) != PUGL_SUCCESS)
        return;

    if (view->transientParent != 0)
    {
        NSWindow* const transientWindow = [(NSView*)view->transientParent window];
        DAF_SAFE_ASSERT_RETURN(transientWindow != nullptr,);

        const NSRect ourFrame       = [view->impl->window frame];
        const NSRect transientFrame = [transientWindow frame];

        const int x = transientFrame.origin.x + (transientFrame.size.width - ourFrame.size.width) / 2;
        const int y = transientFrame.origin.y + (transientFrame.size.height - ourFrame.size.height) / 2;

        [view->impl->window setFrameTopLeftPoint:NSMakePoint(x, y)];
    }
    else
    {
        [view->impl->window center];
    }
}

// --------------------------------------------------------------------------------------------------------------------

#elif defined(DAF_OS_WINDOWS)

// --------------------------------------------------------------------------------------------------------------------
// win32 specific, call ShowWindow with SW_RESTORE

void puglWin32RestoreWindow(PuglView* const view)
{
    PuglInternals* impl = view->impl;
    DAF_SAFE_ASSERT_RETURN(impl->hwnd != nullptr,);

    ShowWindow(impl->hwnd, SW_RESTORE);
    SetFocus(impl->hwnd);
}

// --------------------------------------------------------------------------------------------------------------------
// win32 specific, whether this thread is sending a key some view declined on to its host right now

bool puglWin32IsForwardingKey()
{
    return puglWinForwardingKeys != 0U;
}

// --------------------------------------------------------------------------------------------------------------------
// win32 specific, hand the keyboard focus back to the window that had it before this view took it

void puglWin32ReturnFocus(PuglView* const view)
{
    PuglInternals* const impl = view->impl;
    DAF_SAFE_ASSERT_RETURN(impl->hwnd != nullptr,);

    const HWND prev = impl->prevFocus;
    impl->prevFocus = nullptr;

    // SetFocus only works for windows of this thread, and returns null when it fails
    if (prev != nullptr && IsWindow(prev) && IsWindowVisible(prev) && IsWindowEnabled(prev)
        && SetFocus(prev) != nullptr)
        return;

    HWND root = GetAncestor(impl->hwnd, GA_ROOT);
    if (root == nullptr || root == impl->hwnd)
        root = (HWND)view->parent;

    if (root != nullptr)
        SetFocus(root);
}

// --------------------------------------------------------------------------------------------------------------------
// win32 specific, whether a mouse button is held down right now

bool puglWin32IsMouseButtonDown()
{
    // physical state, so a release that went to another window while the view lost the capture counts
    return GetAsyncKeyState(VK_LBUTTON) < 0
        || GetAsyncKeyState(VK_RBUTTON) < 0
        || GetAsyncKeyState(VK_MBUTTON) < 0;
}

// --------------------------------------------------------------------------------------------------------------------
// win32 specific, whether the top-level window this view sits in is the active window

bool puglWin32IsInActiveWindow(const PuglView* const view)
{
    const HWND hwnd = view->impl->hwnd;
    DAF_SAFE_ASSERT_RETURN(hwnd != nullptr, false);

    const HWND active = GetActiveWindow();
    return active != nullptr && active == GetAncestor(hwnd, GA_ROOT);
}

// --------------------------------------------------------------------------------------------------------------------
// win32 specific, center view based on parent coordinates (if there is one)

void puglWin32ShowCentered(PuglView* const view)
{
    PuglInternals* impl = view->impl;
    DAF_SAFE_ASSERT_RETURN(impl->hwnd != nullptr,);

    RECT rectChild, rectParent;

    if (view->transientParent != 0 &&
        GetWindowRect(impl->hwnd, &rectChild) &&
        GetWindowRect((HWND)view->transientParent, &rectParent))
    {
        SetWindowPos(impl->hwnd, HWND_TOP,
                     rectParent.left + (rectParent.right-rectParent.left)/2 - (rectChild.right-rectChild.left)/2,
                     rectParent.top + (rectParent.bottom-rectParent.top)/2 - (rectChild.bottom-rectChild.top)/2,
                     0, 0, SWP_SHOWWINDOW|SWP_NOSIZE);
    }
    else
    {
        MONITORINFO mInfo;
        std::memset(&mInfo, 0, sizeof(mInfo));
        mInfo.cbSize = sizeof(mInfo);

        if (GetMonitorInfo(MonitorFromWindow(impl->hwnd, MONITOR_DEFAULTTOPRIMARY), &mInfo))
            SetWindowPos(impl->hwnd, HWND_TOP,
                         mInfo.rcWork.left + (mInfo.rcWork.right - mInfo.rcWork.left - view->lastConfigure.width) / 2,
                         mInfo.rcWork.top + (mInfo.rcWork.bottom - mInfo.rcWork.top - view->lastConfigure.height) / 2,
                         0, 0, SWP_SHOWWINDOW|SWP_NOSIZE);
        else
            ShowWindow(impl->hwnd, SW_NORMAL);
    }

    SetFocus(impl->hwnd);
}

// --------------------------------------------------------------------------------------------------------------------

#elif defined(DAF_OS_WASM)

// nothing here yet

// --------------------------------------------------------------------------------------------------------------------

#elif defined(DGL_PUGL_X11)

// --------------------------------------------------------------------------------------------------------------------
// X11 specific, update world without triggering exposure events

PuglStatus puglX11UpdateWithoutExposures(PuglWorld* const world)
{
    const PuglWorldState startState = world->state;
    world->state = PUGL_WORLD_UPDATING;
    PuglStatus st = PUGL_SUCCESS;

    const double startTime = puglGetTime(world);
    const double endTime   = startTime + 0.03;

    // see puglUpdate in x11.c
    PuglX11ErrorTrap trap;
    puglX11BeginErrorTrap(&trap, world->impl->display);

    for (double t = startTime; !st && t < endTime; t = puglGetTime(world))
    {
        if (!(st = pollX11Socket(world, endTime - t)))
            st = dispatchX11Events(world);
    }

    puglX11EndErrorTrap(&trap);
    world->state = startState;
    return st;
}

// --------------------------------------------------------------------------------------------------------------------
// X11 specific, hand a key event no widget used to the window this view is embedded in

void puglX11ForwardKeyToParent(const PuglView* const view, const bool press, const bool repeat,
                               const uint keycode, const uint mods, const uint time)
{
    if (view->parent == 0 || keycode == 0)
        return;

    Display* const display = view->world->impl->display;

    XEvent xevent = {};
    XKeyEvent& xkey(xevent.xkey);
    xkey.type        = press ? KeyPress : KeyRelease;
    xkey.display     = display;
    xkey.window      = static_cast<::Window>(view->parent);
    xkey.root        = RootWindow(display, view->impl->screen);
    xkey.subwindow   = None;
    xkey.time        = time;
    xkey.same_screen = True;
    xkey.keycode     = keycode;
    xkey.state       = ((mods & kModifierShift)   ? ShiftMask   : 0U)
                     | ((mods & kModifierControl) ? ControlMask : 0U)
                     | ((mods & kModifierAlt)     ? Mod1Mask    : 0U)
                     | ((mods & kModifierSuper)   ? Mod4Mask    : 0U);

    // A press cannot say that it is a repeat, but a release at the same time does. That is what a client gets
    // for a key that is held, unless it has asked the server to leave out the releases, as the view has.
    if (repeat)
    {
        xkey.type = KeyRelease;
        XSendEvent(display, xkey.window, True, KeyReleaseMask, &xevent);
        xkey.type = KeyPress;
    }

    XSendEvent(display, xkey.window, True, press ? KeyPressMask : KeyReleaseMask, &xevent);
    XFlush(display);
}

// --------------------------------------------------------------------------------------------------------------------
// X11 specific, set the icon that DGL was built with

void puglX11SetBuildIcon(const PuglView* const view)
{
   #if defined(DGL_X11_WINDOW_ICON_NAME) && defined(DGL_X11_WINDOW_ICON_SIZE)
    Display* const display = view->world->impl->display;
    XChangeProperty(display,
                    view->impl->win,
                    XInternAtom(display, "_NET_WM_ICON", False),
                    XA_CARDINAL,
                    32,
                    PropModeReplace,
                    reinterpret_cast<const uchar*>(DGL_X11_WINDOW_ICON_NAME),
                    DGL_X11_WINDOW_ICON_SIZE);
   #else
    (void)view;
   #endif
}

// --------------------------------------------------------------------------------------------------------------------
// X11 specific, set dialog window type

void puglX11SetWindowType(const PuglView* const view, const bool isStandalone)
{
    const PuglInternals* const impl    = view->impl;
    Display*             const display = view->world->impl->display;

    const Atom NET_WM_WINDOW_TYPE = XInternAtom(display, "_NET_WM_WINDOW_TYPE", False);

    Atom windowTypes[2];
    int numWindowTypes = 0;

    if (! isStandalone)
        windowTypes[numWindowTypes++] = XInternAtom(display, "_NET_WM_WINDOW_TYPE_DIALOG", False);

    windowTypes[numWindowTypes++] = XInternAtom(display, "_NET_WM_WINDOW_TYPE_NORMAL", False);

    XChangeProperty(display,
                    impl->win,
                    NET_WM_WINDOW_TYPE,
                    XA_ATOM,
                    32,
                    PropModeReplace,
                    reinterpret_cast<const uchar*>(&windowTypes),
                    numWindowTypes);
}

// --------------------------------------------------------------------------------------------------------------------

#elif defined(DGL_PUGL_WAYLAND)

// --------------------------------------------------------------------------------------------------------------------
// Wayland specific
//
// puglWaylandUpdateWithoutExposures() and puglWaylandSetAppId() are declared in pugl.hpp so that the
// Wayland arm there has the same shape as the X11 one. Their bodies live at the bottom of
// pugl-extra/wayland.c, next to the internals they need, rather than being duplicated here.

// --------------------------------------------------------------------------------------------------------------------

#endif // DGL_PUGL_X11 / DGL_PUGL_WAYLAND

#if defined(DAF_OS_MAC)
# include "FileDragMac.hpp"
#elif defined(DAF_OS_WINDOWS)
# include "FileDragWin.hpp"
#elif defined(DGL_PUGL_X11)
# include "FileDragX11.hpp"
#else
PuglFileDrag* puglStartFileDrag(PuglView*, const char*) { return nullptr; }
#endif

// Receiving file drops, see drop-targets.md; a backend without them refuses the opt-in
#if defined(DGL_PUGL_X11)
# include "FileDropX11.hpp"
#elif defined(DGL_PUGL_WAYLAND)
# include "FileDropWayland.hpp"
#elif defined(DAF_OS_MAC)
# include "FileDropMac.hpp"
#elif defined(DAF_OS_WINDOWS)
# include "FileDropWin.hpp"
#else
PuglStatus puglSetAcceptsFileDrops(PuglView*, const bool accept) { return accept ? PUGL_UNSUPPORTED : PUGL_SUCCESS; }
#endif
