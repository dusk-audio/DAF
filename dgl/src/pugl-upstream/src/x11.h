// Copyright 2012-2022 David Robillard <d@drobilla.net>
// SPDX-License-Identifier: ISC

#ifndef PUGL_SRC_X11_H
#define PUGL_SRC_X11_H

#include "attributes.h"
#include "types.h"

#include <pugl/attributes.h>
#include <pugl/pugl.h>

#include <X11/X.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
  Atom CLIPBOARD;
  Atom UTF8_STRING;
  Atom WM_CLIENT_MACHINE;
  Atom WM_PROTOCOLS;
  Atom WM_DELETE_WINDOW;
  Atom WM_STATE;
  Atom PUGL_CLIENT_MSG;
  Atom NET_ACTIVE_WINDOW;
  Atom NET_CLOSE_WINDOW;
  Atom NET_CURRENT_DESKTOP;
  Atom NET_FRAME_EXTENTS;
  Atom NET_WORKAREA;
  Atom NET_WM_NAME;
  Atom NET_WM_PID;
  Atom NET_WM_PING;
  Atom NET_WM_STATE;
  Atom NET_WM_STATE_ABOVE;
  Atom NET_WM_STATE_BELOW;
  Atom NET_WM_STATE_DEMANDS_ATTENTION;
  Atom NET_WM_STATE_FULLSCREEN;
  Atom NET_WM_STATE_HIDDEN;
  Atom NET_WM_STATE_MAXIMIZED_HORZ;
  Atom NET_WM_STATE_MAXIMIZED_VERT;
  Atom NET_WM_STATE_MODAL;
  Atom NET_WM_WINDOW_TYPE;
  Atom NET_WM_WINDOW_TYPE_DIALOG;
  Atom NET_WM_WINDOW_TYPE_NORMAL;
  Atom NET_WM_WINDOW_TYPE_UTILITY;
  Atom TARGETS;
  Atom text_uri_list;
} PuglX11Atoms;

// Receiving file drops, a DGL extension in FileDropX11.hpp, which DGL's unity build includes after this
struct PuglX11DropWorld;
struct PuglX11DropTarget;

typedef struct {
  XID       alarm;
  PuglView* view;
  uintptr_t id;
} PuglTimer;

typedef struct {
  Atom          selection;
  Atom          property;
  Window        source;
  Atom*         formats;
  char**        formatStrings;
  unsigned long numFormats;
  uint32_t      acceptedFormatIndex;
  Atom          acceptedFormat;
  PuglBlob      data;
} PuglX11Clipboard;

/// A key event that an input method took, and can hand back
typedef struct {
  int          type;
  unsigned     keycode;
  Time         time;
  bool         repeat;
  bool         dispatched; ///< Whether the view had it all the same
} PuglX11FilteredKey;

struct PuglWorldInternalsImpl {
  Display*     display;
  int          wakeFds[2];
  PuglX11Atoms atoms;
  XIM          xim;
  bool         detectableRepeat; ///< Whether the server leaves out the releases of a key that is held
  char         heldKeys[32]; ///< A bit for each key that is down, as in XKeymapEvent
  int          keymapMode; ///< The mode of the FocusIn or EnterNotify that the next XKeymapEvent follows
  unsigned     repeatedKey; ///< The key code of the next press if its release was left out as a repeat, or zero
  PuglX11FilteredKey filteredKeys[256]; ///< The most recent ones, in no order. A slow input method can have many.
  unsigned     nextFilteredKey;
  double       scaleFactor;
  uint64_t     displayRevision;
#ifdef HAVE_XRANDR
  int          randrEventBase;
  int          randrMajor;
  int          randrMinor;
#endif
  PuglTimer*   timers;
  size_t       numTimers;
  XID          serverTimeCounter;
  int          syncEventBase;
  bool         syncSupported;
  struct PuglX11DropWorld* drop;
};

/// What paces a view's frame callbacks
typedef enum {
  PUGL_X11_FRAME_TIMER,       ///< The display's refresh rate, without a counter to follow
  PUGL_X11_FRAME_VIDEO_SYNC,  ///< GLX_SGI_video_sync's vertical retrace counter
  PUGL_X11_FRAME_SYNC_CONTROL ///< GLX_OML_sync_control's media stream counter
} PuglX11FrameClock;

struct PuglInternalsImpl {
  XVisualInfo*     vi;
  Window           win;
  XIC              xic;
  XFontSet         xicFont;
  bool             xicFocused;
  PuglSurface*     surface;
  PuglEvent        pendingExpose;
  PuglX11Clipboard clipboard;
  long             frameExtentLeft;
  long             frameExtentTop;
  int              screen;
  PuglCursor       cursor;
  bool             mapped;
  bool             iconified;
  PuglX11FrameClock frameClock;
  bool             frameRequested;
  bool             frameObscured;
  bool             frameViewable;
  bool             frameSequenceKnown;
  unsigned         frameFailures;
  int64_t          frameSequence;
  double           frameRate;
  double           frameProbeTime;
  double           frameDisplayProbeTime;
  unsigned long    iconifySerial;
  unsigned long    restoreSerial;
  struct PuglX11DropTarget* drop;
};

PUGL_WARN_UNUSED_RESULT PUGL_API PuglStatus
puglX11Configure(PuglView* view);

// Receiving file drops, see FileDropX11.hpp
static bool puglX11DropFilter(PuglWorld* world, const XEvent* event);
static void puglX11DropTick(PuglWorld* world);
static double puglX11DropDeadline(const PuglWorld* world);
static void puglX11DropDetach(PuglView* view);
static void puglX11DropFreeWorld(PuglWorld* world);

#endif // PUGL_SRC_X11_H
