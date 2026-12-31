/*
 * DISTRHO Plugin Framework (DPF)
 * Copyright (C) 2012-2024 Filipe Coelho <falktx@falktx.com>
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

#include "DafDetails.hpp"
#include "DafPluginUtils.hpp"
#include "src/DafPluginChecks.h"

#include <cstddef>

#ifdef DAF_PROPER_CPP11_SUPPORT
# include <cstdint>
#else
# include <stdint.h>
#endif

#if defined(DAF_OS_WASM)
# include <emscripten/emscripten.h>
#elif defined(DAF_OS_WINDOWS)
# include <winsock2.h>
# include <windows.h>
#elif defined(HAVE_X11)
# define Window X11Window
# include <X11/Xresource.h>
# undef Window
#endif

#if DAF_UI_FILE_BROWSER && !defined(DAF_OS_MAC)
# define DAF_PUGL_NAMESPACE_MACRO_HELPER(NS, SEP, FUNCTION) NS ## SEP ## FUNCTION
# define DAF_PUGL_NAMESPACE_MACRO(NS, FUNCTION) DAF_PUGL_NAMESPACE_MACRO_HELPER(NS, _, FUNCTION)
# define x_fib_add_recent          DAF_PUGL_NAMESPACE_MACRO(plugin, x_fib_add_recent)
# define x_fib_cfg_buttons         DAF_PUGL_NAMESPACE_MACRO(plugin, x_fib_cfg_buttons)
# define x_fib_cfg_filter_callback DAF_PUGL_NAMESPACE_MACRO(plugin, x_fib_cfg_filter_callback)
# define x_fib_close               DAF_PUGL_NAMESPACE_MACRO(plugin, x_fib_close)
# define x_fib_configure           DAF_PUGL_NAMESPACE_MACRO(plugin, x_fib_configure)
# define x_fib_filename            DAF_PUGL_NAMESPACE_MACRO(plugin, x_fib_filename)
# define x_fib_free_recent         DAF_PUGL_NAMESPACE_MACRO(plugin, x_fib_free_recent)
# define x_fib_handle_events       DAF_PUGL_NAMESPACE_MACRO(plugin, x_fib_handle_events)
# define x_fib_load_recent         DAF_PUGL_NAMESPACE_MACRO(plugin, x_fib_load_recent)
# define x_fib_recent_at           DAF_PUGL_NAMESPACE_MACRO(plugin, x_fib_recent_at)
# define x_fib_recent_count        DAF_PUGL_NAMESPACE_MACRO(plugin, x_fib_recent_count)
# define x_fib_recent_file         DAF_PUGL_NAMESPACE_MACRO(plugin, x_fib_recent_file)
# define x_fib_save_recent         DAF_PUGL_NAMESPACE_MACRO(plugin, x_fib_save_recent)
# define x_fib_show                DAF_PUGL_NAMESPACE_MACRO(plugin, x_fib_show)
# define x_fib_status              DAF_PUGL_NAMESPACE_MACRO(plugin, x_fib_status)
# define DAF_FILE_BROWSER_DIALOG_HPP_INCLUDED
# define FILE_BROWSER_DIALOG_NAMESPACE DAF_NAMESPACE
# define FILE_BROWSER_DIALOG_DAF_NAMESPACE
START_NAMESPACE_DAF
# include "../extra/FileBrowserDialogImpl.hpp"
END_NAMESPACE_DAF
# define Window X11Window
# include "../extra/FileBrowserDialogImpl.cpp"
# undef Window
#endif

#if DAF_UI_WEB_VIEW && !defined(DAF_OS_MAC)
# define DAF_WEB_VIEW_HPP_INCLUDED
# define WEB_VIEW_NAMESPACE DAF_NAMESPACE
# define WEB_VIEW_DAF_NAMESPACE
START_NAMESPACE_DAF
# include "../extra/WebViewImpl.hpp"
END_NAMESPACE_DAF
# define Window X11Window
# include "../extra/WebViewImpl.cpp"
# undef Window
#endif

#include "src/TopLevelWidgetPrivateData.hpp"
#include "src/WindowPrivateData.hpp"
#include "DafUIPrivateData.hpp"

START_NAMESPACE_DAF

/* ------------------------------------------------------------------------------------------------------------
 * get global scale factor */

