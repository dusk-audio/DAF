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

#include "WindowPrivateData.hpp"
#include "TopLevelWidgetPrivateData.hpp"
#include "WidgetPrivateData.hpp"

#include "pugl.hpp"
#include "../ExternalEditorWindow.hpp"
#include <cfloat>
#include <cmath>
#include <string>

// #define DGL_DEBUG_EVENTS

#if defined(DEBUG) && defined(DGL_DEBUG_EVENTS)
# ifdef DAF_PROPER_CPP11_SUPPORT
#  include <cinttypes>
# else
#  include <inttypes.h>
# endif
#endif

#ifdef DAF_OS_WINDOWS
# include <windows.h>
#endif

START_NAMESPACE_DGL

#ifdef DAF_OS_WINDOWS
# include "pugl-upstream/src/win.h"
#endif

#ifdef DGL_DEBUG_EVENTS
# define DGL_DBG(msg)  d_stdout("%s", msg);
# define DGL_DBGp(...) d_stdout(__VA_ARGS__);
#else
# define DGL_DBG(msg)
# define DGL_DBGp(...)
#endif

#define DEFAULT_WIDTH 640
#define DEFAULT_HEIGHT 480

#define FOR_EACH_TOP_LEVEL_WIDGET(it) \
  for (std::list<TopLevelWidget*>::iterator it = topLevelWidgets.begin(); it != topLevelWidgets.end(); ++it)

#define FOR_EACH_TOP_LEVEL_WIDGET_INV(rit) \
  for (std::list<TopLevelWidget*>::reverse_iterator rit = topLevelWidgets.rbegin(); rit != topLevelWidgets.rend(); ++rit)

// -----------------------------------------------------------------------

static double getScaleFactor(const PuglView* const view)
{
    // allow custom scale for testing
    if (const char* const scale = getenv("DAF_SCALE_FACTOR"))
        return std::max(1.0, std::atof(scale));

    if (view != nullptr)
        return puglGetScaleFactor(view);

    return 1.0;
}

static PuglView* puglNewViewWithTransientParent(PuglWorld* const world, PuglView* const transientParentView)
{
    if (world == nullptr)
        return nullptr;

    if (PuglView* const view = puglNewView(world))
    {
        puglSetTransientParent(view, puglGetNativeView(transientParentView));
        return view;
    }

    return nullptr;
}

static PuglView* puglNewViewWithParentWindow(PuglWorld* const world, const uintptr_t parentWindowHandle)
{
    if (world == nullptr)
        return nullptr;

    if (PuglView* const view = puglNewView(world))
    {
        puglSetParent(view, parentWindowHandle);

        if (parentWindowHandle != 0)
            puglSetPositionHint(view, PUGL_DEFAULT_POSITION, 0, 0);

        return view;
    }

    return nullptr;
}

// -----------------------------------------------------------------------

static PuglView* puglNewTopLevelView(PuglWorld* const world, const bool externalContent)
{
    if (world == nullptr)
        return nullptr;

   #if defined(DGL_RUNTIME_BACKEND)
    if (externalContent && !puglWorldIsX11(world))
        return nullptr;
   #elif !defined(DGL_USING_X11) && !defined(DAF_OS_MAC) && !defined(DAF_OS_WINDOWS)
    if (externalContent)
        return nullptr;
   #else
    (void)externalContent;
   #endif
    return puglNewView(world);
}

Window::PrivateData::PrivateData(Application& a, Window* const s, const bool externalContent)
    : app(a),
      appData(a.pData),
      self(s),
      view(puglNewTopLevelView(appData->world, externalContent)),
      topLevelWidgets(),
      isClosed(true),
      isVisible(false),
      isEmbed(false),
      hasExternalContent(externalContent),
      followsPuglScaleFactor(true),
      usesScheduledRepaints(false),
      usesSizeRequest(false),
      grabsFocusOnClick(false),
      scaleFactor(DGL_NAMESPACE::getScaleFactor(view)),
      autoScaling(false),
      autoScaleFactor(1.0),
      reshapePending(false),
      reshapeWidth(0),
      reshapeHeight(0),
      minWidth(0),
      minHeight(0),
      keepAspectRatio(false),
      ignoreIdleCallbacks(false),
      waitingForClipboardData(false),
      waitingForClipboardEvents(false),
      clipboardTypeId(0),
      filenameToRenderInto(nullptr),
      acceptingFileDrops(false),
      fileDragInside(false),
      fileDragAccepted(false),
     #ifdef DGL_USE_FILE_BROWSER
      fileBrowserHandle(nullptr),
     #endif
     #ifdef DGL_USE_WEB_VIEW
      webViewHandle(nullptr),
     #endif
      modal()
{
    initPre(DEFAULT_WIDTH, DEFAULT_HEIGHT, false);
}

Window::PrivateData::PrivateData(Application& a, Window* const s, PrivateData* const ppData)
    : app(a),
      appData(a.pData),
      self(s),
      view(puglNewViewWithTransientParent(appData->world, ppData->view)),
      topLevelWidgets(),
      isClosed(true),
      isVisible(false),
      isEmbed(false),
      followsPuglScaleFactor(ppData->followsPuglScaleFactor),
      nativeScaleMultiplier(ppData->nativeScaleMultiplier),
      usesScheduledRepaints(false),
      usesSizeRequest(false),
      grabsFocusOnClick(false),
      scaleFactor(ppData->scaleFactor),
      autoScaling(false),
      autoScaleFactor(1.0),
      reshapePending(false),
      reshapeWidth(0),
      reshapeHeight(0),
      minWidth(0),
      minHeight(0),
      keepAspectRatio(false),
      ignoreIdleCallbacks(false),
      waitingForClipboardData(false),
      waitingForClipboardEvents(false),
      clipboardTypeId(0),
      filenameToRenderInto(nullptr),
      acceptingFileDrops(false),
      fileDragInside(false),
      fileDragAccepted(false),
     #ifdef DGL_USE_FILE_BROWSER
      fileBrowserHandle(nullptr),
     #endif
     #ifdef DGL_USE_WEB_VIEW
      webViewHandle(nullptr),
     #endif
      modal(ppData)
{
    initPre(DEFAULT_WIDTH, DEFAULT_HEIGHT, false);
}

Window::PrivateData::PrivateData(Application& a, Window* const s,
                                 const uintptr_t parentWindowHandle,
                                 const double scale, const bool resizable)
    : app(a),
      appData(a.pData),
      self(s),
      view(puglNewViewWithParentWindow(appData->world, parentWindowHandle)),
      topLevelWidgets(),
      isClosed(parentWindowHandle == 0),
      isVisible(parentWindowHandle != 0 && view != nullptr),
      isEmbed(parentWindowHandle != 0),
      followsPuglScaleFactor(d_isZero(scale)),
      usesScheduledRepaints(false),
      usesSizeRequest(false),
      grabsFocusOnClick(false),
      scaleFactor(scale != 0.0 ? scale : DGL_NAMESPACE::getScaleFactor(view)),
      autoScaling(false),
      autoScaleFactor(1.0),
      reshapePending(false),
      reshapeWidth(0),
      reshapeHeight(0),
      minWidth(0),
      minHeight(0),
      keepAspectRatio(false),
      ignoreIdleCallbacks(false),
      waitingForClipboardData(false),
      waitingForClipboardEvents(false),
      clipboardTypeId(0),
      filenameToRenderInto(nullptr),
      acceptingFileDrops(false),
      fileDragInside(false),
      fileDragAccepted(false),
     #ifdef DGL_USE_FILE_BROWSER
      fileBrowserHandle(nullptr),
     #endif
     #ifdef DGL_USE_WEB_VIEW
      webViewHandle(nullptr),
     #endif
      modal()
{
    initPre(DEFAULT_WIDTH, DEFAULT_HEIGHT, resizable);
}

Window::PrivateData::PrivateData(Application& a, Window* const s,
                                 const uintptr_t parentWindowHandle,
                                 const uint width, const uint height,
                                 const double scale, const bool resizable,
                                 const bool _usesScheduledRepaints,
                                 const bool _usesSizeRequest)
    : app(a),
      appData(a.pData),
      self(s),
      view(puglNewViewWithParentWindow(appData->world, parentWindowHandle)),
      topLevelWidgets(),
      isClosed(parentWindowHandle == 0),
      isVisible(parentWindowHandle != 0 && view != nullptr),
      isEmbed(parentWindowHandle != 0),
      followsPuglScaleFactor(d_isZero(scale)),
      usesScheduledRepaints(_usesScheduledRepaints),
      usesSizeRequest(_usesSizeRequest),
      grabsFocusOnClick(false),
      scaleFactor(scale != 0.0 ? scale : DGL_NAMESPACE::getScaleFactor(view)),
      autoScaling(false),
      autoScaleFactor(1.0),
      reshapePending(false),
      reshapeWidth(0),
      reshapeHeight(0),
      minWidth(0),
      minHeight(0),
      keepAspectRatio(false),
      ignoreIdleCallbacks(false),
      waitingForClipboardData(false),
      waitingForClipboardEvents(false),
      clipboardTypeId(0),
      filenameToRenderInto(nullptr),
      acceptingFileDrops(false),
      fileDragInside(false),
      fileDragAccepted(false),
     #ifdef DGL_USE_FILE_BROWSER
      fileBrowserHandle(nullptr),
     #endif
     #ifdef DGL_USE_WEB_VIEW
      webViewHandle(nullptr),
     #endif
      modal()
{
    initPre(width != 0 ? width : DEFAULT_WIDTH, height != 0 ? height : DEFAULT_HEIGHT, resizable);
}

