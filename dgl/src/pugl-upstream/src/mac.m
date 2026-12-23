// Copyright 2012-2023 David Robillard <d@drobilla.net>
// Copyright 2017 Hanspeter Portner <dev@open-music-kontrollers.ch>
// SPDX-License-Identifier: ISC

#define GL_SILENCE_DEPRECATION 1

#include "mac.h"

#include "internal.h"
#include "macros.h"
#include "platform.h"

#include <pugl/pugl.h>

#import <Cocoa/Cocoa.h>

#include <mach/mach_time.h>

#include <float.h>
#include <stdint.h>
#include <stdlib.h>

#ifndef __MAC_10_10
typedef NSUInteger NSEventModifierFlags;
typedef NSUInteger NSEventSubtype;
#endif

#ifndef __MAC_10_12
typedef NSUInteger NSWindowStyleMask;
#endif

class PuglMacAutoreleaseScope {
public:
  PuglMacAutoreleaseScope() : pool([NSAutoreleasePool new]) {}
  ~PuglMacAutoreleaseScope() { [pool drain]; }
  PuglMacAutoreleaseScope(const PuglMacAutoreleaseScope&) = delete;
  PuglMacAutoreleaseScope& operator=(const PuglMacAutoreleaseScope&) = delete;

private:
  NSAutoreleasePool* const pool;
};

/// Keeps an object for the rest of a scope, in which a callback may release it
class PuglMacKeepScope {
public:
  explicit PuglMacKeepScope(NSObject* const obj) : object([obj retain]) {}
  ~PuglMacKeepScope() { [object release]; }
  PuglMacKeepScope(const PuglMacKeepScope&) = delete;
  PuglMacKeepScope& operator=(const PuglMacKeepScope&) = delete;

private:
  NSObject* const object;
};

typedef struct {
  const char* uti;
  const char* mimeType;
} Datatype;

#define NUM_DATATYPES 16

static const Datatype datatypes[NUM_DATATYPES + 1] = {
  {"com.apple.pasteboard.promised-file-url", "text/uri-list"},
  {"org.7-zip.7-zip-archive", "application/x-7z-compressed"},
  {"org.gnu.gnu-zip-tar-archive", "application/tar+gzip"},
  {"public.7z-archive", "application/x-7z-compressed"},
  {"public.cpio-archive", "application/x-cpio"},
  {"public.deb-archive", "application/vnd.debian.binary-package"},
  {"public.file-url", "text/uri-list"},
  {"public.html", "text/html"},
  {"public.png", "image/png"},
  {"public.rar-archive", "application/x-rar-compressed"},
  {"public.rpm-archive", "application/x-rpm"},
  {"public.rtf", "text/rtf"},
  {"public.url", "text/uri-list"},
  {"public.utf8-plain-text", "text/plain"},
  {"public.utf8-tab-separated-values-text", "text/tab-separated-values"},
  {"public.xz-archive", "application/x-xz"},
  {NULL, NULL},
};

static NSString*
mimeTypeForUti(const NSString* const uti)
{
  const char* const utiString = [uti UTF8String];

  // First try internal map to override types the system won't convert sensibly
  for (const Datatype* datatype = datatypes; datatype->uti; ++datatype) {
    if (!strcmp(utiString, datatype->uti)) {
      return [NSString stringWithUTF8String:datatype->mimeType];
    }
  }

  // Try to get the MIME type from the system
  return (NSString*)CFBridgingRelease(UTTypeCopyPreferredTagWithClass(
    (__bridge CFStringRef)uti, kUTTagClassMIMEType));
}

static NSString*
utiForMimeType(const NSString* const mimeType)
{
  const char* const mimeTypeString = [mimeType UTF8String];

  // First try internal map to override types the system won't convert sensibly
  for (const Datatype* datatype = datatypes; datatype->mimeType; ++datatype) {
    if (!strcmp(mimeTypeString, datatype->mimeType)) {
      return [NSString stringWithUTF8String:datatype->uti];
    }
  }

  // Try to get the UTI from the system
  CFStringRef uti = UTTypeCreatePreferredIdentifierForTag(
    kUTTagClassMIMEType, (__bridge CFStringRef)mimeType, NULL);

  return (uti && UTTypeIsDynamic(uti)) ? (NSString*)CFBridgingRelease(uti)
                                       : NULL;
}

static NSRect
rectToScreen(const NSScreen* screen, NSRect rect)
{
  const double screenHeight = [screen frame].size.height;

  rect.origin.y = screenHeight - rect.origin.y - rect.size.height;
  return rect;
}

static NSRect
rectFromScreen(const NSScreen* screen, NSRect rect)
{
  /* The math happens to work out to the same expression because this is just
     an inversion of the Y axis based on the screen height.  This function is
     preserved to make the code clearer and more future-proof since the use
     cases are distinctly either a "from" or "to" conversion. */

  return rectToScreen(screen, rect);
}

static NSScreen*
parentScreen(const PuglView* view)
{
  NSView* const parent = (NSView*)view->parent;

  return parent ? [[parent window] screen] : NULL;
}

static NSScreen*
viewScreen(const PuglView* view)
{
  // [NSWindow screen] is nil while a window is entirely off screen (or the
  // display it was on has gone away), so every step falls through to the next.
  NSScreen* screen = nil;

  if (view->impl->window) {
    screen = [view->impl->window screen];
  } else if ([view->impl->wrapperView window]) {
    screen = [[view->impl->wrapperView window] screen];
  } else {
    // An embedded view that is not attached yet still belongs to whatever
    // screen its parent is on, which need not be the one carrying the menu bar.
    screen = parentScreen(view);
  }

  return screen ? screen : [NSScreen mainScreen];
}

/* The backing scale factor: the single source for every pixel <-> point
   conversion in this file.

   Sizes used to be converted with whichever screen was at hand: realize and
   expose took [NSScreen mainScreen], everything else [window screen]. When the
   two disagree (a transient 1x display, a sleeping display, a headless
   session) a size converted to points with one factor came back as pixels with
   the other, halved or doubled. [nil backingScaleFactor] is also 0, which
   turned the conversions into divisions by zero.

   So take the factor from the window the view lives in, which is what AppKit
   backs the view with, and fall back in turn to the window the view will be
   embedded in, the transient parent's window, and only then a screen. Never
   0. */
static double
viewScaleFactor(const PuglView* view)
{
  NSWindow* window = view->impl->window;

  if (!window) {
    window = [view->impl->wrapperView window];
  }

  if (!window && view->parent) {
    window = [(NSView*)view->parent window];
  }

  if (!window && view->transientParent) {
    window = [(NSView*)view->transientParent window];
  }

  const double scaleFactor = window ? [window backingScaleFactor]
                                    : [viewScreen(view) backingScaleFactor];

  return scaleFactor > 0.0 ? scaleFactor : 1.0;
}

static NSRect
nsRectToPoints(const PuglView* view, const NSRect rect)
{
  const double scaleFactor = viewScaleFactor(view);

  return NSMakeRect(rect.origin.x / scaleFactor,
                    rect.origin.y / scaleFactor,
                    rect.size.width / scaleFactor,
                    rect.size.height / scaleFactor);
}

static NSRect
nsRectFromPoints(const PuglView* view, const NSRect rect)
{
  const double scaleFactor = viewScaleFactor(view);

  return NSMakeRect(rect.origin.x * scaleFactor,
                    rect.origin.y * scaleFactor,
                    rect.size.width * scaleFactor,
                    rect.size.height * scaleFactor);
}

static double
desktopPositionScale(const NSScreen* const primaryScreen)
{
  const double factor = [primaryScreen backingScaleFactor];
  return factor > 0.0 ? factor : 1.0;
}

static NSPoint
nsPointFromPoints(const PuglView* view, const NSPoint point)
{
  const double scaleFactor = viewScaleFactor(view);

  return NSMakePoint(point.x * scaleFactor, point.y * scaleFactor);
}

static NSSize
sizePoints(PuglView* view, const PuglSpan width, const PuglSpan height)
{
  const double scaleFactor = viewScaleFactor(view);

  return NSMakeSize(width / scaleFactor, height / scaleFactor);
}

static const PuglViewStyleFlags fullscreenStyle = PUGL_VIEW_STYLE_FULLSCREEN;

static PuglViewStyleFlags
getCurrentViewStyleFlags(PuglView* const view)
{
  const bool isResizing = view->resizing;

  if (!view->impl->window) {
    NSView* const wrapper = view->impl->wrapperView;
    const bool mapped = [wrapper window] && ![wrapper isHiddenOrHasHiddenAncestor];
    return (mapped ? PUGL_VIEW_STYLE_MAPPED : 0U) |
           (isResizing ? PUGL_VIEW_STYLE_RESIZING : 0U);
  }

  const bool isFullScreen   = view->impl->fullscreen;
  const bool isMiniaturized = [view->impl->window isMiniaturized];
  const bool isZoomed       = [view->impl->window isZoomed];
  const bool isVisible      = [view->impl->window isVisible];

  return (isVisible ? PUGL_VIEW_STYLE_MAPPED : 0U) |
         (isFullScreen ? fullscreenStyle : 0U) |
         (isMiniaturized ? PUGL_VIEW_STYLE_HIDDEN : 0U) |
         (isZoomed ? (PUGL_VIEW_STYLE_TALL | PUGL_VIEW_STYLE_WIDE) : 0U) |
         (isResizing ? PUGL_VIEW_STYLE_RESIZING : 0U);
}

static PuglStatus
requestViewStyle(PuglView* view, PuglViewStyleFlags flags, PuglViewStyleFlags requested);

static PuglStatus
dispatchCurrentChildViewConfiguration(PuglView* const view)
{
  const NSRect framePt = [view->impl->wrapperView frame];
  const NSRect framePx = nsRectFromPoints(view, framePt);

  if (view->stage < PUGL_VIEW_STAGE_REALIZED) {
    return PUGL_SUCCESS;
  }

  const PuglConfigureEvent ev = {
    PUGL_CONFIGURE,
    0U,
    (PuglCoord)framePx.origin.x,
    (PuglCoord)framePx.origin.y,
    (PuglSpan)framePx.size.width,
    (PuglSpan)framePx.size.height,
    getCurrentViewStyleFlags(view),
  };

  PuglEvent configureEvent;
  configureEvent.configure = ev;

  return puglDispatchEvent(view, &configureEvent);
}

@class PuglWindowDelegate;

@interface PuglWindow ()
- (PuglStatus)dispatchConfirmedConfiguration;
- (void)applyPendingFullscreenStyle:(id)unused;
@end

@implementation PuglWindow {
@public
  PuglView* puglview;
  PuglWindowDelegate* puglDelegate;
  bool fullscreenTransition;
  bool fullscreenTransitionTarget;
  PuglViewStyleFlags pendingStyle;
  PuglViewStyleFlags pendingStyleMask;
}

- (id)initWithContentRect:(NSRect)contentRect
                styleMask:(NSWindowStyleMask)aStyle
                  backing:(NSBackingStoreType)bufferingType
                    defer:(BOOL)flag
{
  (void)flag;

  NSWindow* result = [super initWithContentRect:contentRect
                                      styleMask:aStyle
                                        backing:bufferingType
                                          defer:NO];

  [result setAcceptsMouseMovedEvents:YES];
  return (PuglWindow*)result;
}

- (PuglStatus)dispatchCurrentConfiguration
{
  // Keep the last confirmed geometry while AppKit animates the transition.
  return fullscreenTransition ? PUGL_SUCCESS : [self dispatchConfirmedConfiguration];
}

- (PuglStatus)dispatchConfirmedConfiguration
{
  if (!puglview || puglview->stage < PUGL_VIEW_STAGE_REALIZED) {
    return PUGL_SUCCESS;
  }

  NSScreen* const primaryScreen = [[NSScreen screens] firstObject];
  const double positionScale = desktopPositionScale(primaryScreen);
  const NSRect contentPt = [self contentRectForFrameRect:[self frame]];
  const NSRect desktopPt = rectFromScreen(primaryScreen, contentPt);
  const NSRect contentPx = nsRectFromPoints(puglview, contentPt);

  const PuglConfigureEvent ev = {
    PUGL_CONFIGURE,
    0U,
    (PuglCoord)(desktopPt.origin.x * positionScale),
    (PuglCoord)(desktopPt.origin.y * positionScale),
    (PuglSpan)contentPx.size.width,
    (PuglSpan)contentPx.size.height,
    getCurrentViewStyleFlags(puglview),
  };

  PuglEvent configureEvent;
  configureEvent.configure = ev;

  return puglDispatchEvent(puglview, &configureEvent);
}

- (void)applyPendingFullscreenStyle:(id)unused
{
  (void)unused;

  if (puglview && !fullscreenTransition && pendingStyleMask) {
    const PuglViewStyleFlags requested = pendingStyleMask;
    pendingStyleMask = 0U;
    requestViewStyle(puglview, pendingStyle, requested);
  }
}

- (BOOL)canBecomeKeyWindow
{
  return YES;
}

- (BOOL)canBecomeMainWindow
{
  return YES;
}

- (void)setIsVisible:(BOOL)flag
{
  [super setIsVisible:flag];

  if (puglview &&
      flag != (puglview->lastConfigure.style & PUGL_VIEW_STYLE_MAPPED)) {
    [self dispatchCurrentConfiguration];
  }
}

- (void)setIsZoomed:(BOOL)flag
{
  [super setIsZoomed:flag];

  if (!puglview) {
    return;
  }

  const bool wasZoomed = (puglview->lastConfigure.style &
                          (PUGL_VIEW_STYLE_TALL | PUGL_VIEW_STYLE_WIDE));

  if (flag != wasZoomed) {
    [self dispatchCurrentConfiguration];
  }
}

@end

enum PuglMacKeyUp : uint8_t {
  PUGL_MAC_KEY_UP_NORMAL,
  PUGL_MAC_KEY_UP_IN_VIEW,
  PUGL_MAC_KEY_UP_SUPPRESSED,
};

