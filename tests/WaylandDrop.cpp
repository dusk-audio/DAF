// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

// File drops, activation and window icons against a stand-in compositor on a socket pair supplied through
// WAYLAND_SOCKET. It speaks the wire protocol, including file descriptors and delayed token replies,
// so the test needs no compositor and links no Wayland library in a DGL_BACKEND=both build.

#define DAF_TEST_NO_DGL
#include "tests.hpp"

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <dirent.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

#include "dgl/src/pugl.cpp"

#ifndef HAVE_WAYLAND
# error This test requires the native Wayland backend
#endif

using namespace DGL_NAMESPACE;

static int failures = 0;

static void check(const bool ok, const char* const what)
{
    if (! ok)
    {
        ++failures;
        d_stderr2("WaylandDrop: FAILED %s", what);
    }
}

// --------------------------------------------------------------------------------------------------------------------
// the stand-in compositor

class StandIn
{
public:
    struct Request {
        uint32_t object;
        uint16_t opcode;
        std::vector<uint32_t> words;
        std::string text;
        bool textNull;
        int fd;
    };

    int clientFd = -1;
    uint32_t dataDeviceVersion = 3;
    bool withOutput = false;
    bool withActivation = false;
    bool withInput = false;
    bool withIcons = false;

    // a size of an icon, as the pixels are found in shared memory: premultiplied ARGB
    struct Picture {
        int width, height;
        std::vector<uint32_t> pixels;
    };

    bool start()
    {
        int fds[2];
        if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) != 0)
            return false;

        serverFd = fds[0];
        clientFd = fds[1];
        objects[1] = "wl_display";
        running = true;
        thread = std::thread(&StandIn::serve, this);
        return true;
    }

    void stop()
    {
        running = false;
        thread.join();
        close(serverFd);

        for (size_t i = 0; i < fds.size(); ++i)
            close(fds[i]);
        for (size_t i = 0; i < requests.size(); ++i)
            if (requests[i].fd >= 0)
                close(requests[i].fd);
        for (std::map<uint32_t, int>::const_iterator it = pools.begin(); it != pools.end(); ++it)
            close(it->second);
    }

    // the icon the surface's toplevel shows, as of its last commit
    std::vector<Picture> iconOf(const uint32_t surfaceId)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        return shownIcons[surfaceId];
    }

    // icons and buffers the client has not destroyed
    size_t iconObjects()
    {
        const std::lock_guard<std::mutex> lock(mutex);
        size_t count = 0;
        for (std::map<uint32_t, std::string>::const_iterator it = objects.begin(); it != objects.end(); ++it)
            count += it->second == "xdg_toplevel_icon_v1" || it->second == "wl_buffer" || it->second == "wl_shm_pool";
        return count;
    }

    // what a compositor would have ended the connection for
    std::string iconError()
    {
        const std::lock_guard<std::mutex> lock(mutex);
        return error;
    }

    uint32_t surface(const size_t index)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        return index < surfaces.size() ? surfaces[index] : 0;
    }

    uint32_t activationObject()
    {
        const std::lock_guard<std::mutex> lock(mutex);
        return activation;
    }

    uint32_t token(const size_t index)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        return index < tokens.size() ? tokens[index] : 0;
    }

    uint32_t seatObject()
    {
        const std::lock_guard<std::mutex> lock(mutex);
        return seat;
    }

    void tokenDone(const uint32_t id, const char* const text)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        post(id, 0, string(text));
    }

    void keyboardEnter(const uint32_t serial, const uint32_t surfaceId)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        post(keyboard, 1, { serial, surfaceId, 0 });
    }

    void keyboardKey(const uint32_t serial)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        post(keyboard, 3, { serial, 1000, 30, 1 });
    }

    void keyboardModifiers(const uint32_t serial)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        post(keyboard, 4, { serial, 0, 0, 0, 0 });
    }

    void pointerClick(const uint32_t serial, const uint32_t surfaceId)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        post(pointer, 0, { serial - 1, surfaceId, 0, 0 });
        post(pointer, 3, { serial, 1000, 0x110, 1 });
        post(pointer, 1, { serial + 1, surfaceId });
    }

    bool hasDataDevice()
    {
        const std::lock_guard<std::mutex> lock(mutex);
        return dataDevice != 0;
    }

    // a new offer of the types and actions given, as the compositor introduces it ahead of an enter
    uint32_t offer(const std::vector<const char*>& types, const uint32_t actions)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        const uint32_t id = nextOffer++;
        objects[id] = "wl_data_offer";
        post(dataDevice, 0, { id });
        for (size_t i = 0; i < types.size(); ++i)
            post(id, 0, string(types[i]));
        if (dataDeviceVersion >= 3)
            post(id, 1, { actions });
        return id;
    }

    void enter(const uint32_t serial, const uint32_t surfaceId, const double x, const double y, const uint32_t offerId)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        post(dataDevice, 1, { serial, surfaceId, fixed(x), fixed(y), offerId });
    }

    void motion(const uint32_t time, const double x, const double y)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        post(dataDevice, 3, { time, fixed(x), fixed(y) });
    }

    void leave()
    {
        const std::lock_guard<std::mutex> lock(mutex);
        post(dataDevice, 2, {});
    }

    void drop()
    {
        const std::lock_guard<std::mutex> lock(mutex);
        post(dataDevice, 4, {});
    }

    void action(const uint32_t offerId, const uint32_t chosen)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        post(offerId, 2, { chosen });
    }

    void enterOutput(const uint32_t surfaceId)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        post(surfaceId, 0, { output });
    }

    // the requests made on an offer, in order
    std::vector<Request> requestsOf(const uint32_t offerId)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        std::vector<Request> result;
        for (size_t i = 0; i < requests.size(); ++i)
            if (requests[i].object == offerId)
                result.push_back(requests[i]);
        return result;
    }

    // the descriptor a receive on the offer handed over, which the caller then owns, or -1
    int takeReceive(const uint32_t offerId)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        for (size_t i = 0; i < requests.size(); ++i)
        {
            if (requests[i].object == offerId && requests[i].opcode == 1 && requests[i].fd >= 0)
            {
                const int fd = requests[i].fd;
                requests[i].fd = -1;
                return fd;
            }
        }
        return -1;
    }

