// Copyright 2012-2023 David Robillard <d@drobilla.net>
// SPDX-License-Identifier: ISC

#include "win.h"

#include "../../pugl-extra/HandCursors.h"
#include "internal.h"
#include "macros.h"
#include "platform.h"

#include <pugl/pugl.h>

#include <dbt.h>
#include <dwmapi.h>
#include <imm.h>
#include <windows.h>
#include <windowsx.h>

#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#ifndef WM_MOUSEWHEEL
#  define WM_MOUSEWHEEL 0x020A
#endif
#ifndef WM_MOUSEHWHEEL
#  define WM_MOUSEHWHEEL 0x020E
#endif
#ifndef WM_DPICHANGED
#  define WM_DPICHANGED 0x02E0
#endif
#ifndef WM_GETDPISCALEDSIZE
#  define WM_GETDPISCALEDSIZE 0x02E4
#endif
#ifndef WHEEL_DELTA
#  define WHEEL_DELTA 120
#endif
#ifndef GWLP_USERDATA
#  define GWLP_USERDATA (-21)
#endif

#define PRE_20H1_DWMWA_USE_IMMERSIVE_DARK_MODE 19
#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#  define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef WS_EX_NOREDIRECTIONBITMAP
#  define WS_EX_NOREDIRECTIONBITMAP 0x00200000L
#endif
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#  define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

#define PUGL_LOCAL_CLOSE_MSG (WM_USER + 50)
#define PUGL_LOCAL_MARK_MSG (WM_USER + 51)
#define PUGL_LOCAL_CLIENT_MSG (WM_USER + 52)
#define PUGL_LOCAL_WAKE_MSG (WM_USER + 53)
#define PUGL_LOCAL_DISPLAY_SCALE_MSG (WM_USER + 54)
#define PUGL_USER_TIMER_MIN 9470

#ifdef __cplusplus
#  define PUGL_INIT_STRUCT \
    {                      \
    }
static thread_local uint64_t puglWinDispatchGeneration;
#else
#  define PUGL_INIT_STRUCT {0}
#endif

typedef BOOL(WINAPI* PFN_SetProcessDPIAware)(void);
typedef BOOL(WINAPI* PFN_SetProcessDpiAwarenessContext)(HANDLE);
typedef HANDLE(WINAPI* PFN_SetThreadDpiAwarenessContext)(HANDLE);
typedef UINT(WINAPI* PFN_GetDpiForWindow)(HWND);
typedef HRESULT(WINAPI* PFN_GetDpiForMonitor)(HMONITOR, int, UINT*, UINT*);
typedef BOOL(WINAPI* PFN_AdjustWindowRectExForDpi)(RECT*, DWORD, BOOL, DWORD, UINT);
typedef BOOL(WINAPI* PFN_IsWindowArranged)(HWND);
typedef HRESULT(WINAPI* PFN_GetProcessDpiAwareness)(HANDLE, DWORD*);
typedef HRESULT(WINAPI* PFN_GetScaleFactorForMonitor)(HMONITOR, DWORD*);
typedef HRESULT(WINAPI* PFN_RegisterScaleChangeEvent)(HANDLE, DWORD_PTR*);
typedef HRESULT(WINAPI* PFN_UnregisterScaleChangeEvent)(DWORD_PTR);

LRESULT CALLBACK
wndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);

static wchar_t*
puglWinUtf8ToWide(const char* const utf8)
{
  const char* const text = utf8 ? utf8 : "";
  const int len = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
  if (len > 0) {
    wchar_t* result = (wchar_t*)calloc((size_t)len, sizeof(wchar_t));
    if (result) {
      MultiByteToWideChar(CP_UTF8, 0, text, -1, result, len);
    }
    return result;
  }

  return NULL;
}

static char*
puglWideCharToUtf8(const wchar_t* const wstr, size_t* len)
{
  int n = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, NULL, 0, NULL, NULL);
  if (n > 0) {
    char* result = (char*)calloc((size_t)n, sizeof(char));
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, result, n, NULL, NULL);
    *len = (size_t)n - 1;
    return result;
  }

  return NULL;
}

static PuglStatus
puglWinStatus(const BOOL success)
{
  return success ? PUGL_SUCCESS : PUGL_UNKNOWN_ERROR;
}

static HMODULE
puglWinModuleHandle(void)
{
  HMODULE module = NULL;
  if (!GetModuleHandleEx(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         (LPCTSTR)puglWinModuleHandle,
                         &module)) {
    module = GetModuleHandle(NULL);
  }

  return module;
}

static bool
puglRegisterWindowClass(const char* name)
{
  wchar_t* const nameArg = puglWinUtf8ToWide(name);
  const HMODULE module  = puglWinModuleHandle();
  if (!nameArg) {
    return false;
  }

  WNDCLASSEXW wc = PUGL_INIT_STRUCT;
  if (GetClassInfoExW(module, nameArg, &wc)) {
    free(nameArg);
    return true; // Already registered
  }

  wc.cbSize        = sizeof(wc);
  wc.style         = CS_OWNDC;
  wc.lpfnWndProc   = wndProc;
  wc.hInstance     = module;
  wc.hIcon         = LoadIcon(NULL, IDI_APPLICATION);
  wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
  wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
  wc.lpszClassName = nameArg;

  const bool success = !!RegisterClassExW(&wc);
  free(nameArg);
  return success;
}

static unsigned
puglWinGetWindowFlags(const PuglView* const view)
{
  const unsigned commonFlags = WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
  if (view->parent) {
    return commonFlags | WS_CHILD;
  }

  if (view->impl->fullscreen) {
    return commonFlags | WS_POPUP;
  }

  const unsigned typeFlags =
    (view->hints[PUGL_VIEW_TYPE] == PUGL_VIEW_TYPE_DIALOG)
      ? (WS_DLGFRAME | WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU)
      : (WS_POPUPWINDOW | WS_CAPTION | WS_MINIMIZEBOX);

  const bool     resizable = !!view->hints[PUGL_RESIZABLE];
  const unsigned sizeFlags = resizable ? (WS_SIZEBOX | WS_MAXIMIZEBOX) : 0U;

  return commonFlags | typeFlags | sizeFlags;
}

static unsigned
puglWinGetWindowExFlags(const PuglView* const view)
{
  return WS_EX_NOINHERITLAYOUT | (view->parent ? 0U : WS_EX_APPWINDOW);
}

static bool
puglWinAdjustForFrame(const HWND hwnd, RECT* const rect)
{
  WINDOWINFO info = PUGL_INIT_STRUCT;
  info.cbSize     = sizeof(info);

  // Use the live non-client frame so the adjustment uses the window's DPI.
  if (!hwnd || IsIconic(hwnd) || !GetWindowInfo(hwnd, &info)) {
    return false;
  }

  rect->left   += info.rcWindow.left - info.rcClient.left;
  rect->top    += info.rcWindow.top - info.rcClient.top;
  rect->right  += info.rcWindow.right - info.rcClient.right;
  rect->bottom += info.rcWindow.bottom - info.rcClient.bottom;
  return true;
}

static RECT
adjustedWindowRect(const PuglView* const view,
                   const long            x,
                   const long            y,
                   const long            width,
                   const long            height)
{
  RECT rect = {x, y, x + width, y + height};
  if (!puglWinAdjustForFrame(view->impl->hwnd, &rect)) {
    AdjustWindowRectEx(&rect,
                       puglWinGetWindowFlags(view),
                       FALSE,
                       puglWinGetWindowExFlags(view));
  }

  return rect;
}

static HWND
puglWinGetWindow(const PuglView* const view)
{
  return view->impl->hwnd        ? view->impl->hwnd
         : view->parent          ? (HWND)view->parent
         : view->transientParent ? (HWND)view->transientParent
                                 : NULL;
}

static HMONITOR
puglWinGetMonitor(const PuglView* const view)
{
  const HWND hwnd = puglWinGetWindow(view);
  if (hwnd) {
    return MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY);
  }

  const POINT point = {(long)view->lastConfigure.x,
                       (long)view->lastConfigure.y};
  return MonitorFromPoint(point, MONITOR_DEFAULTTOPRIMARY);
}

static PFN_GetDpiForMonitor
puglWinMonitorDpiFunction(const HMODULE shcore)
{
  return shcore ? (PFN_GetDpiForMonitor)GetProcAddress(shcore, "GetDpiForMonitor")
                : NULL;
}

static UINT
puglWinGetMonitorDpi(const HMONITOR monitor, const PFN_GetDpiForMonitor getDpi)
{
  const int effectiveDpi = 0; // MDT_EFFECTIVE_DPI
  UINT      dpiX         = 0;
  UINT      dpiY         = 0;
  return getDpi && SUCCEEDED(getDpi(monitor, effectiveDpi, &dpiX, &dpiY)) ? dpiX : 0;
}

static UINT
puglWinGetWindowDpi(const HWND hwnd)
{
  const PFN_GetDpiForWindow getDpi = (PFN_GetDpiForWindow)GetProcAddress(
    GetModuleHandle(TEXT("user32.dll")), "GetDpiForWindow");
  return hwnd && getDpi ? getDpi(hwnd) : 0;
}

// Whether Windows has fitted the window to the side or a corner of a display
static bool
puglWinIsArranged(const HWND hwnd)
{
  const PFN_IsWindowArranged isArranged = (PFN_IsWindowArranged)GetProcAddress(
    GetModuleHandle(TEXT("user32.dll")), "IsWindowArranged");
  return isArranged && isArranged(hwnd);
}

// Both calls answer for the DPI awareness that the window, or else the process, has. Windows
// stretches what an unaware host shows, so a view in one stays at 96 DPI.
static double
puglWinGetViewScaleFactor(const PuglView* const view)
{
  UINT dpi = puglWinGetWindowDpi(puglWinGetWindow(view));
  if (!dpi) {
    const HMODULE shcore =
      LoadLibraryEx(TEXT("Shcore.dll"), NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (shcore) {
      dpi = puglWinGetMonitorDpi(puglWinGetMonitor(view), puglWinMonitorDpiFunction(shcore));
      FreeLibrary(shcore);
    }
  }

  return dpi ? (double)dpi / 96.0 : 1.0;
}

static void
puglWinEnableProgramDpiAwareness(void)
{
  const HMODULE user32 = GetModuleHandle(TEXT("user32.dll"));
  const PFN_SetProcessDpiAwarenessContext setDpiContext =
    (PFN_SetProcessDpiAwarenessContext)GetProcAddress(
      user32, "SetProcessDpiAwarenessContext");

  // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 in older SDKs.
  // Access denied means the manifest or an earlier call already set awareness.
  if (setDpiContext &&
      (setDpiContext((HANDLE)(INT_PTR)-4) || GetLastError() == ERROR_ACCESS_DENIED)) {
    return;
  }

  const PFN_SetProcessDPIAware setDpiAware =
    (PFN_SetProcessDPIAware)GetProcAddress(user32, "SetProcessDPIAware");
  if (setDpiAware) {
    setDpiAware();
  }
}

static bool
puglWinIsDisplayNotification(const UINT message, const WPARAM wParam)
{
  return message == WM_DISPLAYCHANGE || message == WM_SETTINGCHANGE ||
         (message == WM_DEVICECHANGE && wParam == DBT_DEVNODES_CHANGED);
}

static const TCHAR puglWinDisplayClass[] = TEXT("DAFDisplayNotifications");

static LRESULT
puglWinHandleSessionMessage(PuglWorldInternals* const impl,
                             const UINT message,
                             const WPARAM wParam,
                             const LPARAM lParam)
{
  if (message == WM_QUERYENDSESSION) {
    if (!impl->quitRequest || !impl->canDeferQuit || (lParam & ENDSESSION_CRITICAL)) {
      return TRUE;
    }

    // Windows requires an immediate answer. Leave the event loop available
    // for the application's prompt and cancel this system query while it runs.
    return impl->quitRequest(impl->quitRequestData, false) ? FALSE : TRUE;
  }

  if (wParam && impl->quitRequest) {
    impl->quitRequest(impl->quitRequestData, true);
  }
  return 0;
}

static LRESULT CALLBACK
puglWinWorldProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
  if (message == PUGL_LOCAL_WAKE_MSG) {
    return 0;
  }

  if (message == WM_NCCREATE) {
    const CREATESTRUCT* create = (const CREATESTRUCT*)lParam;
    SetWindowLongPtr(hwnd, GWLP_USERDATA, (LONG_PTR)create->lpCreateParams);
  } else if (message == WM_QUERYENDSESSION || message == WM_ENDSESSION) {
    PuglWorldInternals* const impl =
      (PuglWorldInternals*)GetWindowLongPtr(hwnd, GWLP_USERDATA);
    if (impl) {
#ifdef __cplusplus
      ++puglWinDispatchGeneration;
#endif
      return puglWinHandleSessionMessage(impl, message, wParam, lParam);
    }
  } else if (message == PUGL_LOCAL_DISPLAY_SCALE_MSG ||
             puglWinIsDisplayNotification(message, wParam)) {
    PuglWorldInternals* const impl =
      (PuglWorldInternals*)GetWindowLongPtr(hwnd, GWLP_USERDATA);
    if (impl) {
      ++impl->displayRevision;
#ifdef __cplusplus
      ++puglWinDispatchGeneration;
#endif
    }
  }

  return DefWindowProc(hwnd, message, wParam, lParam);
}

