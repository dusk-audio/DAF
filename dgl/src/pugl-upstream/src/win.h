// Copyright 2012-2022 David Robillard <d@drobilla.net>
// SPDX-License-Identifier: ISC

#ifndef PUGL_SRC_WIN_H
#define PUGL_SRC_WIN_H

#include "internal.h"

#include <pugl/pugl.h>

#include <windows.h>

#include <stdbool.h>

typedef PIXELFORMATDESCRIPTOR PuglWinPFD;

// DGL: the OLE target of a view that accepts file drops, see FileDropWin.hpp
struct PuglWinDropTarget;
struct PuglWinFrameClock;

struct PuglWorldInternalsImpl {
  double    timerFrequency;
  uint64_t  displayRevision;
  HWND      displayListener;
  HWND      wakeWindow;
  HANDLE    displayScaleEvent;
  HANDLE    displayScaleWait;
  HMODULE   displayScaleModule;
  DWORD_PTR displayScaleCookie;
  HCURSOR   handCursors[2];
  bool      (*quitRequest)(void*, bool);
  void*     quitRequestData;
  bool      canDeferQuit;
};

struct PuglInternalsImpl {
  PuglWinPFD      pfd;
  int             pfId;
  HWND            hwnd;
  HCURSOR         cursor;
  HWND            prevFocus; // outside window that last lost the focus to this view
  HDC             hdc;
  WINDOWPLACEMENT oldPlacement;
  PAINTSTRUCT     paint;
  PuglBlob        clipboard;
  PuglSurface*    surface;
  PuglWinDropTarget* drop; // DGL: null until the view first accepts file drops
  PuglWinFrameClock* frameClock;
  HICON           largeIcon; // DGL: the icons set on the window, which does not own them
  HICON           smallIcon;
  double          scaleFactor;
  PuglArea        dragSize; // DGL: the size set since the scale changed during a drag, or zero
  bool            dragScaled; // DGL: whether the scale has changed during the drag that goes on
  bool            dragSizing; // DGL: whether that drag, or the last one, moves an edge
  wchar_t         highSurrogate;
  bool            imeComposing;
  bool            imePreedit;
  bool            imeConsumedResult;
  bool            mapped;
  bool            flashing;
  bool            mouseTracked;
  bool            fullscreen;
  bool            changingStyle;
  bool            hostKeys[256]; // the keys an embedded view left to the host when they went down, by virtual-key code
  LPARAM          menuKeys[2]; // the releases of Space and Alt still to come after they opened the window's menu, or zero
};

PUGL_API PuglWinPFD
puglWinGetPixelFormatDescriptor(const PuglHints hints);

PUGL_WARN_UNUSED_RESULT PUGL_API PuglStatus
puglWinCreateWindow(PuglView* view, const char* title, HWND* hwnd, HDC* hdc);

PUGL_WARN_UNUSED_RESULT PUGL_API PuglStatus
puglWinConfigure(PuglView* view);

PUGL_WARN_UNUSED_RESULT PUGL_API PuglStatus
puglWinEnter(PuglView* view, const PuglExposeEvent* expose);

PUGL_WARN_UNUSED_RESULT PUGL_API PuglStatus
puglWinLeave(PuglView* view, const PuglExposeEvent* expose);

// DGL: defined in FileDropWin.hpp, which follows this backend. The first revokes and frees the view's drop
// target before its window goes; the second makes the OleUninitialize calls a drop target put off; the
// third is the apartment's OLE window while a drop target of the thread holds OLE, and null otherwise.
void
puglWinForgetDropTarget(PuglView* view);

void
puglWinSettleDropOle(void);

HWND
puglWinDropOleWindow(void);

#endif // PUGL_SRC_WIN_H
