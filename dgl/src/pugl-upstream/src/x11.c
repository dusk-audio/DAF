// Copyright 2012-2023 David Robillard <d@drobilla.net>
// Copyright 2013 Robin Gareus <robin@gareus.org>
// Copyright 2011-2012 Ben Loftis, Harrison Consoles
// SPDX-License-Identifier: ISC

#include "x11.h"

#include "attributes.h"
#include "internal.h"
#include "macros.h"
#include "platform.h"
#include "types.h"
#include "../../pugl-extra/HandCursors.h"

#include <pugl/pugl.h>

#include <X11/X.h>
#include <X11/XKBlib.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xresource.h>
#include <X11/Xutil.h>
#include <X11/cursorfont.h>
#include <X11/keysym.h>
#include <locale.h>
#include <sys/time.h>

#ifdef DGL_OPENGL
#  include <GL/glx.h>
#endif

#ifndef USE_XRANDR
#  if __has_include(<X11/extensions/Xrandr.h>)
#    define USE_XRANDR 1
#  else
#    define USE_XRANDR 0
#  endif
#endif

#ifndef USE_XSYNC
#  if __has_include(<X11/extensions/sync.h>)
#    define USE_XSYNC 1
#  else
#    define USE_XSYNC 0
#  endif
#endif

#ifndef USE_XCURSOR
#  if __has_include(<X11/Xcursor/Xcursor.h>)
#    define USE_XCURSOR 1
#  else
#    define USE_XCURSOR 0
#  endif
#endif

#if USE_XRANDR || defined(HAVE_XRANDR)
#  include <X11/extensions/Xrandr.h>
#endif

#if USE_XSYNC
#  include <X11/extensions/sync.h>
#  include <X11/extensions/syncconst.h>
#endif

#if USE_XCURSOR
#  include <X11/Xcursor/Xcursor.h>
#endif

#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../../pugl-extra/UnixWake.hpp"

#ifdef __cplusplus
#  define PUGL_INIT_STRUCT \
    {                      \
    }
#else
#  define PUGL_INIT_STRUCT {0}
#endif

enum WmClientStateMessageAction {
  WM_STATE_REMOVE,
  WM_STATE_ADD,
  WM_STATE_TOGGLE
};

#if USE_XCURSOR
static const char* const cursorNames[PUGL_NUM_CURSORS] = {
  "default",           // ARROW
  "text",              // CARET
  "crosshair",         // CROSSHAIR
  "pointer",           // HAND
  "not-allowed",       // NO
  "sb_h_double_arrow", // LEFT_RIGHT
  "sb_v_double_arrow", // UP_DOWN
  "size_fdiag",        // UP_LEFT_DOWN_RIGHT
  "size_bdiag",        // UP_RIGHT_DOWN_LEFT
  "all-scroll",        // ALL_SCROLL
  NULL,                // NONE, drawn from an empty pixmap instead of a theme
  "grab",              // GRAB
  "grabbing",          // GRABBING
};
#endif

/**
   Convert a return code from an Xlib function to a PuglStatus.

   Careful, Xlib returns are wildly inconsistent, often undocumented, and
   sometimes even use misleading types (for example, a Status that is actually
   used as a boolean).  The only way to know for a given function is to read
   the source.  For the most part, though, being a remote display protocol,
   errors are handled asynchronously and return values mean nothing.
*/
static PuglStatus
puglX11Status(const int returnCode)
{
  return returnCode ? PUGL_SUCCESS : PUGL_UNKNOWN_ERROR;
}

/*
  Xlib reports errors through one handler for the whole process, and in a
  plugin that handler is the host's: GDK's exits the host, as does Xlib's
  default. The host works on our windows from its own connection (it hides,
  reparents and destroys them), so a request of ours can fail through no fault
  of ours, XSetInputFocus with BadMatch when the host has just unmapped the
  window for one. A trap catches the errors raised on our display while pugl
  works on it, and hands those of any other connection to whoever was installed
  before. Traps nest, including across plugins each carrying a copy of this.
*/
typedef struct PuglX11ErrorTrapImpl {
  Display*                     display;
  XErrorHandler                previous;
  struct PuglX11ErrorTrapImpl* outer;
  unsigned char                errorCode;
  unsigned char                requestCode;
} PuglX11ErrorTrap;

static PuglX11ErrorTrap* puglX11ActiveErrorTrap = NULL;

static int
puglX11TrapError(Display* const display, XErrorEvent* const event)
{
  PuglX11ErrorTrap* outermost = NULL;
  for (PuglX11ErrorTrap* trap = puglX11ActiveErrorTrap; trap; trap = trap->outer) {
    if (trap->display == display) {
      if (!trap->errorCode) {
        trap->errorCode   = event->error_code;
        trap->requestCode = event->request_code;
      }
      return 0;
    }
    outermost = trap;
  }

  return (outermost && outermost->previous) ? outermost->previous(display, event)
                                            : 0;
}

static void
puglX11BeginErrorTrap(PuglX11ErrorTrap* const trap, Display* const display)
{
  trap->display          = display;
  trap->outer            = puglX11ActiveErrorTrap;
  trap->errorCode        = 0U;
  trap->requestCode      = 0U;
  trap->previous         = XSetErrorHandler(puglX11TrapError);
  puglX11ActiveErrorTrap = trap;
}

/// Return the first trapped error code, optionally waiting for outstanding requests.
static unsigned char
puglX11EndErrorTrap(PuglX11ErrorTrap* const trap, const bool sync = true)
{
  // Wait for the server to answer every request made inside the trap, and so
  // to report its errors while the trap still catches them. With no request
  // outstanding, every error has already been read, and syncing would only
  // cost each idle update a round trip.
  if (sync && trap->display && LastKnownRequestProcessed(trap->display) + 1U !=
                                 NextRequest(trap->display)) {
    XSync(trap->display, False);
  }
  puglX11ActiveErrorTrap = trap->outer;
  XSetErrorHandler(trap->previous);
  return trap->errorCode;
}

static bool
initXSync(PuglWorldInternals* const impl)
{
#if USE_XSYNC
  int                 syncMajor   = 0;
  int                 syncMinor   = 0;
  int                 errorBase   = 0;
  XSyncSystemCounter* counters    = NULL;
  int                 numCounters = 0;

  if (XSyncQueryExtension(impl->display, &impl->syncEventBase, &errorBase) &&
      XSyncInitialize(impl->display, &syncMajor, &syncMinor) &&
      (counters = XSyncListSystemCounters(impl->display, &numCounters))) {
    for (int n = 0; n < numCounters; ++n) {
      if (!strcmp(counters[n].name, "SERVERTIME")) {
        impl->serverTimeCounter = counters[n].counter;
        impl->syncSupported     = true;
        break;
      }
    }

    XSyncFreeSystemCounterList(counters);
  }
#else
  (void)impl;
#endif

  return false;
}

static double
puglX11ScaleFromResources(const char* const resources)
{
  double dpi = 96.0;
  if (resources) {
    XrmDatabase db = XrmGetStringDatabase(resources);
    if (db) {
      XrmValue value = {0U, NULL};
      char*    type  = NULL;
      if (XrmGetResource(db, "Xft.dpi", "Xft.Dpi", &type, &value)) {
        if (!type || !strcmp(type, "String")) {
          char*        end    = NULL;
          const double xftDpi = strtod(value.addr, &end);
          if (xftDpi > 0.0 && xftDpi < HUGE_VAL) {
            dpi = xftDpi;
          }
        }
      }

      XrmDestroyDatabase(db);
    }
  }

  return dpi / 96.0;
}

#ifdef HAVE_XRANDR
static bool
puglX11HasRandRVersion(const PuglWorldInternals* const impl, const int minor)
{
  return impl->randrMajor > 1 || (impl->randrMajor == 1 && impl->randrMinor >= minor);
}
#endif

static void
puglX11WatchDisplays(PuglWorldInternals* const impl)
{
  Display* const display      = impl->display;
  const Window   root         = DefaultRootWindow(display);
  const Window   settingsRoot = RootWindow(display, 0);

  XSelectInput(display, root, StructureNotifyMask | PropertyChangeMask);
  if (settingsRoot != root) {
    XSelectInput(display, settingsRoot, PropertyChangeMask);
  }

#ifdef HAVE_XRANDR
  int errorBase = 0;
  if (!XRRQueryExtension(display, &impl->randrEventBase, &errorBase) ||
      !XRRQueryVersion(display, &impl->randrMajor, &impl->randrMinor)) {
    impl->randrEventBase = -1;
    return;
  }

  int mask = RRScreenChangeNotifyMask;
  if (puglX11HasRandRVersion(impl, 2)) {
    mask |= RRCrtcChangeNotifyMask | RROutputChangeNotifyMask;
  }
  XRRSelectInput(display, root, mask);
#endif
}

PuglWorldInternals*
puglInitWorldInternals(const PuglWorldType type, const PuglWorldFlags flags)
{
  if (type == PUGL_PROGRAM && (flags & PUGL_WORLD_THREADS)) {
    XInitThreads();
  }

  Display* display = XOpenDisplay(NULL);
  if (!display) {
    return NULL;
  }

  PuglWorldInternals* impl =
    (PuglWorldInternals*)calloc(1, sizeof(PuglWorldInternals));

  if (!impl || !puglCreateWakePipe(impl->wakeFds)) {
    free(impl);
    XCloseDisplay(display);
    return NULL;
  }

  impl->display          = display;
  impl->detectableRepeat = XkbSetDetectableAutoRepeat(display, True, NULL);
  impl->scaleFactor      = puglX11ScaleFromResources(XResourceManagerString(display));

  // Intern the various atoms we'll need

  impl->atoms.CLIPBOARD         = XInternAtom(display, "CLIPBOARD", 0);
  impl->atoms.UTF8_STRING       = XInternAtom(display, "UTF8_STRING", 0);
  impl->atoms.WM_CLIENT_MACHINE = XInternAtom(display, "WM_CLIENT_MACHINE", 0);
  impl->atoms.WM_PROTOCOLS      = XInternAtom(display, "WM_PROTOCOLS", 0);
  impl->atoms.WM_DELETE_WINDOW  = XInternAtom(display, "WM_DELETE_WINDOW", 0);
  impl->atoms.WM_STATE          = XInternAtom(display, "WM_STATE", 0);
  impl->atoms.PUGL_CLIENT_MSG   = XInternAtom(display, "_PUGL_CLIENT_MSG", 0);
  impl->atoms.NET_ACTIVE_WINDOW = XInternAtom(display, "_NET_ACTIVE_WINDOW", 0);
  impl->atoms.NET_CLOSE_WINDOW  = XInternAtom(display, "_NET_CLOSE_WINDOW", 0);
  impl->atoms.NET_CURRENT_DESKTOP = XInternAtom(display, "_NET_CURRENT_DESKTOP", 0);
  impl->atoms.NET_FRAME_EXTENTS = XInternAtom(display, "_NET_FRAME_EXTENTS", 0);
  impl->atoms.NET_WORKAREA      = XInternAtom(display, "_NET_WORKAREA", 0);
  impl->atoms.NET_WM_NAME       = XInternAtom(display, "_NET_WM_NAME", 0);
  impl->atoms.NET_WM_PID        = XInternAtom(display, "_NET_WM_PID", 0);
  impl->atoms.NET_WM_PING       = XInternAtom(display, "_NET_WM_PING", 0);
  impl->atoms.NET_WM_STATE      = XInternAtom(display, "_NET_WM_STATE", 0);

  impl->atoms.NET_WM_STATE_ABOVE =
    XInternAtom(display, "_NET_WM_STATE_ABOVE", 0);
  impl->atoms.NET_WM_STATE_BELOW =
    XInternAtom(display, "_NET_WM_STATE_BELOW", 0);
  impl->atoms.NET_WM_STATE_DEMANDS_ATTENTION =
    XInternAtom(display, "_NET_WM_STATE_DEMANDS_ATTENTION", 0);
  impl->atoms.NET_WM_STATE_FULLSCREEN =
    XInternAtom(display, "_NET_WM_STATE_FULLSCREEN", 0);
  impl->atoms.NET_WM_STATE_HIDDEN =
    XInternAtom(display, "_NET_WM_STATE_HIDDEN", 0);
  impl->atoms.NET_WM_STATE_MAXIMIZED_HORZ =
    XInternAtom(display, "_NET_WM_STATE_MAXIMIZED_HORZ", 0);
  impl->atoms.NET_WM_STATE_MAXIMIZED_VERT =
    XInternAtom(display, "_NET_WM_STATE_MAXIMIZED_VERT", 0);
  impl->atoms.NET_WM_STATE_MODAL =
    XInternAtom(display, "_NET_WM_STATE_MODAL", 0);
  impl->atoms.NET_WM_WINDOW_TYPE =
    XInternAtom(display, "_NET_WM_WINDOW_TYPE", 0);
  impl->atoms.NET_WM_WINDOW_TYPE_DIALOG =
    XInternAtom(display, "_NET_WM_WINDOW_TYPE_DIALOG", 0);
  impl->atoms.NET_WM_WINDOW_TYPE_NORMAL =
    XInternAtom(display, "_NET_WM_WINDOW_TYPE_NORMAL", 0);
  impl->atoms.NET_WM_WINDOW_TYPE_UTILITY =
    XInternAtom(display, "_NET_WM_WINDOW_TYPE_UTILITY", 0);

  impl->atoms.TARGETS       = XInternAtom(display, "TARGETS", 0);
  impl->atoms.text_uri_list = XInternAtom(display, "text/uri-list", 0);

  // Open input method
  // Xlib uses the process LC_CTYPE for XIM conversion. Standalone callers
  // normally start in the C locale, while a plugin must keep its host's locale.
  const char* const locale = setlocale(LC_CTYPE, NULL);
  if (type == PUGL_PROGRAM && locale && !strcmp(locale, "C")) {
    setlocale(LC_CTYPE, "");
  }
  XSetLocaleModifiers("");
  if (!(impl->xim = XOpenIM(display, NULL, NULL, NULL))) {
    XSetLocaleModifiers("@im=");
    impl->xim = XOpenIM(display, NULL, NULL, NULL);
  }

  XrmInitialize();
  initXSync(impl);
  puglX11WatchDisplays(impl);
  XFlush(display);

  return impl;
}

