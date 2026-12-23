// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

// Devices of another process come and go, and the list has to follow. CoreMIDI decides for the whole process with its
// first client how it does that, so each case is a run of its own:
//   sleep        the main thread only sleeps between scans
//   threads      each scan is on a new thread, which ends after it
//   application  an AppKit application, where the notifications of other clients have to stay on the main thread
//   unload       a plug-in makes the first scan, and its host closes it before the devices change

#include "midi/MidiDevice.hpp"

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

namespace Midi = DAF_NAMESPACE::Midi;

// 1 if there is an input with this name, 0 if not, -1 without a list. Every call but the first polls for changes.
// Only a change reads the list again: devices() sets what the next poll compares with, and would hide a change that
// came after this poll.
extern "C" __attribute__((visibility("default"))) int scanFor(const char* name, bool* changed, char* id, size_t idSize)
{
    static std::unique_ptr<Midi::DeviceType> backend;
    static std::vector<Midi::DeviceInfo> devices;
    static bool current = false;
    std::string error;
    if (!backend)
        backend = Midi::DeviceType::create(Midi::Backend::CoreMIDI, error);
    if (!backend)
        return -1;
    *changed = backend->pollDeviceChanges(error);
    if (!error.empty())
        return -1;
    if (*changed || !current)
    {
        devices = backend->devices(error);
        current = error.empty();
        if (!current)
            return -1;
    }
    const auto found = std::find_if(devices.begin(), devices.end(), [name](const Midi::DeviceInfo& device) {
        return device.name == name && device.direction == Midi::Direction::Input;
    });
    if (found == devices.end())
        return 0;
    id[found->id.copy(id, idSize - 1)] = 0;
    return 1;
}

#ifndef DAF_TEST_MODULE

#include <AppKit/AppKit.h>
#include <CoreMIDI/CoreMIDI.h>
#include <dlfcn.h>
#include <pthread.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <thread>

namespace {

// The other process: adds the device for '+' and removes it for '-'.
int runDevice(const char* deviceName)
{
    MIDIClientRef client = 0;
    MIDIEndpointRef source = 0;
    SInt32 uid = 0;
    const auto name = CFStringCreateWithCString(nullptr, deviceName, kCFStringEncodingUTF8);
    if (MIDIClientCreate(CFSTR("DAF CoreMIDI test device"), nullptr, nullptr, &client) != noErr)
        return 1;
    for (int command; (command = std::getchar()) != EOF;)
    {
        if (command == '-' && MIDIEndpointDispose(source) != noErr)
            return 1;
        if (command != '+')
            continue;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        if (MIDISourceCreate(client, name, &source) != noErr)
            return 1;
#pragma clang diagnostic pop
        if ((uid == 0 ? MIDIObjectGetIntegerProperty(source, kMIDIPropertyUniqueID, &uid)
                      : MIDIObjectSetIntegerProperty(source, kMIDIPropertyUniqueID, uid)) != noErr)
            return 1;
    }
    return 0;
}

std::atomic<int> notifiedOnMain{0}, notifiedElsewhere{0};

void notified(const MIDINotification*, void*)
{
    ++(pthread_main_np() != 0 ? notifiedOnMain : notifiedElsewhere);
    // As code does that waits for one notification. The thread has to go on.
    if (pthread_main_np() == 0)
        CFRunLoopStop(CFRunLoopGetCurrent());
}

int fail(const std::string& message)
{
    std::cerr << message << '\n';
    return 1;
}

// A process whose first client comes just when the idle MIDI server ends never gets one, but the next process does.
int startAgain(char** argv, const std::string& message)
{
    if (std::getenv("DAF_TEST_STARTED_AGAIN") == nullptr && setenv("DAF_TEST_STARTED_AGAIN", "1", 1) == 0)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        execv(argv[0], argv);
    }
    return fail(message);
}

} // namespace

int main(int argc, char** argv)
{
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "device" && argc > 2)
        return runDevice(argv[2]);
    const bool threads = mode == "threads", application = mode == "application", unload = mode == "unload";
    if (!threads && !application && !(unload && argc > 2) && mode != "sleep")
        return fail("Usage: midi-coremidi-changes sleep|threads|application|unload <module>");

    const std::string name = "DAF Test " + mode + " " + std::to_string(getpid());
    bool changed = false;
    char id[64] = {};
    if (application)
        [NSApplication sharedApplication];
    if (unload)
    {
        void* const module = dlopen(argv[2], RTLD_NOW | RTLD_LOCAL);
        const auto scanInModule = module != nullptr ? reinterpret_cast<decltype(&scanFor)>(dlsym(module, "scanFor"))
                                                    : nullptr;
        if (scanInModule == nullptr || scanInModule == &scanFor)
            return fail("Could not load the module");
        const int listed = scanInModule(name.c_str(), &changed, id, sizeof(id));
        if (listed != 0)
            return listed < 0 ? startAgain(argv, "The module could not list the devices")
                              : fail("The module listed the device too early");
        // CoreMIDI can still call it.
        if (dlclose(module) != 0 || dlopen(argv[2], RTLD_NOW | RTLD_NOLOAD) == nullptr)
            return fail("The module was unloaded");
    }

    const auto scan = [&] {
        int result = -1;
        const auto run = [&] { result = scanFor(name.c_str(), &changed, id, sizeof(id)); };
        if (threads)
            std::thread(run).join();
        else
            run();
        return result;
    };
    const int listed = scan();
    if (listed < 0)
        return startAgain(argv, "Could not list the devices");
    if (listed != 0 || changed)
        return fail("The device was listed too early");

    // As another library in the process would.
    MIDIClientRef other = 0;
    if (MIDIClientCreate(CFSTR("DAF CoreMIDI test"), notified, nullptr, &other) != noErr)
        return fail("Could not create another CoreMIDI client");
    FILE* const device = popen(("'" + std::string(argv[0]) + "' device '" + name + "'").c_str(), "w");
    if (device == nullptr)
        return fail("Could not start the process with the device");

    std::string firstId;
    for (const char command : {'+', '-', '+'})
    {
        std::fputc(command, device);
        std::fflush(device);
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        const int expected = command == '+' ? 1 : 0;
        bool reported = false, sameId = false;
        for (int found = -1; found != expected || !reported || !sameId;)
        {
            if (std::chrono::steady_clock::now() > until)
                return fail(expected == 0 ? "A device that is gone was still listed"
                            : found != 1 || !reported ? "A new device was not found"
                                                      : "The device came back with another ID");
            if (application)
                CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, false);
            else
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            found = scan();
            reported = reported || changed;
            // The other process can only give the device its first ID back after adding it.
            sameId = firstId.empty() || firstId == id;
        }
        if (firstId.empty())
            firstId = id;
    }
    if (pclose(device) != 0)
        return fail("The process with the device failed");
    if (application && (notifiedOnMain == 0 || notifiedElsewhere != 0))
        return fail("Another client was not notified on the main thread");

    std::cout << "CoreMIDI device changes passed: " << mode << '\n';
    return 0;
}

#endif
