// Copyright 2012-2023 David Robillard <d@drobilla.net>
// Copyright 2025 Dusk Audio Framework contributors
// SPDX-License-Identifier: ISC

#ifndef PUGL_SRC_WAYLAND_H
#define PUGL_SRC_WAYLAND_H

#include "../pugl-upstream/src/types.h"

#include "pugl/pugl.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* NOTE: This header deliberately does not include wayland-client.h, wayland-cursor.h, the xkbcommon
   headers, or the generated protocol headers.

   The Wayland backend is compiled as part of the dgl/src/pugl.cpp unity build, which pulls those
   system headers in at global scope (with C linkage) *before* it enters the DGL namespace, and only
   then includes wayland.c.  Including them again from here would be a no-op at best (include
   guards) and, if this header were ever included from inside the namespace without the global
   includes having happened first, would declare a whole second set of namespaced Wayland types that
   could never link.  The elaborated type specifiers below therefore resolve, by ordinary unqualified
   lookup, to the global declarations.  See the HAVE_WAYLAND arm near the top of pugl.cpp. */

/// Maximum number of outputs that can contribute to a single view's scale
#define PUGL_WAYLAND_MAX_ENTERED_OUTPUTS 16

/// Number of 120ths in a whole fractional scale step (wp_fractional_scale_v1 unit)
#define PUGL_WAYLAND_SCALE_DENOM 120.0

/// A monitor advertised by the compositor, with its current output properties
typedef struct PuglWaylandOutput {
  struct PuglWaylandOutput* next;   ///< Next output in the world's list
  struct wl_output*   output;       ///< Owned proxy
  PuglWorldInternals* wimpl;        ///< Owning world, used to refresh entered views
  uint32_t            globalName;   ///< wl_registry name, used to handle global_remove
  int32_t             width;        ///< Published transformed width in pixels, zero until a mode arrives
  int32_t             height;       ///< Published transformed height in pixels, zero until a mode arrives
  int32_t             scale;        ///< Published integer scale factor, at least 1
  int32_t             refresh;      ///< Published refresh rate in millihertz
  int32_t             modeWidth;    ///< Untransformed current mode, applied on wl_output.done
  int32_t             modeHeight;
  int32_t             pendingScale;
  int32_t             pendingRefresh;
  bool                swapsAxes;    ///< Whether the pending transform swaps width and height
} PuglWaylandOutput;

/// An application timer started by puglStartTimer(), backed by a timerfd
typedef struct {
  PuglView* view; ///< View the PUGL_TIMER event is dispatched to
  uintptr_t id;   ///< Application timer ID
  int       fd;   ///< timerfd, polled along with the display socket
} PuglWaylandTimer;

/// A wl_data_offer we are tracking, with the MIME types it advertises
typedef struct {
  struct wl_data_offer* offer;         ///< Proxy, owned by this struct
  char**                mimeTypes;     ///< Advertised MIME type strings
  uint32_t              numMimeTypes;  ///< Number of entries in mimeTypes
  uint32_t              sourceActions; ///< Drag actions the source offers (version 3)
  uint32_t              dndAction;     ///< Drag action the compositor selected (version 3)
} PuglWaylandOffer;

/// Receiving file drops, a DGL extension in FileDropWayland.hpp, which DGL's unity build includes after
/// wayland.c
struct PuglWaylandDropTarget;

/// The clipboard state of a single view, mirroring PuglX11Clipboard
typedef struct {
  char**   formatStrings;       ///< MIME types of the offer being handled
  uint32_t numFormats;          ///< Number of entries in formatStrings
  uint32_t acceptedFormatIndex; ///< Index passed to puglAcceptOffer(), or UINT32_MAX
  PuglBlob data;                ///< Data received from, or offered to, the clipboard
} PuglWaylandClipboard;

/**
   A clipboard receive that is currently in progress.

   Published on the world so that the wl_data_source.send handler can find it. When this client
   both owns the selection and is pasting from it, the two ends of the pipe are serviced by the
   same thread, and the writer has to drain the reader's end itself or the transfer stalls as soon
   as the payload outgrows the pipe buffer.
*/
typedef struct {
  int      fd;       ///< Read end of the transfer pipe
  uint8_t* buffer;   ///< Accumulated data, owned by puglWaylandReadPipe()
  size_t   len;      ///< Bytes accumulated so far
  size_t   capacity; ///< Bytes allocated in buffer
  bool     done;     ///< Whether the receive reached EOF or failed
  PuglStatus status; ///< Error encountered while reading, or PUGL_SUCCESS
} PuglWaylandPipeRecv;

