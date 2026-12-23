// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

// A session bus of the test's own, and the file dialog of a portal on it, which answers without a user

#ifndef DAF_TEST_STAND_IN_PORTAL_HPP
#define DAF_TEST_STAND_IN_PORTAL_HPP

#include <dbus/dbus.h>
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Its configuration names no service directories, so nothing on it can be activated, the desktop's own
// portal included.
class PrivateSessionBus
{
public:
    std::string address;

    ~PrivateSessionBus()
    {
        if (pid <= 0)
            return;
        close(testRuns);
        waitpid(pid, nullptr, 0);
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
            removeFolder();
            return false;
        }

        int fds[2], test[2];
        if (pipe(fds) != 0 || pipe2(test, O_CLOEXEC) != 0)
        {
            removeFolder();
            return false;
        }

        pid = fork();
        if (pid < 0)
        {
            for (const int fd : { fds[0], fds[1], test[0], test[1] })
                close(fd);
            removeFolder();
            return false;
        }
        if (pid == 0)
        {
            close(fds[0]);
            close(test[1]);
            const pid_t daemon = fork();
            if (daemon == 0)
            {
                const std::string configArg = "--config-file=" + config;
                const std::string addressArg = "--print-address=" + std::to_string(fds[1]);
                execlp("dbus-daemon", "dbus-daemon", "--nofork", "--nopidfile", configArg.c_str(), addressArg.c_str(),
                       static_cast<char*>(nullptr));
                _exit(127);
            }
            close(fds[1]);

            // The bus goes with the test, however the test ends, which closes the other end of this pipe.
            // SELinux makes the system forget a PR_SET_PDEATHSIG when it starts the daemon.
            char nothing;
            while (read(test[0], &nothing, 1) < 0 && errno == EINTR) {}
            if (daemon > 0)
            {
                kill(daemon, SIGTERM);
                waitpid(daemon, nullptr, 0);
            }
            removeFolder();
            _exit(0);
        }
        close(fds[1]);
        close(test[0]);
        testRuns = test[1];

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
    pid_t pid = -1; // of the process that ends the bus
    int testRuns = -1;
    std::string dir;

    void removeFolder() const
    {
        if (DIR* const entries = opendir(dir.c_str()))
        {
            while (const dirent* const entry = readdir(entries))
                if (std::strcmp(entry->d_name, ".") != 0 && std::strcmp(entry->d_name, "..") != 0)
                    unlink((dir + "/" + entry->d_name).c_str());
            closedir(entries);
        }
        rmdir(dir.c_str());
    }
};

static const char kOtherDialogUri[] = "file:///daf%20another%20dialog.txt";

// The FileChooser of a portal as xdg-desktop-portal has it: the request is named after the caller and the
// handle_token it passed, the call's reply returns that path, and a Response on it, sent to the caller alone, has
// the choice.
//
// The reply, a Response for another request, which picks kOtherDialogUri, and this request's Response all go out
// back to back, so the dialog reads them together. It has to take its own Response, behind the other two.
class StandInFileChooser
{
public:
    struct Request {
        std::string method, parentWindow, title;
        std::map<std::string, std::string> options; // each value written out, see describe()
    };

    struct Answer {
        std::vector<std::string> uris; // none if the user cancels
        int filter;                    // which of the request's filters the user picks, or -1
    };

    // Before start(): what the portal says about itself, zero for a portal without a file dialog
    dbus_uint32_t version = 4;
    bool refuses = false;

    // Answers have "*.wav" for "*.[wW][aA][vV]", as those of KDE's portal do.
    std::atomic<bool> plainPatterns{false};

    ~StandInFileChooser()
    {
        if (connection == nullptr)
            return;
        stopping = true;
        worker.join();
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
        worker = std::thread([this] {
            while (! stopping)
                serve();
        });
        return owned;
    }

    // What the user does in the next dialog. A dialog without an answer stays open.
    void answer(const Answer& answer)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        answers.push_back(answer);
    }

    std::vector<Request> takeRequests()
    {
        const std::lock_guard<std::mutex> lock(mutex);
        std::vector<Request> taken;
        taken.swap(requests);
        return taken;
    }

