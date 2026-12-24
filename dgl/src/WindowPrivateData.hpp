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

#ifndef DGL_WINDOW_PRIVATE_DATA_HPP_INCLUDED
#define DGL_WINDOW_PRIVATE_DATA_HPP_INCLUDED

#include "../Window.hpp"
#include "../Widget.hpp"
#include "ApplicationPrivateData.hpp"
#include "HostKeyFilter.hpp"

#include "pugl.hpp"

#include <list>
#include <memory>

START_NAMESPACE_DGL

class TopLevelWidget;

// -----------------------------------------------------------------------

struct Window::PrivateData : IdleCallback {
    /** Reference to the DGL Application class this (private data) window associates with. */
    Application& app;

    /** Direct access to the DGL Application private data where we registers ourselves in. */
    Application::PrivateData* const appData;

    /** Pointer to the the DGL Window class that this private data belongs to. */
    Window* const self;

    /** Pugl view instance. */
    PuglView* view;

    std::shared_ptr<std::function<void(double, double)>> frameCallback;

    /** Size and alignment of the reserved graphics context storage below.
        The size must be at least that of the biggest *GraphicsContext in use, currently
        OpenGL3GraphicsContext: program, color, bounds, textureMap, usingTexture, buffers[2], vao,
        width, height = 10 x GLuint. The alignment covers the backends that keep a pointer in theirs
        (CairoGraphicsContext), which a raw byte array does not provide on its own.
        Each backend static_asserts its own context against these where it casts, so outgrowing this
        storage fails the build instead of writing over the members that follow. */
    static constexpr const size_t kGraphicsContextSize  = sizeof(int) * 10;
    static constexpr const size_t kGraphicsContextAlign = alignof(void*);

    /** Reserved space for graphics context. */
    alignas(kGraphicsContextAlign) mutable uint8_t graphicsContext[kGraphicsContextSize];
    void createContextIfNeeded();
    void destroyContext();
    // false when there is nothing to draw with (OpenGL3 without its program); then nothing is drawn
    bool startContext();
    void endContext();

    /** The top-level widgets associated with this Window. */
    std::list<TopLevelWidget*> topLevelWidgets;

    /** Whether this Window is closed (not visible or counted in the Application it is tied to).
        Defaults to true unless embed (embed windows are never closed). */
    bool isClosed;

    /** Whether this Window is currently visible/mapped. Defaults to false. */
    bool isVisible;

    /** Whether this Window is embed into another (usually not DGL-controlled) Window. */
    const bool isEmbed;
    const bool hasExternalContent = false;
    Window* externalOwner = nullptr;
    std::weak_ptr<bool> externalOwnerAlive;
    bool reportedExternalVisibility = false;
    bool externalFocusPending = false;

    /** Whether the reported scale factor should follow the backing Pugl view.
        Cleared once the host sets the scale factor explicitly through setScaleFactor. */
    bool followsPuglScaleFactor;
    double nativeScaleMultiplier = 1.0;
    bool nativeScaleChangePending = false;

    /** Whether to schedule repaints on the next idle call, used for AU */
    const bool usesScheduledRepaints;

    /** Whether to ignore resize requests and feed them into the host instead, used for CLAP and VST3 */
    const bool usesSizeRequest;

    /** Whether an embedded window takes the keyboard focus when clicked, on Windows only.
        Set by the plugin wrappers of formats with no focus API (CLAP and VST2), where nothing
        else would give an embedded Win32 child the keyboard; see ClickFocus for when it hands it back.
        Defaults to false. */
    bool grabsFocusOnClick;

    /** Keyboard focus an embedded window took on a click (grabsFocusOnClick), on Windows only.
        The click takes the focus so a widget that wants the keyboard can have it. Once the click is over
        and a frame has seen it, the focus goes back to the host window that had it, unless a widget wants the keyboard
        (Widget::wantsKeyboardFocus); it also goes back when the last such widget stops wanting it, and is
        taken again when one starts. This keeps host shortcuts working after a click on a knob, which the
        key forwarding cannot do for hosts that only look at keys in their own message loop. */
    struct ClickFocus {
        bool pending;       // a click took or kept the focus, the decision is still to be made
        bool owned;         // the focus is held for a widget that wants the keyboard
        bool widgetsWanted; // what the widgets answered on the previous idle
        uint idles;         // idles since the click ended

        ClickFocus() noexcept
            : pending(false),
              owned(false),
              widgetsWanted(false),
              idles(0) {}
    } clickFocus;

    /** Drops the native copy of a key the host already offered through the plugin format, on Windows only.
        Fed by hostOfferedKey, see HostKeyFilter. */
    HostKeyFilter hostKeyFilter;

    Widget* textInputOwner = nullptr;
    Rectangle<int> textInputCursor;

    /** Scale factor to report to widgets on request, purely informational. */
    double scaleFactor;
    uint64_t completedDisplayCount = 0;