/**
   Data this client has put on the clipboard, kept alive for wl_data_source.send.

   Owned by the wl_data_source it is attached to as listener data, and normally freed by the
   wl_data_source.cancelled handler.  The world keeps a pointer to the live one as well, because at
   teardown there is nobody left to deliver that cancelled event.
*/
typedef struct {
  PuglBlob            data;
  PuglWorldInternals* wimpl; ///< Owning world, for reaching a receive in progress
} PuglWaylandSourceData;

/// Everything needed to turn wl_keyboard events into Pugl key and text events
typedef struct {
  struct xkb_context*       context;
  struct xkb_keymap*        keymap;
  struct xkb_state*         state;
  struct xkb_compose_table* composeTable;
  struct xkb_compose_state* composeState;
} PuglWaylandXkb;

typedef struct PuglWaylandTextBatch {
  struct PuglWaylandTextBatch* next;
  char* preedit;
  char* commit;
  int32_t cursorBegin;
  int32_t cursorEnd;
  uint32_t serial;
} PuglWaylandTextBatch;

typedef struct {
  struct zwp_text_input_manager_v3* manager;
  struct zwp_text_input_v3* input;
  uint32_t managerName;
  uint32_t seatName;
  PuglView* focus;   ///< The view named by text-input enter, independent of keyboard enter ordering
  PuglView* active;  ///< The view for the last committed enable
  uint32_t serial;
  uint32_t enableSerial;
  uint64_t generation;
  int32_t cursor[4];
  char* pendingPreedit;
  char* pendingCommit;
  int32_t cursorBegin;
  int32_t cursorEnd;
  PuglWaylandTextBatch* firstBatch;
  PuglWaylandTextBatch* lastBatch;
  bool delivering;
  bool cursorDeferred;
  bool preeditVisible;
} PuglWaylandTextInput;

/// Key auto-repeat state, driven by a timerfd because Wayland does not repeat for us
typedef struct {
  int       fd;    ///< timerfd, -1 when unsupported
  int32_t   rate;  ///< Repeats per second, 0 disables repeating entirely
  int32_t   delay; ///< Milliseconds before the first repeat
  uint32_t  key;   ///< Raw (evdev) key code currently repeating, 0 for none
  PuglView* view;  ///< View the repeat is delivered to
  double    time;  ///< Event time of the originating press, in seconds
} PuglWaylandKeyRepeat;

/// What one frame of wl_pointer events says about scrolling, with Pugl's signs
typedef struct {
  double   dx;         ///< Horizontal distance in surface coordinates
  double   dy;         ///< Vertical distance in surface coordinates
  double   notchesX;   ///< Horizontal distance in notches of a wheel, from version 8 of wl_pointer
  double   notchesY;   ///< Vertical distance in notches of a wheel, from version 8 of wl_pointer
  int32_t  clicksX;    ///< Horizontal count of a wheel's whole notches, before version 8 of wl_pointer
  int32_t  clicksY;    ///< Vertical count of a wheel's whole notches, before version 8 of wl_pointer
  bool     discrete;   ///< Whether the source is a detented wheel
  bool     measured;   ///< Whether the source is a touchpad, or something else that has no notches
  uint32_t time;       ///< Timestamp of the most recent axis event
} PuglWaylandScroll;

typedef struct {
  uint32_t code;
  PuglView* view;
} PuglWaylandPress;

typedef struct {
  PuglWaylandPress* data;
  size_t count;
  size_t capacity;
} PuglWaylandPresses;

typedef struct {
  unsigned left;
  unsigned top;
  unsigned right;
  unsigned bottom;
} PuglWaylandInsets;

struct PuglWorldInternalsImpl {
  /* The world these internals belong to.  puglInitWorldInternals() is not given it, so it is filled
     in as soon as anything that has it runs (see puglInitViewInternals and
     puglWaylandDispatchEvents).  Only needed by listeners that have to reach across every view, such
     as wl_registry.global_remove dropping a wl_output; those can only fire once views exist. */
  PuglWorld* world;

  // Core globals
  struct wl_display*    display;
  struct wl_event_queue* queue;
  bool                  ownsDisplay;
  int                   wakeFds[2];
  bool                  hostManagedInput;
  struct wl_registry*   registry;
  struct wl_compositor* compositor;
  struct wl_subcompositor* subcompositor;
  int                   subsurfaceStackings; ///< Subsurfaces made and restacked so far, see PuglInternalsImpl::stackOrder
  struct wl_shm*        shm;
  struct wl_seat*       seat;
  struct wl_pointer*    pointer;
  struct wl_keyboard*   keyboard;

