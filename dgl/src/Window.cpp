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
#include "../TopLevelWidget.hpp"

#include "pugl.hpp"
#include "../ExternalEditorWindow.hpp"

#include <cstdio>
#include <cstring>

START_NAMESPACE_DGL

// -----------------------------------------------------------------------
// ScopedGraphicsContext

Window::ScopedGraphicsContext::ScopedGraphicsContext(Window& win)
    : window(win),
      ppData(nullptr),
      alive(win.pData->idleAlive),
      active(false),
      reenter(false)
{
    PuglView* const view = window.pData->view;

    if (view == nullptr || window.pData->hasExternalContent)
        return;

    // Already current, as for a widget deleted during a plugin UI's teardown or a scope opened inside
    // another: use it, and leave it current when done, since whoever entered it is still using it.
    if (puglBackendIsCurrent(view, false))
    {
        window.pData->createContextIfNeeded();
        return;
    }

    active = puglBackendEnter(view);

    if (active)
        window.pData->createContextIfNeeded();
}

Window::ScopedGraphicsContext::ScopedGraphicsContext(Window& win, Window& transientWin)
    : window(win),
      ppData(transientWin.pData),
      alive(win.pData->idleAlive),
      active(false),
      reenter(false)
{
    if (window.pData->view != nullptr && !window.pData->hasExternalContent)
    {
        reenter = puglBackendIsCurrent(ppData->view, false) && puglBackendLeave(ppData->view);
        active = puglBackendEnter(window.pData->view);
        if (active)
            window.pData->createContextIfNeeded();
    }
}

Window::ScopedGraphicsContext::~ScopedGraphicsContext()
{
    done();
}

void Window::ScopedGraphicsContext::done()
{
    if (active)
    {
        if (*alive)
            puglBackendLeave(window.pData->view);
        active = false;
    }

    if (reenter)
    {
        reenter = false;
        DAF_SAFE_ASSERT_RETURN(ppData != nullptr,);

        puglBackendEnter(ppData->view);
    }
}

void Window::ScopedGraphicsContext::reinit()
{
    DAF_SAFE_ASSERT_RETURN(!active,);
    DAF_SAFE_ASSERT_RETURN(!reenter,);
    DAF_SAFE_ASSERT_RETURN(ppData != nullptr,);

    if (window.pData->view == nullptr || window.pData->hasExternalContent)
        return;

    reenter = puglBackendIsCurrent(ppData->view, false) && puglBackendLeave(ppData->view);
    active = puglBackendEnter(window.pData->view);
}

// -----------------------------------------------------------------------
// Window

Window::Window(Application& app)
    : pData(new PrivateData(app, this))
{
    pData->initPost();
}

Window::Window(Application& app, ExternalContent, Window* const owner)
    : pData(new PrivateData(app, this, true))
{
    if (owner != nullptr)
    {
        pData->externalOwner = owner;
        pData->externalOwnerAlive = owner->pData->idleAlive;
        if (pData->view != nullptr && owner->pData->view != nullptr
            && app.getWindowSystem() == owner->getApp().getWindowSystem())
            puglSetTransientParent(pData->view, owner->getNativeWindowHandle());
    }

    pData->initPost();
}

ExternalEditorWindow::ExternalEditorWindow(Application& app, Window* const owner)
    : Window(app, ExternalContent{}, owner) {}

bool ExternalEditorWindow::requestContentSize(const uint width, const uint height)
{
    if (!getNativeWindowHandle() || width <= 1 || height <= 1 || width > INT16_MAX || height > INT16_MAX)
        return false;

    if (!isResizable())
        return getSize() == Size<uint>(width, height);

    const auto minimum = pData->scaleGeometrySize(pData->minWidth, pData->minHeight);
    const auto maximum = pData->effectiveMaximumSize(minimum);
    if (width < minimum.getWidth() || height < minimum.getHeight()
        || (maximum.getWidth() != 0 && width > maximum.getWidth())
        || (maximum.getHeight() != 0 && height > maximum.getHeight()))
        return false;

    return onContentSizeRequest(width, height);
}

bool ExternalEditorWindow::focusContent()
{
    return isVisible() && puglFocusExternalContent(pData->view);
}

bool ExternalEditorWindow::onContentSizeRequest(const uint width, const uint height)
{
    setSize(width, height);
    return true;
}

void ExternalEditorWindow::onContentResized(uint, uint) {}

void ExternalEditorWindow::onContentVisibilityChanged(bool) {}

