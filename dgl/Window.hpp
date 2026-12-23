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

#ifndef DGL_WINDOW_HPP_INCLUDED
#define DGL_WINDOW_HPP_INCLUDED

#include "Geometry.hpp"
#include "WindowIcon.hpp"

#ifdef DGL_USE_FILE_BROWSER
# include "FileBrowserDialog.hpp"
#endif

#ifdef DGL_USE_WEB_VIEW
# include "WebView.hpp"
#endif

#include <functional>
#include <memory>
#include <vector>

#ifdef DAF_NAMESPACE
START_NAMESPACE_DAF
class PluginWindow;
END_NAMESPACE_DAF
#endif

START_NAMESPACE_DGL

class Application;
class TopLevelWidget;

// -----------------------------------------------------------------------

/**
   DGL Window class.

   This is the where all OS-related events initially happen, before being propagated to any widgets.

   A Window MUST have an Application instance tied to it.
   It is not possible to swap Application instances from within the lifetime of a Window.
   But it is possible to completely change the Widgets that a Window contains during its lifetime.

   Typically the event handling functions as following:
   Application -> Window -> Top-Level-Widget -> SubWidgets

   Please note that, unlike many other graphical toolkits out there,
   DGL makes a clear distinction between a Window and a Widget.
   You cannot directly draw in a Window, you need to create a Widget for that.

   Also, a Window MUST have a single top-level Widget.
   The Window will take care of global screen positioning and resizing, everything else is sent for widgets to handle.

   ...
 */
class DAF_API Window
{
   struct PrivateData;

public:
   /**
      Window graphics context as a scoped struct.
      This class gives graphics context drawing time to a window's widgets.
      Typically used for allowing OpenGL drawing operations during a window + widget constructor.

      Unless you are subclassing the Window or StandaloneWindow classes, you do not need to care.
      In such cases you will need to use this struct as a way to get a valid OpenGL context.
      For example in a standalone application:
      ```
      int main()
      {
          Application app;
          Window win(app);
          ScopedPointer<MyCustomTopLevelWidget> widget;
          {
              const Window::ScopedGraphicsContext sgc(win);
              widget = new MyCustomTopLevelWidget(win);
          }
          app.exec();
          return 0;
      }
      ```

      This struct is necessary because we cannot automatically make the window leave the OpenGL context in custom code.
      And we must always cleanly enter and leave the OpenGL context.
      So in order to avoid messing up the global host context, this class is used around widget creation.
    */
    struct ScopedGraphicsContext
    {
        /** Constructor that will make the @a window graphics context the current one.
            If it already is, it is left current when done, so scopes can nest. */
        explicit ScopedGraphicsContext(Window& window);

        /** Overloaded constructor, restores an active transient-parent context when done. */
        explicit ScopedGraphicsContext(Window& window, Window& transientParentWindow);

        /** Destructor for clearing current context, if not done yet */
        ~ScopedGraphicsContext();

        /** Early context clearing, useful for standalone windows not created by you.
            There is nothing to clear if the window is gone by then. */
        void done();

        /** Get a valid context back again. */
        void reinit();

        DAF_DECLARE_NON_COPYABLE(ScopedGraphicsContext)
        DAF_PREVENT_HEAP_ALLOCATION

    private:
        Window& window;
        Window::PrivateData* const ppData;
        const std::shared_ptr<bool> alive;
        bool active;
        bool reenter;
    };

   /**
      Constructor for a regular, standalone window.
    */
    explicit Window(Application& app);

   /**
      Constructor for a modal window, by having another window as its transient parent.
      The Application instance must be the same between the 2 windows.
    */
    explicit Window(Application& app, Window& transientParentWindow);

   /**
      Constructor for an embed Window without known size,
      typically used in modules or plugins that run inside another host.
    */
    explicit Window(Application& app,
                    uintptr_t parentWindowHandle,
                    double scaleFactor,
                    bool resizable);

   /**
      Constructor for an embed Window with known size,
      typically used in modules or plugins that run inside another host.
    */
    explicit Window(Application& app,
                    uintptr_t parentWindowHandle,
                    uint width,
                    uint height,
                    double scaleFactor,
                    bool resizable);

   /**
      Destructor.
    */
    virtual ~Window();