// declared in DafUIPrivateData.hpp, defined in DafUI_macOS.mm on macOS
#ifndef DAF_OS_MAC
double getDesktopScaleFactor(const uintptr_t parentWindowHandle)
{
    // allow custom scale for testing
    if (const char* const scale = getenv("DAF_SCALE_FACTOR"))
        return std::max(1.0, std::atof(scale));

   #if defined(DAF_OS_WASM)
    return emscripten_get_device_pixel_ratio();
   #elif defined(DAF_OS_WINDOWS)
    // Both calls answer for the DPI awareness that the parent window, or else the process, has, as the view itself does
    // (puglWinGetViewScaleFactor in win.c). GetScaleFactorForMonitor rounds, for example from 150% to 140%.
    typedef UINT(WINAPI* PFN_GetDpiForWindow)(HWND);
    typedef HRESULT(WINAPI* PFN_GetDpiForMonitor)(HMONITOR, int, UINT*, UINT*);

   #if defined(__GNUC__) && (__GNUC__ >= 9)
    #pragma GCC diagnostic push
    #pragma GCC diagnostic ignored "-Wcast-function-type"
   #endif
    UINT dpi = 0;

    if (parentWindowHandle != 0)
        if (const PFN_GetDpiForWindow GetDpiForWindow
                = (PFN_GetDpiForWindow)GetProcAddress(GetModuleHandleA("user32.dll"), "GetDpiForWindow"))
            dpi = GetDpiForWindow((HWND)parentWindowHandle);

    if (dpi == 0)
    {
        if (const HMODULE Shcore = LoadLibraryA("Shcore.dll"))
        {
            const HMONITOR hMon = parentWindowHandle != 0
                                ? MonitorFromWindow((HWND)parentWindowHandle, MONITOR_DEFAULTTOPRIMARY)
                                : MonitorFromPoint(POINT(), MONITOR_DEFAULTTOPRIMARY);
            const int effectiveDpi = 0; // MDT_EFFECTIVE_DPI
            UINT dpiY = 0;

            if (const PFN_GetDpiForMonitor GetDpiForMonitor
                    = (PFN_GetDpiForMonitor)GetProcAddress(Shcore, "GetDpiForMonitor"))
                if (GetDpiForMonitor(hMon, effectiveDpi, &dpi, &dpiY) != 0)
                    dpi = 0;

            FreeLibrary(Shcore);
        }
    }
   #if defined(__GNUC__) && (__GNUC__ >= 9)
    #pragma GCC diagnostic pop
   #endif

    return dpi != 0 ? dpi / 96.0 : 1.0;
   #elif defined(HAVE_X11)
    ::Display* const display = XOpenDisplay(nullptr);
   #ifdef DGL_RUNTIME_BACKEND
    // no X server to ask, so the UI is going to open on Wayland instead: see the Wayland arm below
    if (display == nullptr)
        return 0.0;
   #endif
    DAF_SAFE_ASSERT_RETURN(display != nullptr, 1.0);

    XrmInitialize();

    double dpi = 96.0;
    if (char* const rms = XResourceManagerString(display))
    {
        if (const XrmDatabase db = XrmGetStringDatabase(rms))
        {
            char* type = nullptr;
            XrmValue value = {};

            if (XrmGetResource(db, "Xft.dpi", "Xft.Dpi", &type, &value)
                && type != nullptr
                && std::strcmp(type, "String") == 0
                && value.addr != nullptr)
            {
                char*        end    = nullptr;
                const double xftDpi = std::strtod(value.addr, &end);
                if (xftDpi > 0.0 && xftDpi < HUGE_VAL)
                    dpi = xftDpi;
            }

            XrmDestroyDatabase(db);
        }
    }

    XCloseDisplay(display);
    return dpi / 96;
   #elif defined(HAVE_WAYLAND)
    /* Wayland has no global, window-independent scale factor to query: the compositor only tells a
       client what scale to use once it has a surface on a particular output, via wl_surface.enter
       or wp_fractional_scale_v1. That happens after this function is called, so return the existing
       "unknown" sentinel and let the Window follow puglGetScaleFactor() from configure events.
       DAF_SCALE_FACTOR above and a non-zero host-provided scale still override this path. */
    return 0.0;
   #endif

    return 1.0;

    // might be unused
    (void)parentWindowHandle;
}
#endif // !DAF_OS_MAC