    static constexpr PuglViewStyleFlags kWindowStateMask = PUGL_VIEW_STYLE_TALL | PUGL_VIEW_STYLE_WIDE
                                                       | PUGL_VIEW_STYLE_FULLSCREEN | PUGL_VIEW_STYLE_HIDDEN;
    PuglViewStyleFlags reportedWindowState = 0u;

    /** The mouse buttons held in this window, one bit per pugl button, from its own button events. */
    uint32_t heldButtons = 0;
    uint32_t lastPressedButtonMask = 0;

    /** Automatic scaling to apply on widgets, implemented internally. */
    bool autoScaling;
    double autoScaleFactor;

    /** Widget-space size a configure event left for onReshape, and whether one is waiting.
        onReshape sets up the drawing state (viewport, blend mode, matrices), which needs the
        graphics context to be current. Pugl dispatches configure events outside that context,
        so the call is deferred to the next expose, which is inside it. */
    bool reshapePending;
    uint reshapeWidth, reshapeHeight;

    /** Last content rectangle reported while the top-level window was in its normal state. */
    Rectangle<int> restoredBounds;
   #ifdef DAF_OS_MAC
    /** The same, leaving out the steps of a live resize that is still in progress. */
    Rectangle<int> settledBounds;
   #endif
    bool hasReportedPosition = false;

    /** Pugl geometry constraints access. */
    uint minWidth, minHeight;
    uint maxWidth = 0, maxHeight = 0;
    bool keepAspectRatio;

    /** Whether to ignore idle callback requests, useful for temporary windows. */
    bool ignoreIdleCallbacks;

    /** Whether we are waiting to receive clipboard data, ignoring some events in the process. */
    bool waitingForClipboardData;
    bool waitingForClipboardEvents;

    /** The type id returned by the last onClipboardDataOffer call. */
    uint32_t clipboardTypeId;

    /** Render to a picture file when non-null, automatically free+unset after saving. */
    char* filenameToRenderInto;

    /** What Window::setHostCover() asked for, and the presses held back since the last take. */
    float hostCoverAlpha = 0.f;
    bool hostCoverBlocksInput = false;
    uint32_t hostCoverPresses = 0;

    /** The icon for windows without one of their own, see Window::setDefaultIcon. The sizes point into pixels. */
    struct DefaultIcon {
        std::vector<WindowIcon> sizes;
        std::vector<uchar> pixels;
    };
    static DefaultIcon& getDefaultIcon();
    void applyDefaultIcon();

    /** Whether this Window receives files dragged onto it, see Window::setAcceptingFileDrops. */
    bool acceptingFileDrops;

    /** Whether the drag over this Window has had onFileDragEnter, and what the Window last answered. */
    bool fileDragInside;
    bool fileDragAccepted;

    /** Native drags can pump nested UI loops that destroy this Window. */
    std::shared_ptr<PuglFileDrag> fileDrag;
    std::shared_ptr<bool> idleAlive{std::make_shared<bool>(true)};

    /** Storage behind getPortalParentHandle(), rebuilt on each call. */
    char portalParentHandle[80];

   #ifdef DGL_USE_FILE_BROWSER
    typedef std::function<void(const DGL_NAMESPACE::FileBrowserResult&)> FileBrowserCallback;

    /** Handle for file browser dialog operations, and who gets the answer instead of onFileSelected. */
    DGL_NAMESPACE::FileBrowserHandle fileBrowserHandle;
    FileBrowserCallback fileBrowserCallback;
    /** Counts the calls of closeFileBrowser, for openFileBrowser to notice what happens while it opens a dialog. */
    uint fileBrowserRequest = 0;
   #endif

   #ifdef DGL_USE_WEB_VIEW
    /** Handle for web view operations. */
    DGL_NAMESPACE::WebViewHandle webViewHandle;
    DGL_NAMESPACE::Point<int> webViewOffset;
   #endif

    /** Modal window setup. */
    struct Modal {
        PrivateData* parent; // parent of this window (so we can become modal)
        std::weak_ptr<bool> parentAlive;
        PrivateData* child;  // child window to give focus to when modal mode is enabled
        bool enabled;        // wherever modal mode is enabled (only possible if parent != null)

        /** Constructor for a non-modal window. */
        Modal() noexcept
            : parent(nullptr),
              child(nullptr),
              enabled(false) {}

        /** Constructor for a modal window (with a parent). */
        Modal(PrivateData* const p) noexcept
            : parent(p),
              parentAlive(p->idleAlive),
              child(nullptr),
              enabled(false) {}

        /** Destructor. */
        ~Modal() noexcept
        {
            DAF_SAFE_ASSERT(! enabled);
        }

        DAF_DECLARE_NON_COPYABLE(Modal)
        DAF_PREVENT_HEAP_ALLOCATION
    } modal;

    /** Constructor for a regular, standalone window. */
    explicit PrivateData(Application& app, Window* self, bool externalContent = false);

    /** Constructor for a modal window. */
    explicit PrivateData(Application& app, Window* self, PrivateData* ppData);