@implementation PuglWrapperView {
@public
  PuglView*                  puglview;
  NSTrackingArea*            trackingArea;
  NSMutableAttributedString* markedText;
  NSRange                    markedSelection;
  NSMutableDictionary*       userTimers;
  struct PuglMacDropTarget*  dropTarget;
  bool                       discardingTextInput;
  PuglMacKeyUp               imeKeyUps[256];
  bool                       reshaped;
}

// AppKit can retain a removed view while native events still target it.
- (void)detachPuglView
{
  puglview = NULL;
  if (trackingArea != nil) {
    [self removeTrackingArea:trackingArea];
    [trackingArea release];
    trackingArea = nil;
  }
  for (NSTimer* timer in [userTimers allValues]) {
    [timer invalidate];
  }
  [userTimers removeAllObjects];
  puglMacDropDetach(self);
}

- (void)dealloc
{
  [self detachPuglView];
  puglMacDropFree(self);
  [markedText release];
  [userTimers release];
  [super dealloc];
}

- (void)dispatchExpose:(NSRect)rect
{
  if (!puglview) {
    return;
  }

  PuglWindow* const window = puglview->impl->window;
  if (window && window->fullscreenTransition) {
    return;
  }

  const double scaleFactor = viewScaleFactor(puglview);

  if (reshaped) {
    if (window) {
      [window dispatchCurrentConfiguration];
    } else {
      dispatchCurrentChildViewConfiguration(puglview);
    }
    reshaped = false;
  }

  if (!puglview || ![[puglview->impl->drawView window] isVisible]) {
    return;
  }

  const double viewY = (double)puglview->lastConfigure.height -
                       ((rect.origin.y + rect.size.height) * scaleFactor);

  const PuglExposeEvent ev = {
    PUGL_EXPOSE,
    0U,
    (PuglCoord)(rect.origin.x * scaleFactor),
    (PuglCoord)viewY,
    (PuglSpan)(rect.size.width * scaleFactor),
    (PuglSpan)(rect.size.height * scaleFactor),
  };

  PuglEvent exposeEvent;
  exposeEvent.expose = ev;
  puglDispatchEvent(puglview, &exposeEvent);
}

- (NSSize)intrinsicContentSize
{
  if (!puglview) {
    return NSMakeSize(NSViewNoInstrinsicMetric, NSViewNoInstrinsicMetric);
  }

  const PuglArea defaultSize = puglview->sizeHints[PUGL_DEFAULT_SIZE];

  return puglIsValidArea(defaultSize)
           ? sizePoints(puglview, defaultSize.width, defaultSize.height)
           : NSMakeSize(NSViewNoInstrinsicMetric, NSViewNoInstrinsicMetric);
}

- (BOOL)isFlipped
{
  return YES;
}

- (BOOL)acceptsFirstResponder
{
  return puglview != NULL;
}

- (BOOL)resignFirstResponder
{
  if (![super resignFirstResponder]) {
    return NO;
  }

  [self loseTextInputFocus];
  return YES;
}

- (BOOL)acceptsFirstMouse:(NSEvent*)event
{
  (void)event;
  return puglview != NULL;
}

- (void)setReshaped
{
  reshaped = true;
}

static uint32_t
getModifierFlags(const NSEventModifierFlags modifierFlags)
{
  return (((modifierFlags & NSShiftKeyMask) ? PUGL_MOD_SHIFT : 0) |
          ((modifierFlags & NSControlKeyMask) ? PUGL_MOD_CTRL : 0) |
          ((modifierFlags & NSAlternateKeyMask) ? PUGL_MOD_ALT : 0) |
          ((modifierFlags & NSCommandKeyMask) ? PUGL_MOD_SUPER : 0) |
          ((modifierFlags & (1U << 16U)) ? PUGL_MOD_CAPS_LOCK : 0));
}

static uint32_t
getModifiers(const NSEvent* const ev)
{
  return getModifierFlags([ev modifierFlags]);
}

static PuglKey
keySymToSpecial(const NSEvent* const ev)
{
  NSString* chars = [ev charactersIgnoringModifiers];
  if ([chars length] == 1) {
    const unichar sym = [chars characterAtIndex:0];
    if (sym >= NSF1FunctionKey && sym <= NSF12FunctionKey) {
      return (PuglKey)(PUGL_KEY_F1 + (sym - NSF1FunctionKey));
    }

    switch (sym) {
    case NSDeleteCharacter:
      return PUGL_KEY_BACKSPACE;
    case NSDeleteFunctionKey:
      return PUGL_KEY_DELETE;
    case NSLeftArrowFunctionKey:
      return PUGL_KEY_LEFT;
    case NSUpArrowFunctionKey:
      return PUGL_KEY_UP;
    case NSRightArrowFunctionKey:
      return PUGL_KEY_RIGHT;
    case NSDownArrowFunctionKey:
      return PUGL_KEY_DOWN;
    case NSPageUpFunctionKey:
      return PUGL_KEY_PAGE_UP;
    case NSPageDownFunctionKey:
      return PUGL_KEY_PAGE_DOWN;
    case NSHomeFunctionKey:
      return PUGL_KEY_HOME;
    case NSEndFunctionKey:
      return PUGL_KEY_END;
    case NSInsertFunctionKey:
      return PUGL_KEY_INSERT;
    case NSMenuFunctionKey:
      return PUGL_KEY_MENU;
    case NSScrollLockFunctionKey:
      return PUGL_KEY_SCROLL_LOCK;
    case NSClearLineFunctionKey:
      return PUGL_KEY_NUM_LOCK;
    case NSPrintScreenFunctionKey:
      return PUGL_KEY_PRINT_SCREEN;
    case NSPauseFunctionKey:
      return PUGL_KEY_PAUSE;
    }
    // SHIFT, CTRL, ALT, and SUPER are handled in [flagsChanged]
  }

  switch ([ev keyCode]) {
  case 0x41:
    return PUGL_KEY_PAD_DECIMAL;
  case 0x43:
    return PUGL_KEY_PAD_MULTIPLY;
  case 0x45:
    return PUGL_KEY_PAD_ADD;
  case 0x4B:
    return PUGL_KEY_PAD_DIVIDE;
  case 0x4C:
    return PUGL_KEY_PAD_ENTER;
  case 0x4E:
    return PUGL_KEY_PAD_SUBTRACT;
  case 0x51:
    return PUGL_KEY_PAD_EQUAL;
  case 0x52:
    return PUGL_KEY_PAD_0;
  case 0x53:
    return PUGL_KEY_PAD_1;
  case 0x54:
    return PUGL_KEY_PAD_2;
  case 0x55:
    return PUGL_KEY_PAD_3;
  case 0x56:
    return PUGL_KEY_PAD_4;
  case 0x57:
    return PUGL_KEY_PAD_5;
  case 0x58:
    return PUGL_KEY_PAD_6;
  case 0x59:
    return PUGL_KEY_PAD_7;
  case 0x5B:
    return PUGL_KEY_PAD_8;
  case 0x5C:
    return PUGL_KEY_PAD_9;
  }

  return PUGL_KEY_NONE;
}

- (void)updateTrackingAreas
{
  if (trackingArea != nil) {
    [self removeTrackingArea:trackingArea];
    [trackingArea release];
    trackingArea = nil;
  }

  if (!puglview) {
    [super updateTrackingAreas];
    return;
  }

  const int opts = (NSTrackingMouseEnteredAndExited | NSTrackingMouseMoved |
                    NSTrackingActiveAlways);
  trackingArea   = [[NSTrackingArea alloc] initWithRect:[self bounds]
                                              options:opts
                                                owner:self
                                             userInfo:nil];
  [self addTrackingArea:trackingArea];
  [super updateTrackingAreas];
}

- (NSPoint)eventLocation:(NSEvent*)event
{
  if (!puglview) {
    return NSZeroPoint;
  }

  return nsPointFromPoints(
    puglview, [self convertPoint:[event locationInWindow] fromView:nil]);
}

static void
handleCrossing(PuglWrapperView* view, NSEvent* event, const PuglEventType type)
{
  const NSPoint           wloc = [view eventLocation:event];
  const NSPoint           rloc = [NSEvent mouseLocation];
  const PuglCrossingEvent ev   = {
    type,
    0U,
    [event timestamp],
    wloc.x,
    wloc.y,
    rloc.x,
    [[NSScreen mainScreen] frame].size.height - rloc.y,
    getModifiers(event),
    PUGL_CROSSING_NORMAL,
  };

  PuglEvent crossingEvent;
  crossingEvent.crossing = ev;
  puglDispatchEvent(view->puglview, &crossingEvent);
}

- (void)mouseEntered:(NSEvent*)event
{
  if (!puglview) {
    return;
  }

  handleCrossing(self, event, PUGL_POINTER_IN);
  if (puglview) {
    [puglview->impl->cursor set];
    puglview->impl->mouseTracked = true;
  }
}

- (void)mouseExited:(NSEvent*)event
{
  if (!puglview) {
    return;
  }

  [[NSCursor arrowCursor] set];
  handleCrossing(self, event, PUGL_POINTER_OUT);
  if (puglview) {
    puglview->impl->mouseTracked = false;
  }
}

- (void)cursorUpdate:(NSEvent*)event
{
  if (!puglview) {
    return;
  }

  (void)event;
  [puglview->impl->cursor set];
}

- (void)mouseMoved:(NSEvent*)event
{
  if (!puglview) {
    return;
  }

  const NSPoint         wloc = [self eventLocation:event];
  const NSPoint         rloc = [NSEvent mouseLocation];
  const PuglMotionEvent ev   = {
    PUGL_MOTION,
    0U,
    [event timestamp],
    wloc.x,
    wloc.y,
    rloc.x,
    [[NSScreen mainScreen] frame].size.height - rloc.y,
    getModifiers(event),
  };

  PuglEvent motionEvent;
  motionEvent.motion = ev;
  puglDispatchEvent(puglview, &motionEvent);
}

- (void)mouseDragged:(NSEvent*)event
{
  if (puglview) {
    NSEvent* previous = puglview->impl->fileDragEvent;
    puglview->impl->fileDragEvent = [event retain];
    [previous release];
  }
  [self mouseMoved:event];
}

- (void)rightMouseDragged:(NSEvent*)event
{
  [self mouseMoved:event];
}

- (void)otherMouseDragged:(NSEvent*)event
{
  [self mouseMoved:event];
}

- (void)mouseDown:(NSEvent*)event
{
  if (!puglview) {
    return;
  }

  if ([event buttonNumber] == 0) {
    NSEvent* previous = puglview->impl->fileDragEvent;
    puglview->impl->fileDragEvent = [event retain];
    [previous release];
  }

  const NSPoint         wloc = [self eventLocation:event];
  const NSPoint         rloc = [NSEvent mouseLocation];
  const PuglButtonEvent ev   = {
    PUGL_BUTTON_PRESS,
    0U,
    [event timestamp],
    wloc.x,
    wloc.y,
    rloc.x,
    [[NSScreen mainScreen] frame].size.height - rloc.y,
    getModifiers(event),
    (uint32_t)[event buttonNumber],
    0U,
  };

  PuglEvent pressEvent;
  pressEvent.button = ev;
  puglDispatchEvent(puglview, &pressEvent);
}

- (void)mouseUp:(NSEvent*)event
{
  if (!puglview) {
    return;
  }

  if ([event buttonNumber] == 0) {
    [puglview->impl->fileDragEvent release];
    puglview->impl->fileDragEvent = nil;
  }

  const NSPoint         wloc = [self eventLocation:event];
  const NSPoint         rloc = [NSEvent mouseLocation];
  const PuglButtonEvent ev   = {
    PUGL_BUTTON_RELEASE,
    0U,
    [event timestamp],
    wloc.x,
    wloc.y,
    rloc.x,
    [[NSScreen mainScreen] frame].size.height - rloc.y,
    getModifiers(event),
    (uint32_t)[event buttonNumber],
    0U,
  };

  PuglEvent releaseEvent;
  releaseEvent.button = ev;
  puglDispatchEvent(puglview, &releaseEvent);
}

- (void)rightMouseDown:(NSEvent*)event
{
  [self mouseDown:event];
}

- (void)rightMouseUp:(NSEvent*)event
{
  [self mouseUp:event];
}

- (void)otherMouseDown:(NSEvent*)event
{
  [self mouseDown:event];
}

- (void)otherMouseUp:(NSEvent*)event
{
  [self mouseUp:event];
}

- (void)scrollWheel:(NSEvent*)event
{
  if (!puglview) {
    return;
  }

  const NSPoint wloc = [self eventLocation:event];
  const NSPoint rloc = [NSEvent mouseLocation];

  // A touchpad's distance is in points, and a wheel's in lines.
  const bool   precise = [event hasPreciseScrollingDeltas];
  const double deltaX  = -[event scrollingDeltaX];
  const double deltaY  = [event scrollingDeltaY];
  const double dx      = precise ? deltaX / 20.0 : deltaX;
  const double dy      = precise ? deltaY / 20.0 : deltaY;
  const double scale   = precise ? viewScaleFactor(puglview) : 0.0;

  const PuglScrollDirection dir =
    ((dx == 0.0 && dy > 0.0)
       ? PUGL_SCROLL_UP
       : ((dx == 0.0 && dy < 0.0)
            ? PUGL_SCROLL_DOWN
            : ((dy == 0.0 && dx > 0.0)
                 ? PUGL_SCROLL_RIGHT
                 : ((dy == 0.0 && dx < 0.0) ? PUGL_SCROLL_LEFT
                                            : PUGL_SCROLL_SMOOTH))));

  const PuglScrollEvent ev = {
    PUGL_SCROLL,
    [event momentumPhase] != NSEventPhaseNone ? PUGL_IS_MOMENTUM : 0U,
    [event timestamp],
    wloc.x,
    wloc.y,
    rloc.x,
    [[NSScreen mainScreen] frame].size.height - rloc.y,
    getModifiers(event),
    dir,
    dx,
    dy,
    precise,
    deltaX * scale,
    deltaY * scale,
  };

  PuglEvent scrollEvent;
  scrollEvent.scroll = ev;
  puglDispatchEvent(puglview, &scrollEvent);
}