   /**
      Whether this Window is embed into another (usually not DGL-controlled) Window.
    */
    bool isEmbed() const noexcept;

   /**
      Check if this window is visible / mapped.
      Invisible windows do not receive events except resize.
      @see setVisible(bool)
    */
    bool isVisible() const noexcept;

   /**
      Set window visible (or not) according to @a visible.
      Only valid for standalones, embed windows are always visible.
      @see isVisible(), hide(), show()
    */
    void setVisible(bool visible);

   /**
      Show window.
      This is the same as calling setVisible(true).
      @see isVisible(), setVisible(bool)
    */
    void show();

   /**
      Hide window.
      This is the same as calling setVisible(false).
      @see isVisible(), setVisible(bool)
    */
    void hide();

   /**
      Hide window and notify application of a window close event.
      The application event-loop will stop when all windows have been closed.
      For standalone windows only, has no effect if window is embed.
      @see isEmbed()

      @note It is possible to hide the window while not stopping the event-loop.
            A closed window is always hidden, but the reverse is not always true.
    */
    void close();

   /**
      Ask the window manager to minimise a shown, non-embedded window.
      Returns whether the request was accepted for processing. The window manager decides
      whether to apply it. The window stays open.
    */
    bool minimize();

   /**
      Ask the window manager to maximise a shown, non-embedded window.
      Returns whether the request was accepted for processing. Use isMaximized() to read the
      state reported by the window manager.
    */
    bool maximize();

   /**
      Request or leave fullscreen for a shown, non-embedded window.
      Returns whether the request was accepted for processing. Use isFullscreen() to read the
      state reported by the window manager.
    */
    bool setFullscreen(bool fullscreen);

   /**
      Ask the window manager to return a shown, non-embedded window to its normal state.
      Returns whether the request was accepted for processing. On Wayland, a minimised window
      is brought back by the compositor's window switcher or similar controls.
    */
    bool restore();

   /**
      Whether the window manager last reported this window as maximised on both axes.
      Changes to the state can arrive asynchronously.
    */
    bool isMaximized() const noexcept;

   /** Whether the window manager last reported this window as fullscreen. */
    bool isFullscreen() const noexcept;

   /**
      Whether the window manager last reported this window as minimised.
      Wayland does not report minimisation and this returns false there.
    */
    bool isMinimized() const noexcept;

   /**
      Whether this top-level window has no reported maximised, fullscreen or minimised state.
      On Wayland this reflects fullscreen and maximisation only.
    */
    bool isRestored() const noexcept;

   /**
      Check if this window is resizable (by the user or window manager).
      @see setResizable
    */
    bool isResizable() const noexcept;

   /**
      Set window as resizable (by the user or window manager).
      It is always possible to resize a window programmatically, which is not the same as the user being allowed to it.
      @note This function does nothing for plugins, where the resizable state is set via macro.
      @see DAF_UI_USER_RESIZABLE
    */
    void setResizable(bool resizable);

   /** Who supplies the top-level window decorations. */
    enum class DecorationMode {
        Undecorated,
        ServerSide
    };

   /**
      Get the decoration mode in effect. On Wayland this is Undecorated until the first configure.
      Embedded child views return Undecorated. Other desktop backends report ServerSide for top-level windows.
      @see onDecorationModeChanged()
    */
    DecorationMode getDecorationMode() const noexcept;

   /** The edge or corner used to start an interactive resize. */
    enum class ResizeEdge {
        Top = 1,
        Bottom = 2,
        Left = 4,
        TopLeft = 5,
        BottomLeft = 6,
        Right = 8,
        TopRight = 9,
        BottomRight = 10
    };

   /**
      Ask the compositor to move this Wayland top-level window interactively. Pass the serial
      from the latest Widget::MouseEvent press, while its button is still down.
      Returns true if the request was sent. The compositor decides whether to honour it.
    */
    bool beginInteractiveMove(uint32_t serial);

   /**
      Ask the compositor to resize this resizable Wayland top-level window from an edge or corner.
      Pass the serial from the latest Widget::MouseEvent press, while its button
      is still down. Returns true if the request was sent.
    */
    bool beginInteractiveResize(ResizeEdge edge, uint32_t serial);

