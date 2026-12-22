// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#undef NDEBUG

#import <Cocoa/Cocoa.h>
#include <CoreServices/CoreServices.h>
#include <crt_externs.h>

#include "dgl/Application.hpp"
#include "dgl/TopLevelWidget.hpp"
#include "dgl/Window.hpp"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <spawn.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

@interface CocoaMenuTestApplication : NSApplication {
@public
    unsigned hidden;
    unsigned hiddenOthers;
    unsigned shownAll;
}
@end

@implementation CocoaMenuTestApplication
- (void)hide:(id)sender { (void)sender; ++hidden; }
- (void)hideOtherApplications:(id)sender { (void)sender; ++hiddenOthers; }
- (void)unhideAllApplications:(id)sender { (void)sender; ++shownAll; }
@end

@interface CocoaMenuTestHost : NSObject<NSApplicationDelegate>
@end

@implementation CocoaMenuTestHost
@end

namespace {

using namespace DGL_NAMESPACE;

class CloseWindow : public DGL_NAMESPACE::Window
{
public:
    using Window::Window;
    unsigned requests = 0;
    bool accept = false;

    bool onClose() override { ++requests; return accept; }
};

bool invokeMenuItem(NSMenuItem* item)
{
    return [NSApp sendAction:[item action] to:[item target] from:item];
}

void openDocument(NSURL* url)
{
    NSAppleEventDescriptor* const event = [NSAppleEventDescriptor appleEventWithEventClass:kCoreEventClass
        eventID:kAEOpenDocuments targetDescriptor:[NSAppleEventDescriptor currentProcessDescriptor]
        returnID:kAutoGenerateReturnID transactionID:kAnyTransactionID];
    NSAppleEventDescriptor* const documents = [NSAppleEventDescriptor listDescriptor];
    [documents insertDescriptor:[NSAppleEventDescriptor descriptorWithFileURL:url] atIndex:1];
    [event setParamDescriptor:documents forKeyword:keyDirectObject];
    AppleEvent reply = {typeNull, nullptr};
    assert([[NSAppleEventManager sharedAppleEventManager] dispatchRawAppleEvent:[event aeDesc]
        withRawReply:&reply handlerRefCon:&reply] == noErr);
}

bool usesKey(NSMenuItem* item, NSString* key, NSEventModifierFlags mask)
{
    return [[item keyEquivalent] isEqualToString:key] && [item keyEquivalentModifierMask] == mask;
}

void checkStartupFiles(Application& app, const char* const startupPath)
{
    std::vector<std::string> files;
    app.setOpenFilesCallback([&](const std::vector<std::string>& batch) {
        assert(app.isMainThread());
        files.insert(files.end(), batch.begin(), batch.end());
    });
    app.idle();
    assert(files == std::vector<std::string>{startupPath});
    app.setOpenFilesCallback({});
}

struct InputProbe : TopLevelWidget
{
    using TopLevelWidget::TopLevelWidget;
    std::string keys, text;
    ScrollEvent scroll;

    bool onKeyboard(const KeyboardEvent& event) override
    {
        const std::string name = event.key == kKeyShiftL ? "ShiftL"
                               : event.key == kKeyShiftR ? "ShiftR"
                               : event.key == kKeySuperL ? "SuperL"
                               : event.key == kKeyCapsLock ? "CapsLock"
                               : std::string(1, static_cast<char>(event.key));
        keys += (event.press ? event.isRepeat() ? " again " : " press " : " release ") + name;
        return true;
    }

    bool onCharacterInput(const CharacterInputEvent& event) override
    {
        text += event.string;
        return true;
    }

    bool onScroll(const ScrollEvent& event) override
    {
        scroll = event;
        return true;
    }