Window::PrivateData::~PrivateData()
{
    stopTextInput();
    *idleAlive = false;
    if (modal.enabled)
        stopModal();
    if (fileDrag) { fileDrag->cancel(); fileDrag.reset(); }
    appData->idleCallbacks.remove(this);
    appData->windows.remove(self);
    std::free(filenameToRenderInto);

    if (view == nullptr)
        return;

   #ifdef DGL_USE_FILE_BROWSER
    closeFileBrowser();
   #endif

    if (isEmbed)
    {
       #ifdef DGL_USE_WEB_VIEW
        // An embedded view's hide dispatches a configure on macOS, which resizes the web view.
        if (webViewHandle != nullptr)
        {
            webViewDestroy(webViewHandle);
            webViewHandle = nullptr;
        }
       #endif
        puglHide(view);
    }

    // A hidden window is still open. Balance show() or an embedded view's initPost()
    // when the owner destroys it without first calling close().
    if (!isClosed)
    {
        appData->oneWindowClosed();
        isClosed = true;
        isVisible = false;
    }

   #ifndef DAF_TEST_WINDOW_CPP
    if (!hasExternalContent)
        destroyContext();
   #endif
    puglFreeView(view);
}

// -----------------------------------------------------------------------

void Window::PrivateData::initPre(const uint width, const uint height, const bool resizable)
{
    appData->windows.push_back(self);
    appData->idleCallbacks.push_back(this);
    memset(graphicsContext, 0, sizeof(graphicsContext));

    if (view == nullptr)
    {
        if (!hasExternalContent)
            d_stderr2("Failed to create Pugl view, everything will fail!");
        return;
    }

    puglSetMatchingBackendForCurrentBuild(view, hasExternalContent);
    puglSetHandle(view, this);

    puglSetViewHint(view, PUGL_RESIZABLE, resizable ? PUGL_TRUE : PUGL_FALSE);
    puglSetViewHint(view, PUGL_IGNORE_KEY_REPEAT, PUGL_FALSE);
   #if defined(DGL_USE_RGBA) && DGL_USE_RGBA
    puglSetViewHint(view, PUGL_DEPTH_BITS, 24);
   #else
    puglSetViewHint(view, PUGL_DEPTH_BITS, 16);
   #endif
    puglSetViewHint(view, PUGL_STENCIL_BITS, 8);

    // PUGL_SAMPLES ??
    puglSetEventFunc(view, puglEventCallback);

    // setting size triggers system-level calls, do it last
    puglSetSizeAndDefault(view, width, height);
}

bool Window::PrivateData::initPost()
{
    if (view == nullptr)
        return false;

    // create view now, as a few methods we allow devs to use require it
    if (puglRealize(view) != PUGL_SUCCESS)
    {
        puglFreeView(view);
        view = nullptr;
        d_stderr2("Failed to realize Pugl view, everything will fail!");
        return false;
    }

    if (isEmbed)
    {
        appData->oneWindowShown();
        puglShow(view, PUGL_SHOW_PASSIVE);
    }

    return true;
}

// -----------------------------------------------------------------------

void Window::PrivateData::close()
{
    DGL_DBG("Window close\n");
    // DGL_DBGp("Window close DBG %i %i %p\n", isEmbed, isClosed, appData);

    if (isEmbed || isClosed)
        return;

   #ifdef DGL_USE_FILE_BROWSER
    // this Window can go with it, but has to count as closed if that is only up to the callback
    const auto alive = idleAlive;
    const FileBrowserCallback callback(closeFileBrowser());
    if (!*alive || isClosed)
        return;
   #endif
    isClosed = true;
    hide();
    appData->oneWindowClosed();

    const auto ownerAlive = externalOwnerAlive.lock();
    if (ownerAlive && *ownerAlive && externalOwner->isVisible() && !externalOwner->getApp().isQuitting())
        externalOwner->focus();
}

// -----------------------------------------------------------------------

void Window::PrivateData::show()
{
    if (isVisible)
    {
        DGL_DBG("Window show matches current visible state, ignoring request\n");
        return;
    }
    if (isEmbed)
    {
        DGL_DBG("Window show cannot be called when embedded\n");
        return;
    }

    DGL_DBG("Window show called\n");

    if (view == nullptr)
    {
        // It counts as closed right away, or a program would wait for windows that nobody can close.
        appData->oneWindowShown();
        appData->oneWindowClosed();
        return;
    }

    if (isClosed)
    {
        isClosed = false;
        appData->oneWindowShown();

#if defined(DAF_OS_WINDOWS) || defined(DAF_OS_MAC)
        // A caller restoring saved bounds has already positioned the window.
        const PuglPoint initialPosition = puglGetPositionHint(view, PUGL_DEFAULT_POSITION);
        if (initialPosition.x == INT16_MIN || initialPosition.y == INT16_MIN)
        {
           #if defined(DAF_OS_WINDOWS)
            puglWin32ShowCentered(view);
           #else
            puglMacOSShowCentered(view);
           #endif
        }
        else
#endif
        puglShow(view, PUGL_SHOW_RAISE);
    }
    else
    {
#ifdef DAF_OS_WINDOWS
        puglWin32RestoreWindow(view);
#else
        puglShow(view, PUGL_SHOW_RAISE);
#endif
    }

    isVisible = true;
}

void Window::PrivateData::hide()
{
    if (isEmbed)
    {
        DGL_DBG("Window hide cannot be called when embedded\n");
        return;
    }
    if (! isVisible)
    {
        DGL_DBG("Window hide matches current visible state, ignoring request\n");
        return;
    }

    DGL_DBG("Window hide called\n");

    stopTextInput();

    if (modal.enabled)
        stopModal();

   #ifdef DGL_USE_FILE_BROWSER
    // this Window can go with it
    const auto alive = idleAlive;
    closeFileBrowser();
    if (!*alive)
        return;
   #endif

   #ifdef DGL_USE_WEB_VIEW
    if (webViewHandle != nullptr)
    {
        webViewDestroy(webViewHandle);
        webViewHandle = nullptr;
    }
   #endif

    puglHide(view);

    isVisible = false;
}

// -----------------------------------------------------------------------

void Window::PrivateData::focus()
{
    if (view == nullptr)
        return;

    const auto alive = idleAlive;
    if (! isEmbed)
        puglRaiseWindow(view);
    if (!*alive)
        return;

    puglGrabFocus(view);
    if (*alive && hasExternalContent)
    {
        externalFocusPending = true;
        puglWakeWorld(appData->world);
    }
}

void Window::PrivateData::hostOfferedKeyUsed(const bool used)
{
    hostKeyFilter.keyUsed(used);
}

void Window::PrivateData::hostOfferedKey(const bool press, const bool deliveredChar)
{
#ifdef DAF_OS_WINDOWS
    // The time of the message the host is processing, which is the time the native copy of the
    // key will carry if the host dispatches it to this window afterwards.
    hostKeyFilter.keyOffered(press, static_cast<uint32_t>(GetMessageTime()), deliveredChar);
#else
    // Only Win32 hosts are known to hand a key over twice.
    (void)press;
    (void)deliveredChar;
#endif
}

void Window::PrivateData::updateClickFocus()
{
#ifdef DAF_OS_WINDOWS
    const bool wants    = anyWidgetWantsKeyboardFocus();
    const bool hasFocus = puglHasFocus(view);

    if (clickFocus.pending)
    {
        if (! hasFocus)
        {
            // the focus went elsewhere already, nothing to give back
            clickFocus.pending = false;
        }
        else if (puglWin32IsMouseButtonDown())
        {
            // leave the focus alone while the click (a drag, say) is still going on
            clickFocus.idles = 0;
        }
        else if (++clickFocus.idles >= 2)
        {
            // Two idles after the release a frame has handled the click, so a widget it activated,
            // a text field say, now says it wants the keyboard.
            clickFocus.pending = false;

            if (wants)
                clickFocus.owned = true;
            else
                puglWin32ReturnFocus(view);
        }
    }
    else if (wants != clickFocus.widgetsWanted)
    {
        if (wants)
        {
            // A widget started wanting the keyboard without a click, take the focus for it, but
            // only while the host window is the active one, never to steal it from another app.
            if (! hasFocus && puglWin32IsInActiveWindow(view))
            {
                puglGrabFocus(view);
                clickFocus.owned = true;
            }
        }
        else if (hasFocus && clickFocus.owned)
        {
            // editing is over, the host gets its shortcuts back
            clickFocus.owned = false;
            puglWin32ReturnFocus(view);
        }
    }

    clickFocus.widgetsWanted = wants;
#endif
}

