# Hosting an external editor

Create an `ExternalEditorWindow` and pass its `getNativeWindowHandle()` to the plug-in's
editor attach API. The parent is an X11 Window, an HWND, or an NSView on the corresponding backend.
The editor attaches its own child and draws it with its own toolkit or graphics context.

Use `setSize()` for the host's initial client size. Forward the editor's subsequent resize
requests to `requestContentSize()`, which checks that the container is resizable and that the
requested size is within the configured limits before calling the host's size-request override.
`onContentResized()` reports the configured client area in pixels after native dispatch.
Detach the editor before destroying its container. A host can use the inherited `onClose()`
and `onContentVisibilityChanged()` to coordinate the editor's lifetime.

Pass the main window as the owner to make native windows transient when they share a backend.
The container gives focus to an attached child on activation and asks the owner to regain focus
on close. Call `focusContent()` if the editor attaches after the container is already active.

Wayland does not provide this kind of native parent. A Wayland application can create a second
`Application` with `kWindowSystemX11` and use it for an XWayland editor. Both Applications
are serviced by the same standalone event loop when created on its thread. The compositor
governs focus and activation between Wayland and XWayland.

A plug-in also needs its host's loop for what is not in the container: other windows, hidden ones
included, timers and menus on Windows and macOS, and the main queue on macOS. `Application::exec()`
serves them all, in an application without windows too. An application that calls `idle()` from a loop of its own has
to dispatch the messages of windows that are not DAF's itself on Windows. On Linux a plug-in opens
its own display connection and hands the host its file descriptors and timers, which stay with the
host.

An out-of-process plug-in host should create and own its own container window, then exchange
visibility, requested size, and close messages with the main application. The process that
owns the editor's native window also pumps its event queue and detaches it before teardown.
On macOS it can set `NSApplicationActivationPolicyAccessory` before it creates its `Application`
to show editors without adding an icon to the Dock.