    void onDisplay() override {}
};

NSEvent* keyEvent(NSView* view, NSEventType type, NSString* characters, unsigned short keyCode,
                  NSUInteger flags = 0, BOOL repeat = NO)
{
    return [NSEvent keyEventWithType:type location:NSZeroPoint modifierFlags:flags timestamp:1.0
        windowNumber:[[view window] windowNumber] context:nil characters:characters
        charactersIgnoringModifiers:characters isARepeat:repeat keyCode:keyCode];
}

void checkKeys(Application& app, DGL_NAMESPACE::Window& window, NSView<NSTextInputClient>* view, InputProbe& probe)
{
    const auto take = [&probe] {
        std::string keys;
        keys.swap(probe.keys);
        return keys;
    };
    const auto hold = [&] {
        [view keyDown:keyEvent(view, NSEventTypeKeyDown, @"a", 0)];
        [view keyDown:keyEvent(view, NSEventTypeKeyDown, @"a", 0, 0, YES)];
        [view keyUp:keyEvent(view, NSEventTypeKeyUp, @"a", 0)];
        return take();
    };
    assert(hold() == " press a again a release a");
    window.setIgnoringKeyRepeat(true);
    assert(hold() == " press a release a");
    window.setIgnoringKeyRepeat(false);

    // A modifier key only sends its state: with the other side's, or without a side if a program sent it.
    const auto change = [&](unsigned short keyCode, NSUInteger flags) {
        [view flagsChanged:keyEvent(view, NSEventTypeFlagsChanged, @"", keyCode, flags)];
    };
    change(0x38, NX_SHIFTMASK | NX_DEVICELSHIFTKEYMASK);
    change(0x3C, NX_SHIFTMASK | NX_DEVICELSHIFTKEYMASK | NX_DEVICERSHIFTKEYMASK);
    change(0x38, NX_SHIFTMASK | NX_DEVICERSHIFTKEYMASK);
    change(0x3C, 0);
    assert(take() == " press ShiftL press ShiftR release ShiftL release ShiftR");
    change(0x37, NX_COMMANDMASK);
    change(0x37, 0);
    assert(take() == " press SuperL release SuperL");
    change(0x39, NX_ALPHASHIFTMASK);
    assert(take() == " press CapsLock release CapsLock");
    change(0x39, 0);
    assert(take() == " press CapsLock release CapsLock");

    // AppKit does not pass on the release of a key while Command is down.
    for (int i = 0; i < 2; ++i)
    {
        [NSApp postEvent:keyEvent(view, NSEventTypeKeyDown, @"z", 6, NSEventModifierFlagCommand) atStart:NO];
        [NSApp postEvent:keyEvent(view, NSEventTypeKeyUp, @"z", 6, NSEventModifierFlagCommand) atStart:NO];
    }
    app.idle();
    const std::string shortcut = take();
    if (shortcut != " press z release z press z release z")
        std::fprintf(stderr, "Command+Z twice sent:%s\n", shortcut.c_str());
    assert(shortcut == " press z release z press z release z");

    // The character viewer inserts text on its own, not while a key goes down.
    probe.text.clear();
    [NSApp postEvent:[NSEvent otherEventWithType:NSEventTypeApplicationDefined location:NSZeroPoint modifierFlags:0
        timestamp:1.0 windowNumber:0 context:nil subtype:0 data1:0 data2:0] atStart:NO];
    app.idle();
    [view insertText:@"\u00e9" replacementRange:NSMakeRange(NSNotFound, 0)];
    assert(probe.text == "\xc3\xa9");
}

void checkScrolling(NSView* view, InputProbe& probe)
{
    const auto scroll = [&](CGScrollEventUnit unit, int32_t y, int32_t x, int64_t momentum) {
        const CGEventRef event = CGEventCreateScrollWheelEvent(nullptr, unit, 2, y, x);
        assert(event != nullptr);
        CGEventSetIntegerValueField(event, kCGScrollWheelEventMomentumPhase, momentum);
        probe.scroll = {};
        [view scrollWheel:[NSEvent eventWithCGEvent:event]];
        CFRelease(event);
        return probe.scroll;
    };
    const auto near = [](double value, double expected) { return std::abs(value - expected) < 0.001; };
    const double scale = [[view window] backingScaleFactor];

    // The fingers move the content 40 points down and 10 to the left.
    Widget::ScrollEvent event = scroll(kCGScrollEventUnitPixel, 40, -10, 0);
    assert(event.precise && !event.isMomentum());
    assert(near(event.pixels.getX(), 10 * scale) && near(event.pixels.getY(), 40 * scale));
    assert(near(event.delta.getX(), 0.5) && near(event.delta.getY(), 2.0));
    event = scroll(kCGScrollEventUnitPixel, -8, 0, kCGMomentumScrollPhaseContinue);
    assert(event.precise && event.isMomentum() && near(event.pixels.getY(), -8 * scale));

    event = scroll(kCGScrollEventUnitLine, 3, 0, 0);
    assert(!event.precise && !event.isMomentum() && near(event.delta.getY(), 3.0));
    assert(near(event.pixels.getX(), 0.0) && near(event.pixels.getY(), 0.0));
}

void checkInputEvents()
{
    Application app(true);
    DGL_NAMESPACE::Window window(app);
    InputProbe probe(window);
    window.setSize(200, 120);
    window.show();
    window.focus();
    app.idle();
    auto* const view = reinterpret_cast<NSView<NSTextInputClient>*>(window.getNativeWindowHandle());
    checkScrolling(view, probe);
    checkKeys(app, window, view, probe);
    window.close();
    app.idle();
}

void checkNativeTimerRegistersDglTimer()
{
    using namespace std::chrono;
    Application app(true);
    app.idle();

    struct TimerState {
        Application& app;
        steady_clock::time_point scheduled;
        milliseconds latency;
    } state{app, {}, milliseconds::max()};
    TimerState* const timerState = &state;
    NSTimer* const nativeTimer = [NSTimer timerWithTimeInterval:0.05 repeats:NO block:^(NSTimer*) {
        timerState->scheduled = steady_clock::now();
        assert(timerState->app.addTimer(10, [timerState] {
            timerState->latency = duration_cast<milliseconds>(steady_clock::now() - timerState->scheduled);
            timerState->app.quit();
        }));
    }];
    [[NSRunLoop currentRunLoop] addTimer:nativeTimer forMode:NSDefaultRunLoopMode];
    const auto watchdog = app.addTimer(1500, [&] { app.quit(); });
    assert(watchdog);
    app.exec();
    [nativeTimer invalidate];
    assert(app.removeTimer(watchdog));
    assert(state.latency < milliseconds(500));
}

void checkNativeWaitPeerLifetime()
{
    Application app(true);
    app.idle();
    std::unique_ptr<Application> peer;
    auto* const createdPeer = &peer;
    Application* const runningApp = &app;
    NSTimer* const nativeTimer = [NSTimer timerWithTimeInterval:0.05 repeats:NO block:^(NSTimer*) {
        createdPeer->reset(new Application(true));
        assert(runningApp->post([runningApp] { runningApp->quit(); }));
    }];
    [[NSRunLoop currentRunLoop] addTimer:nativeTimer forMode:NSDefaultRunLoopMode];
    app.exec();
    [nativeTimer invalidate];

    // This world was created inside the wait and outlives its native autorelease scope.
    assert(peer);
    peer.reset();
}

// Run this test again as another process, in one of the modes that main() knows.
pid_t runMode(const char* const mode, std::vector<const char*> arguments)
{
    static const char* const path = strdup([[[NSBundle mainBundle] executablePath] fileSystemRepresentation]);
    arguments.insert(arguments.begin(), path);
    arguments.push_back(nullptr);
    const std::string selected = std::string("DAF_COCOA_TEST_MODE=") + mode;
    std::vector<char*> environment{const_cast<char*>(selected.c_str())};
    for (char** variable = *_NSGetEnviron(); *variable != nullptr; ++variable)
        environment.push_back(*variable);
    environment.push_back(nullptr);

    pid_t child = 0;
    assert(posix_spawn(&child, path, nullptr, nullptr, const_cast<char**>(arguments.data()), environment.data()) == 0);
    return child;
}

void checkExit(const pid_t child)
{
    int status = -1;
    assert(waitpid(child, &status, 0) == child);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

// AppKit reads the command line of the process as well, whatever the test passes to Application.
int openCommandLineFiles(const int argc, char* argv[])
{
    Application app(argc, argv);
    std::vector<std::string> files;
    app.setOpenFilesCallback([&](const std::vector<std::string>& batch) {
        files.insert(files.end(), batch.begin(), batch.end());
    });
    assert(app.addTimer(500, [&] { app.quit(); }));
    app.exec();
    assert(files == std::vector<std::string>(argv + 1, argv + argc));
    return 0;
}

int coverWindow(const char* const bounds)
{
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
    NSWindow* const cover = [[NSWindow alloc] initWithContentRect:NSRectFromString([NSString stringWithUTF8String:bounds])
                                                        styleMask:NSWindowStyleMaskBorderless
                                                          backing:NSBackingStoreBuffered
                                                            defer:NO];
    [cover setLevel:NSFloatingWindowLevel];
    [cover setBackgroundColor:[NSColor grayColor]];
    [cover orderFrontRegardless];
    [NSApp finishLaunching];
    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:1.5]];
    return 0;
}