void ExternalEditorWindow::onReshape(const uint width, const uint height)
{
    onContentResized(width, height);
}

Window::Window(Application& app, Window& transientParentWindow)
    : pData(new PrivateData(app, this, transientParentWindow.pData))
{
    pData->initPost();
}

Window::Window(Application& app,
               const uintptr_t parentWindowHandle,
               const double scaleFactor,
               const bool resizable)
    : pData(new PrivateData(app, this, parentWindowHandle, scaleFactor, resizable))
{
    pData->initPost();
}

Window::Window(Application& app,
               const uintptr_t parentWindowHandle,
               const uint width,
               const uint height,
               const double scaleFactor,
               const bool resizable)
    : pData(new PrivateData(app, this, parentWindowHandle, width, height, scaleFactor, resizable, false, false))
{
    pData->initPost();
}

Window::Window(Application& app,
               const uintptr_t parentWindowHandle,
               const uint width,
               const uint height,
               const double scaleFactor,
               const bool resizable,
               const bool usesScheduledRepaints,
               const bool usesSizeRequest,
               const bool doPostInit)
    : pData(new PrivateData(app, this, parentWindowHandle, width, height, scaleFactor, resizable,
                            usesScheduledRepaints, usesSizeRequest))
{
    if (doPostInit)
        pData->initPost();
}

Window::~Window()
{
    delete pData;
}

bool Window::isEmbed() const noexcept
{
    return pData->isEmbed;
}

bool Window::isVisible() const noexcept
{
    return pData->isVisible;
}

void Window::setVisible(const bool visible)
{
    if (visible)
        pData->show();
    else
        pData->hide();
}

void Window::show()
{
    pData->show();
}

void Window::hide()
{
    pData->hide();
}

void Window::close()
{
    pData->close();
}

static constexpr PuglViewStyleFlags kMaximizedStyle = PUGL_VIEW_STYLE_TALL | PUGL_VIEW_STYLE_WIDE;

static bool requestWindowStyle(PuglView* const view,
                               const PuglViewStyleFlags flags,
                               const PuglViewStyleFlags mask)
{
   #ifdef DGL_USING_WAYLAND
    if (DGL_VIEW_IS_WAYLAND(view))
        return puglWaylandRequestViewStyle(view, flags, mask) == PUGL_SUCCESS;
   #endif
   #ifdef DGL_USING_X11
    if (DGL_VIEW_IS_X11(view))
        return puglX11RequestViewStyle(view, flags, mask) == PUGL_SUCCESS;
   #endif
   #ifdef DAF_OS_MAC
    return puglMacRequestViewStyle(view, flags, mask) == PUGL_SUCCESS;
   #else
    const PuglViewStyleFlags desired = (puglGetViewStyle(view) & ~mask) | (flags & mask);
    return puglSetViewStyle(view, desired) == PUGL_SUCCESS;
   #endif
}

bool Window::minimize()
{
    PuglView* const view = pData->view;
    return view != nullptr && !pData->isEmbed && pData->isVisible
        && requestWindowStyle(view, PUGL_VIEW_STYLE_HIDDEN, PUGL_VIEW_STYLE_HIDDEN);
}

bool Window::maximize()
{
    PuglView* const view = pData->view;
    return view != nullptr && !pData->isEmbed && pData->isVisible
        && requestWindowStyle(view, kMaximizedStyle, kMaximizedStyle);
}

bool Window::setFullscreen(const bool fullscreen)
{
    PuglView* const view = pData->view;
    constexpr PuglViewStyleFlags mask = PUGL_VIEW_STYLE_FULLSCREEN;
    return view != nullptr && !pData->isEmbed && pData->isVisible
        && requestWindowStyle(view, fullscreen ? mask : 0u, mask);
}

bool Window::restore()
{
    PuglView* const view = pData->view;
    constexpr PuglViewStyleFlags mask = kMaximizedStyle | PUGL_VIEW_STYLE_HIDDEN | PUGL_VIEW_STYLE_FULLSCREEN;
    return view != nullptr && !pData->isEmbed && pData->isVisible
        && requestWindowStyle(view, 0U, mask);
}

bool Window::isMaximized() const noexcept
{
    return pData->view != nullptr && !pData->isEmbed
        && (puglGetViewStyle(pData->view) & kMaximizedStyle) == kMaximizedStyle;
}

bool Window::isFullscreen() const noexcept
{
    return pData->view != nullptr && !pData->isEmbed
        && (puglGetViewStyle(pData->view) & PUGL_VIEW_STYLE_FULLSCREEN) != 0u;
}