- (BOOL)handleTextInputEvent:(NSEvent*)event keyUp:(PuglMacKeyUp)keyUp
{
  [self retain];
  const BOOL handled = [[self inputContext] handleEvent:event];
  const unsigned code = [event keyCode];
  if (puglview && handled && ![event isARepeat] && code < sizeof(imeKeyUps)) {
    imeKeyUps[code] = keyUp;
  }
  const BOOL stop = handled || !puglview;
  [self release];
  return stop;
}

- (void)keyDown:(NSEvent*)event
{
  if (!puglview) {
    return;
  }

  const PuglMacKeepScope keep(self);

  if (puglview->hints[PUGL_IGNORE_KEY_REPEAT] && [event isARepeat]) {
    return;
  }

  const bool composing = puglview->textInputEnabled && [self hasMarkedText];
  // Let the IME handle candidate navigation and editing before widgets or the host see them.
  if (composing && [self handleTextInputEvent:event keyUp:PUGL_MAC_KEY_UP_SUPPRESSED]) {
    return;
  }

  const NSPoint   wloc  = [self eventLocation:event];
  const NSPoint   rloc  = [NSEvent mouseLocation];
  const PuglKey   spec  = keySymToSpecial(event);
  const NSString* chars = [event charactersIgnoringModifiers];
  const char*     str   = [[chars lowercaseString] UTF8String];
  const uint32_t  code  = (spec ? spec : puglDecodeUTF8((const uint8_t*)str));

  const PuglKeyEvent ev = {
    PUGL_KEY_PRESS,
    [event isARepeat] ? PUGL_IS_REPEAT : 0U,
    [event timestamp],
    wloc.x,
    wloc.y,
    rloc.x,
    [[NSScreen mainScreen] frame].size.height - rloc.y,
    puglFilterMods(getModifiers(event), spec),
    [event keyCode],
    (code != 0xFFFD) ? code : 0,
  };

  PuglEvent pressEvent;
  pressEvent.key = ev;
  const PuglStatus status = puglDispatchEvent(puglview, &pressEvent);
  if (!puglview) {
    return;
  }
  if (puglview->textInputEnabled && !composing && !spec &&
      !(ev.state & (PUGL_MOD_CTRL | PUGL_MOD_SUPER)) &&
      [self handleTextInputEvent:event keyUp:PUGL_MAC_KEY_UP_IN_VIEW]) {
    return;
  }
  if (status == PUGL_UNSUPPORTED && puglview->parent) {
    [[self nextResponder] keyDown:event];
    return;
  }

  if (!spec && !composing && !puglview->textInputEnabled) {
    [self interpretKeyEvents:@[event]];
  }
}

- (void)keyUp:(NSEvent*)event
{
  if (!puglview) {
    return;
  }

  const PuglMacKeepScope keep(self);

  const unsigned keyCode = [event keyCode];
  const PuglMacKeyUp keyUp = keyCode < sizeof(imeKeyUps) ? imeKeyUps[keyCode] : PUGL_MAC_KEY_UP_NORMAL;
  if (keyCode < sizeof(imeKeyUps)) {
    imeKeyUps[keyCode] = PUGL_MAC_KEY_UP_NORMAL;
  }
  if (keyUp == PUGL_MAC_KEY_UP_SUPPRESSED) {
    return;
  }

  const NSPoint   wloc  = [self eventLocation:event];
  const NSPoint   rloc  = [NSEvent mouseLocation];
  const PuglKey   spec  = keySymToSpecial(event);
  const NSString* chars = [event charactersIgnoringModifiers];
  const char*     str   = [[chars lowercaseString] UTF8String];
  const uint32_t  code  = (spec ? spec : puglDecodeUTF8((const uint8_t*)str));

  const PuglKeyEvent ev = {
    PUGL_KEY_RELEASE,
    0U,
    [event timestamp],
    wloc.x,
    wloc.y,
    rloc.x,
    [[NSScreen mainScreen] frame].size.height - rloc.y,
    puglFilterMods(getModifiers(event), spec),
    [event keyCode],
    (code != 0xFFFD) ? code : 0,
  };

  PuglEvent releaseEvent;
  releaseEvent.key = ev;
  const PuglStatus status = puglDispatchEvent(puglview, &releaseEvent);
  if (!puglview) {
    return;
  }
  if (status == PUGL_UNSUPPORTED && puglview->parent && keyUp == PUGL_MAC_KEY_UP_NORMAL) {
    [[self nextResponder] keyUp:event];
  }
}

- (BOOL)hasMarkedText
{
  return [markedText length] > 0;
}

- (NSRange)markedRange
{
  const NSUInteger length = [markedText length];
  return length ? NSMakeRange(0, length) : NSMakeRange(NSNotFound, 0);
}

- (NSRange)selectedRange
{
  if ([self hasMarkedText]) {
    return markedSelection;
  }
  if (puglview && puglview->textInputEnabled) {
    return NSMakeRange(0, 0);
  }
  return NSMakeRange(NSNotFound, 0);
}

static NSRange
puglMacClipTextRange(const NSRange range, const NSUInteger length)
{
  if (range.location == NSNotFound) {
    return NSMakeRange(NSNotFound, 0);
  }

  const NSUInteger start = MIN(range.location, length);
  return NSMakeRange(start, MIN(range.length, length - start));
}

static int32_t
puglMacUtf8Offset(NSString* const text, NSUInteger offset)
{
  if (offset == NSNotFound) {
    return -1;
  }
  if (offset && offset < [text length] &&
      CFStringIsSurrogateLowCharacter([text characterAtIndex:offset]) &&
      CFStringIsSurrogateHighCharacter([text characterAtIndex:offset - 1])) {
    --offset;
  }

  const NSUInteger bytes = [[text substringToIndex:offset] lengthOfBytesUsingEncoding:NSUTF8StringEncoding];
  return bytes <= INT32_MAX ? (int32_t)bytes : -1;
}

static void
puglMacSendTextInput(PuglView* const view, PuglEventType type,
                     NSString* const text, const NSRange selection)
{
  const char* const chars = [text UTF8String];
  if (!chars) {
    return;
  }

  // The callback may replace the marked string or destroy the view.
  const std::string utf8(chars);
  const int32_t begin = puglMacUtf8Offset(text, selection.location);
  const int32_t end = begin >= 0 ? puglMacUtf8Offset(text, NSMaxRange(selection)) : -1;
  PuglEvent event;
  event.textInput = {type, 0U, utf8.c_str(), end >= 0 ? begin : -1, end};
  puglDispatchEvent(view, &event);
}

- (void)setMarkedText:(id)string
        selectedRange:(NSRange)selected
     replacementRange:(NSRange)replacement
{
  (void)replacement;
  if (!puglview || discardingTextInput) {
    return;
  }

  NSMutableAttributedString* const nextMark =
    ([(NSObject*)string isKindOfClass:[NSAttributedString class]]
       ? [[NSMutableAttributedString alloc] initWithAttributedString:string]
       : [[NSMutableAttributedString alloc] initWithString:string ? string : @""]);
  [markedText release];
  markedText = nextMark;
  markedSelection = puglMacClipTextRange(selected, [markedText length]);
  if (puglview->textInputEnabled) {
    puglMacSendTextInput(puglview, PUGL_TEXT_PREEDIT, [markedText string],
                         [markedText length] ? markedSelection : NSMakeRange(NSNotFound, 0));
  }
}

- (BOOL)clearMarkedText
{
  const BOOL hadMark = [self hasMarkedText];
  if (hadMark) {
    [[markedText mutableString] setString:@""];
  }
  markedSelection = NSMakeRange(NSNotFound, 0);
  return hadMark;
}

- (void)unmarkText
{
  if (!puglview || discardingTextInput) {
    [self clearMarkedText];
  } else if ([self hasMarkedText]) {
    // AppKit accepts unmarked text as normal insertion. insertText snapshots it before clearing.
    [self insertText:[markedText string] replacementRange:NSMakeRange(NSNotFound, 0)];
  }
}

- (void)cancelTextInput:(BOOL)notify
{
  if (![self clearMarkedText]) {
    return;
  }

  [self retain];
  discardingTextInput = true;
  [[self inputContext] discardMarkedText];
  discardingTextInput = false;
  if (notify && puglview && puglview->textInputEnabled) {
    puglMacSendTextInput(puglview, PUGL_TEXT_PREEDIT, @"", markedSelection);
  }
  [self release];
}

- (void)loseTextInputFocus
{
  memset(imeKeyUps, 0, sizeof(imeKeyUps));
  if (puglview && puglview->textInputEnabled) {
    [self cancelTextInput:YES];
  }
}

- (NSArray*)validAttributesForMarkedText
{
  return @[];
}

- (NSAttributedString*)attributedSubstringForProposedRange:(NSRange)range
                                               actualRange:
                                                 (NSRangePointer)actual
{
  const NSRange overlap = puglMacClipTextRange(range, [markedText length]);
  const bool available = overlap.location != NSNotFound && overlap.length;
  if (actual) {
    *actual = available ? overlap : NSMakeRange(NSNotFound, 0);
  }
  return available ? [markedText attributedSubstringFromRange:overlap] : nil;
}

- (NSUInteger)characterIndexForPoint:(NSPoint)point
{
  const NSRange selection = [self selectedRange];
  if (selection.location != NSNotFound &&
      NSPointInRect(point, [self firstRectForCharacterRange:selection actualRange:NULL])) {
    return selection.location;
  }
  return NSNotFound;
}

- (NSRect)firstRectForCharacterRange:(NSRange)range
                         actualRange:(NSRangePointer)actual
{
  NSWindow* const window = [self window];
  if (!puglview || !window) {
    if (actual) {
      *actual = NSMakeRange(NSNotFound, 0);
    }
    return NSZeroRect;
  }

  if (actual) {
    *actual = puglMacClipTextRange(range, [markedText length]);
  }
  const PuglRect caret = puglview->textInputCursor;
  const NSRect points = puglview->textInputEnabled
                         ? nsRectToPoints(puglview, NSMakeRect(caret.x, caret.y, caret.width, caret.height))
                         : NSZeroRect;
  // The flipped wrapper's coordinates are relative to the DGL content, including when embedded.
  return [window convertRectToScreen:[self convertRect:points toView:nil]];
}

- (void)doCommandBySelector:(SEL)selector
{
  (void)selector;
}

- (void)insertText:(id)string replacementRange:(NSRange)replacement
{
  if (!puglview || discardingTextInput) {
    return;
  }

  (void)replacement;

  NSEvent* const  event = [NSApp currentEvent];
  NSString* const characters =
    ([(NSObject*)string isKindOfClass:[NSAttributedString class]]
       ? [(NSAttributedString*)string string]
       : (NSString*)string);

  if (puglview->textInputEnabled) {
    NSString* const committed = [characters copy];
    const bool hadMark = [self clearMarkedText];
    if ([committed length]) {
      puglMacSendTextInput(puglview, PUGL_TEXT_COMMIT, committed, NSMakeRange(NSNotFound, 0));
    } else if (hadMark) {
      puglMacSendTextInput(puglview, PUGL_TEXT_PREEDIT, @"", NSMakeRange(NSNotFound, 0));
    }
    [committed release];
    return;
  }

  const char* const chars = [characters UTF8String];
  const std::string utf8(chars ? chars : "");
  [self clearMarkedText];
  const NSPoint wloc = [self eventLocation:event];
  const NSPoint rloc = [NSEvent mouseLocation];
  // The character viewer and the accent menu insert text during other events, which throw when asked for a key.
  const uint32_t keycode = [event type] == NSEventTypeKeyDown ? [event keyCode] : 0U;
  [self retain];
  for (size_t offset = 0; offset < utf8.size();) {
    const char* const bytes = utf8.c_str() + offset;
    size_t length = 1;
    while ((uint8_t(bytes[length]) & 0xC0U) == 0x80U) {
      ++length;
    }

    PuglTextEvent ev = {
      PUGL_TEXT,
      0U,
      [event timestamp],
      wloc.x,
      wloc.y,
      rloc.x,
      [[NSScreen mainScreen] frame].size.height - rloc.y,
      getModifiers(event),
      keycode,
      puglDecodeUTF8((const uint8_t*)bytes),
      { 0, 0, 0, 0, 0, 0, 0, 0 },
    };

    memcpy(ev.string, bytes, length);
    offset += length;

    PuglEvent textEvent;
    textEvent.text = ev;
    puglDispatchEvent(puglview, &textEvent);
    if (!puglview) {
      break;
    }
  }
  [self release];
}

/// Find the modifier key that a change of flags is for, and whether it is down now
static PuglKey
modifierKey(const NSEvent* const event, bool* const pressed)
{
  // Flags have one bit for the modifier, and one for the key on each side, which synthetic events leave out
  static const struct {
    uint16_t keyCode;
    PuglKey  key;
    uint32_t modifier;
    uint32_t thisSide;
    uint32_t otherSide;
  } keys[] = {
    {0x38, PUGL_KEY_SHIFT_L, NX_SHIFTMASK, NX_DEVICELSHIFTKEYMASK, NX_DEVICERSHIFTKEYMASK},
    {0x3C, PUGL_KEY_SHIFT_R, NX_SHIFTMASK, NX_DEVICERSHIFTKEYMASK, NX_DEVICELSHIFTKEYMASK},
    {0x3B, PUGL_KEY_CTRL_L, NX_CONTROLMASK, NX_DEVICELCTLKEYMASK, NX_DEVICERCTLKEYMASK},
    {0x3E, PUGL_KEY_CTRL_R, NX_CONTROLMASK, NX_DEVICERCTLKEYMASK, NX_DEVICELCTLKEYMASK},
    {0x3A, PUGL_KEY_ALT_L, NX_ALTERNATEMASK, NX_DEVICELALTKEYMASK, NX_DEVICERALTKEYMASK},
    {0x3D, PUGL_KEY_ALT_R, NX_ALTERNATEMASK, NX_DEVICERALTKEYMASK, NX_DEVICELALTKEYMASK},
    {0x37, PUGL_KEY_SUPER_L, NX_COMMANDMASK, NX_DEVICELCMDKEYMASK, NX_DEVICERCMDKEYMASK},
    {0x36, PUGL_KEY_SUPER_R, NX_COMMANDMASK, NX_DEVICERCMDKEYMASK, NX_DEVICELCMDKEYMASK},
    {0x39, PUGL_KEY_CAPS_LOCK, NX_ALPHASHIFTMASK, 0U, 0U},
  };

  const uint16_t             keyCode = [event keyCode];
  const NSEventModifierFlags flags   = [event modifierFlags];
  for (size_t i = 0U; i < sizeof(keys) / sizeof(keys[0]); ++i) {
    if (keys[i].keyCode == keyCode) {
      *pressed = (flags & keys[i].modifier) &&
                 ((flags & keys[i].thisSide) || !(flags & keys[i].otherSide));
      return keys[i].key;
    }
  }

  return PUGL_KEY_NONE;
}