/* ------------------------------------------------------------------------------------------------------------
 * UI::PrivateData special handling */

UI::PrivateData* UI::PrivateData::s_nextPrivateData = nullptr;

PluginWindow& UI::PrivateData::createNextWindow(UI* const ui, uint width, uint height)
{
    UI::PrivateData* const uiData = s_nextPrivateData;

   #ifdef DGL_RUNTIME_BACKEND
    // Xft.dpi describes the X server, so a window on Wayland follows its compositor's scale instead, as in
    // a Wayland-only build, even where an X server is reachable too.
    const bool askDesktop = uiData->app.getWindowSystem() == DGL_NAMESPACE::Application::kWindowSystemX11
                         || std::getenv("DAF_SCALE_FACTOR") != nullptr;
   #else
    const bool askDesktop = true;
   #endif

    const double scaleFactor = d_isNotZero(uiData->scaleFactor) ? uiData->scaleFactor
                             : askDesktop ? getDesktopScaleFactor(uiData->winId)
                             : 0.0;

    if (d_isNotZero(scaleFactor) && d_isNotEqual(scaleFactor, 1.0))
    {
        width *= scaleFactor;
        height *= scaleFactor;
    }

    d_stdout("createNextWindow %u %u %f", width, height, scaleFactor);
    uiData->window = new PluginWindow(ui, uiData->app, uiData->winId, width, height, scaleFactor);

    if (uiData->callbacksPtr != nullptr)
    {
       #if DAF_UI_USE_WEB_VIEW
        String path;
        if (uiData->bundlePath != nullptr)
        {
            path = getResourcePath(uiData->bundlePath);
        }
        else
        {
            path = getBinaryFilename();
            path.truncate(path.rfind(DAF_OS_SEP));
            path += "/resources";
        }

       #ifdef DAF_OS_WINDOWS
        // A Windows path is not a URL path: "C:\dir\resources" pasted after "file://" reads as host "C:"
        // followed by percent-encoded backslashes, which WebView2 refuses, leaving the view blank.
        // Use forward slashes and give a drive path the empty authority a file URL needs
        // (file:///C:/dir/resources). A UNC path (\\server\share) already starts with the "//"
        // that introduces its host (file://server/share).
        path.replace('\\', '/');
        path.urlEncode();
        if (path.startsWith("//"))
            path = "file:" + path;
        else
            path = "file:///" + path;
       #else
        path.urlEncode();
        path = "file://" + path;
       #endif

        WebViewOptions opts;
        opts.initialJS = ""
"editParameter = function(index, started){ postMessage('editparam ' + index + ' ' + (started ? '1' : '0')) };"
"setParameterValue = function(index, value){ postMessage('setparam ' + index + ' ' + value) };"
#if DAF_PLUGIN_WANT_STATE
"setState = function(key, value){ postMessage('setstate ' + key + ' ' + value) };"
"requestStateFile = function(key){ postMessage('reqstatefile ' + key) };"
#endif
#if DAF_PLUGIN_WANT_MIDI_INPUT
"sendNote = function(channel, note, velocity){ postMessage('sendnote ' + channel + ' ' + note + ' ' + velocity) };"
#endif
        ;
        opts.callback = webViewMessageCallback;
        opts.callbackPtr = uiData;

       #ifdef DGL_RUNTIME_BACKEND
        // The Linux web view is an X11 window reparented into this one, which a Wayland window cannot
        // host, so it is unavailable there, as it is in a Wayland-only build.
        const bool canHostWebView = uiData->app.getWindowSystem() == DGL_NAMESPACE::Application::kWindowSystemX11;
       #else
        const bool canHostWebView = true;
       #endif

        if (canHostWebView)
            uiData->webview = webViewCreate(path + "/index.html",
                                            uiData->winId != 0 ? uiData->winId : uiData->window->getNativeWindowHandle(),
                                            width,
                                            height,
                                            scaleFactor,
                                            opts);
       #endif
    }
    // If there are no callbacks, this is most likely a temporary window, so ignore idle callbacks
    else
    {
        uiData->window->setIgnoreIdleCallbacks();
    }

    return uiData->window.getObject();
}