bool Window::PrivateData::anyWidgetWantsKeyboardFocus()
{
#ifndef DAF_TEST_WINDOW_CPP
    FOR_EACH_TOP_LEVEL_WIDGET(it)
    {
        if ((*it)->pData->anyVisibleWantsKeyboardFocus())
            return true;
    }
#endif

    return false;
}

// -----------------------------------------------------------------------

void Window::PrivateData::setResizable(const bool resizable)
{
    DAF_SAFE_ASSERT_RETURN(! isEmbed,);

    DGL_DBG("Window setResizable called\n");

    if (view != nullptr)
        puglSetResizable(view, resizable);
}

static uint scaleSizeLimit(const uint limit, const double factor) noexcept
{
    return limit != 0 ? d_roundToUnsignedInt(std::max(1.0, std::min<double>(INT16_MAX, limit * factor))) : 0;
}

Size<uint> Window::PrivateData::scaleGeometrySize(const uint width, const uint height) const noexcept
{
    const double factor = autoScaling ? scaleFactor : 1.0;
    return Size<uint>(scaleSizeLimit(width, factor), scaleSizeLimit(height, factor));
}

Size<uint> Window::PrivateData::effectiveMaximumSize(const Size<uint>& minimum) const noexcept
{
    const Size<uint> maximum = scaleGeometrySize(maxWidth, maxHeight);
    return Size<uint>(maxWidth != 0 ? std::max(maximum.getWidth(), minimum.getWidth()) : 0,
                      maxHeight != 0 ? std::max(maximum.getHeight(), minimum.getHeight()) : 0);
}

void Window::PrivateData::updateGeometryConstraints()
{
    if (view == nullptr)
        return;

    const Size<uint> minimum = scaleGeometrySize(minWidth, minHeight);
    const Size<uint> maximum = effectiveMaximumSize(minimum);
    const bool scaleWithOutput = autoScaling && maxWidth != 0 && followsPuglScaleFactor
                              && getenv("DAF_SCALE_FACTOR") == nullptr;
    puglSetGeometryConstraints(view, minimum.getWidth(), minimum.getHeight(), keepAspectRatio,
                               maximum.getWidth(), maximum.getHeight(), scaleWithOutput);
}

// -----------------------------------------------------------------------

bool Window::PrivateData::setScaleFactor(const double newScaleFactor)
{
    DAF_SAFE_ASSERT_RETURN(newScaleFactor > 0.0, false);

    /* The host now owns the scale factor. Stop following pugl's, or the next configure event
       (Wayland) would put pugl's factor back and report a second change while the window keeps
       the host-scaled size. This applies even when the factor is unchanged: it is still the
       host's choice from here on. */
    const bool scaleOwnershipChanged = followsPuglScaleFactor;
    followsPuglScaleFactor = false;

    if (d_isEqual(scaleFactor, newScaleFactor))
    {
        if (scaleOwnershipChanged)
            updateGeometryConstraints();
        return false;
    }

    const double oldScaleFactor = scaleFactor;
    scaleFactor = newScaleFactor;
    nativeScaleChangePending = false;

    /* An auto-scaling window is sized as its unscaled minimum times the scale factor, and pugl was
       handed that product as the minimum size. Both now carry the old factor: rescale them by the
       ratio between the two factors, so it lands exactly once whatever size the user left the
       window at. The configure event that follows derives autoScaleFactor from the new size.
       Windows that do not auto-scale leave their size to the application, which is told about the
       new factor through onScaleFactorChanged below. */
    if (autoScaling && view != nullptr && minWidth != 0 && minHeight != 0 && d_isNotZero(oldScaleFactor))
    {
        updateGeometryConstraints();

        const double ratio = newScaleFactor / oldScaleFactor;
        const Size<uint> size(self->getSize());

        if (size.isValid())
            self->setSize(d_roundToUnsignedInt(size.getWidth() * ratio),
                          d_roundToUnsignedInt(size.getHeight() * ratio));
    }

    self->onScaleFactorChanged(scaleFactor);
    return true;
}

// --------------------------------------------------------------------------------------------------------------------

const GraphicsContext& Window::PrivateData::getGraphicsContext() const noexcept
{
    return reinterpret_cast<const GraphicsContext&>(graphicsContext);
}

// -----------------------------------------------------------------------

void Window::PrivateData::reportScaleChange()
{
    if (!nativeScaleChangePending)
        return;

    nativeScaleChangePending = false;
    self->onScaleFactorChanged(scaleFactor);
}

void Window::PrivateData::idleCallback()
{
    const std::shared_ptr<bool> alive(idleAlive);
    if (hasExternalContent)
    {
        if (reshapePending)
        {
            reshapePending = false;
            self->onReshape(reshapeWidth, reshapeHeight);
            if (!*alive) return;
        }
        const bool visible = isVisible && view != nullptr && puglGetVisible(view);
        if (reportedExternalVisibility != visible)
        {
            reportedExternalVisibility = visible;
            static_cast<ExternalEditorWindow*>(self)->onContentVisibilityChanged(visible);
            if (!*alive) return;
        }
        if (externalFocusPending)
        {
            externalFocusPending = false;
            if (visible && puglHasFocus(view))
                puglFocusExternalContent(view);
            if (!*alive) return;
        }
    }
    if (const auto callback = frameCallback)
    {
        double time = 0.0, refreshRate = 0.0;
        if (!waitingForClipboardEvents && puglTakeFrame(view, time, refreshRate))
        {
            (*callback)(time, refreshRate);
            if (!*alive) return;
        }
    }

    reportScaleChange();
    if (!*alive) return;

    if (!isEmbed && view != nullptr)
    {
        const PuglViewStyleFlags state = puglGetViewStyle(view) & kWindowStateMask;
        if (reportedWindowState != state)
        {
            reportedWindowState = state;
            // Run after the backend has processed the configure. The callback can close or
            // destroy the Window without invalidating a view the backend is still using.
            self->onWindowStateChanged();
            if (!*alive) return;
        }
    }

#ifdef DAF_OS_WINDOWS
    if (isEmbed && grabsFocusOnClick && view != nullptr)
        updateClickFocus();
    if (!*alive) return;
#endif

    const std::shared_ptr<PuglFileDrag> drag(fileDrag);
    if (drag)
    {
        const bool active = drag->idle();
        if (!*alive) return;
        if (!active) fileDrag.reset();
        if (active) appData->needsTimedIdle = true;
    }

#ifdef DGL_USE_FILE_BROWSER
    if (fileBrowserHandle != nullptr)
    {
        const bool ready = fileBrowserIdle(fileBrowserHandle);
        if (!*alive) return;
        if (!ready) appData->needsTimedIdle = true;
        if (ready)
        {
            {
                // The paths belong to the dialog. The callback can open another one or destroy this Window, which can
                // also go with it.
                const std::unique_ptr<FileBrowserData, void(*)(FileBrowserHandle)> browser(fileBrowserHandle,
                                                                                           fileBrowserClose);
                FileBrowserCallback callback;
                callback.swap(fileBrowserCallback);
                fileBrowserHandle = nullptr;
                if (callback)
                    callback(fileBrowserGetResult(browser.get()));
                else
                    self->onFileSelected(fileBrowserGetPath(browser.get()));
            }
            if (!*alive) return;
        }
    }
#endif

#ifdef DGL_USE_WEB_VIEW
    if (webViewHandle != nullptr)
    {
        webViewIdle(webViewHandle);
       #if defined(DAF_OS_LINUX) && defined(HAVE_X11)
        // The child uses shared memory for messages and sends no native window event.
        // A message callback can pump the application loop or destroy this window.
        if (*alive && webViewHandle != nullptr)
            appData->needsTimedIdle = true;
       #endif
    }
#endif
}

// -----------------------------------------------------------------------
// idle callback stuff

bool Window::PrivateData::addIdleCallback(IdleCallback* const callback, const uint timerFrequencyInMs)
{
    if (ignoreIdleCallbacks || view == nullptr)
        return false;

    if (timerFrequencyInMs == 0)
    {
        appData->idleCallbacks.push_back(callback);
        return true;
    }

    return puglStartTimer(view, (uintptr_t)callback, static_cast<double>(timerFrequencyInMs) / 1000.0) == PUGL_SUCCESS;
}

bool Window::PrivateData::removeIdleCallback(IdleCallback* const callback)
{
    if (ignoreIdleCallbacks || view == nullptr)
        return false;

    if (appData->idleCallbacks.contains(callback))
    {
        appData->idleCallbacks.remove(callback);
        return true;
    }

    return puglStopTimer(view, (uintptr_t)callback) == PUGL_SUCCESS;
}

#ifdef DGL_USE_FILE_BROWSER
// -----------------------------------------------------------------------
// file browser dialog