void*
puglGetNativeWorld(PuglWorld* const world)
{
  return world->impl->display;
}

PuglInternals*
puglInitViewInternals(PuglWorld* const world)
{
  PuglInternals* impl = (PuglInternals*)calloc(1, sizeof(PuglInternals));

  impl->clipboard.selection = world->impl->atoms.CLIPBOARD;
  impl->clipboard.property  = XA_PRIMARY;

  return impl;
}

static Atom
styleFlagToAtom(PuglWorld* const world, const PuglViewStyleFlag flag)
{
  const PuglX11Atoms* const atoms = &world->impl->atoms;

  switch (flag) {
  case PUGL_VIEW_STYLE_MODAL:
    return atoms->NET_WM_STATE_MODAL;
  case PUGL_VIEW_STYLE_TALL:
    return atoms->NET_WM_STATE_MAXIMIZED_VERT;
  case PUGL_VIEW_STYLE_WIDE:
    return atoms->NET_WM_STATE_MAXIMIZED_HORZ;
  case PUGL_VIEW_STYLE_HIDDEN:
    return atoms->NET_WM_STATE_HIDDEN;
  case PUGL_VIEW_STYLE_FULLSCREEN:
    return atoms->NET_WM_STATE_FULLSCREEN;
  case PUGL_VIEW_STYLE_ABOVE:
    return atoms->NET_WM_STATE_ABOVE;
  case PUGL_VIEW_STYLE_BELOW:
    return atoms->NET_WM_STATE_BELOW;
  case PUGL_VIEW_STYLE_DEMANDING:
    return atoms->NET_WM_STATE_DEMANDS_ATTENTION;
  case PUGL_VIEW_STYLE_RESIZING:
  case PUGL_VIEW_STYLE_MAPPED:
    break;
  }

  return 0;
}

static Atom
viewTypeToAtom(PuglWorld* const world, const PuglViewType type)
{
  const PuglX11Atoms* const atoms = &world->impl->atoms;

  switch (type) {
  case PUGL_VIEW_TYPE_NORMAL:
    return atoms->NET_WM_WINDOW_TYPE_NORMAL;
  case PUGL_VIEW_TYPE_UTILITY:
    return atoms->NET_WM_WINDOW_TYPE_UTILITY;
  case PUGL_VIEW_TYPE_DIALOG:
    return atoms->NET_WM_WINDOW_TYPE_DIALOG;
  }

  return 0;
}

PuglStatus
puglX11RequestViewStyle(PuglView* const view,
                        const PuglViewStyleFlags flags,
                        const PuglViewStyleFlags requested)
{
  PuglWorld* const          world    = view->world;
  PuglInternals* const      impl     = view->impl;
  Display* const            display  = view->world->impl->display;
  const PuglX11Atoms* const atoms    = &view->world->impl->atoms;
  const PuglViewStyleFlags  oldFlags = puglGetViewStyle(view);

  for (uint32_t mask = 1U; mask <= PUGL_MAX_VIEW_STYLE_FLAG; mask <<= 1U) {
    const Atom stateAtom = styleFlagToAtom(world, (PuglViewStyleFlag)mask);
    const bool newValue  = flags & mask;
    if (!stateAtom || !(requested & mask)) {
      continue;
    }

    if (stateAtom == atoms->NET_WM_STATE_HIDDEN && newValue) {
      if (!XIconifyWindow(display, impl->win, impl->screen)) {
        return PUGL_UNKNOWN_ERROR;
      }
      // XIconifyWindow can intern WM_CHANGE_STATE before it queues the ClientMessage.
      impl->iconifySerial = NextRequest(display) - 1U;
      impl->restoreSerial = 0U;
      continue;
    }

    XEvent event         = {ClientMessage};
    event.xclient.window = impl->win;
    event.xclient.format = 32;
    event.xclient.data.l[2] = 0;
    event.xclient.data.l[3] = 0;
    event.xclient.data.l[4] = 0;

    if (stateAtom == atoms->NET_WM_STATE_HIDDEN) {
      const unsigned long serial = NextRequest(display);
      XMapWindow(display, impl->win);
      if (!(oldFlags & PUGL_VIEW_STYLE_HIDDEN) && !impl->iconifySerial) {
        continue;
      }

      // The first map is a no-op if the WM hasn't processed our iconify yet.
      // Keep any confirmation of an earlier restore eligible on a repeated request.
      if (!impl->restoreSerial) {
        impl->restoreSerial = serial;
      }

      // A compositing WM can keep an iconified window mapped, so also request activation.
      event.xclient.message_type = atoms->NET_ACTIVE_WINDOW;
      event.xclient.data.l[0]    = 1; // Source is an application
      event.xclient.data.l[1]    = CurrentTime;
    } else {
      event.xclient.message_type = atoms->NET_WM_STATE;
      event.xclient.data.l[0]    = newValue ? WM_STATE_ADD : WM_STATE_REMOVE;
      event.xclient.data.l[1]    = (long)stateAtom;
      event.xclient.data.l[3]    = 1;
    }

    if (!XSendEvent(display,
                    RootWindow(display, impl->screen),
                    False,
                    SubstructureNotifyMask | SubstructureRedirectMask,
                    &event)) {
      return PUGL_UNKNOWN_ERROR;
    }
  }

  return PUGL_SUCCESS;
}

PuglStatus
puglSetViewStyle(PuglView* const view, const PuglViewStyleFlags flags)
{
  return puglX11RequestViewStyle(view, flags, puglGetViewStyle(view) ^ flags);
}

static PuglStatus
pollX11Socket(PuglWorld* const world,
              const double timeout,
              bool* const woken = NULL)
{
  if (woken) {
    *woken = puglDrainWakePipe(world->impl->wakeFds[0]);
    if (*woken) {
      return PUGL_SUCCESS;
    }
  }
  if (XPending(world->impl->display) > 0) {
    return PUGL_SUCCESS;
  }

  struct pollfd fds[] = {{ConnectionNumber(world->impl->display), POLLIN, 0},
                         {world->impl->wakeFds[0], POLLIN, 0}};
  const int ret = poll(fds, woken ? 2U : 1U, puglPollTimeoutMs(timeout));
  if (woken && ret > 0 && (fds[1].revents & POLLIN)) {
    *woken = puglDrainWakePipe(fds[1].fd);
  }

  return ret < 0 ? PUGL_UNKNOWN_ERROR : PUGL_SUCCESS;
}

static bool
puglPlatformWake(const PuglWorld* const world) noexcept
{
  return puglSignalWakePipe(world->impl->wakeFds[1]);
}

static bool
puglX11FrameVisible(const PuglInternals* const impl)
{
  return impl->frameRequested && impl->win && impl->mapped && !impl->iconified &&
         !impl->frameObscured;
}

// Paces callbacks when the server does not report the display's refresh rate
#define PUGL_X11_DEFAULT_FRAME_RATE 60.0

static double
puglX11RefreshRate(const PuglWorldInternals* impl, Window window, const XWindowAttributes& attrs);

#if defined(DGL_OPENGL) && defined(GLX_OML_sync_control) && defined(GLX_SGI_video_sync)
static GLXContext puglX11GlContext(const PuglView* view);
#endif

static PuglX11FrameClock
puglX11ChooseFrameClock(const PuglView* const view)
{
#if defined(DGL_OPENGL) && defined(GLX_OML_sync_control) && defined(GLX_SGI_video_sync)
  const char* const extensions = puglX11GlContext(view)
    ? glXQueryExtensionsString(view->world->impl->display, view->impl->screen) : NULL;
  if (extensions && strstr(extensions, "GLX_OML_sync_control")) {
    return PUGL_X11_FRAME_SYNC_CONTROL;
  }
  if (extensions && strstr(extensions, "GLX_SGI_video_sync")) {
    return PUGL_X11_FRAME_VIDEO_SYNC;
  }
#else
  (void)view;
#endif
  return PUGL_X11_FRAME_TIMER;
}

static bool
puglPlatformSetFrameCallback(PuglView* const view, const bool enabled)
{
  PuglInternals* const impl = view->impl;
  if (impl->frameRequested == enabled) {
    return true;
  }

  if (enabled) {
    impl->frameClock = puglX11ChooseFrameClock(view);
  }
  impl->frameRequested = enabled;
  impl->frameViewable = false;
  impl->frameSequenceKnown = false;
  impl->frameFailures = 0U;
  impl->frameProbeTime = 0.0;
  impl->frameDisplayProbeTime = 0.0;
  impl->frameRate = 0.0;
  return true;
}

/// Look up what the callbacks depend on that can change without an event for the view
static void
puglX11ProbeFrameDisplay(PuglView* const view, const double now)
{
  PuglInternals* const impl    = view->impl;
  Display* const       display = view->world->impl->display;
  XWindowAttributes    attrs   = PUGL_INIT_STRUCT;

  PuglX11ErrorTrap trap;
  puglX11BeginErrorTrap(&trap, display);
  // An embedded view stays mapped while its host hides or iconifies the window around it.
  impl->frameViewable = XGetWindowAttributes(display, impl->win, &attrs) &&
                        attrs.map_state == IsViewable;
  impl->frameRate = impl->frameViewable
                      ? puglX11RefreshRate(view->world->impl, impl->win, attrs) : 0.0;
  puglX11EndErrorTrap(&trap);

  impl->frameDisplayProbeTime = now + (impl->frameViewable ? 1.0 : 0.25);
}

#if defined(DGL_OPENGL) && defined(GLX_OML_sync_control) && defined(GLX_SGI_video_sync)
/// Read the display's frame counter through the view's context, which need not be current
static bool
puglX11ReadFrameCounter(PuglView* const view, int64_t& counter)
{
  static const auto getSyncValues =
    (PFNGLXGETSYNCVALUESOMLPROC)glXGetProcAddress((const GLubyte*)"glXGetSyncValuesOML");
  static const auto getMscRate =
    (PFNGLXGETMSCRATEOMLPROC)glXGetProcAddress((const GLubyte*)"glXGetMscRateOML");
  static const auto getVideoSync =
    (PFNGLXGETVIDEOSYNCSGIPROC)glXGetProcAddress((const GLubyte*)"glXGetVideoSyncSGI");

  PuglInternals* const impl    = view->impl;
  Display* const       display = view->world->impl->display;
  const GLXContext     context = puglX11GlContext(view);
  if (!context) {
    return false;
  }

  const GLXContext previousContext = glXGetCurrentContext();
  Display* const previousDisplay = glXGetCurrentDisplay();
  const GLXDrawable previousDraw = glXGetCurrentDrawable();
  const GLXDrawable previousRead = glXGetCurrentReadDrawable();
  const bool switchContext = previousContext != context || previousDisplay != display ||
                             previousDraw != impl->win || previousRead != impl->win;

  PuglX11ErrorTrap trap;
  puglX11BeginErrorTrap(&trap, display);
  const bool bound = !switchContext || glXMakeContextCurrent(display, impl->win, impl->win, context);
  bool sampled = false;
  if (bound && impl->frameClock == PUGL_X11_FRAME_SYNC_CONTROL) {
    int64_t ust = 0, msc = 0, sbc = 0;
    sampled = getSyncValues && getSyncValues(display, impl->win, &ust, &msc, &sbc);
    counter = msc;

    // Drivers answer for the screen's first display, so RandR's rate for the view's own is better.
    int32_t numerator = 0, denominator = 0;
    if (sampled && impl->frameRate <= 0.0 && getMscRate &&
        getMscRate(display, impl->win, &numerator, &denominator) && numerator > 0 && denominator > 0) {
      impl->frameRate = (double)numerator / denominator;
    }
  } else if (bound) {
    unsigned count = 0U;
    sampled = getVideoSync && getVideoSync(&count) == 0;
    counter = count;
  }
  const bool restored = !switchContext || !bound ||
    (previousContext ? glXMakeContextCurrent(previousDisplay, previousDraw, previousRead, previousContext)
                     : glXMakeContextCurrent(display, None, None, NULL));
  return !puglX11EndErrorTrap(&trap, false) && sampled && restored;
}

static bool
puglX11TakeCounterFrame(PuglView* const view, const double now, double& time)
{
  // A driver that fails this often in a row has no counter to follow after all.
  static const unsigned maxFailures = 4U;

  PuglInternals* const impl = view->impl;
  int64_t counter = 0;
  if (!puglX11ReadFrameCounter(view, counter)) {
    impl->frameSequenceKnown = false;
    impl->frameProbeTime = now + 0.25;
    if (++impl->frameFailures >= maxFailures) {
      impl->frameClock = PUGL_X11_FRAME_TIMER;
    }
    return false;
  }

  // Waiting for the counter would block native event dispatch. Probe at most twice per refresh and
  // signal only a real advance. An unknown rate still never creates timer-only ticks here.
  const bool ready = impl->frameSequenceKnown && counter > impl->frameSequence;
  impl->frameFailures = 0U;
  impl->frameSequence = counter;
  impl->frameSequenceKnown = true;
  impl->frameProbeTime = now + 0.5 / MAX(PUGL_X11_DEFAULT_FRAME_RATE, impl->frameRate);
  time = now;
  return ready;
}
#endif

/// Take the timer's most recent tick, skipping those that have already been missed
static bool
puglX11TakeTimerFrame(PuglInternals* const impl, const double now, double& time)
{
  const double period = 1.0 / (impl->frameRate > 0.0 ? impl->frameRate : PUGL_X11_DEFAULT_FRAME_RATE);
  if (!impl->frameSequenceKnown) {
    impl->frameSequenceKnown = true;
    impl->frameProbeTime = now + period;
    return false;
  }

  // Later ticks keep to the same schedule, however late this one is taken.
  time = impl->frameProbeTime + floor((now - impl->frameProbeTime) / period) * period;
  impl->frameProbeTime = time + period;
  return true;
}