private:
    int serverFd = -1;
    std::thread thread;
    std::atomic<bool> running { false };
    std::mutex mutex;
    std::map<uint32_t, std::string> objects;
    std::vector<uint32_t> surfaces;
    std::vector<Request> requests;
    std::vector<int> fds; // received, not yet given to a request
    std::vector<uint8_t> input;
    uint32_t activation = 0, seat = 0, pointer = 0, keyboard = 0;
    std::vector<uint32_t> tokens;
    uint32_t dataDevice = 0;
    uint32_t output = 0;

    struct Buffer {
        uint32_t pool;
        int offset, width, height, stride;
        uint32_t format;
    };
    struct Icon {
        std::vector<uint32_t> buffers;
        bool assigned;
    };
    std::map<uint32_t, int> pools; // shared memory, by wl_shm_pool
    std::map<uint32_t, Buffer> buffers;
    std::map<uint32_t, Icon> icons;
    std::map<uint32_t, uint32_t> surfaceOf; // xdg_surface and xdg_toplevel to wl_surface
    std::map<uint32_t, std::vector<Picture> > pendingIcons, shownIcons; // by wl_surface
    std::map<uint32_t, bool> unmapping, unmapped; // surfaces with a null buffer attached, and then committed
    std::string error;

    uint32_t nextOffer = 0xff000000U;
    uint32_t nextSerial = 100;

    static uint32_t fixed(const double value)
    {
        return static_cast<uint32_t>(static_cast<int32_t>(value * 256.0));
    }

    static std::vector<uint32_t> string(const char* const text)
    {
        const size_t length = std::strlen(text) + 1;
        std::vector<uint32_t> words(1 + (length + 3) / 4, 0);
        words[0] = static_cast<uint32_t>(length);
        std::memcpy(words.data() + 1, text, length);
        return words;
    }

    // an event: the object, then size << 16 | opcode, then the arguments
    void post(const uint32_t object, const uint16_t opcode, const std::vector<uint32_t>& args)
    {
        std::vector<uint32_t> message;
        message.push_back(object);
        message.push_back(static_cast<uint32_t>((2 + args.size()) * 4) << 16 | opcode);
        message.insert(message.end(), args.begin(), args.end());
        ::send(serverFd, message.data(), message.size() * 4, MSG_NOSIGNAL);
    }

    void global(const uint32_t registry, const uint32_t name, const char* const interface, const uint32_t version)
    {
        std::vector<uint32_t> args;
        args.push_back(name);
        const std::vector<uint32_t> text(string(interface));
        args.insert(args.end(), text.begin(), text.end());
        args.push_back(version);
        post(registry, 0, args);
    }

    void serve()
    {
        while (running)
        {
            pollfd ready = { serverFd, POLLIN, 0 };
            if (poll(&ready, 1, 10) <= 0)
                continue;

            uint8_t chunk[4096];
            alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int) * 28)];
            iovec io = { chunk, sizeof(chunk) };
            msghdr header = {};
            header.msg_iov = &io;
            header.msg_iovlen = 1;
            header.msg_control = control;
            header.msg_controllen = sizeof(control);

            const ssize_t length = recvmsg(serverFd, &header, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
            if (length <= 0)
            {
                if (length == 0)
                    return;
                continue;
            }

            const std::lock_guard<std::mutex> lock(mutex);

            for (cmsghdr* message = CMSG_FIRSTHDR(&header); message != nullptr; message = CMSG_NXTHDR(&header, message))
            {
                if (message->cmsg_level != SOL_SOCKET || message->cmsg_type != SCM_RIGHTS)
                    continue;
                const size_t count = (message->cmsg_len - CMSG_LEN(0)) / sizeof(int);
                for (size_t i = 0; i < count; ++i)
                {
                    int fd = -1;
                    std::memcpy(&fd, CMSG_DATA(message) + i * sizeof(int), sizeof(int));
                    fds.push_back(fd);
                }
            }

            input.insert(input.end(), chunk, chunk + length);

            while (input.size() >= 8)
            {
                uint32_t head[2];
                std::memcpy(head, input.data(), sizeof(head));
                const uint32_t size = head[1] >> 16;
                if (size < 8 || input.size() < size)
                    break;

                std::vector<uint32_t> args((size - 8) / 4);
                if (! args.empty())
                    std::memcpy(args.data(), input.data() + 8, args.size() * 4);
                handle(head[0], static_cast<uint16_t>(head[1] & 0xffff), args);
                input.erase(input.begin(), input.begin() + size);
            }
        }
    }

    // a string argument at words[at]: its text, and the index past it
    static size_t readString(const std::vector<uint32_t>& words, const size_t at, std::string& text, bool& null)
    {
        const uint32_t length = at < words.size() ? words[at] : 0;
        null = length == 0;
        text.clear();
        if (length > 0 && at + 1 + (length + 3) / 4 <= words.size())
            text.assign(reinterpret_cast<const char*>(words.data() + at + 1), length - 1);
        return at + 1 + (length + 3) / 4;
    }

    void handle(const uint32_t object, const uint16_t opcode, const std::vector<uint32_t>& args)
    {
        const std::map<uint32_t, std::string>::const_iterator known = objects.find(object);
        const std::string interface = known != objects.end() ? known->second : std::string();
        const uint32_t first = args.empty() ? 0 : args[0];

        if (interface == "wl_display")
        {
            if (opcode == 0)
            {
                // sync: done, then the callback's id given back
                post(first, 0, { 0 });
                post(1, 1, { first });
            }
            else if (opcode == 1)
            {
                objects[first] = "wl_registry";
                global(first, 1, "wl_compositor", 4);
                global(first, 2, "xdg_wm_base", 1);
                global(first, 3, "wl_seat", 1);
                global(first, 4, "wl_data_device_manager", dataDeviceVersion);
                if (withOutput)
                    global(first, 5, "wl_output", 2);
                if (withActivation)
                    global(first, 6, "xdg_activation_v1", 1);
                if (withIcons)
                {
                    global(first, 7, "wl_shm", 1);
                    global(first, 8, "xdg_toplevel_icon_manager_v1", 1);
                }
            }
        }
        else if (interface == "wl_registry" && opcode == 0)
        {
            std::string name;
            bool null = false;
            const size_t next = readString(args, 1, name, null);
            const uint32_t id = next + 1 < args.size() ? args[next + 1] : 0;
            objects[id] = name;

            if (name == "wl_seat")
            {
                seat = id;
                post(id, 0, { withInput ? 3U : 0U });
            }
            else if (name == "xdg_activation_v1")
            {
                activation = id;
            }
            else if (name == "xdg_toplevel_icon_manager_v1")
            {
                post(id, 0, { 48 }); // icon_size
                post(id, 1, {});     // done
            }
            else if (name == "wl_output")
            {
                output = id;
                std::vector<uint32_t> geometry = { 0, 0, 0, 0, 0 };
                const std::vector<uint32_t> empty(string(""));
                geometry.insert(geometry.end(), empty.begin(), empty.end());
                geometry.insert(geometry.end(), empty.begin(), empty.end());
                geometry.push_back(0);
                post(id, 0, geometry);
                post(id, 1, { 3, 1280, 720, 60000 });
                post(id, 3, { 2 }); // scale 2
                post(id, 2, {});    // done
            }
        }
        else if (interface == "wl_seat")
        {
            if (opcode == 0)
                pointer = first;
            else if (opcode == 1)
                keyboard = first;
        }
        else if (interface == "xdg_activation_v1" || interface == "xdg_activation_token_v1")
        {
            Request request = { object, opcode, args, std::string(), true, -1 };
            if (interface == "xdg_activation_v1" && opcode == 1)
            {
                objects[first] = "xdg_activation_token_v1";
                tokens.push_back(first);
            }
            else if (interface == "xdg_activation_v1" && opcode == 2)
            {
                const size_t next = readString(args, 0, request.text, request.textNull);
                request.words = { next < args.size() ? args[next] : 0 };
            }
            else if (interface == "xdg_activation_token_v1" && opcode == 1)
            {
                readString(args, 0, request.text, request.textNull);
            }
            requests.push_back(request);
        }
        else if (interface == "wl_compositor")
        {
            objects[first] = opcode == 0 ? "wl_surface" : "wl_region";
            if (opcode == 0)
                surfaces.push_back(first);
        }
        else if (interface == "wl_surface" && opcode == 1)
        {
            unmapping[object] = first == 0;
        }
        else if (interface == "wl_surface" && opcode == 3)
        {
            objects[first] = "wl_callback"; // a frame callback, never answered
        }
        else if (interface == "wl_surface" && opcode == 6)
        {
            // xdg-shell takes a toplevel's attributes away when its surface is unmapped, and configures it
            // again at the next commit
            if (unmapping[object])
                pendingIcons[object].clear();
            else if (unmapped[object] && withIcons)
                configure(object);
            unmapped[object] = unmapping[object];
            unmapping[object] = false;
            shownIcons[object] = pendingIcons[object];
        }
        else if (interface == "wl_shm" || interface == "wl_shm_pool" || interface == "wl_buffer"
                 || interface == "xdg_toplevel_icon_manager_v1" || interface == "xdg_toplevel_icon_v1")
        {
            handleIcon(interface, object, opcode, args);
        }
        else if (interface == "xdg_wm_base")
        {
            if (opcode == 2)
            {
                objects[first] = "xdg_surface";
                surfaceOf[first] = args.size() > 1 ? args[1] : 0;
            }
            else if (opcode == 1)
                objects[first] = "xdg_positioner";
        }
        else if (interface == "xdg_surface" && opcode == 1)
        {
            objects[first] = "xdg_toplevel";
            surfaceOf[first] = surfaceOf[object];
            configure(surfaceOf[object]);
        }
        else if (interface == "wl_data_device_manager")
        {
            if (opcode == 1)
            {
                objects[first] = "wl_data_device";
                dataDevice = first;
            }
            else
            {
                objects[first] = "wl_data_source";
            }
        }
        else if (interface == "wl_data_offer")
        {
            Request request = { object, opcode, {}, std::string(), true, -1 };

            if (opcode == 0) // accept(serial, mime_type)
            {
                request.words.push_back(first);
                readString(args, 1, request.text, request.textNull);
            }
            else if (opcode == 1) // receive(mime_type, fd)
            {
                readString(args, 0, request.text, request.textNull);
                if (! fds.empty())
                {
                    request.fd = fds.front();
                    fds.erase(fds.begin());
                }
            }
            else if (opcode == 4) // set_actions(dnd_actions, preferred_action)
            {
                request.words = args;
            }

            requests.push_back(request);
        }
    }

    void configure(const uint32_t surfaceId)
    {
        uint32_t shell = 0, toplevel = 0;
        for (std::map<uint32_t, uint32_t>::const_iterator it = surfaceOf.begin(); it != surfaceOf.end(); ++it)
            if (it->second == surfaceId)
                (objects[it->first] == "xdg_toplevel" ? toplevel : shell) = it->first;

        post(toplevel, 0, { 0, 0, 0 });   // xdg_toplevel.configure: any size, no states
        post(shell, 0, { nextSerial++ }); // xdg_surface.configure
    }

    void handleIcon(const std::string& interface, const uint32_t object, const uint16_t opcode,
                    const std::vector<uint32_t>& args)
    {
        const uint32_t first = args.empty() ? 0 : args[0];

        if (interface == "wl_shm" && opcode == 0 && ! fds.empty())
        {
            objects[first] = "wl_shm_pool";
            pools[first] = fds.front();
            fds.erase(fds.begin());
        }
        else if (interface == "wl_shm_pool" && opcode == 0 && args.size() == 6)
        {
            objects[first] = "wl_buffer";
            const Buffer buffer = { object, static_cast<int>(args[1]), static_cast<int>(args[2]),
                                    static_cast<int>(args[3]), static_cast<int>(args[4]), args[5] };
            buffers[first] = buffer;
        }
        else if (interface == "wl_shm_pool" && opcode == 1)
        {
            objects.erase(object); // its memory lives on with the buffers
        }
        else if (interface == "wl_buffer" && opcode == 0)
        {
            for (std::map<uint32_t, Icon>::const_iterator it = icons.begin(); it != icons.end(); ++it)
                for (size_t i = 0; i < it->second.buffers.size(); ++i)
                    if (it->second.buffers[i] == object)
                        error = "a buffer was destroyed before its icon";
            objects.erase(object);
        }
        else if (interface == "xdg_toplevel_icon_manager_v1" && opcode == 1)
        {
            objects[first] = "xdg_toplevel_icon_v1";
            icons[first].assigned = false;
        }
        else if (interface == "xdg_toplevel_icon_manager_v1" && opcode == 2 && args.size() == 2)
        {
            std::vector<Picture>& pictures(pendingIcons[surfaceOf[first]]);
            pictures.clear();
            if (args[1] == 0)
                return;

            Icon& icon(icons[args[1]]);
            icon.assigned = true;
            for (size_t i = 0; i < icon.buffers.size(); ++i)
                pictures.push_back(picture(buffers[icon.buffers[i]]));
        }
        else if (interface == "xdg_toplevel_icon_v1" && opcode == 0)
        {
            icons.erase(object);
            objects.erase(object);
        }
        else if (interface == "xdg_toplevel_icon_v1" && opcode == 2 && args.size() == 2)
        {
            const Buffer& buffer(buffers[first]);
            if (icons[object].assigned)
                error = "an icon was changed after it was assigned";
            if (buffer.width != buffer.height || buffer.format != 0 || args[1] != 1)
                error = "a buffer cannot be an icon";
            icons[object].buffers.push_back(first);
        }
    }

    Picture picture(const Buffer& buffer)
    {
        Picture result = { buffer.width, buffer.height, {} };
        const size_t length = static_cast<size_t>(buffer.offset) + static_cast<size_t>(buffer.stride) * buffer.height;
        void* const memory = mmap(nullptr, length, PROT_READ, MAP_SHARED, pools[buffer.pool], 0);
        if (memory == MAP_FAILED)
        {
            error = "the shared memory cannot be mapped";
            return result;
        }
        for (int y = 0; y < buffer.height; ++y)
        {
            const uint8_t* const row = static_cast<const uint8_t*>(memory) + buffer.offset + y * buffer.stride;
            for (int x = 0; x < buffer.width; ++x)
            {
                uint32_t pixel;
                std::memcpy(&pixel, row + x * 4, sizeof(pixel));
                result.pixels.push_back(pixel);
            }
        }
        munmap(memory, length);
        return result;
    }
};