bool Window::PrivateData::openFileBrowser(const FileBrowserOptions& options, FileBrowserCallback callback)
{
    // This Window can go with the last dialog. On Windows, closing one and making one also let other threads and
    // programs send it messages. What comes of those can destroy or close it, or open another dialog, which then stays.
    const auto alive = idleAlive;
    const uint request = fileBrowserRequest + 1; // what closeFileBrowser() makes it
    closeFileBrowser();
    if (!*alive || request != fileBrowserRequest)
        return false;

    FileBrowserOptions options2 = options;

    if (view == nullptr)
        return false;

    if (options2.title == nullptr)
        options2.title = puglGetViewString(view, PUGL_WINDOW_TITLE);

    options2.className = puglGetViewString(view, PUGL_CLASS_NAME);

    const FileBrowserHandle browser = fileBrowserCreate(isEmbed,
                                                        puglGetNativeView(view),
                                                        autoScaling ? autoScaleFactor : scaleFactor,
                                                        options2
                                                       #ifdef DGL_RUNTIME_BACKEND
                                                        , DGL_VIEW_IS_X11(view)
                                                       #endif
                                                        );

    if (browser == nullptr)
        return false;

    if (!*alive || request != fileBrowserRequest)
    {
        fileBrowserClose(browser);
        return false;
    }

    fileBrowserHandle = browser;
    fileBrowserCallback = std::move(callback);
    appData->needsTimedIdle = true;
    return true;
}

Window::PrivateData::FileBrowserCallback Window::PrivateData::closeFileBrowser()
{
    FileBrowserCallback callback;
    callback.swap(fileBrowserCallback);
    ++fileBrowserRequest;

    if (const FileBrowserHandle browser = fileBrowserHandle)
    {
        fileBrowserHandle = nullptr;
        fileBrowserClose(browser);
    }

    return callback;
}
#endif // DGL_USE_FILE_BROWSER

#ifdef DGL_USE_WEB_VIEW
// -----------------------------------------------------------------------
// file browser dialog

bool Window::PrivateData::createWebView(const char* const url, const DGL_NAMESPACE::WebViewOptions& options)
{
    if (view == nullptr)
        return false;

    if (webViewHandle != nullptr)
    {
        webViewDestroy(webViewHandle);
        webViewHandle = nullptr;
    }

   #ifdef DGL_RUNTIME_BACKEND
    // The Linux web view is an X11 window reparented into the view, which a Wayland view cannot host,
    // so it is unavailable there, as it is in a Wayland-only build.
    if (DGL_VIEW_IS_WAYLAND(view))
        return false;
   #endif

    const PuglArea size = puglGetSizeHint(view, PUGL_CURRENT_SIZE);
    uint initialWidth = size.width - options.offset.x;
    uint initialHeight = size.height - options.offset.y;

    webViewOffset = Point<int>(options.offset.x, options.offset.y);

    webViewHandle = webViewCreate(url,
                                  puglGetNativeView(view),
                                  initialWidth,
                                  initialHeight,
                                  autoScaling ? autoScaleFactor : scaleFactor,
                                  options);

   #if defined(DAF_OS_LINUX) && defined(HAVE_X11)
    if (webViewHandle != nullptr)
        appData->needsTimedIdle = true;
   #endif
    return webViewHandle != nullptr;
}
#endif // DGL_USE_WEB_VIEW

// -----------------------------------------------------------------------
// icon

// A program can set the icon while its static objects are constructed, before any of this file's would be.
Window::PrivateData::DefaultIcon& Window::PrivateData::getDefaultIcon()
{
    static DefaultIcon icon;
    return icon;
}

void Window::PrivateData::applyDefaultIcon()
{
    const DefaultIcon& icon(getDefaultIcon());

    if (! icon.sizes.empty())
    {
        puglSetIcon(view, icon.sizes.data(), icon.sizes.size());
        return;
    }

    // the icon a standalone program was built with, which a plugin in a host has no claim to
    if (! appData->isStandalone)
        return;

   #if defined(DAF_OS_WINDOWS)
   # ifndef DGL_WINDOWS_ICON_ID
   #  define DGL_WINDOWS_ICON_ID 1
   # endif
    puglWin32SetIconFromExecutable(view, DGL_WINDOWS_ICON_ID);
   #elif defined(DGL_USING_X11)
    if (DGL_VIEW_IS_X11(view))
        puglX11SetBuildIcon(view);
   #endif
}

// -----------------------------------------------------------------------
// modal handling

void Window::PrivateData::startModal()
{
    DGL_DBG("Window modal loop starting...");
    DAF_SAFE_ASSERT_RETURN(modal.parent != nullptr, show());

    // Without a view nothing would open, nor end the modal mode again.
    if (view != nullptr)
    {
        // activate modal mode for this window
        modal.enabled = true;

        // make parent give focus to us
        modal.parent->stopTextInput();
        modal.parent->modal.child = this;
    }

    // make sure both parent and ourselves are visible
    modal.parent->show();
    show();

#ifdef DAF_OS_MAC
    if (view != nullptr && modal.parent->view != nullptr)
        puglMacOSAddChildWindow(modal.parent->view, view);
#endif

    DGL_DBG("Ok\n");
}

void Window::PrivateData::stopModal()
{
    DGL_DBG("Window modal loop stopping...");

    // deactivate modal mode
    modal.enabled = false;

    // safety checks, make sure we have a parent and we are currently active as the child to give focus to
    PrivateData* const parent = modal.parent;
    const auto parentAlive = modal.parentAlive.lock();
    if (!parentAlive || !*parentAlive || parent->modal.child != this)
        return;

#ifdef DAF_OS_MAC
    if (view != nullptr && parent->view != nullptr)
        puglMacOSRemoveChildWindow(parent->view, view);
#endif

    // stop parent from giving focus to us, so it behaves like normal
    parent->modal.child = nullptr;

    // Refocus on close, but do not dispatch widget callbacks from the dialog destructor.
    if (*idleAlive && !parent->isClosed)
    {
        const Widget::MotionEvent ev;
        parent->onPuglMotion(ev);
        if (*parentAlive)
            parent->focus();
    }

    DGL_DBG("Ok\n");
}

void Window::PrivateData::runAsModal(const bool blockWait)
{
    DGL_DBGp("Window::PrivateData::runAsModal %i\n", blockWait);
    startModal();

    if (blockWait)
    {
        DAF_SAFE_ASSERT_RETURN(appData->isStandalone,);

        // A callback in this nested loop can close and destroy the dialog.
        const auto alive = idleAlive;
        while (isVisible && modal.enabled)
        {
            appData->idle(10);
            if (!*alive)
                return;
        }

        stopModal();
    }
    else
    {
        appData->idle(0);
    }
}

// -----------------------------------------------------------------------
// pugl events

void Window::PrivateData::updateRestoredBounds(const PuglConfigureEvent& configure) noexcept
{
    if (isEmbed || configure.width == 0 || configure.height == 0)
        return;

    hasReportedPosition = true;

    if ((configure.style & kWindowStateMask) != 0)
    {
       #ifdef DAF_OS_MAC
        // A zoom is animated as a live resize, and its steps are not bounds to restore.
        if (settledBounds.getWidth() != 0)
            restoredBounds = settledBounds;
       #endif
        return;
    }

    restoredBounds.setRectangle(Rectangle<int>(configure.x, configure.y, configure.width, configure.height));

   #ifdef DAF_OS_MAC
    if ((configure.style & PUGL_VIEW_STYLE_RESIZING) == 0)
        settledBounds = restoredBounds;
   #endif
}

