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

// Above pugl, a DGL_BACKEND=both build decides per window what a single-backend build fixes when it
// compiles: the portal parent handle, the file browser, the web view, the clipboard and following pugl's
// scale factor each take the X11 or the Wayland branch by the window's backend. This test opens a DGL
// window on whichever backend the environment gives a program (see runtime-backend.hpp) and checks that
// each of them took that backend's branch. Last, it checks that an Application asking for a backend gets
// that one or none.

#undef NDEBUG

#include "tests.hpp"
#include "runtime-backend.hpp"
#include "ApplicationLoopChecks.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>

#define DAF_TEST_POINT_CPP
#define DAF_TEST_WINDOW_CPP
#include "dgl/src/pugl.cpp"
#include "dgl/src/Application.cpp"
#include "dgl/src/ApplicationPrivateData.cpp"
#include "dgl/src/Geometry.cpp"
#include "dgl/src/Widget.cpp"
#include "dgl/src/WidgetPrivateData.cpp"

START_NAMESPACE_DGL
static unsigned int nativeClipboardWrites = 0;
static PuglStatus testSetClipboard(PuglView* view, const char* type, const void* data, size_t size)
{
    ++nativeClipboardWrites;
    return puglSetClipboard(view, type, data, size);
}
END_NAMESPACE_DGL

#define puglSetClipboard testSetClipboard
#include "dgl/src/Window.cpp"
#undef puglSetClipboard

#ifndef DGL_RUNTIME_BACKEND
# error This test is for DGL_BACKEND=both builds
#endif

// What differs per backend in getClipboard is the loop that waits for an offer's types, and on a compositor that
// loop never runs: without a selection offer puglPaste fails first, and with one the data is in hand before it
// starts. So WindowPrivateData.cpp is compiled here with the calls each loop makes counted, and with a puglPaste
// that can report an offer whose types have yet to arrive, which is what the loops wait for.
START_NAMESPACE_DGL

static int x11WaitLoopUpdates = 0;
static int waylandWaitLoopUpdates = 0;
static bool pasteWithTypesToCome = false;

static PuglStatus testPaste(PuglView* const view)
{
    return pasteWithTypesToCome ? PUGL_SUCCESS : puglPaste(view);
}

static PuglStatus testX11UpdateWithoutExposures(PuglWorld* const world)
{
    ++x11WaitLoopUpdates;
    return puglX11UpdateWithoutExposures(world);
}

static PuglStatus testWaylandUpdateWithoutExposures(PuglWorld* const world)
{
    ++waylandWaitLoopUpdates;
    return puglWaylandUpdateWithoutExposures(world);
}

END_NAMESPACE_DGL

#define puglPaste testPaste
#define puglX11UpdateWithoutExposures testX11UpdateWithoutExposures
#define puglWaylandUpdateWithoutExposures testWaylandUpdateWithoutExposures
#include "dgl/src/WindowPrivateData.cpp"
#undef puglPaste
#undef puglX11UpdateWithoutExposures
#undef puglWaylandUpdateWithoutExposures
#include "FrameClockChecks.hpp"

#ifdef HAVE_DBUS
# include <dbus/dbus.h>
# include <dirent.h>
# include <poll.h>
# include <signal.h>
# include <sys/prctl.h>
# include <sys/wait.h>
# include <unistd.h>
#endif

// ScopedGraphicsContext creates the renderer's drawing state, which lives with the renderers this test does
// not build; only the window around it matters here.
START_NAMESPACE_DGL
void Window::PrivateData::createContextIfNeeded() {}
END_NAMESPACE_DGL

// Window befriends the plugin wrappers' PluginWindow; this one stands in for it to look at the view.
START_NAMESPACE_DAF

class PluginWindow : public DGL_NAMESPACE::Window
{
public:
    bool reshaped;

    explicit PluginWindow(DGL_NAMESPACE::Application& app)
        : Window(app, 0, 240, 180, 0.0, true),
          reshaped(false) {}

    PluginWindow(DGL_NAMESPACE::Application& app, const uintptr_t parent)
        : Window(app, parent, 240, 180, 3.0, false),
          reshaped(false) {}

    void* nativeDisplay() const
    {
        return DGL_NAMESPACE::puglGetNativeWorld(DGL_NAMESPACE::puglGetWorld(pData->view));
    }

    bool hasPresentedFrameForTest() const
    {
        return static_cast<const DGL_NAMESPACE::pugl_wl::PuglView*>(pData->view)->impl->frameCallbackWorks;
    }

    bool setNativeScaleForTest(const uint32_t scale)
    {
        auto* const view = static_cast<DGL_NAMESPACE::pugl_wl::PuglView*>(pData->view);
        if (!view->impl->viewport || !view->impl->fractionalScale)
            return false;
        DGL_NAMESPACE::pugl_wl::puglWaylandPreferredScale(view, view->impl->fractionalScale, scale);
        return true;
    }

    bool isX11() const
    {
        return DGL_NAMESPACE::puglViewIsX11(pData->view);
    }

    bool followsPuglScaleFactor() const
    {
        return pData->followsPuglScaleFactor;
    }

    double puglScaleFactor() const
    {
        return DGL_NAMESPACE::puglGetScaleFactor(pData->view);
    }

    bool setScaleFactorFromHost(const double scale)
    {
        return pData->setScaleFactor(scale);
    }

    bool geometryHintsFollowOutput() const
    {
        return static_cast<const DGL_NAMESPACE::pugl_wl::PuglView*>(pData->view)->impl->geometryHintScale > 0.0;
    }