// --------------------------------------------------------------------------------------------------------------------
// the client: views whose drop events are written down

struct Heard {
    std::string log;
    double x = -1.0, y = -1.0;
    std::vector<std::string> files;
    PuglStatus answer = PUGL_SUCCESS;
    std::function<void()> during;
};

static Heard heard;

static PuglStatus onEvent(PuglView*, const PuglEvent* const event)
{
    const char* name = nullptr;
    switch (event->type)
    {
    case PUGL_DRAG_ENTER:  name = "ENTER;";  break;
    case PUGL_DRAG_MOTION: name = "MOTION;"; break;
    case PUGL_DRAG_LEAVE:  name = "LEAVE;";  break;
    case PUGL_DROP:        name = "DROP;";   break;
    default:               return PUGL_SUCCESS;
    }

    heard.log += name;
    heard.x = event->drop.x;
    heard.y = event->drop.y;
    heard.files.clear();
    for (uint32_t i = 0; i < event->drop.numFiles; ++i)
        heard.files.push_back(event->drop.files[i]);

    if (heard.during)
    {
        const std::function<void()> step(heard.during);
        heard.during = nullptr;
        step();
    }

    return heard.answer;
}

static std::string take()
{
    const std::string result(heard.log);
    heard.log.clear();
    return result;
}

static bool pump(PuglWorld* const world, const std::function<bool()>& done, const int ms = 2000)
{
    for (int waited = 0; waited < ms; waited += 5)
    {
        puglUpdate(world, 0.005);
        if (done())
            return true;
    }
    return false;
}

static void settle(PuglWorld* const world, const int ms = 100)
{
    pump(world, [] { return false; }, ms);
}

static PuglView* makeView(PuglWorld* const world, const bool accept)
{
    PuglView* const view = puglNewView(world);
    puglSetMatchingBackendForCurrentBuild(view);
    puglSetSizeHint(view, PUGL_DEFAULT_SIZE, 200, 100);
    puglSetEventFunc(view, onEvent);
    if (puglRealize(view) != PUGL_SUCCESS)
        return nullptr;
    if (accept && puglSetAcceptsFileDrops(view, true) != PUGL_SUCCESS)
        return nullptr;
    return view;
}