// A window that another program hides entirely gets no frames. They have to come back by themselves,
// to an event loop that is asleep.
void checkCoveredWindow()
{
    Application app(true);
    DGL_NAMESPACE::Window window(app);
    window.setSize(200, 120);
    window.show();

    pid_t cover = 0;
    int status = -1;
    unsigned frames = 0;
    bool uncovered = false;
    double last = 0.0, longestGap = 0.0;
    assert(window.setFrameCallback([&](double, double) {
        const double now = app.getTime();
        if (cover != 0)
            longestGap = std::max(longestGap, now - last);
        last = now;
        if (++frames == 10)
        {
            NSView* const view = reinterpret_cast<NSView*>(window.getNativeWindowHandle());
            const NSRect bounds = NSInsetRect([[view window] frame], -20.0, -20.0);
            cover = runMode("cover", {[NSStringFromRect(bounds) UTF8String]});
        }
        if (cover != 0 && waitpid(cover, &status, WNOHANG) == cover)
        {
            uncovered = true;
            app.quit();
        }
    }));
    const auto watchdog = app.addTimer(8000, [&] { app.quit(); });
    assert(watchdog);
    app.exec();
    assert(app.removeTimer(watchdog));
    if (cover == 0)
        std::fprintf(stderr, "The window got %u frames. Is the screen locked?\n", frames);
    assert(cover != 0);
    assert(uncovered && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    assert(longestGap >= 1.0);
}

} // namespace