    /** Constructor for an embed Window, with a few extra hints from the host side. */
    explicit PrivateData(Application& app, Window* self, uintptr_t parentWindowHandle, double scaling, bool resizable);

    /** Constructor for an embed Window, with a few extra hints from the host side. */
    explicit PrivateData(Application& app, Window* self, uintptr_t parentWindowHandle,
                         uint width, uint height, double scaling, bool resizable,
                         bool usesScheduledRepaints, bool usesSizeRequest);

    /** Destructor. */
    ~PrivateData() override;

    /** Helper initialization function called at the end of all this class constructors. */
    void initPre(uint width, uint height, bool resizable);
    /** Helper initialization function called on the Window constructor after we are done. */
    bool initPost();

    /** Hide window and notify application of a window close event.
      * Does nothing if window is embed (that is, not standalone).
      * The application event-loop will stop when all windows have been closed.
      *
      * @note It is possible to hide the window while not stopping the event-loop.
      *       A closed window is always hidden, but the reverse is not always true.
      */
    void close();

    void show();
    void hide();

    void focus();

    /** Whether any visible widget of this window wants the keyboard focus, see Widget::wantsKeyboardFocus. */
    bool anyWidgetWantsKeyboardFocus();

    bool startTextInput(Widget& owner, const Rectangle<int>& cursor, bool replaceOwner);
    void stopTextInput();
    void stopTextInputIn(const Widget& ancestor);
    void updateTextInputCursor();

    /** A key was offered to the UI through the plugin format (VST2/VST3 key calls) instead of the window.
        On Windows the host may dispatch the same key message to this window afterwards, which is then dropped.
        @a deliveredChar tells whether a character input was delivered along with it. */
    void hostOfferedKey(bool press, bool deliveredChar);

    /** Whether the UI used the key last given to hostOfferedKey. */
    void hostOfferedKeyUsed(bool used);

    /** Called on idle for an embedded window that grabs the focus on click, see ClickFocus. */
    void updateClickFocus();

    void setResizable(bool resizable);
    Size<uint> scaleGeometrySize(uint width, uint height) const noexcept;
    Size<uint> effectiveMaximumSize(const Size<uint>& minimum) const noexcept;
    void updateGeometryConstraints();

    /** Change the scale factor from outside the windowing system, as a plugin host does.
        Rescales an auto-scaling window to match, then calls onScaleFactorChanged.
        Returns false, doing nothing, if the factor is unchanged. */
    bool setScaleFactor(double scaleFactor);

    /** Call onScaleFactorChanged for a change that the windowing system has made. The callback can delete the Window. */
    void reportScaleChange();

    const GraphicsContext& getGraphicsContext() const noexcept;

    // idle callback stuff
    void idleCallback() override;
    bool addIdleCallback(IdleCallback* callback, uint timerFrequencyInMs);
    bool removeIdleCallback(IdleCallback* callback);

   #ifdef DGL_USE_FILE_BROWSER
    // file browser dialog
    bool openFileBrowser(const DGL_NAMESPACE::FileBrowserOptions& options, FileBrowserCallback callback);
    /** Close the dialog, if there is one, without an answer. This returns the callback, which can hold the last
        reference to the Window. */
    FileBrowserCallback closeFileBrowser();
   #endif

   #ifdef DGL_USE_WEB_VIEW
    // web view
    bool createWebView(const char* url, const DGL_NAMESPACE::WebViewOptions& options);
   #endif

    static void renderToPicture(const char* filename, const GraphicsContext& context, uint width, uint height);

    /** Draws the host cover over everything drawn so far, with the context current. Per renderer. */
    void drawHostCover(float alpha);

    // modal handling
    void startModal();
    void stopModal();
    void runAsModal(bool blockWait);

    // pugl events
    void updateRestoredBounds(const PuglConfigureEvent& configure) noexcept;
    void onPuglConfigure(uint width, uint height);
    void onPuglExpose();
    bool onPuglClose();
    void onPuglFocus(bool focus, CrossingMode mode);
    // True when the modal child or a widget took the key.
    bool onPuglKey(const Widget::KeyboardEvent& ev);
    void onPuglText(const Widget::CharacterInputEvent& ev);
    void onPuglMouse(const Widget::MouseEvent& ev);
    bool finishInteractiveRequest(PuglStatus status) noexcept;
    void onPuglMotion(const Widget::MotionEvent& ev);
    void onPuglScroll(const Widget::ScrollEvent& ev);

    // clipboard related handling
    const void* getClipboard(size_t& dataSize);
    uint32_t onClipboardDataOffer();
    void onClipboardData(uint32_t typeId);

    // file drops; refuse: answer no without asking the Window, as while getClipboard waits
    PuglStatus onPuglFileDrag(const PuglDropEvent& event, bool refuse);

    // Pugl event handling entry point
    static PuglStatus puglEventCallback(PuglView* view, const PuglEvent* event);

    DAF_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PrivateData)
};

// -----------------------------------------------------------------------

END_NAMESPACE_DGL

#endif // DGL_WINDOW_PRIVATE_DATA_HPP_INCLUDED