   /**
      Ask the compositor to open the window menu at the given surface-local logical coordinates.
      Pass the serial from the latest Widget::MouseEvent press, while its button is
      still down. Returns true if the request was sent. Only supported on Wayland top-level windows.
    */
    bool showWindowMenu(uint32_t serial, int x, int y);

   /**
      Set the margins excluded from the logical bounds of an app-decorated Wayland top-level
      window, in surface-local logical pixels. This leaves room to draw shadows or resize handles
      in the buffer outside those bounds. Pass zero for all four margins to use the full surface.
      Returns true if the insets were accepted. Call outside the drawing callback.
    */
    bool setWindowGeometryInsets(uint left, uint top, uint right, uint bottom);

   /**
      Get the top-left position of the top-level window's content in desktop coordinates.
      Returns false if the position is unavailable, including on Wayland. The output is
      assigned only on success.
    */
    bool getPosition(Point<int>& position) const noexcept;

   /**
      Request a top-level content position in desktop coordinates on X11, macOS or Windows.
      Call before show() to request the initial position. Returns whether the request was
      submitted. The window manager may adjust the position.
    */
    bool setPosition(int x, int y);

   /**
      Get the last reported top-level content bounds in the restored state.
      The position uses desktop coordinates and the size uses content pixels. Returns false if
      these bounds are unavailable, including on Wayland. The output is assigned only on success.
    */
    bool getRestoredBounds(Rectangle<int>& bounds) const noexcept;

   /**
      Get the last reported top-level content size in the restored state, in content pixels.
      The size is available on Wayland once a normal configure has been received.
      The output is assigned only on success.
    */
    bool getRestoredSize(Size<uint>& size) const noexcept;

   /**
      Get X offset, typically 0.
    */
    int getOffsetX() const noexcept;

   /**
      Get Y offset, typically 0.
    */
    int getOffsetY() const noexcept;

   /**
      Get offset.
    */
    Point<int> getOffset() const noexcept;

   /**
      Set X offset.
    */
    void setOffsetX(int x);

   /**
      Set Y offset.
    */
    void setOffsetY(int y);

   /**
      Set offset using @a x and @a y values.
    */
    void setOffset(int x, int y);

   /**
      Set offset.
    */
    void setOffset(const Point<int>& offset);

   /**
      Set the offset of an embedded window relative to its parent.

      Embedded windows are normally positioned by their host, so the regular
      setOffset methods intentionally ignore them. This explicit variant is
      for hosts that own both the parent and embedded child window.

      On Wayland, offsets use parent surface coordinates, independent of the child's
      buffer scale. The host must commit the parent after creating or moving a child.

      @return Whether the platform accepted the position change.
      @see isEmbed()
    */
    bool setEmbeddedOffset(int x, int y);

   /**
      Show or hide a host-owned embedded child without destroying its resources or closing its
      application registration. Returns false for a toplevel or failed native operation.
      On Wayland the host must commit the parent after showing the child.
    */
    bool setEmbeddedVisible(bool visible);

   /**
      Where setEmbeddedStacking() puts an embedded child among the other children of its parent.
    */
    enum EmbeddedStacking {
        /** Under all of its siblings, and still over the parent itself. */
        kEmbeddedStackingBottom,
        /** Over all of its siblings. */
        kEmbeddedStackingTop
    };

   /**
      Put a host-owned embedded child at the bottom or the top of its parent's children, the order
      that decides which of two overlapping children shows: XLowerWindow or XRaiseWindow on X11,
      HWND_BOTTOM or HWND_TOP on Windows, the order of the parent's subviews on macOS, and the
      subsurface order on Wayland.

      Platforms differ in where a new child goes, so a host that wants a child at the bottom or
      the top says so after creating it, and again whenever it creates it anew.

      On Wayland the new order takes effect when the host next commits the parent. A Wayland
      client cannot see the stacking order, so the child is ordered among the siblings this
      window's Application created on the same parent: the top is over those, and the bottom is
      right over the parent, under every sibling. A move to the bottom names the parent's surface,
      which the client cannot check is still alive, so the parent must exist when this is called
      and outlive every child stacked on it.

      Returns false for a toplevel, a window with no native child, or a platform without
      embedding.
    */
    bool setEmbeddedStacking(EmbeddedStacking stacking);