bool Window::isMinimized() const noexcept
{
    return pData->view != nullptr && !pData->isEmbed
        && (puglGetViewStyle(pData->view) & PUGL_VIEW_STYLE_HIDDEN) != 0u;
}

bool Window::isRestored() const noexcept
{
    return pData->view != nullptr && !pData->isEmbed
        && (puglGetViewStyle(pData->view) & PrivateData::kWindowStateMask) == 0u;
}

bool Window::isResizable() const noexcept
{
    return pData->view != nullptr
        && puglGetViewHint(pData->view, PUGL_RESIZABLE) == PUGL_TRUE;
}

void Window::setResizable(const bool resizable)
{
    pData->setResizable(resizable);
}

Window::DecorationMode Window::getDecorationMode() const noexcept
{
    const PuglView* const view = pData->view;
    if (view == nullptr)
        return DecorationMode::Undecorated;

   #ifdef DGL_USING_WAYLAND
    if (DGL_VIEW_IS_WAYLAND(view))
        return puglWaylandHasServerSideDecorations(view) ? DecorationMode::ServerSide : DecorationMode::Undecorated;
   #endif

   #ifdef DAF_OS_WASM
    return DecorationMode::Undecorated;
   #else
    return pData->isEmbed ? DecorationMode::Undecorated : DecorationMode::ServerSide;
   #endif
}

bool Window::beginInteractiveMove(const uint32_t serial)
{
   #ifdef DGL_USING_WAYLAND
    return pData->view != nullptr
        && pData->finishInteractiveRequest(puglWaylandBeginInteractiveMove(pData->view, serial));
   #else
    (void)serial;
    return false;
   #endif
}

bool Window::beginInteractiveResize(const ResizeEdge edge, const uint32_t serial)
{
   #ifdef DGL_USING_WAYLAND
    return pData->view != nullptr && pData->finishInteractiveRequest(
        puglWaylandBeginInteractiveResize(pData->view, static_cast<unsigned>(edge), serial));
   #else
    (void)edge;
    (void)serial;
    return false;
   #endif
}

bool Window::showWindowMenu(const uint32_t serial, const int x, const int y)
{
   #ifdef DGL_USING_WAYLAND
    return pData->view != nullptr
        && pData->finishInteractiveRequest(puglWaylandShowWindowMenu(pData->view, serial, x, y));
   #else
    (void)serial;
    (void)x;
    (void)y;
    return false;
   #endif
}

bool Window::setWindowGeometryInsets(const uint left, const uint top, const uint right, const uint bottom)
{
   #ifdef DGL_USING_WAYLAND
    return pData->view != nullptr
        && puglWaylandSetWindowGeometryInsets(pData->view, left, top, right, bottom) == PUGL_SUCCESS;
   #else
    (void)left;
    (void)top;
    (void)right;
    (void)bottom;
    return false;
   #endif
}

static bool supportsTopLevelPosition(const PuglView* const view) noexcept
{
    (void)view;
   #if defined(DGL_USING_X11)
    return DGL_VIEW_IS_X11(view);
   #elif defined(DAF_OS_MAC) || defined(DAF_OS_WINDOWS)
    return true;
   #else
    return false;
   #endif
}

bool Window::getPosition(Point<int>& position) const noexcept
{
    const PuglView* const view = pData->view;
    if (view == nullptr || pData->isEmbed || !pData->hasReportedPosition || !supportsTopLevelPosition(view))
        return false;

    const PuglPoint point = puglGetPositionHint(view, PUGL_CURRENT_POSITION);
    position.setPos(point.x, point.y);
    return true;
}

bool Window::setPosition(const int x, const int y)
{
    PuglView* const view = pData->view;
    if (view == nullptr || pData->isEmbed || !supportsTopLevelPosition(view)
        || puglSetPositionHint(view, PUGL_CURRENT_POSITION, x, y) != PUGL_SUCCESS)
        return false;

    if (!pData->isVisible)
        puglSetPositionHint(view, PUGL_DEFAULT_POSITION, x, y);

    return true;
}

bool Window::getRestoredBounds(Rectangle<int>& bounds) const noexcept
{
    const PuglView* const view = pData->view;
    if (view == nullptr || pData->restoredBounds.getWidth() == 0 || !supportsTopLevelPosition(view))
        return false;

    bounds.setRectangle(pData->restoredBounds);
    return true;
}

