// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#undef NDEBUG

#import <Cocoa/Cocoa.h>
#include <CoreServices/CoreServices.h>

#include "dgl/Application.hpp"
#include "dgl/Window.hpp"

#include <cassert>
#include <cstdlib>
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

} // namespace

int main()
{
    alarm(20);
    @autoreleasepool {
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
        [native setDelegate:nil];
        [native setMainMenu:nil];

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

            Application peer(true);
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
        unlink(startupPath);
        unlink(documentPath);
    }
    return 0;
}