- (void)dispatchModifierKey:(PuglKey)key type:(PuglEventType)type event:(NSEvent*)event
{
  if (!puglview) {
    return;
  }

  const NSPoint wloc = [self eventLocation:event];
  const NSPoint rloc = [NSEvent mouseLocation];

  const PuglKeyEvent ev = {
    type,
    0U,
    [event timestamp],
    wloc.x,
    wloc.y,
    rloc.x,
    [[NSScreen mainScreen] frame].size.height - rloc.y,
    puglFilterMods(getModifiers(event), key),
    [event keyCode],
    key,
  };

  PuglEvent keyEvent;
  keyEvent.key = ev;
  puglDispatchEvent(puglview, &keyEvent);
}

- (void)flagsChanged:(NSEvent*)event
{
  if (!puglview) {
    return;
  }

  const PuglMacKeepScope keep(self);

  bool          pressed = false;
  const PuglKey key     = modifierKey(event, &pressed);
  if (key == PUGL_KEY_CAPS_LOCK) {
    // The system says that it was switched on or off, and not when the key goes up
    [self dispatchModifierKey:key type:PUGL_KEY_PRESS event:event];
    [self dispatchModifierKey:key type:PUGL_KEY_RELEASE event:event];
  } else if (key) {
    [self dispatchModifierKey:key type:(pressed ? PUGL_KEY_PRESS : PUGL_KEY_RELEASE) event:event];
  }
}

- (BOOL)preservesContentInLiveResize
{
  return NO;
}

- (void)viewWillStartLiveResize
{
  if (!puglview) {
    return;
  }

  puglDispatchSimpleEvent(puglview, PUGL_LOOP_ENTER);
}

- (void)viewDidEndLiveResize
{
  if (!puglview) {
    return;
  }

  puglDispatchSimpleEvent(puglview, PUGL_LOOP_LEAVE);
}

- (void)viewWillDraw
{
  if (!puglview) {
    return;
  }

  puglDispatchSimpleEvent(puglview, PUGL_UPDATE);
  [super viewWillDraw];
}

// Receiving file drops: the session and its answers live in FileDropMac.hpp, which a retired view never
// reaches
- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender
{
  if (!puglview) {
    return NSDragOperationNone;
  }

  return puglMacDropEntered(self, sender);
}

- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)sender
{
  if (!puglview) {
    return NSDragOperationNone;
  }

  return puglMacDropUpdated(self, sender);
}

- (void)draggingExited:(id<NSDraggingInfo>)sender
{
  (void)sender;

  if (puglview) {
    puglMacDropExited(self);
  }
}

- (void)draggingEnded:(id<NSDraggingInfo>)sender
{
  (void)sender;

  if (puglview) {
    puglMacDropExited(self);
  }
}

- (BOOL)prepareForDragOperation:(id<NSDraggingInfo>)sender
{
  return puglview && puglMacDropPrepare(self, sender);
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender
{
  return puglview && puglMacDropPerform(self, sender);
}

- (BOOL)wantsPeriodicDraggingUpdates
{
  return NO;
}

- (void)timerTick:(NSTimer*)userTimer
{
  if (!puglview) {
    return;
  }

  const NSNumber*      userInfo = userTimer.userInfo;
  const PuglTimerEvent ev       = {PUGL_TIMER, 0U, userInfo.unsignedLongValue};

  PuglEvent timerEvent;
  timerEvent.timer = ev;
  puglDispatchEvent(puglview, &timerEvent);
}

@end

@interface PuglWindowDelegate : NSObject<NSWindowDelegate>

- (instancetype)initWithPuglWindow:(PuglWindow*)window;
- (void)detachWindow;
- (void)beginLiveResize:(NSNotification*)notification;
- (void)endLiveResize:(NSNotification*)notification;
- (void)finishFullscreenTransition:(BOOL)success fullscreen:(BOOL)fullscreen;

@end

@implementation PuglWindowDelegate {
  PuglWindow* window;
}

- (instancetype)initWithPuglWindow:(PuglWindow*)puglWindow
{
  if ((self = [super init])) {
    window = puglWindow;
  }

  return self;
}

- (void)detachWindow
{
  window = nil;
}

- (void)beginLiveResize:(NSNotification*)notification
{
  (void)notification;

  if (window && window->puglview) {
    window->puglview->resizing = true;
    [window dispatchCurrentConfiguration];
  }
}

- (void)endLiveResize:(NSNotification*)notification
{
  (void)notification;

  if (window && window->puglview) {
    window->puglview->resizing = false;
    [window dispatchCurrentConfiguration];
  }
}

- (BOOL)windowShouldClose:(id)sender
{
  (void)sender;

  if (window && window->puglview) {
    // The close callback can destroy the view and detach this delegate.
    PuglWindow* const closingWindow = [window retain];
    [self retain];
    const PuglStatus status = puglDispatchSimpleEvent(closingWindow->puglview, PUGL_CLOSE);
    [closingWindow release];
    [self release];
    return status == PUGL_SUCCESS;
  }
  return YES;
}

- (void)windowDidMove:(NSNotification*)notification
{
  (void)notification;

  [window dispatchCurrentConfiguration];
}

- (void)windowDidChangeBackingProperties:(NSNotification*)notification
{
  (void)notification;

  [window dispatchCurrentConfiguration];
}

- (void)windowDidBecomeKey:(NSNotification*)notification
{
  (void)notification;

  PuglEvent ev  = {{PUGL_FOCUS_IN, 0U}};
  ev.focus.mode = PUGL_CROSSING_NORMAL;
  if (window && window->puglview) {
    puglDispatchEvent(window->puglview, &ev);
  }
}

- (void)windowDidResignKey:(NSNotification*)notification
{
  (void)notification;

  PuglEvent ev  = {{PUGL_FOCUS_OUT, 0U}};
  ev.focus.mode = PUGL_CROSSING_NORMAL;
  if (window && window->puglview) {
    [self retain];
    [window->puglview->impl->wrapperView loseTextInputFocus];
    if (window && window->puglview) {
      puglDispatchEvent(window->puglview, &ev);
    }
    [self release];
  }
}

- (void)windowWillStartLiveResize:(NSNotification*)notification
{
  [self beginLiveResize:notification];
}

- (void)windowDidEndLiveResize:(NSNotification*)notification
{
  [self endLiveResize:notification];
}

- (void)windowWillMiniaturize:(NSNotification*)notification
{
  [self beginLiveResize:notification];
}

- (void)windowDidMiniaturize:(NSNotification*)notification
{
  [self endLiveResize:notification];
}

- (void)windowWillDeminiaturize:(NSNotification*)notification
{
  [self beginLiveResize:notification];
}

- (void)windowDidDeminiaturize:(NSNotification*)notification
{
  [self endLiveResize:notification];
}

- (void)windowWillEnterFullScreen:(NSNotification*)notification
{
  if (window) {
    window->fullscreenTransition = true;
    window->fullscreenTransitionTarget = true;
    [self beginLiveResize:notification];
  }
}

- (void)windowDidEnterFullScreen:(NSNotification*)notification
{
  (void)notification;
  [self finishFullscreenTransition:YES fullscreen:YES];
}

- (void)windowWillExitFullScreen:(NSNotification*)notification
{
  if (window) {
    window->fullscreenTransition = true;
    window->fullscreenTransitionTarget = false;
    [self beginLiveResize:notification];
  }
}

- (void)windowDidExitFullScreen:(NSNotification*)notification
{
  (void)notification;
  [self finishFullscreenTransition:YES fullscreen:NO];
}

- (void)windowDidFailToEnterFullScreen:(NSWindow*)failedWindow
{
  (void)failedWindow;
  [self finishFullscreenTransition:NO fullscreen:NO];
}

- (void)windowDidFailToExitFullScreen:(NSWindow*)failedWindow
{
  (void)failedWindow;
  [self finishFullscreenTransition:NO fullscreen:NO];
}

- (void)finishFullscreenTransition:(BOOL)success fullscreen:(BOOL)fullscreen
{
  // Dispatching the configure can retire the window and detach this delegate.
  PuglWindow* const activeWindow = [window retain];
  if (!activeWindow) {
    return;
  }

  [self retain];
  if (activeWindow->puglview) {
    if (success) {
      activeWindow->puglview->impl->fullscreen = fullscreen;
    } else {
      // The fullscreen bit is settled after a failure. Keep the other queued changes.
      activeWindow->pendingStyleMask &= ~fullscreenStyle;
    }
    activeWindow->fullscreenTransitionTarget = activeWindow->puglview->impl->fullscreen;
    activeWindow->puglview->resizing = false;
    [activeWindow dispatchConfirmedConfiguration];
  }

  activeWindow->fullscreenTransition = false;
  if (activeWindow->puglview) {
    [activeWindow->puglview->impl->drawView setNeedsDisplay:YES];
    if (activeWindow->pendingStyleMask) {
      // AppKit must finish this notification before accepting another toggle.
      [activeWindow performSelector:@selector(applyPendingFullscreenStyle:)
                         withObject:nil
                         afterDelay:0];
    }
  }
  [activeWindow release];
  [self release];
}

@end

static void
puglMacDetachWindow(PuglWindow* const window)
{
  if (window) {
    window->puglview = NULL;
    [NSObject cancelPreviousPerformRequestsWithTarget:window
                                             selector:@selector(applyPendingFullscreenStyle:)
                                               object:nil];
    [window->puglDelegate detachWindow];
    [window setDelegate:nil];
    // Retirement can run from a delegate callback. Release it after that callback unwinds.
    [window->puglDelegate autorelease];
    window->puglDelegate = nil;
  }
}

static void
puglPlatformUpdateTextInput(PuglView* const view, const bool wasEnabled)
{
  const PuglMacAutoreleaseScope pool;
  PuglWrapperView* const wrapper = [view->impl->wrapperView retain];
  if (!wrapper) {
    return;
  }

  if (wasEnabled != view->textInputEnabled) {
    [wrapper cancelTextInput:NO];
  }
  if (wrapper->puglview && wrapper->puglview->textInputEnabled) {
    [[wrapper inputContext] invalidateCharacterCoordinates];
  }
  [wrapper release];
}

static PuglWorldInternals* puglMacPrograms;

@interface PuglApplicationDelegate : NSObject <NSApplicationDelegate> {
@public
  PuglWorldInternals* pendingQuit;
  NSMenu*             installedMenu;
  NSMenuItem*         installedAppItem;
  bool                createdMainMenu;
  NSMenuItem*         aboutItem;
  NSMenuItem*         settingsItem;
  NSMenuItem*         actionsSeparator;
  NSMutableArray*     pendingFiles;
  bool                pendingReopen;
}
- (void)dispatchQuitIdle:(id)unused;
- (void)installMenu:(NSApplication*)app;
- (void)removeMenu:(NSApplication*)app;
- (void)updateMenu;
- (void)deliverPendingEvents;
@end

static PuglApplicationDelegate* puglMacApplicationDelegate;
static bool puglMacFinishedLaunching;
static thread_local bool puglMacWakeDispatched;

static PuglWorldInternals*
puglMacQueueProgramQuit(void)
{
  for (PuglWorldInternals* owner = puglMacPrograms; owner; owner = owner->nextProgram) {
    if (owner->quitRequest && owner->quitRequest(owner->quitRequestData, false)) {
      return owner;
    }
  }
  return NULL;
}

@implementation PuglApplicationDelegate

- (id)init
{
  self = [super init];
  if (self) {
    pendingFiles = [NSMutableArray new];
  }
  return self;
}

- (void)dealloc
{
  [pendingFiles release];
  [installedAppItem release];
  [installedMenu release];
  [super dealloc];
}

static NSMenuItem*
puglMacAddMenuItem(NSMenu* const menu, NSString* const title, id target,
                   const SEL action, NSString* const key, const NSEventModifierFlags modifiers)
{
  NSMenuItem* const item = [menu addItemWithTitle:title action:action keyEquivalent:key];
  [item setTarget:target];
  [item setKeyEquivalentModifierMask:modifiers];
  return item;
}

- (void)installMenu:(NSApplication*)app
{
  NSMenu* const existingMenu = [app mainMenu];
  if ([existingMenu numberOfItems]) {
    return;
  }

  NSBundle* const bundle = [NSBundle mainBundle];
  NSString* name = [bundle objectForInfoDictionaryKey:@"CFBundleDisplayName"];
  if (![name length]) {
    name = [bundle objectForInfoDictionaryKey:@"CFBundleName"];
  }
  if (![name length]) {
    name = [[NSProcessInfo processInfo] processName];
  }

  createdMainMenu = !existingMenu;
  installedMenu = existingMenu ? [existingMenu retain] : [[NSMenu alloc] initWithTitle:@""];
  installedAppItem = [[installedMenu addItemWithTitle:name action:NULL keyEquivalent:@""] retain];
  NSMenu* const menu = [[[NSMenu alloc] initWithTitle:name] autorelease];
  [installedAppItem setSubmenu:menu];

  const NSEventModifierFlags command = NSEventModifierFlagCommand;
  aboutItem = puglMacAddMenuItem(menu, [@"About " stringByAppendingString:name],
                                self, @selector(showAbout:), @"", 0);
  settingsItem = puglMacAddMenuItem(menu, @"Settings\u2026", self, @selector(showSettings:), @",", command);
  actionsSeparator = [NSMenuItem separatorItem];
  [menu addItem:actionsSeparator];
  puglMacAddMenuItem(menu, [@"Hide " stringByAppendingString:name], app, @selector(hide:), @"h", command);
  puglMacAddMenuItem(menu, @"Hide Others", app, @selector(hideOtherApplications:), @"h",
                     command | NSEventModifierFlagOption);
  puglMacAddMenuItem(menu, @"Show All", app, @selector(unhideAllApplications:), @"", 0);
  [menu addItem:[NSMenuItem separatorItem]];
  puglMacAddMenuItem(menu, [@"Quit " stringByAppendingString:name], self, @selector(quitFromMenu:), @"q", command);

  [self updateMenu];
  if (createdMainMenu) {
    [app setMainMenu:installedMenu];
  }
}

- (void)removeMenu:(NSApplication*)app
{
  // Remove only the item we installed, including when AppKit keeps an empty menu around.
  [[installedAppItem menu] removeItem:installedAppItem];
  if (createdMainMenu && [app mainMenu] == installedMenu && ![installedMenu numberOfItems]) {
    [app setMainMenu:nil];
  }
}

- (void)updateMenu
{
  const PuglWorldInternals* const owner = puglMacPrograms;
  const bool about = owner && owner->actions[(unsigned)PuglMacAppAction::About].callback;
  const bool settings = owner && owner->actions[(unsigned)PuglMacAppAction::Settings].callback;
  [aboutItem setHidden:!about];
  [settingsItem setHidden:!settings];
  [actionsSeparator setHidden:!about && !settings];
}

static bool
puglMacDispatchAppAction(PuglWorldInternals* const owner, const PuglMacAppAction action)
{
  if (owner) {
    const PuglMacActionHandler handler = owner->actions[(unsigned)action];
    if (handler.callback) {
      handler.callback(handler.userData, action);
      return true;
    }
  }
  return false;
}

- (void)showAbout:(id)sender
{
  (void)sender;
  puglMacDispatchAppAction(puglMacPrograms, PuglMacAppAction::About);
}

- (void)showSettings:(id)sender
{
  (void)sender;
  puglMacDispatchAppAction(puglMacPrograms, PuglMacAppAction::Settings);
}

- (void)quitFromMenu:(id)sender
{
  if (!puglMacQueueProgramQuit()) {
    [NSApp terminate:sender];
  }
}

static void
puglMacSendOpenFiles(PuglWorldInternals* const owner, NSArray<NSURL*>* const urls)
{
  std::vector<std::string> files;
  for (NSURL* url in urls) {
    if ([url isFileURL]) {
      if (const char* const path = [[url path] fileSystemRepresentation]) {
        files.emplace_back(path);
      }
    }
  }
  if (!files.empty()) {
    owner->openFiles(owner->openFilesData, files);
  }
}

- (void)application:(NSApplication*)app openURLs:(NSArray<NSURL*>*)urls
{
  (void)app;
  PuglWorldInternals* const owner = puglMacPrograms;
  if (owner && owner->openFiles) {
    puglMacSendOpenFiles(owner, urls);
  } else if ([urls count]) {
    [pendingFiles addObject:[[urls copy] autorelease]];
  }
}

- (void)application:(NSApplication*)app openFiles:(NSArray<NSString*>*)files
{
  // Older AppKit versions deliver document opens as paths instead of URLs.
  NSMutableArray<NSURL*>* const urls = [NSMutableArray arrayWithCapacity:[files count]];
  for (NSString* const file in files) {
    [urls addObject:[NSURL fileURLWithPath:file]];
  }
  [self application:app openURLs:urls];
  [app replyToOpenOrPrint:NSApplicationDelegateReplySuccess];
}

- (BOOL)applicationShouldHandleReopen:(NSApplication*)app hasVisibleWindows:(BOOL)visible
{
  (void)app;
  if (visible) {
    return YES;
  }
  pendingReopen = !puglMacDispatchAppAction(puglMacPrograms, PuglMacAppAction::Reopen);
  return NO;
}

- (void)deliverPendingEvents
{
  PuglWorldInternals* const owner = puglMacPrograms;
  if (owner && owner->openFiles && [pendingFiles count]) {
    NSArray* const pending = [[pendingFiles copy] autorelease];
    [pendingFiles removeAllObjects];
    for (NSArray<NSURL*>* urls in pending) {
      puglMacSendOpenFiles(owner, urls);
    }
  }
  if (pendingReopen) {
    pendingReopen = !puglMacDispatchAppAction(puglMacPrograms, PuglMacAppAction::Reopen);
  }
}

- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication*)app
{
  (void)app;

  if (pendingQuit) {
    return NSTerminateLater;
  }

  // The hook only queues work. The application callback runs after AppKit receives our reply.
  pendingQuit = puglMacQueueProgramQuit();
  if (!pendingQuit) {
    return NSTerminateNow;
  }

  // An earlier request from the application menu might already be queued.
  CFRunLoopSourceSignal(pendingQuit->wakeSource);
  CFRunLoopWakeUp(pendingQuit->runLoop);
  return NSTerminateLater;
}