bool Window::getRestoredSize(Size<uint>& size) const noexcept
{
    if (pData->view == nullptr || pData->restoredBounds.getWidth() == 0)
        return false;

    size.setSize(static_cast<uint>(pData->restoredBounds.getWidth()),
                 static_cast<uint>(pData->restoredBounds.getHeight()));
    return true;
}

int Window::getOffsetX() const noexcept
{
    DAF_SAFE_ASSERT_RETURN(pData->view != nullptr, 0);

    return puglGetPositionHint(pData->view, PUGL_CURRENT_POSITION).x;
}

int Window::getOffsetY() const noexcept
{
    DAF_SAFE_ASSERT_RETURN(pData->view != nullptr, 0);

    return puglGetPositionHint(pData->view, PUGL_CURRENT_POSITION).y;
}

Point<int> Window::getOffset() const noexcept
{
    DAF_SAFE_ASSERT_RETURN(pData->view != nullptr, Point<int>());

    const PuglPoint pos = puglGetPositionHint(pData->view, PUGL_CURRENT_POSITION);
    return Point<int>(pos.x, pos.y);
}

void Window::setOffsetX(const int x)
{
    setOffset(x, getOffsetY());
}

void Window::setOffsetY(const int y)
{
    setOffset(getOffsetX(), y);
}

void Window::setOffset(const int x, const int y)
{
    // do not call this for embed windows!
    DAF_SAFE_ASSERT_RETURN(!pData->isEmbed,);

    if (pData->view != nullptr)
        puglSetPositionHint(pData->view, PUGL_CURRENT_POSITION, x, y);
}

void Window::setOffset(const Point<int>& offset)
{
    setOffset(offset.getX(), offset.getY());
}

bool Window::setEmbeddedOffset(const int x, const int y)
{
    DAF_SAFE_ASSERT_RETURN(pData->isEmbed, false);
    DAF_SAFE_ASSERT_RETURN(pData->view != nullptr, false);

    return puglSetPositionHint(pData->view, PUGL_CURRENT_POSITION, x, y) == PUGL_SUCCESS;
}

bool Window::setEmbeddedVisible(const bool visible)
{
    if (!pData->isEmbed || pData->view == nullptr)
        return false;
    if (pData->isVisible == visible)
        return true;
    const PuglStatus status = visible ? puglShow(pData->view, PUGL_SHOW_PASSIVE) : puglHide(pData->view);
    if (status != PUGL_SUCCESS)
        return false;
    pData->isVisible = visible;
    return true;
}

bool Window::setEmbeddedStacking(const EmbeddedStacking stacking)
{
    if (!pData->isEmbed || pData->view == nullptr)
        return false;
    return puglSetEmbeddedStacking(pData->view, stacking == kEmbeddedStackingTop) == PUGL_SUCCESS;
}

bool Window::setEmbeddedSurfaceGeometry(const int x, const int y, const uint width, const uint height,
                                       const double userScale)
{
   #ifdef DGL_USING_WAYLAND
    if (!pData->isEmbed || pData->view == nullptr || width <= 1 || height <= 1
        || !d_isFinite(userScale) || userScale <= 0.0)
        return false;
    if (puglWaylandSetEmbeddedGeometry(pData->view, x, y, width, height) != PUGL_SUCCESS)
        return false;
    pData->nativeScaleMultiplier = userScale;
    pData->followsPuglScaleFactor = true;
    return true;
   #else
    (void)x;
    (void)y;
    (void)width;
    (void)height;
    (void)userScale;
    return false;
   #endif
}

uint Window::getWidth() const noexcept
{
    DAF_SAFE_ASSERT_RETURN(pData->view != nullptr, 0);

    const PuglSpan width = puglGetSizeHint(pData->view, PUGL_CURRENT_SIZE).width;
    DAF_SAFE_ASSERT(width > 0);
    return width;
}

uint Window::getHeight() const noexcept
{
    DAF_SAFE_ASSERT_RETURN(pData->view != nullptr, 0);

    const PuglSpan height = puglGetSizeHint(pData->view, PUGL_CURRENT_SIZE).height;
    DAF_SAFE_ASSERT(height > 0);
    return height;
}

Size<uint> Window::getSize() const noexcept
{
    DAF_SAFE_ASSERT_RETURN(pData->view != nullptr, Size<uint>());

    const PuglArea size = puglGetSizeHint(pData->view, PUGL_CURRENT_SIZE);
    DAF_SAFE_ASSERT(size.width > 0);
    DAF_SAFE_ASSERT(size.height > 0);
    return Size<uint>(size.width, size.height);
}