void Window::PrivateData::onPuglConfigure(const uint width, const uint height)
{
    DAF_SAFE_ASSERT_INT2_RETURN(width > 1 && height > 1, width, height,);

    DGL_DBGp("PUGL: onReshape : %d %d\n", width, height);

   #ifdef DGL_USING_WAYLAND
    const bool followsDisplayScale = DGL_VIEW_IS_WAYLAND(view);
   #elif defined(DAF_OS_MAC) || defined(DAF_OS_WINDOWS)
    const bool followsDisplayScale = !isEmbed;
   #endif
   #if defined(DGL_USING_WAYLAND) || defined(DAF_OS_MAC) || defined(DAF_OS_WINDOWS)
    if (followsPuglScaleFactor && followsDisplayScale)
    {
        const double nextScaleFactor = DGL_NAMESPACE::getScaleFactor(view) * nativeScaleMultiplier;

        if (d_isNotEqual(scaleFactor, nextScaleFactor))
        {
            scaleFactor = nextScaleFactor;
           #ifdef DGL_USING_WAYLAND
            if (autoScaling && maxWidth != 0)
                updateGeometryConstraints();
            self->onScaleFactorChanged(scaleFactor);
           #else
            if (autoScaling)
                updateGeometryConstraints();
            // The callback runs after native dispatch, so it can retire the window.
            nativeScaleChangePending = true;
           #ifdef DAF_OS_WINDOWS
            /* While the user drags the window, Windows runs a loop of its own and idle has to wait for its end.
               A posted message arrives in that loop too. */
            PuglEvent report = {};
            report.client.type = PUGL_CLIENT;
            puglSendEvent(view, &report);
           #endif
           #endif
        }
    }
   #endif

    if (hasExternalContent)
    {
        reshapePending = true;
        reshapeWidth = width;
        reshapeHeight = height;
        return;
    }

    // No graphics context work here: pugl dispatches configure events without entering the view's
    // context, so the context is created from the expose handler instead (see onPuglExpose).

    if (autoScaling)
    {
        const double scaleHorizontal = width  / static_cast<double>(minWidth);
        const double scaleVertical   = height / static_cast<double>(minHeight);
        autoScaleFactor = scaleHorizontal < scaleVertical ? scaleHorizontal : scaleVertical;
    }
    else
    {
        autoScaleFactor = 1.0;
    }

    updateTextInputCursor();

    const uint uwidth = d_roundToUnsignedInt(width / autoScaleFactor);
    const uint uheight = d_roundToUnsignedInt(height / autoScaleFactor);

   #ifdef DGL_USE_WEB_VIEW
    if (webViewHandle != nullptr)
        webViewResize(webViewHandle,
                      uwidth - webViewOffset.getX(),
                      uheight - webViewOffset.getY(),
                      autoScaling ? autoScaleFactor : scaleFactor);
   #endif

    /* Hand the size to onReshape from the expose handler rather than from here. The default
     * onReshape sets up the drawing state, which needs the graphics context to be current, and
     * pugl dispatches configure events outside of it: nothing set up here would land. Overrides
     * that do their own graphics setup have the same requirement, so they move with it.
     */
    reshapePending = true;
    reshapeWidth = uwidth;
    reshapeHeight = uheight;

#ifndef DAF_TEST_WINDOW_CPP
    FOR_EACH_TOP_LEVEL_WIDGET(it)
    {
        TopLevelWidget* const widget = *it;

        /* Some special care here, we call Widget::setSize instead of the TopLevelWidget one.
         * This is because we want TopLevelWidget::setSize to handle both window and widget size,
         * but we dont want to change window size here, because we are the window..
         * So we just call the Widget specific method manually.
         *
         * Alternatively, we could expose a resize function on the pData, like done with the display function.
         * But there is nothing extra we need to do in there, so this works fine.
         */
        ((Widget*)widget)->setSize(uwidth, uheight);
    }
#endif

    // always repaint after a resize
    puglObscureView(view);
}

void Window::PrivateData::onPuglExpose()
{
    if (hasExternalContent)
        return;

    // DGL_DBG("PUGL: onPuglExpose\n");

   #ifndef DAF_TEST_WINDOW_CPP
    /* Created here and not on configure, which pugl dispatches outside of the context. There,
     * nothing of this view's is current (Windows: glCreateShader returned 0 and asserted), or a
     * different view's or the host's context is, which would then own this window's objects.
     */
    createContextIfNeeded();
   #endif

    /* The graphics context is current here, and this is the only event where pugl promises that,
     * so the drawing state a resize invalidates is set up now, before anything is drawn with it.
     * Once per configure event: the state persists across exposes, exactly as it did when this
     * ran from the configure handler.
     */
    if (reshapePending)
    {
        reshapePending = false;
        self->onReshape(reshapeWidth, reshapeHeight);
    }

    puglOnDisplayPrepare(view);

#ifndef DAF_TEST_WINDOW_CPP
    if (! startContext())
        return;

    FOR_EACH_TOP_LEVEL_WIDGET(it)
    {
        TopLevelWidget* const widget(*it);

        if (widget->isVisible())
            widget->pData->display();
    }

    if (hostCoverAlpha > 0.f)
        drawHostCover(hostCoverAlpha);

    if (char* const filename = filenameToRenderInto)
    {
        const PuglArea size = puglGetSizeHint(view, PUGL_CURRENT_SIZE);
        filenameToRenderInto = nullptr;
        renderToPicture(filename, getGraphicsContext(), size.width, size.height);
        std::free(filename);
    }

    endContext();
    ++completedDisplayCount;
#endif
}

bool Window::PrivateData::onPuglClose()
{
    DGL_DBG("PUGL: onClose\n");

    const auto alive = idleAlive;
    // if we are running as standalone we can prevent closing in certain conditions
    if (appData->isStandalone)
    {
        // a child window is active, gives focus to it
        if (modal.child != nullptr)
        {
            modal.child->focus();
            return false;
        }

        // ask window if we should close
        if (!self->onClose() || !*alive)
            return false;
    }

    if (modal.enabled)
        stopModal();
    if (!*alive)
        return false;

    if (modal.child != nullptr)
    {
        modal.child->close();
        if (!*alive)
            return false;
        modal.child = nullptr;
    }

    close();
    return *alive;
}

void Window::PrivateData::onPuglFocus(const bool focus, const CrossingMode mode)
{
    DGL_DBGp("onPuglFocus : %i %i | %i\n", focus, mode, isClosed);

    if (isClosed)
        return;

    if (modal.child != nullptr)
        return modal.child->focus();

    if (hasExternalContent)
        externalFocusPending = focus;

    const auto alive = idleAlive;
    self->onFocus(focus, mode);
    if (!*alive)
        return;

#ifndef DAF_TEST_WINDOW_CPP
    Widget::FocusEvent ev;
    ev.focus = focus;
    ev.mode  = mode;

    FOR_EACH_TOP_LEVEL_WIDGET(it)
    {
        TopLevelWidget* const widget(*it);

        widget->onFocusChanged(ev);
    }
#endif
}

bool Window::PrivateData::onPuglKey(const Widget::KeyboardEvent& ev)
{
    DGL_DBGp("onPuglKey : %i %u %u\n", ev.press, ev.key, ev.keycode);

    Widget* const first = textInputOwner;
    if (modal.child == nullptr && first != nullptr)
    {
        const auto alive = idleAlive;
        if (first->onKeyboard(ev) || !*alive)
            return true;
    }

    // The owner can open a modal child while handling the key.
    if (modal.child != nullptr)
    {
        modal.child->focus();
        return true;
    }

#ifndef DAF_TEST_WINDOW_CPP
    const Widget::PrivateData::KeyboardPropagation propagation(ev, first);
    FOR_EACH_TOP_LEVEL_WIDGET_INV(rit)
    {
        TopLevelWidget* const widget(*rit);

        if (widget != first && widget->isVisible() && widget->onKeyboard(ev))
            return true;
    }
#endif

    return false;
}

void Window::PrivateData::onPuglText(const Widget::CharacterInputEvent& ev)
{
    DGL_DBGp("onPuglText : %u %u %s\n", ev.keycode, ev.character, ev.string);

    if (modal.child != nullptr)
        return modal.child->focus();

    if (textInputOwner != nullptr)
    {
        textInputOwner->onTextInput(Widget::TextInputEvent{false, ev.string, -1, -1});
        return;
    }

#ifndef DAF_TEST_WINDOW_CPP
    FOR_EACH_TOP_LEVEL_WIDGET_INV(rit)
    {
        TopLevelWidget* const widget(*rit);

        if (widget->isVisible() && widget->onCharacterInput(ev))
            break;
    }
#endif
}

bool Window::PrivateData::startTextInput(Widget& owner, const Rectangle<int>& cursor, const bool replaceOwner)
{
    if (view == nullptr || hasExternalContent || modal.child != nullptr)
        return false;

    if (textInputOwner != &owner)
    {
        if (!replaceOwner && textInputOwner != nullptr)
            return false;
        stopTextInput();
        textInputOwner = &owner;
        owner.pData->textInputWindow = self;
    }

    textInputCursor = cursor;
    updateTextInputCursor();
    return true;
}

void Window::PrivateData::stopTextInput()
{
    if (textInputOwner == nullptr)
        return;

    textInputOwner->pData->textInputWindow = nullptr;
    ++textInputOwner->pData->textInputGeneration;
    textInputOwner = nullptr;
    puglSetTextInput(view, false, PuglRect{});
}

void Window::PrivateData::stopTextInputIn(const Widget& ancestor)
{
    for (const Widget* widget = textInputOwner; widget != nullptr; widget = widget->pData->parentWidget)
        if (widget == &ancestor)
            return stopTextInput();
}

void Window::PrivateData::updateTextInputCursor()
{
    if (textInputOwner == nullptr)
        return;

    const auto toPixels = [this](const int value) -> int32_t {
        const double pixels = std::round(value * autoScaleFactor);
        return static_cast<int32_t>(std::max<double>(INT32_MIN, std::min<double>(INT32_MAX, pixels)));
    };
    puglSetTextInput(view, true, PuglRect{toPixels(textInputCursor.getX()),
                                        toPixels(textInputCursor.getY()),
                                        std::max<int32_t>(1, toPixels(textInputCursor.getWidth())),
                                        std::max<int32_t>(1, toPixels(textInputCursor.getHeight()))});
}

void Window::PrivateData::onPuglMouse(const Widget::MouseEvent& ev)
{
    DGL_DBGp("onPuglMouse : %i %i %f %f\n", ev.button, ev.press, ev.pos.getX(), ev.pos.getY());

    if (modal.child != nullptr)
        return modal.child->focus();

    FOR_EACH_TOP_LEVEL_WIDGET_INV(rit)
    {
        TopLevelWidget* const widget(*rit);

        if (widget->isVisible() && widget->onMouse(ev))
            break;
    }
}