static bool
puglPlatformTakeFrame(PuglView* const view, double& time, double& refreshRate)
{
  PuglInternals* const impl = view->impl;
  if (!puglX11FrameVisible(impl)) {
    impl->frameSequenceKnown = false;
    return false;
  }

  const double now = puglGetTime(view->world);
  if (now < impl->frameProbeTime) {
    return false;
  }

  if (now >= impl->frameDisplayProbeTime) {
    puglX11ProbeFrameDisplay(view, now);
  }
  if (!impl->frameViewable) {
    impl->frameSequenceKnown = false;
    impl->frameProbeTime = impl->frameDisplayProbeTime;
    return false;
  }

#if defined(DGL_OPENGL) && defined(GLX_OML_sync_control) && defined(GLX_SGI_video_sync)
  const bool ready = impl->frameClock == PUGL_X11_FRAME_TIMER
                       ? puglX11TakeTimerFrame(impl, now, time)
                       : puglX11TakeCounterFrame(view, now, time);
#else
  const bool ready = puglX11TakeTimerFrame(impl, now, time);
#endif
  refreshRate = impl->frameRate;
  return ready;
}

static double
puglPlatformCollectWaitFds(const PuglWorld* const world,
                           std::vector<struct pollfd>& fds)
{
  Display* const display = world->impl->display;
  fds.push_back({ConnectionNumber(display), POLLIN, 0});
  fds.push_back({world->impl->wakeFds[0], POLLIN, 0});

  // XPending checks Xlib's own queue and flushes requests before the shared poll.
  // Catch any errors it reads without adding a synchronous round trip to the wait.
  PuglX11ErrorTrap trap;
  puglX11BeginErrorTrap(&trap, display);
  const bool pending = XPending(display) > 0;
  puglX11EndErrorTrap(&trap, false);
  if (pending) {
    return 0.0;
  }

  const double now = puglGetTime(world);
  const double deadline = puglX11DropDeadline(world);
  double wait = deadline > 0.0 ? MAX(0.0, deadline - now) : -1.0;
  for (size_t i = 0; i < world->numViews; ++i) {
    const PuglInternals* const impl = world->views[i]->impl;
    if (puglX11FrameVisible(impl)) {
      const double frameWait = MAX(0.0, impl->frameProbeTime - now);
      wait = wait < 0.0 ? frameWait : MIN(wait, frameWait);
    }
  }
  return wait;
}

static PuglView*
findView(PuglWorld* const world, const Window window)
{
  for (size_t i = 0; i < world->numViews; ++i) {
    if (world->views[i]->impl->win == window) {
      return world->views[i];
    }
  }

  return NULL;
}

static PuglStatus
puglUpdateSizeHints(PuglView* const view)
{
  if (!view->impl->win) {
    return PUGL_SUCCESS;
  }

  Display*   display   = view->world->impl->display;
  XSizeHints sizeHints = PUGL_INIT_STRUCT;

  if (!view->hints[PUGL_RESIZABLE]) {
    PuglArea size = puglGetSizeHint(view, PUGL_CURRENT_SIZE);
    if (!puglIsValidSize(size.width, size.height)) {
      size = puglGetSizeHint(view, PUGL_DEFAULT_SIZE);
    }

    sizeHints.flags       = PBaseSize | PMinSize | PMaxSize;
    sizeHints.base_width  = size.width;
    sizeHints.base_height = size.height;
    sizeHints.min_width   = size.width;
    sizeHints.min_height  = size.height;
    sizeHints.max_width   = size.width;
    sizeHints.max_height  = size.height;
  } else {
    // Avoid setting PBaseSize for top level views to avoid window manager bugs
    const PuglArea defaultSize = view->sizeHints[PUGL_DEFAULT_SIZE];
    if (puglIsValidArea(defaultSize) && view->parent) {
      sizeHints.flags |= PBaseSize;
      sizeHints.base_width  = defaultSize.width;
      sizeHints.base_height = defaultSize.height;
    }

    const PuglArea minSize = view->sizeHints[PUGL_MIN_SIZE];
    if (puglIsValidArea(minSize)) {
      sizeHints.flags |= PMinSize;
      sizeHints.min_width  = minSize.width;
      sizeHints.min_height = minSize.height;
    }

    const PuglArea maxSize = view->sizeHints[PUGL_MAX_SIZE];
    if (puglIsValidArea(maxSize)) {
      sizeHints.flags |= PMaxSize;
      sizeHints.max_width  = maxSize.width;
      sizeHints.max_height = maxSize.height;
    }

    const PuglArea minAspect = view->sizeHints[PUGL_MIN_ASPECT];
    const PuglArea maxAspect = view->sizeHints[PUGL_MAX_ASPECT];
    if (puglIsValidArea(minAspect) && puglIsValidArea(maxAspect)) {
      sizeHints.flags |= PAspect;
      sizeHints.min_aspect.x = minAspect.width;
      sizeHints.min_aspect.y = minAspect.height;
      sizeHints.max_aspect.x = maxAspect.width;
      sizeHints.max_aspect.y = maxAspect.height;
    }

    const PuglArea fixedAspect = view->sizeHints[PUGL_FIXED_ASPECT];
    if (puglIsValidArea(fixedAspect)) {
      sizeHints.flags |= PAspect;
      sizeHints.min_aspect.x = fixedAspect.width;
      sizeHints.min_aspect.y = fixedAspect.height;
      sizeHints.max_aspect.x = fixedAspect.width;
      sizeHints.max_aspect.y = fixedAspect.height;
    }
  }

  const PuglPoint position = view->positionHints[PUGL_DEFAULT_POSITION];
  if (!view->parent && puglIsValidPosition(position.x, position.y)) {
    // The client has already set its position. Preserve that choice on first map.
    sizeHints.flags |= USPosition;
  }

  XSetWMNormalHints(display, view->impl->win, &sizeHints);
  return PUGL_SUCCESS;
}

PuglStatus
puglApplySizeHint(PuglView* const view, const PuglSizeHint PUGL_UNUSED(hint))
{
  // No fine-grained updates, hints are always recalculated together
  return puglUpdateSizeHints(view);
}

#if USE_XCURSOR
static PuglStatus
defineCursorName(PuglView* const view, const char* const name)
{
  PuglInternals* const impl    = view->impl;
  PuglWorld* const     world   = view->world;
  Display* const       display = world->impl->display;

  // Load cursor theme
  const char* theme = XcursorGetTheme(display);
  if (!theme) {
    // If that fails (like on Linux Mint 21.1), "default" usually works
    theme = "default";
  }

  // Get the default size and cursor image from it
  const int           size  = XcursorGetDefaultSize(display);
  XcursorImage* const image = XcursorLibraryLoadImage(name, theme, size);
  if (!image) {
    return PUGL_BAD_PARAMETER;
  }

  // Load a cursor from the image
  const Cursor cur = XcursorImageLoadCursor(display, image);
  XcursorImageDestroy(image);
  if (!cur) {
    return PUGL_UNKNOWN_ERROR;
  }

  // Set the view's cursor to the new loaded one
  XDefineCursor(display, impl->win, cur);
  XFreeCursor(display, cur);
  return PUGL_SUCCESS;
}
#endif

static PuglStatus
defineEmptyCursor(PuglView* const view)
{
  PuglInternals* const impl    = view->impl;
  Display* const       display = view->world->impl->display;

  // A cursor made from a blank 1x1 bitmap, which is how X11 hides the pointer
  char         bits[1] = {0};
  const Pixmap pixmap = XCreateBitmapFromData(display, impl->win, bits, 1U, 1U);
  if (!pixmap) {
    return PUGL_UNKNOWN_ERROR;
  }

  XColor       black = PUGL_INIT_STRUCT;
  const Cursor cur =
    XCreatePixmapCursor(display, pixmap, pixmap, &black, &black, 0U, 0U);
  XFreePixmap(display, pixmap);
  if (!cur) {
    return PUGL_UNKNOWN_ERROR;
  }

  XDefineCursor(display, impl->win, cur);
  XFreeCursor(display, cur);
  return PUGL_SUCCESS;
}

static Cursor
loadHandCursor(Display* const display, const Window window, const unsigned hand)
{
  const unsigned size = PUGL_HAND_CURSOR_SIZE;
  char source[PUGL_HAND_CURSOR_SIZE * PUGL_HAND_CURSOR_SIZE / 8] = {0};
  char mask[PUGL_HAND_CURSOR_SIZE * PUGL_HAND_CURSOR_SIZE / 8] = {0};

  for (unsigned y = 0; y < size; ++y) {
    for (unsigned x = 0; x < size; ++x) {
      const char pixel = puglHandCursorPixels[hand][y][x];
      const unsigned byte = (y * size + x) / 8U;
      const unsigned bit = 1U << (x % 8U);
      if (pixel == 'X') {
        source[byte] |= (char)bit;
      }
      if (pixel == 'X' || pixel == '.') {
        mask[byte] |= (char)bit;
      }
    }
  }

  const Pixmap shape = XCreateBitmapFromData(display, window, source, size, size);
  if (!shape) {
    return 0;
  }
  const Pixmap coverage = XCreateBitmapFromData(display, window, mask, size, size);
  XColor black = PUGL_INIT_STRUCT;
  XColor white = PUGL_INIT_STRUCT;
  white.red = white.green = white.blue = 65535;
  const Cursor cursor = coverage ? XCreatePixmapCursor(display, shape, coverage, &black, &white,
                                                        PUGL_HAND_CURSOR_HOTSPOT, PUGL_HAND_CURSOR_HOTSPOT) : 0;
  if (coverage) {
    XFreePixmap(display, coverage);
  }
  XFreePixmap(display, shape);
  return cursor;
}

static PuglStatus
defineFallbackCursor(PuglView* const view, const PuglCursor cursor)
{
  static const unsigned glyphs[] = {XC_left_ptr, XC_xterm, XC_crosshair, XC_hand2, XC_X_cursor,
                                    XC_sb_h_double_arrow, XC_sb_v_double_arrow,
                                    XC_bottom_right_corner, XC_bottom_left_corner, XC_fleur};
  Display* const display = view->world->impl->display;
  const Window window = view->impl->win;
  const unsigned index = (unsigned)cursor;
  const Cursor cur = index < sizeof(glyphs) / sizeof(glyphs[0])
                       ? XCreateFontCursor(display, glyphs[index])
                       : loadHandCursor(display, window, cursor == PUGL_CURSOR_GRABBING);
  if (!cur) {
    return PUGL_UNKNOWN_ERROR;
  }
  XDefineCursor(display, window, cur);
  XFreeCursor(display, cur);
  return PUGL_SUCCESS;
}

static void
clearX11Clipboard(PuglX11Clipboard* const board)
{
  for (unsigned long i = 0; i < board->numFormats; ++i) {
    free(board->formatStrings[i]);
    board->formatStrings[i] = NULL;
  }

  board->source              = None;
  board->numFormats          = 0;
  board->acceptedFormatIndex = UINT32_MAX;
  board->acceptedFormat      = None;
  board->data.len            = 0;
}

PuglPoint
puglGetAncestorCenter(const PuglView* const view)
{
  Display* const    display       = view->world->impl->display;
  const int         screen        = view->impl->screen;
  XWindowAttributes ancestorAttrs = PUGL_INIT_STRUCT;
  XGetWindowAttributes(display,
                       view->transientParent ? (Window)view->transientParent
                                             : RootWindow(display, screen),
                       &ancestorAttrs);

  const PuglPoint center = {
    (PuglCoord)(ancestorAttrs.x + (ancestorAttrs.width / 2)),
    (PuglCoord)(ancestorAttrs.y + (ancestorAttrs.height / 2))};
  return center;
}

static XPoint
getXimSpot(const PuglView* const view)
{
  const int64_t x = view->textInputCursor.x;
  const int64_t y = (int64_t)view->textInputCursor.y + view->textInputCursor.height;
  const XPoint spot = {
    (short)(x < SHRT_MIN ? SHRT_MIN : x > SHRT_MAX ? SHRT_MAX : x),
    (short)(y < SHRT_MIN ? SHRT_MIN : y > SHRT_MAX ? SHRT_MAX : y)
  };
  return spot;
}

static void
destroyXimContext(PuglView* const view)
{
  PuglInternals* const impl = view->impl;
  if (impl->xic) {
    XDestroyIC(impl->xic);
    impl->xic = NULL;
  }
  if (impl->xicFont) {
    XFreeFontSet(view->world->impl->display, impl->xicFont);
    impl->xicFont = NULL;
  }
}

static void
createXimContext(PuglView* const view)
{
  PuglInternals* const impl = view->impl;
  XIM const xim = view->world->impl->xim;
  if (!xim) {
    return;
  }

  if (view->textInputEnabled) {
    XIMStyles* styles = NULL;
    if (!XGetIMValues(xim, XNQueryInputStyle, &styles, (char*)NULL) && styles) {
      XIMStyle style = 0;
      for (unsigned i = 0; i < styles->count_styles; ++i) {
        const XIMStyle offered = styles->supported_styles[i];
        if (offered == (XIMPreeditPosition | XIMStatusNothing) ||
            offered == (XIMPreeditPosition | XIMStatusNone)) {
          style = offered;
          break;
        }
      }
      XFree(styles);

      if (style) {
        char** missing = NULL;
        int missingCount = 0;
        char* defaultString = NULL;
        impl->xicFont = XCreateFontSet(view->world->impl->display, "fixed",
                                       &missing, &missingCount, &defaultString);
        if (missing) {
          XFreeStringList(missing);
        }
        if (impl->xicFont) {
          XPoint spot = getXimSpot(view);
          XVaNestedList attributes = XVaCreateNestedList(0, XNSpotLocation, &spot,
                                                        XNFontSet, impl->xicFont, (char*)NULL);
          if (attributes) {
            impl->xic = XCreateIC(xim, XNInputStyle, style,
                                  XNClientWindow, impl->win, XNFocusWindow, impl->win,
                                  XNPreeditAttributes, attributes, (char*)NULL);
            XFree(attributes);
          }
          if (!impl->xic) {
            destroyXimContext(view);
          }
        }
      }
    }
  }

  if (!impl->xic) {
    impl->xic = XCreateIC(xim, XNInputStyle, XIMPreeditNothing | XIMStatusNothing,
                          XNClientWindow, impl->win, XNFocusWindow, impl->win, (char*)NULL);
  }
  if (impl->xic) {
    Display* const display = view->world->impl->display;
    unsigned long eventMask = 0;
    XWindowAttributes attributes;
    if (!XGetICValues(impl->xic, XNFilterEvents, &eventMask, (char*)NULL) &&
        XGetWindowAttributes(display, impl->win, &attributes)) {
      XSelectInput(display, impl->win, attributes.your_event_mask | (long)eventMask);
    }
    if (impl->xicFocused) {
      XSetICFocus(impl->xic);
    }
  }
}