void Window::setWidth(const uint width)
{
    setSize(width, getHeight());
}

void Window::setHeight(const uint height)
{
    setSize(getWidth(), height);
}

void Window::setSize(uint width, uint height)
{
    DAF_SAFE_ASSERT_UINT2_RETURN(width > 1 && height > 1, width, height,);

    if (pData->isEmbed)
    {
        const double scaleFactor = pData->scaleFactor;
        uint minWidth = pData->minWidth;
        uint minHeight = pData->minHeight;

        if (pData->autoScaling && d_isNotEqual(scaleFactor, 1.0))
        {
            minWidth = d_roundToUnsignedInt(minWidth * scaleFactor);
            minHeight = d_roundToUnsignedInt(minHeight * scaleFactor);
        }

        // handle geometry constraints here
        if (width < minWidth)
            width = minWidth;

        if (height < minHeight)
            height = minHeight;

        if (pData->keepAspectRatio)
        {
            const double ratio = static_cast<double>(pData->minWidth)
                               / static_cast<double>(pData->minHeight);
            const double reqRatio = static_cast<double>(width)
                                  / static_cast<double>(height);

            if (d_isNotEqual(ratio, reqRatio))
            {
                // fix width
                if (reqRatio > ratio)
                    width = d_roundToUnsignedInt(height * ratio);
                // fix height
                else
                    height = d_roundToUnsignedInt(static_cast<double>(width) / ratio);
            }
        }
    }

    if (pData->usesSizeRequest)
    {
        DAF_SAFE_ASSERT_RETURN(pData->topLevelWidgets.size() != 0,);

        TopLevelWidget* const topLevelWidget = pData->topLevelWidgets.front();
        DAF_SAFE_ASSERT_RETURN(topLevelWidget != nullptr,);

        topLevelWidget->requestSizeChange(width, height);
    }
    else if (pData->view != nullptr)
    {
        puglSetSizeAndDefault(pData->view, width, height);

        // there are no resize events for closed windows, so short-circuit the top-level widgets here
        if (pData->isClosed)
        {
            for (std::list<TopLevelWidget*>::iterator it = pData->topLevelWidgets.begin(),
                                                      end = pData->topLevelWidgets.end(); it != end; ++it)
            {
                ((Widget*)*it)->setSize(width, height);
            }
        }
    }
}

void Window::setSize(const Size<uint>& size)
{
    setSize(size.getWidth(), size.getHeight());
}

const char* Window::getTitle() const noexcept
{
    return pData->view != nullptr ? puglGetViewString(pData->view, PUGL_WINDOW_TITLE) : "";
}

static bool isValidIcon(const std::vector<WindowIcon>& sizes) noexcept
{
    for (const WindowIcon& size : sizes)
        if (size.pixels == nullptr || size.width == 0 || size.width > 1024 || size.height != size.width)
            return false;

    return sizes.size() <= 64;
}

void Window::setTitle(const char* const title)
{
    if (pData->view != nullptr)
        puglSetViewString(pData->view, PUGL_WINDOW_TITLE, title);
}

bool Window::setIcon(const std::vector<WindowIcon>& sizes)
{
    if (pData->view == nullptr || pData->isEmbed)
        return false;
    if (sizes.empty())
    {
        const bool cleared = puglSetIcon(pData->view, nullptr, 0) == PUGL_SUCCESS;
        pData->applyDefaultIcon();
        return cleared;
    }

    return isValidIcon(sizes) && puglSetIcon(pData->view, sizes.data(), sizes.size()) == PUGL_SUCCESS;
}

bool Window::setDefaultIcon(const std::vector<WindowIcon>& sizes)
{
    if (! isValidIcon(sizes))
        return false;

    PrivateData::DefaultIcon& icon(PrivateData::getDefaultIcon());

    size_t length = 0;
    for (const WindowIcon& size : sizes)
        length += static_cast<size_t>(size.width) * size.height * 4;

    std::vector<uchar> pixels;
    pixels.reserve(length);
    std::vector<WindowIcon> copies(sizes);
    for (WindowIcon& copy : copies)
    {
        const size_t offset = pixels.size();
        pixels.insert(pixels.end(), copy.pixels, copy.pixels + static_cast<size_t>(copy.width) * copy.height * 4);
        copy.pixels = pixels.data() + offset;
    }

    icon.pixels.swap(pixels);
    icon.sizes.swap(copies);
    return true;
}