void Window::PrivateData::onPuglMotion(const Widget::MotionEvent& ev)
{
    DGL_DBGp("onPuglMotion : %f %f\n", ev.pos.getX(), ev.pos.getY());

    if (modal.child != nullptr)
        return modal.child->focus();

#ifndef DAF_TEST_WINDOW_CPP
    FOR_EACH_TOP_LEVEL_WIDGET_INV(rit)
    {
        TopLevelWidget* const widget(*rit);

        if (widget->isVisible() && widget->onMotion(ev) && ! ev.leftWindow())
            break;
    }
#endif
}

bool Window::PrivateData::finishInteractiveRequest(const PuglStatus status) noexcept
{
    if (status != PUGL_SUCCESS)
        return false;

    // The compositor may take the pointer grab and consume the release. A subsequent leave
    // should reach the widgets even when the backend never gets that release.
    heldButtons &= ~lastPressedButtonMask;
    return true;
}

void Window::PrivateData::onPuglScroll(const Widget::ScrollEvent& ev)
{
    DGL_DBGp("onPuglScroll : %f %f %f %f\n", ev.pos.getX(), ev.pos.getY(), ev.delta.getX(), ev.delta.getY());

    if (modal.child != nullptr)
        return modal.child->focus();

    FOR_EACH_TOP_LEVEL_WIDGET_INV(rit)
    {
        TopLevelWidget* const widget(*rit);

        if (widget->isVisible() && widget->onScroll(ev))
            break;
    }
}

const void* Window::PrivateData::getClipboard(size_t& dataSize)
{
    if (view == nullptr)
    {
        dataSize = 0;
        return nullptr;
    }

    clipboardTypeId = 0;
    waitingForClipboardData = true,
    waitingForClipboardEvents = true;

    // begin clipboard dance here
    if (puglPaste(view) != PUGL_SUCCESS)
    {
        dataSize = 0;
        waitingForClipboardEvents = false;
        return nullptr;
    }

   #if defined(DGL_USING_X11)
    if (DGL_VIEW_IS_X11(view))
    {
        // wait for type request, clipboardTypeId must be != 0 to be valid
        int retry = static_cast<int>(2 / 0.03);
        while (clipboardTypeId == 0 && waitingForClipboardData && --retry >= 0)
        {
            if (puglX11UpdateWithoutExposures(appData->world) != PUGL_SUCCESS)
                break;
        }
    }
   #endif
   #if defined(DGL_USING_WAYLAND)
    if (DGL_VIEW_IS_WAYLAND(view))
    {
        // same dance as X11: pump events without exposing until the offer types are known.
        // On Wayland the offer is usually already in hand (wl_data_device.selection arrives ahead of
        // time), so puglPaste dispatches PUGL_DATA_OFFER synchronously and this loop exits immediately.
        int retry = static_cast<int>(2 / 0.03);
        while (clipboardTypeId == 0 && waitingForClipboardData && --retry >= 0)
        {
            if (puglWaylandUpdateWithoutExposures(appData->world) != PUGL_SUCCESS)
                break;
        }
    }
   #endif

    if (clipboardTypeId == 0)
    {
        dataSize = 0;
        waitingForClipboardEvents = false;
        return nullptr;
    }

   #if defined(DGL_USING_X11)
    if (DGL_VIEW_IS_X11(view))
    {
        // wait for actual data (assumes offer was accepted)
        int retry = static_cast<int>(2 / 0.03);
        while (waitingForClipboardData && --retry >= 0)
        {
            if (puglX11UpdateWithoutExposures(appData->world) != PUGL_SUCCESS)
                break;
        }
    }
   #endif
    // NOTE: no second wait on Wayland. puglAcceptOffer performs the pipe transfer inline and
    // dispatches PUGL_DATA before it returns, so by the time puglPaste above has returned the data
    // is either in hand or the attempt has already failed. Pumping events here would just burn 2
    // seconds waiting for an event that can no longer arrive.

    if (clipboardTypeId == 0)
    {
        dataSize = 0;
        waitingForClipboardEvents = false;
        return nullptr;
    }

    waitingForClipboardEvents = false;
    return puglGetClipboard(view, clipboardTypeId - 1, &dataSize);
}

uint32_t Window::PrivateData::onClipboardDataOffer()
{
    DGL_DBG("onClipboardDataOffer\n");

    if ((clipboardTypeId = self->onClipboardDataOffer()) != 0)
        return clipboardTypeId;

    // stop waiting for data, it was rejected
    waitingForClipboardData = false;
    return 0;
}

void Window::PrivateData::onClipboardData(const uint32_t typeId)
{
    if (clipboardTypeId != typeId)
        clipboardTypeId = 0;

    waitingForClipboardData = false;
}

// -----------------------------------------------------------------------
// file drops

PuglStatus Window::PrivateData::onPuglFileDrag(const PuglDropEvent& event, const bool refuse)
{
    if (event.type == PUGL_DRAG_LEAVE)
    {
        if (fileDragInside)
        {
            fileDragInside = false;
            self->onFileDragLeave();
        }
        return PUGL_SUCCESS;
    }

    // Refused without asking while a modal child has the input, as the mouse is. A drop that still
    // arrives ends the drag for a window that had the enter.
    if (refuse || modal.child != nullptr || ! acceptingFileDrops || event.numFiles == 0)
    {
        if (event.type == PUGL_DROP && fileDragInside)
        {
            fileDragInside = false;
            self->onFileDragLeave();
        }
        return PUGL_FAILURE;
    }

    Window::FileDropEvent ev;
    ev.files    = event.files;
    ev.numFiles = event.numFiles;
    ev.mod      = event.mods;
    ev.time     = d_roundToUnsignedInt(event.time * 1000.0);

    // the coordinates top-level widgets get mouse events in, see TopLevelWidget::PrivateData::mouseEvent
    if (autoScaling)
        ev.pos = Point<double>(event.x / autoScaleFactor, event.y / autoScaleFactor);
    else
        ev.pos = Point<double>(event.x, event.y);

    if (event.type == PUGL_DROP)
    {
        if (! fileDragInside)
            return PUGL_FAILURE;

        fileDragInside = false;
        return self->onFileDrop(ev) ? PUGL_SUCCESS : PUGL_FAILURE;
    }

    // the Window may be deleted from inside its callback
    const std::shared_ptr<bool> alive(idleAlive);
    bool accepted;

    if (event.type == PUGL_DRAG_ENTER || ! fileDragInside)
    {
        fileDragInside = true;
        accepted = self->onFileDragEnter(ev);
    }
    else
    {
        accepted = self->onFileDragMove(ev);
    }

    if (*alive)
        fileDragAccepted = accepted;

    return accepted ? PUGL_SUCCESS : PUGL_FAILURE;
}

#if defined(DEBUG) && defined(DGL_DEBUG_EVENTS)
static int printEvent(const PuglEvent* event, const char* prefix, const bool verbose);
#endif