- (void)dispatchQuitIdle:(id)unused
{
  (void)unused;
  if (!pendingQuit || !pendingQuit->quitIdle) {
    return;
  }

  [self retain];
  [NSObject cancelPreviousPerformRequestsWithTarget:self selector:_cmd object:nil];
  PuglWorldInternals* const owner = pendingQuit;
  const double next = owner->quitIdle(owner->quitIdleData);
  if (pendingQuit == owner && next >= 0.0) {
    [self performSelector:_cmd withObject:nil afterDelay:next inModes:@[NSModalPanelRunLoopMode]];
  }
  [self release];
}

@end

static void
puglMacRegisterProgram(PuglWorldInternals* const impl)
{
  PuglWorldInternals** tail = &puglMacPrograms;
  while (*tail) {
    tail = &(*tail)->nextProgram;
  }
  *tail = impl;

  if (!puglMacApplicationDelegate && ![impl->app delegate]) {
    puglMacApplicationDelegate = [PuglApplicationDelegate new];
    [impl->app setDelegate:puglMacApplicationDelegate];
    // Without a bundle a program starts with no place in the Dock. One that is an accessory already
    // chose to stay out of it, as a helper process of a bundled application does.
    if ([impl->app activationPolicy] == NSApplicationActivationPolicyProhibited) {
      [impl->app setActivationPolicy:NSApplicationActivationPolicyRegular];
    }
    [puglMacApplicationDelegate installMenu:impl->app];
  }
}

static bool
puglMacRespondToQuitRequest(PuglWorldInternals* const impl, const bool accept)
{
  PuglApplicationDelegate* const delegate = puglMacApplicationDelegate;
  if (!delegate || delegate->pendingQuit != impl) {
    return false;
  }

  delegate->pendingQuit = NULL;
  [NSObject cancelPreviousPerformRequestsWithTarget:delegate
                                           selector:@selector(dispatchQuitIdle:)
                                             object:nil];
  [impl->app replyToApplicationShouldTerminate:accept];
  return accept;
}

static void
puglMacUnregisterProgram(PuglWorldInternals* const impl)
{
  PuglWorldInternals** entry = &puglMacPrograms;
  while (*entry && *entry != impl) {
    entry = &(*entry)->nextProgram;
  }
  if (*entry) {
    *entry = impl->nextProgram;
  }

  puglMacRespondToQuitRequest(impl, false);
  if (!puglMacPrograms && puglMacApplicationDelegate) {
    [puglMacApplicationDelegate removeMenu:impl->app];
    if ([impl->app delegate] == puglMacApplicationDelegate) {
      [impl->app setDelegate:nil];
    }
    [puglMacApplicationDelegate autorelease];
    puglMacApplicationDelegate = nil;
  } else {
    [puglMacApplicationDelegate updateMenu];
    [puglMacApplicationDelegate deliverPendingEvents];
  }
}

static void
puglMacPerformWake(void* const info)
{
  puglMacWakeDispatched = true;
  PuglWorldInternals* const impl = (PuglWorldInternals*)info;
  if (!puglMacApplicationDelegate || puglMacApplicationDelegate->pendingQuit != impl ||
      !impl->quitIdle) {
    return;
  }

  // AppKit can wait for a termination reply in a nested loop. The outer DGL loop cannot pump its
  // queued callbacks there, so dispatch those callbacks when its wake source fires in that mode.
  const CFStringRef mode = CFRunLoopCopyCurrentMode(impl->runLoop);
  const bool modal = mode && CFEqual(mode, (CFStringRef)NSModalPanelRunLoopMode);
  if (mode) {
    CFRelease(mode);
  }
  if (modal) {
    [puglMacApplicationDelegate dispatchQuitIdle:nil];
  }
}

static void
puglPlatformSetNativeQuitRequestHandler(PuglWorld* const world,
                                       const PuglNativeQuitRequestFunc request,
                                       void* const userData,
                                       const bool PUGL_UNUSED(canDefer))
{
  if (world->type == PUGL_PROGRAM) {
    world->impl->quitRequest = request;
    world->impl->quitRequestData = userData;
    if (!request) {
      puglMacRespondToQuitRequest(world->impl, false);
    }
  }
}

static bool
puglPlatformRespondToNativeQuitRequest(PuglWorld* const world, const bool accept)
{
  return puglMacRespondToQuitRequest(world->impl, accept);
}

void
puglSetMacQuitIdleHandler(PuglWorld* const world, const PuglMacQuitIdleFunc callback, void* const userData)
{
  world->impl->quitIdle = callback;
  world->impl->quitIdleData = userData;
}

void
puglSetMacAppActionHandler(PuglWorld* const world, const PuglMacAppAction action,
                           const PuglMacAppActionFunc callback, void* const userData)
{
  const PuglMacAutoreleaseScope pool;
  world->impl->actions[(unsigned)action] = {callback, userData};
  if (world->impl == puglMacPrograms) {
    [puglMacApplicationDelegate updateMenu];
    [puglMacApplicationDelegate deliverPendingEvents];
  }
}

void
puglSetMacOpenFilesHandler(PuglWorld* const world, const PuglMacOpenFilesFunc callback, void* const userData)
{
  const PuglMacAutoreleaseScope pool;
  PuglWorldInternals* const impl = world->impl;
  impl->openFiles = callback;
  impl->openFilesData = userData;
  if (callback && impl->startupFiles) {
    NSArray<NSURL*>* const files = [impl->startupFiles autorelease];
    impl->startupFiles = nil;
    puglMacSendOpenFiles(impl, files);
  }
  if (impl == puglMacPrograms) {
    [puglMacApplicationDelegate deliverPendingEvents];
  }
}

void
puglMacCollectStartupFiles(PuglWorld* const world, const int argc, char* argv[])
{
  if (!world || !argv || world->type != PUGL_PROGRAM) {
    return;
  }

  @autoreleasepool {
    // AppKit opens the files of the process's command line as well when it finishes launching.
    if (!puglMacFinishedLaunching && puglMacApplicationDelegate &&
        [world->impl->app delegate] == puglMacApplicationDelegate) {
      [[NSUserDefaults standardUserDefaults]
        registerDefaults:@{@"NSTreatUnknownArgumentsAsOpen" : @"NO"}];
    }

    NSMutableArray<NSURL*>* const urls = [NSMutableArray array];
    NSFileManager* const manager = [NSFileManager defaultManager];
    bool positionalOnly = false;
    for (int i = 1; i < argc; ++i) {
      const char* const argument = argv[i];
      if (!argument || !argument[0]) {
        continue;
      }
      if (!positionalOnly && argument[0] == '-') {
        positionalOnly = !strcmp(argument, "--");
        continue;
      }
      NSString* const path = [manager stringWithFileSystemRepresentation:argument length:strlen(argument)];
      if (path && [manager fileExistsAtPath:path]) {
        [urls addObject:[NSURL fileURLWithPath:path]];
      }
    }
    [world->impl->startupFiles release];
    world->impl->startupFiles = [urls count] ? [urls copy] : nil;
  }
}

static bool
puglPlatformWake(const PuglWorld* const world) noexcept
{
  if (!world->impl->wakeSource) {
    return false;
  }

  CFRunLoopSourceSignal(world->impl->wakeSource);
  CFRunLoopWakeUp(world->impl->runLoop);
  return true;
}

struct PuglMacFrameClock {
  PuglWorld* world = nullptr;
  CVDisplayLinkRef link = nullptr;
  CGDirectDisplayID display = 0;
  std::atomic<uint64_t> time{0};
};

static CVReturn
puglMacDisplayLinkFrame(CVDisplayLinkRef,
                       const CVTimeStamp*,
                       const CVTimeStamp* const output,
                       CVOptionFlags,
                       CVOptionFlags*,
                       void* const data)
{
  auto* const clock = static_cast<PuglMacFrameClock*>(data);
  if ((output->flags & kCVTimeStampHostTimeValid) && output->hostTime &&
      !clock->time.exchange(output->hostTime)) {
    puglPlatformWake(clock->world);
  }
  return kCVReturnSuccess;
}

static void
puglMacStopFrameClock(PuglMacFrameClock* const clock)
{
  if (clock->link && CVDisplayLinkIsRunning(clock->link)) {
    CVDisplayLinkStop(clock->link);
  }
  clock->time.store(0);
}

static bool
puglPlatformSetFrameCallback(PuglView* const view, const bool enabled)
{
  PuglMacFrameClock*& clock = view->impl->frameClock;
  if (enabled && !clock) {
    clock = new (std::nothrow) PuglMacFrameClock;
    if (!clock) {
      return false;
    }
    clock->world = view->world;
    if (CVDisplayLinkCreateWithActiveCGDisplays(&clock->link) != kCVReturnSuccess ||
        CVDisplayLinkSetOutputCallback(clock->link, puglMacDisplayLinkFrame, clock) != kCVReturnSuccess) {
      if (clock->link) {
        CVDisplayLinkRelease(clock->link);
      }
      delete clock;
      clock = nullptr;
      return false;
    }
  } else if (!enabled && clock) {
    puglMacStopFrameClock(clock);
    CVDisplayLinkRelease(clock->link);
    delete clock;
    clock = nullptr;
  }
  return true;
}