    // a Wayland clipboard is held through the seat's data device, which a compositor without a seat lacks
    bool hasWaylandDataDevice() const
    {
        const DGL_NAMESPACE::pugl_wl::PuglWorld* const world
            = static_cast<const DGL_NAMESPACE::pugl_wl::PuglWorld*>(DGL_NAMESPACE::puglGetWorld(pData->view));
        return world->impl->dataDevice != nullptr;
    }

    bool fileSelected = false;
    std::string selectedFile;
    uint scaleFactorChanges = 0;
    double lastScaleFactor = 0.0;

protected:
    void onReshape(const uint width, const uint height) override
    {
        reshaped = true;
        Window::onReshape(width, height);
    }

    void onFileSelected(const char* const filename) override
    {
        fileSelected = true;
        selectedFile = filename != nullptr ? filename : "";
    }

    void onScaleFactorChanged(const double scaleFactor) override
    {
        ++scaleFactorChanges;
        lastScaleFactor = scaleFactor;
    }
};

END_NAMESPACE_DAF

static int checkEmbeddedGeometry(DGL_NAMESPACE::Application& hostApp, DAF_NAMESPACE::PluginWindow& host)
{
    DAF_ASSERT_EQUAL(host.setEmbeddedSurfaceGeometry(0, 0, 100, 80, 1.25), false,
                     "a toplevel never accepts embedded geometry");
    if (host.isX11())
    {
        DAF_NAMESPACE::PluginWindow child(hostApp, host.getNativeWindowHandle());
        DAF_ASSERT_EQUAL(child.setEmbeddedSurfaceGeometry(0, 0, 100, 80, 1.25), false,
                         "an X11 child rejects Wayland geometry");
        DAF_ASSERT_SAFE_EQUAL(child.getScaleFactor(), 3.0, "the rejected operation preserves X11 drawing scale");
        return 0;
    }

    DGL_NAMESPACE::Application app(DGL_NAMESPACE::Application::ExternalWaylandDisplay{host.nativeDisplay()});
    DAF_NAMESPACE::PluginWindow child(app, host.getNativeWindowHandle());
    const uintptr_t childHandle = child.getNativeWindowHandle();
    DAF_ASSERT_NOT_EQUAL(childHandle, uintptr_t(0), "the borrowed child realizes");
    DAF_ASSERT_EQUAL(child.setEmbeddedSurfaceGeometry(16, 8, 125, 50, 1.25), true,
                     "the host opts into logical sizing and native scale following");
    wl_surface_commit(reinterpret_cast<wl_surface*>(host.getNativeWindowHandle()));
    const auto pump = [&] {
        child.reshaped = false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!child.reshaped && std::chrono::steady_clock::now() < deadline)
        {
            hostApp.idle();
            app.idle();
        }
        return child.reshaped;
    };
    DAF_ASSERT_EQUAL(pump(), true, "logical geometry configures the DGL child");
    const auto frameDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!child.hasPresentedFrameForTest() && std::chrono::steady_clock::now() < frameDeadline)
    {
        hostApp.idle();
        app.idle();
    }
    DAF_ASSERT_EQUAL(child.hasPresentedFrameForTest(), true, "initial compositor scale arrives before synthetic updates");
    DAF_ASSERT_EQUAL(child.followsPuglScaleFactor(), true, "logical geometry replaces an explicit pixel scale");
    DAF_ASSERT_SAFE_EQUAL(child.getScaleFactor(), child.puglScaleFactor() * 1.25,
                         "drawing scale combines the native scale and user multiplier");
    if (child.setNativeScaleForTest(120))
    {
        for (const uint32_t scale : {180u, 240u, 120u})
        {
            DAF_ASSERT_EQUAL(child.setNativeScaleForTest(scale), true, "a native scale event reaches the child");
            DAF_ASSERT_EQUAL(pump(), true, "native scale configures the existing child");
            DAF_ASSERT_SAFE_EQUAL(child.getScaleFactor(), scale / 120.0 * 1.25,
                                 "DGL retains the user multiplier across native scale changes");
            DAF_ASSERT_SAFE_EQUAL(child.lastScaleFactor, child.getScaleFactor(), "scale callbacks report the product");
            DAF_ASSERT_EQUAL(child.getWidth(), uint(std::lround(125.0 * scale / 120.0)), "DGL reports buffer width");
            DAF_ASSERT_EQUAL(child.getHeight(), uint(std::lround(50.0 * scale / 120.0)), "DGL reports buffer height");
            DAF_ASSERT_EQUAL(child.getNativeWindowHandle(), childHandle, "native scale never recreates the window");
        }
    }
    else
    {
        d_stdout("RuntimeBackendWindow: SKIP fractional geometry events (compositor lacks fractional scale/viewport)");
    }
    const uint width = child.getWidth();
    const uint height = child.getHeight();
    const uint changes = child.scaleFactorChanges;
    DAF_ASSERT_EQUAL(child.setEmbeddedSurfaceGeometry(16, 8, 125, 50, 1.5), true,
                     "the drawing multiplier can change without changing geometry");
    DAF_ASSERT_EQUAL(pump(), true, "a multiplier-only change reaches the configure path");
    DAF_ASSERT_SAFE_EQUAL(child.getScaleFactor(), child.puglScaleFactor() * 1.5, "the multiplier-only change takes effect");
    DAF_ASSERT_EQUAL(child.scaleFactorChanges, changes + 1, "a multiplier-only change notifies once");
    DAF_ASSERT_EQUAL(child.getWidth(), width, "the drawing multiplier never changes buffer width");
    DAF_ASSERT_EQUAL(child.getHeight(), height, "the drawing multiplier never changes buffer height");
    for (const double scale : {0.0, -1.0, std::numeric_limits<double>::infinity(),
                               std::numeric_limits<double>::quiet_NaN()})
        DAF_ASSERT_EQUAL(child.setEmbeddedSurfaceGeometry(16, 8, 125, 50, scale), false, "invalid scale is rejected");
    DAF_ASSERT_EQUAL(child.setEmbeddedSurfaceGeometry(16, 8, 0, 50, 2.0), false, "invalid geometry rejects its multiplier");
    DAF_ASSERT_SAFE_EQUAL(child.getScaleFactor(), child.puglScaleFactor() * 1.5, "rejected geometry preserves drawing scale");
    DAF_ASSERT_EQUAL(child.getNativeWindowHandle(), childHandle, "all geometry changes preserve native identity");
    return 0;
}