PuglStatus Window::PrivateData::puglEventCallback(PuglView* const view, const PuglEvent* const event)
{
    Window::PrivateData* const pData = (Window::PrivateData*)puglGetHandle(view);
#if defined(DEBUG) && defined(DGL_DEBUG_EVENTS)
    if (event->type != PUGL_TIMER && event->type != PUGL_EXPOSE && event->type != PUGL_MOTION) {
        printEvent(event, "pugl event: ", true);
    }
#endif

    // Kept ahead of the clipboard wait below, which drops button events.
    if (event->type == PUGL_BUTTON_PRESS || event->type == PUGL_BUTTON_RELEASE)
    {
        const uint32_t bit = event->button.button < 32 ? 1u << event->button.button : 0u;
        if (event->type == PUGL_BUTTON_PRESS)
        {
            pData->lastPressedButtonMask = bit;
            pData->heldButtons |= bit;
        }
        else
        {
            pData->heldButtons &= ~bit;
        }
    }

    // Under a host's cover the press is the host's, even while getClipboard() pumps events.
    if (event->type == PUGL_BUTTON_PRESS && pData->hostCoverBlocksInput)
    {
        ++pData->hostCoverPresses;
        return PUGL_SUCCESS;
    }

    // getClipboard() pumps events while it waits, with the Window's code still on the stack
    bool refuseFileDrag = false;

    if (pData->waitingForClipboardEvents)
    {
        switch (event->type)
        {
        case PUGL_DRAG_ENTER:
        case PUGL_DRAG_MOTION:
        case PUGL_DRAG_LEAVE:
        case PUGL_DROP:
            refuseFileDrag = true;
            break;
        case PUGL_UPDATE:
        case PUGL_EXPOSE:
        case PUGL_FOCUS_IN:
        case PUGL_FOCUS_OUT:
        case PUGL_KEY_PRESS:
        case PUGL_KEY_RELEASE:
        case PUGL_TEXT:
        case PUGL_TEXT_PREEDIT:
        case PUGL_TEXT_COMMIT:
        case PUGL_POINTER_IN:
        case PUGL_POINTER_OUT:
        case PUGL_BUTTON_PRESS:
        case PUGL_BUTTON_RELEASE:
        case PUGL_MOTION:
        case PUGL_SCROLL:
        case PUGL_CLIENT:
        case PUGL_TIMER:
        case PUGL_LOOP_ENTER:
        case PUGL_LOOP_LEAVE:
            return PUGL_SUCCESS;
        case PUGL_DATA_OFFER:
        case PUGL_DATA:
        case PUGL_DECORATION:
            break;
        default:
            d_stdout("Got event %d while waitingForClipboardEvents", event->type);
            break;
        }
    }

    switch (event->type)
    {
    ///< No event
    case PUGL_NOTHING:
        break;

    ///< View realized, a #PuglRealizeEvent
    case PUGL_REALIZE:
        if (! pData->isEmbed)
        {
           #ifdef DGL_USING_X11
            if (DGL_VIEW_IS_X11(view) && ! puglGetTransientParent(view))
                puglX11SetWindowType(view, pData->appData->isStandalone);
           #endif
            /* NOTE: nothing to do for Wayland here. It has no window-type atoms, and the closest
               equivalent -- the xdg_toplevel app id, which compositors key window rules, task list
               grouping and desktop-file icon matching off -- is already set by puglRealize from the
               very same world class name before this event is dispatched. */
            pData->applyDefaultIcon();
        }
        break;

    ///< View unrealizeed, a #PuglUnrealizeEvent
    case PUGL_UNREALIZE:
        break;

    ///< View configured, a #PuglConfigureEvent
    case PUGL_CONFIGURE:
        pData->updateRestoredBounds(event->configure);
        pData->onPuglConfigure(event->configure.width, event->configure.height);
        break;

    case PUGL_DECORATION:
        pData->self->onDecorationModeChanged(pData->self->getDecorationMode());
        break;

    ///< View ready to draw, a #PuglUpdateEvent
    case PUGL_UPDATE:
        break;

    ///< View must be drawn, a #PuglExposeEvent
    case PUGL_EXPOSE:
        // unused x, y, width, height (double)
        pData->onPuglExpose();
        break;

    ///< View will be closed, a #PuglCloseEvent
    case PUGL_CLOSE:
       #ifdef DAF_OS_MAC
        return pData->onPuglClose() ? PUGL_SUCCESS : PUGL_FAILURE;
       #else
        pData->onPuglClose();
        break;
       #endif

    ///< Keyboard focus entered view, a #PuglFocusEvent
    case PUGL_FOCUS_IN:
    ///< Keyboard focus left view, a #PuglFocusEvent
    case PUGL_FOCUS_OUT:
        if (event->type == PUGL_FOCUS_OUT)
            pData->clickFocus.owned = false;
        pData->onPuglFocus(event->type == PUGL_FOCUS_IN,
                           static_cast<CrossingMode>(event->focus.mode));
        break;

    ///< Key pressed, a #PuglKeyEvent
    case PUGL_KEY_PRESS:
    ///< Key released, a #PuglKeyEvent
    case PUGL_KEY_RELEASE:
    {
        // unused x, y, xRoot, yRoot (double)
        Widget::KeyboardEvent ev;
        ev.mod     = event->key.state;
        ev.flags   = event->key.flags;
        ev.time    = d_roundToUnsignedInt(event->key.time * 1000.0);
        ev.press   = event->type == PUGL_KEY_PRESS;
        ev.key     = event->key.key;
        ev.keycode = event->key.keycode;

        // keyboard events must always be lowercase
        if (ev.key >= 'A' && ev.key <= 'Z')
        {
            ev.key += 'a' - 'A'; // A-Z -> a-z
            ev.mod |= kModifierShift;
        }

       #ifdef DAF_OS_WINDOWS
        // The host already offered this very key message to the UI through the plugin format and
        // is now dispatching it here as well. The UI has had it, so it is not delivered again;
        // one the UI declined still goes on to the host as below. See HostKeyFilter.
        {
            bool declined = false;
            if (pData->hostKeyFilter.dropNativeKey(ev.press, static_cast<uint32_t>(GetMessageTime()), declined))
                return (declined && pData->isEmbed) ? PUGL_UNSUPPORTED : PUGL_SUCCESS;
        }
       #endif

        // An embedded UI that has no use for a key hands it to the host, so host shortcuts
        // keep working while the UI has the keyboard or, on X11, sits under the pointer.
        if (! pData->onPuglKey(ev))
        {
           #if defined(DAF_OS_WINDOWS)
            // The Win32 view sends the key message on to the host's top-level window. In a window
            // of our own, Alt and Space open the window's menu.
            return PUGL_UNSUPPORTED;
           #elif defined(DGL_USING_X11)
            if (pData->isEmbed && DGL_VIEW_IS_X11(view))
                puglX11ForwardKeyToParent(view, ev.press, ev.isRepeat(), event->key.keycode, event->key.state, ev.time);
           #elif defined(DAF_OS_MAC)
            // The Cocoa view passes the NSEvent up its responder chain on this status.
            if (pData->isEmbed)
                return PUGL_UNSUPPORTED;
           #endif
        }
        break;
    }

    ///< Character entered, a #PuglTextEvent
    case PUGL_TEXT:
    {
       #ifdef DAF_OS_WINDOWS
        // the character of a key dropped above, which the plugin format call delivered already
        if (pData->hostKeyFilter.dropNativeText())
            break;
       #endif

        // unused x, y, xRoot, yRoot (double)
        Widget::CharacterInputEvent ev;
        ev.mod       = event->text.state;
        ev.flags     = event->text.flags;
        ev.time      = d_roundToUnsignedInt(event->text.time * 1000.0);
        ev.keycode   = event->text.keycode;
        ev.character = event->text.character;
        std::strncpy(ev.string, event->text.string, sizeof(ev.string));
        pData->onPuglText(ev);
        break;
    }

    case PUGL_TEXT_PREEDIT:
    case PUGL_TEXT_COMMIT:
        if (pData->textInputOwner != nullptr && pData->modal.child == nullptr)
        {
            const PuglTextInputEvent& input = event->textInput;
            pData->textInputOwner->onTextInput(Widget::TextInputEvent{
                event->type == PUGL_TEXT_PREEDIT, input.utf8 != nullptr ? input.utf8 : "",
                input.cursorBegin, input.cursorEnd});
        }
        break;

    ///< Pointer entered view, a #PuglCrossingEvent
    case PUGL_POINTER_IN:
        break;
    ///< Pointer left view, a #PuglCrossingEvent
    case PUGL_POINTER_OUT:
    {
        // The widgets see a pointer that has left as a motion off every widget, at
        // -FLT_MAX, which Dear ImGui reads as no mouse, so hover and tooltips end. While a
        // button is held the pointer stays with the drag, whose motion keeps arriving.
        if (pData->heldButtons != 0)
            break;
        Widget::MotionEvent ev;
        ev.mod   = event->crossing.state;
        ev.flags = event->crossing.flags;
        ev.time  = d_roundToUnsignedInt(event->crossing.time * 1000.0);
        ev.pos   = Point<double>(-FLT_MAX, -FLT_MAX);
        ev.absolutePos = ev.pos;
        pData->onPuglMotion(ev);
        break;
    }

    ///< Mouse button pressed, a #PuglButtonEvent
    case PUGL_BUTTON_PRESS:
    ///< Mouse button released, a #PuglButtonEvent
    case PUGL_BUTTON_RELEASE:
    {
        Widget::MouseEvent ev;
        ev.mod    = event->button.state;
        ev.flags  = event->button.flags;
        // Windows reports signed milliseconds and uptime can exceed 32 bits.
        // Round first so the integer conversion wraps like the click clock.
        ev.time   = static_cast<uint32_t>(std::llround(event->button.time * 1000.0));
        ev.button = event->button.button + 1;
        ev.press  = event->type == PUGL_BUTTON_PRESS;
        ev.serial = event->button.serial;
        if (pData->autoScaling && 0)
        {
            const double scaleFactor = pData->autoScaleFactor;
            ev.pos = Point<double>(event->button.x / scaleFactor, event->button.y / scaleFactor);
        }
        else
        {
            ev.pos = Point<double>(event->button.x, event->button.y);
        }
        ev.absolutePos = ev.pos;

       #ifdef DAF_OS_WINDOWS
        // Win32 never gives a child window the keyboard on a click, and a CLAP or VST2 host has no
        // focus API to do it either, so an embedded UI would never see a key. Where the plugin
        // wrapper asked for it (grabsFocusOnClick), take the focus on a primary click, as a native
        // control would. Once the click is over the focus goes back to the host unless a widget
        // wants the keyboard, see ClickFocus; keys the UI does not use while it holds the focus
        // still go to the host, see PUGL_KEY_PRESS above.
        // Elsewhere the focus stays the host's to give, VST3 having IPlugView::onFocus for it.
        // Done before dispatching, so a modal child that claims the focus back in onPuglMouse
        // keeps it.
        if (ev.press && event->button.button == 0 && pData->isEmbed && pData->grabsFocusOnClick)
        {
            if (! puglHasFocus(view))
                puglGrabFocus(view);

            pData->clickFocus.pending = true;
            pData->clickFocus.idles   = 0;
        }
       #endif

        pData->onPuglMouse(ev);
        break;
    }

    ///< Pointer moved, a #PuglMotionEvent
    case PUGL_MOTION:
    {
        Widget::MotionEvent ev;
        ev.mod   = event->motion.state;
        ev.flags = event->motion.flags;
        ev.time  = d_roundToUnsignedInt(event->motion.time * 1000.0);
        if (pData->autoScaling && 0)
        {
            const double scaleFactor = pData->autoScaleFactor;
            ev.pos = Point<double>(event->motion.x / scaleFactor, event->motion.y / scaleFactor);
        }
        else
        {
            ev.pos = Point<double>(event->motion.x, event->motion.y);
        }
        ev.absolutePos = ev.pos;
        pData->onPuglMotion(ev);
        break;
    }

    ///< Scrolled, a #PuglScrollEvent
    case PUGL_SCROLL:
    {
        if (pData->hostCoverBlocksInput)
            break;

        Widget::ScrollEvent ev;
        ev.mod       = event->scroll.state;
        ev.flags     = event->scroll.flags;
        ev.time      = d_roundToUnsignedInt(event->scroll.time * 1000.0);
        if (pData->autoScaling && 0)
        {
            const double scaleFactor = pData->autoScaleFactor;
            ev.pos   = Point<double>(event->scroll.x / scaleFactor, event->scroll.y / scaleFactor);
            ev.delta = Point<double>(event->scroll.dx / scaleFactor, event->scroll.dy / scaleFactor);
        }
        else
        {
            ev.pos   = Point<double>(event->scroll.x, event->scroll.y);
            ev.delta = Point<double>(event->scroll.dx, event->scroll.dy);
        }
        ev.direction = static_cast<ScrollDirection>(event->scroll.direction);
        ev.precise = event->scroll.precise;
        ev.pixels = Point<double>(event->scroll.pixelX, event->scroll.pixelY);
        ev.absolutePos = ev.pos;
        pData->onPuglScroll(ev);
        break;
    }

    ///< Custom client message, a #PuglClientEvent
    case PUGL_CLIENT:
       #ifdef DAF_OS_WINDOWS
        pData->reportScaleChange();
       #endif
        break;

    ///< Timer triggered, a #PuglTimerEvent
    case PUGL_TIMER:
        if (IdleCallback* const idleCallback = reinterpret_cast<IdleCallback*>(event->timer.id))
            idleCallback->idleCallback();
        break;

    ///< Recursive loop left, a #PuglLoopLeaveEvent
    case PUGL_LOOP_ENTER:
        break;

    ///< Recursive loop left, a #PuglEventLoopLeave
    case PUGL_LOOP_LEAVE:
        break;

    ///< Data offered from clipboard, a #PuglDataOfferEvent
    case PUGL_DATA_OFFER:
        if (const uint32_t offerTypeId = pData->onClipboardDataOffer())
        {
            const PuglStatus status = puglAcceptOffer(view, &event->offer, offerTypeId - 1);
           #ifdef DGL_USING_WAYLAND
            // Wayland does the whole transfer inline and dispatches PUGL_DATA itself, so a failure
            // here is final: no later event will clear the wait, and getClipboard would otherwise
            // hand back a type id with no data behind it. The X11 views of a runtime-backend build
            // answer asynchronously instead, as below.
            if (DGL_VIEW_IS_WAYLAND(view) && status != PUGL_SUCCESS)
            {
                pData->clipboardTypeId = 0;
                pData->waitingForClipboardData = false;
            }
           #else
            // Every other backend answers asynchronously; PUGL_DATA is what ends the wait there.
            (void)status;
           #endif
        }
        break;

    ///< Data available from clipboard, a #PuglDataEvent
    case PUGL_DATA:
        pData->onClipboardData(event->data.typeIndex + 1);
        break;

    ///< Files dragged over the view or dropped on it, a #PuglDropEvent
    case PUGL_DRAG_ENTER:
    case PUGL_DRAG_MOTION:
    case PUGL_DRAG_LEAVE:
    case PUGL_DROP:
        return pData->onPuglFileDrag(event->drop, refuseFileDrag);
    }

    return PUGL_SUCCESS;
}