@interface CocoaPoolProbe : NSObject
@end

static bool poolProbeFreed = false;

@implementation CocoaPoolProbe
- (void)dealloc
{
    poolProbeFreed = true;
    [super dealloc];
}
@end

// Plug-ins and frameworks count on the thread's run loop, in a helper process without windows too.
static void checkWithoutWindows()
{
    Application app(true, Application::kTypeAuto, Application::kWindowSystemNone);
    Application* const runningApp = &app;
    __block unsigned blocks = 0, timers = 0;
    dispatch_async(dispatch_get_main_queue(), ^{ ++blocks; });
    app.idle();
    assert(blocks == 1);

    dispatch_async(dispatch_get_main_queue(), ^{ ++blocks; });
    [NSTimer scheduledTimerWithTimeInterval:0.02 repeats:NO block:^(NSTimer*) {
        ++timers;
        runningApp->quit();
    }];
    const auto watchdog = app.addTimer(3000, [&] { app.quit(); });
    app.exec();
    assert(blocks == 2 && timers == 1 && app.removeTimer(watchdog));

    // The process would show up in the Dock otherwise.
    assert(NSApp == nil);
}

@interface CocoaEventWindow : NSWindow
{
@public
    unsigned clicks;
}
@end

@implementation CocoaEventWindow
- (void)sendEvent:(NSEvent*)event
{
    if ([event type] == NSEventTypeLeftMouseDown)
        ++clicks;
    [super sendEvent:event];
}
@end