// A host restacks the children it embeds in its window: an X11 host reads the new order back from the server, and
// a compositor takes the surfaces the restacking names without a protocol error once the host commits its own.
static int checkEmbeddedStacking(DGL_NAMESPACE::Application& hostApp, DAF_NAMESPACE::PluginWindow& host)
{
    typedef DAF_NAMESPACE::PluginWindow Child;

    DAF_ASSERT_EQUAL(host.setEmbeddedStacking(Child::kEmbeddedStackingBottom), false,
                     "a toplevel has no siblings to be stacked among");

    if (host.isX11())
    {
        Child first(hostApp, host.getNativeWindowHandle());
        Child second(hostApp, host.getNativeWindowHandle());
        Child third(hostApp, host.getNativeWindowHandle());
        Display* const display = static_cast<Display*>(host.nativeDisplay());
        const ::Window children[3] = { static_cast<::Window>(first.getNativeWindowHandle()),
                                       static_cast<::Window>(second.getNativeWindowHandle()),
                                       static_cast<::Window>(third.getNativeWindowHandle()) };

        // the three children in the order the server stacks them, bottom first
        const auto order = [&]() {
            std::vector<int> stacked;
            XSync(display, False);
            ::Window root = None, parent = None, *tree = nullptr;
            unsigned int count = 0;
            if (XQueryTree(display, static_cast<::Window>(host.getNativeWindowHandle()), &root, &parent, &tree, &count))
            {
                for (unsigned int i = 0; i < count; ++i)
                    for (int child = 0; child < 3; ++child)
                        if (tree[i] == children[child])
                            stacked.push_back(child);
                XFree(tree);
            }
            return stacked;
        };

        DAF_ASSERT_EQUAL(order() == std::vector<int>({0, 1, 2}), true, "each new X11 child goes over its siblings");
        DAF_ASSERT_EQUAL(third.setEmbeddedStacking(Child::kEmbeddedStackingBottom), true, "an X11 child goes to the bottom");
        DAF_ASSERT_EQUAL(order() == std::vector<int>({2, 0, 1}), true, "the bottom is under every sibling");
        DAF_ASSERT_EQUAL(first.setEmbeddedStacking(Child::kEmbeddedStackingTop), true, "an X11 child goes to the top");
        DAF_ASSERT_EQUAL(order() == std::vector<int>({2, 1, 0}), true, "the top is over every sibling");
        return 0;
    }

    DGL_NAMESPACE::Application app(DGL_NAMESPACE::Application::ExternalWaylandDisplay{host.nativeDisplay()});
    Child first(app, host.getNativeWindowHandle());
    Child second(app, host.getNativeWindowHandle());
    Child third(app, host.getNativeWindowHandle());
    DAF_ASSERT_NOT_EQUAL(third.getNativeWindowHandle(), uintptr_t(0), "the borrowed children realize");
    DAF_ASSERT_EQUAL(third.setEmbeddedStacking(Child::kEmbeddedStackingBottom), true, "a subsurface goes to the bottom");
    DAF_ASSERT_EQUAL(first.setEmbeddedStacking(Child::kEmbeddedStackingTop), true, "a subsurface goes to the top");

    wl_display* const display = static_cast<wl_display*>(host.nativeDisplay());
    wl_surface_commit(reinterpret_cast<wl_surface*>(host.getNativeWindowHandle()));
    wl_event_queue* const fence = wl_display_create_queue(display);
    DAF_ASSERT_NOT_EQUAL(fence, nullptr, "a queue of the test's own to wait on");
    const int replies = wl_display_roundtrip_queue(display, fence);
    wl_event_queue_destroy(fence);
    DAF_ASSERT_EQUAL(replies >= 0, true, "the compositor takes the parent and the sibling the restacking names");
    return 0;
}

#ifdef HAVE_DBUS
// --------------------------------------------------------------------------------------------------------------------
// A session bus of the test's own, and the desktop portal's FileChooser on it

// Its configuration names no service directories, so nothing on it can be activated, the desktop's own
// portal included.
class PrivateSessionBus
{
public:
    std::string address;

    ~PrivateSessionBus()
    {
        if (pid > 0)
        {
            kill(pid, SIGTERM);
            waitpid(pid, nullptr, 0);
        }

        if (dir.empty())
            return;

        if (DIR* const entries = opendir(dir.c_str()))
        {
            while (const dirent* const entry = readdir(entries))
                if (std::strcmp(entry->d_name, ".") != 0 && std::strcmp(entry->d_name, "..") != 0)
                    unlink((dir + "/" + entry->d_name).c_str());
            closedir(entries);
        }
        rmdir(dir.c_str());
    }