static bool
puglPlatformTakeFrame(PuglView* const view, double& time, double& refreshRate)
{
  const PuglMacAutoreleaseScope pool;
  PuglMacFrameClock* const clock = view->impl->frameClock;
  NSView* const wrapper = view->impl->wrapperView;
  NSWindow* const window = [wrapper window];
  NSScreen* const screen = [window screen];
  if (!clock) {
    return false;
  }
  if (!screen || ![window isVisible] || [window isMiniaturized] ||
      [wrapper isHiddenOrHasHiddenAncestor] ||
      !([window occlusionState] & NSWindowOcclusionStateVisible)) {
    puglMacStopFrameClock(clock);
    return false;
  }

  const auto display = [[[screen deviceDescription] objectForKey:@"NSScreenNumber"] unsignedIntValue];
  if (clock->display != display) {
    puglMacStopFrameClock(clock);
    if (CVDisplayLinkSetCurrentCGDisplay(clock->link, display) != kCVReturnSuccess) {
      return false;
    }
    clock->display = display;
  }
  if (!CVDisplayLinkIsRunning(clock->link) && CVDisplayLinkStart(clock->link) != kCVReturnSuccess) {
    return false;
  }

  const uint64_t tick = clock->time.exchange(0);
  if (!tick) {
    return false;
  }
  const auto& base = view->world->impl->timebaseInfo;
  time = (double)tick * base.numer / base.denom / 1.0e9;
  const CVTime period = CVDisplayLinkGetNominalOutputVideoRefreshPeriod(clock->link);
  refreshRate = period.timeValue > 0 && !(period.flags & kCVTimeIsIndefinite)
                  ? (double)period.timeScale / period.timeValue : 0.0;
  return true;
}

/// Get the application for a thread without a world, where asking for it as usual would make one.
/// Other code in the process can have made it. Its events belong to the main thread.
static NSApplication*
puglMacExistingApplication(void)
{
  return [NSThread isMainThread] ? NSApp : nil;
}

static void
puglPlatformWait(PuglWorld* const* const worlds, const size_t count, const double timeout)
{
  @autoreleasepool {
    NSApplication* const app = count ? worlds[0]->impl->app : puglMacExistingApplication();
    // A peer's update or the AppKit event peek can dispatch our wake source. Give all worlds
    // another pass before blocking, even if the source did not put an event in AppKit's queue.
    if (!puglMacWakeDispatched &&
        ![app nextEventMatchingMask:NSAnyEventMask
                          untilDate:[NSDate distantPast]
                             inMode:NSDefaultRunLoopMode
                            dequeue:NO] &&
        !puglMacWakeDispatched) {
      CFRunLoopRunInMode(kCFRunLoopDefaultMode, timeout < 0.0 ? DBL_MAX : timeout, true);
    }
    puglMacWakeDispatched = false;
  }
}

/// Send the release of a key to the view that has the focus, if the application is not going to
static bool
puglMacSendKeyUp(const PuglWorldInternals* const impl, NSEvent* const event)
{
  NSResponder* const responder = [[event window] firstResponder];
  if (!([event modifierFlags] & NSEventModifierFlagCommand) ||
      ![responder isKindOfClass:[PuglWrapperView class]]) {
    return false;
  }

  PuglWrapperView* const wrapper = (PuglWrapperView*)responder;
  if (!wrapper->puglview || wrapper->puglview->world->impl != impl) {
    return false;
  }

  [wrapper keyUp:event];
  return true;
}

PuglWorldInternals*
puglInitWorldInternals(PuglWorldType type, PuglWorldFlags PUGL_UNUSED(flags))
{
  const PuglMacAutoreleaseScope pool;
  PuglWorldInternals* impl =
    (PuglWorldInternals*)calloc(1, sizeof(PuglWorldInternals));
  if (!impl) {
    return NULL;
  }

  impl->app = [NSApplication sharedApplication];

  if (mach_timebase_info(&impl->timebaseInfo)) {
    free(impl);
    return NULL;
  }

  if (type == PUGL_PROGRAM) {
    impl->runLoop = CFRunLoopGetCurrent();
    CFRetain(impl->runLoop);
    CFRunLoopSourceContext context = {};
    context.info = impl;
    context.perform = puglMacPerformWake;
    impl->wakeSource = CFRunLoopSourceCreate(NULL, 0, &context);
    if (!impl->wakeSource) {
      CFRelease(impl->runLoop);
      free(impl);
      return NULL;
    }
    CFRunLoopAddSource(impl->runLoop, impl->wakeSource, kCFRunLoopCommonModes);
    CFRunLoopAddSource(impl->runLoop, impl->wakeSource, (CFStringRef)NSModalPanelRunLoopMode);

    puglMacRegisterProgram(impl);
  }

  // The application keeps the release of a key to itself while Command is down.
  impl->keyUpMonitor = [[NSEvent
    addLocalMonitorForEventsMatchingMask:NSEventMaskKeyUp
                                 handler:^NSEvent*(NSEvent* const event) {
                                   return puglMacSendKeyUp(impl, event) ? nil : event;
                                 }] retain];

  impl->screenParametersObserver = [[[NSNotificationCenter defaultCenter]
    addObserverForName:NSApplicationDidChangeScreenParametersNotification
                object:impl->app
                 queue:nil
            usingBlock:^(NSNotification* notification) {
              (void)notification;
              ++impl->displayRevision;
              if (impl->wakeSource) {
                puglMacWakeDispatched = true;
                CFRunLoopSourceSignal(impl->wakeSource);
                CFRunLoopWakeUp(impl->runLoop);
              }
            }] retain];

  return impl;
}

void
puglFreeWorldInternals(PuglWorld* world)
{
  const PuglMacAutoreleaseScope pool;
  if (world->impl->wakeSource) {
    if (world->impl->eventPumpAlive) {
      *world->impl->eventPumpAlive = false;
    }
    puglMacUnregisterProgram(world->impl);
    CFRunLoopSourceInvalidate(world->impl->wakeSource);
    CFRelease(world->impl->wakeSource);
    CFRelease(world->impl->runLoop);
  }

  if (world->impl->keyUpMonitor) {
    [NSEvent removeMonitor:world->impl->keyUpMonitor];
    [world->impl->keyUpMonitor release];
  }

  [[NSNotificationCenter defaultCenter] removeObserver:world->impl->screenParametersObserver];
  [world->impl->screenParametersObserver release];

  [world->impl->startupFiles release];
  free(world->impl);
}

void*
puglGetNativeWorld(PuglWorld* world)
{
  return world->impl->app;
}

PuglInternals*
puglInitViewInternals(PuglWorld* PUGL_UNUSED(world))
{
  const PuglMacAutoreleaseScope pool;
  PuglInternals* impl = (PuglInternals*)calloc(1, sizeof(PuglInternals));

  if (impl) {
    impl->cursor = [[NSCursor arrowCursor] retain];
  }

  return impl;
}

static NSLayoutConstraint*
puglConstraint(const id                item,
               const NSLayoutAttribute attribute,
               const NSLayoutRelation  relation,
               const float             constant)
{
  return [NSLayoutConstraint constraintWithItem:item
                                      attribute:attribute
                                      relatedBy:relation
                                         toItem:nil
                                      attribute:NSLayoutAttributeNotAnAttribute
                                     multiplier:1.0
                                       constant:(CGFloat)constant];
}

PuglStatus
puglApplySizeHint(PuglView* const view, const PuglSizeHint hint)
{
  const PuglSpan width  = view->sizeHints[hint].width;
  const PuglSpan height = view->sizeHints[hint].height;
  if (!puglIsValidArea(view->sizeHints[hint])) {
    if (hint == PUGL_MAX_SIZE && !width && !height) {
      [view->impl->window setContentMaxSize:NSMakeSize(FLT_MAX, FLT_MAX)];
      return PUGL_SUCCESS;
    }
    return PUGL_FAILURE;
  }

  switch (hint) {
  case PUGL_DEFAULT_SIZE:
  case PUGL_CURRENT_SIZE:
    break;

  case PUGL_MIN_SIZE:
    [view->impl->window setContentMinSize:sizePoints(view, width, height)];
    break;

  case PUGL_MAX_SIZE:
    [view->impl->window setContentMaxSize:sizePoints(view, width, height)];
    break;

  case PUGL_FIXED_ASPECT:
    [view->impl->window setContentAspectRatio:sizePoints(view, width, height)];
    break;

  case PUGL_MIN_ASPECT:
  case PUGL_MAX_ASPECT:
    break;
  }

  return PUGL_SUCCESS;
}

static PuglStatus
puglUpdateSizeHints(PuglView* const view)
{
  for (unsigned i = 0U; i < PUGL_NUM_SIZE_HINTS; ++i) {
    puglApplySizeHint(view, (PuglSizeHint)i);
  }
  return PUGL_SUCCESS;
}

PuglPoint
puglGetAncestorCenter(const PuglView* const view)
{
  const NSScreen* const screen = viewScreen(view);
  const NSRect          boundsPt =
    rectFromScreen(screen,
                   view->transientParent
                     ? [[(const NSView*)view->transientParent window] frame]
                     : [screen frame]);

  const NSRect    boundsPx = nsRectFromPoints(view, boundsPt);
  const PuglPoint center   = {
    (PuglCoord)(boundsPx.origin.x + (boundsPx.size.width / 2.0)),
    (PuglCoord)(boundsPx.origin.y + (boundsPx.size.height / 2.0))};
  return center;
}

PuglStatus
puglRealize(PuglView* view)
{
  const PuglMacAutoreleaseScope pool;
  PuglInternals* impl = view->impl;
  PuglStatus     st   = PUGL_SUCCESS;

  // Ensure that we're unrealized
  if (impl->wrapperView) {
    return PUGL_FAILURE;
  }

  // Check that the basic required configuration has been done
  if ((st = puglPreRealize(view))) {
    return st;
  }

  // An embedded view is sized in the backing pixels of its parent, so the
  // conversion to points has to use the parent's scale and screen, not the main
  // one's. A top-level window takes the scale of the screen it will be placed
  // on, and is checked against its own once it exists (see below).
  const double scaleFactor = viewScaleFactor(view);

  // Getting depth from the display mode seems tedious, just set usual values
  puglEnsureHint(view, PUGL_RED_BITS, 8);
  puglEnsureHint(view, PUGL_GREEN_BITS, 8);
  puglEnsureHint(view, PUGL_BLUE_BITS, 8);
  puglEnsureHint(view, PUGL_ALPHA_BITS, 8);

  CGDirectDisplayID displayId = CGMainDisplayID();
  CGDisplayModeRef  mode      = CGDisplayCopyDisplayMode(displayId);

  // Try to get refresh rate from mode (usually fails)
  view->hints[PUGL_REFRESH_RATE] = (int)CGDisplayModeGetRefreshRate(mode);

  CGDisplayModeRelease(mode);
  if (view->hints[PUGL_REFRESH_RATE] == 0) {
    // Get refresh rate from a display link
    // TODO: Keep and actually use the display link for something?
    CVDisplayLinkRef link;
    CVDisplayLinkCreateWithCGDisplay(displayId, &link);

    const CVTime p = CVDisplayLinkGetNominalOutputVideoRefreshPeriod(link);
    const double r = p.timeScale / (double)p.timeValue;
    view->hints[PUGL_REFRESH_RATE] = (int)lrint(r);

    CVDisplayLinkRelease(link);
  }

  // Get the initial size and position from the defaults or last configuration
  const PuglArea  size = puglGetInitialSize(view);
  const PuglPoint pos  = puglGetInitialPosition(view, size);

  // Explicit top-level positions are desktop coordinates, independent of the window's backing scale.
  const PuglPoint defaultPos = view->positionHints[PUGL_DEFAULT_POSITION];
  const bool hasDesktopPosition = !view->parent &&
    (view->lastConfigure.type == PUGL_CONFIGURE || puglIsValidPosition(defaultPos.x, defaultPos.y));
  const NSScreen* const positionScreen = hasDesktopPosition ? [[NSScreen screens] firstObject]
                                                            : viewScreen(view);
  const double positionScale = hasDesktopPosition ? desktopPositionScale(positionScreen) : scaleFactor;
  NSRect framePt = NSMakeRect(pos.x / positionScale,
                              pos.y / positionScale,
                              size.width / scaleFactor,
                              size.height / scaleFactor);

  // Create wrapper view to handle input
  impl->lastDispatchedFocus     = false;
  impl->wrapperView             = [PuglWrapperView alloc];
  impl->wrapperView->puglview   = view;
  impl->wrapperView->userTimers = [[NSMutableDictionary alloc] init];
  impl->wrapperView->markedText = [[NSMutableAttributedString alloc] init];
  [impl->wrapperView setAutoresizesSubviews:YES];
  [impl->wrapperView initWithFrame:framePt];

  [impl->wrapperView
    addConstraint:puglConstraint(impl->wrapperView,
                                 NSLayoutAttributeWidth,
                                 NSLayoutRelationGreaterThanOrEqual,
                                 view->sizeHints[PUGL_MIN_SIZE].width)];

  [impl->wrapperView
    addConstraint:puglConstraint(impl->wrapperView,
                                 NSLayoutAttributeHeight,
                                 NSLayoutRelationGreaterThanOrEqual,
                                 view->sizeHints[PUGL_MIN_SIZE].height)];

  if (puglIsValidArea(view->sizeHints[PUGL_MAX_SIZE])) {
    [impl->wrapperView
      addConstraint:puglConstraint(impl->wrapperView,
                                   NSLayoutAttributeWidth,
                                   NSLayoutRelationLessThanOrEqual,
                                   view->sizeHints[PUGL_MAX_SIZE].width)];

    [impl->wrapperView
      addConstraint:puglConstraint(impl->wrapperView,
                                   NSLayoutAttributeHeight,
                                   NSLayoutRelationLessThanOrEqual,
                                   view->sizeHints[PUGL_MAX_SIZE].height)];
  }

  // Create draw view to be rendered to
  if ((st = view->backend->configure(view)) ||
      (st = view->backend->create(view))) {
    return st;
  }

  // Add draw view to wrapper view
  [impl->wrapperView addSubview:impl->drawView];
  [impl->drawView setFrame:[impl->wrapperView bounds]];
  [impl->wrapperView setHidden:NO];
  [impl->drawView setHidden:NO];

  if (view->parent) {
    NSView* pview = (NSView*)view->parent;
    [pview addSubview:impl->wrapperView];
    [impl->drawView setHidden:NO];
    [[impl->drawView window] makeFirstResponder:impl->wrapperView];
  } else {
    unsigned style =
      (NSClosableWindowMask | NSTitledWindowMask | NSMiniaturizableWindowMask);
    if (view->hints[PUGL_RESIZABLE]) {
      style |= NSResizableWindowMask;
    }

    PuglWindow* window = [[[PuglWindow alloc]
      initWithContentRect:rectToScreen(positionScreen, framePt)
                styleMask:style
                  backing:NSBackingStoreBuffered
                    defer:NO] retain];

    window->puglview = view;
    impl->window     = window;
    [window setContentSize:framePt.size];

    const char* const title = view->strings[PUGL_WINDOW_TITLE];
    if (title) {
      NSString* titleString =
        [[NSString alloc] initWithBytes:title
                                 length:strlen(title)
                               encoding:NSUTF8StringEncoding];

      [window setTitle:titleString];
    }

    window->puglDelegate = [[PuglWindowDelegate alloc] initWithPuglWindow:window];
    [window setDelegate:window->puglDelegate];

    // From here on every conversion reads the window's own backing scale. If
    // AppKit backed the window differently from the screen predicted above,
    // redo the conversion with the window's factor, or the configure event
    // would report the size scaled by the ratio of the two.
    const double windowScaleFactor = viewScaleFactor(view);
    if (windowScaleFactor != scaleFactor) {
      framePt.size = NSMakeSize(size.width / windowScaleFactor, size.height / windowScaleFactor);
      if (!hasDesktopPosition) {
        framePt.origin = NSMakePoint(pos.x / windowScaleFactor, pos.y / windowScaleFactor);
      }
    }

    // Set window frame
    const NSRect screenPt = rectToScreen(positionScreen, framePt);
    const NSRect winFrame = [impl->window frameRectForContentRect:screenPt];
    [impl->window setFrame:winFrame display:NO];

    // Resize views and move them to (0, 0)
    const NSRect sizePt = {{0, 0}, {framePt.size.width, framePt.size.height}};
    [impl->wrapperView setFrame:sizePt];
    [impl->drawView setFrame:[impl->wrapperView bounds]];

    puglSetTransientParent(view, view->transientParent);
    puglUpdateSizeHints(view);

    [window setContentView:impl->wrapperView];
    [view->world->impl->app activateIgnoringOtherApps:YES];
    [window makeFirstResponder:impl->wrapperView];
    [window makeKeyAndOrderFront:window];
    [impl->window setIsVisible:NO];
  }

  [impl->wrapperView updateTrackingAreas];

  return puglDispatchSimpleEvent(view, PUGL_REALIZE);
}