static void
puglPlatformUpdateTextInput(PuglView* const view, const bool wasEnabled)
{
  PuglInternals* const impl = view->impl;
  if (!impl->win) {
    return;
  }
  if (view->textInputEnabled != wasEnabled) {
    destroyXimContext(view);
    createXimContext(view);
  } else if (view->textInputEnabled && impl->xic && impl->xicFont) {
    XPoint spot = getXimSpot(view);
    XVaNestedList attributes = XVaCreateNestedList(0, XNSpotLocation, &spot, (char*)NULL);
    if (attributes) {
      XSetICValues(impl->xic, XNPreeditAttributes, attributes, (char*)NULL);
      XFree(attributes);
    }
  }
}

PuglStatus
puglRealize(PuglView* const view)
{
  PuglInternals* const impl    = view->impl;
  PuglWorld* const     world   = view->world;
  PuglX11Atoms* const  atoms   = &view->world->impl->atoms;
  Display* const       display = world->impl->display;
  const int            screen  = DefaultScreen(display);
  const Window         root    = RootWindow(display, screen);
  const Window         parent  = view->parent ? (Window)view->parent : root;
  XSetWindowAttributes attr    = PUGL_INIT_STRUCT;
  PuglStatus           st      = PUGL_SUCCESS;

  // Ensure that we're unrealized
  if (impl->win) {
    return PUGL_FAILURE;
  }

  // Check that the basic required configuration has been done
  if ((st = puglPreRealize(view))) {
    return st;
  }

  // Ensure hints that will be used are set to sensible values
  puglEnsureHint(view, PUGL_IGNORE_KEY_REPEAT, PUGL_FALSE);
  puglEnsureHint(view, PUGL_RESIZABLE, PUGL_TRUE);
  puglEnsureHint(view, PUGL_VIEW_TYPE, PUGL_VIEW_TYPE_NORMAL);

  // Configure the backend to get the visual info
  impl->screen = screen;
  if ((st = view->backend->configure(view)) || !impl->vi) {
    view->backend->destroy(view);
    return st ? st : PUGL_BACKEND_FAILED;
  }

  // Create a colormap based on the visual info from the backend
  attr.colormap = XCreateColormap(display, parent, impl->vi->visual, AllocNone);

  // Set the event mask to request all of the event types we react to
  attr.event_mask |= ButtonPressMask;
  attr.event_mask |= ButtonReleaseMask;
  attr.event_mask |= EnterWindowMask;
  attr.event_mask |= ExposureMask;
  attr.event_mask |= FocusChangeMask;
  attr.event_mask |= KeyPressMask;
  attr.event_mask |= KeyReleaseMask;
  attr.event_mask |= KeymapStateMask;
  attr.event_mask |= LeaveWindowMask;
  attr.event_mask |= PointerMotionMask;
  attr.event_mask |= PropertyChangeMask;
  attr.event_mask |= StructureNotifyMask;
  attr.event_mask |= VisibilityChangeMask;

  // Calculate the initial window frame
  const PuglArea  initialSize = puglGetInitialSize(view);
  const PuglPoint initialPos  = puglGetInitialPosition(view, initialSize);

  // Create the window
  impl->win = XCreateWindow(display,
                            parent,
                            initialPos.x,
                            initialPos.y,
                            initialSize.width,
                            initialSize.height,
                            0,
                            impl->vi->depth,
                            InputOutput,
                            impl->vi->visual,
                            CWColormap | CWEventMask,
                            &attr);

  // Create the backend drawing context/surface
  if ((st = view->backend->create(view))) {
    return st;
  }

  // Set window type
  if (view->hints[PUGL_VIEW_TYPE] != PUGL_DONT_CARE) {
    const PuglViewType viewType   = (PuglViewType)view->hints[PUGL_VIEW_TYPE];
    const Atom         windowType = viewTypeToAtom(world, viewType);
    XChangeProperty(display,
                    impl->win,
                    atoms->NET_WM_WINDOW_TYPE,
                    XA_ATOM,
                    32,
                    PropModeReplace,
                    (const unsigned char*)&windowType,
                    1);
  }

#if USE_XRANDR
  int ignored = 0;
  if (XRRQueryExtension(display, &ignored, &ignored)) {
    // Set refresh rate hint to the real refresh rate
    XRRScreenConfiguration* conf         = XRRGetScreenInfo(display, parent);
    const short             current_rate = XRRConfigCurrentRate(conf);

    view->hints[PUGL_REFRESH_RATE] = current_rate;
    XRRFreeScreenConfigInfo(conf);
  }
#endif

  // Set basic window hints and attributes
  XClassHint classHint = {world->strings[PUGL_APPLICATION_NAME],
                          world->strings[PUGL_CLASS_NAME]};
  XSetClassHint(display, impl->win, &classHint);
  puglApplyViewString(
    view, PUGL_WINDOW_TITLE, view->strings[PUGL_WINDOW_TITLE]);
  puglSetTransientParent(view, view->transientParent);
  puglUpdateSizeHints(view);

  // Set PID and hostname so the window manager can access our process
  char       hostname[256] = PUGL_INIT_STRUCT;
  const long pid           = (long)getpid();
  if (pid > 0 && !gethostname(hostname, sizeof(hostname))) {
    hostname[sizeof(hostname) - 1] = '\0';
    XChangeProperty(display,
                    impl->win,
                    atoms->WM_CLIENT_MACHINE,
                    XA_STRING,
                    8,
                    PropModeReplace,
                    (const uint8_t*)hostname,
                    (int)strlen(hostname));

    XChangeProperty(display,
                    impl->win,
                    atoms->NET_WM_PID,
                    XA_CARDINAL,
                    32,
                    PropModeReplace,
                    (const uint8_t*)&pid,
                    1);
  }

  // Set supported WM protocols
  Atom protocols[] = {atoms->NET_WM_PING, atoms->WM_DELETE_WINDOW};
  XSetWMProtocols(display, impl->win, protocols, (parent == root) ? 2 : 1);

  createXimContext(view);

  st = puglDispatchSimpleEvent(view, PUGL_REALIZE);

  /* Flush before returning for two reasons: so that hints are available to the
     view's parent via the X server during embedding, and so that the X server
     has a chance to create the window (and make its actual position and size
     known) before any children are created.  Potential bugs aside, this
     increases the chances that an application will be cleanly configured once
     on startup with the correct position and size. */
  XFlush(display);
  return st;
}

static void
restoreEmbeddedParentFocus(PuglView* const view)
{
  if (!view->parent || !view->impl->win) {
    return;
  }

  Display* const display = view->world->impl->display;
  Window         focus   = None;
  int            revert  = RevertToNone;
  XWindowAttributes attrs = PUGL_INIT_STRUCT;

  // Keep the ownership check and handoff atomic with other clients' focus changes.
  XGrabServer(display);
  XGetInputFocus(display, &focus, &revert);
  if (focus == view->impl->win &&
      XGetWindowAttributes(display, view->parent, &attrs) &&
      attrs.map_state == IsViewable) {
    XSetInputFocus(display, view->parent, RevertToPointerRoot, CurrentTime);
  }
  XUngrabServer(display);
}

PuglStatus
puglUnrealize(PuglView* const view)
{
  PuglInternals* const impl = view->impl;
  if (!impl) {
    return PUGL_FAILURE;
  }

  if (!impl->win) {
    // DestroyNotify may clear the window before DGL releases the view.
    if (impl->xic || impl->xicFont) {
      PuglX11ErrorTrap trap;
      puglX11BeginErrorTrap(&trap, view->world->impl->display);
      destroyXimContext(view);
      puglX11EndErrorTrap(&trap);
    }
    impl->xicFocused = false;
    return PUGL_FAILURE;
  }

  puglDispatchSimpleEvent(view, PUGL_UNREALIZE);
  clearX11Clipboard(&impl->clipboard);

  // A host may destroy its window, and with it ours, before it lets the view go
  PuglX11ErrorTrap trap;
  puglX11BeginErrorTrap(&trap, view->world->impl->display);

  // A drag over the window gets its refusals while the window still exists
  puglX11DropDetach(view);

  destroyXimContext(view);
  impl->xicFocused = false;

  if (view->backend) {
    view->backend->destroy(view);
  }

  if (view->world->impl->display && impl->win) {
    restoreEmbeddedParentFocus(view);
    XDestroyWindow(view->world->impl->display, impl->win);
    impl->win = None;
  }

  puglX11EndErrorTrap(&trap);

  XFree(impl->vi);
  impl->vi = NULL;
  impl->iconified = false;
  impl->iconifySerial = 0U;
  impl->restoreSerial = 0U;

  memset(&view->lastConfigure, 0, sizeof(PuglConfigureEvent));
  memset(&view->impl->pendingExpose, 0, sizeof(PuglEvent));
  return PUGL_SUCCESS;
}

PuglStatus
puglShow(PuglView* const view, const PuglShowCommand command)
{
  PuglInternals* impl = view->impl;
  PuglStatus     st   = impl->win ? PUGL_SUCCESS : puglRealize(view);

  if (!st) {
    const PuglPoint position = view->positionHints[PUGL_DEFAULT_POSITION];
    if (!view->parent && puglIsValidPosition(position.x, position.y)) {
      puglUpdateSizeHints(view);
    }

    switch (command) {
    case PUGL_SHOW_PASSIVE:
      XMapWindow(view->world->impl->display, impl->win);
      break;
    case PUGL_SHOW_RAISE:
    case PUGL_SHOW_FORCE_RAISE:
      XMapRaised(view->world->impl->display, impl->win);
      break;
    }

    if (view->stage == PUGL_VIEW_STAGE_CONFIGURED) {
      st = puglObscureView(view);
    }
  }

  return st;
}

PuglStatus
puglHide(PuglView* const view)
{
  if (view->world->state == PUGL_WORLD_EXPOSING) {
    return PUGL_BAD_CALL;
  }

  PuglX11ErrorTrap trap;
  puglX11BeginErrorTrap(&trap, view->world->impl->display);
  view->impl->iconifySerial = 0U;
  view->impl->restoreSerial = 0U;
  restoreEmbeddedParentFocus(view);
  XUnmapWindow(view->world->impl->display, view->impl->win);
  return puglX11EndErrorTrap(&trap) ? PUGL_FAILURE : PUGL_SUCCESS;
}

void
puglFreeViewInternals(PuglView* const view)
{
  if (view && view->impl) {
    puglUnrealize(view);
    free(view->impl->clipboard.data.data);
    free(view->impl->clipboard.formats);
    free(view->impl->clipboard.formatStrings);
    free(view->impl);
  }
}

void
puglFreeWorldInternals(PuglWorld* const world)
{
  // Collect any error still owed to us before the connection closes, which
  // would otherwise report it to the host's handler
  PuglX11ErrorTrap trap;
  puglX11BeginErrorTrap(&trap, world->impl->display);
  puglX11DropFreeWorld(world);
  if (world->impl->xim) {
    XCloseIM(world->impl->xim);
  }
  puglX11EndErrorTrap(&trap);
  XCloseDisplay(world->impl->display);
  close(world->impl->wakeFds[0]);
  close(world->impl->wakeFds[1]);
  free(world->impl->timers);
  free(world->impl);
}

static PuglKey
keyInRange(const KeySym  xSym,
           const KeySym  xMin,
           const KeySym  xMax,
           const PuglKey puglMin)
{
  return (xSym >= xMin && xSym <= xMax) ? (PuglKey)(puglMin + (xSym - xMin))
                                        : PUGL_KEY_NONE;
}

static PuglKey
keySymToSpecial(const KeySym sym)
{
  PuglKey key = PUGL_KEY_NONE;
  if ((key = keyInRange(sym, XK_F1, XK_F12, PUGL_KEY_F1)) ||
      (key = keyInRange(sym, XK_Page_Up, XK_End, PUGL_KEY_PAGE_UP)) ||
      (key = keyInRange(sym, XK_Home, XK_Down, PUGL_KEY_HOME)) ||
      (key = keyInRange(sym, XK_Shift_L, XK_Control_R, PUGL_KEY_SHIFT_L)) ||
      (key = keyInRange(sym, XK_Alt_L, XK_Super_R, PUGL_KEY_ALT_L)) ||
      (key = keyInRange(sym, XK_KP_Home, XK_KP_Down, PUGL_KEY_PAD_HOME)) ||
      (key = keyInRange(sym, XK_KP_0, XK_KP_9, PUGL_KEY_PAD_0)) ||
      (key = keyInRange(sym, XK_KP_Begin, XK_KP_Delete, PUGL_KEY_PAD_CLEAR)) ||
      (key = keyInRange(
         sym, XK_KP_Multiply, XK_KP_Divide, PUGL_KEY_PAD_MULTIPLY))) {
    return key;
  }

  // clang-format off
  switch (sym) {
  case XK_ISO_Level3_Shift: return PUGL_KEY_ALT_R;
  case XK_Pause:            return PUGL_KEY_PAUSE;
  case XK_Scroll_Lock:      return PUGL_KEY_SCROLL_LOCK;
  case XK_Print:            return PUGL_KEY_PRINT_SCREEN;
  case XK_Insert:           return PUGL_KEY_INSERT;
  case XK_Menu:             return PUGL_KEY_MENU;
  case XK_Num_Lock:         return PUGL_KEY_NUM_LOCK;
  case XK_KP_Enter:         return PUGL_KEY_PAD_ENTER;
  case XK_KP_Page_Up:       return PUGL_KEY_PAD_PAGE_UP;
  case XK_KP_Page_Down:     return PUGL_KEY_PAD_PAGE_DOWN;
  case XK_KP_End:           return PUGL_KEY_PAD_END;
  case XK_KP_Equal:         return PUGL_KEY_PAD_CLEAR;
  case XK_Caps_Lock:        return PUGL_KEY_CAPS_LOCK;
  default: break;
  }
  // clang-format on

  return PUGL_KEY_NONE;
}