    // false where there is no dbus-daemon to run
    bool start()
    {
        const char* const tmpdir = std::getenv("TMPDIR");
        std::string pattern = std::string(tmpdir != nullptr && tmpdir[0] != '\0' ? tmpdir : "/tmp")
                            + "/daf-test-bus-XXXXXX";
        if (mkdtemp(&pattern[0]) == nullptr)
            return false;
        dir = pattern;

        const std::string config = dir + "/bus.conf";
        if (FILE* const file = std::fopen(config.c_str(), "w"))
        {
            std::fprintf(file,
                "<!DOCTYPE busconfig PUBLIC \"-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN\"\n"
                " \"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd\">\n"
                "<busconfig>\n"
                "  <type>session</type>\n"
                "  <listen>unix:dir=%s</listen>\n"
                "  <auth>EXTERNAL</auth>\n"
                "  <policy context=\"default\">\n"
                "    <allow send_destination=\"*\" eavesdrop=\"true\"/>\n"
                "    <allow eavesdrop=\"true\"/>\n"
                "    <allow own=\"*\"/>\n"
                "  </policy>\n"
                "</busconfig>\n", dir.c_str());
            std::fclose(file);
        }
        else
        {
            return false;
        }

        int fds[2];
        if (pipe(fds) != 0)
            return false;

        pid = fork();
        if (pid == 0)
        {
            // the bus goes with the test, however the test ends
            prctl(PR_SET_PDEATHSIG, SIGTERM);
            close(fds[0]);
            const std::string configArg = "--config-file=" + config;
            const std::string addressArg = "--print-address=" + std::to_string(fds[1]);
            execlp("dbus-daemon", "dbus-daemon", "--nofork", "--nopidfile", configArg.c_str(), addressArg.c_str(),
                   static_cast<char*>(nullptr));
            _exit(127);
        }
        close(fds[1]);

        // the address, on a line of its own
        pollfd readable = { fds[0], POLLIN, 0 };
        char buffer[512];
        size_t length = 0;
        while (length < sizeof(buffer) - 1 && poll(&readable, 1, 5000) > 0)
        {
            const ssize_t got = read(fds[0], buffer + length, sizeof(buffer) - 1 - length);
            if (got <= 0)
                break;
            length += static_cast<size_t>(got);
            if (buffer[length - 1] == '\n')
                break;
        }
        close(fds[0]);

        while (length != 0 && (buffer[length - 1] == '\n' || buffer[length - 1] == '\r'))
            --length;
        address.assign(buffer, length);
        return ! address.empty();
    }

private:
    pid_t pid = -1;
    std::string dir;
};

static const char kChosenUri[] = "file:///daf%20runtime%20backend/chosen%5Bfile%5D.txt";
static const char kChosenPath[] = "/daf runtime backend/chosen[file].txt";
static const char kOtherDialogUri[] = "file:///daf%20runtime%20backend/another%20dialog.txt";

// The portal's FileChooser as far as OpenFile goes, as xdg-desktop-portal does it: the request is named after the
// caller and the handle_token it passed, the call's reply returns that path, and a Response on it, sent to the
// caller alone, picks kChosenUri.
//
// The reply, a Response for another request, which picks kOtherDialogUri, and this request's Response all go out
// back to back, so the dialog reads them together. It has to take its own Response, behind the other two.
class StandInFileChooser
{
public:
    int openFileCalls = 0;
    std::string parentWindow;
    std::string handleToken;

    ~StandInFileChooser()
    {
        if (connection == nullptr)
            return;
        dbus_connection_close(connection);
        dbus_connection_unref(connection);
    }

    bool start(const char* const address)
    {
        DBusError error;
        dbus_error_init(&error);

        connection = dbus_connection_open_private(address, &error);
        if (connection == nullptr)
        {
            dbus_error_free(&error);
            return false;
        }
        dbus_connection_set_exit_on_disconnect(connection, false);

        const bool owned = dbus_bus_register(connection, &error)
                        && dbus_bus_request_name(connection, "org.freedesktop.portal.Desktop",
                                                 DBUS_NAME_FLAG_DO_NOT_QUEUE, &error)
                           == DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER;
        dbus_error_free(&error);
        return owned;
    }

    void serve()
    {
        dbus_connection_read_write(connection, 0);

        while (DBusMessage* const message = dbus_connection_pop_message(connection))
        {
            if (dbus_message_is_method_call(message, "org.freedesktop.portal.FileChooser", "OpenFile"))
                respond(message);
            dbus_message_unref(message);
        }

        dbus_connection_flush(connection);
    }

private:
    DBusConnection* connection = nullptr;