PuglStatus
puglUnrealize(PuglView* const view)
{
  PuglInternals* const impl = view->impl;
  if (!impl || !impl->wrapperView) {
    return PUGL_FAILURE;
  }

  puglDispatchSimpleEvent(view, PUGL_UNREALIZE);
  puglMacDetachWindow(impl->window);
  [impl->wrapperView detachPuglView];

  if (view->backend) {
    view->backend->destroy(view);
  }

  if (impl->wrapperView) {
    [impl->wrapperView removeFromSuperview];
  }

  if (impl->window &&
      !puglMacDropDefersClose(impl->wrapperView, impl->window)) {
    [impl->window close];
  }

  if (impl->wrapperView) {
    [impl->wrapperView release];
    impl->wrapperView = NULL;
  }

  if (impl->window) {
    [impl->window release];
    impl->window = NULL;
  }
  impl->fullscreen = false;

  memset(&view->lastConfigure, 0, sizeof(PuglConfigureEvent));
  return PUGL_SUCCESS;
}

PuglStatus
puglShow(PuglView* view, const PuglShowCommand command)
{
  const PuglMacAutoreleaseScope pool;
  PuglInternals* impl = view->impl;
  PuglStatus     st   = impl->wrapperView ? PUGL_SUCCESS : puglRealize(view);
  if (st || !impl->wrapperView) {
    return st;
  }

  if (view->parent) {
    [impl->wrapperView setHidden:NO];
    [impl->drawView setNeedsDisplay:YES];
  }

  NSWindow* const window = [impl->wrapperView window];
  if ((!view->parent || command != PUGL_SHOW_PASSIVE) && ![window isVisible]) {
    [window setIsVisible:YES];
    [impl->drawView setNeedsDisplay:YES];
  }

  switch (command) {
  case PUGL_SHOW_PASSIVE:
    break;
  case PUGL_SHOW_RAISE:
    [window orderFront:impl->wrapperView];
    break;
  case PUGL_SHOW_FORCE_RAISE:
    [window orderFrontRegardless];
    break;
  }

  return view->parent ? dispatchCurrentChildViewConfiguration(view)
                      : PUGL_SUCCESS;
}

PuglStatus
puglHide(PuglView* view)
{
  const PuglMacAutoreleaseScope pool;
  NSView* const wrapper = view->impl->wrapperView;
  if (view->parent && wrapper) {
    NSWindow* const window = [wrapper window];
    NSResponder* const responder = [window firstResponder];
    if ([responder isKindOfClass:[NSView class]] &&
        [(NSView*)responder isDescendantOf:wrapper]) {
      if (![window makeFirstResponder:[wrapper superview]]) {
        [window makeFirstResponder:nil];
      }
    }

    [wrapper setHidden:YES];
    return dispatchCurrentChildViewConfiguration(view);
  }

  [view->impl->window setIsVisible:NO];
  return PUGL_SUCCESS;
}

void
puglFreeViewInternals(PuglView* view)
{
  if (view) {
    if (view->impl) {
      puglPlatformSetFrameCallback(view, false);
      puglMacDetachWindow(view->impl->window);
      [view->impl->wrapperView detachPuglView];
    }
    if (view->backend) {
      view->backend->destroy(view);
    }

    if (view->impl) {
      if (view->impl->wrapperView) {
        [view->impl->wrapperView removeFromSuperview];
      }

      if (view->impl->window &&
          !puglMacDropDefersClose(view->impl->wrapperView,
                                  view->impl->window)) {
        [view->impl->window close];
      }

      if (view->impl->wrapperView) {
        [view->impl->wrapperView release];
      }

      if (view->impl->window) {
        [view->impl->window release];
      }

      [view->impl->fileDragEvent release];
      view->impl->fileDragEvent = nil;
      [view->impl->cursor release];
      free(view->impl);
    }
  }
}

PuglStatus
puglGrabFocus(PuglView* view)
{
  NSWindow* window = [view->impl->wrapperView window];

  [window makeKeyWindow];
  [window makeFirstResponder:view->impl->wrapperView];
  return PUGL_SUCCESS;
}

bool
puglHasFocus(const PuglView* view)
{
  PuglInternals* const impl = view->impl;

  return ([[impl->wrapperView window] isKeyWindow] &&
          [[impl->wrapperView window] firstResponder] == impl->wrapperView);
}

static bool
styleIsMaximized(const PuglViewStyleFlags flags)
{
  return (flags & PUGL_VIEW_STYLE_TALL) && (flags & PUGL_VIEW_STYLE_WIDE);
}

static PuglStatus
requestViewStyle(PuglView* const view,
                 const PuglViewStyleFlags flags,
                 const PuglViewStyleFlags requested)
{
  PuglWindow* const window = view->impl->window;
  if (!window) {
    return PUGL_FAILURE;
  }

  const PuglViewStyleFlags oldFlags = puglGetViewStyle(view);
  const bool isFullscreen = view->impl->fullscreen;
  const bool nativeTarget = window->fullscreenTransition ? window->fullscreenTransitionTarget
                                                         : isFullscreen;
  const PuglViewStyleFlags nativeStyle = (oldFlags & ~fullscreenStyle) |
    (nativeTarget ? fullscreenStyle : 0U);
  const PuglViewStyleFlags pending = (nativeStyle & ~window->pendingStyleMask) |
    (window->pendingStyle & window->pendingStyleMask);
  const PuglViewStyleFlags desired = (pending & ~requested) | (flags & requested);
  const bool fullscreen = desired & fullscreenStyle;
  const bool newMaximized = styleIsMaximized(desired);
  if (fullscreen &&
      (isFullscreen || window->fullscreenTransition || (pending & fullscreenStyle)) &&
      newMaximized != styleIsMaximized(oldFlags)) {
    return PUGL_UNSUPPORTED;
  }

  if (window->fullscreenTransition || window->pendingStyleMask) {
    window->pendingStyle = (window->pendingStyle & ~requested) | (flags & requested);
    window->pendingStyleMask |= requested;
    return PUGL_SUCCESS;
  }

  if (fullscreen != isFullscreen) {
    if (fullscreen && (![window isVisible] || [window isMiniaturized])) {
      return PUGL_BAD_CALL;
    }
    window->pendingStyle = flags;
    window->pendingStyleMask = requested & ~fullscreenStyle;
    window->fullscreenTransitionTarget = fullscreen;
    window->fullscreenTransition = true;
    [window toggleFullScreen:nil];
    return PUGL_SUCCESS;
  }

  for (uint32_t mask = 1U; mask <= PUGL_MAX_VIEW_STYLE_FLAG; mask <<= 1U) {
    const bool oldValue = oldFlags & mask;
    const bool newValue = desired & mask;
    if (!(requested & mask) || oldValue == newValue) {
      continue;
    }

    switch (mask) {
    case PUGL_VIEW_STYLE_MODAL:
    case PUGL_VIEW_STYLE_TALL:
    case PUGL_VIEW_STYLE_WIDE:
    case PUGL_VIEW_STYLE_FULLSCREEN:
      break;

    case PUGL_VIEW_STYLE_HIDDEN:
      if (newValue) {
        [window miniaturize:window];
      } else {
        [window deminiaturize:window];
      }
      break;

    case PUGL_VIEW_STYLE_ABOVE:
    case PUGL_VIEW_STYLE_BELOW:
      break;

    case PUGL_VIEW_STYLE_DEMANDING:
      if (![window isKeyWindow]) {
        [view->world->impl->app requestUserAttention:NSInformationalRequest];
      }
      break;

    case PUGL_VIEW_STYLE_RESIZING:
    case PUGL_VIEW_STYLE_MAPPED:
      break;
    }
  }

  // Handle maximization (MacOS doesn't have tall/wide styles)
  const bool oldMaximized = [window isZoomed];
  if (!fullscreen && (requested & (PUGL_VIEW_STYLE_TALL | PUGL_VIEW_STYLE_WIDE)) &&
      oldMaximized != newMaximized) {
    [window zoom:window];
    [window dispatchCurrentConfiguration];
  }

  return PUGL_SUCCESS;
}

PuglStatus
puglMacRequestViewStyle(PuglView* const view,
                        const PuglViewStyleFlags flags,
                        const PuglViewStyleFlags requested)
{
  return requestViewStyle(view, flags, requested);
}

PuglStatus
puglSetViewStyle(PuglView* const view, const PuglViewStyleFlags flags)
{
  return requestViewStyle(view, flags, (PUGL_MAX_VIEW_STYLE_FLAG << 1U) - 1U);
}

PuglStatus
puglStartTimer(PuglView* view, uintptr_t id, double timeout)
{
  const PuglMacAutoreleaseScope pool;
  puglStopTimer(view, id);

  NSNumber* idNumber = [NSNumber numberWithUnsignedLong:id];

  NSTimer* timer = [NSTimer timerWithTimeInterval:timeout
                                           target:view->impl->wrapperView
                                         selector:@selector(timerTick:)
                                         userInfo:idNumber
                                          repeats:YES];

  [[NSRunLoop currentRunLoop] addTimer:timer forMode:NSRunLoopCommonModes];

  view->impl->wrapperView->userTimers[idNumber] = timer;

  return PUGL_SUCCESS;
}

PuglStatus
puglStopTimer(PuglView* view, uintptr_t id)
{
  const PuglMacAutoreleaseScope pool;
  NSNumber* idNumber = [NSNumber numberWithUnsignedLong:id];
  NSTimer*  timer    = view->impl->wrapperView->userTimers[idNumber];

  if (timer) {
    [view->impl->wrapperView->userTimers removeObjectForKey:timer];
    [timer invalidate];
    return PUGL_SUCCESS;
  }

  return PUGL_UNKNOWN_ERROR;
}

PuglStatus
puglSendEvent(PuglView* view, const PuglEvent* event)
{
  if (!view->impl->window || view->world->state == PUGL_WORLD_EXPOSING) {
    return PUGL_FAILURE;
  }

  if (event->type == PUGL_CLIENT) {
    PuglEvent copiedEvent = *event;

    CFRunLoopObserverRef observer = CFRunLoopObserverCreateWithHandler(
      NULL,
      kCFRunLoopBeforeSources,
      false,
      0,
      ^(CFRunLoopObserverRef ref, CFRunLoopActivity activity) {
        (void)ref;
        (void)activity;
        puglDispatchEvent(view, &copiedEvent);
      });

    CFRunLoopAddObserver(CFRunLoopGetMain(), observer, kCFRunLoopCommonModes);
    CFRelease(observer);
    return PUGL_SUCCESS;
  }

  if (event->type == PUGL_CLOSE) {
    [view->impl->window close];
    return PUGL_SUCCESS;
  }

  return PUGL_UNSUPPORTED;
}