#if DAF_UI_USE_WEB_VIEW && defined(DAF_OS_WINDOWS) && DAF_UI_IS_STANDALONE
void UI::PrivateData::webViewDispatchThreadMessages()
{
    /* WebView2 does its UI-thread work (navigation, showing its child window, script results)
     * through messages for windows of its own, which are neither our window nor its children.
     * pugl only dispatches messages for its own windows, so in a standalone, where nothing else
     * runs a message loop, those messages were never delivered: navigation never committed and
     * the web view stayed blank. Inside a plugin host this is the host's job, and its loop does it.
     *
     * Dispatch whatever is queued for this thread. The count is bounded because input such as
     * mouse movement can keep the queue from ever draining, and a WM_QUIT is put back for the
     * outer loop to see.
     */
    MSG msg;
    for (int i = 0; i < 256 && PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE); ++i)
    {
        if (msg.message == WM_QUIT)
        {
            PostQuitMessage(static_cast<int>(msg.wParam));
            break;
        }

        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
}
#endif

#if DAF_UI_USE_WEB_VIEW
void UI::PrivateData::webViewMessageCallback(void* const arg, char* const msg)
{
    UI::PrivateData* const uiData = static_cast<UI::PrivateData*>(arg);

    if (std::strncmp(msg, "setparam ", 9) == 0)
    {
        const char* const strindex = msg + 9;
        char* strvalue = nullptr;
        const ulong index = std::strtoul(strindex, &strvalue, 10);
        DAF_SAFE_ASSERT_RETURN(strvalue != nullptr && strindex != strvalue,);

        float value;
        {
            const ScopedSafeLocale ssl;
            value = std::atof(strvalue);
        }
        uiData->setParamCallback(index + uiData->parameterOffset, value);
        return;
    }

    if (std::strncmp(msg, "editparam ", 10) == 0)
    {
        const char* const strindex = msg + 10;
        char* strvalue = nullptr;
        const ulong index = std::strtoul(strindex, &strvalue, 10);
        DAF_SAFE_ASSERT_RETURN(strvalue != nullptr && strindex != strvalue,);

        const bool started = strvalue[0] != '0';
        uiData->editParamCallback(index + uiData->parameterOffset, started);
        return;
    }

   #if DAF_PLUGIN_WANT_STATE
    if (std::strncmp(msg, "setstate ", 9) == 0)
    {
        char* const key = msg + 9;
        char* const sep = std::strchr(key, ' ');
        DAF_SAFE_ASSERT_RETURN(sep != nullptr,);
        *sep = '\0';
        char* const value = sep + 1;

        uiData->setStateCallback(key, value);
        return;
    }

    if (std::strncmp(msg, "reqstatefile ", 13) == 0)
    {
        const char* const key = msg + 13;
        uiData->fileRequestCallback(key);
        return;
    }
   #endif

   #if DAF_PLUGIN_WANT_MIDI_INPUT
    if (std::strncmp(msg, "sendnote ", 9) == 0)
    {
        const char* const strchannel = msg + 9;
        char* strnote = nullptr;
        char* strvelocity = nullptr;
        char* end = nullptr;

        const ulong channel = std::strtoul(strchannel, &strnote, 10);
        DAF_SAFE_ASSERT_RETURN(strnote != nullptr && strchannel != strnote,);

        const ulong note = std::strtoul(strnote, &strvelocity, 10);
        DAF_SAFE_ASSERT_RETURN(strvelocity != nullptr && strchannel != strvelocity,);

        const ulong velocity = std::strtoul(strvelocity, &end, 10);
        DAF_SAFE_ASSERT_RETURN(end != nullptr && strvelocity != end,);

        uiData->sendNoteCallback(channel, note, velocity);
        return;
    }
   #endif

    d_stderr("UI received unknown message '%s'", msg);
}
#endif

/* ------------------------------------------------------------------------------------------------------------
 * UI */