  // Extension globals, any of which may be NULL if the compositor lacks them
  struct xdg_wm_base*                    wmBase;
  struct wl_data_device_manager*         dataDeviceManager;
  struct wl_data_device*                 dataDevice;
  struct wp_viewporter*                  viewporter;
  struct wp_fractional_scale_manager_v1* fractionalScaleManager;
  struct zxdg_decoration_manager_v1*     decorationManager;
  struct zxdg_exporter_v2*               exporter;
  struct xdg_activation_v1*              activation;
  struct xdg_toplevel_icon_manager_v1*   iconManager;

  // Cursor theme, loaded lazily on the first puglSetCursor() that needs it
  struct wl_cursor_theme* cursorTheme;
  struct wl_surface*      cursorSurface;
  struct wl_buffer*       handCursors[2];
  int                     cursorSize;
  bool                    cursorLoadFailed;

  /* EGL display shared by every view, with a reference count.  An EGLDisplay is per wl_display, not
     per window, so eglTerminate() from one view would tear down every other view's context.  Held
     as void* so that this header stays usable in builds with no OpenGL. */
  void*    eglDisplay;
  unsigned eglRefCount;
  bool     eglInitializedByUs;

  // Keyboard
  PuglWaylandXkb       xkb;
  PuglWaylandTextInput textInput;
  PuglWaylandKeyRepeat repeat;
  PuglMods             mods;

  // Pointer
  PuglView*         pointerFocus;
  double            pointerX;
  double            pointerY;
  uint32_t          pointerEnterSerial;
  PuglWaylandScroll scroll;

  // Latest pointer press still held on its originating toplevel.
  PuglView* pointerPressView;
  uint32_t  pointerPressSerial;
  uint32_t  pointerPressButton;

  // Keyboard focus and the most recent input serial, needed by set_selection etc.
  PuglView* keyboardFocus;
  uint32_t  lastSerial;
  struct wl_surface* hostKeyboardSurface;
  PuglView* selectedView;
  uint64_t focusGeneration;
  PuglWaylandPresses heldKeys;
  PuglWaylandPresses heldButtons;
  bool lastEventConsumed;

  // Activation serials must retain their originating surface, unlike clipboard serials.
  PuglView* activationSource;
  uint32_t  activationSerial;
  char*     launcherToken;

  // Clipboard, plus unclaimed and drag-and-drop offers that still need to be cleaned up
  PuglWaylandOffer* selectionOffer;
  PuglWaylandOffer* unclaimedOffer;
  PuglWaylandOffer* dndOffer;

  /* The selection this client currently owns, if any.  Ordinarily the wl_data_source.cancelled
     handler destroys these, but that event never arrives if the world is torn down while we still
     own the selection, so they are tracked here and freed by puglWaylandDestroyWorldInternals(). */
  struct wl_data_source* dataSource;
  PuglWaylandSourceData* dataSourceData;

  /// Set only for the duration of puglAcceptOffer(), see PuglWaylandPipeRecv
  PuglWaylandPipeRecv* activeRecv;

  // Outputs
  PuglWaylandOutput* outputs;
  uint64_t           displayRevision;

  // Application timers
  PuglWaylandTimer* timers;
  size_t            numTimers;

  // poll() scratch buffer, grown as timers come and go
  struct pollfd* pollFds;
  size_t         numPollFds;

  /// Fallback scale factor for views that are not on any known output yet
  double scaleFactor;

  /// File drops, from the first view that accepts them on
  struct PuglWaylandDropTarget* drop;
};

struct PuglInternalsImpl {
  // Surface and its mutually exclusive shell or subsurface role
  struct wl_surface*                  wlSurface;
  struct wl_subsurface*               subsurface;
  struct xdg_surface*                 xdgSurface;
  struct xdg_toplevel*                xdgToplevel;
  struct zxdg_toplevel_decoration_v1* decoration;
  struct wp_viewport*                 viewport;
  struct wp_fractional_scale_v1*      fractionalScale;
  struct wl_callback*                 frameCallback;
  struct wl_callback*                 animationFrame;
  struct xdg_activation_token_v1*     activationRequest;
  char*                              activationToken;

  /* The surface exported through xdg-foreign, and the handle the compositor answered with.  Other
     processes, xdg-desktop-portal above all, take a dialog's parent as such a handle since Wayland
     has no window ids. */
  struct zxdg_exported_v2* exported;
  char*                    exportedHandle;

