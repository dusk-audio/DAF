/*
 * Dusk Audio Framework (DAF)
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

// An embedded X11 view and its host, as Ardour hosts a VST3 UI: the host owns a window on its own
// connection, the view lives in it on pugl's, and the host has installed a process-wide X error
// handler that exits, as GDK's does. Three regressions, all seen in Ardour 9.8 on XWayland:
//  - the host asks for the focus (VST3 onFocus) after the user has switched to another
//    application, and the view took it with XSetInputFocus(CurrentTime), stealing it back;
//  - the view took the focus with RevertToNone, so closing the plugin window left no window
//    with the keyboard;
//  - a request of the view's failed (BadMatch on XSetInputFocus, the host having unmapped the
//    window), the error reached the host's handler, and the host exited, deadlocking in its own
//    exit-time destructors.
// Also what the view is told about keys that are held, and keys that an input method server hands back.
// Needs an X server; CI runs the unit tests under xvfb-run.

#define DAF_TEST_NO_DGL
#include "tests.hpp"

#include <X11/Xlib.h>

#include <vector>

// Stands in for an input method server without a use for the keys it is given, or only for the releases.
static bool inputMethodServer = false;
static bool inputMethodTakesReleases = false;
static bool inputMethodIsBusy = false; // It hands nothing back yet.
static std::vector<XEvent> inputMethodKeys; // The ones that it has then.
static XKeyEvent handedBack = {};

static void handBack(XEvent event)
{
    handedBack = event.xkey;
    XPutBackEvent(event.xany.display, &event);
}

static Bool testFilterEvent(XEvent* const event, const ::Window window)
{
    if (! inputMethodServer || (event->type != KeyPress && event->type != KeyRelease))
        return XFilterEvent(event, window);
    if (event->type == handedBack.type && event->xkey.keycode == handedBack.keycode && event->xkey.time == handedBack.time)
        return False;
    if (event->type == KeyRelease && inputMethodTakesReleases)
        return True;
    if (inputMethodIsBusy)
        inputMethodKeys.push_back(*event);
    else
        handBack(*event);
    return True;
}

#define XFilterEvent testFilterEvent
#include "dgl/src/pugl.cpp"
#undef XFilterEvent

#include <clocale>
#include <cstdio>
#include <cstring>
#include <string>

#ifdef DGL_RUNTIME_BACKEND
// A DGL_BACKEND=both build compiles the X11 backend into a namespace of its own, see pugl-dispatch.hpp.
using DGL_NAMESPACE::pugl_x11::PuglX11ErrorTrap;
using DGL_NAMESPACE::pugl_x11::puglX11BeginErrorTrap;
using DGL_NAMESPACE::pugl_x11::puglX11EndErrorTrap;
using DGL_NAMESPACE::pugl_x11::puglX11TrapError;
#endif

static int hostErrorCount = 0;
static std::string inputCommit;
static std::string legacyText;
static unsigned inputCommits = 0;
static std::string keys; // P is a press, r a repeated one, R a release and c a character
static DGL_NAMESPACE::PuglScrollEvent lastScroll;

static int hostErrorHandler(Display*, XErrorEvent*)
{
    ++hostErrorCount;
    return 0;
}

static DGL_NAMESPACE::PuglStatus onEvent(DGL_NAMESPACE::PuglView*, const DGL_NAMESPACE::PuglEvent* const event)
{
    if (event->type == DGL_NAMESPACE::PUGL_TEXT_COMMIT)
    {
        inputCommit = event->textInput.utf8;
        ++inputCommits;
    }
    if (event->type == DGL_NAMESPACE::PUGL_TEXT)
    {
        legacyText = event->text.string;
        keys += 'c';
    }
    if (event->type == DGL_NAMESPACE::PUGL_KEY_PRESS)
        keys += (event->key.flags & DGL_NAMESPACE::PUGL_IS_REPEAT) != 0 ? 'r' : 'P';
    if (event->type == DGL_NAMESPACE::PUGL_KEY_RELEASE)
        keys += 'R';
    if (event->type == DGL_NAMESPACE::PUGL_SCROLL)
        lastScroll = event->scroll;
    return DGL_NAMESPACE::PUGL_SUCCESS;
}

// X11 only reports notches, so the fields for a distance have to say that there is none.
static int checkWheel(DGL_NAMESPACE::PuglView* const view)
{
    using namespace DGL_NAMESPACE;

    PuglWorld* const world = puglGetWorld(view);
    Display* const display = static_cast<Display*>(puglGetNativeWorld(world));
    for (const bool up : {true, false})
    {
        XEvent event = {};
        event.xbutton.type = ButtonPress;
        event.xbutton.display = display;
        event.xbutton.window = static_cast<::Window>(puglGetNativeView(view));
        event.xbutton.button = up ? 4 : 5;
        XPutBackEvent(display, &event);
        lastScroll.precise = true;
        lastScroll.pixelX = lastScroll.pixelY = 1.0;
        puglUpdate(world, 0.0);
        DAF_ASSERT_EQUAL(lastScroll.dy, up ? 1.0 : -1.0, "a notch of the wheel is a line");
        DAF_ASSERT_EQUAL(lastScroll.precise, false, "a wheel does not measure a distance");
        DAF_ASSERT_EQUAL(lastScroll.pixelX == 0.0 && lastScroll.pixelY == 0.0, true, "so there is none");
    }
    return 0;
}

// Puts a key event in front of the queue.
static void queueKey(Display* const display, const ::Window window, const KeySym key, const int type = KeyPress,
                     const Time time = 0, const bool sent = false)
{
    XEvent event = {};
    event.xkey.type = type;
    event.xkey.time = time;
    event.xkey.send_event = sent;
    event.xkey.display = display;
    event.xkey.window = window;
    event.xkey.root = DefaultRootWindow(display);
    event.xkey.same_screen = True;
    event.xkey.keycode = XKeysymToKeycode(display, key);
    XPutBackEvent(display, &event);
}

static int checkKeys(DGL_NAMESPACE::PuglView* const view, Display* const host, const ::Window hostWindow,
                     const ::Window otherApp)
{
    using namespace DGL_NAMESPACE;

    PuglWorld* const world = puglGetWorld(view);
    Display* const display = static_cast<Display*>(puglGetNativeWorld(world));
    const ::Window window = static_cast<::Window>(puglGetNativeView(view));
    Time time = 1000;
    const auto key = [&](const int type, const bool sent = false) {
        queueKey(display, window, XK_b, type, time += 10, sent);
        puglUpdate(world, 0.0);
    };
    const auto takeKeys = [&] {
        std::string taken;
        taken.swap(keys);
        return taken;
    };
    keys.clear();

    Bool supported = False;
    const Bool detectable = XkbGetDetectableAutoRepeat(display, &supported);
    DAF_ASSERT_EQUAL(detectable != False, supported != False,
                     "the server is asked to leave out the releases of a key that is held");

    key(KeyPress);
    key(KeyPress);
    key(KeyPress);
    key(KeyRelease);
    key(KeyPress);
    key(KeyRelease);
    DAF_ASSERT_EQUAL(takeKeys(), std::string("PcrcrcRPcR"), "a key that is held gives repeats and one release");

    puglSetViewHint(view, PUGL_IGNORE_KEY_REPEAT, PUGL_TRUE);
    key(KeyPress);
    key(KeyPress);
    key(KeyRelease);
    DAF_ASSERT_EQUAL(takeKeys(), std::string("PcR"), "a view can do without the repeats");

    inputMethodServer = true;
    key(KeyPress);
    key(KeyPress);
    key(KeyRelease);
    DAF_ASSERT_EQUAL(takeKeys(), std::string("PcR"), "nor does it get them from an input method");
    puglSetViewHint(view, PUGL_IGNORE_KEY_REPEAT, PUGL_FALSE);
    key(KeyPress);
    key(KeyPress);
    key(KeyRelease);
    DAF_ASSERT_EQUAL(takeKeys(), std::string("PcrcR"), "a key that an input method hands back is not pressed again");
    inputMethodIsBusy = true;
    for (int i = 0; i < 40; ++i)
    {
        key(KeyPress);
        key(KeyRelease);
    }
    std::string pressed;
    for (int i = 0; i < 40; ++i)
        pressed += "PR";
    DAF_ASSERT_EQUAL(takeKeys(), pressed, "the view has the keys before a busy input method hands them back");
    inputMethodIsBusy = false;
    for (const XEvent& event : inputMethodKeys)
    {
        handBack(event);
        puglUpdate(world, 0.0);
    }
    DAF_ASSERT_EQUAL(takeKeys(), std::string(40, 'c'), "only their text is new, however many they are");

    // Text input leaves the keys to the input method until it hands them back.
    puglSetTextInput(view, true, {});
    key(KeyPress);
    key(KeyPress);
    key(KeyRelease);
    DAF_ASSERT_EQUAL(takeKeys(), std::string("PrR"), "with text input the view only gets the keys handed back");
    inputMethodTakesReleases = true;
    key(KeyPress);
    key(KeyRelease);
    key(KeyPress);
    key(KeyRelease);
    DAF_ASSERT_EQUAL(takeKeys(), std::string("PP"), "a key is up even if the input method keeps that to itself");
    inputMethodTakesReleases = false;
    puglSetTextInput(view, false, {});
    inputMethodServer = false;

    // Another client had the keyboard when the key went up.
    key(KeyPress);
    XSetInputFocus(host, otherApp, RevertToNone, CurrentTime);
    XSync(host, False);
    puglUpdate(world, 0.0);
    XSetInputFocus(host, hostWindow, RevertToNone, CurrentTime);
    XSync(host, False);
    DAF_ASSERT_EQUAL(puglGrabFocus(view), PUGL_SUCCESS, "the view takes the focus back");
    XSync(display, False);
    puglUpdate(world, 0.0);
    key(KeyPress);
    key(KeyRelease);
    DAF_ASSERT_EQUAL(takeKeys(), std::string("PcPcR"), "the keyboard's state is known again when the focus returns");

    // A client can grab a key and pass on the press that began the grab. The key is down when the focus returns,
    // but its press is still to come.
    const auto endGrab = [&](const bool passesOn) {
        if (passesOn)
            queueKey(display, window, XK_b, KeyPress, time += 10);
        XEvent event = {};
        const KeyCode code = XKeysymToKeycode(display, XK_b);
        event.xkeymap.type = KeymapNotify;
        event.xkeymap.display = display;
        event.xkeymap.key_vector[code / 8] = static_cast<char>(1 << (code % 8));
        XPutBackEvent(display, &event);
        event = {};
        event.xfocus.type = FocusIn;
        event.xfocus.display = display;
        event.xfocus.window = window;
        event.xfocus.mode = NotifyUngrab;
        event.xfocus.detail = NotifyNonlinear;
        XPutBackEvent(display, &event);
        puglUpdate(world, 0.0);
    };
    puglSetViewHint(view, PUGL_IGNORE_KEY_REPEAT, PUGL_TRUE);
    endGrab(true);
    key(KeyRelease);
    DAF_ASSERT_EQUAL(takeKeys(), std::string("PcR"), "a press that comes after a grab of the key is not a repeat");
    endGrab(false);
    key(KeyPress);
    key(KeyRelease);
    DAF_ASSERT_EQUAL(takeKeys(), std::string("R"), "a key whose press the client kept only repeats");
    puglSetViewHint(view, PUGL_IGNORE_KEY_REPEAT, PUGL_FALSE);
    endGrab(true);
    endGrab(true);
    endGrab(false);
    key(KeyPress);
    key(KeyRelease);
    DAF_ASSERT_EQUAL(takeKeys(), std::string("PcrcrcR"), "a key that is still held after another grab is");

    // A client can send that event too, which says nothing about the keyboard.
    const auto sendKeymap = [&](const char held) {
        XEvent event = {};
        event.xkeymap.type = KeymapNotify;
        std::memset(event.xkeymap.key_vector, held, sizeof(event.xkeymap.key_vector));
        XSendEvent(host, window, False, KeymapStateMask, &event);
        XSync(host, False);
        XSync(display, False);
        puglUpdate(world, 0.0);
    };
    sendKeymap(~0);
    key(KeyPress);
    sendKeymap(0);
    key(KeyPress);
    key(KeyRelease);
    DAF_ASSERT_EQUAL(takeKeys(), std::string("PcrcR"), "which keys are down does not depend on what a client sends");

    // Clients can leave out the time of what they send.
    const auto tap = [&](const int presses) {
        for (int i = 0; i < presses; ++i)
        {
            queueKey(display, window, XK_b, KeyRelease, CurrentTime, true);
            queueKey(display, window, XK_b, KeyPress, CurrentTime, true);
        }
        puglUpdate(world, 0.0);
    };
    tap(2);
    DAF_ASSERT_EQUAL(takeKeys(), std::string("PcRPcR"), "two presses without a time are not a repeat");
    inputMethodServer = inputMethodIsBusy = true;
    tap(3);
    DAF_ASSERT_EQUAL(takeKeys(), std::string("PRPRPR"), "nor is one of them handed back while an input method has the others");
    inputMethodServer = inputMethodIsBusy = false;

    // A host can pass on presses alone, or the pairs that it gets for a key that is held.
    key(KeyPress, true);
    key(KeyPress, true);
    DAF_ASSERT_EQUAL(takeKeys(), std::string("PcPc"), "a press that a client sends does not hold the key");
    key(KeyPress);
    takeKeys();
    key(KeyPress, true);
    DAF_ASSERT_EQUAL(takeKeys(), std::string("Pc"), "nor is it a repeat because the view missed the key's release");
    key(KeyRelease, true);
    key(KeyPress);
    key(KeyRelease);
    DAF_ASSERT_EQUAL(takeKeys(), std::string("RrcR"), "nor does it or its release end the repeats of a key that is held");
    time += 10;
    queueKey(display, window, XK_b, KeyPress, time, true);
    queueKey(display, window, XK_b, KeyRelease, time, true);
    puglUpdate(world, 0.0);
    key(KeyRelease, true);
    key(KeyPress, true);
    DAF_ASSERT_EQUAL(takeKeys(), std::string("rcRPc"), "a release and a press at the same time are a repeat, the next press is not");

    // The keys that the view passes on say it in the same way.
    XSelectInput(host, hostWindow, KeyPressMask | KeyReleaseMask);
    XSync(host, False);
    const uint code = XKeysymToKeycode(display, XK_b);
    puglX11ForwardKeyToParent(view, true, false, code, 0, 1000);
    puglX11ForwardKeyToParent(view, true, true, code, 0, 1010);
    puglX11ForwardKeyToParent(view, false, false, code, 0, 1020);
    XSync(display, False);
    XSync(host, False);
    std::string passedOn;
    XEvent event;
    while (XCheckWindowEvent(host, hostWindow, KeyPressMask | KeyReleaseMask, &event))
        passedOn += (event.type == KeyPress ? " P" : " R") + std::to_string(event.xkey.time);
    XSelectInput(host, hostWindow, NoEventMask);
    DAF_ASSERT_EQUAL(passedOn, std::string(" P1000 R1010 P1010 R1020"), "the host can tell a repeat from the next press");
    return 0;
}

static ::Window makeTopLevel(Display* const display)
{
    const ::Window window = XCreateSimpleWindow(display, DefaultRootWindow(display), 0, 0, 300, 200, 0, 0, 0);
    XMapWindow(display, window);
    XSync(display, False);
    return window;
}

static ::Window focusOf(Display* const display)
{
    ::Window focus = None;
    int revert = RevertToNone;
    XSync(display, False);
    XGetInputFocus(display, &focus, &revert);
    return focus;
}

static bool waitViewable(DGL_NAMESPACE::PuglWorld* const world, Display* const display, const ::Window window)
{
    for (int i = 0; i < 200; ++i)
    {
        DGL_NAMESPACE::puglUpdate(world, 0.005);
        XWindowAttributes attrs = {};
        if (XGetWindowAttributes(display, window, &attrs) && attrs.map_state == IsViewable)
            return true;
    }
    return false;
}

int main()
{
    using namespace DGL_NAMESPACE;

    std::setlocale(LC_CTYPE, "C");
    setenv("LC_ALL", "C.UTF-8", 1);
    const std::string expectedCommit = std::string(70, 'x') + "\xe6\x97\xa5\xe6\x9c\xac";
    char composePath[] = "/tmp/daf-xcompose-XXXXXX";
    const int composeFd = mkstemp(composePath);
    DAF_ASSERT_NOT_EQUAL(composeFd, -1, "create a local XIM Compose table");
    if (FILE* const compose = fdopen(composeFd, "w"))
    {
        std::fprintf(compose, "<F12> <a> : \"%s\"\n", expectedCommit.c_str());
        std::fclose(compose);
    }
    else
    {
        close(composeFd);
        unlink(composePath);
        return 1;
    }
    setenv("XCOMPOSEFILE", composePath, 1);
    setenv("XMODIFIERS", "@im=none", 1);

#ifdef DGL_RUNTIME_BACKEND
    PuglWorld* const standalone = puglNewWorldOnSystem(PUGL_PROGRAM, 0, true);
#else
    PuglWorld* const standalone = puglNewWorld(PUGL_PROGRAM, 0);
#endif
    DAF_ASSERT_NOT_EQUAL(standalone, nullptr, "standalone X11 world");
    DAF_ASSERT_NOT_EQUAL(std::strcmp(std::setlocale(LC_CTYPE, nullptr), "C"), 0,
                         "the standalone world initialized LC_CTYPE from the environment");
    puglFreeWorld(standalone);

    Display* const host = XOpenDisplay(nullptr);
    DAF_ASSERT_NOT_EQUAL(host, nullptr, "an X server is reachable");

    // the host installs its handler first, as GDK does when it opens its display
    XSetErrorHandler(hostErrorHandler);

    const ::Window hostWindow = makeTopLevel(host);
    const ::Window otherApp   = makeTopLevel(host);

    PuglWorld* const world = puglNewWorld(PUGL_MODULE, 0);
    DAF_ASSERT_NOT_EQUAL(world, nullptr, "world");
   #ifdef DGL_RUNTIME_BACKEND
    DAF_ASSERT_EQUAL(puglWorldIsX11(world), true, "a module world opens on X11 when there is an X server");
   #endif
    Display* const display = static_cast<Display*>(puglGetNativeWorld(world));

    PuglView* const view = puglNewView(world);
    puglSetMatchingBackendForCurrentBuild(view);
    puglSetEventFunc(view, onEvent);
    puglSetSizeHint(view, PUGL_DEFAULT_SIZE, 100, 80);
    puglSetParent(view, static_cast<PuglNativeView>(hostWindow));
    DAF_ASSERT_EQUAL(puglRealize(view), PUGL_SUCCESS, "embedded view realizes");
    DAF_ASSERT_EQUAL(puglShow(view, PUGL_SHOW_PASSIVE), PUGL_SUCCESS, "embedded view shows");
    const ::Window viewWindow = static_cast<::Window>(puglGetNativeView(view));
    DAF_ASSERT_EQUAL(waitViewable(world, display, viewWindow), true, "embedded view becomes viewable");

    // 1. the user is in another application: a host focus request must not take the keyboard back
    XSetInputFocus(host, otherApp, RevertToNone, CurrentTime);
    DAF_ASSERT_EQUAL(focusOf(host), otherApp, "another application has the focus");
    DAF_ASSERT_EQUAL(puglGrabFocus(view), PUGL_FAILURE, "the view declines focus held by another application");
    XSync(display, False); // a request the view left queued reaches the server here at the latest
    DAF_ASSERT_EQUAL(focusOf(host), otherApp, "the other application keeps the focus");

    // 2. the focus is in the host's own window: the view takes it, as before
    XSetInputFocus(host, hostWindow, RevertToNone, CurrentTime);
    DAF_ASSERT_EQUAL(focusOf(host), hostWindow, "the host window has the focus");
    DAF_ASSERT_EQUAL(puglGrabFocus(view), PUGL_SUCCESS, "the view takes focus from its own host window");
    XSync(display, False);
    DAF_ASSERT_EQUAL(focusOf(host), viewWindow, "the view has the focus");

    // The local XIM Compose table supplies a multi-character result larger than the lookup buffer.
    puglUpdate(world, 0.0);
    puglSetTextInput(view, true, {14, 22, 1, 16});
    queueKey(display, viewWindow, XK_F12);
    puglUpdate(world, 0.0);
    DAF_ASSERT_EQUAL(inputCommits, 0u, "the first Compose key is consumed without committing");
    queueKey(display, viewWindow, XK_a);
    puglUpdate(world, 0.0);
    DAF_ASSERT_EQUAL(inputCommits, 1u, "XIM delivers the composition as one commit");
    DAF_ASSERT_EQUAL(inputCommit, expectedCommit, "XIM buffer growth preserves the whole UTF-8 commit");
    puglSetTextInput(view, false, {});
    queueKey(display, viewWindow, XK_a);
    puglUpdate(world, 0.0);
    unlink(composePath);
    DAF_ASSERT_EQUAL(legacyText, std::string("a"), "disabling the session restores character input");
    if (checkWheel(view))
        return 1;
    if (checkKeys(view, host, hostWindow, otherApp))
        return 1;
    DAF_ASSERT_EQUAL(focusOf(host), viewWindow, "the view still has the focus");

    // 3. closing the plugin window withdraws the host's top level with the view in it: the
    //    keyboard must not be left with no window at all
    XUnmapWindow(host, hostWindow);
    XSync(host, False);
    puglUpdate(world, 0.0);
    DAF_ASSERT_NOT_EQUAL(focusOf(host), static_cast<::Window>(None), "the host closing its window leaves a focus");

    // and the same when only the view is hidden
    XMapWindow(host, hostWindow);
    XSync(host, False);
    DAF_ASSERT_EQUAL(waitViewable(world, display, viewWindow), true, "the view is viewable again");
    XSetInputFocus(host, hostWindow, RevertToNone, CurrentTime);
    DAF_ASSERT_EQUAL(focusOf(host), hostWindow, "the host window has the focus again");
    DAF_ASSERT_EQUAL(puglGrabFocus(view), PUGL_SUCCESS, "the view takes the focus again");
    XSync(display, False);
    DAF_ASSERT_EQUAL(focusOf(host), viewWindow, "the view has the focus again");
    puglHide(view);
    puglUpdate(world, 0.0);
    DAF_ASSERT_EQUAL(focusOf(host), hostWindow, "hiding a focused child returns the keyboard to its live host");

    // 4. a request of the view's that fails is never reported to the host: the hidden window
    //    cannot take the focus (BadMatch), and the next update reads the error
    hostErrorCount = 0;
    XSetInputFocus(display, viewWindow, RevertToParent, CurrentTime);
    puglUpdate(world, 0.0);
    XSync(display, False);
    DAF_ASSERT_EQUAL(hostErrorCount, 0, "the view's X error does not reach the host's handler");

    // 5. while a trap is open, an error on the host's own connection still reaches the host's
    //    handler, which its own error trapping (gdk_error_trap_push) depends on
    {
        hostErrorCount = 0;
        PuglX11ErrorTrap trap;
        puglX11BeginErrorTrap(&trap, display);
        XErrorEvent event = {};
        event.type       = 0;
        event.display    = host;
        event.error_code = BadWindow;
        puglX11TrapError(host, &event);
        event.display = display;
        puglX11TrapError(display, &event);
        const unsigned char caught = puglX11EndErrorTrap(&trap);
        DAF_ASSERT_EQUAL(hostErrorCount, 1, "only the host connection's error goes to the host");
        DAF_ASSERT_EQUAL(caught, static_cast<unsigned char>(BadWindow), "the view's error is caught by the trap");
    }

    // 6. closing a trap waits for the server only when a request is outstanding: an idle update
    //    must not cost a round trip (XSync sends a request of its own), yet a failing request
    //    made inside the trap is still collected before the trap closes
    {
        XSync(display, False);
        const unsigned long before = NextRequest(display);
        PuglX11ErrorTrap idle;
        puglX11BeginErrorTrap(&idle, display);
        puglX11EndErrorTrap(&idle);
        DAF_ASSERT_EQUAL(NextRequest(display), before, "a trap with nothing outstanding sends no request");

        hostErrorCount = 0;
        PuglX11ErrorTrap busy;
        puglX11BeginErrorTrap(&busy, display);
        XSetInputFocus(display, viewWindow, RevertToParent, CurrentTime); // hidden: BadMatch
        const unsigned char caught = puglX11EndErrorTrap(&busy);
        DAF_ASSERT_EQUAL(caught, static_cast<unsigned char>(BadMatch), "an outstanding failing request is collected");
        DAF_ASSERT_EQUAL(hostErrorCount, 0, "and does not reach the host");
    }

    PuglView* const closing = puglNewView(world);
    puglSetMatchingBackendForCurrentBuild(closing);
    puglSetEventFunc(closing, onEvent);
    puglSetSizeHint(closing, PUGL_DEFAULT_SIZE, 100, 80);
    puglSetParent(closing, static_cast<PuglNativeView>(hostWindow));
    DAF_ASSERT_EQUAL(puglRealize(closing), PUGL_SUCCESS, "second embedded view realizes");
    DAF_ASSERT_EQUAL(puglShow(closing, PUGL_SHOW_PASSIVE), PUGL_SUCCESS, "second embedded view shows");
    DAF_ASSERT_EQUAL(waitViewable(world, display, puglGetNativeView(closing)), true, "second child is viewable");
    XSetInputFocus(host, hostWindow, RevertToNone, CurrentTime);
    DAF_ASSERT_EQUAL(focusOf(host), hostWindow, "host owns focus before the closing child");
    DAF_ASSERT_EQUAL(puglGrabFocus(closing), PUGL_SUCCESS, "closing child acquires focus");
    puglFreeView(closing);
    DAF_ASSERT_EQUAL(focusOf(host), hostWindow, "destroying a focused child returns focus to its live host");

    DAF_ASSERT_EQUAL(puglShow(view, PUGL_SHOW_PASSIVE), PUGL_SUCCESS, "unfocused child shows again");
    DAF_ASSERT_EQUAL(waitViewable(world, display, viewWindow), true, "unfocused child is viewable");
    XSetInputFocus(host, otherApp, RevertToNone, CurrentTime);
    DAF_ASSERT_EQUAL(focusOf(host), otherApp, "another application owns focus before hide");
    puglHide(view);
    DAF_ASSERT_EQUAL(focusOf(host), otherApp, "hiding an unfocused child preserves another application's focus");

    // a host may destroy its window, and the view's with it, before letting the view go
    hostErrorCount = 0;
#ifdef DGL_RUNTIME_BACKEND
    auto* const nativeView = static_cast<pugl_x11::PuglView*>(view);
#else
    auto* const nativeView = view;
#endif
    DAF_ASSERT_NOT_EQUAL(nativeView->impl->xic, nullptr, "the child has an XIM context before host teardown");
    XDestroyWindow(host, hostWindow);
    XSync(host, False);
    XSync(display, False);
    puglUpdate(world, 0.0);
    DAF_ASSERT_EQUAL(puglGetNativeView(view), PuglNativeView(0), "DestroyNotify cleared the child window");
    puglUnrealize(view);
    DAF_ASSERT_EQUAL(nativeView->impl->xic, nullptr, "unrealize releases the XIM context after DestroyNotify");
    puglFreeView(view);
    puglFreeWorld(world);
    DAF_ASSERT_EQUAL(hostErrorCount, 0, "tearing down after the host destroyed the window reports nothing");

    XDestroyWindow(host, otherApp);
    XCloseDisplay(host);
    return 0;
}