UI::UI(const uint width, const uint height, const bool automaticallyScaleAndSetAsMinimumSize)
    : UIWidget(UI::PrivateData::createNextWindow(this,
               // width
              #ifdef DAF_UI_DEFAULT_WIDTH
               width == 0 ? DAF_UI_DEFAULT_WIDTH :
              #endif
               width,
               // height
              #ifdef DAF_UI_DEFAULT_HEIGHT
               height == 0 ? DAF_UI_DEFAULT_HEIGHT :
              #endif
               height
               )),
      uiData(UI::PrivateData::s_nextPrivateData)
{
    if (width != 0 && height != 0)
    {
        Widget::setSize(width, height);

        if (automaticallyScaleAndSetAsMinimumSize)
            setGeometryConstraints(width, height, true, true, true);
    }
   #ifdef DAF_UI_DEFAULT_WIDTH
    else
    {
        Widget::setSize(DAF_UI_DEFAULT_WIDTH, DAF_UI_DEFAULT_HEIGHT);
    }
   #endif
}

UI::~UI()
{
   #if DAF_UI_USE_WEB_VIEW
    if (uiData->webview != nullptr)
    {
        webViewDestroy(uiData->webview);
        uiData->webview = nullptr;
    }
   #endif
}

/* ------------------------------------------------------------------------------------------------------------
 * Host state */

bool UI::isResizable() const noexcept
{
   #if DAF_UI_USER_RESIZABLE
    return uiData->window->isResizable();
   #else
    return false;
   #endif
}

uint UI::getBackgroundColor() const noexcept
{
    return uiData->bgColor;
}

uint UI::getForegroundColor() const noexcept
{
    return uiData->fgColor;
}

double UI::getSampleRate() const noexcept
{
    return uiData->sampleRate;
}

const char* UI::getBundlePath() const noexcept
{
    return uiData->bundlePath;
}

void UI::editParameter(uint32_t index, bool started)
{
    uiData->editParamCallback(index + uiData->parameterOffset, started);
}

void UI::setParameterValue(uint32_t index, float value)
{
    uiData->setParamCallback(index + uiData->parameterOffset, value);
}

#if DAF_PLUGIN_WANT_STATE
void UI::setState(const char* key, const char* value)
{
    uiData->setStateCallback(key, value);
}
#endif

#if DAF_PLUGIN_WANT_STATE
bool UI::requestStateFile(const char* key)
{
    return uiData->fileRequestCallback(key);
}
#endif

#if DAF_PLUGIN_WANT_MIDI_INPUT
void UI::sendNote(uint8_t channel, uint8_t note, uint8_t velocity)
{
    uiData->sendNoteCallback(channel, note, velocity);
}
#endif

#if DAF_UI_FILE_BROWSER
bool UI::openFileBrowser(const FileBrowserOptions& options)
{
    return getWindow().openFileBrowser((DGL_NAMESPACE::FileBrowserOptions&)options);
}

bool UI::openFileBrowser(const FileBrowserOptions& options,
                         std::function<void(const FileBrowserResult& result)> callback)
{
    DAF_SAFE_ASSERT_RETURN(callback != nullptr, false);

    DGL_NAMESPACE::Window& window(getWindow());
    return window.openFileBrowser((DGL_NAMESPACE::FileBrowserOptions&)options,
                                  [callback, &window](const DGL_NAMESPACE::FileBrowserResult& result) {
        // the answer can load an image, as in uiFileBrowserSelected()
        const DGL_NAMESPACE::Window::ScopedGraphicsContext context(window);
        callback((const FileBrowserResult&)result);
    });
}
#endif

#if DAF_PLUGIN_WANT_DIRECT_ACCESS
/* ------------------------------------------------------------------------------------------------------------
 * Direct DSP access */

void* UI::getPluginInstancePointer() const noexcept
{
    return uiData->dspPtr.load(std::memory_order_relaxed);
}
#endif

/* ------------------------------------------------------------------------------------------------------------
 * DSP/Plugin Callbacks */

void UI::parameterChanged(const uint32_t index, const float value)
{
   #if DAF_UI_USE_WEB_VIEW
    if (uiData->webview != nullptr)
    {
        char msg[128];
        {
            const ScopedSafeLocale ssl;
            std::snprintf(msg, sizeof(msg) - 1,
                          "typeof(parameterChanged) === 'function' && parameterChanged(%u,%f)", index, value);
        }
        webViewEvaluateJS(uiData->webview, msg);
    }
   #else
    // unused
    (void)index;
    (void)value;
   #endif
}

