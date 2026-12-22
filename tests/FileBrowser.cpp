// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

// What the system's file dialog is given for each option, and what becomes of its answer. The answers come from a
// stand-in portal on Linux, and otherwise from the system's own dialog, which the test operates in place of a user.

#undef NDEBUG

#include "daf/DafUtils.hpp"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#define DAF_FILE_BROWSER_DIALOG_HPP_INCLUDED
#define FILE_BROWSER_DIALOG_DAF_NAMESPACE
#define FILE_BROWSER_DIALOG_NAMESPACE DAF_NAMESPACE
START_NAMESPACE_DAF
#include "daf/extra/FileBrowserDialogImpl.hpp"
END_NAMESPACE_DAF
#include "daf/extra/FileBrowserDialogImpl.cpp"

#ifdef DAF_OS_WINDOWS
# include <dlgs.h>
#endif
#ifdef HAVE_DBUS
# include "StandInPortal.hpp"
#endif

USE_NAMESPACE_DAF

static const FileBrowserOptions::Filter kSoundFilters[] = {
    { "Wave", "*.wav" },
    { "Compressed", "*.flac; *.ogg" },
};

struct Choice {
    std::vector<std::string> paths;
    int filter;
};

// Run the loop of a program until something is so.
template <class Condition>
static void waitUntil(const Condition& condition)
{
    // The first dialog can take the system a while.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (!condition())
    {
        assert(std::chrono::steady_clock::now() < deadline);
       #if defined(DAF_OS_MAC)
        @autoreleasepool {
            while (NSEvent* const event = [NSApp nextEventMatchingMask:NSEventMaskAny
                                                             untilDate:[NSDate dateWithTimeIntervalSinceNow:0.005]
                                                                inMode:NSDefaultRunLoopMode
                                                               dequeue:YES])
                [NSApp sendEvent:event];
        }
       #elif defined(DAF_OS_WINDOWS)
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
            DispatchMessageW(&message);
       #endif
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

// Wait for the answer to a dialog, and close it.
static Choice finish(const FileBrowserHandle browser)
{
    waitUntil([browser] { return fileBrowserIdle(browser); });

    const FileBrowserResult result = fileBrowserGetResult(browser);
    const Choice choice = { std::vector<std::string>(result.paths, result.paths + result.numPaths), result.filter };
    const char* const first = fileBrowserGetPath(browser);
    assert(choice.paths.empty() ? first == nullptr : choice.paths[0] == first);
    fileBrowserClose(browser);
    return choice;
}

static void checkFilters()
{
    assert(matchesPattern("Take 1.WAV", "*.wav") && matchesPattern("take.wav", "*.WAV"));
    assert(!matchesPattern("take.wave", "*.wav") && !matchesPattern("takewav", "*.wav"));
    assert(matchesPattern("take.aiff", "*.aif?") && !matchesPattern("take.aif", "*.aif?"));
    assert(matchesPattern("a.b.a.b.c", "*.a.b.c") && !matchesPattern("a.b.a.b", "*.a.b.c"));
    assert(matchesPattern("", "*") && matchesPattern("anything", "*") && !matchesPattern("", "?"));
    assert(matchesPattern("session 12.json", "session*.json") && !matchesPattern("my session.json", "session*.json"));

    const FileBrowserFilter sounds({ "Sounds", " *.wav ;*.tar.gz;;*.* " });
    assert((sounds.patterns == std::vector<std::string>{ "*.wav", "*.tar.gz", "*" }));
    assert(sounds.extension() == ".wav" && FileBrowserFilter::extensionOf("*.tar.gz") == ".tar.gz");
    assert(FileBrowserFilter::extensionOf("*").empty() && FileBrowserFilter::extensionOf("a*.wav").empty());
    assert(FileBrowserFilter({ nullptr, nullptr }).patterns.empty());
}

// A folder with some files, for as long as it lives
class TestFolder
{
public:
    std::string path;

   #ifdef DAF_OS_WINDOWS
    TestFolder()
    {
        WCHAR temporary[MAX_PATH + 1], full[MAX_PATH + 1];
        assert(GetTempPathW(MAX_PATH, temporary) != 0 && GetLongPathNameW(temporary, full, MAX_PATH) != 0);
        path = toUTF8(full) + "daf-files-\xc3\xa9-" + std::to_string(GetCurrentProcessId());
        assert(CreateDirectoryW(toUTF16(path).c_str(), nullptr));
        path += "\\";
    }

    ~TestFolder()
    {
        for (const std::string& file : files)
            DeleteFileW(toUTF16(file).c_str());
        RemoveDirectoryW(toUTF16(path).c_str());
    }

    void add(const std::string& name)
    {
        files.push_back(path + name);
        const HANDLE file = CreateFileW(toUTF16(files.back()).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
        assert(file != INVALID_HANDLE_VALUE);
        CloseHandle(file);
    }
   #else
    TestFolder()
    {
        const char* const temporary = std::getenv("TMPDIR");
        path = std::string(temporary != nullptr && temporary[0] != '\0' ? temporary : "/tmp") + "/daf-files-XXXXXX";
        assert(mkdtemp(&path[0]) != nullptr);
        char full[PATH_MAX];
        assert(realpath(path.c_str(), full) != nullptr);
        path = std::string(full) + "/";
    }

    ~TestFolder()
    {
        for (const std::string& file : files)
            unlink(file.c_str());
        rmdir(path.c_str());
    }

    void add(const std::string& name)
    {
        files.push_back(path + name);
        std::FILE* const file = std::fopen(files.back().c_str(), "w");
        assert(file != nullptr);
        std::fclose(file);
    }
   #endif

private:
    std::vector<std::string> files;
};

#ifdef DAF_OS_WINDOWS
// The dialog that the system shows for a handle
class SystemDialog
{
public:
    HWND window = nullptr;
    HWND name = nullptr;  // the text field for a name
    HWND types = nullptr; // the list of filters, if there is one

    explicit SystemDialog(const FileBrowserHandle browser)
    {
        waitUntil([this, browser] {
            EnumThreadWindows(browser->threadId, findWindow, reinterpret_cast<LPARAM>(this));
            if (window != nullptr)
                EnumChildWindows(window, findControl, reinterpret_cast<LPARAM>(this));
            return name != nullptr;
        });
    }

    static std::string textOf(const HWND control)
    {
        WCHAR text[1024] = {};
        SendMessageW(control, WM_GETTEXT, 1024, reinterpret_cast<LPARAM>(text));
        return toUTF8(text);
    }

    std::vector<std::string> listTypes() const
    {
        std::vector<std::string> list;
        const LRESULT count = types != nullptr ? SendMessageW(types, CB_GETCOUNT, 0, 0) : 0;
        for (LRESULT i = 0; i < count; ++i)
        {
            WCHAR text[1024] = {};
            SendMessageW(types, CB_GETLBTEXT, static_cast<WPARAM>(i), reinterpret_cast<LPARAM>(text));
            list.push_back(toUTF8(text));
        }
        return list;
    }

    void chooseType(const int index) const
    {
        SendMessageW(types, CB_SETCURSEL, static_cast<WPARAM>(index), 0);
        for (const WORD code : { CBN_SELCHANGE, CBN_SELENDOK })
            SendMessageW(GetParent(types), WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(types), code),
                         reinterpret_cast<LPARAM>(types));
    }

    // The dialog does not take WM_SETTEXT for a change by the user, and keeps the suggested name.
    void type(const std::string& text) const
    {
        SendMessageW(name, EM_SETSEL, 0, -1);
        SendMessageW(name, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(toUTF16(text).c_str()));
        assert(textOf(name) == text);
    }

    void press(const WORD button) const
    {
        PostMessageW(window, WM_COMMAND, button, 0);
    }

private:
    static BOOL CALLBACK findWindow(const HWND window, const LPARAM self)
    {
        if (IsWindowVisible(window))
            reinterpret_cast<SystemDialog*>(self)->window = window;
        return !IsWindowVisible(window);
    }

    static bool isA(const HWND window, const wchar_t* const type)
    {
        WCHAR name[64] = {};
        GetClassNameW(window, name, 64);
        return std::wcscmp(name, type) == 0;
    }

    static BOOL CALLBACK findControl(const HWND control, const LPARAM self)
    {
        SystemDialog& dialog(*reinterpret_cast<SystemDialog*>(self));
        if (!IsWindowVisible(control))
            return TRUE;
        // The field for the name of a folder is in no list.
        if (isA(control, L"Edit") && (isA(GetParent(control), L"ComboBox") || GetDlgCtrlID(control) == edt1))
            dialog.name = control;
        if (isA(control, L"ComboBox") && FindWindowExW(control, nullptr, L"Edit", nullptr) == nullptr)
            dialog.types = control;
        return TRUE;
    }
};

// Close a dialog that has no answer yet. A busy system can take longer to do that than the call waits.
static void closeUnanswered(const FileBrowserHandle browser)
{
    const HANDLE thread = OpenThread(SYNCHRONIZE, FALSE, browser->threadId);
    assert(thread != nullptr);
    fileBrowserClose(browser);
    waitUntil([thread] { return WaitForSingleObject(thread, 0) == WAIT_OBJECT_0; });
    CloseHandle(thread);
}

static void checkSystemDialog()
{
    TestFolder folder;
    for (const char* const name : { "a.wav", "b.wav" })
        folder.add(name);
    const HWND owner = CreateWindowW(L"STATIC", L"", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 300, 200, nullptr, nullptr,
                                     nullptr, nullptr);
    assert(owner != nullptr);

    // What the options ask for, with the extension of the filter
    FileBrowserOptions options;
    options.title = "Export";
    options.startDir = folder.path.c_str();
    options.filters = kSoundFilters;
    options.numFilters = 2;
    options.initialFilter = 1;
    options.saving = true;
    options.defaultName = "Mix 1.2";
    FileBrowserHandle browser = fileBrowserCreate(false, reinterpret_cast<uintptr_t>(owner), 1.0, options);
    assert(browser != nullptr && !fileBrowserIdle(browser));
    {
        const SystemDialog dialog(browser);
        assert(SystemDialog::textOf(dialog.window) == "Export" && GetWindow(dialog.window, GW_OWNER) == owner);
        assert(SystemDialog::textOf(dialog.name).compare(0, 7, "Mix 1.2") == 0);
        assert((dialog.listTypes() == std::vector<std::string>{ "Wave", "Compressed" }));
        assert(SendMessageW(dialog.types, CB_GETCURSEL, 0, 0) == 1);
        dialog.press(IDOK);
    }
    Choice choice = finish(browser);
    assert((choice.paths == std::vector<std::string>{ folder.path + "Mix 1.2.flac" }) && choice.filter == 1);
    assert(IsWindowEnabled(owner));

    // The extension goes with the filter that the user picks.
    browser = fileBrowserCreate(false, 0, 1.0, options);
    {
        const SystemDialog dialog(browser);
        dialog.chooseType(0);
        dialog.press(IDOK);
    }
    choice = finish(browser);
    assert((choice.paths == std::vector<std::string>{ folder.path + "Mix 1.2.wav" }) && choice.filter == 0);

    // A name that the user types gets the extension as well, unless it has it.
    for (const char* const extension : { ".flac", ".OGG" })
    {
        const std::string typed = std::string("Take \xc3\xa9") + (extension[1] == 'O' ? extension : "");
        browser = fileBrowserCreate(false, 0, 1.0, options);
        {
            const SystemDialog dialog(browser);
            dialog.type(typed);
            dialog.press(IDOK);
        }
        choice = finish(browser);
        assert((choice.paths == std::vector<std::string>{ folder.path + "Take \xc3\xa9" + extension }));
        assert(choice.filter == 1);
    }

    // The dialog can be closed while it asks whether to replace a file.
    options.initialFilter = 0;
    options.defaultName = "a";
    browser = fileBrowserCreate(false, reinterpret_cast<uintptr_t>(owner), 1.0, options);
    {
        const SystemDialog dialog(browser);
        dialog.press(IDOK);
        waitUntil([&dialog] { return !IsWindowEnabled(dialog.window); });
        assert(!fileBrowserIdle(browser));
        closeUnanswered(browser);
        assert(IsWindowEnabled(owner));
    }

    // Several files, and a cancel
    options.saving = false;
    options.multiple = true;
    for (const WORD button : { IDOK, IDCANCEL })
    {
        browser = fileBrowserCreate(false, 0, 1.0, options);
        {
            const SystemDialog dialog(browser);
            dialog.type("\"a.wav\" \"b.wav\"");
            dialog.press(button);
        }
        choice = finish(browser);
        assert(choice.paths == (button == IDOK ? std::vector<std::string>{ folder.path + "a.wav", folder.path + "b.wav" }
                                               : std::vector<std::string>()));
        assert(choice.filter == 0);
    }

    // A folder
    options.folders = true;
    options.multiple = false;
    browser = fileBrowserCreate(false, 0, 1.0, options);
    {
        const SystemDialog dialog(browser);
        assert(dialog.listTypes().empty());
        dialog.press(IDOK);
    }
    choice = finish(browser);
    assert(choice.paths.size() == 1 && choice.paths[0] + "\\" == folder.path && choice.filter == -1);

    // One that nobody answers can be closed, at once as well.
    options.folders = false;
    closeUnanswered(fileBrowserCreate(false, reinterpret_cast<uintptr_t>(owner), 1.0, options));
    assert(IsWindowEnabled(owner));

    // One that took too long to create does not show after all.
    FileDialogThread late;
    late.owner = owner;
    late.saving = late.multiple = late.folders = late.showHidden = late.hidePlaces = false;
    late.title = L"Late";
    late.filter = -1;
    late.abandoned = true;
    late.run();
    assert(late.created && late.finished && late.paths.empty());
    DestroyWindow(owner);
}
#endif

#ifdef DAF_OS_MAC
static BOOL lists(const FileBrowserHandle browser, const std::string& path)
{
    return [browser->delegate panel:browser->panel shouldEnableURL:[NSURL fileURLWithPath:toNSString(path)]];
}

static NSString* pathOf(NSURL* const url)
{
    return [[url URLByResolvingSymlinksInPath] path];
}

static bool isAt(NSURL* const url, const std::string& path)
{
    return [pathOf(url) isEqualToString:pathOf([NSURL fileURLWithPath:toNSString(path)])];
}

static NSPopUpButton* filterButton(const FileBrowserHandle browser)
{
    return [[[browser->panel accessoryView] subviews] firstObject];
}

static void chooseFilter(const FileBrowserHandle browser, const int index)
{
    NSPopUpButton* const button = filterButton(browser);
    [button selectItemAtIndex:index];
    [button sendAction:[button action] to:[button target]];
}

// A sheet can be answered by its window, as if the user had pressed its button.
static Choice accept(const FileBrowserHandle browser, NSWindow* const window)
{
    [window endSheet:browser->panel returnCode:NSModalResponseOK];
    return finish(browser);
}

static void checkSystemDialog()
{
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
    TestFolder folder;
    for (const char* const name : { "a.WAV", "b.ogg", "c.txt" })
        folder.add(name);

    FileBrowserOptions options;
    options.title = "Import";
    options.startDir = folder.path.c_str();
    options.filters = kSoundFilters;
    options.numFilters = 2;
    options.multiple = true;
    FileBrowserHandle browser = fileBrowserCreate(false, 0, 1.0, options);
    assert(browser != nullptr && !fileBrowserIdle(browser));
    NSOpenPanel* const open = static_cast<NSOpenPanel*>(browser->panel);
    assert([open isKindOfClass:[NSOpenPanel class]] && [[open title] isEqualToString:@"Import"]);
    assert(isAt([open directoryURL], folder.path));
    assert([open allowsMultipleSelection] && [open canChooseFiles] && ![open canChooseDirectories]);
    assert([[filterButton(browser) itemTitles] isEqualToArray:(@[ @"Wave", @"Compressed" ])]);
    assert(lists(browser, folder.path + "a.WAV") && lists(browser, folder.path));
    assert(!lists(browser, folder.path + "b.ogg") && !lists(browser, folder.path + "c.txt"));
    chooseFilter(browser, 1);
    assert(!lists(browser, folder.path + "a.WAV") && lists(browser, folder.path + "b.ogg"));
    waitUntil([open] { return [open isVisible]; });
    [open cancel:nil];
    Choice choice = finish(browser);
    assert(choice.paths.empty() && choice.filter == 1);

    NSWindow* const window = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 600, 500)
                                                         styleMask:NSWindowStyleMaskTitled
                                                           backing:NSBackingStoreBuffered
                                                             defer:NO];
    [window setReleasedWhenClosed:NO];
    [window orderFrontRegardless];
    const uintptr_t windowId = reinterpret_cast<uintptr_t>([window contentView]);

    // With nothing selected, the answer is the folder that the panel shows.
    options.folders = true;
    browser = fileBrowserCreate(false, windowId, 1.0, options);
    NSOpenPanel* const folders = static_cast<NSOpenPanel*>(browser->panel);
    assert(![folders canChooseFiles] && [folders canChooseDirectories] && [folders accessoryView] == nil);
    waitUntil([window, folders] { return [window attachedSheet] == folders; });
    choice = accept(browser, window);
    assert(choice.paths.size() == 1 && choice.paths[0] + "/" == folder.path && choice.filter == -1);

    // The extension goes with the filter that the user picks.
    options.folders = options.multiple = false;
    options.saving = true;
    options.defaultName = "Mix 1.2";
    for (const int filter : { 0, 1 })
    {
        browser = fileBrowserCreate(false, windowId, 1.0, options);
        NSSavePanel* const save = browser->panel;
        assert(![save isKindOfClass:[NSOpenPanel class]] && [save accessoryView] != nil);
        waitUntil([window, save] { return [window attachedSheet] == save; });
        if (filter != 0)
            chooseFilter(browser, filter);
        assert(![save allowsOtherFileTypes]);
        const std::string path = folder.path + (filter == 0 ? "Mix 1.2.wav" : "Mix 1.2.flac");
        waitUntil([save, &path] { return isAt([save URL], path); });
        choice = accept(browser, window);
        assert((choice.paths == std::vector<std::string>{ path }) && choice.filter == filter);
    }

    // The panel cannot be told of every pattern, and leaves a name that might fit one of those to the user.
    const FileBrowserOptions::Filter uncertain[] = { { "Wave", "*.wav" }, { "Other", "*.flac; *.aif?" } };
    options.filters = uncertain;
    browser = fileBrowserCreate(false, windowId, 1.0, options);
    assert([browser->panel allowsOtherFileTypes]);
    assert([[browser->panel allowedFileTypes] isEqualToArray:(@[ @"wav", @"flac" ])]);
    fileBrowserClose(browser);
    options.filters = kSoundFilters;

    // One that nobody answers can be closed, before and after it shows.
    for (const bool shown : { false, true })
    {
        browser = fileBrowserCreate(false, windowId, 1.0, options);
        NSSavePanel* const panel = [browser->panel retain];
        if (shown)
            waitUntil([window, panel] { return [window attachedSheet] == panel; });
        fileBrowserClose(browser);
        waitUntil([window] { return [window attachedSheet] == nil; });
        [panel release];
    }
    [window close];
    [window release];
}
#endif