static int
lookupString(XIC xic, XKeyEvent* const key, char* const str, const int capacity,
             KeySym* const sym, Status* const status)
{
#ifdef X_HAVE_UTF8_STRING
  return Xutf8LookupString(xic, key, str, capacity, sym, status);
#else
  return XmbLookupString(xic, key, str, capacity, sym, status);
#endif
}

/// Return whether a key goes up only to be pressed again at once, because it is held. Servers without
/// detectable auto-repeat report that before each repeat, and other clients can send it. A client that
/// leaves out the time says nothing about when the next press was.
static bool
isRepeatRelease(const PuglWorldInternals* const impl, const XKeyEvent* const release)
{
  XEvent next;
  if ((impl->detectableRepeat && !release->send_event) || release->time == CurrentTime ||
      !XEventsQueued(impl->display, QueuedAfterReading)) {
    return false;
  }
  XPeekEvent(impl->display, &next);
  return next.type == KeyPress && next.xkey.window == release->window &&
         next.xkey.keycode == release->keycode && next.xkey.time == release->time;
}

static bool
setKeyHeld(PuglWorldInternals* const impl, const unsigned keycode, const bool held)
{
  char* const byte    = &impl->heldKeys[keycode / 8U];
  const int   bit     = 1 << (keycode % 8U);
  const bool  wasHeld = *byte & bit;
  *byte = (char)(held ? *byte | bit : *byte & ~bit);
  return wasHeld;
}

/// Take over which keys are down, after a FocusIn or an EnterNotify
static void
updateHeldKeys(PuglWorldInternals* const impl, const XKeymapEvent* const keymap)
{
  // A client that grabbed a key and has no use for it passes on the press that began the grab. The key is
  // down already then. The server sends that press right after this event, but it can take a moment to
  // arrive. It is a repeat if the key was down before the grab.
  unsigned passedOn = 0U;
  if (impl->keymapMode != NotifyNormal) {
    XSync(impl->display, False);
    if (XEventsQueued(impl->display, QueuedAlready)) {
      XEvent next;
      XPeekEvent(impl->display, &next);
      if (next.type == KeyPress && !setKeyHeld(impl, next.xkey.keycode, false)) {
        passedOn = next.xkey.keycode;
      }
    }
  }

  memcpy(impl->heldKeys, keymap->key_vector, sizeof(impl->heldKeys));
  if (passedOn) {
    setKeyHeld(impl, passedOn, false);
  }
}

/// Return the record of a key event that an input method hands back, or null for a new one
static PuglX11FilteredKey*
findFilteredKey(PuglWorldInternals* const impl, const XKeyEvent* const event)
{
  // Without a time, each press of a key looks like the last one. Xlib does not mark those handed back as sent.
  if (event->send_event && event->time == CurrentTime) {
    return NULL;
  }
  for (PuglX11FilteredKey& key : impl->filteredKeys) {
    if (key.type == event->type && key.keycode == event->keycode && key.time == event->time) {
      return &key;
    }
  }
  return NULL;
}

static void
translateKey(PuglView* const view, XEvent* const xevent, PuglEvent* const event,
             char* const text, const int capacity, char** const longText)
{
  const unsigned state  = xevent->xkey.state;
  const bool     filter = XFilterEvent(xevent, None);

  // An input method server hands back the keys it has no use for. Without text input the view had
  // them at once, so only their text is new. A press without a key code is nothing but text.
  PuglWorldInternals* const impl     = view->world->impl;
  PuglX11FilteredKey* const returned = findFilteredKey(impl, &xevent->xkey);
  const bool textOnly = !xevent->xkey.keycode || (returned && returned->dispatched);
  bool       repeat   = returned && returned->repeat;
  if (returned) {
    returned->type = 0;
  } else if (xevent->xkey.keycode) {
    // A host that passes on its own key events may keep the releases to itself. So whether the key is held
    // says nothing about an event that was sent, and such an event changes nothing about it.
    const bool press = xevent->type == KeyPress;
    const bool held  = !xevent->xkey.send_event && setKeyHeld(impl, xevent->xkey.keycode, press);
    repeat            = press && (held || impl->repeatedKey == xevent->xkey.keycode);
    impl->repeatedKey = 0;
  }
  if (filter) {
    PuglX11FilteredKey* const key =
      &impl->filteredKeys[impl->nextFilteredKey++ % (sizeof(impl->filteredKeys) / sizeof(impl->filteredKeys[0]))];
    key->type       = xevent->type;
    key->keycode    = xevent->xkey.keycode;
    key->time       = xevent->xkey.time;
    key->repeat     = repeat;
    key->dispatched = !view->textInputEnabled;
  }
  if ((filter && view->textInputEnabled) || (repeat && view->hints[PUGL_IGNORE_KEY_REPEAT])) {
    event->type = PUGL_NOTHING;
    return;
  }
  if (repeat) {
    event->key.flags |= PUGL_IS_REPEAT;
  }

  event->key.keycode = xevent->xkey.keycode;

  // Mask off the control and shift bits to get the lowercase "main" symbol
  xevent->xkey.state =
    xevent->xkey.state & ~(unsigned)(ControlMask | ShiftMask);

  // Lookup unshifted key
  char          ustr[8] = PUGL_INIT_STRUCT;
  KeySym        sym     = 0;
  const int     ufound  = XLookupString(&xevent->xkey, ustr, 8, &sym, NULL);
  const PuglKey special = keySymToSpecial(sym);
  if (special) {
    event->key.state = puglFilterMods(event->key.state, special);
    event->key.key   = special;
  } else if (ufound > 0) {
    event->key.key = (PuglKey)puglDecodeUTF8((const uint8_t*)ustr);
  }

  if (xevent->type == KeyPress && !filter && (view->textInputEnabled || !special || ufound > 0) &&
      view->impl->xic) {
    // Lookup shifted key for possible text event
    xevent->xkey.state = state;

    Status status = 0;
    const int available = view->textInputEnabled ? capacity : 7;
    int length = lookupString(view->impl->xic, &xevent->xkey, text, available, &sym, &status);
    char* commit = text;
    if (view->textInputEnabled && status == XBufferOverflow && length > 0 && length < INT_MAX) {
      *longText = (char*)malloc((size_t)length + 1);
      if (!*longText) {
        return;
      }
      commit = *longText;
      length = lookupString(view->impl->xic, &xevent->xkey, commit, length, &sym, &status);
    }
    if (length > 0 && (status == XLookupChars || status == XLookupBoth)) {
      commit[length] = '\0';
      if (view->textInputEnabled) {
        if (textOnly) {
          event->type = PUGL_NOTHING;
        }
        return;
      }

      // Dispatch key event now
      if (!textOnly) {
        puglDispatchEvent(view, event);
      }

      // "Return" a text event in its place
      event->text.type      = PUGL_TEXT;
      event->text.flags    &= ~(PuglEventFlags)PUGL_IS_REPEAT;
      event->text.character = puglDecodeUTF8((const uint8_t*)text);
      memcpy(event->text.string, text, sizeof(event->text.string));
    }
    commit[0] = '\0';
  }

  if (textOnly && event->type != PUGL_TEXT) {
    event->type = PUGL_NOTHING;
  }
}

static uint32_t
translateModifiers(const unsigned xstate)
{
  return (((xstate & ShiftMask) ? (uint32_t)PUGL_MOD_SHIFT : 0U) |
          ((xstate & ControlMask) ? (uint32_t)PUGL_MOD_CTRL : 0U) |
          ((xstate & Mod1Mask) ? (uint32_t)PUGL_MOD_ALT : 0U) |
          ((xstate & Mod4Mask) ? (uint32_t)PUGL_MOD_SUPER : 0U) |
          ((xstate & Mod2Mask) ? (uint32_t)PUGL_MOD_NUM_LOCK : 0U) |
          ((xstate & Mod3Mask) ? (uint32_t)PUGL_MOD_SCROLL_LOCK : 0U) |
          ((xstate & LockMask) ? (uint32_t)PUGL_MOD_CAPS_LOCK : 0U));
}

static PuglStatus
getAtomProperty(PuglView* const view,
                const Window    window,
                const Atom      property,
                unsigned long*  numValues,
                Atom**          values)
{
  Atom          actualType   = 0;
  int           actualFormat = 0;
  unsigned long bytesAfter   = 0;

  return (XGetWindowProperty(view->world->impl->display,
                             window,
                             property,
                             0,
                             LONG_MAX,
                             False,
                             XA_ATOM,
                             &actualType,
                             &actualFormat,
                             numValues,
                             &bytesAfter,
                             (unsigned char**)values) == Success)
           ? PUGL_SUCCESS
           : PUGL_FAILURE;
}

static PuglX11Clipboard*
getX11SelectionClipboard(PuglView* const view, const Atom selection)
{
  return (selection == view->world->impl->atoms.CLIPBOARD)
           ? &view->impl->clipboard
           : NULL;
}

static PuglStatus
setClipboardFormats(PuglView* const         view,
                    PuglX11Clipboard* const board,
                    const unsigned long     numFormats,
                    const Atom* const       formats)
{
  // Clear current board formats
  for (unsigned long i = 0; i < board->numFormats; ++i) {
    free(board->formatStrings[i]);
    board->formatStrings[i] = NULL;
  }

  board->numFormats = 0;

  // Enlarge formats array
  Atom* const newFormats =
    (Atom*)realloc(board->formats, numFormats * sizeof(Atom));
  if (!newFormats) {
    return PUGL_NO_MEMORY;
  }

  board->formats = newFormats;

  // Enlarge format strings array
  char** const newFormatStrings =
    (char**)realloc(board->formatStrings, numFormats * sizeof(char*));
  if (!newFormatStrings) {
    return PUGL_NO_MEMORY;
  }

  board->formatStrings = newFormatStrings;

  for (unsigned long i = 0; i < numFormats; ++i) {
    if (formats[i]) {
      char* const name = XGetAtomName(view->world->impl->display, formats[i]);
      const char* type = NULL;

      if (strchr(name, '/')) { // MIME type (hopefully)
        type = name;
      } else if (!strcmp(name, "UTF8_STRING")) { // Plain text
        type = "text/plain";
      }

      if (type) {
        const size_t typeLen      = strlen(type);
        char* const  formatString = (char*)calloc(typeLen + 1, 1);

        memcpy(formatString, type, typeLen + 1);

        board->formats[board->numFormats]       = formats[i];
        board->formatStrings[board->numFormats] = formatString;
        ++board->numFormats;
      }

      XFree(name);
    }
  }

  return PUGL_SUCCESS;
}

static PuglEvent
translateClientMessage(PuglView* const view, XClientMessageEvent message)
{
  Display* const            display = view->world->impl->display;
  const PuglX11Atoms* const atoms   = &view->world->impl->atoms;
  PuglEvent                 event   = {{PUGL_NOTHING, 0U}};

  if (message.message_type == atoms->WM_PROTOCOLS) {
    const Atom protocol = (Atom)message.data.l[0];
    if (protocol == atoms->WM_DELETE_WINDOW) {
      event.type = PUGL_CLOSE;
    } else if (protocol == atoms->NET_WM_PING) {
      const Window root    = RootWindow(display, view->impl->screen);
      XEvent       reply   = {ClientMessage};
      reply.xclient        = message;
      reply.xclient.window = root;
      XSendEvent(display,
                 root,
                 False,
                 SubstructureNotifyMask | SubstructureRedirectMask,
                 &reply);
    }
  } else if (message.message_type == atoms->PUGL_CLIENT_MSG) {
    event.type         = PUGL_CLIENT;
    event.client.data1 = (uintptr_t)message.data.l[0];
    event.client.data2 = (uintptr_t)message.data.l[1];
  }

  return event;
}

static PuglViewStyleFlags
getCurrentViewStyleFlags(PuglView* const view)
{
  const PuglX11Atoms* const atoms = &view->world->impl->atoms;

  unsigned long      numHints = 0;
  Atom*              hints    = NULL;
  PuglViewStyleFlags state    = 0U;
  if (!getAtomProperty(
        view, view->impl->win, atoms->NET_WM_STATE, &numHints, &hints)) {
    for (unsigned long i = 0; i < numHints; ++i) {
      if (hints[i] == atoms->NET_WM_STATE_MAXIMIZED_VERT) {
        state |= PUGL_VIEW_STYLE_TALL;
      } else if (hints[i] == atoms->NET_WM_STATE_MAXIMIZED_HORZ) {
        state |= PUGL_VIEW_STYLE_WIDE;
      } else if (hints[i] == atoms->NET_WM_STATE_HIDDEN) {
        state |= PUGL_VIEW_STYLE_HIDDEN;
      } else if (hints[i] == atoms->NET_WM_STATE_FULLSCREEN) {
        state |= PUGL_VIEW_STYLE_FULLSCREEN;
      } else if (hints[i] == atoms->NET_WM_STATE_MODAL) {
        state |= PUGL_VIEW_STYLE_MODAL;
      } else if (hints[i] == atoms->NET_WM_STATE_ABOVE) {
        state |= PUGL_VIEW_STYLE_ABOVE;
      } else if (hints[i] == atoms->NET_WM_STATE_BELOW) {
        state |= PUGL_VIEW_STYLE_BELOW;
      } else if (hints[i] == atoms->NET_WM_STATE_DEMANDS_ATTENTION) {
        state |= PUGL_VIEW_STYLE_DEMANDING;
      }
    }
    XFree(hints);
  }

  if (view->impl->mapped) {
    state |= PUGL_VIEW_STYLE_MAPPED;
  }
  if (view->impl->iconified) {
    state |= PUGL_VIEW_STYLE_HIDDEN;
  }

  return state;
}

static bool
getIconified(PuglView* const view)
{
  // An ICCCM-only window manager can iconify the window without setting the EWMH hidden flag.
  const Atom    property   = view->world->impl->atoms.WM_STATE;
  Atom          actualType = None;
  int           format     = 0;
  unsigned long count      = 0U;
  unsigned long bytesAfter = 0U;
  uint8_t*      value      = NULL;

  const bool iconified = !view->parent &&
    XGetWindowProperty(view->world->impl->display,
                       view->impl->win,
                       property,
                       0,
                       1,
                       False,
                       property,
                       &actualType,
                       &format,
                       &count,
                       &bytesAfter,
                       &value) == Success &&
    actualType == property && format == 32 && count && ((const long*)value)[0] == IconicState;
  XFree(value);
  return iconified;
}