   /**
      Set a Wayland child's rectangle in integer parent-surface coordinates.

      Buffer dimensions follow the native scale; getScaleFactor() follows native scale
      multiplied by userScale. Fixed pixel size hints do not constrain this rectangle.
      Changes arrive through the next configure event without recreating the window.
      The host must commit the parent after creating or moving a child.
      Calling setSize() returns to pixel sizing; explicitly setting the scale stops native following.

      Returns false for other backends, non-embedded windows, or invalid geometry/scale.
    */
    bool setEmbeddedSurfaceGeometry(int x, int y, uint width, uint height, double userScale);

   /**
      Get width.
    */
    uint getWidth() const noexcept;

   /**
      Get height.
    */
    uint getHeight() const noexcept;

   /**
      Get size.
    */
    Size<uint> getSize() const noexcept;

   /**
      Set width.
    */
    void setWidth(uint width);

   /**
      Set height.
    */
    void setHeight(uint height);

   /**
      Set size using @a width and @a height values.
    */
    void setSize(uint width, uint height);

   /**
      Set size.
    */
    void setSize(const Size<uint>& size);

   /**
      Get the title of the window previously set with setTitle().
    */
    const char* getTitle() const noexcept;

   /**
      Set the title of the window, typically displayed in the title bar or in window switchers.

      This only makes sense for non-embedded windows.
    */
    void setTitle(const char* title);

   /**
      Set the icon of this window, as shown in its title bar, the taskbar and window switchers.

      Give the same picture in several sizes, such as 16, 24, 32, 48, 64 and 128 pixels, and the system
      picks the ones it needs. There can be 64 of them, square and at most 1024 pixels. The pixels are copied.
      An empty list goes back to the default icon, see setDefaultIcon().

      The icon belongs to this window only and can change while the window is open. The icon that a
      file manager, a dock or a launcher shows for the application comes from the files it is
      installed with, see daf_add_application() in the CMake module.

      Returns false, leaving the icon as it was, when a size is not valid, and false for an embedded
      window. Also returns false where windows have no icon of their own, which are macOS, the web, Haiku
      and Wayland compositors without the xdg-toplevel-icon protocol; those show the application's icon.
    */
    bool setIcon(const std::vector<WindowIcon>& sizes);

   /**
      Set the icon of every window that this process makes from now on and gives none of its own.

      Windows that are there already keep the icon they have. Without a call, on Windows, a window of a
      standalone application has icon number 1 of the executable. An application made with
      daf_add_application() and an ICON does not need to call this.
      The pixels are copied. An empty list removes the default icon.

      Returns false, leaving the default icon as it was, when a size is not valid.
    */
    static bool setDefaultIcon(const std::vector<WindowIcon>& sizes);

   /**
      Check if key repeat events are ignored.
    */
    bool isIgnoringKeyRepeat() const noexcept;

   /**
      Set to ignore (or not) key repeat events according to @a ignore.
    */
    void setIgnoringKeyRepeat(bool ignore) noexcept;

   /**
      Get the clipboard contents.

      This gets the system clipboard contents,
      which may have been set with setClipboard() or copied from another application.

      Returns the clipboard contents, or null.

      @note By default only "text/plain" mimetype is supported and returned.
            Override onClipboardDataOffer for supporting other types.
    */
    const void* getClipboard(size_t& dataSize);

   /**
      Set the clipboard contents.

      This sets the system clipboard contents,
      which can be retrieved with getClipboard() or pasted into other applications.

      If using a string, the use of a null terminator is required (and must be part of dataSize).@n
      The MIME type of the data "text/plain" is assumed if null is used.
    */
    bool setClipboard(const char* mimeType, const void* data, size_t dataSize);

   /**
      Start an outgoing copy-only drag of one existing file, from a primary mouse gesture.
      The UTF-8 path must identify an absolute file path. Call on the UI thread.
      Native delivery starts outside drawing, on a subsequent idle call. A true result means
      the operation was accepted, not that a destination has accepted the file.
      Keep the file available for asynchronous destination reads, including after this Window closes.
      The Window cancels its drag on destruction. Supported on Windows, macOS and X11.
      Returns false for an invalid file/gesture, an active drag, or an unsupported backend.
    */
    bool startFileDrag(const char* filename);