static std::string describe(const std::vector<StandIn::Request>& requests)
{
    std::string result;
    for (size_t i = 0; i < requests.size(); ++i)
    {
        const StandIn::Request& r = requests[i];
        switch (r.opcode)
        {
        case 0: result += r.textNull ? "accept(null);" : "accept(" + r.text + ");"; break;
        case 1: result += "receive(" + r.text + ");"; break;
        case 2: result += "destroy;"; break;
        case 3: result += "finish;"; break;
        case 4: result += "set_actions(" + std::to_string(r.words.size() > 0 ? r.words[0] : 0) + ","
                       + std::to_string(r.words.size() > 1 ? r.words[1] : 0) + ");"; break;
        default: result += "?;"; break;
        }
    }
    return result;
}

static bool supply(StandIn& compositor, const uint32_t offer, const char* const list)
{
    const int fd = compositor.takeReceive(offer);
    if (fd < 0)
        return false;
    const ssize_t written = write(fd, list, std::strlen(list));
    close(fd);
    return written == static_cast<ssize_t>(std::strlen(list));
}

static int openDescriptors()
{
    int count = 0;
    if (DIR* const dir = opendir("/proc/self/fd"))
    {
        while (readdir(dir) != nullptr)
            ++count;
        closedir(dir);
    }
    return count;
}

static PuglWorld* openWorld(StandIn& compositor, const PuglWorldType type = PUGL_PROGRAM)
{
    char socket[16];
    std::snprintf(socket, sizeof(socket), "%d", compositor.clientFd);
    setenv("WAYLAND_SOCKET", socket, 1);
   #ifdef DGL_RUNTIME_BACKEND
    return puglNewWorldOnSystem(type, 0, false);
   #else
    return puglNewWorld(type, 0);
   #endif
}

static const char kList[] = "file:///tmp/a.wav\r\nfile:///tmp/b.mid\r\n";
static const uint32_t kCopy = 1, kMove = 2;

// --------------------------------------------------------------------------------------------------------------------