// Once a plug-in opens a window all the same, its events come from there too.
static void checkWindowOfPlugIn()
{
    Application app(true, Application::kTypeAuto, Application::kWindowSystemNone);
    CocoaEventWindow* const window = [[CocoaEventWindow alloc] initWithContentRect:NSMakeRect(0, 0, 100, 100)
                                                                         styleMask:NSWindowStyleMaskBorderless
                                                                           backing:NSBackingStoreBuffered
                                                                             defer:NO];
    [window setReleasedWhenClosed:NO];
    const auto click = [window] {
        [NSApp postEvent:[NSEvent mouseEventWithType:NSEventTypeLeftMouseDown location:NSMakePoint(50, 50)
                                       modifierFlags:0 timestamp:[[NSProcessInfo processInfo] systemUptime]
                                        windowNumber:[window windowNumber] context:nil eventNumber:1 clickCount:1
                                            pressure:1.0f]
                 atStart:NO];
    };
    click();
    app.idle();
    assert(window->clicks == 1);

    // The event is all that wakes the loop.
    const auto start = std::chrono::steady_clock::now();
    const auto watchdog = app.addTimer(5000, [&] { app.quit(); });
    struct Quitter : IdleCallback {
        Application& app;
        CocoaEventWindow* const window;
        Quitter(Application& a, CocoaEventWindow* const w) : app(a), window(w) {}
        void idleCallback() override
        {
            if (window->clicks == 2)
                app.quit();
        }
    } quitter(app, window);
    app.addIdleCallback(&quitter);
    std::thread worker([&] {
        @autoreleasepool {
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            click();
        }
    });
    app.exec();
    worker.join();
    app.removeIdleCallback(&quitter);
    assert(window->clicks == 2 && std::chrono::steady_clock::now() - start < std::chrono::seconds(3));
    assert(app.removeTimer(watchdog));
    [window close];
    [window release];
}

static void checkAutoreleasePool()
{
    Application app(true);
    assert(app.post([] { [[[CocoaPoolProbe alloc] init] autorelease]; }));
    app.idle();
    assert(poolProbeFreed);
}