    void respond(DBusMessage* const call)
    {
        ++openFileCalls;

        const char* parent = nullptr;
        const char* title = nullptr;
        if (dbus_message_get_args(call, nullptr, DBUS_TYPE_STRING, &parent, DBUS_TYPE_STRING, &title,
                                  DBUS_TYPE_INVALID))
            parentWindow = parent;

        // (s parent_window, s title, a{sv} options), with options["handle_token"] a string
        DBusMessageIter args, options;
        if (dbus_message_iter_init(call, &args) && dbus_message_iter_next(&args) && dbus_message_iter_next(&args)
            && dbus_message_iter_get_arg_type(&args) == DBUS_TYPE_ARRAY)
        {
            for (dbus_message_iter_recurse(&args, &options);
                 dbus_message_iter_get_arg_type(&options) == DBUS_TYPE_DICT_ENTRY;
                 dbus_message_iter_next(&options))
            {
                DBusMessageIter entry, value;
                const char* key = nullptr;
                dbus_message_iter_recurse(&options, &entry);
                dbus_message_iter_get_basic(&entry, &key);
                dbus_message_iter_next(&entry);
                dbus_message_iter_recurse(&entry, &value);

                if (std::strcmp(key, "handle_token") == 0 && dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_STRING)
                {
                    const char* token = nullptr;
                    dbus_message_iter_get_basic(&value, &token);
                    handleToken = token;
                }
            }
        }

        // /org/freedesktop/portal/desktop/request/SENDER/TOKEN, SENDER the caller's unique name without its
        // leading ':' and with '_' for '.'
        std::string sender(dbus_message_get_sender(call) + 1);
        for (char& c : sender)
            if (c == '.')
                c = '_';
        const std::string requestPath = "/org/freedesktop/portal/desktop/request/" + sender + "/"
                                      + (handleToken.empty() ? "stand_in" : handleToken);

        if (DBusMessage* const reply = dbus_message_new_method_return(call))
        {
            const char* const handle = requestPath.c_str();
            dbus_message_append_args(reply, DBUS_TYPE_OBJECT_PATH, &handle, DBUS_TYPE_INVALID);
            dbus_connection_send(connection, reply, nullptr);
            dbus_message_unref(reply);
        }

        sendResponse(call, requestPath + "_other", kOtherDialogUri);
        sendResponse(call, requestPath, kChosenUri);
    }

    void sendResponse(DBusMessage* const call, const std::string& requestPath, const char* const uri)
    {
        DBusMessage* const response = dbus_message_new_signal(requestPath.c_str(),
                                                              "org.freedesktop.portal.Request", "Response");
        if (response == nullptr)
            return;

        dbus_message_set_destination(response, dbus_message_get_sender(call));

        // (u response, a{sv} results), with results["uris"] = ["file://..."]
        DBusMessageIter args, results, entry, variant, uris;
        dbus_message_iter_init_append(response, &args);
        const dbus_uint32_t success = 0;
        dbus_message_iter_append_basic(&args, DBUS_TYPE_UINT32, &success);
        dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}", &results);
        dbus_message_iter_open_container(&results, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
        const char* const key = "uris";
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "as", &variant);
        dbus_message_iter_open_container(&variant, DBUS_TYPE_ARRAY, "s", &uris);
        dbus_message_iter_append_basic(&uris, DBUS_TYPE_STRING, &uri);
        dbus_message_iter_close_container(&variant, &uris);
        dbus_message_iter_close_container(&entry, &variant);
        dbus_message_iter_close_container(&results, &entry);
        dbus_message_iter_close_container(&args, &results);

        dbus_connection_send(connection, response, nullptr);
        dbus_message_unref(response);
    }
};
#endif

// --------------------------------------------------------------------------------------------------------------------

// Whether a program left to the selection rule, DAF_WINDOW_BACKEND aside, takes Wayland here, which it does when
// a compositor is announced and can be used.
static bool waylandUsable()
{
    const char* const forced = std::getenv("DAF_WINDOW_BACKEND");
    const std::string forcedValue(forced != nullptr ? forced : "");
    unsetenv("DAF_WINDOW_BACKEND");

    DGL_NAMESPACE::PuglWorld* const world = DGL_NAMESPACE::puglNewWorld(DGL_NAMESPACE::PUGL_PROGRAM, 0);
    const bool usable = world != nullptr && ! DGL_NAMESPACE::puglWorldIsX11(world);
    if (world != nullptr)
        DGL_NAMESPACE::puglFreeWorld(world);

    if (forced != nullptr)
        setenv("DAF_WINDOW_BACKEND", forcedValue.c_str(), 1);

    return usable;
}

// An application that asks for a windowing system gets that one, whichever a program or a module would take and
// whatever DAF_WINDOW_BACKEND says, or none at all where it cannot be used.
static int checkRequestedWindowSystems()
{
    using DGL_NAMESPACE::Application;

    const Application::WindowSystem x11 = isSet("DISPLAY") ? Application::kWindowSystemX11
                                                           : Application::kWindowSystemAuto;
    const Application::WindowSystem wayland = waylandUsable() ? Application::kWindowSystemWayland
                                                              : Application::kWindowSystemAuto;

    {
        const Application app(true, Application::kTypeAuto, Application::kWindowSystemX11);
        DAF_ASSERT_EQUAL(app.getWindowSystem(), x11, "a program that asks for X11 gets it, or nothing");
    }
    {
        Application app(true, Application::kTypeAuto, Application::kWindowSystemWayland);
        DAF_ASSERT_EQUAL(app.getWindowSystem(), wayland, "a program that asks for Wayland gets it, or nothing");
        if (wayland == Application::kWindowSystemAuto)
        {
            DGL_NAMESPACE::Window window(app);
            window.focusWithActivationToken("no-compositor");
            window.focusWithActivationToken(nullptr);
        }
    }
    {
        const Application app(false, Application::kTypeAuto, Application::kWindowSystemWayland);
        DAF_ASSERT_EQUAL(app.getWindowSystem(), wayland, "a module that asks for Wayland gets it, or nothing");
    }

    d_stdout("RuntimeBackendWindow: an application asking for X11 got %s, one asking for Wayland got %s",
             x11 == Application::kWindowSystemX11 ? "x11" : "none",
             wayland == Application::kWindowSystemWayland ? "wayland" : "none");
    return 0;
}