static void testVersion3()
{
    StandIn compositor;
    compositor.dataDeviceVersion = 3;
    compositor.withOutput = true;
    check(compositor.start(), "the stand-in starts");

    PuglWorld* const world = openWorld(compositor);
    check(world != nullptr, "a Wayland world opens on the stand-in");
    if (world == nullptr)
        return compositor.stop();
    check(pump(world, [&] { return compositor.hasDataDevice(); }), "the world gets its data device");

    PuglView* const view = makeView(world, true);
    PuglView* const plain = makeView(world, false);
    check(view != nullptr && plain != nullptr, "two views, one accepting drops");
    check(pump(world, [&] { return compositor.surface(1) != 0; }), "both have surfaces");
    const uint32_t surface = compositor.surface(0), plainSurface = compositor.surface(1);

    // a drag, dropped
    uint32_t offer = compositor.offer({ "text/plain", "text/uri-list" }, kCopy | kMove);
    compositor.enter(10, surface, 12.0, 34.0, offer);
    check(pump(world, [&] { return compositor.requestsOf(offer).size() >= 3; }), "the enter asks for the files");
    check(describe(compositor.requestsOf(offer)) == "set_actions(1,1);accept(null);receive(text/uri-list);",
          "copy is the only action offered, and nothing is accepted before the files are in");
    check(take().empty(), "the view hears nothing before the files are in");
    compositor.action(offer, kCopy);
    check(supply(compositor, offer, kList), "the source writes the list");
    check(pump(world, [&] { return ! heard.log.empty(); }), "the view hears of the drag");
    check(take() == "ENTER;", "as an enter");
    check(heard.x == 12.0 && heard.y == 34.0, "at the enter's position");
    check(heard.files.size() == 2 && heard.files[1] == "/tmp/b.mid", "with the files");
    check(pump(world, [&] { return compositor.requestsOf(offer).size() == 4; }), "the view's answer goes out");
    check(compositor.requestsOf(offer).back().text == "text/uri-list", "accepting text/uri-list");

    compositor.motion(1000, 50.0, 60.0);
    check(pump(world, [&] { return ! heard.log.empty(); }), "a motion reaches the view");
    check(take() == "MOTION;" && heard.x == 50.0, "at its position");
    check(compositor.requestsOf(offer).size() == 4, "an unchanged answer is not repeated");

    compositor.drop();
    compositor.leave();
    check(pump(world, [&] { return compositor.requestsOf(offer).size() == 6; }), "the drop ends the offer");
    check(take() == "DROP;", "the view hears the drop, and no leave");
    check(describe(compositor.requestsOf(offer)) ==
          "set_actions(1,1);accept(null);receive(text/uri-list);accept(text/uri-list);finish;destroy;",
          "a taken drop is finished, then destroyed");

    // the view refuses: nothing accepted, no finish
    heard.answer = PUGL_FAILURE;
    offer = compositor.offer({ "text/uri-list" }, kCopy);
    compositor.enter(11, surface, 5.0, 5.0, offer);
    check(pump(world, [&] { return compositor.requestsOf(offer).size() >= 3; }), "a second drag asks for its files");
    supply(compositor, offer, kList);
    check(pump(world, [&] { return ! heard.log.empty(); }), "the view hears it");
    check(take() == "ENTER;", "and refuses it");
    compositor.leave();
    check(pump(world, [&] { return compositor.requestsOf(offer).size() == 4; }), "its offer ends");
    check(take() == "LEAVE;", "with a leave");
    check(describe(compositor.requestsOf(offer)) == "set_actions(1,1);accept(null);receive(text/uri-list);destroy;",
          "never accepted, never finished");
    heard.answer = PUGL_SUCCESS;

    // a source that can only move is refused without asking for anything
    offer = compositor.offer({ "text/uri-list" }, kMove);
    compositor.enter(12, surface, 5.0, 5.0, offer);
    settle(world);
    compositor.leave();
    check(pump(world, [&] { return compositor.requestsOf(offer).size() == 2; }), "a move-only drag ends");
    check(describe(compositor.requestsOf(offer)) == "accept(null);destroy;", "with no actions, no receive");
    check(take().empty(), "and the view never hears of it");

    // no text/uri-list
    offer = compositor.offer({ "text/plain" }, kCopy);
    compositor.enter(13, surface, 5.0, 5.0, offer);
    settle(world);
    compositor.drop();
    check(pump(world, [&] { return compositor.requestsOf(offer).size() == 2; }), "a drag without files ends at its drop");
    check(describe(compositor.requestsOf(offer)) == "accept(null);destroy;", "refused");
    check(take().empty(), "unheard");

    // the drag leaves while the list is on its way, and another follows at once
    offer = compositor.offer({ "text/uri-list" }, kCopy);
    compositor.enter(14, surface, 5.0, 5.0, offer);
    check(pump(world, [&] { return compositor.requestsOf(offer).size() == 3; }), "a drag that will leave asks for its files");
    const int late = compositor.takeReceive(offer);
    compositor.leave();
    const uint32_t next = compositor.offer({ "text/uri-list" }, kCopy);
    compositor.enter(15, surface, 7.0, 8.0, next);
    check(pump(world, [&] { return compositor.requestsOf(next).size() == 3; }), "the next drag asks for its files");
    if (late >= 0)
    {
        const ssize_t written = write(late, kList, sizeof(kList) - 1);
        (void)written;
        close(late);
    }
    settle(world);
    check(take().empty(), "the drag that left never reaches the view");
    check(describe(compositor.requestsOf(offer)) == "set_actions(1,1);accept(null);receive(text/uri-list);destroy;",
          "and its offer was destroyed at the leave");
    supply(compositor, next, kList);
    check(pump(world, [&] { return ! heard.log.empty(); }), "the next drag reaches the view");
    check(take() == "ENTER;" && heard.x == 7.0, "at its own position");

    // the source dies halfway through its list: the compositor ends the drag
    compositor.leave();
    pump(world, [&] { return ! heard.log.empty(); });
    take();
    offer = compositor.offer({ "text/uri-list" }, kCopy);
    compositor.enter(16, surface, 5.0, 5.0, offer);
    check(pump(world, [&] { return compositor.requestsOf(offer).size() == 3; }), "a drag whose source dies asks for its files");
    const int half = compositor.takeReceive(offer);
    if (half >= 0)
    {
        const ssize_t written = write(half, "file:///tmp/half", 16);
        (void)written;
    }
    compositor.leave();
    check(pump(world, [&] { return compositor.requestsOf(offer).size() == 4; }), "its offer ends");
    check(take().empty(), "and its half list never reaches the view");
    if (half >= 0)
        close(half);

    // a view that does not accept drops gets what every view got before
    offer = compositor.offer({ "text/uri-list" }, kCopy);
    compositor.enter(17, plainSurface, 5.0, 5.0, offer);
    settle(world);
    compositor.leave();
    check(pump(world, [&] { return compositor.requestsOf(offer).size() == 2; }), "a drag over a plain view ends");
    check(describe(compositor.requestsOf(offer)) == "accept(null);destroy;", "declined as before");

    // the view goes away mid-drag: nothing more reaches it, and the offer is still destroyed at the leave
    PuglView* const doomed = makeView(world, true);
    check(pump(world, [&] { return compositor.surface(2) != 0; }), "a third view");
    offer = compositor.offer({ "text/uri-list" }, kCopy);
    compositor.enter(18, compositor.surface(2), 5.0, 5.0, offer);
    check(pump(world, [&] { return compositor.requestsOf(offer).size() == 3; }), "it asks for the files");
    supply(compositor, offer, kList);
    check(pump(world, [&] { return ! heard.log.empty(); }), "and hears the enter");
    take();
    puglFreeView(doomed);
    check(pump(world, [&] { return compositor.requestsOf(offer).size() == 5; }), "its accept is taken back");
    check(compositor.requestsOf(offer).back().textNull, "with a NULL accept");
    compositor.motion(2000, 9.0, 9.0);
    compositor.drop();
    compositor.leave();
    check(pump(world, [&] { return compositor.requestsOf(offer).size() == 6; }), "the drag over the gone view ends");
    check(compositor.requestsOf(offer).back().opcode == 2, "with its offer destroyed and nothing finished");
    check(take().empty(), "and nothing reached the freed view");

    // the view deletes itself inside its drop: the drop is still finished
    PuglView* selfish = makeView(world, true);
    check(pump(world, [&] { return compositor.surface(3) != 0; }), "a fourth view");
    offer = compositor.offer({ "text/uri-list" }, kCopy);
    compositor.enter(19, compositor.surface(3), 5.0, 5.0, offer);
    check(pump(world, [&] { return compositor.requestsOf(offer).size() == 3; }), "it asks for the files");
    compositor.action(offer, kCopy);
    supply(compositor, offer, kList);
    check(pump(world, [&] { return compositor.requestsOf(offer).size() == 4; }), "and accepts them");
    take();
    heard.during = [&selfish] { puglFreeView(selfish); selfish = nullptr; };
    compositor.drop();
    check(pump(world, [&] { return compositor.requestsOf(offer).size() >= 6; }), "the drop ends");
    check(selfish == nullptr, "with the view gone");
    check(describe(compositor.requestsOf(offer)).find("finish;destroy;") != std::string::npos,
          "and still finished with the view's answer");
    compositor.leave();
    take();

    // A view that deletes itself inside the last callback of a drop it does not take: the offer is still
    // destroyed, and never finished. First inside the enter of a drop the compositor sent before the files.
    PuglView* doomedEarly = makeView(world, true);
    check(pump(world, [&] { return compositor.surface(4) != 0; }), "a fifth view");
    offer = compositor.offer({ "text/uri-list" }, kCopy);
    compositor.enter(23, compositor.surface(4), 5.0, 5.0, offer);
    check(pump(world, [&] { return compositor.requestsOf(offer).size() == 3; }), "a drop that will come early asks for its files");
    compositor.drop();
    settle(world, 50);
    heard.during = [&doomedEarly] { puglFreeView(doomedEarly); doomedEarly = nullptr; };
    supply(compositor, offer, kList);
    check(pump(world, [&] { return compositor.requestsOf(offer).size() == 4; }), "the held drop ends");
    check(doomedEarly == nullptr && take() == "ENTER;", "with the view gone inside its enter");
    check(describe(compositor.requestsOf(offer)) == "set_actions(1,1);accept(null);receive(text/uri-list);destroy;",
          "destroying the offer, unfinished");
    compositor.leave();

    // then inside the leave of a drop where the view refused
    PuglView* doomedLate = makeView(world, true);
    check(pump(world, [&] { return compositor.surface(5) != 0; }), "a sixth view");
    heard.answer = PUGL_FAILURE;
    offer = compositor.offer({ "text/uri-list" }, kCopy);
    compositor.enter(24, compositor.surface(5), 5.0, 5.0, offer);
    check(pump(world, [&] { return compositor.requestsOf(offer).size() == 3; }), "a drop that will be refused asks for its files");
    supply(compositor, offer, kList);
    check(pump(world, [&] { return take() == "ENTER;"; }), "and is refused at its enter");
    heard.answer = PUGL_SUCCESS;
    heard.during = [&doomedLate] { puglFreeView(doomedLate); doomedLate = nullptr; };
    compositor.drop();
    check(pump(world, [&] { return compositor.requestsOf(offer).size() == 4; }), "the refused drop ends");
    check(doomedLate == nullptr && take() == "LEAVE;", "with the view gone inside its leave");
    check(describe(compositor.requestsOf(offer)) == "set_actions(1,1);accept(null);receive(text/uri-list);destroy;",
          "destroying that offer, unfinished too");
    compositor.leave();

    // the output's scale: positions are in buffer pixels, as the pointer's are
    compositor.enterOutput(surface);
    settle(world);
    offer = compositor.offer({ "text/uri-list" }, kCopy);
    compositor.enter(20, surface, 10.0, 20.0, offer);
    check(pump(world, [&] { return compositor.requestsOf(offer).size() == 3; }), "a drag on a scaled view asks for its files");
    supply(compositor, offer, kList);
    check(pump(world, [&] { return ! heard.log.empty(); }), "and is heard");
    check(take() == "ENTER;" && heard.x == 20.0 && heard.y == 40.0, "at twice the surface position");
    compositor.leave();
    pump(world, [&] { return ! heard.log.empty(); });
    take();

    // opting out mid-drag
    offer = compositor.offer({ "text/uri-list" }, kCopy);
    compositor.enter(21, surface, 1.0, 1.0, offer);
    check(pump(world, [&] { return compositor.requestsOf(offer).size() == 3; }), "a last drag asks for its files");
    supply(compositor, offer, kList);
    check(pump(world, [&] { return compositor.requestsOf(offer).size() == 4; }), "and is accepted");
    take();
    puglSetAcceptsFileDrops(view, false);
    check(take() == "LEAVE;", "opting out ends it for the view with a leave");
    check(pump(world, [&] { return compositor.requestsOf(offer).size() == 5; }), "and takes the accept back");
    check(compositor.requestsOf(offer).back().textNull, "with a NULL accept");
    compositor.leave();
    check(pump(world, [&] { return compositor.requestsOf(offer).size() == 6; }), "the offer is destroyed at the leave");

    // A view turns drops off from outside any callback, and its leave runs a nested event loop, as
    // getClipboard does, during which the drag moves on to another view: that drag must survive the opt-out.
    check(puglSetAcceptsFileDrops(view, true) == PUGL_SUCCESS, "opting in again");
    PuglView* const other = makeView(world, true);
    check(other != nullptr && pump(world, [&] { return compositor.surface(6) != 0; }), "a view for the drag to move on to");
    offer = compositor.offer({ "text/uri-list" }, kCopy);
    compositor.enter(25, surface, 1.0, 1.0, offer);
    check(pump(world, [&] { return compositor.requestsOf(offer).size() == 3; }), "a drag that will move on asks for its files");
    supply(compositor, offer, kList);
    check(pump(world, [&] { return take() == "ENTER;"; }), "and reaches the first view");
    uint32_t moved = 0;
    heard.during = [&] {
        compositor.leave();
        moved = compositor.offer({ "text/uri-list" }, kCopy);
        compositor.enter(26, compositor.surface(6), 2.0, 2.0, moved);
        settle(world, 150);
    };
    puglSetAcceptsFileDrops(view, false);
    check(take() == "LEAVE;", "opting out ends the drag for the first view with a leave");
    check(pump(world, [&] { return compositor.requestsOf(moved).size() >= 3; }), "the drag that moved on asks for its files");
    supply(compositor, moved, kList);
    check(pump(world, [&] { return heard.log.find("ENTER;") != std::string::npos; }),
          "and reaches the other view, the opt-out notwithstanding");
    take();
    compositor.leave();
    pump(world, [&] { return ! heard.log.empty(); });
    take();
    puglFreeView(other);

    // a drag left in flight when the world goes is cleaned up with it
    offer = compositor.offer({ "text/uri-list" }, kCopy);
    check(puglSetAcceptsFileDrops(view, true) == PUGL_SUCCESS, "opting in again");
    compositor.enter(22, surface, 1.0, 1.0, offer);
    check(pump(world, [&] { return compositor.requestsOf(offer).size() == 3; }), "a drag in flight at teardown");

    puglFreeView(view);
    puglFreeView(plain);
    puglFreeWorld(world);
    compositor.stop();
}