   /**
      A drag of files from another application over this window, see setAcceptingFileDrops().
      Valid during the call it is passed to.
    */
    struct FileDropEvent {
        /** Pointer position, in the coordinates the window's top-level widgets get mouse events in. */
        Point<double> pos;
        /** The files: numFiles absolute local paths, UTF-8 and NUL-terminated, at least one. */
        const char* const* files;
        uint numFiles;
        /** Keyboard modifiers held, as far as the platform can tell. @see Modifier
            X11 asks the server, Wayland knows them only while one of the application's windows has the
            keyboard focus, and a drag that started in a Wayland client hides them from an XWayland window.
            macOS reads the keys held. */
        uint mod;
        /** Event timestamp in milliseconds (if any). */
        uint time;

        /** Constructor for default/null values */
        FileDropEvent() noexcept : pos(), files(nullptr), numFiles(0), mod(0x0), time(0) {}
    };

   /**
      Whether this window receives files dragged onto it from other applications.
      @see setAcceptingFileDrops(bool)
    */
    bool isAcceptingFileDrops() const noexcept;

   /**
      Let this window receive files dragged onto it from other applications, such as a file manager.
      The window then gets onFileDragEnter(), onFileDragMove(), and onFileDragLeave() or onFileDrop().

      Only a window of its own can take drops: this fails for an embedded window, and on platforms
      without support (for now everything but X11, Wayland, macOS and Windows). On Windows it also
      fails on a thread in COM's multi-threaded apartment, where OLE cannot deliver drops.
      Turning it off always succeeds, and ends a drag in progress with onFileDragLeave() when the window
      had the enter.
      A window that never asks behaves exactly as before.
      @see isAcceptingFileDrops()
    */
    bool setAcceptingFileDrops(bool accept);

   /**
      Set the mouse cursor.

      This changes the system cursor that is displayed when the pointer is inside the window.
      May fail if the backend cannot set the requested cursor.
    */
    bool setCursor(MouseCursor cursor);

   /**
      Schedule animation callbacks on the application's event thread as the display becomes
      ready for another frame. A callback can update animation state and call repaint().
      Missed refreshes are skipped. The time is in seconds on Application::getTime()'s
      monotonic clock, and the refresh rate is in Hz, or zero when unknown.

      Call on the event thread. Pass an empty callback to stop. Returns false if the callback
      could not be set up.

      A hidden or minimized window gets no callbacks, and neither does one that other windows
      cover entirely, as far as the system reports it. X11 with a compositing manager does not,
      so callbacks continue there.

      Where the system offers no frame clock, a timer takes its place. On X11 it runs at the
      refresh rate of the display that shows most of the window. If that rate is unknown, and
      always on Windows, it runs at 60 Hz and the reported rate is zero.
    */
    bool setFrameCallback(std::function<void(double time, double refreshRate)> callback);

   /**
      Add a callback function to be triggered on every idle cycle or on a specific timer frequency.
      You can add more than one, and remove them at anytime with removeIdleCallback().
      This can be used to perform some action at a regular interval with relatively low frequency.

      If providing a timer frequency, there are a few things to note:
       1. There is a platform-specific limit to the number of supported timers, and overhead associated with each,
          so you should create only a few timers and perform several tasks in one if necessary.
       2. This timer frequency is not guaranteed to have a resolution better than 10ms
          (the maximum timer resolution on Windows) and may be rounded up if it is too short.
          On X11 and MacOS, a resolution of about 1ms can usually be relied on.

      The callback is not owned or tracked beyond this, so it MUST be removed with removeIdleCallback()
      before the callback object is destroyed, and while this window still exists.
      A callback without a timer frequency is registered on the Application rather than on this window,
      and destroying the window does not remove it, so a forgotten one is called through a dangling pointer.
    */
    bool addIdleCallback(IdleCallback* callback, uint timerFrequencyInMs = 0);

   /**
      Remove an idle callback previously added via addIdleCallback().
    */
    bool removeIdleCallback(IdleCallback* callback);

   /**
      Get the application associated with this window.
    */
    Application& getApp() const noexcept;