int main(const int argc, char* argv[])
{
    alarm(20);
    checkWithoutWindows();
    @autoreleasepool {
        if (const char* const mode = std::getenv("DAF_COCOA_TEST_MODE"))
            return std::strcmp(mode, "cover") == 0 ? coverWindow(argv[1]) : openCommandLineFiles(argc, argv);

        auto* const native = (CocoaMenuTestApplication*)[CocoaMenuTestApplication sharedApplication];
        assert([native isKindOfClass:[CocoaMenuTestApplication class]]);

        CocoaMenuTestHost* const host = [[[CocoaMenuTestHost alloc] init] autorelease];
        NSMenu* const hostMenu = [[[NSMenu alloc] initWithTitle:@"Host"] autorelease];
        [native setDelegate:host];
        [native setMainMenu:hostMenu];
        {
            Application plugin(false);
            plugin.setAboutCallback([] { assert(false); });
            assert([native delegate] == host && [native mainMenu] == hostMenu);
        }
        assert([native delegate] == host && [native mainMenu] == hostMenu);
        char startupPath[] = "/tmp/daf-cocoa-startup-XXXXXX";
        char documentPath[] = "/tmp/daf-cocoa-document-XXXXXX";
        const int startup = mkstemp(startupPath);
        const int document = mkstemp(documentPath);
        assert(startup >= 0 && document >= 0);
        close(startup);
        close(document);
        char executable[] = "CocoaApplication";
        char option[] = "--";
        char* args[] = {executable, option, startupPath, nullptr};

        {
            Application hosted(3, args);
            checkStartupFiles(hosted, startupPath);
        }
        assert([native delegate] == host && [native mainMenu] == hostMenu);
        [native setDelegate:nil];
        [native setMainMenu:nil];

        NSMenuItem* installedAppItem = nil;
        id<NSApplicationDelegate> installedDelegate = nil;
        {
            Application app(3, args);
            const id<NSApplicationDelegate> delegate = [native delegate];
            assert(delegate != nil && [native activationPolicy] == NSApplicationActivationPolicyRegular);
            installedDelegate = [delegate retain];
            installedAppItem = [[[native mainMenu] itemAtIndex:0] retain];
            NSMenu* const menu = [installedAppItem submenu];
            assert([menu numberOfItems] == 8);
            NSMenuItem* const about = [menu itemAtIndex:0];
            NSMenuItem* const settings = [menu itemAtIndex:1];
            NSMenuItem* const hide = [menu itemAtIndex:3];
            NSMenuItem* const hideOthers = [menu itemAtIndex:4];
            NSMenuItem* const showAll = [menu itemAtIndex:5];
            NSMenuItem* const quit = [menu itemAtIndex:7];
            const auto command = NSEventModifierFlagCommand;
            assert([about isHidden] && [settings isHidden]);
            assert(usesKey(settings, @",", command) && usesKey(hide, @"h", command));
            assert(usesKey(hideOthers, @"h", command | NSEventModifierFlagOption));
            assert(usesKey(quit, @"q", command));

            app.idle();
            NSURL* const url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:documentPath]];
            openDocument(url);
            assert(![delegate applicationShouldHandleReopen:native hasVisibleWindows:NO]);
            assert([delegate applicationShouldHandleReopen:native hasVisibleWindows:YES]);

            unsigned aboutCalls = 0;
            unsigned settingsCalls = 0;
            unsigned reopenCalls = 0;
            unsigned quitCalls = 0;
            std::vector<std::string> files;
            app.setAboutCallback([&] { ++aboutCalls; });
            app.setSettingsCallback([&] { ++settingsCalls; });
            app.setReopenCallback([&] { ++reopenCalls; });
            app.setOpenFilesCallback([&](const std::vector<std::string>& batch) {
                assert(app.isMainThread());
                files.insert(files.end(), batch.begin(), batch.end());
            });
            app.setQuitRequestCallback([&] {
                ++quitCalls;
                assert(app.isMainThread());
                app.respondToQuitRequest(false);
            });
            assert(![about isHidden] && ![settings isHidden]);
            assert(invokeMenuItem(about) && invokeMenuItem(settings));
            assert(invokeMenuItem(hide) && invokeMenuItem(hideOthers) && invokeMenuItem(showAll));
            assert(invokeMenuItem(quit));
            assert(native->hidden == 1 && native->hiddenOthers == 1 && native->shownAll == 1);
            assert(!aboutCalls && !settingsCalls && !reopenCalls && !quitCalls && files.empty());
            app.idle();
            assert(aboutCalls == 1 && settingsCalls == 1 && reopenCalls == 1 && quitCalls == 1);
            assert(files.size() == 2 && files[0] == startupPath && files[1] == documentPath);
            app.setAboutCallback({});
            app.setSettingsCallback({});
            assert([about isHidden] && [settings isHidden]);

            app.setQuitRequestCallback([&] {
                ++quitCalls;
                assert(app.addTimer(10, [&] { app.respondToQuitRequest(false); }));
            });
            [native terminate:nil];
            assert(quitCalls == 2 && !app.isQuitting());

            CloseWindow window(app);
            window.show();
            app.idle();
            NSView* const view = reinterpret_cast<NSView*>(window.getNativeWindowHandle());
            assert(view && [view window]);
            [[view window] performClose:nil];
            assert(window.requests == 1 && window.isVisible());
            window.accept = true;
            [[view window] performClose:nil];
            assert(window.requests == 2 && !window.isVisible());
            assert(!app.isQuitting());
            assert(![delegate applicationShouldHandleReopen:native hasVisibleWindows:NO]);
            app.idle();
            assert(reopenCalls == 2);
            app.quit();

            Application peer(3, args);
            checkStartupFiles(peer, startupPath);
            unsigned peerQuitCalls = 0;
            peer.setQuitRequestCallback([&] {
                ++peerQuitCalls;
                peer.respondToQuitRequest(false);
            });
            [native terminate:nil];
            assert(peerQuitCalls == 1 && !peer.isQuitting());
        }
        assert([native delegate] != installedDelegate);
        assert([installedAppItem menu] == nil);
        [installedDelegate release];
        [installedAppItem release];

        {
            Application replacementOwner(true);
            assert([native delegate] != nil);
            assert([[native mainMenu] numberOfItems] > 0);
            [native setDelegate:host];
            [native setMainMenu:hostMenu];
        }
        assert([native delegate] == host && [native mainMenu] == hostMenu);
        [native setDelegate:nil];
        [native setMainMenu:nil];
        checkInputEvents();
        checkNativeTimerRegistersDglTimer();
        checkNativeWaitPeerLifetime();
        checkExit(runMode("open", {startupPath, documentPath}));

        // A helper process that has taken itself out of the Dock stays out of it.
        [native setActivationPolicy:NSApplicationActivationPolicyAccessory];
        {
            Application helper(true);
            assert([native delegate] != nil);
            assert([native activationPolicy] == NSApplicationActivationPolicyAccessory);
        }
        [native setActivationPolicy:NSApplicationActivationPolicyRegular];

        checkCoveredWindow();
        checkWindowOfPlugIn();
        checkAutoreleasePool();
        unlink(startupPath);
        unlink(documentPath);
    }
    return 0;
}