static void testVersion1()
{
    StandIn compositor;
    compositor.dataDeviceVersion = 1;
    check(compositor.start(), "the stand-in starts again");

    PuglWorld* const world = openWorld(compositor);
    check(world != nullptr, "a Wayland world opens on a version 1 data device");
    if (world == nullptr)
        return compositor.stop();
    check(pump(world, [&] { return compositor.hasDataDevice(); }), "with its data device");

    PuglView* const view = makeView(world, true);
    check(view != nullptr && pump(world, [&] { return compositor.surface(0) != 0; }), "a view that accepts drops");

    const uint32_t offer = compositor.offer({ "text/uri-list" }, 0);
    compositor.enter(30, compositor.surface(0), 3.0, 4.0, offer);
    check(pump(world, [&] { return compositor.requestsOf(offer).size() == 2; }), "the enter asks for the files");
    check(describe(compositor.requestsOf(offer)) == "accept(null);receive(text/uri-list);",
          "below version 3 there are no actions to set");
    supply(compositor, offer, kList);
    check(pump(world, [&] { return compositor.requestsOf(offer).size() == 3; }), "the view accepts");
    take();
    compositor.drop();
    check(pump(world, [&] { return compositor.requestsOf(offer).size() == 4; }), "the drop ends the offer");
    check(take() == "DROP;", "the view hears the drop");
    check(describe(compositor.requestsOf(offer)) == "accept(null);receive(text/uri-list);accept(text/uri-list);destroy;",
          "and below version 3 there is no finish, only the destroy");

    puglFreeView(view);
    puglFreeWorld(world);
    compositor.stop();
}

static size_t activationCount(StandIn& compositor)
{
    size_t count = 0;
    for (const StandIn::Request& request : compositor.requestsOf(compositor.activationObject()))
        if (request.opcode == 2)
            ++count;
    return count;
}

static void testActivation()
{
    StandIn compositor;
    compositor.withActivation = true;
    compositor.withInput = true;
    check(compositor.start(), "activation compositor starts");
    setenv("XDG_ACTIVATION_TOKEN", "launcher-token", 1);
    PuglWorld* const world = openWorld(compositor);
    check(world != nullptr, "activation world opens");
    if (!world)
        return compositor.stop();
    check(getenv("XDG_ACTIVATION_TOKEN") == nullptr, "launcher token is removed from the environment immediately");

    PuglView* const source = makeView(world, false);
    PuglView* const target = makeView(world, false);
    check(source && target, "activation views exist");
    if (!source || !target)
    {
        if (source) puglFreeView(source);
        if (target) puglFreeView(target);
        puglFreeWorld(world);
        return compositor.stop();
    }
    settle(world);
    check(activationCount(compositor) == 0, "realize does not consume the launcher token");
    puglShow(source, PUGL_SHOW_PASSIVE);
    puglWaylandUpdateWithoutExposures(world);
    check(activationCount(compositor) == 0, "launcher activation waits for the first presentation");
    check(pump(world, [&] { return activationCount(compositor) == 1; }), "first shown window uses launcher token");
    const std::vector<StandIn::Request> launched = compositor.requestsOf(compositor.activationObject());
    check(!launched.empty() && launched.back().text == "launcher-token"
          && launched.back().words == std::vector<uint32_t>{compositor.surface(0)}, "launcher token activates the shown surface");
    check(compositor.token(0) == 0, "launcher token is used directly without requesting another");
    check(!puglHasFocus(source), "activation does not invent keyboard focus");
    puglShow(target, PUGL_SHOW_PASSIVE);
    puglHide(source);
    puglShow(source, PUGL_SHOW_PASSIVE);
    settle(world);
    check(activationCount(compositor) == 1, "launcher token is not reused by another window or a remap");

    compositor.keyboardEnter(30, compositor.surface(0));
    check(pump(world, [&] { return puglHasFocus(source); }), "keyboard enter is the authority for focus");
    compositor.keyboardKey(40);
    compositor.keyboardModifiers(99);
    settle(world);
    check(puglGrabFocus(target) == PUGL_SUCCESS, "focus request queues asynchronously");
    check(pump(world, [&] { return compositor.token(0) != 0; }), "focus request creates a token object");
    const uint32_t token = compositor.token(0);
    if (token)
    {
        check(pump(world, [&] { return compositor.requestsOf(token).size() >= 3; }), "token parameters and commit arrive");
        const std::vector<StandIn::Request> requests = compositor.requestsOf(token);
        check(requests.size() == 3 && requests[0].opcode == 0
              && requests[0].words == std::vector<uint32_t>{40, compositor.seatObject()}
              && requests[1].opcode == 2 && requests[1].words == std::vector<uint32_t>{compositor.surface(0)}
              && requests[2].opcode == 3, "token binds the input serial and source surface before commit");
        check(activationCount(compositor) == 1, "request cannot activate before token completion");
        check(puglGrabFocus(target) == PUGL_SUCCESS, "duplicate pending focus request is coalesced");
        settle(world);
        check(compositor.token(1) == 0, "coalescing does not allocate another token");
        compositor.tokenDone(token, "focus-token");
        check(pump(world, [&] { return activationCount(compositor) == 2; }), "done activates the target");
        const std::vector<StandIn::Request> activated = compositor.requestsOf(compositor.activationObject());
        check(activated.back().text == "focus-token"
              && activated.back().words == std::vector<uint32_t>{compositor.surface(1)}, "target differs from the requesting source");
        check(pump(world, [&] { return compositor.requestsOf(token).size() == 4; })
              && compositor.requestsOf(token).back().opcode == 4, "completed token object is destroyed");
        check(puglHasFocus(source) && !puglHasFocus(target), "completion still does not change keyboard focus");
    }

    compositor.pointerClick(50, compositor.surface(0));
    settle(world);
    puglGrabFocus(target);
    check(pump(world, [&] { return compositor.token(1) != 0; }), "later request gets a fresh token");
    const uint32_t hiddenToken = compositor.token(1);
    if (hiddenToken)
    {
        settle(world);
        const std::vector<StandIn::Request> requests = compositor.requestsOf(hiddenToken);
        check(!requests.empty() && requests[0].words == std::vector<uint32_t>{50, compositor.seatObject()},
              "pointer click serial survives a later pointer leave");
        puglHide(target);
        check(pump(world, [&] {
            const auto requests = compositor.requestsOf(hiddenToken);
            return !requests.empty() && requests.back().opcode == 4;
        }), "hide destroys pending token");
        compositor.tokenDone(hiddenToken, "too-late-hidden");
        settle(world);
        check(activationCount(compositor) == 2, "late completion cannot activate a hidden view");
    }
    puglShow(target, PUGL_SHOW_RAISE);
    check(pump(world, [&] { return compositor.token(2) != 0; }), "show raise requests activation");
    const uint32_t destroyedToken = compositor.token(2);
    puglFreeView(target);
    if (destroyedToken)
    {
        check(pump(world, [&] {
            const auto requests = compositor.requestsOf(destroyedToken);
            return !requests.empty() && requests.back().opcode == 4;
        }), "destruction cancels pending activation");
        compositor.tokenDone(destroyedToken, "too-late-destroyed");
        settle(world);
        check(activationCount(compositor) == 2, "late completion cannot use a destroyed view");
    }
    puglGrabFocus(source);
    check(pump(world, [&] { return compositor.token(3) != 0; }), "source can have a pending request at destruction");
    puglFreeView(source);

    PuglView* const fresh = makeView(world, false);
    check(fresh != nullptr, "view opens after the activation source was destroyed");
    if (fresh)
    {
        puglWaylandSetAppId(fresh, "org.dusk.ActivationTest");
        puglShow(fresh, PUGL_SHOW_FORCE_RAISE);
        for (int i = 0; i < 3; ++i)
            puglWaylandUpdateWithoutExposures(world);
        const uint32_t earlyToken = compositor.token(4);
        check(earlyToken != 0, "force raise requests a token before presentation");
        if (earlyToken)
        {
            const std::vector<StandIn::Request> requests = compositor.requestsOf(earlyToken);
            check(requests.size() == 2 && requests[0].opcode == 1
                  && requests[0].text == "org.dusk.ActivationTest" && requests[1].opcode == 3,
                  "destroyed source is forgotten and target app id precedes commit");
            compositor.tokenDone(earlyToken, "ready-before-present");
            for (int i = 0; i < 3; ++i)
                puglWaylandUpdateWithoutExposures(world);
            check(activationCount(compositor) == 2, "completed token waits for presentation");
            puglHide(fresh);
            puglShow(fresh, PUGL_SHOW_PASSIVE);
            settle(world);
            check(activationCount(compositor) == 2, "hide also discards a completed but unused token");
        }
        puglGrabFocus(fresh);
        check(pump(world, [&] { return compositor.token(5) != 0; }), "discarded grant does not block the next request");
        const uint32_t emptyToken = compositor.token(5);
        if (emptyToken)
        {
            compositor.tokenDone(emptyToken, "");
            settle(world);
            check(activationCount(compositor) == 2, "an empty grant cannot activate a window");
            const auto requests = compositor.requestsOf(emptyToken);
            check(!requests.empty() && requests.back().opcode == 4, "empty grant still releases its token object");
        }
        puglGrabFocus(fresh);
        check(pump(world, [&] { return compositor.token(6) != 0; }), "request can remain pending at teardown");
        puglFreeView(fresh);
    }
    puglFreeWorld(world);
    compositor.stop();
    unsetenv("XDG_ACTIVATION_TOKEN");
}