   /**
      Get the graphics context associated with this window.
      GraphicsContext is an empty struct and needs to be casted into a different type in order to be usable,
      for example GraphicsContext.
      @see CairoSubWidget, CairoTopLevelWidget
    */
    const GraphicsContext& getGraphicsContext() const noexcept;

   /**
      Get the "native" window handle.
      Returned value depends on the platform:
       - HaikuOS: This is a pointer to a `BView`.
       - MacOS: This is a pointer to an `NSView*`.
       - Windows: This is a `HWND`.
       - Everything else: This is an [X11] `Window`.
    */
    uintptr_t getNativeWindowHandle() const noexcept;

   /**
      Get this window's handle in the form xdg-desktop-portal expects for a dialog's parent,
      so that a portal file chooser opens on top of it instead of floating free.
      On X11 that is "x11:" and the window id, on Wayland "wayland:" and an xdg-foreign handle.

      Returns an empty string when there is nothing to give: on platforms with no portals, and on
      a Wayland compositor that has not answered with a handle (or does not implement xdg-foreign).
      The returned string belongs to the window and is valid until the next call.
    */
    const char* getPortalParentHandle() const noexcept;

   /**
      Get the scale factor requested for this window.
      This is purely informational, and up to developers to choose what to do with it.

      If you do not want to deal with this yourself,
      consider using setGeometryConstraints() where you can specify to automatically scale the window contents.
      @see setGeometryConstraints
    */
    double getScaleFactor() const noexcept;

   /**
      Number of display passes whose widget drawing and renderer cleanup completed.
      Read on the window's event thread, after the event pump returns successfully.
      This does not indicate compositor presentation; a skipped or failed draw does not count.
    */
    uint64_t getCompletedDisplayCount() const noexcept;

   /**
      Grab the keyboard input focus.
    */
    void focus();

   /**
      Request keyboard focus using a launcher-provided xdg-activation token on Wayland.
      Call after show(), on the window's event thread. The token is copied and used once;
      the caller must not reuse it. The compositor decides whether to grant focus.
      On other backends, or with a null or empty token, this calls focus().
    */
    void focusWithActivationToken(const char* token);

   /**
      Whether any visible widget of this window wants the keyboard focus.
      This asks Widget::wantsKeyboardFocus() of every visible top-level widget and, recursively,
      of their visible subwidgets. A hidden widget hides its whole subtree.
    */
    bool anyWidgetWantsKeyboardFocus();

   #ifdef DGL_USE_FILE_BROWSER
   /**
      Open a file browser dialog with this window as transient parent.
      A few options can be specified to setup the dialog.

      If a path is selected, onFileSelected() will be called with the user chosen path.
      If the user cancels or does not pick a file, onFileSelected() will be called with nullptr as filename.

      Returns false if the system cannot show a dialog for these options.
      This function does not block the event loop.
    */
    bool openFileBrowser(const DGL_NAMESPACE::FileBrowserOptions& options = FileBrowserOptions());

   /**
      Open a file browser dialog as above, but call @a callback with the answer instead of onFileSelected().
      It gets every path that the user chose, or none if the user cancels, together with the filter.
      There is no answer if this window closes or opens another dialog first.
    */
    bool openFileBrowser(const DGL_NAMESPACE::FileBrowserOptions& options,
                         std::function<void(const DGL_NAMESPACE::FileBrowserResult& result)> callback);
   #endif

   #ifdef DGL_USE_WEB_VIEW
   /**
      Create a new web view.

      The web view will be added on top of this window.
      This means it will draw on top of whatever is below it,
      something to take into consideration if mixing regular widgets with web views.

      Provided metrics in @p options must have scale factor pre-applied.

      @p url:     The URL to open, assumed to be in encoded form (e.g spaces converted to %20)
      @p options: Extra options, optional
    */
    bool createWebView(const char* url, const DGL_NAMESPACE::WebViewOptions& options = WebViewOptions());

   /**
      Evaluate/run JavaScript on the web view.
    */
    void evaluateJS(const char* js);
   #endif

   /**
      Request repaint of this window, for the entire area.
    */
    void repaint() noexcept;

   /**
      Request partial repaint of this window, with bounds according to @a rect.
    */
    void repaint(const Rectangle<uint>& rect) noexcept;