#ifdef HAVE_DBUS
static std::string text(const std::string& value)
{
    return "'" + value + "'";
}

static void checkPortal(const char* const busAddress)
{
    StandInFileChooser portal;
    assert(portal.start(busAddress));
    typedef std::map<std::string, std::string> Options;
    TestFolder folder;

    // Tell a request's options from the token, which is different each time.
    const auto takeRequest = [&portal] {
        std::vector<StandInFileChooser::Request> requests = portal.takeRequests();
        assert(requests.size() == 1 && requests[0].options.erase("handle_token") == 1);
        return requests[0];
    };
    const std::string wave = "('Wave', [(0, '*.[wW][aA][vV]')])";
    const std::string compressed = "('Compressed', [(0, '*.[fF][lL][aA][cC]'), (0, '*.[oO][gG][gG]')])";

    // Nothing asked for
    portal.answer({ { "file:///one/file.txt" }, -1 });
    FileBrowserOptions options;
    options.startDir = "/start here";
    Choice choice = finish(fileBrowserCreate(false, 0, 1.0, options));
    StandInFileChooser::Request request = takeRequest();
    assert(request.method == "OpenFile" && request.title == "FileBrowser" && request.parentWindow.empty());
    assert((request.options == Options{ { "current_folder", "b'/start here/'" } }));
    assert((choice.paths == std::vector<std::string>{ "/one/file.txt" }) && choice.filter == -1);

    // Several files, with filters. Letters outside ASCII are encoded byte by byte, and a file elsewhere is no path.
    portal.answer({ { "file:///a/%C3%A9t%C3%A9%20100%25.flac", "sftp://server/b.flac", "file:///a/b%zz%00.ogg" }, 1 });
    options.title = "Import";
    options.filters = kSoundFilters;
    options.numFilters = 2;
    options.multiple = true;
    options.parentHandle = "wayland:abc";
    choice = finish(fileBrowserCreate(false, 0, 1.0, options));
    request = takeRequest();
    assert(request.title == "Import" && request.parentWindow == "wayland:abc");
    assert((request.options == Options{ { "current_folder", "b'/start here/'" }, { "multiple", "true" },
                                        { "filters", "[" + wave + ", " + compressed + "]" },
                                        { "current_filter", wave } }));
    assert((choice.paths == std::vector<std::string>{ "/a/\xc3\xa9t\xc3\xa9 100%.flac", "/a/b%zz%00.ogg" }));
    assert(choice.filter == 1);

    // A cancel, which leaves everything as it was
    portal.answer({ {}, 0 });
    options.multiple = false;
    options.initialFilter = 1;
    options.parentHandle = "x11:1a2b";
    choice = finish(fileBrowserCreate(false, 0, 1.0, options));
    request = takeRequest();
    assert(request.options["current_filter"] == compressed && request.options.count("multiple") == 0);
    assert(request.parentWindow == "x11:1a2b");
    assert(choice.paths.empty() && choice.filter == 1);

    // Folders have no filters.
    portal.answer({ { "file:///songs" }, -1 });
    options.folders = options.saving = true;
    choice = finish(fileBrowserCreate(false, 0, 1.0, options));
    request = takeRequest();
    assert(request.method == "OpenFile");
    assert((request.options == Options{ { "current_folder", "b'/start here/'" }, { "directory", "true" } }));
    assert((choice.paths == std::vector<std::string>{ "/songs" }) && choice.filter == -1);

    // The suggested name gets the extension of the filter, and one that the user types without it as well.
    const std::string uri = "file://" + folder.path;
    portal.answer({ { uri + "Take%202.1" }, 0 });
    options.folders = false;
    options.initialFilter = 0;
    options.defaultName = "Mix 1.2";
    options.startDir = folder.path.c_str();
    choice = finish(fileBrowserCreate(false, 0, 1.0, options));
    request = takeRequest();
    assert(request.method == "SaveFile" && request.options["current_name"] == text("Mix 1.2.wav"));
    assert(request.options.count("multiple") == 0 && request.options.count("directory") == 0);
    assert((choice.paths == std::vector<std::string>{ folder.path + "Take 2.1.wav" }) && choice.filter == 0);

    // The suggestion's extension goes when the user picks another filter. A name typed to fit one stays.
    const struct {
        const char* name;
        int picked;
        const char* saved;
        int filter;
    } names[] = {
        { "Mix.wav", 0, "Mix.wav", 0 },
        { "Mix.WAV", 1, "Mix.flac", 1 },
        { "Mix.ogg", 0, "Mix.ogg", 1 },
        { "Mix.ogg", 1, "Mix.ogg", 1 },
        { "Mix.txt", 1, "Mix.txt.flac", 1 },
        { "Mix.wav", -1, "Mix.wav", 0 },
    };
    for (const auto& name : names)
    {
        portal.answer({ { uri + name.name }, name.picked });
        choice = finish(fileBrowserCreate(false, 0, 1.0, options));
        takeRequest();
        assert((choice.paths == std::vector<std::string>{ folder.path + name.saved }) && choice.filter == name.filter);
    }

    // The portal has asked about "Mix", and "Mix.wav" is there. The user gets to see that name.
    folder.add("Mix.wav");
    for (const bool replace : { true, false })
    {
        portal.answer({ { uri + "Mix" }, 0 });
        portal.answer({ replace ? std::vector<std::string>{ uri + "Mix.wav" } : std::vector<std::string>(), 0 });
        options.startDir = "/";
        choice = finish(fileBrowserCreate(false, 0, 1.0, options));
        std::vector<StandInFileChooser::Request> requests = portal.takeRequests();
        assert(requests.size() == 2 && requests[1].method == "SaveFile");
        assert(requests[1].options["handle_token"] != requests[0].options["handle_token"]);
        assert(requests[1].options["current_name"] == text("Mix.wav"));
        assert(requests[1].options["current_folder"] == "b" + text(folder.path));
        assert(choice.paths == (replace ? std::vector<std::string>{ folder.path + "Mix.wav" } : std::vector<std::string>()));
    }

    // A file that every filter takes needs no extension.
    const FileBrowserOptions::Filter anything = { "All files", "*.*" };
    portal.answer({ { uri + "notes" }, 0 });
    options.filters = &anything;
    options.numFilters = 1;
    choice = finish(fileBrowserCreate(false, 0, 1.0, options));
    assert(takeRequest().options["filters"] == "[('All files', [(0, '*')])]");
    assert((choice.paths == std::vector<std::string>{ folder.path + "notes" }) && choice.filter == 0);

    // Next to another filter, that is up to the one that the user picks.
    const FileBrowserOptions::Filter waveOrAnything[] = { kSoundFilters[0], anything };
    options.filters = waveOrAnything;
    options.numFilters = 2;
    for (const int picked : { 0, 1 })
    {
        portal.answer({ { uri + "Take%203.1" }, picked });
        choice = finish(fileBrowserCreate(false, 0, 1.0, options));
        takeRequest();
        assert((choice.paths == std::vector<std::string>{ folder.path + (picked == 0 ? "Take 3.1.wav" : "Take 3.1") }));
        assert(choice.filter == picked);
    }

    // A program in a sandbox can only write to the file that the portal returns.
    const char* const inSandbox[][2] = {
        { "/run/user/1000/doc/1a2b3c4d/Take", "/run/user/1000/doc/1a2b3c4d/Take" },
        { "/run/flatpak/doc/1a2b3c4d/Take", "/run/flatpak/doc/1a2b3c4d/Take" },
        { "/run/user/1000/other/doc/Take", "/run/user/1000/other/doc/Take.wav" },
        { "/run/user/1000", "/run/user/1000.wav" },
    };
    for (const auto& path : inSandbox)
    {
        portal.answer({ { std::string("file://") + path[0] }, 0 });
        choice = finish(fileBrowserCreate(false, 0, 1.0, options));
        takeRequest();
        assert((choice.paths == std::vector<std::string>{ path[1] }) && choice.filter == 0);
    }

    // Filters with the same label are told apart by their patterns, in which only * and ? have a meaning.
    const FileBrowserOptions::Filter twins[] = { { "Take", "*.wav;[1]*.aif" }, { "Take", "*.wav;a\\b.ogg" } };
    options.filters = twins;
    options.numFilters = 2;
    for (const int round : { 0, 1, 2, 3 })
    {
        const int picked = round % 2;
        portal.plainPatterns = round >= 2;
        portal.answer({ { uri + "Take.wav" }, picked });
        choice = finish(fileBrowserCreate(false, 0, 1.0, options));
        assert(takeRequest().options["filters"] ==
               "[('Take', [(0, '*.[wW][aA][vV]'), (0, '[[]1]*.[aA][iI][fF]')]), "
               "('Take', [(0, '*.[wW][aA][vV]'), (0, '[aA]\\\\[bB].[oO][gG][gG]')])]");
        assert(choice.filter == picked);
    }

    // One that nobody answers can be closed.
    const FileBrowserHandle open = fileBrowserCreate(false, 0, 1.0, options);
    assert(open != nullptr && !fileBrowserIdle(open));
    fileBrowserClose(open);
}