// -----------------------------------------------------------------------

#if defined(DEBUG) && defined(DGL_DEBUG_EVENTS)
static int printModifiers(const uint32_t mods)
{
	return fprintf(stderr, "Modifiers:%s%s%s%s\n",
	               (mods & PUGL_MOD_SHIFT) ? " Shift"   : "",
	               (mods & PUGL_MOD_CTRL)  ? " Ctrl"    : "",
	               (mods & PUGL_MOD_ALT)   ? " Alt"     : "",
	               (mods & PUGL_MOD_SUPER) ? " Super" : "");
}

static int printEvent(const PuglEvent* event, const char* prefix, const bool verbose)
{
#define FFMT            "%6.1f"
#define PFMT            FFMT " " FFMT
#define PRINT(fmt, ...) d_stdout(fmt, __VA_ARGS__), 1

	switch (event->type) {
	case PUGL_NOTHING:
		return 0;
	case PUGL_DECORATION:
		return PRINT("%sDecoration mode configured\n", prefix);
	case PUGL_KEY_PRESS:
		return PRINT("%sKey press   code %3u key  U+%04X\n",
		             prefix,
		             event->key.keycode,
		             event->key.key);
	case PUGL_KEY_RELEASE:
		return PRINT("%sKey release code %3u key  U+%04X\n",
		             prefix,
		             event->key.keycode,
		             event->key.key);
	case PUGL_TEXT:
		return PRINT("%sText entry  code %3u char U+%04X (%s)\n",
		             prefix,
		             event->text.keycode,
		             event->text.character,
		             event->text.string);
	case PUGL_TEXT_PREEDIT:
	case PUGL_TEXT_COMMIT:
		return PRINT("%sText %s\n", prefix, event->type == PUGL_TEXT_PREEDIT ? "preedit" : "commit");
	case PUGL_BUTTON_PRESS:
	case PUGL_BUTTON_RELEASE:
		return (PRINT("%sMouse %u %s at " PFMT " ",
		              prefix,
		              event->button.button,
		              (event->type == PUGL_BUTTON_PRESS) ? "down" : "up  ",
		              event->button.x,
		              event->button.y) +
		        printModifiers(event->scroll.state));
	case PUGL_SCROLL:
		return (PRINT("%sScroll %5.1f %5.1f at " PFMT " ",
		              prefix,
		              event->scroll.dx,
		              event->scroll.dy,
		              event->scroll.x,
		              event->scroll.y) +
		        printModifiers(event->scroll.state));
	case PUGL_POINTER_IN:
		return PRINT("%sMouse enter  at " PFMT "\n",
		             prefix,
		             event->crossing.x,
		             event->crossing.y);
	case PUGL_POINTER_OUT:
		return PRINT("%sMouse leave  at " PFMT "\n",
		             prefix,
		             event->crossing.x,
		             event->crossing.y);
	case PUGL_FOCUS_IN:
		return PRINT("%sFocus in %i\n",
		             prefix,
		             event->focus.mode);
	case PUGL_FOCUS_OUT:
		return PRINT("%sFocus out %i\n",
		             prefix,
		             event->focus.mode);
	case PUGL_CLIENT:
		return PRINT("%sClient %" PRIXPTR " %" PRIXPTR "\n",
		             prefix,
		             event->client.data1,
		             event->client.data2);
	case PUGL_TIMER:
		return PRINT("%sTimer %" PRIuPTR "\n", prefix, event->timer.id);
	default:
		break;
	}

	if (verbose) {
		switch (event->type) {
		case PUGL_REALIZE:
			return PRINT("%sRealize\n", prefix);
		case PUGL_UNREALIZE:
			return PRINT("%sUnrealize\n", prefix);
		case PUGL_CONFIGURE:
			return PRINT("%sConfigure %d %d %d %d\n",
			             prefix,
			             event->configure.x,
			             event->configure.y,
			             event->configure.width,
			             event->configure.height);
		case PUGL_UPDATE:
			return 0; // fprintf(stderr, "%sUpdate\n", prefix);
		case PUGL_EXPOSE:
			return PRINT("%sExpose    %d %d %d %d\n",
			             prefix,
			             event->expose.x,
			             event->expose.y,
			             event->expose.width,
			             event->expose.height);
		case PUGL_CLOSE:
			return PRINT("%sClose\n", prefix);
		case PUGL_MOTION:
			return PRINT("%sMouse motion at " PFMT "\n",
			             prefix,
			             event->motion.x,
			             event->motion.y);
		default:
			return PRINT("%sUnknown event type %d\n", prefix, (int)event->type);
		}
	}

#undef PRINT
#undef PFMT
#undef FFMT

	return 0;
}
#endif

#undef DGL_DBG
#undef DGL_DBGF

// -----------------------------------------------------------------------

END_NAMESPACE_DGL