   /**
      Render this window's content into a picture file, specified by @a filename.
      Window must be visible and on screen.
      Written picture format is PPM.
    */
    void renderToPicture(const char* filename);

   /**
      Dim this window's content and hold the pointer back from it, for a host that shows something
      of its own over the window but cannot draw above it, such as a menu over an embedded editor.

      @a alpha is the opacity of a black cover drawn over every widget, from 0 (none) to 1.
      While @a blocksInput is set, a button press or a scroll does not reach the widgets. Each press
      held back is counted for takeHostCoverPresses(), so the host can take it as a click on its own
      surface. Releases, motion and keys still reach the widgets, so a drag under way when the cover
      arrives ends normally. The two settings are independent: a host can keep holding presses back
      for a moment after the dim is gone.

      The cover is not drawn over external content such as a web view, nor by the Vulkan renderer.
    */
    void setHostCover(float alpha, bool blocksInput) noexcept;

   /**
      Number of presses setHostCover() has held back since the last call, which resets it.
    */
    uint32_t takeHostCoverPresses() noexcept;

   /**
      Run this window as a modal, blocking input events from the parent.
      Only valid for windows that have been created with another window as parent (as passed in the constructor).
      Can optionally block-wait, but such option is only available if the application is running as standalone.
    */
    void runAsModal(bool blockWait = false);

   /**
      Get the geometry constraints set for the Window.
      @see setGeometryConstraints
    */
    Size<uint> getGeometryConstraints(bool& keepAspectRatio);

   /**
      Set geometry constraints for the Window when resized by the user, and optionally scale contents automatically.

      The minimum size is given unscaled: with @a automaticallyScale the constraint handed to the
      windowing system is the minimum multiplied by the window scale factor.

      @a resizeNowIfAutoScaling additionally resizes the window to that scaled minimum as
      auto-scaling is switched on. It is ignored once the Window is already auto-scaling, so a
      later call cannot pull a user-resized window back down to its minimum.
    */
    void setGeometryConstraints(uint minimumWidth,
                                uint minimumHeight,
                                bool keepAspectRatio = false,
                                bool automaticallyScale = false,
                                bool resizeNowIfAutoScaling = true);

   /**
      Limit the window's content size during interactive resizing. As with the minimum,
      auto-scaling windows take unscaled dimensions. The effective maximum cannot be smaller
      than the minimum. Pass zero for both dimensions to clear the limit.
    */
    void setMaximumSize(uint maximumWidth, uint maximumHeight);

   /**
      Set the transient parent of the window.

      Set this for transient children like dialogs, to have them properly associated with their parent window.
      This should be not be called for embed windows, or after making the window visible.
    */
    void setTransientParent(uintptr_t transientParentWindowHandle);

   /** DEPRECATED Use isIgnoringKeyRepeat(). */
    DAF_DEPRECATED_BY("isIgnoringKeyRepeat()")
    inline bool getIgnoringKeyRepeat() const noexcept { return isIgnoringKeyRepeat(); }

   /** DEPRECATED Use getScaleFactor(). */
    DAF_DEPRECATED_BY("getScaleFactor()")
    inline double getScaling() const noexcept { return getScaleFactor(); }

   /** DEPRECATED Use runAsModal(bool). */
    DAF_DEPRECATED_BY("runAsModal(bool)")
    inline void exec(bool blockWait = false) { runAsModal(blockWait); }

protected:
   /**
      Get the types available for the data in a clipboard.
      Must only be called within the context of onClipboardDataOffer.
    */
    std::vector<ClipboardDataOffer> getClipboardDataOfferTypes();

   /**
      A function called when clipboard has data present, possibly with several datatypes.
      While handling this event, the data types can be investigated with getClipboardDataOfferTypes() to decide whether to accept the offer.

      Reimplement and return a non-zero id to accept the clipboard data offer for a particular type.
      Applications must ignore any type they do not recognize.

      The default implementation accepts the "text/plain" mimetype.
    */
    virtual uint32_t onClipboardDataOffer();