static void testIncomingActivation()
{
    StandIn compositor;
    compositor.withActivation = true;
    check(compositor.start(), "handoff compositor starts");
    PuglWorld* const world = openWorld(compositor);
    check(world != nullptr, "handoff world opens");
    if (!world)
        return compositor.stop();
    PuglView* const view = makeView(world, false);
    check(view != nullptr, "handoff view exists");
    if (view)
    {
        check(puglWaylandActivate(view, "hidden") == PUGL_FAILURE, "handoff requires a shown window");
        puglShow(view, PUGL_SHOW_PASSIVE);
        char incoming[] = "incoming-token";
        check(puglWaylandActivate(view, incoming) == PUGL_SUCCESS, "incoming token is accepted before presentation");
        incoming[0] = 'X';
        puglWaylandUpdateWithoutExposures(world);
        check(activationCount(compositor) == 0, "incoming token also waits for first presentation");
        check(pump(world, [&] { return activationCount(compositor) == 1; }), "presentation consumes incoming token");
        const auto received = compositor.requestsOf(compositor.activationObject());
        check(!received.empty() && received.back().text == "incoming-token"
              && received.back().words == std::vector<uint32_t>{compositor.surface(0)},
              "handoff copies the token and addresses this window");
        check(compositor.token(0) == 0 && !puglHasFocus(view), "handoff requests no replacement and invents no focus");

        puglGrabFocus(view);
        check(pump(world, [&] { return compositor.token(0) != 0; }), "ordinary focus request can be pending");
        const uint32_t pending = compositor.token(0);
        check(puglWaylandActivate(view, nullptr) == PUGL_BAD_PARAMETER
              && puglWaylandActivate(view, "") == PUGL_BAD_PARAMETER, "empty handoff is rejected");
        check(puglWaylandActivate(view, "fresh-token") == PUGL_SUCCESS, "fresh handoff supersedes pending request");
        check(pump(world, [&] { return activationCount(compositor) == 2; }), "fresh token activates once");
        if (pending)
        {
            check(pump(world, [&] {
                const auto requests = compositor.requestsOf(pending);
                return !requests.empty() && requests.back().opcode == 4;
            }), "superseded request is destroyed");
            compositor.tokenDone(pending, "stale-token");
            settle(world);
            check(activationCount(compositor) == 2, "late superseded grant cannot activate again");
        }
        puglHide(view);
        puglShow(view, PUGL_SHOW_PASSIVE);
        check(puglWaylandActivate(view, "discarded-token") == PUGL_SUCCESS, "remapped window accepts a new grant");
        puglHide(view);
        puglShow(view, PUGL_SHOW_PASSIVE);
        settle(world);
        check(activationCount(compositor) == 2, "hide discards an unused incoming grant");
        puglFreeView(view);
    }
    puglFreeWorld(world);
    compositor.stop();
}

static void testActivationAvailability(const bool module)
{
    StandIn compositor;
    compositor.withActivation = module;
    check(compositor.start(), "activation fallback compositor starts");
    setenv("XDG_ACTIVATION_TOKEN", "host-token", 1);
    PuglWorld* const world = openWorld(compositor, module ? PUGL_MODULE : PUGL_PROGRAM);
    check(world != nullptr, "fallback world opens");
    if (!world)
        return compositor.stop();
    const char* const token = getenv("XDG_ACTIVATION_TOKEN");
    check(module ? token && std::strcmp(token, "host-token") == 0 : token == nullptr,
          "only program worlds consume environment tokens");
    PuglView* const view = makeView(world, false);
    check(view != nullptr, "fallback view exists");
    if (view)
    {
        puglShow(view, PUGL_SHOW_PASSIVE);
        settle(world);
        check(activationCount(compositor) == 0, "no launcher activation without protocol or from a module");
        if (!module)
        {
            check(puglGrabFocus(view) == PUGL_UNSUPPORTED, "missing protocol preserves unsupported focus result");
            check(puglWaylandActivate(view, "incoming-token") == PUGL_UNSUPPORTED,
                  "incoming token needs compositor activation support");
        }
        else
        {
            check(puglUnrealize(view) == PUGL_SUCCESS && puglRealize(view) == PUGL_SUCCESS,
                  "a previously shown view can be re-created");
            check(puglGrabFocus(view) == PUGL_FAILURE, "a re-created window must be shown before activation");
        }
        puglFreeView(view);
    }
    puglFreeWorld(world);
    compositor.stop();
    unsetenv("XDG_ACTIVATION_TOKEN");
}