bool Window::isIgnoringKeyRepeat() const noexcept
{
    return pData->view != nullptr
        && puglGetViewHint(pData->view, PUGL_IGNORE_KEY_REPEAT) == PUGL_TRUE;
}

void Window::setIgnoringKeyRepeat(const bool ignore) noexcept
{
    if (pData->view != nullptr)
        puglSetViewHint(pData->view, PUGL_IGNORE_KEY_REPEAT, ignore);
}

const void* Window::getClipboard(size_t& dataSize)
{
    const auto callbacks = pData->appData->clipboardCallbacks;
    if (callbacks.get != nullptr)
    {
        dataSize = 0;
        const void* const data = callbacks.get(callbacks.context, dataSize);
        if (data == nullptr)
            dataSize = 0;
        return data;
    }
    return pData->getClipboard(dataSize);
}

bool Window::setClipboard(const char* const mimeType, const void* const data, const size_t dataSize)
{
    const auto callbacks = pData->appData->clipboardCallbacks;
    if (callbacks.set != nullptr)
        return callbacks.set(callbacks.context, mimeType != nullptr ? mimeType : "text/plain", data, dataSize);
    return pData->view != nullptr
        && puglSetClipboard(pData->view, mimeType != nullptr ? mimeType : "text/plain", data, dataSize) == PUGL_SUCCESS;
}

bool Window::startFileDrag(const char* const filename)
{
    if (filename == nullptr || filename[0] == '\0' || pData->view == nullptr || !pData->isVisible || pData->fileDrag)
        return false;
    const std::shared_ptr<bool> alive(pData->idleAlive);
    std::shared_ptr<PuglFileDrag> operation(puglStartFileDrag(pData->view, filename));
    if (!*alive) { if (operation) operation->cancel(); return false; }
    if (!operation) return false;
    pData->fileDrag = std::move(operation);
    pData->appData->needsTimedIdle = true;
    return true;
}

bool Window::isAcceptingFileDrops() const noexcept
{
    return pData->acceptingFileDrops;
}

bool Window::setAcceptingFileDrops(const bool accept)
{
    if (accept == pData->acceptingFileDrops)
        return true;

    if (! accept)
    {
        // a drag in progress ends for this Window with onFileDragLeave, from pugl's detach
        pData->acceptingFileDrops = false;
        if (pData->view != nullptr)
            puglSetAcceptsFileDrops(pData->view, false);
        return true;
    }

    // XDND, OLE and AppKit all address drags to a window of its own; Wayland cannot embed at all
    if (pData->view == nullptr || pData->isEmbed)
        return false;

    if (puglSetAcceptsFileDrops(pData->view, true) != PUGL_SUCCESS)
        return false;

    pData->acceptingFileDrops = true;
    return true;
}

bool Window::setCursor(const MouseCursor cursor)
{
    return pData->view != nullptr
        && puglSetCursor(pData->view, static_cast<PuglCursor>(cursor)) == PUGL_SUCCESS;
}

bool Window::setFrameCallback(std::function<void(double, double)> callback)
{
    if (!getApp().isMainThread() || pData->view == nullptr)
        return false;

    if (!callback)
    {
        pData->frameCallback.reset();
        puglSetFrameCallbackEnabled(pData->view, false);
        return true;
    }

    auto next = std::make_shared<std::function<void(double, double)>>(std::move(callback));
    if (!puglSetFrameCallbackEnabled(pData->view, true))
        return false;

    pData->frameCallback = std::move(next);
    puglWakeWorld(puglGetWorld(pData->view));
    return true;
}

bool Window::addIdleCallback(IdleCallback* const callback, const uint timerFrequencyInMs)
{
    DAF_SAFE_ASSERT_RETURN(callback != nullptr, false)

    return pData->addIdleCallback(callback, timerFrequencyInMs);
}

bool Window::removeIdleCallback(IdleCallback* const callback)
{
    DAF_SAFE_ASSERT_RETURN(callback != nullptr, false)

    return pData->removeIdleCallback(callback);
}

Application& Window::getApp() const noexcept
{
    return pData->app;
}

#ifndef DAF_TEST_WINDOW_CPP
const GraphicsContext& Window::getGraphicsContext() const noexcept
{
    return pData->getGraphicsContext();
}
#endif

uintptr_t Window::getNativeWindowHandle() const noexcept
{
    return pData->view != nullptr ? puglGetNativeView(pData->view) : 0;
}