   /**
      A function called when files dragged from another application first come over this window,
      once their list is known. Return whether the window would take them if dropped at @a ev.pos.
      The answer shows as the platform's drag feedback. The source is only ever told of a copy.

      Called on the event thread, like every other window callback, and only for a window that accepts
      file drops. Keep it short: the window may be closed or deleted from here, but must not block.
      The default implementation refuses.
      @see setAcceptingFileDrops(bool)
    */
    virtual bool onFileDragEnter(const FileDropEvent& ev);

   /**
      A function called when the files dragged over this window move.
      Return whether they would be taken if dropped at @a ev.pos.
      The default implementation answers what onFileDragEnter() answered.
    */
    virtual bool onFileDragMove(const FileDropEvent& ev);

   /**
      A function called when the drag left this window, or ended without a drop on it.
      Comes only after onFileDragEnter(), and never after onFileDrop().
      The default implementation does nothing.
    */
    virtual void onFileDragLeave();

   /**
      A function called when the files are dropped, at a position the last answer accepted.
      Return whether the files were taken. To act on them at length, remember the paths and do it on
      the next idle: on some platforms the source waits for this call to return.
      The default implementation refuses.
    */
    virtual bool onFileDrop(const FileDropEvent& ev);

   /**
      A function called when the window is attempted to be closed.
      Returning true closes the window, which is the default behaviour.
      Override this method and return false to prevent the window from being closed by the user.

      This method is not used for embed windows, and not even made available in DAF_NAMESPACE::UI.
      For embed windows, closing is handled by the host/parent process and we have no control over it.
      As such, a close action on embed windows will always succeed and cannot be cancelled.
    */
    virtual bool onClose();

   /**
      A function called when the window gains or loses the keyboard focus.
      The default implementation does nothing.
    */
    virtual void onFocus(bool focus, CrossingMode mode);

   /**
      A function called when the window is resized.
      Called from the drawing path, with the graphics context current, before the first draw that
      follows the resize. If there is a top-level widget associated with this window, its size has
      already been set by the time this runs.
      The default implementation sets up drawing context where necessary.
    */
    virtual void onReshape(uint width, uint height);

   /**
      A function called when the scale factor for this window changes.
      Top-level monitor changes on Windows and macOS are reported after native event dispatch,
      on Windows also while the user is still dragging the window.
      The default implementation does nothing.
      WARNING function needs a proper name
    */
    virtual void onScaleFactorChanged(double scaleFactor);

   #ifdef DGL_USE_FILE_BROWSER
   /**
      A function called when a path is selected by the user, as triggered by openFileBrowser().
      This action happens after the user confirms the action, so the file browser dialog will be closed at this point.
      The default implementation does nothing.
    */
    virtual void onFileSelected(const char* filename);

   /** DEPRECATED Use onFileSelected(). */
    DAF_DEPRECATED_BY("onFileSelected(const char*)")
    inline virtual void fileBrowserSelected(const char* filename) { return onFileSelected(filename); }
   #endif

   /**
      Called for a Wayland top-level window on the first configure and when its decoration mode
      changes. Draw application decorations when the reported mode is Undecorated. The default
      implementation does nothing.
    */
    virtual void onDecorationModeChanged(DecorationMode mode);

   /**
      Called when a top-level window's reported fullscreen, maximised or minimised state changes.
      Runs during application idle after the backend has applied the configure. State and bounds
      queries then reflect the latest configuration, including changes made by the window manager.
      The default implementation does nothing.
    */
    virtual void onWindowStateChanged();

private:
    PrivateData* const pData;
    friend class Application;
    friend class ExternalEditorWindow;
    friend class TopLevelWidget;
    friend class Widget;
   #ifdef DAF_NAMESPACE
    friend class DAF_NAMESPACE::PluginWindow;
   #endif

    struct ExternalContent {};
    explicit Window(Application& app, ExternalContent, Window* owner);

   /** @internal */
    explicit Window(Application& app,
                    uintptr_t parentWindowHandle,
                    uint width,
                    uint height,
                    double scaleFactor,
                    bool resizable,
                    bool usesScheduledRepaints,
                    bool usesSizeRequest,
                    bool doPostInit);

    DAF_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(Window)
};

// -----------------------------------------------------------------------

END_NAMESPACE_DGL

#endif // DGL_WINDOW_HPP_INCLUDED