// --------------------------------------------------------------------------------------------------------------------

int main()
{
    // The file browser below must not reach the session's portal, which would put its dialog on the desktop: it
    // gets a bus of the test's own, or none.
   #ifdef HAVE_DBUS
    PrivateSessionBus bus;
    const bool haveBus = bus.start();
    setenv("DBUS_SESSION_BUS_ADDRESS",
           haveBus ? bus.address.c_str() : "unix:path=/nonexistent/daf-runtime-backend-test", 1);
   #else
    setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent/daf-runtime-backend-test", 1);
   #endif

    const Expected expected = expectedBackend(true);
    DAF_ASSERT_NOT_EQUAL(expected, kInvalid, "DAF_TEST_EXPECT_BACKEND is x11, wayland or none");

    // RuntimeBackend checks that no world opens then; a DGL Application expects one
    if (expected == kNone)
    {
        d_stdout("RuntimeBackendWindow: no backend available, no window to check");
        return checkRequestedWindowSystems();
    }

    DGL_NAMESPACE::Application app(true);
    // Measure cadence on the default output. The scale-2 Weston run below exercises
    // geometry and uses a larger software-rendered framebuffer that can miss refreshes.
    if (std::getenv("DAF_TEST_WAYLAND_SCALE") == nullptr)
        checkFrameCallbacks(app, expected == kWayland);
    DAF_NAMESPACE::PluginWindow win(app);
    const auto initialSize = win.getSize();
    if (expected == kWayland && std::getenv("DAF_TEST_WAYLAND_SCALE") != nullptr)
    {
        win.setGeometryConstraints(initialSize.getWidth(), initialSize.getHeight(), false, true, false);
        win.setMaximumSize(initialSize.getWidth() + 8, initialSize.getHeight() + 8);
    }
    win.show();

    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (! win.reshaped && std::chrono::steady_clock::now() < deadline)
        app.idle();

    DAF_ASSERT_EQUAL(win.reshaped, true, "the window is configured");
    DAF_ASSERT_EQUAL(win.isX11(), expected == kX11, "the window opens on the expected backend");

    // A window created without a scale factor follows its backend's. On Wayland that is the scale of the output its
    // surface entered, which pugl only learns after the first configure, and which reaches the window through
    // onPuglConfigure's Wayland branch alone. DAF_TEST_WAYLAND_SCALE names that scale where the compositor's output
    // has one other than 1; an X11 window keeps the X server's all the same.
    DAF_ASSERT_EQUAL(win.followsPuglScaleFactor(), true, "the window follows pugl's scale factor");
    if (const char* const outputScaleString = std::getenv("DAF_TEST_WAYLAND_SCALE"))
    {
        const double outputScale = std::atof(outputScaleString);
        if (expected == kWayland)
        {
            const std::chrono::steady_clock::time_point scaleDeadline
                = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (d_isNotEqual(win.getScaleFactor(), outputScale) && std::chrono::steady_clock::now() < scaleDeadline)
                app.idle();

            DAF_ASSERT_SAFE_EQUAL(win.getScaleFactor(), outputScale, "a Wayland window follows its output's scale");
            DAF_ASSERT_SAFE_EQUAL(win.lastScaleFactor, outputScale, "a Wayland window is told of its output's scale");
            DAF_ASSERT_EQUAL(win.getWidth(), uint(std::lround(initialSize.getWidth() * outputScale)),
                             "a maximum size does not shrink a window when the output scale arrives");
            DAF_ASSERT_EQUAL(win.getHeight(), uint(std::lround(initialSize.getHeight() * outputScale)),
                             "both maximum dimensions follow the output scale");

            const DGL_NAMESPACE::Size<uint> scaledMaximum(uint(std::lround((initialSize.getWidth() + 8) * outputScale)),
                                                        uint(std::lround((initialSize.getHeight() + 8) * outputScale)));
            win.setSize(scaledMaximum.getWidth() + 16, scaledMaximum.getHeight() + 16);
            const auto cappedSizeDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (win.getSize() != scaledMaximum && std::chrono::steady_clock::now() < cappedSizeDeadline)
                app.idle();

            DAF_ASSERT_EQUAL(win.getWidth(), scaledMaximum.getWidth(), "the scaled maximum caps the configured width");
            DAF_ASSERT_EQUAL(win.getHeight(), scaledMaximum.getHeight(), "the scaled maximum caps the configured height");
            DAF_ASSERT_EQUAL(win.geometryHintsFollowOutput(), true, "the backend scales the window's limits");
            DAF_ASSERT_EQUAL(win.setScaleFactorFromHost(outputScale), false, "the host keeps the same numeric scale");
            DAF_ASSERT_EQUAL(win.geometryHintsFollowOutput(), false, "the host takes ownership of the scaled limits");
            win.setMaximumSize(0, 0);
        }
        else
        {
            DAF_ASSERT_SAFE_EQUAL(win.getScaleFactor(), 1.0, "an X11 window keeps the X server's scale");
            DAF_ASSERT_EQUAL(win.scaleFactorChanges, 0u, "an X11 window hears of no scale change");
        }
    }
    DAF_ASSERT_SAFE_EQUAL(win.getScaleFactor(), win.puglScaleFactor(), "the window has pugl's scale factor");

    if (checkEmbeddedGeometry(app, win)) return 1;
    if (checkEmbeddedStacking(app, win)) return 1;

    // a portal is handed the window in its own backend's form, never an X11 id for a Wayland window
    const char* const parentHandle = win.getPortalParentHandle();
    if (expected == kX11)
    {
        DAF_ASSERT_EQUAL(std::strncmp(parentHandle, "x11:0x", 6), 0, "an X11 window is an x11: portal parent");
    }
    else
    {
        DAF_ASSERT_EQUAL(parentHandle[0] == '\0' || std::strncmp(parentHandle, "wayland:", 8) == 0, true,
                         "a Wayland window is a wayland: portal parent, or none");
    }

    // With no portal, an X11 window gets the X11 file dialog. A Wayland window gets none rather than an
    // X11 dialog of its own, even with an X server there to show one.
    DGL_NAMESPACE::FileBrowserOptions fileBrowserOptions;
    fileBrowserOptions.title = "DAF runtime backend test";
    DAF_ASSERT_EQUAL(win.openFileBrowser(fileBrowserOptions), expected == kX11,
                     "only an X11 window falls back to the X11 file dialog");

   #ifdef HAVE_DBUS
    // With a portal, a window of either backend gets its dialog, and the file chosen there. The portal is told
    // which X11 window to put it over, and of a Wayland window nothing, as in a Wayland-only build.
    if (haveBus)
    {
        StandInFileChooser portal;
        DAF_ASSERT_EQUAL(portal.start(bus.address.c_str()), true, "the stand-in portal takes its name on the bus");
        DAF_ASSERT_EQUAL(win.openFileBrowser(fileBrowserOptions), true, "the window opens the portal's file dialog");

        const std::chrono::steady_clock::time_point portalDeadline
            = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (! win.fileSelected && std::chrono::steady_clock::now() < portalDeadline)
        {
            portal.serve();
            app.idle();
        }

        DAF_ASSERT_EQUAL(portal.openFileCalls, 1, "the portal is asked for a file once");
        DAF_ASSERT_EQUAL(portal.handleToken.empty(), false, "the dialog names its request with a handle_token");
        if (expected == kX11)
        {
            DAF_ASSERT_EQUAL(portal.parentWindow.compare(0, 4, "x11:"), 0, "an X11 window is the dialog's x11: parent");
        }
        else
        {
            DAF_ASSERT_EQUAL(portal.parentWindow.empty(), true, "a Wayland window gives the portal no parent");
        }
        DAF_ASSERT_EQUAL(win.fileSelected, true, "the window hears back about the file chosen in the portal");
        DAF_ASSERT_EQUAL(win.selectedFile == kChosenPath, true,
                         "the window gets the path of the file chosen in its own dialog, not another's");

        d_stdout("RuntimeBackendWindow: the file chosen in the portal reached the %s window", backendName(expected));
    }
    else
    {
        d_stdout("RuntimeBackendWindow: no dbus-daemon to run a portal on, the portal's file dialog is not checked");
    }
   #else
    d_stdout("RuntimeBackendWindow: built without D-Bus, the portal's file dialog is not checked");
   #endif

    // the web view is an X11 window reparented into this one, which a Wayland window cannot host
    if (expected == kWayland)
    {
        DAF_ASSERT_EQUAL(win.createWebView("about:blank"), false, "a Wayland window gets no web view");
    }

    // A paste whose offer types have yet to arrive waits on the window's own backend, never the other's.
    DGL_NAMESPACE::pasteWithTypesToCome = true;
    size_t pendingSize = 0;
    DAF_ASSERT_EQUAL(win.getClipboard(pendingSize), static_cast<const void*>(nullptr),
                     "a paste whose types never arrive gives nothing");
    DGL_NAMESPACE::pasteWithTypesToCome = false;
    if (expected == kX11)
    {
        DAF_ASSERT_EQUAL(DGL_NAMESPACE::x11WaitLoopUpdates > 0, true, "an X11 window waits on X11 events");
        DAF_ASSERT_EQUAL(DGL_NAMESPACE::waylandWaitLoopUpdates, 0, "an X11 window never waits on Wayland events");
    }
    else
    {
        DAF_ASSERT_EQUAL(DGL_NAMESPACE::waylandWaitLoopUpdates > 0, true, "a Wayland window waits on Wayland events");
        DAF_ASSERT_EQUAL(DGL_NAMESPACE::x11WaitLoopUpdates, 0, "a Wayland window never waits on X11 events");
    }

    struct Clipboard {
        std::string text;
        unsigned int reads = 0;
        unsigned int writes = 0;
        bool reject = false;
    } clipboard;
    DGL_NAMESPACE::Application::ClipboardCallbacks callbacks;
    callbacks.context = &clipboard;
    callbacks.get = [](void* context, size_t& size) -> const void* {
        auto& value = *static_cast<Clipboard*>(context);
        ++value.reads;
        size = value.text.size() + 1;
        return value.reject ? nullptr : value.text.c_str();
    };
    callbacks.set = [](void* context, const char* type, const void* data, size_t size) {
        auto& value = *static_cast<Clipboard*>(context);
        ++value.writes;
        if (value.reject || std::strcmp(type, "text/plain") != 0 || data == nullptr || size == 0)
            return false;
        value.text.assign(static_cast<const char*>(data), size - 1);
        return true;
    };
    DAF_ASSERT_EQUAL(app.setClipboardCallbacks(callbacks), true, "complete host clipboard callbacks are accepted");
    auto incomplete = callbacks;
    incomplete.set = nullptr;
    DAF_ASSERT_EQUAL(app.setClipboardCallbacks(incomplete), false, "partial clipboard callbacks preserve registration");
    const unsigned int writesBefore = DGL_NAMESPACE::nativeClipboardWrites;
    const int x11WaitsBefore = DGL_NAMESPACE::x11WaitLoopUpdates;
    const int waylandWaitsBefore = DGL_NAMESPACE::waylandWaitLoopUpdates;
    DGL_NAMESPACE::pasteWithTypesToCome = true;
    {
        DAF_NAMESPACE::PluginWindow sibling(app);
        const char unicode[] = "host \xce\xa9 \xe2\x82\xac";
        std::string temporary(unicode);
        DAF_ASSERT_EQUAL(sibling.setClipboard(nullptr, temporary.c_str(), temporary.size() + 1), true,
                         "host clipboard receives normalized text MIME");
        temporary.assign("overwritten");
        size_t size = 99;
        const void* data = win.getClipboard(size);
        DAF_ASSERT_NOT_EQUAL(data, nullptr, "another window reads the host clipboard");
        DAF_ASSERT_EQUAL(size, sizeof(unicode), "host clipboard retains the UTF-8 byte count and terminator");
        DAF_ASSERT_EQUAL(std::memcmp(data, unicode, size), 0, "publication copies temporary data");
        DAF_ASSERT_EQUAL(win.setClipboard("application/octet-stream", "a", 2), false,
                         "unsupported formats do not fall back to the native selection");
        DAF_ASSERT_EQUAL(win.setClipboard(nullptr, "", 1), true, "empty text reaches the host clipboard");
        data = sibling.getClipboard(size);
        DAF_ASSERT_NOT_EQUAL(data, nullptr, "empty text is still a successful read");
        DAF_ASSERT_EQUAL(size, 1, "empty host text includes its terminator");
        DAF_ASSERT_EQUAL(*static_cast<const char*>(data), '\0', "empty host text is terminated");
        clipboard.reject = true;
        DAF_ASSERT_EQUAL(win.getClipboard(size), static_cast<const void*>(nullptr), "host rejection is final");
        DAF_ASSERT_EQUAL(size, 0, "rejected reads report no data");
        DAF_ASSERT_EQUAL(win.setClipboard(nullptr, "a", 2), false, "rejected publication is final");
        clipboard.reject = false;
    }
    DAF_ASSERT_EQUAL(clipboard.reads, 3, "both windows use the shared reader");
    DAF_ASSERT_EQUAL(clipboard.writes, 4, "both windows use the shared publisher");
    DAF_ASSERT_EQUAL(DGL_NAMESPACE::nativeClipboardWrites, writesBefore, "callbacks never create a native selection");
    DAF_ASSERT_EQUAL(DGL_NAMESPACE::x11WaitLoopUpdates, x11WaitsBefore, "callbacks never enter the X11 wait loop");
    DAF_ASSERT_EQUAL(DGL_NAMESPACE::waylandWaitLoopUpdates, waylandWaitsBefore, "callbacks never enter the Wayland wait loop");
    {
        DGL_NAMESPACE::Application independent(true);
        DAF_NAMESPACE::PluginWindow other(independent);
        size_t size = 0;
        other.getClipboard(size);
        DAF_ASSERT_EQUAL(clipboard.reads, 3, "another application does not share the callbacks");
    }
    DGL_NAMESPACE::pasteWithTypesToCome = false;
    DAF_ASSERT_EQUAL(app.setClipboardCallbacks({}), true, "host callbacks can be removed");

    // What the window puts on the clipboard comes back through its own backend's paste. A compositor only
    // offers the selection to the client with keyboard focus, which no window gets on a headless one, so on
    // Wayland it has to come back empty-handed rather than with the text.
    static const char kClipboardText[] = "DAF runtime backend test";
    DAF_ASSERT_EQUAL(win.setClipboard("text/plain", kClipboardText, sizeof(kClipboardText)),
                     expected == kX11 || win.hasWaylandDataDevice(),
                     "the window takes the clipboard, unless a compositor has no seat to hold it");
    size_t clipboardSize = 0;
    const void* const clipboardData = win.getClipboard(clipboardSize);
    const bool gotText = clipboardData != nullptr && clipboardSize == sizeof(kClipboardText)
                      && std::memcmp(clipboardData, kClipboardText, clipboardSize) == 0;
    if (expected == kX11)
    {
        DAF_ASSERT_EQUAL(gotText, true, "the X11 window pastes what it put on the clipboard");
    }
    else
    {
        DAF_ASSERT_EQUAL(clipboardSize == 0 || gotText, true, "the Wayland window pastes nothing but its own text");
    }

    win.close();

    if (expected == kWayland && isSet("DISPLAY"))
        checkApplicationEventLoop(DGL_NAMESPACE::Application::kWindowSystemWayland,
                                  DGL_NAMESPACE::Application::kWindowSystemX11);

    d_stdout("RuntimeBackendWindow: window on %s took that backend's portal handle, file browser, web view, "
             "clipboard and scale", backendName(expected));

    // while this application keeps its connection open, so that a lone Xvfb does not reset in between
    return checkRequestedWindowSystems();
}

// --------------------------------------------------------------------------------------------------------------------