private:
    DBusConnection* connection = nullptr;
    std::thread worker;
    std::atomic<bool> stopping{false};
    std::mutex mutex;
    std::vector<Request> requests;
    std::vector<Answer> answers;

    void serve()
    {
        dbus_connection_read_write(connection, 20);

        while (DBusMessage* const message = dbus_connection_pop_message(connection))
        {
            const char* const chooser = "org.freedesktop.portal.FileChooser";
            if (dbus_message_is_method_call(message, DBUS_INTERFACE_PROPERTIES, "Get"))
                sendVersion(message);
            else if (dbus_message_is_method_call(message, chooser, "OpenFile")
                     || dbus_message_is_method_call(message, chooser, "SaveFile"))
                respond(message);
            dbus_message_unref(message);
        }

        dbus_connection_flush(connection);
    }

    void send(DBusMessage* const message)
    {
        dbus_connection_send(connection, message, nullptr);
        dbus_message_unref(message);
    }

    void sendVersion(DBusMessage* const call)
    {
        if (version == 0)
            return send(dbus_message_new_error(call, DBUS_ERROR_INVALID_ARGS, "No such interface"));

        DBusMessage* const reply = dbus_message_new_method_return(call);
        DBusMessageIter args, value;
        dbus_message_iter_init_append(reply, &args);
        dbus_message_iter_open_container(&args, DBUS_TYPE_VARIANT, "u", &value);
        dbus_message_iter_append_basic(&value, DBUS_TYPE_UINT32, &version);
        dbus_message_iter_close_container(&args, &value);
        send(reply);
    }

    // Text in quotes, a path in bytes the same after a b, lists in brackets and structures in parentheses
    static std::string describe(DBusMessageIter& iter)
    {
        const int type = dbus_message_iter_get_arg_type(&iter);
        DBusBasicValue value;
        if (type == DBUS_TYPE_STRING)
        {
            dbus_message_iter_get_basic(&iter, &value);
            return "'" + std::string(value.str) + "'";
        }
        if (type == DBUS_TYPE_BOOLEAN)
        {
            dbus_message_iter_get_basic(&iter, &value);
            return value.bool_val ? "true" : "false";
        }
        if (type == DBUS_TYPE_UINT32)
        {
            dbus_message_iter_get_basic(&iter, &value);
            return std::to_string(value.u32);
        }

        DBusMessageIter item;
        dbus_message_iter_recurse(&iter, &item);
        if (type == DBUS_TYPE_ARRAY && dbus_message_iter_get_arg_type(&item) == DBUS_TYPE_BYTE)
        {
            const char* bytes = nullptr;
            int length = 0;
            dbus_message_iter_get_fixed_array(&item, &bytes, &length);
            return length > 0 && bytes[length - 1] == '\0' ? "b'" + std::string(bytes) + "'" : "unterminated";
        }

        std::string items;
        for (; dbus_message_iter_get_arg_type(&item) != DBUS_TYPE_INVALID; dbus_message_iter_next(&item))
            items += (items.empty() ? "" : ", ") + describe(item);
        return type == DBUS_TYPE_ARRAY ? "[" + items + "]" : "(" + items + ")";
    }

    static std::string toPlainPattern(const std::string& glob)
    {
        if (glob.compare(0, 2, "*.") != 0)
            return glob;
        std::string plain;
        for (size_t i = 0; i < glob.size(); ++i)
        {
            const bool either = glob[i] == '[';
            plain += glob[either ? i + 1 : i];
            if (either)
                i = glob.find(']', i);
        }
        return plain;
    }

    void copy(DBusMessageIter& from, DBusMessageIter& to) const
    {
        const int type = dbus_message_iter_get_arg_type(&from);
        if (dbus_type_is_basic(type))
        {
            DBusBasicValue value;
            dbus_message_iter_get_basic(&from, &value);
            const std::string plain = plainPatterns && type == DBUS_TYPE_STRING ? toPlainPattern(value.str) : "";
            const char* const text = plain.c_str();
            dbus_message_iter_append_basic(&to, type, plain.empty() ? static_cast<const void*>(&value) : &text);
            return;
        }

        DBusMessageIter item, target;
        dbus_message_iter_recurse(&from, &item);
        char* const signature = type == DBUS_TYPE_ARRAY ? dbus_message_iter_get_signature(&item) : nullptr;
        dbus_message_iter_open_container(&to, type, signature, &target);
        for (; dbus_message_iter_get_arg_type(&item) != DBUS_TYPE_INVALID; dbus_message_iter_next(&item))
            copy(item, target);
        dbus_message_iter_close_container(&to, &target);
        dbus_free(signature);
    }

    void respond(DBusMessage* const call)
    {
        Request request;
        request.method = dbus_message_get_member(call);

        // (s parent_window, s title, a{sv} options)
        const char* text = nullptr;
        DBusMessageIter args, options, filters;
        bool haveFilters = false;
        dbus_message_iter_init(call, &args);
        dbus_message_iter_get_basic(&args, &text);
        request.parentWindow = text;
        dbus_message_iter_next(&args);
        dbus_message_iter_get_basic(&args, &text);
        request.title = text;
        dbus_message_iter_next(&args);
        for (dbus_message_iter_recurse(&args, &options);
             dbus_message_iter_get_arg_type(&options) == DBUS_TYPE_DICT_ENTRY;
             dbus_message_iter_next(&options))
        {
            DBusMessageIter entry, value;
            dbus_message_iter_recurse(&options, &entry);
            dbus_message_iter_get_basic(&entry, &text);
            const std::string key(text);
            dbus_message_iter_next(&entry);
            dbus_message_iter_recurse(&entry, &value);
            request.options[key] = describe(value);

            if (key == "filters")
            {
                dbus_message_iter_recurse(&value, &filters);
                haveFilters = true;
            }
        }

        const std::string token = request.options.at("handle_token");
        bool answered = false;
        Answer answer;
        {
            const std::lock_guard<std::mutex> lock(mutex);
            requests.push_back(request);
            if (! refuses && ! answers.empty())
            {
                answered = true;
                answer = answers.front();
                answers.erase(answers.begin());
            }
        }

        if (refuses)
            return send(dbus_message_new_error(call, DBUS_ERROR_FAILED, "Not today"));

        // /org/freedesktop/portal/desktop/request/SENDER/TOKEN, SENDER the caller's unique name without its
        // leading ':' and with '_' for '.'
        std::string sender(dbus_message_get_sender(call) + 1);
        for (char& c : sender)
            if (c == '.')
                c = '_';
        const std::string requestPath = "/org/freedesktop/portal/desktop/request/" + sender + "/"
                                      + (token.length() > 2 ? token.substr(1, token.length() - 2) : "stand_in");

        DBusMessage* const reply = dbus_message_new_method_return(call);
        const char* const handle = requestPath.c_str();
        dbus_message_append_args(reply, DBUS_TYPE_OBJECT_PATH, &handle, DBUS_TYPE_INVALID);
        send(reply);

        sendResponse(call, requestPath + "_other", { { kOtherDialogUri }, -1 }, nullptr);
        if (! answered)
            return;
        for (int i = 0; haveFilters && i < answer.filter; ++i)
            dbus_message_iter_next(&filters);
        sendResponse(call, requestPath, answer, haveFilters && answer.filter >= 0 ? &filters : nullptr);
    }

    void sendResponse(DBusMessage* const call, const std::string& requestPath, const Answer& answer,
                      DBusMessageIter* const filter)
    {
        DBusMessage* const response = dbus_message_new_signal(requestPath.c_str(),
                                                              "org.freedesktop.portal.Request", "Response");
        dbus_message_set_destination(response, dbus_message_get_sender(call));

        // (u response, a{sv} results), with the filter ahead of results["uris"]
        DBusMessageIter args, results, entry, variant, uris;
        dbus_message_iter_init_append(response, &args);
        const dbus_uint32_t cancelled = answer.uris.empty();
        dbus_message_iter_append_basic(&args, DBUS_TYPE_UINT32, &cancelled);
        dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}", &results);
        if (filter != nullptr)
        {
            const char* const key = "current_filter";
            dbus_message_iter_open_container(&results, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
            dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
            dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "(sa(us))", &variant);
            copy(*filter, variant);
            dbus_message_iter_close_container(&entry, &variant);
            dbus_message_iter_close_container(&results, &entry);
        }
        if (! answer.uris.empty())
        {
            const char* const key = "uris";
            dbus_message_iter_open_container(&results, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
            dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
            dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "as", &variant);
            dbus_message_iter_open_container(&variant, DBUS_TYPE_ARRAY, "s", &uris);
            for (const std::string& text : answer.uris)
            {
                const char* const uri = text.c_str();
                dbus_message_iter_append_basic(&uris, DBUS_TYPE_STRING, &uri);
            }
            dbus_message_iter_close_container(&variant, &uris);
            dbus_message_iter_close_container(&entry, &variant);
            dbus_message_iter_close_container(&results, &entry);
        }
        dbus_message_iter_close_container(&args, &results);
        send(response);
    }
};

#endif