static PuglEvent
getCurrentConfiguration(PuglView* const view, const XEvent* const nativeEvent)
{
  PuglInternals* const impl    = view->impl;
  Display* const       display = view->world->impl->display;
  PuglEvent            event   = {{PUGL_NOTHING, 0U}};

  // The server may already have destroyed the window while its earlier events are queued.
  XWindowAttributes attrs;
  if (!XGetWindowAttributes(display, impl->win, &attrs)) {
    return event;
  }

  const PuglX11Atoms* const atoms = &view->world->impl->atoms;
  const Atom property = nativeEvent->type == PropertyNotify ? nativeEvent->xproperty.atom : None;
  const bool stateChanged = property == atoms->WM_STATE || property == atoms->NET_WM_STATE;
  const bool mapped = nativeEvent->type == MapNotify;
  const bool unmapped = nativeEvent->type == UnmapNotify;
  const bool stateEvent = stateChanged || mapped || unmapped;
  if (property == atoms->WM_STATE || (stateEvent && (impl->iconifySerial || impl->restoreSerial))) {
    impl->iconified = getIconified(view);
  }

  // Get window position (relative to the root window if not a child)
  Window ignoredChild = 0;
  int    x            = attrs.x;
  int    y            = attrs.y;
  if (!view->parent) {
    XTranslateCoordinates(display, impl->win, attrs.root, 0, 0, &x, &y, &ignoredChild);
  }

  event.configure.type   = PUGL_CONFIGURE;
  event.configure.x      = (PuglCoord)x;
  event.configure.y      = (PuglCoord)y;
  event.configure.width  = (PuglSpan)attrs.width;
  event.configure.height = (PuglSpan)attrs.height;
  event.configure.style  = getCurrentViewStyleFlags(view);

  const bool hidden = (event.configure.style & PUGL_VIEW_STYLE_HIDDEN) != 0;
  const bool afterRestore = impl->restoreSerial && nativeEvent->xany.serial >= impl->restoreSerial;
  const bool viewable = impl->mapped && attrs.map_state == IsViewable;

  // Match acknowledgments to native state changes after our requests. A WM may ignore
  // a duplicate iconify, so a successful restore can precede an iconify acknowledgment.
  const bool wasHidden = (view->lastConfigure.style & PUGL_VIEW_STYLE_HIDDEN) != 0;
  const bool restored = afterRestore && viewable && (mapped || (stateChanged && wasHidden && !hidden));
  if (impl->iconifySerial && nativeEvent->xany.serial >= impl->iconifySerial &&
      (unmapped || (stateChanged && hidden) || restored)) {
    impl->iconifySerial = 0U;
  }
  if (afterRestore && stateEvent) {
    if (hidden && !impl->mapped && attrs.map_state == IsUnmapped) {
      // An ICCCM-only WM may ignore the activation request that followed the first map.
      XMapWindow(display, impl->win);
    } else if (!hidden && viewable && !impl->iconifySerial) {
      impl->restoreSerial = 0U;
    }
  }

  return event;
}

static PuglEvent
translatePropertyNotify(PuglView* const view, const XEvent* const nativeEvent)
{
  const XPropertyEvent      message = nativeEvent->xproperty;
  const PuglInternals* const impl  = view->impl;
  const PuglX11Atoms* const  atoms = &view->world->impl->atoms;
  PuglEvent                  event = {{PUGL_NOTHING, 0U}};

  if (message.atom == atoms->WM_STATE || message.atom == atoms->NET_WM_STATE) {
    event = getCurrentConfiguration(view, nativeEvent);
  } else if (message.atom == atoms->NET_FRAME_EXTENTS) {
    Atom          actualType     = 0;
    int           actualFormat   = 0;
    unsigned long actualNumItems = 0U;
    unsigned long bytesAfter     = 0;
    long*         extents        = NULL;
    XGetWindowProperty(view->world->impl->display,
                       impl->win,
                       message.atom,
                       0,
                       LONG_MAX,
                       False,
                       XA_CARDINAL,
                       &actualType,
                       &actualFormat,
                       &actualNumItems,
                       &bytesAfter,
                       (uint8_t**)&extents);

    if (actualNumItems == 4) {
      view->impl->frameExtentLeft = extents[0];
      view->impl->frameExtentTop  = extents[2];
    }

    if (extents) {
      XFree(extents);
    }
  }

  return event;
}

static PuglEvent
translateEvent(PuglView* const view, XEvent xevent,
               char* const text, const int capacity, char** const longText)
{
  PuglEvent event = {{PUGL_NOTHING, 0U}};
  event.any.flags = xevent.xany.send_event ? PUGL_IS_SEND_EVENT : 0;

  switch (xevent.type) {
  case ClientMessage:
    event = translateClientMessage(view, xevent.xclient);
    break;
  case PropertyNotify:
    event = translatePropertyNotify(view, &xevent);
    break;
  case VisibilityNotify:
    view->impl->frameObscured = xevent.xvisibility.state == VisibilityFullyObscured;
    if (!view->impl->frameViewable) {
      // An ancestor of the view may just have been shown again.
      view->impl->frameProbeTime = view->impl->frameDisplayProbeTime = 0.0;
    }
    event = getCurrentConfiguration(view, &xevent);
    break;
  case MapNotify:
    view->impl->mapped = true;
    event              = getCurrentConfiguration(view, &xevent);
    break;
  case UnmapNotify:
    view->impl->mapped = false;
    event              = getCurrentConfiguration(view, &xevent);
    break;
  case DestroyNotify:
    view->impl->win = None;
    view->impl->mapped = false;
    view->lastConfigure.style &= ~(PuglViewStyleFlags)PUGL_VIEW_STYLE_MAPPED;
    break;
  case ConfigureNotify:
    event = getCurrentConfiguration(view, &xevent);
    if (!event.type) {
      break;
    }
    event.configure.width  = (PuglSpan)xevent.xconfigure.width;
    event.configure.height = (PuglSpan)xevent.xconfigure.height;
    if (view->parent) {
      // Use window position relative to parent
      event.configure.x = (PuglCoord)xevent.xconfigure.x;
      event.configure.y = (PuglCoord)xevent.xconfigure.y;
    } else {
      // Get window position relative to the root
      Display* const display = view->world->impl->display;
      const Window   win     = view->impl->win;
      const Window   root    = RootWindow(display, view->impl->screen);
      int            x       = 0;
      int            y       = 0;
      Window         ignored = 0;
      if (XTranslateCoordinates(display, win, root, 0, 0, &x, &y, &ignored)) {
        event.configure.x = (PuglCoord)x;
        event.configure.y = (PuglCoord)y;
      }
    }
    break;
  case Expose:
    event.type          = PUGL_EXPOSE;
    event.expose.x      = (PuglCoord)xevent.xexpose.x;
    event.expose.y      = (PuglCoord)xevent.xexpose.y;
    event.expose.width  = (PuglSpan)xevent.xexpose.width;
    event.expose.height = (PuglSpan)xevent.xexpose.height;
    break;
  case MotionNotify:
    event.type         = PUGL_MOTION;
    event.motion.time  = (double)xevent.xmotion.time / 1e3;
    event.motion.x     = xevent.xmotion.x;
    event.motion.y     = xevent.xmotion.y;
    event.motion.xRoot = xevent.xmotion.x_root;
    event.motion.yRoot = xevent.xmotion.y_root;
    event.motion.state = translateModifiers(xevent.xmotion.state);
    if (xevent.xmotion.is_hint == NotifyHint) {
      event.motion.flags |= PUGL_IS_HINT;
    }
    break;
  case ButtonPress:
  case ButtonRelease:
    if (xevent.type == ButtonPress && xevent.xbutton.button >= 4 &&
        xevent.xbutton.button <= 7) {
      event.type         = PUGL_SCROLL;
      event.scroll.time  = (double)xevent.xbutton.time / 1e3;
      event.scroll.x     = xevent.xbutton.x;
      event.scroll.y     = xevent.xbutton.y;
      event.scroll.xRoot = xevent.xbutton.x_root;
      event.scroll.yRoot = xevent.xbutton.y_root;
      event.scroll.state = translateModifiers(xevent.xbutton.state);
      event.scroll.dx    = 0.0;
      event.scroll.dy    = 0.0;
      // The initializer of a union only has to clear its first member.
      event.scroll.precise = false;
      event.scroll.pixelX  = 0.0;
      event.scroll.pixelY  = 0.0;
      switch (xevent.xbutton.button) {
      case 4:
        event.scroll.dy        = 1.0;
        event.scroll.direction = PUGL_SCROLL_UP;
        break;
      case 5:
        event.scroll.dy        = -1.0;
        event.scroll.direction = PUGL_SCROLL_DOWN;
        break;
      case 6:
        event.scroll.dx        = -1.0;
        event.scroll.direction = PUGL_SCROLL_LEFT;
        break;
      case 7:
        event.scroll.dx        = 1.0;
        event.scroll.direction = PUGL_SCROLL_RIGHT;
        break;
      }
    } else if (xevent.xbutton.button < 4 || xevent.xbutton.button > 7) {
      event.button.type   = ((xevent.type == ButtonPress) ? PUGL_BUTTON_PRESS
                                                          : PUGL_BUTTON_RELEASE);
      event.button.time   = (double)xevent.xbutton.time / 1e3;
      event.button.x      = xevent.xbutton.x;
      event.button.y      = xevent.xbutton.y;
      event.button.xRoot  = xevent.xbutton.x_root;
      event.button.yRoot  = xevent.xbutton.y_root;
      event.button.state  = translateModifiers(xevent.xbutton.state);
      event.button.button = xevent.xbutton.button - 1;
      event.button.serial = 0U;
      if (event.button.button == 1) {
        event.button.button = 2;
      } else if (event.button.button == 2) {
        event.button.button = 1;
      } else if (event.button.button >= 7) {
        event.button.button -= 4;
      }
    }
    break;
  case KeyPress:
  case KeyRelease:
    event.type =
      ((xevent.type == KeyPress) ? PUGL_KEY_PRESS : PUGL_KEY_RELEASE);
    event.key.time  = (double)xevent.xkey.time / 1e3;
    event.key.x     = xevent.xkey.x;
    event.key.y     = xevent.xkey.y;
    event.key.xRoot = xevent.xkey.x_root;
    event.key.yRoot = xevent.xkey.y_root;
    event.key.state = translateModifiers(xevent.xkey.state);
    translateKey(view, &xevent, &event, text, capacity, longText);
    break;
  case EnterNotify:
  case LeaveNotify:
    event.type =
      ((xevent.type == EnterNotify) ? PUGL_POINTER_IN : PUGL_POINTER_OUT);
    event.crossing.time  = (double)xevent.xcrossing.time / 1e3;
    event.crossing.x     = xevent.xcrossing.x;
    event.crossing.y     = xevent.xcrossing.y;
    event.crossing.xRoot = xevent.xcrossing.x_root;
    event.crossing.yRoot = xevent.xcrossing.y_root;
    event.crossing.state = translateModifiers(xevent.xcrossing.state);
    event.crossing.mode  = PUGL_CROSSING_NORMAL;
    if (xevent.xcrossing.mode == NotifyGrab) {
      event.crossing.mode = PUGL_CROSSING_GRAB;
    } else if (xevent.xcrossing.mode == NotifyUngrab) {
      event.crossing.mode = PUGL_CROSSING_UNGRAB;
    }
    break;

  case FocusIn:
  case FocusOut:
    event.type = (xevent.type == FocusIn) ? PUGL_FOCUS_IN : PUGL_FOCUS_OUT;
    event.focus.mode = PUGL_CROSSING_NORMAL;
    if (xevent.xfocus.mode == NotifyGrab) {
      event.focus.mode = PUGL_CROSSING_GRAB;
    } else if (xevent.xfocus.mode == NotifyUngrab) {
      event.focus.mode = PUGL_CROSSING_UNGRAB;
    }
    break;

  default:
    break;
  }

  return event;
}

/// Return the child of the root that `window` sits under, which is the window
/// manager's frame where there is one, or None if the window is gone
static Window
getX11TopLevel(Display* const display, Window window)
{
  for (;;) {
    Window       root     = None;
    Window       parent   = None;
    Window*      children = NULL;
    unsigned int count    = 0U;
    if (!XQueryTree(display, window, &root, &parent, &children, &count)) {
      return None;
    }

    if (children) {
      XFree(children);
    }

    if (parent == None || parent == root) {
      return window;
    }

    window = parent;
  }
}

static bool
focusIsInTopLevelOf(Display* const display, const Window window)
{
  Window focus  = None;
  int    revert = RevertToNone;
  XGetInputFocus(display, &focus, &revert);
  if (focus == None || focus == PointerRoot) {
    return false;
  }

  const Window topLevel = getX11TopLevel(display, window);
  return topLevel != None && getX11TopLevel(display, focus) == topLevel;
}

PuglStatus
puglGrabFocus(PuglView* const view)
{
  PuglInternals* const impl    = view->impl;
  Display* const       display = view->world->impl->display;
  XWindowAttributes    attrs   = PUGL_INIT_STRUCT;

  if (!impl->win) {
    return PUGL_UNKNOWN_ERROR;
  }

  // The host can unmap or destroy our window from its own connection at any
  // moment, between the checks below and the request too
  PuglX11ErrorTrap trap;
  puglX11BeginErrorTrap(&trap, display);

  PuglStatus st = PUGL_SUCCESS;
  if (!XGetWindowAttributes(display, impl->win, &attrs)) {
    st = PUGL_UNKNOWN_ERROR;
  } else if (attrs.map_state != IsViewable) {
    st = PUGL_FAILURE;
  } else if (view->parent && !focusIsInTopLevelOf(display, impl->win)) {
    // An embedded view only takes the keyboard from its own host window. A
    // host may ask for it after the user has moved to another application
    // (Ardour's VST3 UI asks on every key press it is handed, keys the view
    // forwards back to it included), and taking it then steals the focus.
    st = PUGL_FAILURE;
  } else {
    // Embedded, our window goes away with the host's (closing a plugin window
    // withdraws the host's top level), and RevertToParent only reverts one
    // level before becoming RevertToNone, which leaves no window with the
    // keyboard. Reverting to the pointer root keeps the keyboard working until
    // the window manager focuses another window.
    XSetInputFocus(display,
                   impl->win,
                   view->parent ? RevertToPointerRoot : RevertToNone,
                   CurrentTime);
  }

  if (puglX11EndErrorTrap(&trap) && !st) {
    st = PUGL_FAILURE;
  }

  return st;
}