// Nothing to wait for if the portal has no dialog for these options
static void checkPortalWithout(const char* const busAddress, const dbus_uint32_t version, const bool refuses,
                               const FileBrowserOptions& options, const size_t requests)
{
    StandInFileChooser portal;
    portal.version = version;
    portal.refuses = refuses;
    assert(portal.start(busAddress));
    assert(fileBrowserCreate(false, 0, 1.0, options) == nullptr);
    assert(portal.takeRequests().size() == requests);
}
#endif

#ifdef HAVE_X11
static std::vector<std::string> listedFiles()
{
    std::vector<std::string> names;
    for (int i = 0; i < _dircount; ++i)
        names.push_back(_dirlist[i].name);
    std::sort(names.begin(), names.end());
    return names;
}

// The dialog for X11 without a portal opens one file, and lists what fits any of the filters.
static void checkX11Dialog()
{
    TestFolder folder;
    for (const char* const name : { "a.wav", "b.OGG", "c.txt" })
        folder.add(name);

    FileBrowserOptions options;
    options.startDir = folder.path.c_str();
    options.filters = kSoundFilters;
    options.numFilters = 2;
    FileBrowserHandle browser = fileBrowserCreate(false, 0, 1.0, options);
    assert(browser != nullptr && !fileBrowserIdle(browser));
    assert((listedFiles() == std::vector<std::string>{ "a.wav", "b.OGG" }));
    cb_filter(browser->x11display);
    assert((listedFiles() == std::vector<std::string>{ "a.wav", "b.OGG", "c.txt" }));

    // the user picks the second file
    fib_select(browser->x11display, 0);
    for (int i = 0; i < _dircount; ++i)
        if (std::strcmp(_dirlist[i].name, "b.OGG") == 0)
            fib_select(browser->x11display, i);
    XEvent event = {};
    event.type = KeyPress;
    event.xkey.window = _fib_win;
    event.xkey.keycode = XKeysymToKeycode(browser->x11display, XK_Return);
    XSendEvent(browser->x11display, _fib_win, False, KeyPressMask, &event);
    const Choice choice = finish(browser);
    assert((choice.paths == std::vector<std::string>{ folder.path + "b.OGG" }) && choice.filter == 1);

    // The next dialog starts with its filter again, unless its button is checked, or lists everything if it has none.
    for (const FileBrowserOptions::ButtonState state : { FileBrowserOptions::kButtonVisibleUnchecked,
                                                         FileBrowserOptions::kButtonVisibleChecked,
                                                         FileBrowserOptions::kButtonInvisible })
    {
        options.buttons.listAllFiles = state;
        browser = fileBrowserCreate(false, 0, 1.0, options);
        assert(browser != nullptr);
        assert(listedFiles().size() == (state == FileBrowserOptions::kButtonVisibleChecked ? 3 : 2));
        fileBrowserClose(browser);
    }
    options.filters = nullptr;
    browser = fileBrowserCreate(false, 0, 1.0, options);
    assert(browser != nullptr && listedFiles().size() == 3);
    fileBrowserClose(browser);
}
#endif