PuglStatus
puglUpdate(PuglWorld* world, const double timeout)
{
  @autoreleasepool {
    const PuglWorldState startState = world->state;
    if (startState == PUGL_WORLD_IDLE) {
      world->state = PUGL_WORLD_UPDATING;
    } else if (startState != PUGL_WORLD_RECURSING) {
      return PUGL_BAD_CALL;
    }

    if (world->type == PUGL_PROGRAM) {
      bool alive = true;
      world->impl->eventPumpAlive = &alive;
      NSApplication* const app = world->impl->app;
      if (!puglMacFinishedLaunching && puglMacApplicationDelegate &&
          [app delegate] == puglMacApplicationDelegate) {
        puglMacFinishedLaunching = true;
        [app finishLaunching];
      }

      NSDate* date =
        ((timeout < 0) ? [NSDate distantFuture]
                       : [NSDate dateWithTimeIntervalSinceNow:timeout]);

      while (alive) {
        NSEvent* const ev = [app nextEventMatchingMask:NSAnyEventMask
                                             untilDate:date
                                                inMode:NSDefaultRunLoopMode
                                               dequeue:YES];
        if (!ev || !alive) {
          break;
        }
        [app sendEvent:ev];

        if (timeout < 0) {
          // Now that we've got an event, mark the date to avoid looping forever
          date = [NSDate date];
        }
      }
      if (!alive) {
        return PUGL_SUCCESS;
      }
      world->impl->eventPumpAlive = NULL;
    }

    for (size_t i = 0; i < world->numViews; ++i) {
      PuglView* const view = world->views[i];

      // Embedded views do not use Pugl's window delegate for focus events.
      if (view->parent && view->stage >= PUGL_VIEW_STAGE_REALIZED &&
          view->impl->wrapperView) {
        const bool focused = puglHasFocus(view);
        if (focused != view->impl->lastDispatchedFocus) {
          view->impl->lastDispatchedFocus = focused;
          if (!focused) {
            PuglWrapperView* const wrapper = [view->impl->wrapperView retain];
            [wrapper loseTextInputFocus];
            const bool attached = wrapper->puglview == view;
            [wrapper release];
            if (!attached) {
              continue;
            }
          }
          PuglEvent ev = {{focused ? PUGL_FOCUS_IN : PUGL_FOCUS_OUT, 0U}};
          ev.focus.mode = PUGL_CROSSING_NORMAL;
          puglDispatchEvent(view, &ev);
        }
      }

      if (view->stage < PUGL_VIEW_STAGE_REALIZED || !view->impl->wrapperView ||
          !view->impl->drawView) {
        continue;
      }

      if ([[view->impl->drawView window] isVisible]) {
        puglDispatchSimpleEvent(view, PUGL_UPDATE);
      }

      // Core Animation draws a view that has a layer. displayIfNeeded leaves the
      // layer of an OpenGL view marked, so the view would be drawn twice.
      if (![view->impl->drawView layer]) {
        [view->impl->drawView displayIfNeeded];
      }
    }

    world->state = startState;
  }

  return PUGL_SUCCESS;
}

double
puglGetTime(const PuglWorld* world)
{
  const struct mach_timebase_info base   = world->impl->timebaseInfo;
  const double                    rate   = (1.0E9 / base.numer) * base.denom;
  const double                    period = 1.0 / rate;

  return (double)mach_absolute_time() * period;
}

PuglStatus
puglObscureView(PuglView* view)
{
  if (view->world->state == PUGL_WORLD_EXPOSING) {
    return PUGL_BAD_CALL;
  }

  [view->impl->drawView setNeedsDisplay:YES];
  return PUGL_SUCCESS;
}

PuglStatus
puglObscureRegion(PuglView*      view,
                  const int      x,
                  const int      y,
                  const unsigned width,
                  const unsigned height)
{
  if (view->world->state == PUGL_WORLD_EXPOSING) {
    return PUGL_BAD_CALL;
  }

  if (!puglIsValidPosition(x, y) || !puglIsValidSize(width, height)) {
    return PUGL_BAD_PARAMETER;
  }

  const PuglSpan viewHeight = view->lastConfigure.height;

  const int      cx = MAX(0, x);
  const int      cy = MAX(0, viewHeight - y - (int)height);
  const unsigned cw = MIN(view->lastConfigure.width, width);
  const unsigned ch = MIN(view->lastConfigure.height, height);

  if (cw == view->lastConfigure.width && ch == view->lastConfigure.height) {
    [view->impl->drawView setNeedsDisplay:YES];
  } else {
    const NSRect rectPx = NSMakeRect(cx, cy, cw, ch);

    [view->impl->drawView setNeedsDisplayInRect:nsRectToPoints(view, rectPx)];
  }

  return PUGL_SUCCESS;
}

PuglNativeView
puglGetNativeView(const PuglView* view)
{
  return (PuglNativeView)view->impl->wrapperView;
}

PuglStatus
puglApplyViewString(PuglView* const      view,
                    const PuglStringHint key,
                    const char* const    value)
{
  if (!view->impl->window) {
    return PUGL_SUCCESS;
  }

  switch (key) {
  case PUGL_APPLICATION_NAME:
  case PUGL_CLASS_NAME:
    return PUGL_UNSUPPORTED;

  case PUGL_WINDOW_TITLE:
    if (view->impl->window) {
      NSString* const titleString =
        [[NSString alloc] initWithBytes:value
                                 length:strlen(value)
                               encoding:NSUTF8StringEncoding];

      [view->impl->window setTitle:titleString];
    }
    break;
  }

  return PUGL_SUCCESS;
}

double
puglGetScaleFactor(const PuglView* const view)
{
  return viewScaleFactor(view);
}

PuglStatus
puglSetWindowPosition(PuglView* const view, const int x, const int y)
{
  PuglInternals* const impl = view->impl;

  if (impl->window) {
    // A saved position uses the primary screen scale, even on a differently scaled display.
    NSScreen* const primaryScreen = [[NSScreen screens] firstObject];
    const double positionScale = desktopPositionScale(primaryScreen);
    NSRect contentPt = [impl->window contentRectForFrameRect:[impl->window frame]];
    contentPt.origin = NSMakePoint(x / positionScale, y / positionScale);
    const NSRect screenPt = rectToScreen(primaryScreen, contentPt);
    const NSRect framePt = [impl->window frameRectForContentRect:screenPt];
    [impl->window setFrameOrigin:framePt.origin];
    return [impl->window dispatchCurrentConfiguration];
  }

  // Set wrapper view origin
  const NSRect contentPt = nsRectToPoints(view, NSMakeRect(x, y, 0, 0));
  [impl->wrapperView setFrameOrigin:contentPt.origin];

  // Dispatch new configuration
  return dispatchCurrentChildViewConfiguration(view);
}

PuglStatus
puglSetWindowSize(PuglView* const view,
                  const unsigned  width,
                  const unsigned  height)
{
  PuglInternals* const impl = view->impl;

  // Set wrapper view size
  const double scaleFactor = viewScaleFactor(view);
  const CGSize frameSizePt = {width / scaleFactor, height / scaleFactor};
  [impl->wrapperView setFrameSize:frameSizePt];

  // The draw view is in the wrapper's point-space coordinate system. Deriving
  // its size independently from backing pixels can choose a different screen
  // scale while the embedded view is not attached to a window.
  [impl->drawView setFrame:[impl->wrapperView bounds]];

  if (impl->window) {
    NSRect contentPt = [impl->window contentRectForFrameRect:[impl->window frame]];
    contentPt.origin.y += contentPt.size.height - frameSizePt.height;
    contentPt.size = frameSizePt;

    // Resize window to fit new content rect
    const NSRect winFrame = [impl->window frameRectForContentRect:contentPt];
    [impl->window setFrame:winFrame display:NO];
    return [impl->window dispatchCurrentConfiguration];
  }

  // Dispatch new configuration
  return dispatchCurrentChildViewConfiguration(view);
}

PuglStatus
puglSetTransientParent(PuglView* view, PuglNativeView parent)
{
  if (view->parent) {
    return PUGL_FAILURE;
  }

  view->transientParent = parent;

  if (parent && view->impl->window) {
    NSWindow* parentWindow = [(NSView*)parent window];
    if (parentWindow) {
      [parentWindow addChildWindow:view->impl->window ordered:NSWindowAbove];
      return PUGL_SUCCESS;
    }
  }

  return PUGL_FAILURE;
}

PuglStatus
puglPaste(PuglView* const view)
{
  const PuglDataOfferEvent offer = {
    PUGL_DATA_OFFER,
    0U,
    puglGetTime(view->world),
  };

  PuglEvent offerEvent;
  offerEvent.offer = offer;
  puglDispatchEvent(view, &offerEvent);
  return PUGL_SUCCESS;
}

uint32_t
puglGetNumClipboardTypes(const PuglView* PUGL_UNUSED(view))
{
  NSPasteboard* const pasteboard = [NSPasteboard generalPasteboard];

  return pasteboard ? (uint32_t)[[pasteboard types] count] : 0;
}

const char*
puglGetClipboardType(const PuglView* PUGL_UNUSED(view),
                     const uint32_t  typeIndex)
{
  NSPasteboard* const pasteboard = [NSPasteboard generalPasteboard];
  if (!pasteboard) {
    return NULL;
  }

  const NSArray<NSPasteboardType>* const types = [pasteboard types];
  if (typeIndex >= [types count]) {
    return NULL;
  }

  NSString* const uti      = [types objectAtIndex:typeIndex];
  NSString* const mimeType = mimeTypeForUti(uti);

  // FIXME: lifetime?
  return mimeType ? [mimeType UTF8String] : [uti UTF8String];
}

PuglStatus
puglAcceptOffer(PuglView* const                 view,
                const PuglDataOfferEvent* const PUGL_UNUSED(offer),
                const uint32_t                  typeIndex)
{
  NSPasteboard* const pasteboard = [NSPasteboard generalPasteboard];
  if (!pasteboard) {
    return PUGL_UNKNOWN_ERROR;
  }

  const NSArray<NSPasteboardType>* const types = [pasteboard types];
  if (typeIndex >= [types count]) {
    return PUGL_BAD_PARAMETER;
  }

  const double        now  = puglGetTime(view->world);
  const PuglDataEvent data = {PUGL_DATA, 0U, now, typeIndex};

  PuglEvent dataEvent;
  dataEvent.data = data;
  return puglDispatchEvent(view, &dataEvent);
}

const void*
puglGetClipboard(PuglView* const PUGL_UNUSED(view),
                 const uint32_t  typeIndex,
                 size_t* const   len)
{
  *len = 0;

  NSPasteboard* const pasteboard = [NSPasteboard generalPasteboard];
  if (!pasteboard) {
    return NULL;
  }

  const NSArray<NSPasteboardType>* const types = [pasteboard types];
  if (typeIndex >= [types count]) {
    return NULL;
  }

  NSString* const     uti  = [types objectAtIndex:typeIndex];
  const NSData* const data = [pasteboard dataForType:uti];

  *len = [data length];
  return [data bytes];
}

static NSCursor*
extendedCursor(const SEL cursorSelector)
{
  if (cursorSelector && [NSCursor respondsToSelector:cursorSelector]) {
    const id object = [NSCursor performSelector:cursorSelector];
    if ([object isKindOfClass:[NSCursor class]]) {
      return (NSCursor*)object;
    }
  }

  return NULL;
}

static NSCursor*
emptyCursor(void)
{
  // MacOS has no "no cursor" constant, so hiding means a cursor with nothing
  // in it. [NSCursor hide] would have to be balanced against the whole
  // application, while this stays a property of the view like any other cursor.
  static NSCursor* cursor = NULL;

  if (!cursor) {
    NSBitmapImageRep* const rep =
      [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
                                              pixelsWide:1
                                              pixelsHigh:1
                                           bitsPerSample:8
                                         samplesPerPixel:4
                                                hasAlpha:YES
                                                isPlanar:NO
                                          colorSpaceName:NSDeviceRGBColorSpace
                                             bytesPerRow:4
                                            bitsPerPixel:32];

    if (!rep) {
      return NULL;
    }

    memset([rep bitmapData], 0, 4);

    NSImage* const image = [[NSImage alloc] initWithSize:NSMakeSize(1, 1)];
    [image addRepresentation:rep];

    cursor = [[NSCursor alloc] initWithImage:image hotSpot:NSMakePoint(0, 0)];

    [image release];
    [rep release];
  }

  return cursor;
}

static NSCursor*
puglGetNsCursor(const PuglCursor cursor)
{
  switch (cursor) {
  case PUGL_CURSOR_ARROW:
    return [NSCursor arrowCursor];
  case PUGL_CURSOR_CARET:
    return [NSCursor IBeamCursor];
  case PUGL_CURSOR_CROSSHAIR:
    return [NSCursor crosshairCursor];
  case PUGL_CURSOR_HAND:
    return [NSCursor pointingHandCursor];
  case PUGL_CURSOR_NO:
    return [NSCursor operationNotAllowedCursor];
  case PUGL_CURSOR_LEFT_RIGHT:
    return [NSCursor resizeLeftRightCursor];
  case PUGL_CURSOR_UP_DOWN:
    return [NSCursor resizeUpDownCursor];
  case PUGL_CURSOR_UP_LEFT_DOWN_RIGHT:
    return extendedCursor(@selector(_windowResizeNorthWestSouthEastCursor));
  case PUGL_CURSOR_UP_RIGHT_DOWN_LEFT:
    return extendedCursor(@selector(_windowResizeNorthEastSouthWestCursor));
  case PUGL_CURSOR_ALL_SCROLL:
    return [NSCursor closedHandCursor];
  case PUGL_CURSOR_NONE:
    return emptyCursor();
  case PUGL_CURSOR_GRAB:
    return [NSCursor openHandCursor];
  case PUGL_CURSOR_GRABBING:
    return [NSCursor closedHandCursor];
  }

  return NULL;
}

PuglStatus
puglSetCursor(PuglView* view, PuglCursor cursor)
{
  const PuglMacAutoreleaseScope pool;
  PuglInternals* const impl = view->impl;
  NSCursor* const      cur  = puglGetNsCursor(cursor);
  if (!cur) {
    return PUGL_FAILURE;
  }

  [cur retain];
  [impl->cursor release];
  impl->cursor = cur;

  if (impl->mouseTracked) {
    [cur set];
  }

  return PUGL_SUCCESS;
}

PuglStatus
puglSetClipboard(PuglView*         PUGL_UNUSED(view),
                 const char* const type,
                 const void* const data,
                 const size_t      len)
{
  NSPasteboard* const pasteboard = [NSPasteboard generalPasteboard];
  NSString* const     mimeType   = [NSString stringWithUTF8String:type];
  NSString* const     uti        = utiForMimeType(mimeType);
  NSData* const       blob       = [NSData dataWithBytes:data length:len];

  [pasteboard declareTypes:[NSArray arrayWithObjects:uti, nil] owner:nil];

  if ([pasteboard setData:blob forType:uti]) {
    return PUGL_SUCCESS;
  }

  return PUGL_FAILURE;
}