const char* Window::getPortalParentHandle() const noexcept
{
    char* const handle = pData->portalParentHandle;
    handle[0] = '\0';

    if (pData->view == nullptr)
        return handle;

   #if defined(DGL_USING_X11)
    if (DGL_VIEW_IS_X11(pData->view))
    {
        if (const uintptr_t win = puglGetNativeView(pData->view))
            std::snprintf(handle, sizeof(pData->portalParentHandle), "x11:0x%llx",
                          static_cast<unsigned long long>(win));
    }
   #endif
   #if defined(DGL_USING_WAYLAND)
    if (DGL_VIEW_IS_WAYLAND(pData->view))
    {
        if (const char* const exported = puglWaylandGetExportedHandle(pData->view))
            std::snprintf(handle, sizeof(pData->portalParentHandle), "wayland:%s", exported);
    }
   #endif

    return handle;
}

double Window::getScaleFactor() const noexcept
{
    return pData->scaleFactor;
}

uint64_t Window::getCompletedDisplayCount() const noexcept
{
    return pData->completedDisplayCount;
}

void Window::focus()
{
    pData->focus();
}

void Window::focusWithActivationToken(const char* const token)
{
    if (pData->view == nullptr)
        return;
   #if defined(DGL_USING_WAYLAND)
    if (token != nullptr && token[0] != '\0' && DGL_VIEW_IS_WAYLAND(pData->view))
    {
        puglWaylandActivate(pData->view, token);
        return;
    }
   #else
    (void)token;
   #endif
    focus();
}

bool Window::anyWidgetWantsKeyboardFocus()
{
    return pData->anyWidgetWantsKeyboardFocus();
}

#ifdef DGL_USE_FILE_BROWSER
bool Window::openFileBrowser(const FileBrowserOptions& options)
{
    return openFileBrowser(options, nullptr);
}

bool Window::openFileBrowser(const FileBrowserOptions& options,
                             std::function<void(const FileBrowserResult& result)> callback)
{
    FileBrowserOptions windowOptions = options;
    // On X11 the dialog finds its parent itself, which for an embedded window is the top-level one around it.
    const char* const handle = getPortalParentHandle();
    if (windowOptions.parentHandle == nullptr || std::strcmp(windowOptions.parentHandle, handle) == 0)
        windowOptions.parentHandle = std::strncmp(handle, "wayland:", 8) == 0 ? handle : nullptr;
    return pData->openFileBrowser(windowOptions, std::move(callback));
}
#endif

#ifdef DGL_USE_WEB_VIEW
bool Window::createWebView(const char* const url, const DGL_NAMESPACE::WebViewOptions& options)
{
    return pData->createWebView(url, options);
}

void Window::evaluateJS(const char* const js)
{
    DAF_SAFE_ASSERT_RETURN(pData->webViewHandle != nullptr,);

    webViewEvaluateJS(pData->webViewHandle, js);
}
#endif

void Window::repaint() noexcept
{
    if (pData->view == nullptr)
        return;

    if (pData->usesScheduledRepaints)
        pData->appData->needsRepaint = true;

    puglObscureView(pData->view);
}

void Window::repaint(const Rectangle<uint>& rect) noexcept
{
    if (pData->view == nullptr)
        return;

    if (pData->usesScheduledRepaints)
        pData->appData->needsRepaint = true;

    int x = static_cast<int>(rect.getX());
    int y = static_cast<int>(rect.getY());
    uint width = rect.getWidth();
    uint height = rect.getHeight();

    if (pData->autoScaling)
    {
        const double autoScaleFactor = pData->autoScaleFactor;

        x = d_roundToIntPositive(x * autoScaleFactor);
        y = d_roundToIntPositive(y * autoScaleFactor);
        width = d_roundToUnsignedInt(width * autoScaleFactor);
        height = d_roundToUnsignedInt(height * autoScaleFactor);
    }

    puglObscureRegion(pData->view, x, y, width, height);
}

void Window::renderToPicture(const char* const filename)
{
    pData->filenameToRenderInto = strdup(filename);
}

void Window::setHostCover(const float alpha, const bool blocksInput) noexcept
{
    // NaN fails the first test as well, and takes the cover away.
    const float cover = alpha > 0.f ? (alpha < 1.f ? alpha : 1.f) : 0.f;

    pData->hostCoverBlocksInput = blocksInput;

    if (d_isEqual(pData->hostCoverAlpha, cover))
        return;

    pData->hostCoverAlpha = cover;
    repaint();
}

uint32_t Window::takeHostCoverPresses() noexcept
{
    const uint32_t presses = pData->hostCoverPresses;
    pData->hostCoverPresses = 0;
    return presses;
}