bool
puglHasFocus(const PuglView* const view)
{
  int    revertTo      = 0;
  Window focusedWindow = 0;
  XGetInputFocus(view->world->impl->display, &focusedWindow, &revertTo);
  return focusedWindow == view->impl->win;
}

PuglStatus
puglStartTimer(PuglView* const view, const uintptr_t id, const double timeout)
{
#if USE_XSYNC
  if (view->world->impl->syncSupported) {
    XSyncValue value;
    XSyncIntToValue(&value, (int)(timeout * 1000.0));

    PuglWorldInternals*  w       = view->world->impl;
    Display* const       display = w->display;
    const XSyncCounter   counter = w->serverTimeCounter;
    const XSyncTestType  type    = XSyncPositiveTransition;
    const XSyncTrigger   trigger = {counter, XSyncRelative, value, type};
    XSyncAlarmAttributes attr    = {trigger, value, True, XSyncAlarmActive};
    const XSyncAlarm     alarm   = XSyncCreateAlarm(display, 0x17, &attr);
    const PuglTimer      timer   = {alarm, view, id};

    if (alarm != None) {
      for (size_t i = 0; i < w->numTimers; ++i) {
        if (w->timers[i].view == view && w->timers[i].id == id) {
          // Replace existing timer
          XSyncDestroyAlarm(w->display, w->timers[i].alarm);
          w->timers[i] = timer;
          return PUGL_SUCCESS;
        }
      }

      // Add new timer
      const size_t     size      = ++w->numTimers * sizeof(timer);
      PuglTimer* const newTimers = (PuglTimer*)realloc(w->timers, size);
      if (newTimers) {
        w->timers                   = newTimers;
        w->timers[w->numTimers - 1] = timer;
        return PUGL_SUCCESS;
      }
    }
  }
#else
  (void)view;
  (void)id;
  (void)timeout;
#endif

  return PUGL_FAILURE;
}

PuglStatus
puglStopTimer(PuglView* const view, const uintptr_t id)
{
#if USE_XSYNC
  PuglWorldInternals* w = view->world->impl;

  for (size_t i = 0; i < w->numTimers; ++i) {
    if (w->timers[i].view == view && w->timers[i].id == id) {
      XSyncDestroyAlarm(w->display, w->timers[i].alarm);

      if (i != w->numTimers - 1) {
        memmove(w->timers + i,
                w->timers + i + 1,
                sizeof(PuglTimer) * (w->numTimers - i - 1));
      }

      memset(&w->timers[w->numTimers - 1], 0, sizeof(PuglTimer));

      --w->numTimers;
      return PUGL_SUCCESS;
    }
  }
#else
  (void)view;
  (void)id;
#endif

  return PUGL_FAILURE;
}

static PuglStatus
eventToX(PuglView* const view, const PuglEvent* const event, XEvent* const out)
{
  memset(out, 0, sizeof(XEvent));
  out->xany.serial     = 0;
  out->xany.send_event = True;
  out->xany.display    = view->world->impl->display;
  out->xany.window     = view->impl->win;

  if (event->type == PUGL_EXPOSE) {
    const double x = event->expose.x;
    const double y = event->expose.y;
    const double w = event->expose.x + event->expose.width - x;
    const double h = event->expose.y + event->expose.height - y;

    out->xexpose.type   = Expose;
    out->xexpose.x      = (int)x;
    out->xexpose.y      = (int)y;
    out->xexpose.width  = (int)w;
    out->xexpose.height = (int)h;
    return PUGL_SUCCESS;
  }

  if (event->type == PUGL_CLIENT) {
    out->xclient.type         = ClientMessage;
    out->xclient.message_type = view->world->impl->atoms.PUGL_CLIENT_MSG;
    out->xclient.format       = 32;
    out->xclient.data.l[0]    = (long)event->client.data1;
    out->xclient.data.l[1]    = (long)event->client.data2;
    return PUGL_SUCCESS;
  }

  return PUGL_FAILURE;
}

PuglStatus
puglSendEvent(PuglView* const view, const PuglEvent* const event)
{
  PuglInternals* const impl    = view->impl;
  Display* const       display = view->world->impl->display;
  XEvent               xev     = PUGL_INIT_STRUCT;
  if (!impl->win || view->world->state == PUGL_WORLD_EXPOSING) {
    return PUGL_FAILURE;
  }

  if (event->type == PUGL_CLOSE) {
    xev.xclient.type         = ClientMessage;
    xev.xclient.serial       = 0;
    xev.xclient.send_event   = True;
    xev.xclient.display      = display;
    xev.xclient.window       = impl->win;
    xev.xclient.message_type = view->world->impl->atoms.NET_CLOSE_WINDOW;
    xev.xclient.format       = 32;
    xev.xclient.data.l[0]    = CurrentTime;
    xev.xclient.data.l[1]    = 1;

    return puglX11Status(
      XSendEvent(display,
                 RootWindow(display, impl->screen),
                 False,
                 SubstructureNotifyMask | SubstructureRedirectMask,
                 &xev));
  }

  if (!eventToX(view, event, &xev)) {
    return puglX11Status(XSendEvent(display, impl->win, False, 0, &xev));
  }

  return PUGL_UNSUPPORTED;
}

static void
mergeExposeEvents(PuglExposeEvent* const dst, const PuglExposeEvent* const src)
{
  if (!dst->type) {
    if (src->width && src->height) {
      *dst = *src;
    }
  } else {
    const int dst_r = dst->x + dst->width;
    const int src_r = src->x + src->width;
    const int max_x = MAX(dst_r, src_r);
    const int dst_b = dst->y + dst->height;
    const int src_b = src->y + src->height;
    const int max_y = MAX(dst_b, src_b);

    dst->x      = (PuglCoord)MIN(dst->x, src->x);
    dst->y      = (PuglCoord)MIN(dst->y, src->y);
    dst->width  = (PuglSpan)(max_x - dst->x);
    dst->height = (PuglSpan)(max_y - dst->y);
  }
}

static PuglStatus
retrieveSelection(const PuglWorld* const world,
                  PuglView* const        view,
                  const Atom             property,
                  const Atom             type,
                  PuglBlob* const        result)
{
  uint8_t*      value          = NULL;
  Atom          actualType     = 0U;
  int           actualFormat   = 0;
  unsigned long actualNumItems = 0U;
  unsigned long bytesAfter     = 0U;

  if (XGetWindowProperty(world->impl->display,
                         view->impl->win,
                         property,
                         0,
                         0x1FFFFFFF,
                         False,
                         type,
                         &actualType,
                         &actualFormat,
                         &actualNumItems,
                         &bytesAfter,
                         &value) != Success) {
    return PUGL_FAILURE;
  }

  if (value && actualFormat == 8 && bytesAfter == 0) {
    puglSetBlob(result, value, actualNumItems);
  }

  XFree(value);
  return PUGL_SUCCESS;
}

static PuglStatus
handleSelectionNotify(const PuglWorld* const       world,
                      PuglView* const              view,
                      const XSelectionEvent* const event)
{
  const PuglX11Atoms* const atoms = &world->impl->atoms;

  Display* const          display   = view->world->impl->display;
  const Atom              selection = event->selection;
  PuglX11Clipboard* const board     = getX11SelectionClipboard(view, selection);
  PuglEvent               puglEvent = {{PUGL_NOTHING, 0U}};

  if (event->target == atoms->TARGETS) {
    // Notification of available datatypes
    unsigned long numFormats = 0;
    Atom*         formats    = NULL;
    if (!getAtomProperty(
          view, event->requestor, event->property, &numFormats, &formats) &&
        !setClipboardFormats(view, board, numFormats, formats)) {
      const PuglDataOfferEvent offer = {
        PUGL_DATA_OFFER, 0U, (double)event->time / 1e3};

      puglEvent.offer            = offer;
      board->acceptedFormatIndex = UINT32_MAX;
      board->acceptedFormat      = None;

      XFree(formats);
    }

  } else if (event->selection == atoms->CLIPBOARD &&
             event->property == XA_PRIMARY &&
             board->acceptedFormatIndex < board->numFormats) {
    // Notification of data from the clipboard
    if (!retrieveSelection(
          world, view, event->property, event->target, &board->data)) {
      board->source = XGetSelectionOwner(display, board->selection);

      const PuglDataEvent data = {
        PUGL_DATA, 0U, (double)event->time / 1e3, board->acceptedFormatIndex};

      puglEvent.data = data;
    }
  }

  return puglDispatchEvent(view, &puglEvent);
}

static PuglStatus
handleSelectionRequest(const PuglWorld* const              world,
                       PuglView* const                     view,
                       const XSelectionRequestEvent* const request)
{
  Display* const            display = world->impl->display;
  const PuglX11Atoms* const atoms   = &world->impl->atoms;

  PuglX11Clipboard* const board =
    getX11SelectionClipboard(view, request->selection);

  if (!board) {
    return PUGL_UNKNOWN_ERROR;
  }

  if (request->target == atoms->TARGETS) {
    XChangeProperty(world->impl->display,
                    request->requestor,
                    request->property,
                    XA_ATOM,
                    32,
                    PropModeReplace,
                    (const uint8_t*)board->formats,
                    (int)board->numFormats);
  } else {
    XChangeProperty(world->impl->display,
                    request->requestor,
                    request->property,
                    request->target,
                    8,
                    PropModeReplace,
                    (const uint8_t*)board->data.data,
                    (int)board->data.len);
  }

  XSelectionEvent note = {SelectionNotify,
                          request->serial,
                          False,
                          display,
                          request->requestor,
                          request->selection,
                          request->target,
                          request->property,
                          request->time};

  return puglX11Status(
    XSendEvent(world->impl->display, note.requestor, True, 0, (XEvent*)&note));
}

/// Flush pending configure and expose events for all views
PUGL_WARN_UNUSED_RESULT static PuglStatus
flushExposures(PuglWorld* const world)
{
  PuglStatus st0 = PUGL_SUCCESS;
  PuglStatus st1 = PUGL_SUCCESS;

  // Send update events so the application can trigger redraws
  for (size_t i = 0; i < world->numViews; ++i) {
    if (puglGetVisible(world->views[i])) {
      puglDispatchSimpleEvent(world->views[i], PUGL_UPDATE);
    }
  }

  // Expose any dirty views
  world->state = PUGL_WORLD_EXPOSING;
  for (size_t i = 0; i < world->numViews; ++i) {
    PuglView* const view = world->views[i];

    if (puglGetVisible(view)) {
      const PuglEvent expose = view->impl->pendingExpose;
      if (expose.type && !(st0 = view->backend->enter(view, &expose.expose))) {
        st0 = view->eventFunc(view, &expose);
        st1 = view->backend->leave(view, &expose.expose);
        view->impl->pendingExpose.type = PUGL_NOTHING;
      }
    }
  }

  return st0 ? st0 : st1;
}

static bool
handleTimerEvent(PuglWorld* const world, const XEvent xevent)
{
#if USE_XSYNC
  if (xevent.type == world->impl->syncEventBase + XSyncAlarmNotify) {
    const XSyncAlarmNotifyEvent* const notify =
      ((const XSyncAlarmNotifyEvent*)&xevent);

    for (size_t i = 0; i < world->impl->numTimers; ++i) {
      if (world->impl->timers[i].alarm == notify->alarm) {
        PuglEvent event = {{PUGL_TIMER, 0U}};
        event.timer.id  = world->impl->timers[i].id;
        puglDispatchEvent(world->impl->timers[i].view, &event);
      }
    }

    return true;
  }
#else
  (void)world;
  (void)xevent;
#endif

  return false;
}

static void
handleX11DisplayEvent(PuglWorldInternals* const impl, XEvent* const event)
{
#ifdef HAVE_XRANDR
  const bool randrEvent = impl->randrEventBase >= 0 &&
    (event->type == impl->randrEventBase + RRScreenChangeNotify ||
     (puglX11HasRandRVersion(impl, 2) && event->type == impl->randrEventBase + RRNotify));
  if (randrEvent) {
    XRRUpdateConfiguration(event);
    ++impl->displayRevision;
    return;
  }
#endif

  if (event->type != ConfigureNotify && event->type != PropertyNotify) {
    return;
  }

  Display* const display = impl->display;
  const Window   root    = DefaultRootWindow(display);

  if (event->type == ConfigureNotify && event->xconfigure.window == root) {
#ifdef HAVE_XRANDR
    XRRUpdateConfiguration(event);
#endif
    ++impl->displayRevision;
  } else if (event->type == PropertyNotify) {
    const XPropertyEvent* const property = &event->xproperty;
    if (property->window == root &&
        (property->atom == impl->atoms.NET_WORKAREA || property->atom == impl->atoms.NET_CURRENT_DESKTOP)) {
      ++impl->displayRevision;
    } else if (property->window == RootWindow(display, 0) && property->atom == XA_RESOURCE_MANAGER) {
      Atom          type       = None;
      int           format     = 0;
      unsigned long count      = 0U;
      unsigned long bytesAfter = 0U;
      uint8_t*      resources  = NULL;
      if (XGetWindowProperty(display, property->window, XA_RESOURCE_MANAGER, 0, LONG_MAX, False,
                             XA_STRING, &type, &format, &count, &bytesAfter, &resources) == Success) {
        const double scale = puglX11ScaleFromResources(type == XA_STRING && format == 8
                                                      ? (const char*)resources : NULL);
        if (impl->scaleFactor != scale) {
          impl->scaleFactor = scale;
          ++impl->displayRevision;
        }
      }
      XFree(resources);
    }
  }
}