  /* The icon puglWaylandSetIcon() made.  It outlives the toplevel, since puglShow() sets it on the
     next one, and its buffers have to live for as long as the icon object does. */
  struct xdg_toplevel_icon_v1* icon;
  struct wl_buffer**           iconBuffers;
  size_t                       numIconBuffers;

  /// Private data of the graphics backend (see wayland_gl.c / wayland_cairo.c)
  PuglSurface* surface;

  // Events accumulated during a dispatch pass, flushed at the end of puglUpdate()
  PuglEvent pendingConfigure;
  PuglEvent pendingExpose;

  PuglArea size;                 ///< Current size in buffer pixels (what Pugl reports)
  PuglArea logicalSize;          ///< Current size in logical pixels (what the compositor uses)
  PuglArea requestedLogicalSize; ///< Host subsurface extent or compositor's window geometry size
  PuglArea restoreLogicalSize;  ///< Surface size before maximizing or entering fullscreen
  PuglWaylandInsets geometryInsets; ///< Surface-local logical pixels outside the window geometry
  PuglPoint parentPosition;      ///< Subsurface offset in the parent's surface coordinates
  int       stackOrder;          ///< Subsurface order among its world's siblings, highest on top, negative once lowered

  double   scale;                    ///< Scale factor in effect, at least 1.0
  double   geometryHintScale;        ///< Output scale used to compute the size hints, or zero for fixed pixel hints
  int32_t  bufferScale;              ///< wl_surface buffer scale, 1 when a viewport is used
  uint32_t preferredFractionalScale; ///< Compositor preference in 120ths, 0 if unknown

  double frameCallbackTime; ///< Time the outstanding frame callback was requested
  double animationFrameTime;

  PuglViewStyleFlags styleFlags;
  PuglCursor         cursor;

  PuglWaylandClipboard clipboard;

  /// Outputs this surface currently overlaps, tracked via wl_surface.enter/leave
  struct wl_output* enteredOutputs[PUGL_WAYLAND_MAX_ENTERED_OUTPUTS];
  uint32_t          numEnteredOutputs;

  bool hasPresented;       ///< A buffer has been committed since the last unmap
  bool configured;         ///< At least one xdg_surface.configure has been acked
  bool visible;            ///< puglShow() called, puglHide() not called since
  bool needsRedisplay;     ///< A redraw was requested while a frame callback was pending
  bool geometryDirty;      ///< Window geometry, size or scale changed, pending a buffer commit
  bool textInputScalePending; ///< The app has yet to see the configure for a new scale
  bool pendingServerSideDecorations; ///< Decoration mode of the next xdg_surface configure
  bool serverSideDecorations;        ///< Server-side decorations of the last xdg_surface configure
  bool decorationModeKnown;          ///< The initial decoration notification has been sent
  bool unmapped;           ///< puglHide() unmapped the surface, showing it again needs an initial commit
  char* appId;             ///< app id set through puglWaylandSetAppId(), re-applied after an unmap
  bool frameCallbackWorks; ///< A frame callback has come back at least once
  bool animationRequested;
  bool acceptsDrops;       ///< The view receives files dragged onto it
};

/// Semi-public entry point used by the graphics backends to size their drawables
PUGL_API PuglArea
puglWaylandGetBufferSize(const PuglView* view);

/// Semi-public entry point the graphics backends call right before a commit that attaches a buffer
PUGL_API void
puglWaylandApplyGeometry(PuglView* view);

// Receiving file drops, see FileDropWayland.hpp. Each does nothing until a view accepts drops.
static bool puglWaylandDropEnter(PuglWorldInternals* impl, uint32_t serial, struct wl_surface* surface,
                                 wl_fixed_t x, wl_fixed_t y, PuglWaylandOffer* offer);
static void puglWaylandDropMotion(PuglWorldInternals* impl, wl_fixed_t x, wl_fixed_t y);
static void puglWaylandDropLeave(PuglWorldInternals* impl);
static void puglWaylandDropDrop(PuglWorldInternals* impl);
static int  puglWaylandDropFd(const PuglWorldInternals* impl);
static void puglWaylandDropReadable(PuglWorldInternals* impl);
static void puglWaylandDropTick(PuglWorldInternals* impl);
static double puglWaylandDropDeadline(const PuglWorldInternals* impl);
static void puglWaylandDropDetach(PuglView* view);
static void puglWaylandDropFreeWorld(PuglWorldInternals* impl);

#endif // PUGL_SRC_WAYLAND_H
