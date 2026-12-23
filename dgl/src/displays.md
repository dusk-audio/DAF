# Displays and DPI

Include `dgl/Display.hpp` and call `Application::getDisplays()` on the event thread to inspect
the current displays, even before opening a window. Use `setDisplayChangeCallback()` to refresh
saved window placements when the display list changes. It runs during `idle()` or `exec()` after
native events have been processed.

On X11, Windows, and macOS, display rectangles use the desktop coordinate space of
`Window::getPosition()`. A valid work area excludes panels and taskbars. On X11 it comes from the
current desktop's `_NET_WORKAREA`, clipped to the monitor, and the scale comes from Xft's desktop DPI.
On macOS desktop rectangles use the primary screen's backing scale, while each display's
`scaleFactor` describes that display's own backing scale.

Wayland reports the current output mode size in pixels and its integer output scale.
`hasPosition` is false, the work area is empty, and no display is marked primary. Use the
compositor's placement for Wayland windows and `Window::getScaleFactor()` for their actual scale,
which can be fractional.

## Windows per-monitor DPI

Set per-monitor-v2 DPI awareness in the standalone executable's application manifest. Insert this
fragment under the manifest's `assembly` element. Windows uses the first DPI mode it recognizes.
[Microsoft DPI awareness guide](https://learn.microsoft.com/en-us/windows/win32/hidpi/setting-the-default-dpi-awareness-for-a-process)

```xml
<application xmlns="urn:schemas-microsoft-com:asm.v3">
  <windowsSettings>
    <dpiAware xmlns="http://schemas.microsoft.com/SMI/2005/WindowsSettings">true/pm</dpiAware>
    <dpiAwareness xmlns="http://schemas.microsoft.com/SMI/2016/WindowsSettings">PerMonitorV2, PerMonitor</dpiAwareness>
  </windowsSettings>
</application>
```

DAF applies the suggested frame in `WM_DPICHANGED` and calls `Window::onScaleFactorChanged()` when
a top-level window follows the native DPI and its scale changes. The content of the window grows or
shrinks by exactly the ratio of the two scales. The callback also comes while the user still drags the
window from one display to the other. A size set in it stays when the drag ends, unless the user has
resized the window in that drag or dropped it where Windows snaps it.
[Microsoft WM_DPICHANGED reference](https://learn.microsoft.com/en-us/windows/win32/hidpi/wm-dpichanged)

An embedded plug-in UI keeps the host's DPI policy. Its scale is that of the host's window, unless the
host sets one: 1.0 in a host that leaves the scaling to Windows.

Windows sends display change callbacks to standalone applications and modules with their own DAF
top-level windows. Embedded-only modules can query the current display configuration.