#if DAF_PLUGIN_WANT_PROGRAMS
void UI::programLoaded(const uint32_t index)
{
   #if DAF_UI_USE_WEB_VIEW
    if (uiData->webview != nullptr)
    {
        char msg[128];
        std::snprintf(msg, sizeof(msg) - 1,
                      "typeof(programLoaded) === 'function' && programLoaded(%u)", index);
        webViewEvaluateJS(uiData->webview, msg);
    }
   #else
    // unused
    (void)index;
   #endif
}
#endif

#if DAF_PLUGIN_WANT_STATE
void UI::stateChanged(const char* const key, const char* const value)
{
   #if DAF_UI_USE_WEB_VIEW
    if (uiData->webview != nullptr)
    {
        const size_t keylen = std::strlen(key);
        const size_t valuelen = std::strlen(value);
        const size_t msglen = keylen + valuelen + 60;
        if (char* const msg = static_cast<char*>(std::malloc(msglen)))
        {
            // TODO escape \\'
            std::snprintf(msg, msglen - 1,
                          "typeof(stateChanged) === 'function' && stateChanged('%s','%s')", key, value);
            msg[msglen - 1] = '\0';
            webViewEvaluateJS(uiData->webview, msg);
            std::free(msg);
        }
    }
   #else
    // unused
    (void)key;
    (void)value;
   #endif
}
#endif

/* ------------------------------------------------------------------------------------------------------------
 * DSP/Plugin Callbacks (optional) */

void UI::sampleRateChanged(const double sampleRate)
{
   #if DAF_UI_USE_WEB_VIEW
    if (uiData->webview != nullptr)
    {
        char msg[128];
        {
            const ScopedSafeLocale ssl;
            std::snprintf(msg, sizeof(msg) - 1,
                          "typeof(sampleRateChanged) === 'function' && sampleRateChanged(%f)", sampleRate);
        }
        webViewEvaluateJS(uiData->webview, msg);
    }
   #else
    // unused
    (void)sampleRate;
   #endif
}

/* ------------------------------------------------------------------------------------------------------------
 * UI Callbacks (optional) */

void UI::uiScaleFactorChanged(double)
{
}

std::vector<DGL_NAMESPACE::ClipboardDataOffer> UI::getClipboardDataOfferTypes()
{
    return uiData->window->getClipboardDataOfferTypes();
}

uint32_t UI::uiClipboardDataOffer()
{
    std::vector<DGL_NAMESPACE::ClipboardDataOffer> offers(uiData->window->getClipboardDataOfferTypes());

    for (std::vector<DGL_NAMESPACE::ClipboardDataOffer>::iterator it=offers.begin(), end=offers.end(); it != end;++it)
    {
        const DGL_NAMESPACE::ClipboardDataOffer offer = *it;
        if (std::strcmp(offer.type, "text/plain") == 0)
            return offer.id;
    }

    return 0;
}

void UI::uiFocus(bool, DGL_NAMESPACE::CrossingMode)
{
}

void UI::uiReshape(const uint width, const uint height)
{
    // NOTE this must be the same as Window::onReshape
    pData->fallbackOnResize(width, height);
}

#if DAF_UI_FILE_BROWSER
void UI::uiFileBrowserSelected(const char*)
{
}
#endif

/* ------------------------------------------------------------------------------------------------------------
 * UI Resize Handling, internal */

void UI::onResize(const ResizeEvent& ev)
{
    UIWidget::onResize(ev);

   #if ! DAF_UI_USES_SIZE_REQUEST
    if (uiData->initializing)
        return;

    const uint width = ev.size.getWidth();
    const uint height = ev.size.getHeight();
    uiData->setSizeCallback(width, height);
   #endif
}

// NOTE: only used for CLAP, VST3 and the static target
void UI::requestSizeChange(const uint width, const uint height)
{
   #if DAF_UI_USES_SIZE_REQUEST
    if (uiData->initializing)
        uiData->window->setSizeFromHost(width, height);
    else
        uiData->setSizeCallback(width, height);
   #else
    // unused
    (void)width;
    (void)height;
   #endif
}

// -----------------------------------------------------------------------------------------------------------

END_NAMESPACE_DAF