// --------------------------------------------------------------------------------------------------------------------
// window icons

static std::vector<uchar> iconPixels(const uint size, const uchar red)
{
    std::vector<uchar> pixels(size * size * 4);
    for (uint i = 0; i < size * size; ++i)
    {
        pixels[i * 4 + 0] = red;
        pixels[i * 4 + 1] = static_cast<uchar>(i % size);
        pixels[i * 4 + 2] = static_cast<uchar>(i / size);
        pixels[i * 4 + 3] = static_cast<uchar>(i % 256);
    }
    return pixels;
}

static bool isPicture(const StandIn::Picture& found, const uint size, const std::vector<uchar>& pixels)
{
    if (found.width != static_cast<int>(size) || found.height != static_cast<int>(size)
        || found.pixels.size() * 4 != pixels.size())
        return false;
    for (uint i = 0; i < size * size; ++i)
    {
        const double alpha = pixels[i * 4 + 3];
        const uint32_t expected = static_cast<uint32_t>(alpha) << 24
                                | static_cast<uint32_t>(std::lround(pixels[i * 4 + 0] * alpha / 255.0)) << 16
                                | static_cast<uint32_t>(std::lround(pixels[i * 4 + 1] * alpha / 255.0)) << 8
                                | static_cast<uint32_t>(std::lround(pixels[i * 4 + 2] * alpha / 255.0));
        if (found.pixels[i] != expected)
            return false;
    }
    return true;
}

// The end of a frame, as in a backend that draws. The stub backend in this test commits nothing.
static void commitFrame(PuglView* const view)
{
   #ifdef DGL_RUNTIME_BACKEND
    pugl_wl::puglWaylandApplyGeometry(asWayland(view));
   #else
    puglWaylandApplyGeometry(view);
   #endif
    wl_surface_commit(reinterpret_cast<wl_surface*>(puglGetNativeView(view)));
}

static void testIcon()
{
    StandIn compositor;
    compositor.withIcons = true;
    check(compositor.start(), "the stand-in with icons starts");

    PuglWorld* const world = openWorld(compositor);
    check(world != nullptr, "a world opens on it");
    if (world == nullptr)
        return compositor.stop();

    PuglView* const view = makeView(world, false);
    PuglView* const other = makeView(world, false);
    check(view != nullptr && other != nullptr, "two views");
    check(pump(world, [&] { return compositor.surface(1) != 0; }), "both have surfaces");
    const uint32_t surface = compositor.surface(0), otherSurface = compositor.surface(1);

    const std::vector<uchar> small(iconPixels(16, 200)), large(iconPixels(40, 90));
    const WindowIcon sizes[] = { { 16, 16, small.data() }, { 40, 40, large.data() } };

    // before the window is shown
    check(puglSetIcon(view, sizes, 2) == PUGL_SUCCESS, "a window takes an icon before it is shown");
    puglShow(view, PUGL_SHOW_PASSIVE);
    puglShow(other, PUGL_SHOW_PASSIVE);
    settle(world);
    check(compositor.iconOf(surface).empty(), "which waits for the first frame");
    commitFrame(view);
    commitFrame(other);
    check(pump(world, [&] { return compositor.iconOf(surface).size() == 2; }), "and is shown with both sizes");
    std::vector<StandIn::Picture> shown(compositor.iconOf(surface));
    check(shown.size() == 2 && isPicture(shown[0], 16, small) && isPicture(shown[1], 40, large),
          "with the colours multiplied by alpha");
    check(compositor.iconOf(otherSurface).empty(), "the other window has none");
    settle(world);

    // a window that draws nothing new shows a changed icon all the same
    check(puglSetIcon(view, sizes + 1, 1) == PUGL_SUCCESS, "the icon changes while the window is open");
    check(pump(world, [&] { return compositor.iconOf(surface).size() == 1; }), "without waiting for the next frame");
    shown = compositor.iconOf(surface);
    check(shown.size() == 1 && isPicture(shown[0], 40, large), "to the size it was given");

    // but while the window has a new size, that and the icon wait for the frame that is drawn in it
    check(puglSetSizeHint(view, PUGL_CURRENT_SIZE, 300, 150) == PUGL_SUCCESS, "the window gets another size");
    check(puglSetIcon(view, sizes, 2) == PUGL_SUCCESS, "and another icon");
    settle(world);
    check(compositor.iconOf(surface).size() == 1, "which does not show the size too early");
    commitFrame(view);
    check(pump(world, [&] { return compositor.iconOf(surface).size() == 2; }), "but comes with it");
    settle(world);

    // the icon has to be set again on a window that was hidden
    puglHide(view);
    check(pump(world, [&] { return compositor.iconOf(surface).empty(); }), "a hidden window loses its icon");
    puglShow(view, PUGL_SHOW_PASSIVE);
    check(pump(world, [&] { return compositor.iconOf(surface).size() == 2; }), "and has it back when it is shown again");

    settle(world);
    commitFrame(view);

    check(puglSetIcon(view, nullptr, 0) == PUGL_SUCCESS, "no sizes take the icon away");
    check(pump(world, [&] { return compositor.iconOf(surface).empty(); }), "at once");
    check(pump(world, [&] { return compositor.iconObjects() == 0; }), "and nothing of it is left");

    check(puglSetIcon(view, sizes, 2) == PUGL_SUCCESS && puglSetIcon(other, sizes, 1) == PUGL_SUCCESS,
          "both windows take an icon");
    settle(world);
    check(compositor.iconObjects() == 5, "each has its own");
    puglFreeView(view);
    check(pump(world, [&] { return compositor.iconObjects() == 2; }), "which goes with the window");
    puglFreeView(other);
    check(pump(world, [&] { return compositor.iconObjects() == 0; }), "every time");
    check(compositor.iconError().empty(), compositor.iconError().c_str());

    puglFreeWorld(world);
    compositor.stop();
}

static void testIconAvailability()
{
    StandIn compositor;
    check(compositor.start(), "the stand-in without icons starts");
    PuglWorld* const world = openWorld(compositor);
    check(world != nullptr, "a world opens on it");
    if (world == nullptr)
        return compositor.stop();

    PuglView* const view = makeView(world, false);
    const std::vector<uchar> pixels(iconPixels(16, 1));
    const WindowIcon size = { 16, 16, pixels.data() };
    check(puglSetIcon(view, &size, 1) == PUGL_UNSUPPORTED && puglSetIcon(view, nullptr, 0) == PUGL_UNSUPPORTED,
          "a compositor without the protocol shows no window icons");
    puglFreeView(view);
    puglFreeWorld(world);
    compositor.stop();
}

int main()
{
    // the stand-in writes into pipes whose reader may have gone
    std::signal(SIGPIPE, SIG_IGN);
    unsetenv("WAYLAND_DISPLAY");

    const int before = openDescriptors();

    testVersion3();
    testVersion1();
    testActivation();
    testIncomingActivation();
    testActivationAvailability(false);
    testActivationAvailability(true);
    testIcon();
    testIconAvailability();

    check(openDescriptors() == before, "no descriptor is left open");

    if (failures != 0)
    {
        d_stderr2("WaylandDrop: %d checks failed", failures);
        return 1;
    }

    d_stdout("WaylandDrop: all checks passed");
    return 0;
}