static PuglStatus
dispatchX11Events(PuglWorld* const world)
{
  PuglStatus st = PUGL_SUCCESS;

  // Let the deadlines of file drops fall due, whether or not events came
  puglX11DropTick(world);

  // Flush output to the server once at the start
  Display* display = world->impl->display;
  XFlush(display);

  // Process all queued events (without further flushing)
  while (XEventsQueued(display, QueuedAfterReading) > 0) {
    XEvent xevent;
    XNextEvent(display, &xevent);

    handleX11DisplayEvent(world->impl, &xevent);

    // XIM servers also send protocol messages which are not key events.
    if (xevent.type != KeyPress && xevent.type != KeyRelease && XFilterEvent(&xevent, None)) {
      continue;
    }

    if (handleTimerEvent(world, xevent)) {
      continue;
    }

    // Before findView: a drag's source window is not one of ours
    if (puglX11DropFilter(world, &xevent)) {
      continue;
    }

    // KeymapNotify follows each of these, without a window: the keys may have changed while others had the focus
    if (xevent.type == FocusIn) {
      world->impl->keymapMode = xevent.xfocus.mode;
    } else if (xevent.type == EnterNotify) {
      world->impl->keymapMode = xevent.xcrossing.mode;
    } else if (xevent.type == KeymapNotify) {
      // One that a client sends says nothing about the keyboard, as with the keys it sends.
      if (!xevent.xkeymap.send_event) {
        updateHeldKeys(world->impl, &xevent.xkeymap);
      }
      continue;
    }

    PuglView* const view = findView(world, xevent.xany.window);
    if (!view) {
      continue;
    }

    // Handle special events
    if (xevent.type == KeyRelease && isRepeatRelease(world->impl, &xevent.xkey)) {
      world->impl->repeatedKey = xevent.xkey.keycode;
      continue;
    } else if (xevent.type == SelectionClear) {
      PuglX11Clipboard* const board =
        getX11SelectionClipboard(view, xevent.xselectionclear.selection);
      if (board) {
        clearX11Clipboard(board);
      }
    } else if (xevent.type == SelectionNotify) {
      st = handleSelectionNotify(world, view, &xevent.xselection);
    } else if (xevent.type == SelectionRequest) {
      st = handleSelectionRequest(world, view, &xevent.xselectionrequest);
    }

    if (st) {
      break;
    }

    // Translate X11 event to Pugl event
    char text[64] = PUGL_INIT_STRUCT;
    char* longText = NULL;
    const uint32_t inputGeneration = view->textInputGeneration;
    const bool textInputEnabled = view->textInputEnabled;
    const PuglEvent event = translateEvent(view, xevent, text, (int)sizeof(text) - 1, &longText);

    switch (event.type) {
    case PUGL_EXPOSE:
      // Expand expose event to be dispatched after loop
      mergeExposeEvents(&view->impl->pendingExpose.expose, &event.expose);
      break;
    case PUGL_FOCUS_IN:
      // Set the input context focus, then let the application know as well
      view->impl->xicFocused = true;
      if (view->impl->xic) {
        XSetICFocus(view->impl->xic);
      }
      st = puglDispatchEvent(view, &event);
      break;
    case PUGL_FOCUS_OUT:
      // Unset the input context focus, then let the application know as well
      view->impl->xicFocused = false;
      if (view->impl->xic) {
        if (view->textInputEnabled && event.focus.mode == PUGL_CROSSING_NORMAL) {
#ifdef X_HAVE_UTF8_STRING
          char* const discarded = Xutf8ResetIC(view->impl->xic);
#else
          char* const discarded = XmbResetIC(view->impl->xic);
#endif
          if (discarded) {
            XFree(discarded);
          }
        }
        XUnsetICFocus(view->impl->xic);
      }
      st = puglDispatchEvent(view, &event);
      break;
    default:
      // Dispatch event to application immediately
      st = puglDispatchEvent(view, &event);
      break;
    }

    const char* const commit = longText ? longText : text;
    if (!st && textInputEnabled && commit[0] && findView(world, xevent.xany.window) == view &&
        inputGeneration == view->textInputGeneration) {
      PuglEvent input = PUGL_INIT_STRUCT;
      input.textInput.type = PUGL_TEXT_COMMIT;
      input.textInput.utf8 = commit;
      input.textInput.cursorBegin = input.textInput.cursorEnd = -1;
      st = puglDispatchEvent(view, &input);
    }
    free(longText);
  }

  return st;
}

PuglStatus
puglUpdate(PuglWorld* const world, const double timeout)
{
  const double         startTime  = puglGetTime(world);
  const PuglWorldState startState = world->state;
  PuglStatus           st0        = PUGL_SUCCESS;
  PuglStatus           st1        = PUGL_SUCCESS;

  if (startState == PUGL_WORLD_IDLE) {
    world->state = PUGL_WORLD_UPDATING;
  } else if (startState != PUGL_WORLD_RECURSING) {
    return PUGL_BAD_CALL;
  }

  // Reading events reads the errors of earlier requests too, and drawing makes
  // more, see PuglX11ErrorTrap
  PuglX11ErrorTrap trap;
  puglX11BeginErrorTrap(&trap, world->impl->display);

  bool woken = false;
  if (timeout < 0.0) {
    if (!(st0 = pollX11Socket(world, timeout, &woken))) {
      st0 = dispatchX11Events(world);
    }
  } else if (timeout <= 0.001) {
    puglDrainWakePipe(world->impl->wakeFds[0]);
    st0 = dispatchX11Events(world);
  } else {
    const double endTime = startTime + timeout - 0.001;
    double       t       = startTime;
    while (!st0 && !woken && t < endTime) {
      if (!(st0 = pollX11Socket(world, endTime - t, &woken))) {
        st0 = dispatchX11Events(world);
      }

      t = puglGetTime(world);
    }
  }

  st1 = flushExposures(world);
  puglX11EndErrorTrap(&trap);
  world->state = startState;
  return st0 ? st0 : st1;
}

double
puglGetTime(const PuglWorld* const world)
{
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts)) {
    return 0.0;
  }

  return ((double)ts.tv_sec + (double)ts.tv_nsec / 1000000000.0) -
         world->startTime;
}

PuglStatus
puglObscureView(PuglView* const view)
{
  return puglObscureRegion(
    view, 0, 0, view->lastConfigure.width, view->lastConfigure.height);
}

PuglStatus
puglObscureRegion(PuglView* const view,
                  const int       x,
                  const int       y,
                  const unsigned  width,
                  const unsigned  height)
{
  if (!puglIsValidPosition(x, y) || !puglIsValidSize(width, height)) {
    return PUGL_BAD_PARAMETER;
  }

  const PuglCoord cx = MAX((PuglCoord)0, (PuglCoord)x);
  const PuglCoord cy = MAX((PuglCoord)0, (PuglCoord)y);
  const PuglSpan  cw = MIN(view->lastConfigure.width, (PuglSpan)width);
  const PuglSpan  ch = MIN(view->lastConfigure.height, (PuglSpan)height);

  const PuglExposeEvent event = {PUGL_EXPOSE, 0U, cx, cy, cw, ch};

  PuglStatus st = PUGL_SUCCESS;
  if (view->world->state == PUGL_WORLD_UPDATING) {
    // Currently dispatching events, add/expand expose for the loop end
    mergeExposeEvents(&view->impl->pendingExpose.expose, &event);
  } else if (view->world->state == PUGL_WORLD_EXPOSING) {
    st = PUGL_BAD_CALL;
  } else if (view->impl->win) {
    // Not dispatching events, send an X expose so we wake up next time
    PuglEvent exposeEvent = {{PUGL_EXPOSE, 0U}};
    exposeEvent.expose    = event;
    st                    = puglSendEvent(view, &exposeEvent);
  }
  return st;
}

PuglNativeView
puglGetNativeView(const PuglView* const view)
{
  return (PuglNativeView)view->impl->win;
}

PuglStatus
puglApplyViewString(PuglView* const      view,
                    const PuglStringHint key,
                    const char* const    value)
{
  Display* const      display = view->world->impl->display;
  const PuglX11Atoms* atoms   = &view->world->impl->atoms;

  if (!view->impl->win) {
    return PUGL_SUCCESS;
  }

  switch (key) {
  case PUGL_APPLICATION_NAME:
  case PUGL_CLASS_NAME:
    break;

  case PUGL_WINDOW_TITLE:
    if (value) {
      XStoreName(display, view->impl->win, value);
      XChangeProperty(display,
                      view->impl->win,
                      atoms->NET_WM_NAME,
                      atoms->UTF8_STRING,
                      8,
                      PropModeReplace,
                      (const uint8_t*)value,
                      (int)strlen(value));
    }
    break;
  }

  return PUGL_SUCCESS;
}

double
puglGetScaleFactor(const PuglView* const view)
{
  return view->world->impl->scaleFactor;
}

PuglStatus
puglSetWindowPosition(PuglView* const view, const int x, const int y)
{
  return !view->impl->win
           ? PUGL_SUCCESS
           : puglX11Status(XMoveWindow(view->world->impl->display,
                                        view->impl->win,
                                        (int)(x - view->impl->frameExtentLeft),
                                        (int)(y - view->impl->frameExtentTop)));
}

PuglStatus
puglSetWindowSize(PuglView* const view,
                  const unsigned  width,
                  const unsigned  height)
{
  return puglX11Status(
    XResizeWindow(view->world->impl->display, view->impl->win, width, height));
}

PuglStatus
puglSetTransientParent(PuglView* const view, const PuglNativeView parent)
{
  Display* display = view->world->impl->display;

  if (view->parent) {
    return PUGL_FAILURE;
  }

  view->transientParent = parent;

  if (view->impl->win && view->transientParent) {
    XSetTransientForHint(
      display, view->impl->win, (Window)view->transientParent);
  }

  return PUGL_SUCCESS;
}

const void*
puglGetClipboard(PuglView* const view,
                 const uint32_t  typeIndex,
                 size_t* const   len)
{
  Display* const          display = view->world->impl->display;
  PuglX11Clipboard* const board   = &view->impl->clipboard;

  if (typeIndex != board->acceptedFormatIndex) {
    return NULL;
  }

  const Window owner = XGetSelectionOwner(display, board->selection);
  if (!owner || owner != board->source) {
    *len = 0;
    return NULL;
  }

  *len = board->data.len;
  return board->data.data;
}

PuglStatus
puglAcceptOffer(PuglView* const                 view,
                const PuglDataOfferEvent* const offer,
                const uint32_t                  typeIndex)
{
  (void)offer;

  PuglInternals* const    impl    = view->impl;
  Display* const          display = view->world->impl->display;
  PuglX11Clipboard* const board   = &view->impl->clipboard;

  board->acceptedFormatIndex = typeIndex;
  board->acceptedFormat      = board->formats[typeIndex];

  // Request the data in the specified type from the general clipboard
  XConvertSelection(display,
                    board->selection,
                    board->acceptedFormat,
                    board->property,
                    impl->win,
                    CurrentTime);

  return PUGL_SUCCESS;
}

PuglStatus
puglPaste(PuglView* const view)
{
  Display* const          display = view->world->impl->display;
  const PuglX11Atoms*     atoms   = &view->world->impl->atoms;
  const PuglX11Clipboard* board   = &view->impl->clipboard;

  // Request a SelectionNotify for TARGETS (available datatypes)
  XConvertSelection(display,
                    board->selection,
                    atoms->TARGETS,
                    board->property,
                    view->impl->win,
                    CurrentTime);

  return PUGL_SUCCESS;
}

uint32_t
puglGetNumClipboardTypes(const PuglView* const view)
{
  return (uint32_t)view->impl->clipboard.numFormats;
}

const char*
puglGetClipboardType(const PuglView* const view, const uint32_t typeIndex)
{
  const PuglX11Clipboard* const board = &view->impl->clipboard;

  return typeIndex < board->numFormats ? board->formatStrings[typeIndex] : NULL;
}

PuglStatus
puglSetClipboard(PuglView* const   view,
                 const char* const type,
                 const void* const data,
                 const size_t      len)
{
  PuglInternals* const    impl    = view->impl;
  Display* const          display = view->world->impl->display;
  PuglX11Clipboard* const board   = &view->impl->clipboard;
  PuglStatus              st      = puglSetBlob(&board->data, data, len);

  if (!st) {
    const Atom format = {XInternAtom(display, type, 0)};

    st = setClipboardFormats(view, board, 1, &format);
    XSetSelectionOwner(display, board->selection, impl->win, CurrentTime);

    board->source = impl->win;
  }

  return st;
}

PuglStatus
puglSetCursor(PuglView* const view, const PuglCursor cursor)
{
  PuglInternals* const impl = view->impl;
  if ((unsigned)cursor >= PUGL_NUM_CURSORS) {
    return PUGL_BAD_PARAMETER;
  }

  if (!impl->win || impl->cursor == cursor) {
    return PUGL_SUCCESS;
  }

  PuglStatus status = PUGL_FAILURE;
  if (cursor == PUGL_CURSOR_NONE) {
    status = defineEmptyCursor(view);
  } else {
#if USE_XCURSOR
    status = defineCursorName(view, cursorNames[(unsigned)cursor]);
#endif
    if (status) {
      status = defineFallbackCursor(view, cursor);
    }
  }
  if (!status) {
    impl->cursor = cursor;
  }
  return status;
}

// Semi-public platform API used by backends

PuglStatus
puglX11Configure(PuglView* view)
{
  PuglInternals* const impl    = view->impl;
  Display* const       display = view->world->impl->display;
  XVisualInfo          pat     = PUGL_INIT_STRUCT;
  int                  n       = 0;

  pat.screen = impl->screen;
  if (!(impl->vi = XGetVisualInfo(display, VisualScreenMask, &pat, &n))) {
    return PUGL_BAD_CONFIGURATION;
  }

  view->hints[PUGL_RED_BITS]   = impl->vi->bits_per_rgb;
  view->hints[PUGL_GREEN_BITS] = impl->vi->bits_per_rgb;
  view->hints[PUGL_BLUE_BITS]  = impl->vi->bits_per_rgb;
  view->hints[PUGL_ALPHA_BITS] = 0;

  return PUGL_SUCCESS;
}
