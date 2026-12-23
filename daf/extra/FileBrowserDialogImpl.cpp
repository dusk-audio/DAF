/*
 * DISTRHO Plugin Framework (DPF)
 * Copyright (C) 2012-2024 Filipe Coelho <falktx@falktx.com>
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

#if !defined(DAF_FILE_BROWSER_DIALOG_HPP_INCLUDED) && !defined(DGL_FILE_BROWSER_DIALOG_HPP_INCLUDED)
# error bad include
#endif
#if !defined(FILE_BROWSER_DIALOG_DAF_NAMESPACE) && !defined(FILE_BROWSER_DIALOG_DGL_NAMESPACE)
# error bad usage
#endif

#include "ScopedPointer.hpp"
#include "String.hpp"

#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#ifdef DAF_OS_MAC
# import <Cocoa/Cocoa.h>
#endif

#ifdef DAF_OS_WASM
# include <emscripten/emscripten.h>
# include <sys/stat.h>
#endif

#ifdef DAF_OS_WINDOWS
# include <direct.h>
# include <process.h>
# include <winsock2.h>
# include <windows.h>
# include <commctrl.h>
# include <objbase.h>
# include <shobjidl.h>
#else
# include <unistd.h>
#endif

#ifdef HAVE_DBUS
# include <dbus/dbus.h>
#endif

#ifdef HAVE_X11
# define DBLCLKTME 400
# include "sofd/libsofd.h"
# if defined(__GNUC__) && (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 6))
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wcast-qual"
#  pragma GCC diagnostic ignored "-Wconversion"
#  pragma GCC diagnostic ignored "-Wfloat-conversion"
#  pragma GCC diagnostic ignored "-Wshadow"
#  pragma GCC diagnostic ignored "-Wsign-conversion"
#  pragma GCC diagnostic ignored "-Wstrict-overflow"
# endif
# include "sofd/libsofd.c"
# if defined(__GNUC__) && (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 6))
#  pragma GCC diagnostic pop
# endif
# undef HAVE_MNTENT
# undef MAX
# undef MIN
// X11/Xos.h's compatibility macro collides with C++20 calendar member names.
# undef index
#endif

#ifdef DAF_OS_MAC
// A class name of its own for each binary and namespace, since they are global in a process
# ifndef DAF_MACOS_NAMESPACE_TIME
#  define DAF_MACOS_NAMESPACE_TIME __apple_build_version__
# endif
# define DAF_FILE_PANEL_DELEGATE_HELPER2(NS, TIME) FilePanelDelegate_ ## NS ## _ ## TIME
# define DAF_FILE_PANEL_DELEGATE_HELPER(NS, TIME) DAF_FILE_PANEL_DELEGATE_HELPER2(NS, TIME)
# define FilePanelDelegate DAF_FILE_PANEL_DELEGATE_HELPER(FILE_BROWSER_DIALOG_NAMESPACE, DAF_MACOS_NAMESPACE_TIME)

@interface FilePanelDelegate : NSObject<NSOpenSavePanelDelegate>
{
@public
    FILE_BROWSER_DIALOG_NAMESPACE::FileBrowserData* browser; // null once the dialog is closed
}
- (void)chooseFilter:(NSPopUpButton*)button;
@end
#endif

#ifdef FILE_BROWSER_DIALOG_DGL_NAMESPACE
START_NAMESPACE_DGL
using DAF_NAMESPACE::ScopedPointer;
using DAF_NAMESPACE::String;
#else
START_NAMESPACE_DAF
#endif

// --------------------------------------------------------------------------------------------------------------------
// file name filters

static char toLowerCase(const char c) noexcept
{
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

// A pattern has * for any text and ? for any character.
static bool matchesPattern(const char* name, const char* pattern) noexcept
{
    const char* afterStar = nullptr;
    const char* retry = nullptr;

    while (*name != '\0')
    {
        if (*pattern == '*')
        {
            afterStar = ++pattern;
            retry = name;
        }
        else if (*pattern == '?' || toLowerCase(*pattern) == toLowerCase(*name))
        {
            ++pattern;
            ++name;
        }
        else if (afterStar != nullptr)
        {
            pattern = afterStar;
            name = ++retry;
        }
        else
        {
            return false;
        }
    }

    while (*pattern == '*')
        ++pattern;
    return *pattern == '\0';
}

struct FileBrowserFilter {
    std::string label;
    std::vector<std::string> patterns;

    explicit FileBrowserFilter(const FileBrowserOptions::Filter& filter)
        : label(filter.label != nullptr ? filter.label : "")
    {
        std::string pattern;
        for (const char* c = filter.patterns != nullptr ? filter.patterns : ""; ; ++c)
        {
            if (*c != ';' && *c != '\0')
            {
                if (*c != ' ' || !pattern.empty())
                    pattern += *c;
                continue;
            }

            while (!pattern.empty() && pattern.back() == ' ')
                pattern.pop_back();
            if (!pattern.empty())
                patterns.push_back(pattern == "*.*" ? "*" : pattern);
            pattern.clear();

            if (*c == '\0')
                break;
        }
    }

    bool matches(const std::string& name) const noexcept
    {
        for (const std::string& pattern : patterns)
            if (matchesPattern(name.c_str(), pattern.c_str()))
                return true;
        return false;
    }

    bool matchesAll() const noexcept
    {
        return std::find(patterns.begin(), patterns.end(), "*") != patterns.end();
    }

    // What a pattern such as "*.wav" asks a name to end with, or nothing for any other pattern
    static std::string extensionOf(const std::string& pattern)
    {
        return pattern.length() > 2 && pattern.compare(0, 2, "*.") == 0
            && pattern.find_first_of("*?", 1) == std::string::npos ? pattern.substr(1) : std::string();
    }

    std::string extension() const
    {
        return patterns.empty() ? std::string() : extensionOf(patterns.front());
    }

    static bool endsWith(const std::string& name, const std::string& extension) noexcept
    {
        return matchesPattern(name.c_str(), ("*" + extension).c_str());
    }
};

#ifdef HAVE_X11
// Xlib error handlers are process-global, so errors raised on other displays (the host's own
// connection, say) go on to the handler this one replaced instead of being swallowed here.
static bool x11TopLevelQueryFailed = false;
static Display* x11TopLevelQueryDisplay = nullptr;
static int (*x11TopLevelPreviousHandler)(Display*, XErrorEvent*) = nullptr;

static int x11TopLevelErrorHandler(Display* const display, XErrorEvent* const event)
{
    if (display == x11TopLevelQueryDisplay)
    {
        x11TopLevelQueryFailed = true;
        return 0;
    }

    return x11TopLevelPreviousHandler != nullptr ? x11TopLevelPreviousHandler(display, event) : 0;
}

// An embedded view is a child window that the window manager knows nothing about, while portals and
// window managers expect a top-level client window as a dialog's parent. Walk up from the view to
// the first ancestor carrying WM_STATE (set by the window manager on managed client windows), or to
// the root's direct child when none does, which is the closest thing to a top-level available.
// Returns the window unchanged if the tree cannot be queried (e.g. a window destroyed mid-walk).
static ::Window getX11TopLevelWindow(Display* const display, const ::Window window)
{
    if (display == nullptr || window == 0)
        return window;

    const Atom wmState = XInternAtom(display, "WM_STATE", True);

    // A non-existent window is not fatal here, so keep Xlib's default handler from exiting the host
    x11TopLevelQueryDisplay = display;
    x11TopLevelQueryFailed = false;
    x11TopLevelPreviousHandler = XSetErrorHandler(x11TopLevelErrorHandler);

    ::Window current = window;
    ::Window result = window;

    for (int depth = 0; depth < 64; ++depth)
    {
        if (wmState != None)
        {
            Atom type = None;
            int format = 0;
            unsigned long numItems = 0, bytesAfter = 0;
            unsigned char* data = nullptr;

            const int status = XGetWindowProperty(display, current, wmState, 0, 0, False, AnyPropertyType,
                                                  &type, &format, &numItems, &bytesAfter, &data);

            if (data != nullptr)
                XFree(data);

            if (x11TopLevelQueryFailed || status != Success)
                break;

            if (type != None)
            {
                result = current;
                break;
            }
        }

        ::Window root = 0, parent = 0;
        ::Window* children = nullptr;
        uint numChildren = 0;

        const Status ok = XQueryTree(display, current, &root, &parent, &children, &numChildren);

        if (children != nullptr)
            XFree(children);

        if (x11TopLevelQueryFailed || ok == 0 || parent == 0)
            break;

        if (parent == root)
        {
            result = current;
            break;
        }

        current = parent;
    }

    XSync(display, False);
    XSetErrorHandler(x11TopLevelPreviousHandler);
    x11TopLevelPreviousHandler = nullptr;
    x11TopLevelQueryDisplay = nullptr;

    return x11TopLevelQueryFailed ? window : result;
}
#endif

#ifdef HAVE_DBUS
static constexpr bool isHexChar(const char c) noexcept
{
    return c >= '0' && c <= 'f' && (c <= '9' || (c >= 'A' && c <= 'F') || c >= 'a');
}

static constexpr int toHexChar(const char c) noexcept
{
    return c >= '0' && c <= '9' ? c - '0' : (c >= 'A' && c <= 'F' ? c - 'A' : c - 'a') + 10;
}

// xdg-desktop-portal sends a request's Response to the caller alone, but the documentation asks a client to
// subscribe to it all the same, before the call. That is every Response rather than one path, since a portal
// older than handle_token names its request only in the reply; fileBrowserIdle picks this dialog's by path.
// Without an error to fill, the call does not wait for the bus to answer.
static void addPortalResponseMatch(DBusConnection* const dbuscon)
{
    dbus_bus_add_match(dbuscon, "type='signal',interface='org.freedesktop.portal.Request',member='Response'", nullptr);
}
#endif

// --------------------------------------------------------------------------------------------------------------------

#ifdef DAF_OS_WASM
# define DAF_WASM_NAMESPACE_MACRO_HELPER(NS, SEP, FUNCTION) NS ## SEP ## FUNCTION
# define DAF_WASM_NAMESPACE_MACRO(NS, FUNCTION) DAF_WASM_NAMESPACE_MACRO_HELPER(NS, _, FUNCTION)
# define DAF_WASM_NAMESPACE_HELPER(NS) #NS
# define DAF_WASM_NAMESPACE(NS) DAF_WASM_NAMESPACE_HELPER(NS)
# define fileBrowserSetPathNamespaced DAF_WASM_NAMESPACE_MACRO(FILE_BROWSER_DIALOG_NAMESPACE, fileBrowserSetPath)
# define fileBrowserSetPathFuncName DAF_WASM_NAMESPACE(FILE_BROWSER_DIALOG_NAMESPACE) "_fileBrowserSetPath"

// FIXME use world class name as prefix
static bool openWebBrowserFileDialog(const char* const funcname, void* const handle)
{
    const char* const nameprefix = DAF_WASM_NAMESPACE(FILE_BROWSER_DIALOG_NAMESPACE);

    return EM_ASM_INT({
        var canvasFileObjName = UTF8ToString($0) + "_file_open";
        var canvasFileOpenElem = document.getElementById(canvasFileObjName);

        var jsfuncname = UTF8ToString($1);
        var jsfunc = Module.cwrap(jsfuncname, 'null', ['number', 'string']);

        if (canvasFileOpenElem) {
            document.body.removeChild(canvasFileOpenElem);
        }

        canvasFileOpenElem = document.createElement('input');
        canvasFileOpenElem.type = 'file';
        canvasFileOpenElem.id = canvasFileObjName;
        canvasFileOpenElem.style.display = 'none';
        document.body.appendChild(canvasFileOpenElem);

        canvasFileOpenElem.onchange = function(e) {
            if (!canvasFileOpenElem.files) {
                jsfunc($2, "");
                return;
            }

            // store uploaded files inside a specific dir
            try {
                Module.FS.mkdir('/userfiles');
            } catch (e) {}

            var file = canvasFileOpenElem.files[0];
            var filename = '/userfiles/' + file.name;
            var reader = new FileReader();

            reader.onloadend = function(e) {
                var content = new Uint8Array(reader.result);
                Module.FS.writeFile(filename, content);
                jsfunc($2, filename);
            };

            reader.readAsArrayBuffer(file);
        };

        canvasFileOpenElem.click();
        return 1;
    }, nameprefix, funcname, handle) != 0;
}

static bool downloadWebBrowserFile(const char* const filename)
{
    const char* const nameprefix = DAF_WASM_NAMESPACE(FILE_BROWSER_DIALOG_NAMESPACE);

    return EM_ASM_INT({
        var canvasFileObjName = UTF8ToString($0) + "_file_save";
        var jsfilename = UTF8ToString($1);

        var canvasFileSaveElem = document.getElementById(canvasFileObjName);
        if (canvasFileSaveElem) {
            // only 1 file save allowed at once
            console.warn("One file save operation already in progress, refusing to open another");
            return 0;
        }

        canvasFileSaveElem = document.createElement('a');
        canvasFileSaveElem.download = jsfilename;
        canvasFileSaveElem.id = canvasFileObjName;
        canvasFileSaveElem.style.display = 'none';
        document.body.appendChild(canvasFileSaveElem);

        var content = Module.FS.readFile('/userfiles/' + jsfilename);
        canvasFileSaveElem.href = URL.createObjectURL(new Blob([content]));
        canvasFileSaveElem.click();

        setTimeout(function() {
            URL.revokeObjectURL(canvasFileSaveElem.href);
            document.body.removeChild(canvasFileSaveElem);
        }, 2000);
        return 1;
    }, nameprefix, filename) != 0;
}
#endif

// --------------------------------------------------------------------------------------------------------------------

#ifdef DAF_OS_WINDOWS
static std::wstring toUTF16(const std::string& text)
{
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    std::vector<WCHAR> wide(size > 0 ? size : 1);
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, wide.data(), size);
    return wide.data();
}

static std::string toUTF8(const WCHAR* const text)
{
    const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    std::vector<char> narrow(size > 0 ? size : 1);
    WideCharToMultiByte(CP_UTF8, 0, text, -1, narrow.data(), size, nullptr, nullptr);
    return narrow.data();
}

// Wait for an object while this thread's windows go on to answer the dialog, which talks to its owner.
static bool waitAnsweringMessages(const HANDLE object, const DWORD milliseconds)
{
    const DWORD start = GetTickCount();
    for (;;)
    {
        const DWORD elapsed = GetTickCount() - start;
        const DWORD remaining = elapsed < milliseconds ? milliseconds - elapsed : 0;
        const DWORD result = MsgWaitForMultipleObjects(1, &object, FALSE, remaining, QS_SENDMESSAGE);
        if (result != WAIT_OBJECT_0 + 1)
            return result == WAIT_OBJECT_0;

        MSG message;
        PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
    }
}

// The dialog runs a message loop of its own until the user is done, so it gets a thread.
// The thread owns this together with the dialog's handle, in case it outlives that.
struct FileDialogThread {
    HWND owner;
    bool saving, multiple, folders, showHidden, hidePlaces;
    std::wstring title, startDir, defaultName, extension;
    std::vector<std::pair<std::wstring, std::wstring>> filters;
    int filter;

    std::vector<std::string> paths;
    std::atomic<bool> finished;
    std::atomic<bool> abandoned; // nobody waits for the answer any more
    bool created;
    const HANDLE answered; // set once it is known whether there is a dialog

    FileDialogThread()
        : finished(false),
          abandoned(false),
          created(false),
          answered(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}

    ~FileDialogThread()
    {
        CloseHandle(answered);
    }

    void run()
    {
        if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)))
        {
            IFileDialog* dialog = nullptr;
            if (FAILED(CoCreateInstance(saving ? __uuidof(FileSaveDialog) : __uuidof(FileOpenDialog), nullptr,
                                        CLSCTX_INPROC_SERVER, __uuidof(IFileDialog), reinterpret_cast<void**>(&dialog))))
                dialog = nullptr;

            // The loop of the dialog runs this timer too, whenever it gets there.
            const HWND timer = CreateWindowW(L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
            created = dialog != nullptr && configure(dialog) && timer != nullptr
                   && SetTimer(timer, reinterpret_cast<UINT_PTR>(this), 50, closeAbandoned) != 0;
            SetEvent(answered);

            if (created && !abandoned && SUCCEEDED(dialog->Show(owner)))
                readChoice(dialog);
            if (timer != nullptr)
                DestroyWindow(timer);
            if (dialog != nullptr)
                dialog->Release();
            CoUninitialize();
        }

        finished = true;
        SetEvent(answered);
    }

    bool configure(IFileDialog* const dialog) const
    {
        FILEOPENDIALOGOPTIONS flags = 0;
        dialog->GetOptions(&flags);
        flags |= FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR | FOS_PATHMUSTEXIST;
        flags |= saving ? FOS_OVERWRITEPROMPT : FOS_FILEMUSTEXIST;
        if (saving && !extension.empty())
            flags |= FOS_STRICTFILETYPES;
        if (multiple)
            flags |= FOS_ALLOWMULTISELECT;
        if (folders)
            flags |= FOS_PICKFOLDERS;
        if (showHidden)
            flags |= FOS_FORCESHOWHIDDEN;
        if (hidePlaces)
            flags |= FOS_HIDEPINNEDPLACES;

        if (FAILED(dialog->SetOptions(flags)) || FAILED(dialog->SetTitle(title.c_str())))
            return false;

        if (!filters.empty())
        {
            std::vector<COMDLG_FILTERSPEC> types;
            for (const std::pair<std::wstring, std::wstring>& type : filters)
                types.push_back({ type.first.c_str(), type.second.c_str() });
            if (FAILED(dialog->SetFileTypes(static_cast<UINT>(types.size()), types.data()))
                || FAILED(dialog->SetFileTypeIndex(static_cast<UINT>(filter + 1))))
                return false;
        }

        if (saving && !defaultName.empty())
            dialog->SetFileName(defaultName.c_str());
        // with this, the extension follows the type that the user picks
        if (!extension.empty())
            dialog->SetDefaultExtension(extension.c_str() + 1);

        IShellItem* folder = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(startDir.c_str(), nullptr, __uuidof(IShellItem),
                                                  reinterpret_cast<void**>(&folder))))
        {
            dialog->SetFolder(folder);
            folder->Release();
        }
        return true;
    }

    void readChoice(IFileDialog* const dialog)
    {
        IFileOpenDialog* open = nullptr;
        IShellItemArray* items = nullptr;
        if (saving)
        {
            IShellItem* item = nullptr;
            if (SUCCEEDED(dialog->GetResult(&item)))
            {
                addPath(item);
                item->Release();
            }
        }
        else if (SUCCEEDED(dialog->QueryInterface(__uuidof(IFileOpenDialog), reinterpret_cast<void**>(&open))))
        {
            DWORD count = 0;
            if (SUCCEEDED(open->GetResults(&items)))
            {
                items->GetCount(&count);
                for (DWORD i = 0; i < count; ++i)
                {
                    IShellItem* item = nullptr;
                    if (SUCCEEDED(items->GetItemAt(i, &item)))
                    {
                        addPath(item);
                        item->Release();
                    }
                }
                items->Release();
            }
            open->Release();
        }

        UINT type = 0;
        if (!filters.empty() && SUCCEEDED(dialog->GetFileTypeIndex(&type)) && type > 0 && type <= filters.size())
            filter = static_cast<int>(type - 1);
    }

    void addPath(IShellItem* const item)
    {
        WCHAR* path = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
        {
            paths.push_back(toUTF8(path));
            CoTaskMemFree(path);
        }
    }

    static unsigned __stdcall start(void* const arg)
    {
        const std::unique_ptr<std::shared_ptr<FileDialogThread>> self(static_cast<std::shared_ptr<FileDialogThread>*>(arg));
        (*self)->run();
        return 0;
    }

    static void CALLBACK closeAbandoned(HWND, UINT, const UINT_PTR self, DWORD)
    {
        if (reinterpret_cast<const FileDialogThread*>(self)->abandoned)
            EnumThreadWindows(GetCurrentThreadId(), closeWindow, 0);
    }

    static BOOL CALLBACK closeWindow(const HWND window, LPARAM)
    {
        // A question that the dialog asks disables the dialog, and has to go first.
        if (IsWindowVisible(window) && IsWindowEnabled(window))
        {
            PostMessageW(window, WM_CLOSE, 0, 0);
            // The one about replacing a file only goes with an answer.
            const HWND asking = GetWindow(window, GW_OWNER);
            if (asking != nullptr && GetWindowThreadProcessId(asking, nullptr) == GetWindowThreadProcessId(window, nullptr))
                PostMessageW(window, TDM_CLICK_BUTTON, IDNO, 0);
        }
        return TRUE;
    }
};
#endif

// --------------------------------------------------------------------------------------------------------------------

struct FileBrowserData {
    const bool saving;
    const bool multiple;
    const bool folders;
    const std::string title;
    std::string startDir;
    std::string defaultName;
    std::vector<FileBrowserFilter> filters;
    int filter; // the one to start with, and then the user's

    std::vector<std::string> paths;
    std::vector<const char*> pathPointers;
    bool finished;

#ifdef DAF_OS_MAC
    NSSavePanel* panel;
    FilePanelDelegate* delegate;
#endif
#ifdef DAF_OS_WINDOWS
    std::shared_ptr<FileDialogThread> dialog;
    HANDLE thread;
    unsigned threadId;
#endif
#ifdef HAVE_DBUS
    // A connection of the dialog's own, so that all that arrives on it is for the dialog. The portal request is
    // known by the serial of the call that makes it and the path its Response comes on, which the dialog names
    // with a handle_token, or a portal older than that returns.
    DBusConnection* dbuscon;
    dbus_uint32_t dbusCallSerial; // zero once the portal has answered the call
    bool portalRefused;
    std::string portalParent;
    String dbusRequestPath;
    String dbusReturnedPath;
#endif
#ifdef HAVE_X11
    Display* x11display;
#endif

    FileBrowserData(const FileBrowserOptions& options, const char* const folder)
        : saving(options.saving && !options.folders),
          multiple(options.multiple && !saving),
          folders(options.folders),
          title(options.title != nullptr && options.title[0] != '\0' ? options.title : "FileBrowser"),
          startDir(folder),
          defaultName(options.defaultName != nullptr ? options.defaultName : ""),
          filter(-1),
          finished(false)
       #ifdef DAF_OS_MAC
        , panel(nullptr)
        , delegate(nullptr)
       #endif
       #ifdef DAF_OS_WINDOWS
        , thread(nullptr)
        , threadId(0)
       #endif
       #ifdef HAVE_DBUS
        , dbuscon(nullptr)
        , dbusCallSerial(0)
        , portalRefused(false)
       #endif
       #ifdef HAVE_X11
        , x11display(nullptr)
       #endif
    {
        if (options.filters != nullptr && options.numFilters != 0 && !folders)
        {
            for (uint i = 0; i < options.numFilters; ++i)
                filters.push_back(FileBrowserFilter(options.filters[i]));
            filter = options.initialFilter < options.numFilters ? static_cast<int>(options.initialFilter) : 0;
        }
        if (saving && !defaultName.empty())
            defaultName = completeName(defaultName);

#ifdef HAVE_DBUS
        if ((dbuscon = dbus_bus_get_private(DBUS_BUS_SESSION, nullptr)) != nullptr)
            dbus_connection_set_exit_on_disconnect(dbuscon, false);
#endif
#if defined(HAVE_X11) && ! defined(DGL_RUNTIME_BACKEND)
        x11display = XOpenDisplay(nullptr);
#endif
    }

    ~FileBrowserData()
    {
#ifdef DAF_OS_MAC
        // The panel answers later, and then finds nobody to tell.
        if (delegate != nil)
            delegate->browser = nullptr;
        if (!finished && [panel isVisible])
            [panel cancel:nil];
        [panel setDelegate:nil];
        [delegate release];
        [panel release];
#endif
#ifdef DAF_OS_WINDOWS
        if (thread != nullptr)
        {
            // It closes the dialog, after this if the system is that slow.
            dialog->abandoned = true;
            waitAnsweringMessages(thread, 5000);
            CloseHandle(thread);
        }
#endif
#ifdef HAVE_DBUS
        if (dbuscon != nullptr)
        {
            dbus_connection_close(dbuscon);
            dbus_connection_unref(dbuscon);
        }
#endif
#ifdef HAVE_X11
        if (x11display != nullptr)
            XCloseDisplay(x11display);
#endif
    }

    // The filter that a file name goes with, which is the chosen one if it can be, or -1. Every name fits a filter
    // for all files, so that one has to be chosen.
    int filterOf(const std::string& name) const noexcept
    {
        if (filter < 0 || filters[static_cast<size_t>(filter)].matches(name))
            return filter;
        for (size_t i = 0; i < filters.size(); ++i)
            if (filters[i].matches(name) && ! filters[i].matchesAll())
                return static_cast<int>(i);
        return -1;
    }

    // The name to save a file under: the user's, with an extension if it fits none of the filters
    std::string completeName(const std::string& name) const
    {
        return filterOf(name) < 0 && filter >= 0 ? name + filters[static_cast<size_t>(filter)].extension() : name;
    }

    // The dialog is done. A file that the user named to fit another filter goes with that one.
    void finish()
    {
        if (!paths.empty() && filter >= 0)
        {
            const std::string& path = paths.front();
            const int fitting = filterOf(path.substr(path.find_last_of(DAF_OS_SEP) + 1));
            if (fitting >= 0)
                filter = fitting;
        }
        finished = true;
    }

    DAF_DECLARE_NON_COPYABLE(FileBrowserData)
};

// --------------------------------------------------------------------------------------------------------------------

#ifdef DAF_OS_WASM
extern "C" {
EMSCRIPTEN_KEEPALIVE
void fileBrowserSetPathNamespaced(FileBrowserHandle handle, const char* filename)
{
    handle->paths.clear();
    if (filename != nullptr && filename[0] != '\0')
        handle->paths.push_back(filename);
    handle->finish();
}
}
#endif

#ifdef HAVE_X11
// libsofd has one dialog at a time, and a filter function without an argument. It offers one filter to switch on and
// off, which stands for all of them.
static const std::vector<FileBrowserFilter>* x11Filters = nullptr;

static int x11ListsFile(const char* const name)
{
    if (!_fib_filter_fn)
        return 1;
    for (const FileBrowserFilter& filter : *x11Filters)
        if (filter.matches(name))
            return 1;
    return 0;
}
#endif

#ifdef HAVE_DBUS
static void addPortalOption(DBusMessageIter& options, const char* const key, const char* const signature,
                            const std::function<void(DBusMessageIter&)>& append)
{
    DBusMessageIter entry, value;
    dbus_message_iter_open_container(&options, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, signature, &value);
    append(value);
    dbus_message_iter_close_container(&entry, &value);
    dbus_message_iter_close_container(&options, &entry);
}

static void addPortalText(DBusMessageIter& options, const char* const key, const char* const text)
{
    addPortalOption(options, key, DBUS_TYPE_STRING_AS_STRING, [text](DBusMessageIter& value) {
        dbus_message_iter_append_basic(&value, DBUS_TYPE_STRING, &text);
    });
}

static void addPortalYes(DBusMessageIter& options, const char* const key)
{
    addPortalOption(options, key, DBUS_TYPE_BOOLEAN_AS_STRING, [](DBusMessageIter& value) {
        const dbus_bool_t yes = TRUE;
        dbus_message_iter_append_basic(&value, DBUS_TYPE_BOOLEAN, &yes);
    });
}

// A pattern as the portal has it, where upper case differs from lower case, and brackets and \ have a meaning
static std::string toPortalGlob(const std::string& pattern)
{
    std::string glob;
    for (const char c : pattern)
    {
        const char lower = toLowerCase(c);
        if (lower >= 'a' && lower <= 'z')
            glob += { '[', lower, static_cast<char>(lower - 'a' + 'A'), ']' };
        else if (c == '[')
            glob += "[[]";
        else if (c == '\\')
            glob += "\\\\";
        else
            glob += c;
    }
    return glob;
}

// A filter as the portal has it, (sa(us))
static void appendPortalFilter(DBusMessageIter& iter, const FileBrowserFilter& filter)
{
    DBusMessageIter fields, patterns, pattern;
    dbus_message_iter_open_container(&iter, DBUS_TYPE_STRUCT, nullptr, &fields);
    const char* const label = filter.label.c_str();
    dbus_message_iter_append_basic(&fields, DBUS_TYPE_STRING, &label);
    dbus_message_iter_open_container(&fields, DBUS_TYPE_ARRAY, "(us)", &patterns);
    for (const std::string& text : filter.patterns)
    {
        const std::string glob = toPortalGlob(text);
        dbus_message_iter_open_container(&patterns, DBUS_TYPE_STRUCT, nullptr, &pattern);
        const dbus_uint32_t isGlob = 0;
        const char* const globText = glob.c_str();
        dbus_message_iter_append_basic(&pattern, DBUS_TYPE_UINT32, &isGlob);
        dbus_message_iter_append_basic(&pattern, DBUS_TYPE_STRING, &globText);
        dbus_message_iter_close_container(&patterns, &pattern);
    }
    dbus_message_iter_close_container(&fields, &patterns);
    dbus_message_iter_close_container(&iter, &fields);
}

// The version of the portal's file dialog, or 0 if there is none. This starts the portal if it can be started.
static dbus_uint32_t getPortalVersion(DBusConnection* const dbuscon)
{
    dbus_uint32_t version = 0;
    if (DBusMessage* const msg = dbus_message_new_method_call("org.freedesktop.portal.Desktop",
                                                              "/org/freedesktop/portal/desktop",
                                                              DBUS_INTERFACE_PROPERTIES, "Get"))
    {
        const char* const interface = "org.freedesktop.portal.FileChooser";
        const char* const property = "version";
        dbus_message_append_args(msg, DBUS_TYPE_STRING, &interface, DBUS_TYPE_STRING, &property, DBUS_TYPE_INVALID);

        if (DBusMessage* const reply = dbus_connection_send_with_reply_and_block(dbuscon, msg, 2000, nullptr))
        {
            DBusMessageIter iter, value;
            if (dbus_message_has_signature(reply, DBUS_TYPE_VARIANT_AS_STRING) && dbus_message_iter_init(reply, &iter))
            {
                dbus_message_iter_recurse(&iter, &value);
                if (dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_UINT32)
                    dbus_message_iter_get_basic(&value, &version);
            }
            dbus_message_unref(reply);
        }
        dbus_message_unref(msg);
    }
    return version;
}

// https://flatpak.github.io/xdg-desktop-portal/docs/doc-org.freedesktop.portal.FileChooser.html
static bool sendPortalRequest(FileBrowserData& browser)
{
    DBusConnection* const dbuscon = browser.dbuscon;
    DBusMessage* const msg = dbus_message_new_method_call("org.freedesktop.portal.Desktop",
                                                          "/org/freedesktop/portal/desktop",
                                                          "org.freedesktop.portal.FileChooser",
                                                          browser.saving ? "SaveFile" : "OpenFile");
    if (msg == nullptr)
        return false;

    // The request is named after this connection and a token, so that its Response is known
    // before the portal has even answered the call.
    static uint handleTokenCounter = 0;
    char handleToken[32];
    snprintf(handleToken, sizeof(handleToken), "daf%u", ++handleTokenCounter);

    browser.dbusRequestPath = "";
    browser.dbusReturnedPath = "";
    if (const char* const uniqueName = dbus_bus_get_unique_name(dbuscon))
    {
        String sender(uniqueName[0] == ':' ? uniqueName + 1 : uniqueName);
        browser.dbusRequestPath = "/org/freedesktop/portal/desktop/request/";
        browser.dbusRequestPath += sender.replace('.', '_');
        browser.dbusRequestPath += "/";
        browser.dbusRequestPath += handleToken;
    }

    // (s parent_window, s title, a{sv} options), where an empty parent stands for none
    const char* const parent = browser.portalParent.c_str();
    const char* const title = browser.title.c_str();
    dbus_message_append_args(msg, DBUS_TYPE_STRING, &parent, DBUS_TYPE_STRING, &title, DBUS_TYPE_INVALID);

    DBusMessageIter iter, options;
    dbus_message_iter_init_append(msg, &iter);
    dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "{sv}", &options);

    addPortalText(options, "handle_token", handleToken);
    addPortalOption(options, "current_folder", "ay", [&browser](DBusMessageIter& value) {
        DBusMessageIter bytes;
        const char* const path = browser.startDir.c_str();
        dbus_message_iter_open_container(&value, DBUS_TYPE_ARRAY, DBUS_TYPE_BYTE_AS_STRING, &bytes);
        dbus_message_iter_append_fixed_array(&bytes, DBUS_TYPE_BYTE, &path,
                                             static_cast<int>(browser.startDir.length() + 1));
        dbus_message_iter_close_container(&value, &bytes);
    });
    if (browser.saving && !browser.defaultName.empty())
        addPortalText(options, "current_name", browser.defaultName.c_str());
    if (browser.multiple)
        addPortalYes(options, "multiple");
    if (browser.folders)
        addPortalYes(options, "directory");
    if (!browser.filters.empty())
    {
        addPortalOption(options, "filters", "a(sa(us))", [&browser](DBusMessageIter& value) {
            DBusMessageIter filters;
            dbus_message_iter_open_container(&value, DBUS_TYPE_ARRAY, "(sa(us))", &filters);
            for (const FileBrowserFilter& filter : browser.filters)
                appendPortalFilter(filters, filter);
            dbus_message_iter_close_container(&value, &filters);
        });
        addPortalOption(options, "current_filter", "(sa(us))", [&browser](DBusMessageIter& value) {
            appendPortalFilter(value, browser.filters[static_cast<size_t>(browser.filter)]);
        });
    }
    dbus_message_iter_close_container(&iter, &options);

    const bool sent = dbus_connection_send(dbuscon, msg, &browser.dbusCallSerial);
    dbus_message_unref(msg);
    return sent;
}

// The path of a file:// URI on this computer, or nothing. Every byte of it can be encoded, as those of a letter
// outside ASCII always are.
static std::string getLocalPath(const char* const uri)
{
    if (std::strncmp(uri, "file:///", 8) != 0)
        return std::string();

    std::string path;
    for (const char* c = uri + 7; *c != '\0'; ++c)
    {
        if (*c == '%' && isHexChar(c[1]) && isHexChar(c[2]) && (c[1] != '0' || c[2] != '0'))
        {
            path += static_cast<char>(toHexChar(c[1]) * 0x10 + toHexChar(c[2]));
            c += 2;
        }
        else
        {
            path += *c;
        }
    }
    return path;
}

// The filter that an answer names. The label tells, since a portal can put the patterns in other words, and they only
// have to tell filters with the same label apart.
static int findPortalFilter(const FileBrowserData& browser, DBusMessageIter fields)
{
    const char* label = nullptr;
    dbus_message_iter_get_basic(&fields, &label);

    std::vector<std::string> globs;
    DBusMessageIter pattern, field;
    if (dbus_message_iter_next(&fields) && dbus_message_iter_get_arg_type(&fields) == DBUS_TYPE_ARRAY)
    {
        for (dbus_message_iter_recurse(&fields, &pattern);
             dbus_message_iter_get_arg_type(&pattern) == DBUS_TYPE_STRUCT;
             dbus_message_iter_next(&pattern))
        {
            const char* text = nullptr;
            dbus_message_iter_recurse(&pattern, &field);
            if (dbus_message_iter_next(&field) && dbus_message_iter_get_arg_type(&field) == DBUS_TYPE_STRING)
                dbus_message_iter_get_basic(&field, &text);
            globs.push_back(text != nullptr ? text : "");
        }
    }

    int found = -1;
    for (size_t i = 0; i < browser.filters.size(); ++i)
    {
        const FileBrowserFilter& filter = browser.filters[i];
        if (filter.label != label)
            continue;

        const bool same = filter.patterns.size() == globs.size()
                       && std::equal(globs.begin(), globs.end(), filter.patterns.begin(),
                                     [](const std::string& glob, const std::string& text) {
                                         // KDE has "*.wav" in its answer for "*.[wW][aA][vV]".
                                         const std::string sent = toPortalGlob(text);
                                         return glob == sent || toPortalGlob(glob) == sent;
                                     });
        if (found < 0 || same)
            found = static_cast<int>(i);
        if (same)
            break;
    }
    return found;
}

// Take the paths and the filter from a Response, (u response, a{sv} results), or nothing if the user cancelled.
static void readPortalResponse(FileBrowserData& browser, DBusMessage* const msg)
{
    DBusMessageIter args, results;
    DAF_SAFE_ASSERT_RETURN(dbus_message_has_signature(msg, "ua{sv}") && dbus_message_iter_init(msg, &args),);

    dbus_uint32_t response = 1;
    dbus_message_iter_get_basic(&args, &response);
    if (response != 0)
        return;

    dbus_message_iter_next(&args);
    for (dbus_message_iter_recurse(&args, &results);
         dbus_message_iter_get_arg_type(&results) == DBUS_TYPE_DICT_ENTRY;
         dbus_message_iter_next(&results))
    {
        DBusMessageIter entry, value, item;
        const char* key = nullptr;
        dbus_message_iter_recurse(&results, &entry);
        dbus_message_iter_get_basic(&entry, &key);
        dbus_message_iter_next(&entry);
        dbus_message_iter_recurse(&entry, &value);

        const char* text = nullptr;
        if (std::strcmp(key, "uris") == 0 && dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_ARRAY)
        {
            for (dbus_message_iter_recurse(&value, &item);
                 dbus_message_iter_get_arg_type(&item) == DBUS_TYPE_STRING;
                 dbus_message_iter_next(&item))
            {
                dbus_message_iter_get_basic(&item, &text);
                const std::string path = getLocalPath(text);
                if (!path.empty())
                    browser.paths.push_back(path);
            }
        }
        else if (std::strcmp(key, "current_filter") == 0 && dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_STRUCT)
        {
            dbus_message_iter_recurse(&value, &item);
            const int found = dbus_message_iter_get_arg_type(&item) == DBUS_TYPE_STRING ? findPortalFilter(browser, item) : -1;
            if (found >= 0)
                browser.filter = found;
        }
    }
}

// Where a program in a sandbox gets the file that the user chose, /run/user/UID/doc/ID/NAME or /run/flatpak/doc/ID/NAME.
// A file of any other name does not reach the user.
static bool isInDocumentStore(const std::string& path) noexcept
{
    if (path.compare(0, 10, "/run/user/") == 0)
        return path.compare(std::min(path.find('/', 10), path.size()), 5, "/doc/") == 0;
    return path.compare(0, 17, "/run/flatpak/doc/") == 0;
}

// The portal asks before it replaces a file, but knows nothing of the extension that a name still needs.
// If there is such a file, show the dialog again with the full name for the user to decide.
static void takePortalResponse(FileBrowserData& browser, DBusMessage* const msg)
{
    const int firstFilter = browser.filter;
    readPortalResponse(browser, msg);

    if (browser.saving && !browser.paths.empty() && browser.filter >= 0 && !isInDocumentStore(browser.paths.front()))
    {
        std::string& path = browser.paths.front();
        const size_t nameStart = path.rfind('/') + 1;
        const std::string chosen = path.substr(nameStart);
        std::string name = chosen;

        // The suggested name keeps its extension when the user picks another filter.
        const std::string stale = browser.filters[static_cast<size_t>(firstFilter)].extension();
        if (browser.filter != firstFilter && !stale.empty()
            && !browser.filters[static_cast<size_t>(browser.filter)].matches(name)
            && FileBrowserFilter::endsWith(name, stale))
            name.resize(name.length() - stale.length());

        name = browser.completeName(name);
        if (name != chosen)
        {
            path.replace(nameStart, std::string::npos, name);
            if (access(path.c_str(), F_OK) == 0)
            {
                browser.startDir = path.substr(0, nameStart);
                browser.defaultName = name;
                browser.paths.clear();
                if (sendPortalRequest(browser))
                    return;
            }
        }
    }

    browser.finish();
}

// Take every message there is: one left for libdbus to dispatch would be dropped, the Response included.
static void readPortal(FileBrowserData& browser)
{
    while (!browser.finished)
    {
        DBusMessage* const msg = dbus_connection_pop_message(browser.dbuscon);
        if (msg == nullptr)
            break;

        const bool isReply = browser.dbusCallSerial != 0
                          && dbus_message_get_reply_serial(msg) == browser.dbusCallSerial;

        switch (dbus_message_get_type(msg))
        {
        case DBUS_MESSAGE_TYPE_METHOD_RETURN:
            // a portal older than handle_token returns a request path of its own, which the Response comes on
            if (isReply)
            {
                const char* path = nullptr;
                if (dbus_message_get_args(msg, nullptr, DBUS_TYPE_OBJECT_PATH, &path, DBUS_TYPE_INVALID)
                    && browser.dbusRequestPath != path)
                    browser.dbusReturnedPath = path;
                browser.dbusCallSerial = 0;
            }
            break;

        case DBUS_MESSAGE_TYPE_ERROR:
            // the portal did not take the call, so no dialog is coming
            if (isReply)
            {
                browser.dbusCallSerial = 0;
                browser.portalRefused = true;
                browser.finish();
            }
            break;

        case DBUS_MESSAGE_TYPE_SIGNAL:
            // only the Response to this dialog's request
            if (dbus_message_is_signal(msg, "org.freedesktop.portal.Request", "Response"))
            {
                const char* const path = dbus_message_get_path(msg);

                if (path != nullptr && (browser.dbusRequestPath == path
                                        || (browser.dbusReturnedPath.isNotEmpty() && browser.dbusReturnedPath == path)))
                    takePortalResponse(browser, msg);
            }
            break;
        }

        dbus_message_unref(msg);
    }
}

// Whether the portal shows the dialog. It answers the call at once, before the user sees anything.
static bool openPortal(FileBrowserData& browser)
{
    const dbus_uint32_t version = browser.dbuscon != nullptr ? getPortalVersion(browser.dbuscon) : 0;
    if (version == 0 || (browser.folders && version < 3))
        return false;

    addPortalResponseMatch(browser.dbuscon);
    if (!sendPortalRequest(browser))
        return false;

    for (int i = 0; i < 20 && browser.dbusCallSerial != 0; ++i)
    {
        dbus_connection_read_write(browser.dbuscon, 50);
        readPortal(browser);
    }
    return !browser.portalRefused;
}
#endif

#ifdef DAF_OS_MAC
static NSString* toNSString(const std::string& text)
{
    NSString* const string = [NSString stringWithUTF8String:text.c_str()];
    return string != nil ? string : @"";
}

// Returns whether that says all there is to the filter, which a pattern such as "*.aif?" would not.
static bool addTypes(NSMutableArray* const types, const FileBrowserFilter& filter)
{
    bool complete = true;
    for (const std::string& pattern : filter.patterns)
    {
        const std::string extension = FileBrowserFilter::extensionOf(pattern);
        if (extension.empty())
            complete = false;
        else
            [types addObject:toNSString(extension.substr(1))];
    }
    return complete;
}

static void applyFilter(FileBrowserData& browser)
{
    if (!browser.saving)
    {
        // asks the delegate again about each file
        [static_cast<NSOpenPanel*>(browser.panel) validateVisibleColumns];
        return;
    }

    // allowedContentTypes only takes types that the system knows
   #pragma clang diagnostic push
   #pragma clang diagnostic ignored "-Wdeprecated-declarations"
    const FileBrowserFilter& chosen = browser.filters[static_cast<size_t>(browser.filter)];
    if (chosen.extension().empty())
    {
        [browser.panel setAllowedFileTypes:nil];
        return;
    }

    // A name that has none of the types gets the first one. Without the other filters at first, this changes a name
    // that has the extension of one of those. After that they are allowed as well, for a name that the user types.
    // The panel asks about any other name if there is a pattern that it might fit.
    NSMutableArray* const types = [NSMutableArray array];
    bool complete = addTypes(types, chosen);
    [browser.panel setAllowedFileTypes:types];
    for (const FileBrowserFilter& filter : browser.filters)
        if (&filter != &chosen)
            complete = addTypes(types, filter) && complete;
    [browser.panel setAllowedFileTypes:types];
    [browser.panel setAllowsOtherFileTypes:!complete];
   #pragma clang diagnostic pop
}

static void openPanel(FileBrowserData& browser, const FileBrowserOptions& options, NSWindow* const window)
{
    NSSavePanel* const panel = [(browser.saving ? [NSSavePanel savePanel] : [NSOpenPanel openPanel]) retain];
    FilePanelDelegate* const delegate = [[FilePanelDelegate alloc] init];
    browser.panel = panel;
    browser.delegate = delegate;
    delegate->browser = &browser;

    [panel setDelegate:delegate];
    [panel setTitle:toNSString(browser.title)];
    [panel setDirectoryURL:[NSURL fileURLWithPath:toNSString(browser.startDir) isDirectory:YES]];
    [panel setShowsHiddenFiles:options.buttons.showHidden == FileBrowserOptions::kButtonVisibleChecked];
    [panel setCanCreateDirectories:YES];

    if (browser.saving)
    {
        [panel setExtensionHidden:NO];
        if (!browser.defaultName.empty())
            [panel setNameFieldStringValue:toNSString(browser.defaultName)];
    }
    else
    {
        NSOpenPanel* const openPanel = static_cast<NSOpenPanel*>(panel);
        [openPanel setAllowsMultipleSelection:browser.multiple];
        [openPanel setCanChooseDirectories:browser.folders];
        [openPanel setCanChooseFiles:!browser.folders];
    }

    if (!browser.filters.empty())
        applyFilter(browser);
    if (browser.filters.size() > 1)
    {
        NSPopUpButton* const button = [[[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 8, 240, 26)
                                                                  pullsDown:NO] autorelease];
        for (const FileBrowserFilter& filter : browser.filters)
            [[button menu] addItem:[[[NSMenuItem alloc] initWithTitle:toNSString(filter.label)
                                                               action:nil
                                                        keyEquivalent:@""] autorelease]];
        [button selectItemAtIndex:browser.filter];
        [button setTarget:delegate];
        [button setAction:@selector(chooseFilter:)];

        NSView* const view = [[[NSView alloc] initWithFrame:NSMakeRect(0, 0, 240, 42)] autorelease];
        [view addSubview:button];
        [panel setAccessoryView:view];
        if (!browser.saving && [panel respondsToSelector:@selector(setAccessoryViewDisclosed:)])
            [static_cast<NSOpenPanel*>(panel) setAccessoryViewDisclosed:YES];
    }

    void (^const done)(NSModalResponse) = ^(const NSModalResponse response) {
        FileBrowserData* const answered = delegate->browser;
        if (answered == nullptr)
            return;

        if (response == NSModalResponseOK)
        {
            NSArray* const urls = answered->saving ? [NSArray arrayWithObjects:[panel URL], nil]
                                                   : [static_cast<NSOpenPanel*>(panel) URLs];
            for (NSURL* const url in urls)
                if ([url isFileURL])
                    answered->paths.push_back([[url path] UTF8String]);
        }
        answered->finish();
    };

    dispatch_async(dispatch_get_main_queue(), ^{
        if (delegate->browser == nullptr)
            return;
        if (window != nil)
            [panel beginSheetModalForWindow:window completionHandler:done];
        else
            [panel beginWithCompletionHandler:done];
    });
}
#endif

// --------------------------------------------------------------------------------------------------------------------

FileBrowserHandle fileBrowserCreate(const bool isEmbed,
                                    const uintptr_t windowId,
                                    const double scaleFactor,
                                    const FileBrowserOptions& options
                                   #ifdef DGL_RUNTIME_BACKEND
                                    , const bool isX11
                                   #endif
                                    )
{
    String startDir(options.startDir);

    if (startDir.isEmpty())
    {
#ifdef DAF_OS_WINDOWS
        if (char* const cwd = _getcwd(nullptr, 0))
#else
        if (char* const cwd = getcwd(nullptr, 0))
#endif
        {
            startDir = cwd;
            std::free(cwd);
        }
    }

    DAF_SAFE_ASSERT_RETURN(startDir.isNotEmpty(), nullptr);

    if (! startDir.endsWith(DAF_OS_SEP))
        startDir += DAF_OS_SEP_STR;

    ScopedPointer<FileBrowserData> handle(new FileBrowserData(options, startDir));

#ifdef HAVE_X11
   #ifdef DGL_RUNTIME_BACKEND
    // opening a display for a Wayland window could start XWayland just for this
    if (isX11)
        handle->x11display = XOpenDisplay(nullptr);

    const uintptr_t x11WindowId = isX11 ? windowId : 0;
   #else
    const uintptr_t x11WindowId = windowId;
   #endif

    // the parent given to the portal and to libsofd must be a top-level window, see above
    const uintptr_t x11ParentWindow = isEmbed
                                    ? static_cast<uintptr_t>(getX11TopLevelWindow(handle->x11display,
                                                                                  static_cast<::Window>(x11WindowId)))
                                    : x11WindowId;
#endif

#ifdef DAF_OS_MAC
# if MAC_OS_X_VERSION_MIN_REQUIRED < MAC_OS_X_VERSION_10_8
    // unsupported
    d_stderr2("fileBrowserCreate is unsupported on macos < 10.8");
    return nullptr;
# else
    openPanel(*handle, options, [reinterpret_cast<NSView*>(windowId) window]);
# endif
#endif

#ifdef DAF_OS_WASM
    if (handle->saving)
    {
        DAF_SAFE_ASSERT_RETURN(!handle->defaultName.empty(), nullptr);

        // store uploaded files inside a specific dir
        mkdir("/userfiles", 0777);

        handle->paths.push_back("/userfiles/" + handle->defaultName);
        handle->finish();
        return handle.release();
    }

    const char* const funcname = fileBrowserSetPathFuncName;
    if (! handle->folders && ! handle->multiple && openWebBrowserFileDialog(funcname, handle.get()))
        return handle.release();

    return nullptr;
#endif

#ifdef DAF_OS_WINDOWS
    const std::shared_ptr<FileDialogThread> dialog = std::make_shared<FileDialogThread>();
    dialog->owner = windowId != 0 ? GetAncestor(reinterpret_cast<HWND>(windowId), GA_ROOT) : nullptr;
    dialog->saving = handle->saving;
    dialog->multiple = handle->multiple;
    dialog->folders = handle->folders;
    dialog->showHidden = options.buttons.showHidden == FileBrowserOptions::kButtonVisibleChecked;
    dialog->hidePlaces = options.buttons.showPlaces == FileBrowserOptions::kButtonInvisible;
    dialog->title = toUTF16(handle->title);
    dialog->startDir = toUTF16(handle->startDir);
    dialog->defaultName = toUTF16(handle->defaultName);
    dialog->filter = handle->filter;
    if (handle->saving && handle->filter >= 0)
        dialog->extension = toUTF16(handle->filters[static_cast<size_t>(handle->filter)].extension());
    for (const FileBrowserFilter& filter : handle->filters)
    {
        std::string patterns;
        for (const std::string& pattern : filter.patterns)
            patterns += (patterns.empty() ? "" : ";") + pattern;
        dialog->filters.push_back(std::make_pair(toUTF16(filter.label), toUTF16(patterns)));
    }

    std::unique_ptr<std::shared_ptr<FileDialogThread>> argument(new std::shared_ptr<FileDialogThread>(dialog));
    handle->dialog = dialog;
    handle->thread = reinterpret_cast<HANDLE>(_beginthreadex(nullptr, 0, FileDialogThread::start, argument.get(),
                                                             0, &handle->threadId));
    DAF_SAFE_ASSERT_RETURN(handle->thread != nullptr, nullptr);
    argument.release();

    if (! waitAnsweringMessages(dialog->answered, 10000) || ! dialog->created)
    {
        d_stderr2("fileBrowserCreate failed, the system has no file dialog for these options");
        return nullptr;
    }
#endif

#ifdef HAVE_DBUS
    // A Wayland window only has the handle that its owner asked the compositor for. An X11 window is known by its
    // number, and only a top-level one can be a parent.
    if (options.parentHandle != nullptr && options.parentHandle[0] != '\0')
        handle->portalParent = options.parentHandle;
   #ifdef HAVE_X11
    else if (x11ParentWindow != 0)
    {
        char parent[32];
        snprintf(parent, sizeof(parent), "x11:%llx", static_cast<ulonglong>(x11ParentWindow));
        handle->portalParent = parent;
    }
   #endif

    if (openPortal(*handle))
    {
       #ifdef HAVE_X11
        if (handle->x11display != nullptr)
            XCloseDisplay(handle->x11display);
        handle->x11display = nullptr;
       #endif
        return handle.release();
    }

    // a portal that refused has left its mark
    handle->finished = false;
#endif

#ifdef HAVE_X11
    Display* const x11display = handle->x11display;
    if (x11display == nullptr || handle->saving || handle->multiple || handle->folders)
    {
        d_stderr2("fileBrowserCreate failed, xdg-desktop-portal is unavailable and %s",
                  x11display == nullptr ? "this is not an X11 window" : "the X11 dialog only opens single files");
        return nullptr;
    }

    DAF_SAFE_ASSERT_RETURN(x_fib_configure(0, handle->startDir.c_str()) == 0, nullptr);
    DAF_SAFE_ASSERT_RETURN(x_fib_configure(1, handle->title.c_str()) == 0, nullptr);

    const int button1 = options.buttons.showHidden == FileBrowserOptions::kButtonVisibleChecked ? 1
                      : options.buttons.showHidden == FileBrowserOptions::kButtonVisibleUnchecked ? 0 : -1;
    const int button2 = options.buttons.showPlaces == FileBrowserOptions::kButtonVisibleChecked ? 1
                      : options.buttons.showPlaces == FileBrowserOptions::kButtonVisibleUnchecked ? 0 : -1;

    x_fib_cfg_buttons(1, button1);
    x_fib_cfg_buttons(2, button2);

    // libsofd is told whether the filter applies, not whether all files are listed
    x11Filters = &handle->filters;
    x_fib_cfg_filter_callback(handle->filters.empty() ? nullptr : x11ListsFile);
    x_fib_cfg_buttons(3, options.buttons.listAllFiles == FileBrowserOptions::kButtonVisibleChecked ? 0 : 1);
    if (options.buttons.listAllFiles == FileBrowserOptions::kButtonInvisible)
        x_fib_cfg_buttons(3, -1);

    if (x_fib_show(x11display, x11ParentWindow, 0, 0, scaleFactor + 0.5) != 0)
        return nullptr;
#endif

#if !defined(DAF_OS_MAC) && !defined(DAF_OS_WASM) && !defined(DAF_OS_WINDOWS) && !defined(HAVE_X11)
    // A Unix build without X11 (the native Wayland backend, or a headless/stub build) has the
    // xdg-desktop-portal path above and nothing else. libsofd is an X11 program through and
    // through -- Xlib windows, X fonts, its own X event loop -- so it is not even compiled in here,
    // see the HAVE_X11 guard around its include near the top of this file.
    //
    // Reaching this point therefore means no portal answered. Returning the handle anyway would be
    // worse than failing: no dialog was ever shown, so fileBrowserIdle() would never report
    // completion and the caller would sit waiting on a window that does not exist. Fail cleanly
    // instead, the same way every other unsupported case in this function does.
    d_stderr2("fileBrowserCreate failed, xdg-desktop-portal is unavailable and this build has no X11 fallback");
    return nullptr;
#endif

    return handle.release();

    // might be unused
    (void)isEmbed;
    (void)windowId;
    (void)scaleFactor;
}

#ifdef DGL_RUNTIME_BACKEND
FileBrowserHandle fileBrowserCreate(const bool isEmbed,
                                    const uintptr_t windowId,
                                    const double scaleFactor,
                                    const FileBrowserOptions& options)
{
    return fileBrowserCreate(isEmbed, windowId, scaleFactor, options, true);
}
#endif

// --------------------------------------------------------------------------------------------------------------------
// returns true if dialog was closed (with or without a file selection)

bool fileBrowserIdle(const FileBrowserHandle handle)
{
#ifdef DAF_OS_WINDOWS
    if (! handle->finished && handle->dialog->finished)
    {
        handle->paths = handle->dialog->paths;
        handle->filter = handle->dialog->filter;
        handle->finish();
    }
#endif

#ifdef HAVE_DBUS
    if (DBusConnection* const dbuscon = handle->dbuscon)
    {
        dbus_connection_read_write(dbuscon, 0);
        readPortal(*handle);
    }
#endif

#ifdef HAVE_X11
    // without an X11 connection, the portal shows the dialog
    if (Display* const x11display = handle->x11display)
    {
        XEvent event;
        while (XPending(x11display) > 0)
        {
            XNextEvent(x11display, &event);

            if (x_fib_handle_events(x11display, &event) == 0)
                continue;

            if (x_fib_status() > 0)
            {
                if (char* const filename = x_fib_filename())
                {
                    handle->paths.push_back(filename);
                    std::free(filename);
                }
            }

            x_fib_close(x11display);
            XCloseDisplay(x11display);
            handle->x11display = nullptr;
            handle->finish();
            break;
        }
    }
#endif

    return handle->finished;
}

// --------------------------------------------------------------------------------------------------------------------
// close sofd file dialog

void fileBrowserClose(const FileBrowserHandle handle)
{
#ifdef DAF_OS_WASM
    if (handle->saving && fileBrowserGetPath(handle) != nullptr)
        downloadWebBrowserFile(handle->defaultName.c_str());
#endif

#ifdef HAVE_X11
    if (Display* const x11display = handle->x11display)
        x_fib_close(x11display);
#endif

    delete handle;
}

// --------------------------------------------------------------------------------------------------------------------
// get what the user chose

const char* fileBrowserGetPath(const FileBrowserHandle handle)
{
    return handle->paths.empty() ? nullptr : handle->paths.front().c_str();
}

FileBrowserResult fileBrowserGetResult(const FileBrowserHandle handle)
{
    handle->pathPointers.clear();
    for (const std::string& path : handle->paths)
        handle->pathPointers.push_back(path.c_str());
    return { handle->pathPointers.data(), static_cast<uint>(handle->pathPointers.size()), handle->filter };
}

// --------------------------------------------------------------------------------------------------------------------

#ifdef FILE_BROWSER_DIALOG_DGL_NAMESPACE
END_NAMESPACE_DGL
#else
END_NAMESPACE_DAF
#endif

#ifdef DAF_OS_MAC
@implementation FilePanelDelegate
- (BOOL)panel:(id)sender shouldEnableURL:(NSURL*)url
{
    (void)sender;
    if (browser == nullptr || browser->saving || browser->filter < 0)
        return YES;

    // Folders lead to more files, except for those that the user sees as files.
    NSNumber* isFolder = nil;
    NSNumber* isPackage = nil;
    [url getResourceValue:&isFolder forKey:NSURLIsDirectoryKey error:nil];
    [url getResourceValue:&isPackage forKey:NSURLIsPackageKey error:nil];
    return ([isFolder boolValue] && ![isPackage boolValue])
        || browser->filters[static_cast<size_t>(browser->filter)].matches([[url lastPathComponent] UTF8String]);
}
- (void)chooseFilter:(NSPopUpButton*)button
{
    if (browser == nullptr)
        return;
    browser->filter = static_cast<int>([button indexOfSelectedItem]);
    FILE_BROWSER_DIALOG_NAMESPACE::applyFilter(*browser);
}
@end
# undef FilePanelDelegate
#endif

#undef FILE_BROWSER_DIALOG_DAF_NAMESPACE
#undef FILE_BROWSER_DIALOG_DGL_NAMESPACE
#undef FILE_BROWSER_DIALOG_NAMESPACE

#undef fileBrowserSetPathNamespaced
#undef fileBrowserSetPathFuncName