static HWND
puglWinCreateWorldWindow(PuglWorldInternals* const impl, const HWND parent)
{
  const HMODULE module = puglWinModuleHandle();
  WNDCLASS wc = PUGL_INIT_STRUCT;
  wc.lpfnWndProc = puglWinWorldProc;
  wc.hInstance = module;
  wc.lpszClassName = puglWinDisplayClass;

  if (!RegisterClass(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
    return NULL;
  }

  const HWND listener = CreateWindowEx(
    parent ? 0 : WS_EX_TOOLWINDOW, puglWinDisplayClass, TEXT(""), WS_POPUP,
    0, 0, 0, 0, parent, NULL, module, impl);
  if (!listener) {
    UnregisterClass(puglWinDisplayClass, module);
  }

  return listener;
}

static void CALLBACK
puglWinRelayDisplayScale(void* const window, BOOLEAN PUGL_UNUSED(timedOut))
{
  PostMessage((HWND)window, PUGL_LOCAL_DISPLAY_SCALE_MSG, 0, 0);
}

static void
puglWinRegisterDisplayScale(PuglWorldInternals* const impl)
{
  const HMODULE shcore =
    LoadLibraryEx(TEXT("Shcore.dll"), NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!shcore) {
    return;
  }

  const PFN_RegisterScaleChangeEvent registerScale =
    (PFN_RegisterScaleChangeEvent)GetProcAddress(shcore, "RegisterScaleChangeEvent");
  const PFN_UnregisterScaleChangeEvent unregisterScale =
    (PFN_UnregisterScaleChangeEvent)GetProcAddress(shcore, "UnregisterScaleChangeEvent");
  if (registerScale && unregisterScale) {
    // Relay through the UI queue so all worlds share one wait without a handle limit.
    const HANDLE event = CreateEvent(NULL, FALSE, FALSE, NULL);
    if (event) {
      if (SUCCEEDED(registerScale(event, &impl->displayScaleCookie))) {
        if (RegisterWaitForSingleObject(&impl->displayScaleWait,
                                        event,
                                        puglWinRelayDisplayScale,
                                        impl->wakeWindow,
                                        INFINITE,
                                        WT_EXECUTEDEFAULT)) {
          impl->displayScaleEvent  = event;
          impl->displayScaleModule = shcore;
          return;
        }

        unregisterScale(impl->displayScaleCookie);
      }

      CloseHandle(event);
    }
  }

  FreeLibrary(shcore);
}

PuglWorldInternals*
puglInitWorldInternals(PuglWorldType type, PuglWorldFlags PUGL_UNUSED(flags))
{
  PuglWorldInternals* impl =
    (PuglWorldInternals*)calloc(1, sizeof(PuglWorldInternals));
  if (!impl) {
    return NULL;
  }

  if (type == PUGL_PROGRAM) {
    puglWinEnableProgramDpiAwareness();
    impl->wakeWindow = puglWinCreateWorldWindow(impl, HWND_MESSAGE);
    if (!impl->wakeWindow) {
      free(impl);
      return NULL;
    }

    // A hidden top-level window receives broadcasts even with no open views.
    impl->displayListener = puglWinCreateWorldWindow(impl, NULL);
    puglWinRegisterDisplayScale(impl);
  }

  LARGE_INTEGER frequency;
  QueryPerformanceFrequency(&frequency);
  impl->timerFrequency = (double)frequency.QuadPart;

  return impl;
}

void*
puglGetNativeWorld(PuglWorld* PUGL_UNUSED(world))
{
  return GetModuleHandle(NULL);
}

PuglInternals*
puglInitViewInternals(PuglWorld* PUGL_UNUSED(world))
{
  return (PuglInternals*)calloc(1, sizeof(PuglInternals));
}

PuglStatus
puglRealize(PuglView* view)
{
  PuglInternals* impl = view->impl;
  PuglStatus     st   = PUGL_SUCCESS;

  // Ensure that we're unrealized
  if (impl->hwnd) {
    return PUGL_FAILURE;
  }

  // Check that the basic required configuration has been done
  if ((st = puglPreRealize(view))) {
    return st;
  }

  // Set default depth hints if the user hasn't specified any
  puglEnsureHint(view, PUGL_RED_BITS, 8);
  puglEnsureHint(view, PUGL_GREEN_BITS, 8);
  puglEnsureHint(view, PUGL_BLUE_BITS, 8);
  puglEnsureHint(view, PUGL_ALPHA_BITS, 8);

  // Get refresh rate for resize draw timer
  DEVMODE devMode;
  memset(&devMode, 0, sizeof(devMode));
  EnumDisplaySettings(NULL, ENUM_CURRENT_SETTINGS, &devMode);
  view->hints[PUGL_REFRESH_RATE] = (int)devMode.dmDisplayFrequency;

  // Register window class if necessary
  if (!puglRegisterWindowClass(view->world->strings[PUGL_CLASS_NAME])) {
    return PUGL_REGISTRATION_FAILED;
  }

  // Configure and create window
  if ((st = view->backend->configure(view)) ||
      (st = view->backend->create(view))) {
    return st;
  }

  // Set basic window hints and attributes

  puglApplyViewString(
    view, PUGL_WINDOW_TITLE, view->strings[PUGL_WINDOW_TITLE]);
  puglSetTransientParent(view, view->transientParent);

  impl->scaleFactor = puglWinGetViewScaleFactor(view);
  impl->cursor      = LoadCursor(NULL, IDC_ARROW);

  if (view->hints[PUGL_DARK_FRAME]) {
    const BOOL useDarkMode = TRUE;
    if ((DwmSetWindowAttribute(impl->hwnd,
                               DWMWA_USE_IMMERSIVE_DARK_MODE,
                               &useDarkMode,
                               sizeof(useDarkMode)) != S_OK)) {
      DwmSetWindowAttribute(impl->hwnd,
                            PRE_20H1_DWMWA_USE_IMMERSIVE_DARK_MODE,
                            &useDarkMode,
                            sizeof(useDarkMode));
    }
  }

  SetWindowLongPtr(impl->hwnd, GWLP_USERDATA, (LONG_PTR)view);

  return puglDispatchSimpleEvent(view, PUGL_REALIZE);
}

static void
puglWinForgetIcons(PuglInternals* const impl)
{
  if (impl->largeIcon) {
    DestroyIcon(impl->largeIcon);
    impl->largeIcon = NULL;
  }
  if (impl->smallIcon) {
    DestroyIcon(impl->smallIcon);
    impl->smallIcon = NULL;
  }
}

PuglStatus
puglUnrealize(PuglView* const view)
{
  PuglInternals* const impl = view->impl;
  if (!impl || !impl->hwnd) {
    return PUGL_FAILURE;
  }

  // DGL: no drop reaches a view on its way out, and OLE lets go of the window
  puglWinForgetDropTarget(view);

  puglDispatchSimpleEvent(view, PUGL_UNREALIZE);

  if (view->backend) {
    view->backend->destroy(view);
  }

  memset(&view->lastConfigure, 0, sizeof(PuglConfigureEvent));
  ReleaseDC(impl->hwnd, impl->hdc);
  impl->hdc = NULL;

  ++view->textInputGeneration;
  impl->highSurrogate     = 0;
  impl->imeComposing      = false;
  impl->imePreedit        = false;
  impl->imeConsumedResult = false;
  const PuglStatus st = puglWinStatus(DestroyWindow(impl->hwnd));
  puglWinForgetIcons(impl);
  impl->hwnd          = NULL;
  impl->fullscreen    = false;
  impl->changingStyle = false;
  return st;
}

PuglStatus
puglShow(PuglView* view, const PuglShowCommand command)
{
  PuglInternals* impl = view->impl;
  PuglStatus     st   = impl->hwnd ? PUGL_SUCCESS : puglRealize(view);

  if (!st) {
    switch (command) {
    case PUGL_SHOW_PASSIVE:
      ShowWindow(impl->hwnd, SW_SHOWNOACTIVATE);
      break;
    case PUGL_SHOW_RAISE:
      ShowWindow(impl->hwnd, SW_SHOWNORMAL);
      st = SetActiveWindow(impl->hwnd) ? PUGL_SUCCESS : PUGL_FAILURE;
      break;
    case PUGL_SHOW_FORCE_RAISE:
      ShowWindow(impl->hwnd, SW_SHOWNORMAL);
      st = SetForegroundWindow(impl->hwnd) ? PUGL_SUCCESS : PUGL_FAILURE;
      break;
    }
  }

  return st;
}

static void puglWinPauseFrameClock(PuglView* view);

PuglStatus
puglHide(PuglView* view)
{
  if (view->world->state == PUGL_WORLD_EXPOSING) {
    return PUGL_BAD_CALL;
  }

  puglWinPauseFrameClock(view);
  ShowWindow(view->impl->hwnd, SW_HIDE);
  return PUGL_SUCCESS;
}

static bool puglPlatformSetFrameCallback(PuglView* view, bool enabled);

void
puglFreeViewInternals(PuglView* view)
{
  if (view) {
    puglPlatformSetFrameCallback(view, false);
    // DGL: see puglUnrealize
    puglWinForgetDropTarget(view);

    if (view->backend) {
      view->backend->destroy(view);
    }

    ReleaseDC(view->impl->hwnd, view->impl->hdc);
    DestroyWindow(view->impl->hwnd);
    puglWinForgetIcons(view->impl);
    free(view->impl);
  }
}

void
puglFreeWorldInternals(PuglWorld* world)
{
  wchar_t* const className = puglWinUtf8ToWide(world->strings[PUGL_CLASS_NAME]);

  if (className) {
    UnregisterClassW(className, puglWinModuleHandle());
    free(className);
  }
  if (world->impl->displayScaleEvent) {
    const HMODULE shcore = world->impl->displayScaleModule;
    const PFN_UnregisterScaleChangeEvent unregisterScale =
      (PFN_UnregisterScaleChangeEvent)GetProcAddress(shcore, "UnregisterScaleChangeEvent");
    unregisterScale(world->impl->displayScaleCookie);
    UnregisterWaitEx(world->impl->displayScaleWait, INVALID_HANDLE_VALUE);
    CloseHandle(world->impl->displayScaleEvent);
    FreeLibrary(shcore);
  }
  if (world->impl->displayListener) {
    DestroyWindow(world->impl->displayListener);
  }
  if (world->impl->wakeWindow) {
    DestroyWindow(world->impl->wakeWindow);
    UnregisterClass(puglWinDisplayClass, puglWinModuleHandle());
  }
  for (unsigned i = 0; i < 2; ++i) {
    const HCURSOR cursor = world->impl->handCursors[i];
    if (cursor) {
      if (GetCursor() == cursor) {
        SetCursor(LoadCursor(NULL, IDC_ARROW));
      }
      DestroyCursor(cursor);
    }
  }
  puglWinSettleDropOle();
  free(world->impl);
}

static PuglKey
keyInRange(const WPARAM  winSym,
           const WPARAM  winMin,
           const WPARAM  winMax,
           const PuglKey puglMin)
{
  return (winSym >= winMin && winSym <= winMax)
           ? (PuglKey)((WPARAM)puglMin + (winSym - winMin))
           : PUGL_KEY_NONE;
}

static PuglKey
keySymToSpecial(const WPARAM sym, const bool ext)
{
  PuglKey key = PUGL_KEY_NONE;
  if ((key = keyInRange(sym, VK_F1, VK_F12, PUGL_KEY_F1)) ||
      (key = keyInRange(sym,
                        VK_PRIOR,
                        VK_DOWN,
                        ext ? PUGL_KEY_PAGE_UP : PUGL_KEY_PAD_PAGE_UP)) ||
      (key = keyInRange(sym, VK_NUMPAD0, VK_NUMPAD9, PUGL_KEY_PAD_0)) ||
      (key = keyInRange(sym, VK_MULTIPLY, VK_DIVIDE, PUGL_KEY_PAD_MULTIPLY)) ||
      (key = keyInRange(sym, VK_LSHIFT, VK_RMENU, PUGL_KEY_SHIFT_L))) {
    return key;
  }

  // clang-format off
  switch (sym) {
  case VK_BACK:     return PUGL_KEY_BACKSPACE;
  case VK_CLEAR:    return PUGL_KEY_PAD_CLEAR;
  case VK_LWIN:     return PUGL_KEY_SUPER_L;
  case VK_RWIN:     return PUGL_KEY_SUPER_R;
  case VK_CAPITAL:  return PUGL_KEY_CAPS_LOCK;
  case VK_SCROLL:   return PUGL_KEY_SCROLL_LOCK;
  case VK_NUMLOCK:  return PUGL_KEY_NUM_LOCK;
  case VK_SNAPSHOT: return PUGL_KEY_PRINT_SCREEN;
  case VK_PAUSE:    return PUGL_KEY_PAUSE;
  }
  // clang-format on

  if (ext) {
    // clang-format off
    switch (sym) {
    case VK_RETURN:  return PUGL_KEY_PAD_ENTER;
    case VK_INSERT:  return PUGL_KEY_INSERT;
    case VK_DELETE:  return PUGL_KEY_DELETE;
    case VK_SHIFT:   return PUGL_KEY_SHIFT_R;
    case VK_CONTROL: return PUGL_KEY_CTRL_R;
    case VK_MENU:    return PUGL_KEY_ALT_R;
    }
    // clang-format on
  } else {
    // clang-format off
    switch (sym) {
    case VK_INSERT:  return PUGL_KEY_PAD_INSERT;
    case VK_DELETE:  return PUGL_KEY_PAD_DELETE;
    case VK_SHIFT:   return PUGL_KEY_SHIFT_L;
    case VK_CONTROL: return PUGL_KEY_CTRL_L;
    case VK_MENU:    return PUGL_KEY_ALT_L;
    }
    // clang-format on
  }

  return PUGL_KEY_NONE;
}

static bool
is_toggled(int vkey)
{
  return (unsigned)GetKeyState(vkey) & 1U;
}

static uint32_t
getModifiers(void)
{
  return ((uint32_t)(((GetKeyState(VK_SHIFT) < 0) ? PUGL_MOD_SHIFT : 0) |
                     ((GetKeyState(VK_CONTROL) < 0) ? PUGL_MOD_CTRL : 0) |
                     ((GetKeyState(VK_MENU) < 0) ? PUGL_MOD_ALT : 0) |
                     ((GetKeyState(VK_LWIN) < 0) ? PUGL_MOD_SUPER : 0) |
                     ((GetKeyState(VK_RWIN) < 0) ? PUGL_MOD_SUPER : 0) |
                     (is_toggled(VK_NUMLOCK) ? PUGL_MOD_NUM_LOCK : 0) |
                     (is_toggled(VK_SCROLL) ? PUGL_MOD_SCROLL_LOCK : 0) |
                     (is_toggled(VK_CAPITAL) ? PUGL_MOD_CAPS_LOCK : 0)));
}

static void
initMouseEvent(PuglEvent* event,
               PuglView*  view,
               int        button,
               bool       press,
               LPARAM     lParam)
{
  POINT pt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
  ClientToScreen(view->impl->hwnd, &pt);

  if (press) {
    SetCapture(view->impl->hwnd);
  } else {
    ReleaseCapture();
  }

  event->button.time   = GetMessageTime() / 1e3;
  event->button.type   = press ? PUGL_BUTTON_PRESS : PUGL_BUTTON_RELEASE;
  event->button.x      = GET_X_LPARAM(lParam);
  event->button.y      = GET_Y_LPARAM(lParam);
  event->button.xRoot  = pt.x;
  event->button.yRoot  = pt.y;
  event->button.state  = getModifiers();
  event->button.button = (uint32_t)button;
  event->button.serial = 0U;
}

static void
initScrollEvent(PuglEvent* event, PuglView* view, LPARAM lParam)
{
  POINT pt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
  ScreenToClient(view->impl->hwnd, &pt);

  event->scroll.time  = GetMessageTime() / 1e3;
  event->scroll.type  = PUGL_SCROLL;
  event->scroll.x     = pt.x;
  event->scroll.y     = pt.y;
  event->scroll.xRoot = GET_X_LPARAM(lParam);
  event->scroll.yRoot = GET_Y_LPARAM(lParam);
  event->scroll.state = getModifiers();
  event->scroll.dx    = 0;
  event->scroll.dy    = 0;
  // The initializer of a union only has to clear its first member.
  event->scroll.precise = false;
  event->scroll.pixelX  = 0.0;
  event->scroll.pixelY  = 0.0;
}

/// Return the code point for buf, or the replacement character on error
static uint32_t
puglDecodeUTF16(const wchar_t* buf, const int len)
{
  if (len <= 0) {
    return 0;
  }

  const uint32_t c0 = buf[0];
  if (c0 >= 0xD800U && c0 < 0xDC00U) {
    if (len < 2) {
      return 0xFFFD; // Surrogate, but length is only 1
    }

    const uint32_t c1 = buf[1];
    if (c1 >= 0xDC00U && c1 <= 0xDFFFU) {
      return ((c0 & 0x03FFU) << 10U) + (c1 & 0x03FFU) + 0x10000U;
    }

    return 0xFFFD; // Unpaired surrogates
  }

  return c0 >= 0xDC00U && c0 <= 0xDFFFU ? 0xFFFD : c0;
}

/// The bits of a key message that say that the key was down and goes up
static const LPARAM keyUp = (LPARAM)0xC0000000UL;

/// The keys that open the window's menu, in the order of PuglInternals::menuKeys
static const WPARAM menuKeyCodes[] = {VK_SPACE, VK_MENU};

static void
forgetMenuKey(PuglInternals* const impl, const WPARAM key)
{
  for (unsigned i = 0U; i < 2U; ++i) {
    if (menuKeyCodes[i] == key) {
      impl->menuKeys[i] = 0;
    }
  }
}

static void
initKeyEvent(PuglKeyEvent* event,
             PuglView*     view,
             bool          press,
             WPARAM        wParam,
             LPARAM        lParam)
{
  POINT rpos = {0, 0};
  GetCursorPos(&rpos);

  POINT cpos = {rpos.x, rpos.y};
  ScreenToClient(view->impl->hwnd, &rpos);

  const unsigned scode = (uint32_t)((lParam & 0xFF0000) >> 16);
  const unsigned vkey =
    ((wParam == VK_SHIFT) ? MapVirtualKey(scode, MAPVK_VSC_TO_VK_EX)
                          : (unsigned)wParam);

  const unsigned vcode = MapVirtualKey(vkey, MAPVK_VK_TO_VSC);
  const unsigned kchar = MapVirtualKey(vkey, MAPVK_VK_TO_CHAR);
  const bool     dead  = kchar >> (sizeof(UINT) * 8U - 1U) & 1U;
  const bool     ext   = lParam & 0x01000000;

  event->type    = press ? PUGL_KEY_PRESS : PUGL_KEY_RELEASE;
  event->time    = GetMessageTime() / 1e3;
  event->state   = getModifiers();
  event->xRoot   = rpos.x;
  event->yRoot   = rpos.y;
  event->x       = cpos.x;
  event->y       = cpos.y;
  event->keycode = (uint32_t)((lParam & 0xFF0000) >> 16);
  event->key     = 0;

  const PuglKey special = keySymToSpecial(vkey, ext);
  if (special) {
    event->key   = (uint32_t)special;
    event->state = puglFilterMods(event->state, special);
  } else if (!dead) {
    // Translate unshifted key
    BYTE    keyboardState[256] = PUGL_INIT_STRUCT;
    wchar_t buf[5]             = PUGL_INIT_STRUCT;

    event->key = puglDecodeUTF16(
      buf, ToUnicode(vkey, vcode, keyboardState, buf, 4, 1 << 2));
  }
}

/// Make up for the releases that went to the window's menu while it was open
static void
releaseMenuKeys(PuglView* const view, const HWND hwnd)
{
  // Whatever an event calls may free the view.
  for (unsigned i = 0U; i < 2U && (PuglView*)GetWindowLongPtrW(hwnd, GWLP_USERDATA) == view; ++i) {
    const LPARAM release = view->impl->menuKeys[i];
    // One that is still down sends its release as usual.
    if (release && GetKeyState((int)menuKeyCodes[i]) >= 0) {
      PuglEvent event = {{PUGL_NOTHING, 0U}};
      view->impl->menuKeys[i] = 0;
      initKeyEvent(&event.key, view, false, menuKeyCodes[i], release);
      puglDispatchEvent(view, &event);
    }
  }
}

static bool
initCharEvent(PuglEvent* event, PuglView* view, WPARAM wParam, LPARAM lParam)
{
  const wchar_t codeUnit = (wchar_t)wParam;
  if (codeUnit >= 0xD800U && codeUnit < 0xDC00U) {
    view->impl->highSurrogate = codeUnit;
    return false;
  }

  wchar_t utf16[2] = {codeUnit, 0};
  int length = 1;
  if (codeUnit >= 0xDC00U && codeUnit <= 0xDFFFU && view->impl->highSurrogate) {
    utf16[0] = view->impl->highSurrogate;
    utf16[1] = codeUnit;
    length   = 2;
  }
  view->impl->highSurrogate = 0;

  initKeyEvent(&event->key, view, true, wParam, lParam);
  event->type           = PUGL_TEXT;
  event->text.character = puglDecodeUTF16(utf16, length);
  memset(event->text.string, 0, sizeof(event->text.string));
  WideCharToMultiByte(CP_UTF8, 0, utf16, length, event->text.string,
                      sizeof(event->text.string), NULL, NULL);
  return true;
}

static LONG
puglWinTextCursorEnd(const LONG start, const LONG span)
{
  return span <= 0 ? start : start > LONG_MAX - span ? LONG_MAX : start + span;
}

static void
puglWinPositionIme(const PuglView* const view)
{
  const HWND hwnd = view->impl->hwnd;
  const HIMC context = ImmGetContext(hwnd);
  if (!context) {
    return;
  }

  const PuglRect caret = view->textInputCursor;
  const LONG bottom = puglWinTextCursorEnd(caret.y, caret.height);
  COMPOSITIONFORM composition = {CFS_POINT, {caret.x, caret.y}, {0, 0, 0, 0}};
  CANDIDATEFORM candidate = {0, CFS_EXCLUDE, {caret.x, bottom},
    {caret.x, caret.y, puglWinTextCursorEnd(caret.x, caret.width), bottom}};
  ImmSetCompositionWindow(context, &composition);
  ImmSetCandidateWindow(context, &candidate);
  ImmReleaseContext(hwnd, context);
}

static void
puglPlatformUpdateTextInput(PuglView* const view, const bool wasEnabled)
{
  PuglInternals* const impl = view->impl;
  const HWND hwnd = impl->hwnd;
  if (view->textInputEnabled != wasEnabled) {
    const bool cancel = !view->textInputEnabled && (impl->imeComposing || impl->imePreedit);
    impl->imeComposing      = false;
    impl->imePreedit        = false;
    impl->imeConsumedResult = false;
    impl->highSurrogate     = 0;
    if (cancel && hwnd && GetFocus() == hwnd) {
      const HIMC context = ImmGetContext(hwnd);
      if (context) {
        ImmNotifyIME(context, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
        ImmReleaseContext(hwnd, context);
      }
      return;
    }
  }

  if (view->textInputEnabled && hwnd && GetFocus() == hwnd) {
    puglWinPositionIme(view);
  }
}

static void
puglWinDispatchImeText(PuglView* const view,
                       const PuglEventType type,
                       const PuglEventFlags flags,
                       const char* const text,
                       const int32_t cursor)
{
  const PuglTextInputEvent input = {type, flags, text, cursor, cursor};
  PuglEvent event;
  event.textInput = input;
  puglDispatchEvent(view, &event);
}

static void
puglWinClearPreedit(PuglView* const view, const PuglEventFlags flags)
{
  if (view->impl->imePreedit) {
    view->impl->imePreedit = false;
    puglWinDispatchImeText(view, PUGL_TEXT_PREEDIT, flags, "", -1);
  }
}

static char*
puglWinGetImeString(const HIMC context, const DWORD kind, int32_t* const cursor)
{
  const LONG size = ImmGetCompositionStringW(context, kind, NULL, 0);
  if (size < 0 || size % sizeof(wchar_t) != 0) {
    return NULL;
  }
  if (!size) {
    return (char*)calloc(1, 1);
  }

  wchar_t* const utf16 = (wchar_t*)malloc((size_t)size);
  if (!utf16 || ImmGetCompositionStringW(context, kind, utf16, (DWORD)size) != size) {
    free(utf16);
    return NULL;
  }

  const int units = (int)(size / sizeof(wchar_t));
  const int bytes = WideCharToMultiByte(CP_UTF8, 0, utf16, units, NULL, 0, NULL, NULL);
  char* const text = bytes > 0 ? (char*)calloc((size_t)bytes + 1, 1) : NULL;
  if (text) {
    WideCharToMultiByte(CP_UTF8, 0, utf16, units, text, bytes, NULL, NULL);
    if (cursor) {
      LONG position = ImmGetCompositionStringW(context, GCS_CURSORPOS, NULL, 0);
      if (position >= 0 && position <= units) {
        // IMM positions are UTF-16 units. Do not split a supplementary character.
        if (position > 0 && position < units &&
            utf16[position] >= 0xDC00U && utf16[position] <= 0xDFFFU &&
            utf16[position - 1] >= 0xD800U && utf16[position - 1] < 0xDC00U) {
          --position;
        }
        *cursor = position ? WideCharToMultiByte(CP_UTF8, 0, utf16, position,
                                                 NULL, 0, NULL, NULL) : 0;
      }
    }
  }
  free(utf16);
  return text;
}

static char*
puglWinInsertImeChar(char* const preedit,
                    const wchar_t character,
                    const bool keepCaret,
                    int32_t* const cursor)
{
  char utf8[4];
  const int bytes = character ? WideCharToMultiByte(CP_UTF8, 0, &character, 1,
                                                    utf8, sizeof(utf8), NULL, NULL) : 0;
  const size_t length = preedit ? strlen(preedit) : 0;
  if (!bytes || length > (size_t)(INT32_MAX - bytes)) {
    return preedit;
  }

  const size_t position = *cursor < 0 || (size_t)*cursor > length ? length : (size_t)*cursor;
  char* const text = (char*)realloc(preedit, length + (size_t)bytes + 1);
  if (!text) {
    return preedit;
  }

  memmove(text + position + bytes, text + position, length - position);
  memcpy(text + position, utf8, (size_t)bytes);
  text[length + bytes] = '\0';
  *cursor = (int32_t)position + (keepCaret ? 0 : bytes);
  return text;
}

static LRESULT
puglWinHandleImeComposition(PuglView* const view,
                            const WPARAM wParam,
                            const LPARAM changes,
                            const PuglEventFlags flags)
{
  const HWND hwnd = view->impl->hwnd;
  const uint32_t generation = view->textInputGeneration;
  const HIMC context = ImmGetContext(hwnd);
  const bool hasResult = (changes & GCS_RESULTSTR) != 0;
  const bool insertChar = (changes & CS_INSERTCHAR) && !(changes & ~(CS_INSERTCHAR | CS_NOMOVECARET));
  const bool hasPreedit = insertChar || (changes & (GCS_COMPSTR | GCS_COMPATTR | GCS_COMPCLAUSE | GCS_CURSORPOS));
  int32_t cursor = -1;
  char* const result = context && hasResult ? puglWinGetImeString(context, GCS_RESULTSTR, NULL) : NULL;
  char* preedit = context && hasPreedit ? puglWinGetImeString(context, GCS_COMPSTR, &cursor) : NULL;
  if (context) {
    ImmReleaseContext(hwnd, context);
  }

  if (insertChar) {
    preedit = puglWinInsertImeChar(preedit, (wchar_t)wParam, (changes & CS_NOMOVECARET) != 0, &cursor);
  }

  if (hasResult && !result) {
    // An IME with no accessible result can still commit through WM_IME_CHAR.
    view->impl->imeConsumedResult = false;
    free(preedit);
    return DefWindowProcW(hwnd, WM_IME_COMPOSITION, wParam, changes);
  }
  if (result) {
    // Leaving WM_IME_COMPOSITION to DefWindowProc also generates character messages.
    view->impl->imeConsumedResult = true;
    if (*result) {
      puglWinDispatchImeText(view, PUGL_TEXT_COMMIT, flags, result, -1);
    }
  }

  // A commit callback can destroy the view or hand text input to another widget.
  if ((PuglView*)GetWindowLongPtrW(hwnd, GWLP_USERDATA) == view &&
      view->textInputEnabled && view->textInputGeneration == generation) {
    if (preedit) {
      view->impl->imePreedit = *preedit != '\0';
      puglWinDispatchImeText(view, PUGL_TEXT_PREEDIT, flags, preedit, cursor);
    } else if (hasResult || !(changes & ~CS_NOMOVECARET)) {
      puglWinClearPreedit(view, flags);
    }
  }
  free(result);
  free(preedit);
  return 0;
}

static bool
isMaximized(const PuglInternals* const impl)
{
  return impl->fullscreen ? impl->oldPlacement.showCmd == SW_SHOWMAXIMIZED
                          : !!IsZoomed(impl->hwnd);
}

static void
handleConfigure(PuglView* view, PuglEvent* event)
{
  const bool minimized = !!IsIconic(view->impl->hwnd);

  if (minimized && view->lastConfigure.type == PUGL_CONFIGURE) {
    // The iconic window's off-screen rectangle is not a content geometry.
    const PuglEventFlags flags = event->any.flags;
    event->configure = view->lastConfigure;
    event->any.flags = flags;
  } else {
    RECT rect = {0, 0, 0, 0};
    GetClientRect(view->impl->hwnd, &rect);
    MapWindowPoints(view->impl->hwnd,
                    view->parent ? (HWND)view->parent : HWND_DESKTOP,
                    (LPPOINT)&rect,
                    2);

    event->configure.type   = PUGL_CONFIGURE;
    event->configure.x      = (PuglCoord)rect.left;
    event->configure.y      = (PuglCoord)rect.top;
    event->configure.width  = (PuglSpan)(rect.right - rect.left);
    event->configure.height = (PuglSpan)(rect.bottom - rect.top);
  }

  event->configure.style =
    ((view->impl->mapped ? (unsigned)PUGL_VIEW_STYLE_MAPPED : 0U) |
     (view->resizing ? (unsigned)PUGL_VIEW_STYLE_RESIZING : 0U) |
     (view->impl->fullscreen ? (unsigned)PUGL_VIEW_STYLE_FULLSCREEN : 0U) |
     (minimized ? (unsigned)PUGL_VIEW_STYLE_HIDDEN : 0U) |
     (isMaximized(view->impl)
        ? (unsigned)(PUGL_VIEW_STYLE_TALL | PUGL_VIEW_STYLE_WIDE)
        : 0U));
}

static void
handleCrossing(PuglView* view, const PuglEventType type, POINT pos)
{
  POINT root_pos = pos;
  ClientToScreen(view->impl->hwnd, &root_pos);

  const PuglCrossingEvent ev = {
    type,
    0U,
    GetMessageTime() / 1e3,
    (double)pos.x,
    (double)pos.y,
    (double)root_pos.x,
    (double)root_pos.y,
    getModifiers(),
    PUGL_CROSSING_NORMAL,
  };

  PuglEvent crossingEvent = {{type, 0U}};
  crossingEvent.crossing  = ev;
  puglDispatchEvent(view, &crossingEvent);
}

static void
constrainAspect(const PuglView* const view,
                RECT* const           size,
                const WPARAM          wParam)
{
  const PuglArea minAspect = view->sizeHints[PUGL_MIN_ASPECT];
  const PuglArea maxAspect = view->sizeHints[PUGL_MAX_ASPECT];

  const float minA = (float)minAspect.width / (float)minAspect.height;
  const float maxA = (float)maxAspect.width / (float)maxAspect.height;
  const float w    = (float)(size->right - size->left);
  const float h    = (float)(size->bottom - size->top);
  const float a    = w / h;

  switch (wParam) {
  case WMSZ_TOP:
    size->top = (a < minA   ? (LONG)((float)size->bottom - (w * minA))
                 : a > maxA ? (LONG)((float)size->bottom - (w * maxA))
                            : size->top);
    break;
  case WMSZ_TOPRIGHT:
  case WMSZ_RIGHT:
  case WMSZ_BOTTOMRIGHT:
    size->right = (a < minA   ? (LONG)((float)size->left + (h * minA))
                   : a > maxA ? (LONG)((float)size->left + (h * maxA))
                              : size->right);
    break;
  case WMSZ_BOTTOM:
    size->bottom = (a < minA   ? (LONG)((float)size->top + (w * minA))
                    : a > maxA ? (LONG)((float)size->top + (w * maxA))
                               : size->bottom);
    break;
  case WMSZ_BOTTOMLEFT:
  case WMSZ_LEFT:
  case WMSZ_TOPLEFT:
    size->left = (a < minA   ? (LONG)((float)size->right - (h * minA))
                  : a > maxA ? (LONG)((float)size->right - (h * maxA))
                             : size->left);
    break;
  }
}

/*
  Handing keys an embedded view does not use to the host.

  The key goes to the top-level window the view sits in, not to its direct
  parent: hosts nest editors in container windows whose default window
  procedure ignores key messages, and handle their shortcuts at the top level.

  It is sent, not posted. A posted copy would travel through the host's
  message loop a second time, where accelerator tables and hooks have already
  seen the original, and it could only be handled after the view returned.
  Sending runs the host's handler while the original message is still being
  processed, so GetKeyState and GetMessageTime describe the right key. Across
  threads, SMTO_ABORTIFHUNG and a timeout keep a hung host from blocking the
  editor. Nothing touches the view after the send, since the host may close
  the editor in response to the key (Escape, say).

  Two guards keep a host that hands keys back to the focused child, as some
  wrappers do, from bouncing a key between itself and the view forever:

  - While a key is being sent on, puglWinForwardingKeys is nonzero on this
    thread, and any key message reaching a view then is dropped instead of
    dispatched or sent again. This catches a synchronous echo whatever the
    host did to the message.

  - The forwarded copy carries PUGL_WIN_FORWARDED_KEY in lParam, a bit that
    Windows reserves and never sets in key messages, so a copy the host posts
    back later, outside the send, is recognised as one of ours and dropped.
*/

#if defined(_MSC_VER)
#  define PUGL_WIN_THREAD_LOCAL __declspec(thread)
#else
#  define PUGL_WIN_THREAD_LOCAL __thread
#endif

#define PUGL_WIN_FORWARDED_KEY ((LPARAM)0x10000000) // lParam bit 28, reserved
#define PUGL_WIN_FORWARD_TIMEOUT_MS 500U

static PUGL_WIN_THREAD_LOCAL unsigned puglWinForwardingKeys = 0U;

static bool
isKeyMessage(const UINT message)
{
  return message == WM_KEYDOWN || message == WM_KEYUP ||
         message == WM_SYSKEYDOWN || message == WM_SYSKEYUP;
}

static bool
isForwardedKeyEcho(const UINT message, const LPARAM lParam)
{
  return isKeyMessage(message) &&
         (puglWinForwardingKeys != 0U || (lParam & PUGL_WIN_FORWARDED_KEY));
}

static void
forwardKeyToHost(PuglView* const view,
                 const UINT      message,
                 const WPARAM    wParam,
                 const LPARAM    lParam)
{
  HWND target = GetAncestor(view->impl->hwnd, GA_ROOT);
  if (!target || target == view->impl->hwnd) {
    target = (HWND)view->parent;
  }

  DWORD_PTR result = 0;
  ++puglWinForwardingKeys;
  SendMessageTimeout(target,
                     message,
                     wParam,
                     lParam | PUGL_WIN_FORWARDED_KEY,
                     SMTO_NORMAL | SMTO_ABORTIFHUNG,
                     PUGL_WIN_FORWARD_TIMEOUT_MS,
                     &result);
  --puglWinForwardingKeys;
}

static LRESULT
handleMessage(PuglView* view, UINT message, WPARAM wParam, LPARAM lParam)
{
  PuglEvent       event     = {{PUGL_NOTHING, 0U}};
  RECT            rect      = {0, 0, 0, 0};
  POINT           pt        = {0, 0};
  MINMAXINFO*     mmi       = NULL;
  void*           dummy_ptr = NULL;

  // A key this view already declined, handed back by the host: drop it, the
  // view has no use for it and sending it on again would start a loop
  if (view->parent && isForwardedKeyEcho(message, lParam)) {
    return 0;
  }

  if (InSendMessageEx(dummy_ptr)) {
    event.any.flags |= PUGL_IS_SEND_EVENT;
  }

  PuglWorldInternals* const world = view->world->impl;
  if (!view->parent && view->world->type == PUGL_PROGRAM &&
      (message == WM_QUERYENDSESSION || message == WM_ENDSESSION)) {
    return puglWinHandleSessionMessage(world, message, wParam, lParam);
  }
  if (!view->parent && puglWinIsDisplayNotification(message, wParam)) {
    ++world->displayRevision;
  }

  switch (message) {
  case WM_SETCURSOR:
    if (LOWORD(lParam) == HTCLIENT) {
      SetCursor(view->impl->cursor);
    } else {
      return DefWindowProcW(view->impl->hwnd, message, wParam, lParam);
    }
    break;
  case WM_SHOWWINDOW:
    if (wParam) {
      RedrawWindow(view->impl->hwnd,
                   NULL,
                   NULL,
                   RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_INTERNALPAINT);
    } else {
      puglWinPauseFrameClock(view);
    }

    view->impl->mapped = wParam;
    handleConfigure(view, &event);
    break;
  case WM_DISPLAYCHANGE:
    view->impl->scaleFactor = puglWinGetViewScaleFactor(view);
    break;
  case WM_GETDPISCALEDSIZE: {
    // Windows would scale the frame along with the content, and a frame does not follow the scale
    // exactly. Scale the content, and suggest the size it has inside the frame of the new DPI. The
    // size that comes in can be ahead of the one the window has, while the user resizes it.
    const HWND hwnd   = view->impl->hwnd;
    const UINT oldDpi = puglWinGetWindowDpi(hwnd);
    const UINT newDpi = (UINT)wParam;
    const PFN_AdjustWindowRectExForDpi adjust = (PFN_AdjustWindowRectExForDpi)GetProcAddress(
      GetModuleHandle(TEXT("user32.dll")), "AdjustWindowRectExForDpi");
    SIZE* const size  = (SIZE*)lParam;
    RECT        frame = {0, 0, 0, 0};
    if (view->parent || view->impl->fullscreen || IsIconic(hwnd) || IsZoomed(hwnd) ||
        !oldDpi || !newDpi || !size || !adjust || !GetWindowRect(hwnd, &frame) ||
        !GetClientRect(hwnd, &rect)) {
      return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    rect.right += size->cx - (frame.right - frame.left);
    rect.bottom += size->cy - (frame.bottom - frame.top);
    rect.right  = MulDiv(rect.right, (int)newDpi, (int)oldDpi);
    rect.bottom = MulDiv(rect.bottom, (int)newDpi, (int)oldDpi);
    if (!adjust(&rect, puglWinGetWindowFlags(view), FALSE, puglWinGetWindowExFlags(view), newDpi)) {
      return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    size->cx = rect.right - rect.left;
    size->cy = rect.bottom - rect.top;
    return TRUE;
  }
  case WM_DPICHANGED: {
    PuglInternals* const impl = view->impl;
    const UINT dpi = LOWORD(wParam);
    if (view->parent || !dpi || !lParam) {
      return DefWindowProcW(impl->hwnd, message, wParam, lParam);
    }

    const RECT* const suggested = (const RECT*)lParam;
    const bool changingStyle = impl->changingStyle;
    impl->scaleFactor = (double)dpi / 96.0;
    impl->dragScaled  = view->resizing;
    impl->dragSize.width = 0;
    ++world->displayRevision;

    // Apply the suggested frame before DGL refreshes the old-DPI size hints.
    // Publish one configure even if only the DPI changes.
    impl->changingStyle = true;
    SetWindowPos(impl->hwnd,
                 NULL,
                 suggested->left,
                 suggested->top,
                 suggested->right - suggested->left,
                 suggested->bottom - suggested->top,
                 SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER | SWP_NOSENDCHANGING);
    impl->changingStyle = changingStyle;
    handleConfigure(view, &event);
    break;
  }
  case WM_WINDOWPOSCHANGED:
    handleConfigure(view, &event);
    // Preserve WM_SIZE/WM_MOVE generation. In particular, WGL needs WM_SIZE to
    // resize its drawable; a Pugl configure event alone leaves the old buffer
    // dimensions and offsets/clips rendering after the native window shrinks.
    DefWindowProcW(view->impl->hwnd, message, wParam, lParam);
    break;
  case WM_SIZING:
    view->impl->dragSizing = true;
    if (puglIsValidArea(view->sizeHints[PUGL_MIN_ASPECT]) &&
        puglIsValidArea(view->sizeHints[PUGL_MAX_ASPECT])) {
      constrainAspect(view, (RECT*)lParam, wParam);
      return TRUE;
    }
    break;
  case WM_ENTERSIZEMOVE:
    view->resizing         = true;
    view->impl->dragSizing = false;
    puglDispatchSimpleEvent(view, PUGL_LOOP_ENTER);
    handleConfigure(view, &event);
    break;
  case WM_ENTERMENULOOP:
    puglDispatchSimpleEvent(view, PUGL_LOOP_ENTER);
    break;
  case WM_TIMER:
    if (wParam >= PUGL_USER_TIMER_MIN) {
      PuglEvent ev = {{PUGL_TIMER, 0U}};
      ev.timer.id  = wParam - PUGL_USER_TIMER_MIN;
      puglDispatchEvent(view, &ev);
    }
    break;
  case WM_EXITSIZEMOVE: {
    // Windows moves the window with the size it has worked out itself, and drops the one that
    // the application set for the new scale. The size that the user gave the window stays: by an
    // edge, or where the window was dropped.
    const HWND     hwnd  = view->impl->hwnd;
    const PuglArea size  = view->impl->dragSize;
    const bool     sized = view->impl->dragSizing || IsZoomed(hwnd) || puglWinIsArranged(hwnd);
    view->resizing             = false;
    view->impl->dragScaled     = false;
    view->impl->dragSize.width = 0;
    if (puglIsValidArea(size) && !sized) {
      puglSetWindowSize(view, size.width, size.height);
    }
    puglDispatchSimpleEvent(view, PUGL_LOOP_LEAVE);
    handleConfigure(view, &event);
    break;
  }
  case WM_EXITMENULOOP: {
    const HWND hwnd = view->impl->hwnd;
    puglDispatchSimpleEvent(view, PUGL_LOOP_LEAVE);
    releaseMenuKeys(view, hwnd);
    return 0;
  }
  case WM_GETMINMAXINFO: {
    // Track sizes include the frame and title bar, while Pugl size hints describe the client.
    mmi = (MINMAXINFO*)lParam;
    const PuglArea minSize = view->sizeHints[PUGL_MIN_SIZE];
    mmi->ptMinTrackSize.x = minSize.width;
    mmi->ptMinTrackSize.y = minSize.height;
    if (puglIsValidArea(minSize)) {
      const RECT minRect = adjustedWindowRect(view, 0, 0, minSize.width, minSize.height);
      mmi->ptMinTrackSize.x = minRect.right - minRect.left;
      mmi->ptMinTrackSize.y = minRect.bottom - minRect.top;
    }
    if (puglIsValidArea(view->sizeHints[PUGL_MAX_SIZE])) {
      const PuglArea maxSize = view->sizeHints[PUGL_MAX_SIZE];
      const RECT maxRect = adjustedWindowRect(view, 0, 0, maxSize.width, maxSize.height);
      mmi->ptMaxTrackSize.x = maxRect.right - maxRect.left;
      mmi->ptMaxTrackSize.y = maxRect.bottom - maxRect.top;
    }
    break;
  }
  case WM_PAINT:
    GetUpdateRect(view->impl->hwnd, &rect, false);
    event.expose.type   = PUGL_EXPOSE;
    event.expose.x      = (PuglCoord)rect.left;
    event.expose.y      = (PuglCoord)rect.top;
    event.expose.width  = (PuglSpan)(rect.right - rect.left);
    event.expose.height = (PuglSpan)(rect.bottom - rect.top);
    break;
  case WM_ERASEBKGND:
    return true;
  case WM_MOUSEMOVE:
    pt.x = GET_X_LPARAM(lParam);
    pt.y = GET_Y_LPARAM(lParam);

    if (!view->impl->mouseTracked) {
      TRACKMOUSEEVENT tme = PUGL_INIT_STRUCT;

      tme.cbSize    = sizeof(tme);
      tme.dwFlags   = TME_LEAVE;
      tme.hwndTrack = view->impl->hwnd;
      TrackMouseEvent(&tme);

      handleCrossing(view, PUGL_POINTER_IN, pt);
      view->impl->mouseTracked = true;
    }

    ClientToScreen(view->impl->hwnd, &pt);
    event.motion.type  = PUGL_MOTION;
    event.motion.time  = GetMessageTime() / 1e3;
    event.motion.x     = GET_X_LPARAM(lParam);
    event.motion.y     = GET_Y_LPARAM(lParam);
    event.motion.xRoot = pt.x;
    event.motion.yRoot = pt.y;
    event.motion.state = getModifiers();
    break;
  case WM_MOUSELEAVE:
    GetCursorPos(&pt);
    ScreenToClient(view->impl->hwnd, &pt);
    handleCrossing(view, PUGL_POINTER_OUT, pt);
    view->impl->mouseTracked = false;
    break;
  case WM_LBUTTONDOWN:
    initMouseEvent(&event, view, 0, true, lParam);
    break;
  case WM_MBUTTONDOWN:
    initMouseEvent(&event, view, 2, true, lParam);
    break;
  case WM_RBUTTONDOWN:
    initMouseEvent(&event, view, 1, true, lParam);
    break;
  case WM_XBUTTONDOWN:
    if (GET_XBUTTON_WPARAM(wParam) == XBUTTON1) {
      initMouseEvent(&event, view, 3, true, lParam);
    } else {
      initMouseEvent(&event, view, 4, true, lParam);
    }
    break;
  case WM_LBUTTONUP:
    initMouseEvent(&event, view, 0, false, lParam);
    break;
  case WM_MBUTTONUP:
    initMouseEvent(&event, view, 2, false, lParam);
    break;
  case WM_RBUTTONUP:
    initMouseEvent(&event, view, 1, false, lParam);
    break;
  case WM_XBUTTONUP:
    if (GET_XBUTTON_WPARAM(wParam) == XBUTTON1) {
      initMouseEvent(&event, view, 3, false, lParam);
    } else {
      initMouseEvent(&event, view, 4, false, lParam);
    }
    break;
  case WM_MOUSEWHEEL:
    initScrollEvent(&event, view, lParam);
    event.scroll.dy = GET_WHEEL_DELTA_WPARAM(wParam) / (double)WHEEL_DELTA;
    event.scroll.direction =
      (event.scroll.dy > 0 ? PUGL_SCROLL_UP : PUGL_SCROLL_DOWN);
    break;
  case WM_MOUSEHWHEEL:
    initScrollEvent(&event, view, lParam);
    event.scroll.dx = GET_WHEEL_DELTA_WPARAM(wParam) / (double)WHEEL_DELTA;
    event.scroll.direction =
      (event.scroll.dx > 0 ? PUGL_SCROLL_RIGHT : PUGL_SCROLL_LEFT);
    break;
  case WM_KEYDOWN:
  case WM_SYSKEYDOWN:
    if (lParam & (1 << 30)) {
      // The key was down before.
      if (view->hints[PUGL_IGNORE_KEY_REPEAT]) {
        // The view left the key to the host when it was pressed, so the host needs the repeats too.
        if (view->parent && view->impl->hostKeys[wParam & 0xFF]) {
          forwardKeyToHost(view, message, wParam, lParam);
        }
        return 0;
      }
      event.any.flags |= PUGL_IS_REPEAT;
    } else {
      forgetMenuKey(view->impl, wParam);
    }
    view->impl->hostKeys[wParam & 0xFF] = false;
    initKeyEvent(&event.key, view, true, wParam, lParam);
    break;
  case WM_KEYUP:
    view->impl->hostKeys[wParam & 0xFF] = false;
    forgetMenuKey(view->impl, wParam);
    initKeyEvent(&event.key, view, false, wParam, lParam);
    break;
  case WM_IME_SETCONTEXT:
    return DefWindowProcW(view->impl->hwnd, message, wParam,
      view->textInputEnabled ? lParam & ~ISC_SHOWUICOMPOSITIONWINDOW : lParam);
  case WM_IME_STARTCOMPOSITION:
    if (!view->textInputEnabled) {
      return DefWindowProcW(view->impl->hwnd, message, wParam, lParam);
    }
    view->impl->imeComposing = true;
    view->impl->imeConsumedResult = false;
    puglWinPositionIme(view);
    return 0;
  case WM_IME_COMPOSITION:
    return view->textInputEnabled
      ? puglWinHandleImeComposition(view, wParam, lParam, event.any.flags)
      : DefWindowProcW(view->impl->hwnd, message, wParam, lParam);
  case WM_IME_ENDCOMPOSITION:
    if (!view->textInputEnabled) {
      return DefWindowProcW(view->impl->hwnd, message, wParam, lParam);
    }
    view->impl->imeComposing = false;
    puglWinClearPreedit(view, event.any.flags);
    return 0;
  case WM_IME_NOTIFY: {
    const HWND hwnd = view->impl->hwnd;
    if (view->textInputEnabled && wParam == IMN_OPENCANDIDATE) {
      puglWinPositionIme(view);
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
  }
  case WM_IME_CHAR:
    if (!view->textInputEnabled) {
      return DefWindowProcW(view->impl->hwnd, message, wParam, lParam);
    }
    if (view->impl->imeConsumedResult) {
      return 0;
    }
    // An IME that provides only a character can still use the usual key path.
    // Fall through
  case WM_CHAR:
    if (!initCharEvent(&event, view, wParam, lParam)) {
      return 0;
    }
    break;
  case WM_SETFOCUS:
    // Remember where the focus came from, so an embedded view that took it on a
    // click can give it back (see puglWin32ReturnFocus in DAF's pugl.cpp)
    if (wParam && (HWND)wParam != view->impl->hwnd &&
        !IsChild(view->impl->hwnd, (HWND)wParam)) {
      view->impl->prevFocus = (HWND)wParam;
    }
    if (view->textInputEnabled) {
      view->impl->imeConsumedResult = false;
      puglWinPositionIme(view);
    }
    event.type = PUGL_FOCUS_IN;
    break;
  case WM_KILLFOCUS: {
    const HWND hwnd = view->impl->hwnd;
    view->impl->highSurrogate = 0;
    memset(view->impl->hostKeys, 0, sizeof(view->impl->hostKeys));
    memset(view->impl->menuKeys, 0, sizeof(view->impl->menuKeys));
    ++view->textInputGeneration;
    view->impl->imeComposing = false;
    puglWinClearPreedit(view, event.any.flags);
    if ((PuglView*)GetWindowLongPtrW(hwnd, GWLP_USERDATA) != view) {
      return 0;
    }
    event.type = PUGL_FOCUS_OUT;
    break;
  }
  case WM_SYSKEYUP:
    view->impl->hostKeys[wParam & 0xFF] = false;
    forgetMenuKey(view->impl, wParam);
    initKeyEvent(&event.key, view, false, wParam, lParam);
    break;
  case WM_SYSCHAR:
    return TRUE;
  case PUGL_LOCAL_CLIENT_MSG:
    event.client.type  = PUGL_CLIENT;
    event.client.data1 = (uintptr_t)wParam;
    event.client.data2 = (uintptr_t)lParam;
    break;
  case WM_QUIT:
  case PUGL_LOCAL_CLOSE_MSG:
    event.any.type = PUGL_CLOSE;
    break;
  default:
    return DefWindowProcW(view->impl->hwnd, message, wParam, lParam);
  }

  if (event.type == PUGL_CONFIGURE && view->impl->changingStyle) {
    return 0;
  }

  // Alt and F4 close the window even when the view uses all keys, as it does for a text field.
  // The system would open a menu for others that go with Alt.
  const bool closes = message == WM_SYSKEYDOWN && wParam == VK_F4 &&
                      event.type == PUGL_KEY_PRESS && !view->parent;
  // Whatever a timer or another message has called by now may have freed the view.
  const HWND hwnd = closes ? view->impl->hwnd : NULL;

  const PuglStatus status = puglDispatchEvent(view, &event);
  if (closes) {
    // Windows closes the active window. That is another one if the view has closed or hidden its own.
    return GetActiveWindow() == hwnd ? DefWindowProcW(hwnd, message, wParam, lParam) : 0;
  }

  if (status == PUGL_UNSUPPORTED &&
      (event.type == PUGL_KEY_PRESS || event.type == PUGL_KEY_RELEASE)) {
    if (view->parent) {
      // A key an embedded view does not use goes to the host, so host shortcuts
      // keep working while the view has the keyboard focus, see forwardKeyToHost
      if (event.type == PUGL_KEY_PRESS) {
        view->impl->hostKeys[wParam & 0xFF] = true;
      }
      forwardKeyToHost(view, message, wParam, lParam);
    } else if (message == WM_SYSKEYDOWN && wParam == VK_SPACE && (lParam & (1 << 29))) {
      // Alt and Space open the window's menu. Windows does that for their character, which does not
      // show whether the view has used the keys.
      const LPARAM altIsRight = GetKeyState(VK_RMENU) < 0;
      view->impl->menuKeys[0] = lParam | keyUp;
      view->impl->menuKeys[1] = keyUp | 1 | ((LPARAM)MapVirtualKey(VK_MENU, MAPVK_VK_TO_VSC) << 16) | (altIsRight << 24);
      PostMessageW(view->impl->hwnd, WM_SYSCOMMAND, SC_KEYMENU, L' ');
    }
  }

  return 0;
}

PuglStatus
puglGrabFocus(PuglView* view)
{
  return puglWinStatus(!!SetFocus(view->impl->hwnd));
}

bool
puglHasFocus(const PuglView* view)
{
  return GetFocus() == view->impl->hwnd;
}

static bool
styleIsMaximized(const PuglViewStyleFlags flags)
{
  return (flags & PUGL_VIEW_STYLE_TALL) && (flags & PUGL_VIEW_STYLE_WIDE);
}

static PuglStatus
setFullscreen(PuglView* const view, const bool fullscreen, const bool maximized)
{
  PuglInternals* const impl = view->impl;
  const HWND           hwnd = impl->hwnd;
  const LONG           oldStyle = GetWindowLong(hwnd, GWL_STYLE);
  const bool           wasFullscreen = impl->fullscreen;

  WINDOWPLACEMENT placement = PUGL_INIT_STRUCT;
  placement.length = sizeof(placement);
  if (!GetWindowPlacement(hwnd, &placement)) {
    return PUGL_FAILURE;
  }

  MONITORINFO monitorInfo = PUGL_INIT_STRUCT;
  monitorInfo.cbSize = sizeof(monitorInfo);
  if (fullscreen && !GetMonitorInfo(puglWinGetMonitor(view), &monitorInfo)) {
    return PUGL_FAILURE;
  }

  if (fullscreen && (IsIconic(hwnd) || IsZoomed(hwnd))) {
    ShowWindow(hwnd, SW_SHOWNORMAL);
  }

  impl->fullscreen = fullscreen;
  const LONG currentStyle = GetWindowLong(hwnd, GWL_STYLE);
  const LONG runtimeStyle = WS_VISIBLE | WS_DISABLED | WS_MINIMIZE | WS_MAXIMIZE;
  const LONG style = (LONG)puglWinGetWindowFlags(view) | (currentStyle & runtimeStyle);
  SetLastError(ERROR_SUCCESS);
  const bool changed = SetWindowLong(hwnd, GWL_STYLE, style) || GetLastError() == ERROR_SUCCESS;

  const UINT frameFlags = SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER;
  bool       positioned = false;
  if (changed && fullscreen) {
    const RECT screen = monitorInfo.rcMonitor;
    positioned = !!SetWindowPos(hwnd, NULL, screen.left, screen.top,
                                screen.right - screen.left, screen.bottom - screen.top, frameFlags);
    if (positioned) {
      impl->oldPlacement = placement;
      impl->oldPlacement.showCmd = maximized ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL;
    }
  } else if (changed) {
    WINDOWPLACEMENT restorePlacement = impl->oldPlacement;
    restorePlacement.showCmd = maximized ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL;
    positioned = SetWindowPlacement(hwnd, &restorePlacement) &&
                 SetWindowPos(hwnd, NULL, 0, 0, 0, 0, frameFlags | SWP_NOMOVE | SWP_NOSIZE);
  }

  if (!positioned) {
    impl->fullscreen = wasFullscreen;
    SetWindowLong(hwnd, GWL_STYLE, oldStyle);
    SetWindowPlacement(hwnd, &placement);
    SetWindowPos(hwnd, NULL, 0, 0, 0, 0, frameFlags | SWP_NOMOVE | SWP_NOSIZE);
    return PUGL_FAILURE;
  }

  return PUGL_SUCCESS;
}

PuglStatus
puglSetViewStyle(PuglView* const view, const PuglViewStyleFlags flags)
{
  PuglInternals* const impl = view->impl;
  const HWND           hwnd = impl->hwnd;
  if (!hwnd || impl->changingStyle) {
    return PUGL_BAD_CALL;
  }

  const bool fullscreen = flags & PUGL_VIEW_STYLE_FULLSCREEN;
  const bool minimized  = flags & PUGL_VIEW_STYLE_HIDDEN;
  const bool maximized  = styleIsMaximized(flags);
  const bool stateChanged = fullscreen != impl->fullscreen ||
                            minimized != !!IsIconic(hwnd) || maximized != isMaximized(impl);
  PuglStatus status = PUGL_SUCCESS;

  if (stateChanged) {
    // A fullscreen transition can require several synchronous window messages.
    // Publish the final geometry after restoring/applying the frame and placement.
    impl->changingStyle = true;
    if (fullscreen != impl->fullscreen) {
      status = setFullscreen(view, fullscreen, maximized);
    }

    if (status == PUGL_SUCCESS) {
      if (fullscreen) {
        impl->oldPlacement.showCmd = maximized ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL;
      }
      if (minimized) {
        if (!IsIconic(hwnd)) {
          ShowWindow(hwnd, SW_SHOWMINIMIZED);
        }
      } else if (IsIconic(hwnd) || (!fullscreen && maximized != !!IsZoomed(hwnd))) {
        ShowWindow(hwnd, fullscreen ? SW_RESTORE : (maximized ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL));
      }
    }
    impl->changingStyle = false;
  }

  if ((puglGetViewStyle(view) ^ flags) & PUGL_VIEW_STYLE_DEMANDING) {
    FLASHWINFO info = {sizeof(FLASHWINFO), hwnd, FLASHW_ALL | FLASHW_TIMERNOFG, 1, 0};
    FlashWindowEx(&info);
  }

  if (stateChanged) {
    PuglEvent event = {{PUGL_NOTHING, 0U}};
    handleConfigure(view, &event);
    puglDispatchEvent(view, &event);
  }
  return status;
}

PUGL_CONST_FUNC PuglStatus
puglApplySizeHint(PuglView* const    PUGL_UNUSED(view),
                  const PuglSizeHint PUGL_UNUSED(hint))
{
  return PUGL_SUCCESS;
}

PuglStatus
puglStartTimer(PuglView* view, uintptr_t id, double timeout)
{
  const UINT msec = (UINT)floor(timeout * 1000.0);

  SetTimer(view->impl->hwnd, PUGL_USER_TIMER_MIN + id, msec, NULL);
  return PUGL_SUCCESS;
}

PuglStatus
puglStopTimer(PuglView* view, uintptr_t id)
{
  return puglWinStatus(KillTimer(view->impl->hwnd, PUGL_USER_TIMER_MIN + id));
}

PuglStatus
puglSendEvent(PuglView* view, const PuglEvent* event)
{
  if (!view->impl->hwnd || view->world->state == PUGL_WORLD_EXPOSING) {
    return PUGL_FAILURE;
  }

  if (event->type == PUGL_CLOSE) {
    return puglWinStatus(PostMessage(view->impl->hwnd, WM_CLOSE, 0, 0));
  }

  if (event->type == PUGL_CLIENT) {
    return puglWinStatus(PostMessage(view->impl->hwnd,
                                     PUGL_LOCAL_CLIENT_MSG,
                                     (WPARAM)event->client.data1,
                                     (LPARAM)event->client.data2));
  }

  return PUGL_UNSUPPORTED;
}

static PuglStatus
puglDispatchViewEvents(PuglView* view)
{
  /* Windows has no facility to process only currently queued messages, which
     causes the event loop to run forever in cases like mouse movement where
     the queue is constantly being filled with new messages.  To work around
     this, we post a message to ourselves before starting, record its time
     when it is received, then break the loop on the first message that was
     created afterwards. */

  /* DGL: until the mark is seen, the pass also ends at the first message
     newer than its own start, since a modal loop inside a dispatched message
     can take the mark. Times are compared as GetTickCount wraps.
     A message can free the view, and the pass ends as its window is gone. */
  const HWND hwnd  = view->impl->hwnd;
  DWORD      limit = GetTickCount();
  MSG        msg;
  while (PeekMessageW(&msg, hwnd, 0, 0, PM_REMOVE)) {
    if (msg.message == PUGL_LOCAL_MARK_MSG) {
      limit = (DWORD)GetMessageTime();
    } else {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
      if ((LONG)((DWORD)GetMessageTime() - limit) > 0) {
        break;
      }
    }
  }

  return PUGL_SUCCESS;
}

/* DGL: a program also dispatches its display listener and its thread's OLE
   window. COM delivers external drag calls to the OLE window, so dispatch
   those while a drop target holds OLE. Modules leave this to their host.
   Bound each pass by its start time, compare as GetTickCount wraps and leave
   any WM_QUIT queued for the application. */
static void
puglDispatchAuxiliaryEvents(const HWND hwnd)
{
  if (!hwnd) {
    return;
  }

  const DWORD limit = GetTickCount();
  MSG         msg;
  while (PeekMessage(&msg, hwnd, 0, 0, PM_NOREMOVE) && msg.message != WM_QUIT) {
    if (!PeekMessage(&msg, hwnd, msg.message, msg.message, PM_REMOVE)) {
      break;
    }

    TranslateMessage(&msg);
    DispatchMessage(&msg);
    if ((LONG)((DWORD)GetMessageTime() - limit) > 0) {
      break;
    }
  }
}

static PuglStatus
puglDispatchWinEvents(PuglWorld* world)
{
  for (size_t i = 0; i < world->numViews; ++i) {
    PostMessage(world->views[i]->impl->hwnd, PUGL_LOCAL_MARK_MSG, 0, 0);
  }

  for (size_t i = 0; i < world->numViews; ++i) {
    puglDispatchViewEvents(world->views[i]);
  }

  if (world->type == PUGL_PROGRAM) {
    puglDispatchAuxiliaryEvents(world->impl->wakeWindow);
    puglDispatchAuxiliaryEvents(world->impl->displayListener);
    puglDispatchAuxiliaryEvents(puglWinDropOleWindow());
  }

  puglWinSettleDropOle();
  return PUGL_SUCCESS;
}

#ifdef __cplusplus
static void
puglPlatformSetNativeQuitRequestHandler(PuglWorld* const world,
                                         const PuglNativeQuitRequestFunc callback,
                                         void* const data,
                                         const bool canDefer)
{
  world->impl->quitRequest     = callback;
  world->impl->quitRequestData = data;
  world->impl->canDeferQuit    = canDefer;
}

static bool
puglPlatformWake(const PuglWorld* const world) noexcept
{
  const HWND window = world->impl->wakeWindow;
  return window && PostMessage(window, PUGL_LOCAL_WAKE_MSG, 0, 0);
}

struct PuglWinFrameClock {
  PuglWorld* world = nullptr;
  std::mutex mutex;
  std::condition_variable changed;
  std::thread thread;
  HWND window = NULL;
  HMONITOR monitor = NULL;
  uint64_t displayRevision = 0;
  uint64_t visibilityGeneration = 0;
  double lastTime = 0.0;
  double time = 0.0;
  double rate = 0.0;
  bool active = false;
  bool stop = false;
};

static IDXGIOutput*
puglWinFindFrameOutput(HMODULE const dxgi, const HMONITOR monitor, double& rate)
{
  using CreateFactory = HRESULT(WINAPI*)(REFIID, void**);
  const auto createFactory = dxgi ? (CreateFactory)GetProcAddress(dxgi, "CreateDXGIFactory1") : nullptr;
  // IID_IDXGIFactory1 from dxgi.h, kept here so dynamic loading needs no dxguid import.
  static const GUID factoryId =
    {0x770AAE78, 0xF26F, 0x4DBA, {0xA8, 0x29, 0x25, 0x3C, 0x83, 0xD1, 0xB3, 0x87}};
  IDXGIFactory1* factory = nullptr;
  if (!createFactory || FAILED(createFactory(factoryId, (void**)&factory))) {
    return nullptr;
  }

  IDXGIOutput* matched = nullptr;
  IDXGIAdapter1* adapter = nullptr;
  for (UINT a = 0; !matched && SUCCEEDED(factory->EnumAdapters1(a, &adapter)); ++a) {
    IDXGIOutput* output = nullptr;
    for (UINT o = 0; SUCCEEDED(adapter->EnumOutputs(o, &output)); ++o) {
      DXGI_OUTPUT_DESC desc = PUGL_INIT_STRUCT;
      if (SUCCEEDED(output->GetDesc(&desc)) && desc.AttachedToDesktop && desc.Monitor == monitor) {
        matched = output;
        DXGI_ADAPTER_DESC1 adapterDesc = PUGL_INIT_STRUCT;
        // A virtual adapter can advertise an emulated mode unrelated to its vblank cadence.
        if (SUCCEEDED(adapter->GetDesc1(&adapterDesc)) &&
            !(adapterDesc.Flags & (DXGI_ADAPTER_FLAG_REMOTE | DXGI_ADAPTER_FLAG_SOFTWARE)) &&
            adapterDesc.VendorId != 0x1414U) {
          DEVMODEW mode = PUGL_INIT_STRUCT;
          mode.dmSize = sizeof(mode);
          if (EnumDisplaySettingsW(desc.DeviceName, ENUM_CURRENT_SETTINGS, &mode) &&
              (mode.dmFields & DM_DISPLAYFREQUENCY) && mode.dmDisplayFrequency > 1U) {
            rate = mode.dmDisplayFrequency;
          }
        }
        break;
      }
      output->Release();
    }
    adapter->Release();
  }
  factory->Release();
  return matched;
}

// Owns the monitor wait and its native samples exclusively on the worker thread.
class PuglWinFrameSource {
public:
  explicit PuglWinFrameSource(PuglWorld* const world)
    : world_(world)
    , dxgi_(LoadLibraryExW(L"dxgi.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32))
  {}

  ~PuglWinFrameSource()
  {
    if (output_) {
      output_->Release();
    }
    if (dxgi_) {
      FreeLibrary(dxgi_);
    }
    if (timer_) {
      CloseHandle(timer_);
    }
  }

  void reset(const HMONITOR monitor)
  {
    if (output_) {
      output_->Release();
    }
    modeRate_ = 0.0;
    output_ = puglWinFindFrameOutput(dxgi_, monitor, modeRate_);
    refresh_ = 0;
    fastReturns_ = 0;
    compositionFailures_ = 0;
    observedRate_ = 0.0;
    observationStart_ = 0.0;
    observations_ = 0;
    lastSample_ = 0.0;
  }

  /// Keep the time until the next sample out of the rate that is worked out from them
  void pause() { observationStart_ = 0.0; }

  bool sample(double& time, double& rate)
  {
    if (output_) {
      const double start = puglGetTime(world_);
      const HRESULT status = output_->WaitForVBlank();
      time = puglGetTime(world_);
      if (SUCCEEDED(status) && time - start >= 0.001) {
        fastReturns_ = 0;
        return observe(time, modeRate_, rate);
      }
      if (SUCCEEDED(status) && ++fastReturns_ < 3) {
        return false;
      }
      // Disconnected or virtual outputs can fail to provide a blocking vblank wait.
      output_->Release();
      output_ = nullptr;
      observedRate_ = 0.0;
      observationStart_ = 0.0;
    }

    if (compositionFailures_ >= 3) {
      return waitForTimer(time, rate);
    }

    DWM_TIMING_INFO timing = PUGL_INIT_STRUCT;
    timing.cbSize = sizeof(timing);
    if (FAILED(DwmFlush()) || FAILED(DwmGetCompositionTimingInfo(NULL, &timing)) ||
        !timing.cRefresh || !timing.qpcVBlank) {
      ++compositionFailures_;
      return false;
    }
    compositionFailures_ = 0;
    const bool advanced = timing.cRefresh > refresh_;
    refresh_ = timing.cRefresh;
    time = (double)timing.qpcVBlank / world_->impl->timerFrequency - world_->startTime;
    // DWM's nominal refresh is session-wide. Report its measured composition cadence
    // given by genuine refresh timestamps, independently of UI callback delivery.
    return advanced && observe(time, 0.0, rate);
  }

private:
  /// Stand in for the clocks that some virtual desktops leave stopped, at an unknown refresh rate
  bool waitForTimer(double& time, double& rate)
  {
    static const double period = 1.0 / 60.0;
    if (!timer_) {
      // The default resolution is about as long as a frame. Windows before 10 has no other.
      timer_ = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
      timer_ = timer_ ? timer_ : CreateWaitableTimerW(NULL, FALSE, NULL);
    }

    // Keep to the schedule, skipping the ticks that have been missed.
    const double now = puglGetTime(world_);
    tick_ += period * MAX(1.0, ceil((now - tick_) / period));
    LARGE_INTEGER due;
    due.QuadPart = -(LONGLONG)((tick_ - now) * 1.0e7);
    if (!timer_ || !SetWaitableTimer(timer_, &due, 0, NULL, NULL, FALSE) ||
        WaitForSingleObject(timer_, 100U) != WAIT_OBJECT_0) {
      Sleep((DWORD)(period * 1000.0));
    }
    time = tick_;
    rate = 0.0;
    return true;
  }

  bool observe(const double time, const double modeRate, double& rate)
  {
    if (time <= lastSample_) {
      return false;
    }
    lastSample_ = time;
    if (modeRate > 0.0) {
      rate = modeRate;
      return true;
    }

    if (observationStart_ == 0.0) {
      observationStart_ = time;
      observations_ = 0;
    } else {
      ++observations_;
      const double elapsed = time - observationStart_;
      if (elapsed >= 0.5) {
        observedRate_ = observations_ / elapsed;
        observationStart_ = time;
        observations_ = 0;
      }
    }
    rate = observedRate_;
    return true;
  }

  PuglWorld* const world_;
  const HMODULE dxgi_;
  IDXGIOutput* output_ = nullptr;
  HANDLE timer_ = NULL;
  uint64_t refresh_ = 0;
  double modeRate_ = 0.0;
  double observedRate_ = 0.0;
  double observationStart_ = 0.0;
  double lastSample_ = 0.0;
  double tick_ = 0.0;
  unsigned observations_ = 0;
  unsigned fastReturns_ = 0;
  unsigned compositionFailures_ = 0;
};

static bool
puglWinIsCloaked(const HWND window)
{
  DWORD cloaked = 0;
  return SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked;
}

// Works out whether anything of a view can be seen. No message tells a window what covers it, or
// that its desktop has cloaked it, so the worker has to look. Used on that thread only.
class PuglWinCoverage {
public:
  PuglWinCoverage()
    : visible_(CreateRectRgn(0, 0, 0, 0))
    , other_(CreateRectRgn(0, 0, 0, 0))
  {
    // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 in older SDKs. DWM reports the frame that a window
    // shows in physical pixels to any thread, but window rectangles only to one that asks for them.
    const PFN_SetThreadDpiAwarenessContext setDpiContext =
      (PFN_SetThreadDpiAwarenessContext)GetProcAddress(
        GetModuleHandle(TEXT("user32.dll")), "SetThreadDpiAwarenessContext");
    physical_ = setDpiContext && setDpiContext((HANDLE)(INT_PTR)-4);
  }

  ~PuglWinCoverage()
  {
    DeleteObject(visible_);
    DeleteObject(other_);
  }

  PuglWinCoverage(const PuglWinCoverage&) = delete;
  PuglWinCoverage& operator=(const PuglWinCoverage&) = delete;

  /// Return whether other windows, the view's parents or the edges of the displays hide all of it
  bool hides(const HWND view)
  {
    root_ = GetAncestor(view, GA_ROOT);
    RECT bounds;
    if (!root_ || !visible_ || !other_ || !GetWindowRect(view, &bounds)) {
      return false;
    }
    if (puglWinIsCloaked(root_)) {
      return true;
    }

    for (HWND parent = view; parent != root_ && (parent = GetAncestor(parent, GA_PARENT));) {
      RECT client;
      if (GetClientRect(parent, &client)) {
        MapWindowPoints(parent, NULL, (POINT*)&client, 2);
        IntersectRect(&bounds, &bounds, &client);
      }
    }

    SetRectRgn(visible_, 0, 0, 0, 0);
    EnumDisplayMonitors(NULL, &bounds, addDisplay, (LPARAM)this);
    SetRectRgn(other_, bounds.left, bounds.top, bounds.right, bounds.bottom);
    left_ = CombineRgn(visible_, visible_, other_, RGN_AND);
    if (left_ != NULLREGION) {
      EnumWindows(removeWindow, (LPARAM)this);
    }
    return left_ == NULLREGION;
  }

private:
  static BOOL CALLBACK
  addDisplay(HMONITOR, HDC, RECT* const bounds, const LPARAM data)
  {
    PuglWinCoverage* const self = (PuglWinCoverage*)data;
    SetRectRgn(self->other_, bounds->left, bounds->top, bounds->right, bounds->bottom);
    CombineRgn(self->visible_, self->visible_, self->other_, RGN_OR);
    return TRUE;
  }

  /// Take a window above the view from what can be seen of it. They come from the top down.
  static BOOL CALLBACK
  removeWindow(const HWND window, const LPARAM data)
  {
    PuglWinCoverage* const self = (PuglWinCoverage*)data;
    if (window == self->root_) {
      return FALSE;
    }

    RECT bounds;
    if (self->getOpaqueBounds(window, bounds)) {
      SetRectRgn(self->other_, bounds.left, bounds.top, bounds.right, bounds.bottom);
      self->left_ = CombineRgn(self->visible_, self->visible_, self->other_, RGN_DIFF);
    }
    return self->left_ != NULLREGION;
  }

  /// Get the area where a window lets nothing show through. When in doubt there is none, since a
  /// frame too many costs less than a view that stands still in plain sight.
  bool getOpaqueBounds(const HWND window, RECT& bounds) const
  {
    if (!IsWindowVisible(window) || IsIconic(window) || puglWinIsCloaked(window)) {
      return false;
    }

    // A tool window can be larger than what it shows.
    const LONG_PTR style = GetWindowLongPtr(window, GWL_EXSTYLE);
    if (style & (WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT | WS_EX_NOREDIRECTIONBITMAP)) {
      return false;
    }
    if (style & WS_EX_LAYERED) {
      BYTE  alpha = 0;
      DWORD flags = 0;
      if (!GetLayeredWindowAttributes(window, NULL, &alpha, &flags) || (flags & LWA_COLORKEY) ||
          ((flags & LWA_ALPHA) && alpha < 255)) {
        return false;
      }
    }

    RECT      shape;
    const int region = GetWindowRgnBox(window, &shape);
    if (region == ERROR) {
      // The window rectangle can include borders for resizing that are not drawn, which only DWM knows.
      return physical_ && SUCCEEDED(DwmGetWindowAttribute(
                            window, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof(bounds)));
    }
    if (region == COMPLEXREGION || !GetWindowRect(window, &bounds)) {
      return false;
    }
    OffsetRect(&shape, bounds.left, bounds.top);
    return IntersectRect(&bounds, &bounds, &shape);
  }

  const HRGN visible_;
  const HRGN other_;
  HWND root_ = NULL;
  int left_ = ERROR;
  bool physical_ = false;
};

// Hold the clock mutex while changing visibility, so an in-flight sample can
// never be delivered after a hide followed by a show.
static void
puglWinSetFrameVisibility(PuglWinFrameClock* const clock, const bool visible)
{
  if (clock->active != visible) {
    clock->active = visible;
    ++clock->visibilityGeneration;
    clock->time = 0.0;
    if (visible) {
      clock->lastTime = MAX(clock->lastTime, puglGetTime(clock->world));
    }
    clock->changed.notify_one();
  }
}

static void
puglWinPauseFrameClock(PuglView* const view)
{
  if (PuglWinFrameClock* const clock = view->impl->frameClock) {
    const std::lock_guard<std::mutex> lock(clock->mutex);
    puglWinSetFrameVisibility(clock, false);
  }
}

static void
puglWinRunFrameClock(PuglWinFrameClock* const clock)
{
  PuglWinFrameSource source(clock->world);
  PuglWinCoverage coverage;
  double coverageTime = 0.0;
  uint64_t previousGeneration = 0;
  std::unique_lock<std::mutex> lock(clock->mutex);
  while (!clock->stop) {
    clock->changed.wait(lock, [clock] { return clock->stop || clock->active; });
    if (clock->stop) {
      break;
    }

    const uint64_t generation = clock->visibilityGeneration;
    const HMONITOR monitor = clock->monitor;
    const HWND window = clock->window;
    lock.unlock();
    if (generation != previousGeneration) {
      source.reset(monitor);
      previousGeneration = generation;
      coverageTime = 0.0;
    }
    const double start = puglGetTime(clock->world);
    if (start >= coverageTime) {
      const bool hidden = coverage.hides(window);
      coverageTime = hidden ? 0.0 : start + 0.1;
      if (hidden) {
        source.pause();
        lock.lock();
        clock->time = 0.0;
        clock->changed.wait_for(lock, std::chrono::milliseconds(100), [clock, generation] {
          return clock->stop || generation != clock->visibilityGeneration;
        });
        continue;
      }
    }
    double time = 0.0, rate = 0.0;
    const bool sampled = source.sample(time, rate);
    const double now = puglGetTime(clock->world);
    lock.lock();
    if (clock->stop || generation != clock->visibilityGeneration) {
      continue;
    }

    if (sampled && time > clock->lastTime) {
      const bool needsWake = clock->time == 0.0;
      clock->rate = rate;
      clock->lastTime = clock->time = time;
      // Keep waiting for the next native frame while the UI consumes this one.
      // A busy UI takes the most recent sample without accumulating messages.
      if (needsWake) {
        puglPlatformWake(clock->world);
      }
    } else if (now - start < 0.001) {
      // A failed or nonblocking wait should not cause a busy loop.
      clock->changed.wait_for(lock, std::chrono::milliseconds(4), [clock, generation] {
        return clock->stop || generation != clock->visibilityGeneration;
      });
    }
  }
}

static bool
puglPlatformSetFrameCallback(PuglView* const view, const bool enabled)
{
  PuglWinFrameClock*& clock = view->impl->frameClock;
  if (enabled && !clock) {
    auto next = std::unique_ptr<PuglWinFrameClock>(new (std::nothrow) PuglWinFrameClock);
    if (!next) {
      return false;
    }
    next->world = view->world;
    try {
      next->thread = std::thread(puglWinRunFrameClock, next.get());
    } catch (const std::system_error&) {
      return false;
    }
    clock = next.release();
  } else if (!enabled && clock) {
    {
      const std::lock_guard<std::mutex> lock(clock->mutex);
      clock->stop = true;
      clock->changed.notify_one();
    }
    clock->thread.join();
    delete clock;
    clock = nullptr;
  }
  return true;
}

static bool
puglPlatformTakeFrame(PuglView* const view, double& time, double& refreshRate)
{
  PuglWinFrameClock* const clock = view->impl->frameClock;
  if (!clock) {
    return false;
  }

  const HWND window = view->impl->hwnd;
  const HWND root = window ? GetAncestor(window, GA_ROOT) : NULL;
  const bool visible = root && IsWindowVisible(window) && !IsIconic(root);
  const HMONITOR monitor = visible ? MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST) : NULL;

  const std::lock_guard<std::mutex> lock(clock->mutex);
  const uint64_t revision = view->world->impl->displayRevision;
  if (clock->monitor != monitor || clock->displayRevision != revision) {
    puglWinSetFrameVisibility(clock, false);
    clock->monitor = monitor;
    clock->displayRevision = revision;
  }
  clock->window = window;
  puglWinSetFrameVisibility(clock, visible);
  if (!visible) {
    return false;
  }

  time = clock->time;
  refreshRate = clock->rate;
  clock->time = 0.0;
  // The worker takes a moment to notice a cloak, and has to go on to notice its end.
  return time != 0.0 && !puglWinIsCloaked(root);
}

static void
puglPlatformWait(const HANDLE wakeEvent, const double timeout)
{
  if (timeout == 0.0) {
    return;
  }

  const DWORD  startTime = GetTickCount();
  const double delayMs   = ceil(timeout * 1000.0);
  const DWORD  delay     = timeout < 0.0             ? INFINITE
                           : delayMs >= INFINITE - 1 ? INFINITE - 1
                                                     : (DWORD)delayMs;
  const DWORD wakeMask = QS_ALLINPUT | QS_ALLPOSTMESSAGE;
  const bool pending = HIWORD(GetQueueStatus(wakeMask)) != 0;
  if (pending) {
    // puglWin32DispatchThread takes whatever is there. Peeking can deliver sent messages,
    // which can change the next deadline or quit the loop.
    const uint64_t generation = puglWinDispatchGeneration;
    MSG            message;
    if (PeekMessageW(&message, NULL, 0, 0, PM_NOREMOVE) || puglWinDispatchGeneration != generation) {
      return;
    }
  }

  const DWORD elapsed = GetTickCount() - startTime;
  const DWORD remaining = delay == INFINITE ? INFINITE : elapsed < delay ? delay - elapsed : 0;
  MsgWaitForMultipleObjectsEx(
    wakeEvent ? 1 : 0, &wakeEvent, remaining, wakeMask, pending ? 0 : MWMO_INPUTAVAILABLE);
}

/* DGL: plug-ins make windows of their own for timers, menus and work that they
   post to themselves, and a thread timer has no window at all. Bounded like the
   passes above. A quit message ends nothing here, as when a view takes one. */
bool
puglWin32DispatchThread()
{
  const DWORD limit = GetTickCount();
  bool        any   = false;
  MSG         msg;
  while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
    any = true;
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
    if ((LONG)(msg.time - limit) > 0) {
      break;
    }
  }

  return any;
}
#endif

PuglStatus
puglUpdate(PuglWorld* world, double timeout)
{
  static const double minWaitSeconds = 0.002;

  const double         startTime  = puglGetTime(world);
  const PuglWorldState startState = world->state;
  PuglStatus           st         = PUGL_SUCCESS;

  if (startState == PUGL_WORLD_IDLE) {
    world->state = PUGL_WORLD_UPDATING;
  } else if (startState != PUGL_WORLD_RECURSING) {
    return PUGL_BAD_CALL;
  }

  if (timeout < 0.0) {
    WaitMessage();
    st = puglDispatchWinEvents(world);
  } else if (timeout < minWaitSeconds) {
    st = puglDispatchWinEvents(world);
  } else {
    const double endTime = startTime + timeout - minWaitSeconds;
    double       t       = startTime;
    while (!st && t < endTime) {
      const DWORD timeoutMs = (DWORD)((endTime - t) * 1e3);
      MsgWaitForMultipleObjects(0, NULL, FALSE, timeoutMs, QS_ALLEVENTS);
      st = puglDispatchWinEvents(world);
      t  = puglGetTime(world);
    }
  }

  for (size_t i = 0; i < world->numViews; ++i) {
    if (puglGetVisible(world->views[i])) {
      puglDispatchSimpleEvent(world->views[i], PUGL_UPDATE);
    }

    UpdateWindow(world->views[i]->impl->hwnd);
  }

  world->state = startState;
  return st;
}

LRESULT CALLBACK
wndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
  PuglView* view = (PuglView*)GetWindowLongPtr(hwnd, GWLP_USERDATA);

  switch (message) {
  case WM_CREATE:
    PostMessage(hwnd, WM_SHOWWINDOW, TRUE, 0);
    return 0;
  case WM_CLOSE:
    PostMessage(hwnd, PUGL_LOCAL_CLOSE_MSG, wParam, lParam);
    return 0;
  case WM_DESTROY:
    return 0;
  default:
    if (view && hwnd == view->impl->hwnd) {
#ifdef __cplusplus
      ++puglWinDispatchGeneration;
#endif
      return handleMessage(view, message, wParam, lParam);
    } else {
      return DefWindowProcW(hwnd, message, wParam, lParam);
    }
  }
}

double
puglGetTime(const PuglWorld* world)
{
  LARGE_INTEGER count;
  QueryPerformanceCounter(&count);
  return (((double)count.QuadPart / world->impl->timerFrequency) -
          world->startTime);
}

PuglStatus
puglObscureView(PuglView* view)
{
  return view->world->state == PUGL_WORLD_EXPOSING
           ? PUGL_BAD_CALL
           : puglWinStatus(InvalidateRect(view->impl->hwnd, NULL, false));
}

PuglStatus
puglObscureRegion(PuglView* const view,
                  const int       x,
                  const int       y,
                  const unsigned  width,
                  const unsigned  height)
{
  if (view->world->state == PUGL_WORLD_EXPOSING) {
    return PUGL_BAD_CALL;
  }

  if (!puglIsValidPosition(x, y) || !puglIsValidSize(width, height)) {
    return PUGL_BAD_PARAMETER;
  }

  const int      cx = MAX(0, x);
  const int      cy = MAX(0, y);
  const unsigned cw = MIN(view->lastConfigure.width, width);
  const unsigned ch = MIN(view->lastConfigure.height, height);

  const RECT r = {cx, cy, cx + (long)cw, cy + (long)ch};
  return puglWinStatus(InvalidateRect(view->impl->hwnd, &r, false));
}

PuglNativeView
puglGetNativeView(const PuglView* view)
{
  return (PuglNativeView)view->impl->hwnd;
}

PuglStatus
puglApplyViewString(PuglView* const      view,
                    const PuglStringHint key,
                    const char* const    value)
{
  PuglStatus st = PUGL_SUCCESS;
  if (!view->impl->hwnd) {
    return st;
  }

  if (key == PUGL_WINDOW_TITLE) {
    wchar_t* const titleArg = puglWinUtf8ToWide(value);
    st = puglWinStatus(titleArg && SetWindowTextW(view->impl->hwnd, titleArg));
    free(titleArg);
  }

  return st;
}

double
puglGetScaleFactor(const PuglView* const view)
{
  return view->impl->scaleFactor > 0.0 ? view->impl->scaleFactor
                                       : puglWinGetViewScaleFactor(view);
}

PuglStatus
puglSetWindowPosition(PuglView* const view, const int x, const int y)
{
  const RECT rect = adjustedWindowRect(
    view, x, y, view->lastConfigure.width, view->lastConfigure.height);

  const UINT flags =
    SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER | SWP_NOSIZE;

  return puglWinStatus(
    SetWindowPos(view->impl->hwnd, HWND_TOP, rect.left, rect.top, 0, 0, flags));
}

PuglStatus
puglSetWindowSize(PuglView* const view,
                  const unsigned  width,
                  const unsigned  height)
{
  if (view->impl->dragScaled) {
    view->impl->dragSize.width  = (PuglSpan)width;
    view->impl->dragSize.height = (PuglSpan)height;
  }

  const RECT rect = adjustedWindowRect(view,
                                       view->lastConfigure.x,
                                       view->lastConfigure.y,
                                       (long)width,
                                       (long)height);

  const UINT flags =
    SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER | SWP_NOMOVE;

  return puglWinStatus(SetWindowPos(view->impl->hwnd,
                                    HWND_TOP,
                                    0,
                                    0,
                                    rect.right - rect.left,
                                    rect.bottom - rect.top,
                                    flags));
}

PuglStatus
puglSetTransientParent(PuglView* view, PuglNativeView parent)
{
  if (view->parent) {
    return PUGL_FAILURE;
  }

  view->transientParent = parent;

  if (view->impl->hwnd) {
    SetWindowLongPtr(view->impl->hwnd, GWLP_HWNDPARENT, (LONG_PTR)parent);
    return GetLastError() == NO_ERROR ? PUGL_SUCCESS : PUGL_FAILURE;
  }

  return PUGL_SUCCESS;
}

uint32_t
puglGetNumClipboardTypes(const PuglView* const PUGL_UNUSED(view))
{
  return IsClipboardFormatAvailable(CF_UNICODETEXT) ? 1U : 0U;
}

const char*
puglGetClipboardType(const PuglView* const PUGL_UNUSED(view),
                     const uint32_t        typeIndex)
{
  return (typeIndex == 0 && IsClipboardFormatAvailable(CF_UNICODETEXT))
           ? "text/plain"
           : NULL;
}

PuglStatus
puglAcceptOffer(PuglView* const                 view,
                const PuglDataOfferEvent* const PUGL_UNUSED(offer),
                const uint32_t                  typeIndex)
{
  if (typeIndex != 0) {
    return PUGL_UNSUPPORTED;
  }

  const PuglDataEvent data = {
    PUGL_DATA,
    0U,
    GetMessageTime() / 1e3,
    0,
  };

  PuglEvent dataEvent;
  dataEvent.data = data;
  return puglDispatchEvent(view, &dataEvent);
}

const void*
puglGetClipboard(PuglView* const view,
                 const uint32_t  typeIndex,
                 size_t* const   len)
{
  PuglInternals* const impl = view->impl;

  if (typeIndex > 0U || !IsClipboardFormatAvailable(CF_UNICODETEXT)) {
    return NULL;
  }

  // Try to open the clipboard several times since others may have locked it
  BOOL                  opened    = FALSE;
  static const unsigned max_tries = 16U;
  for (unsigned i = 0U; !opened && i < max_tries; ++i) {
    opened = OpenClipboard(impl->hwnd);
    if (!opened) {
      Sleep(0);
    }
  }

  if (!opened) {
    return NULL;
  }

  HGLOBAL  mem  = GetClipboardData(CF_UNICODETEXT);
  wchar_t* wstr = mem ? (wchar_t*)GlobalLock(mem) : NULL;
  if (!wstr) {
    CloseClipboard();
    return NULL;
  }

  free(impl->clipboard.data);
  impl->clipboard.data = puglWideCharToUtf8(wstr, &impl->clipboard.len);

  GlobalUnlock(mem);
  CloseClipboard();

  *len = impl->clipboard.len;
  return impl->clipboard.data;
}

PuglStatus
puglSetClipboard(PuglView* const   view,
                 const char* const type,
                 const void* const data,
                 const size_t      len)
{
  PuglInternals* const impl = view->impl;

  PuglStatus st = puglSetBlob(&impl->clipboard, data, len);
  if (st) {
    return st;
  }

  if (!!strcmp(type, "text/plain")) {
    return PUGL_UNSUPPORTED;
  }

  if (!OpenClipboard(impl->hwnd)) {
    return PUGL_UNKNOWN_ERROR;
  }

  // Measure string and allocate global memory for clipboard
  const char* str  = (const char*)data;
  const int   wlen = MultiByteToWideChar(CP_UTF8, 0, str, -1, NULL, 0);
  HGLOBAL     mem =
    GlobalAlloc(GMEM_MOVEABLE, (size_t)(wlen + 1) * sizeof(wchar_t));
  if (!mem) {
    CloseClipboard();
    return PUGL_UNKNOWN_ERROR;
  }

  // Lock global memory
  wchar_t* wstr = (wchar_t*)GlobalLock(mem);
  if (!wstr) {
    GlobalFree(mem);
    CloseClipboard();
    return PUGL_UNKNOWN_ERROR;
  }

  // Convert string into global memory and set it as clipboard data
  MultiByteToWideChar(CP_UTF8, 0, str, (int)len, wstr, wlen);
  wstr[wlen] = 0;
  GlobalUnlock(mem);
  SetClipboardData(CF_UNICODETEXT, mem);
  CloseClipboard();
  return PUGL_SUCCESS;
}

PuglStatus
puglPaste(PuglView* const view)
{
  const PuglDataOfferEvent offer = {
    PUGL_DATA_OFFER,
    0U,
    GetMessageTime() / 1e3,
  };

  PuglEvent offerEvent;
  offerEvent.offer = offer;
  return puglDispatchEvent(view, &offerEvent);
}

static HCURSOR
puglWinCreateHandCursor(const unsigned hand)
{
  // Windows uses MSB-first 32x32 monochrome cursor masks.
  enum { size = PUGL_HAND_CURSOR_SIZE * 2, stride = size / 8 };
  BYTE andMask[size * stride];
  BYTE xorMask[size * stride];
  memset(andMask, 0xFF, sizeof(andMask));
  memset(xorMask, 0, sizeof(xorMask));

  for (unsigned y = 0; y < size; ++y) {
    for (unsigned x = 0; x < size; ++x) {
      const char pixel = puglHandCursorPixels[hand][y / 2][x / 2];
      const unsigned index = y * stride + x / 8;
      const BYTE bit = (BYTE)(0x80U >> (x % 8));
      if (pixel == 'X' || pixel == '.') {
        andMask[index] &= (BYTE)~bit;
      }
      if (pixel == '.') {
        xorMask[index] |= bit;
      }
    }
  }

  return CreateCursor(puglWinModuleHandle(),
                      PUGL_HAND_CURSOR_HOTSPOT * 2,
                      PUGL_HAND_CURSOR_HOTSPOT * 2,
                      size,
                      size,
                      andMask,
                      xorMask);
}

static const TCHAR* const cursor_ids[] = {
  IDC_ARROW,    // ARROW
  IDC_IBEAM,    // CARET
  IDC_CROSS,    // CROSSHAIR
  IDC_HAND,     // HAND
  IDC_NO,       // NO
  IDC_SIZEWE,   // LEFT_RIGHT
  IDC_SIZENS,   // UP_DOWN
  IDC_SIZENWSE, // UP_LEFT_DOWN_RIGHT
  IDC_SIZENESW, // UP_RIGHT_DOWN_LEFT
  IDC_SIZEALL,  // ALL_SCROLL
  NULL,         // NONE, a null cursor is how Windows hides the pointer
};

PuglStatus
puglSetCursor(PuglView* view, PuglCursor cursor)
{
  PuglInternals* const impl  = view->impl;
  const unsigned       index = (unsigned)cursor;

  if (index >= PUGL_NUM_CURSORS) {
    return PUGL_BAD_PARAMETER;
  }

  HCURSOR cur = NULL;
  if (cursor == PUGL_CURSOR_GRAB || cursor == PUGL_CURSOR_GRABBING) {
    const unsigned hand = cursor == PUGL_CURSOR_GRABBING;
    HCURSOR* const cached = &view->world->impl->handCursors[hand];
    if (!*cached) {
      *cached = puglWinCreateHandCursor(hand);
    }
    cur = *cached;
  } else if (cursor != PUGL_CURSOR_NONE) {
    cur = LoadCursor(NULL, cursor_ids[index]);
  }
  if (!cur && cursor != PUGL_CURSOR_NONE) {
    return PUGL_FAILURE;
  }

  impl->cursor = cur;
  if (impl->mouseTracked) {
    SetCursor(cur);
  }

  return PUGL_SUCCESS;
}

// Semi-public platform API used by backends

PuglWinPFD
puglWinGetPixelFormatDescriptor(const PuglHints hints)
{
  const int rgbBits = (hints[PUGL_RED_BITS] +   //
                       hints[PUGL_GREEN_BITS] + //
                       hints[PUGL_BLUE_BITS]);

  const DWORD dwFlags = hints[PUGL_DOUBLE_BUFFER] ? PFD_DOUBLEBUFFER : 0U;

  PuglWinPFD pfd;
  ZeroMemory(&pfd, sizeof(pfd));
  pfd.nSize        = sizeof(pfd);
  pfd.nVersion     = 1;
  pfd.dwFlags      = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | dwFlags;
  pfd.iPixelType   = PFD_TYPE_RGBA;
  pfd.cColorBits   = (BYTE)rgbBits;
  pfd.cRedBits     = (BYTE)hints[PUGL_RED_BITS];
  pfd.cGreenBits   = (BYTE)hints[PUGL_GREEN_BITS];
  pfd.cBlueBits    = (BYTE)hints[PUGL_BLUE_BITS];
  pfd.cAlphaBits   = (BYTE)hints[PUGL_ALPHA_BITS];
  pfd.cDepthBits   = (BYTE)hints[PUGL_DEPTH_BITS];
  pfd.cStencilBits = (BYTE)hints[PUGL_STENCIL_BITS];
  pfd.iLayerType   = PFD_MAIN_PLANE;
  return pfd;
}

PuglPoint
puglGetAncestorCenter(const PuglView* const view)
{
  RECT rect = {0, 0, 0, 0};
  GetWindowRect(view->transientParent ? (HWND)view->transientParent
                                      : GetDesktopWindow(),
                &rect);

  const PuglPoint center = {
    (PuglCoord)(rect.left + ((rect.right - rect.left) / 2)),
    (PuglCoord)(rect.top + ((rect.bottom - rect.top) / 2))};
  return center;
}

PuglStatus
puglWinCreateWindow(PuglView* const   view,
                    const char* const title,
                    HWND* const       hwnd,
                    HDC* const        hdc)
{
  const char* className = (const char*)view->world->strings[PUGL_CLASS_NAME];

  // The meaning of "parent" depends on the window type (WS_CHILD)
  PuglNativeView parent = view->parent ? view->parent : view->transientParent;

  // Calculate initial window rectangle
  const unsigned  winFlags   = puglWinGetWindowFlags(view);
  const unsigned  winExFlags = puglWinGetWindowExFlags(view);
  const PuglArea  size       = puglGetInitialSize(view);
  const PuglPoint pos        = puglGetInitialPosition(view, size);
  const RECT      client     = {(long)pos.x,
                                (long)pos.y,
                                (long)pos.x + size.width,
                                (long)pos.y + size.height};
  RECT            wr         = client;
  AdjustWindowRectEx(&wr, winFlags, FALSE, winExFlags);

  wchar_t* const classNameArg = puglWinUtf8ToWide(className);
  wchar_t* const titleArg     = puglWinUtf8ToWide(title);

  // Create window and get drawing context
  *hwnd = classNameArg && titleArg
            ? CreateWindowExW(winExFlags,
                              classNameArg,
                              titleArg,
                              winFlags,
                              wr.left,
                              wr.top,
                              wr.right - wr.left,
                              wr.bottom - wr.top,
                              (HWND)parent,
                              NULL,
                              puglWinModuleHandle(),
                              NULL)
            : NULL;
  free(titleArg);
  free(classNameArg);
  if (!*hwnd) {
    return PUGL_REALIZE_FAILED;
  }

  // The newly created frame now reflects the selected monitor's DPI.
  RECT adjusted = client;
  if (puglWinAdjustForFrame(*hwnd, &adjusted)) {
    wr = adjusted;
  }
  SetWindowPos(*hwnd,
               HWND_TOP,
               wr.left,
               wr.top,
               wr.right - wr.left,
               wr.bottom - wr.top,
               SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER);

  if (!(*hdc = GetDC(*hwnd))) {
    DestroyWindow(*hwnd);
    *hwnd = NULL;
    return PUGL_REALIZE_FAILED;
  }

  return PUGL_SUCCESS;
}

PuglStatus
puglWinConfigure(PuglView* view)
{
  PuglInternals* const impl = view->impl;
  PuglStatus           st   = PUGL_SUCCESS;
  if ((st = puglWinCreateWindow(view, "Pugl", &impl->hwnd, &impl->hdc))) {
    return st;
  }

  impl->pfd  = puglWinGetPixelFormatDescriptor(view->hints);
  impl->pfId = ChoosePixelFormat(impl->hdc, &impl->pfd);

  if (!SetPixelFormat(impl->hdc, impl->pfId, &impl->pfd)) {
    ReleaseDC(impl->hwnd, impl->hdc);
    DestroyWindow(impl->hwnd);
    impl->hwnd = NULL;
    impl->hdc  = NULL;
    st         = PUGL_SET_FORMAT_FAILED;
  }

  return st;
}

PuglStatus
puglWinEnter(PuglView* view, const PuglExposeEvent* expose)
{
  if (expose) {
    return puglWinStatus(!!BeginPaint(view->impl->hwnd, &view->impl->paint));
  }

  return PUGL_SUCCESS;
}

PuglStatus
puglWinLeave(PuglView* view, const PuglExposeEvent* expose)
{
  if (expose) {
    EndPaint(view->impl->hwnd, &view->impl->paint);
  }

  return PUGL_SUCCESS;
}