void Window::runAsModal(bool blockWait)
{
    pData->runAsModal(blockWait);
}

Size<uint> Window::getGeometryConstraints(bool& keepAspectRatio)
{
    keepAspectRatio = pData->keepAspectRatio;
    return Size<uint>(pData->minWidth, pData->minHeight);
}

void Window::setGeometryConstraints(uint minimumWidth,
                                    uint minimumHeight,
                                    const bool keepAspectRatio,
                                    const bool automaticallyScale,
                                    bool resizeNowIfAutoScaling)
{
    DAF_SAFE_ASSERT_RETURN(minimumWidth > 0,);
    DAF_SAFE_ASSERT_RETURN(minimumHeight > 0,);

    /* Only the transition into auto-scaling mode sizes the window from the constraints. A window
       that is already auto-scaling keeps whatever size it has, so a second call cannot pull a
       user-resized window back to its minimum. */
    if (resizeNowIfAutoScaling && automaticallyScale && pData->autoScaling == automaticallyScale)
        resizeNowIfAutoScaling = false;

    pData->minWidth = minimumWidth;
    pData->minHeight = minimumHeight;
    pData->autoScaling = automaticallyScale;
    pData->keepAspectRatio = keepAspectRatio;

    if (pData->view == nullptr)
        return;

    pData->updateGeometryConstraints();

    if (pData->scaleFactor != 1.0 && automaticallyScale && resizeNowIfAutoScaling)
    {
        /* Size the window from the already-scaled minimum rather than from its current size times
           the factor. Plugin UIs create their window at the scaled size before this runs -- see
           UI::PrivateData::createNextWindow, which scales the requested size while building the
           window -- so multiplying the current size applied the factor a second time and every
           auto-scaling UI opened at scale-squared size. Taking the target from the constraints is
           the same result for a window still at its unscaled design size, and idempotent for one
           that is already scaled. */
        setSize(pData->scaleGeometrySize(minimumWidth, minimumHeight));
    }
}

void Window::setMaximumSize(const uint maximumWidth, const uint maximumHeight)
{
    DAF_SAFE_ASSERT_RETURN((maximumWidth == 0) == (maximumHeight == 0),);

    pData->maxWidth = maximumWidth;
    pData->maxHeight = maximumHeight;
    pData->updateGeometryConstraints();
}

void Window::setTransientParent(const uintptr_t transientParentWindowHandle)
{
    if (pData->view != nullptr)
        puglSetTransientParent(pData->view, transientParentWindowHandle);
}

std::vector<ClipboardDataOffer> Window::getClipboardDataOfferTypes()
{
    std::vector<ClipboardDataOffer> offerTypes;

    if (pData->view == nullptr)
        return offerTypes;

    if (const uint32_t numTypes = puglGetNumClipboardTypes(pData->view))
    {
        offerTypes.reserve(numTypes);

        for (uint32_t i=0; i<numTypes; ++i)
        {
            const ClipboardDataOffer offer = { i + 1, puglGetClipboardType(pData->view, i) };
            offerTypes.push_back(offer);
        }
    }

    return offerTypes;
}

uint32_t Window::onClipboardDataOffer()
{
    std::vector<ClipboardDataOffer> offers(getClipboardDataOfferTypes());

    for (std::vector<ClipboardDataOffer>::iterator it=offers.begin(), end=offers.end(); it != end;++it)
    {
        const ClipboardDataOffer offer = *it;
        if (std::strcmp(offer.type, "text/plain") == 0)
            return offer.id;
    }

    return 0;
}

bool Window::onFileDragEnter(const FileDropEvent&)
{
    return false;
}

bool Window::onFileDragMove(const FileDropEvent&)
{
    return pData->fileDragAccepted;
}

void Window::onFileDragLeave()
{
}

bool Window::onFileDrop(const FileDropEvent&)
{
    return false;
}

bool Window::onClose()
{
    return true;
}

void Window::onFocus(bool, CrossingMode)
{
}

void Window::onReshape(const uint width, const uint height)
{
    if (pData->view != nullptr)
        puglFallbackOnResize(pData->view, width, height);
}

void Window::onScaleFactorChanged(double)
{
}

void Window::onDecorationModeChanged(DecorationMode)
{
}

void Window::onWindowStateChanged()
{
}

#ifdef DGL_USE_FILE_BROWSER
void Window::onFileSelected(const char*)
{
}
#endif

// -----------------------------------------------------------------------

END_NAMESPACE_DGL