int main()
{
    checkFilters();

   #if defined(DAF_OS_MAC)
    @autoreleasepool {
        checkSystemDialog();
    }
   #elif defined(DAF_OS_WINDOWS)
    checkSystemDialog();
   #else
    FileBrowserOptions saving, several, folders;
    saving.saving = several.multiple = folders.folders = true;

   #ifdef HAVE_DBUS
    PrivateSessionBus bus;
    if (bus.start())
    {
        setenv("DBUS_SESSION_BUS_ADDRESS", bus.address.c_str(), 1);
        checkPortal(bus.address.c_str());
        checkPortalWithout(bus.address.c_str(), 2, false, folders, 0);
        checkPortalWithout(bus.address.c_str(), 0, false, saving, 0);
        checkPortalWithout(bus.address.c_str(), 4, true, saving, 1);
    }
    else
    {
        std::puts("FileBrowser: no dbus-daemon to run a portal on, the portal's dialog is not checked");
        setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent/daf-file-browser-test", 1);
    }
   #endif

    // Without a portal there is at most the X11 dialog, which opens single files.
    for (const FileBrowserOptions* const options : { &saving, &several, &folders })
        assert(fileBrowserCreate(false, 0, 1.0, *options) == nullptr);
   #ifdef HAVE_X11
    if (std::getenv("DISPLAY") != nullptr)
    {
        checkX11Dialog();
       #ifdef HAVE_DBUS
        // The same goes for a portal that is there but does not take the request.
        StandInFileChooser portal;
        portal.refuses = true;
        if (!bus.address.empty())
        {
            assert(portal.start(bus.address.c_str()));
            checkX11Dialog();
            assert(portal.takeRequests().size() == 5);
        }
       #endif
    }
   #endif
   #endif

    return 0;
}
