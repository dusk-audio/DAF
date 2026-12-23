// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

// Hardware sign-off of a MIDI backend: the output of a device has to be connected to its input with a cable. Without
// that this test cannot pass, so ctest does not run it. See midi/README.md.

#include "../midi/MidiDevice.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <thread>

#ifdef __APPLE__
# include <CoreFoundation/CoreFoundation.h>
#endif

namespace {

using namespace DAF_NAMESPACE::Midi;
using Clock = std::chrono::steady_clock;

const char* const usage =
    "usage: midi-cable                          list the ports\n"
    "       midi-cable <name>                   check a device whose output is connected to its input\n"
    "       midi-cable <name> unplug [sysex]    check that it can be unplugged while messages run both ways\n"
    "A part of the device's name is enough.\n";

// A cable carries 31250 bits per second, and ten of them make a byte.
const double secondsPerByte = 10.0 / 31250.0;

// How far a time stamp may be off, see WinMmLoopback.cpp
const uint64_t tolerance = 20000000;

double secondsSince(const Clock::time_point start)
{
    return std::chrono::duration<double>(Clock::now() - start).count();
}

void say(const std::string& text)
{
    static const Clock::time_point start = Clock::now();
    std::printf("[%6.2f] %s\n", secondsSince(start), text.c_str());
    std::fflush(stdout);
}

std::string rounded(const double value)
{
    char text[32];
    std::snprintf(text, sizeof(text), "%.1f", value);
    return text;
}

void require(const bool condition, const std::string& message)
{
    if (! condition)
        throw std::runtime_error(message);
}

template<class Predicate>
bool waitFor(Predicate ready, const double seconds)
{
    const Clock::time_point start = Clock::now();
    do
    {
        if (ready())
            return true;
       #ifdef __APPLE__
        // As in an application. CoreMIDI does not show devices that are plugged in later without it.
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.0, true);
       #endif
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (secondsSince(start) < seconds);
    return false;
}

std::vector<uint8_t> makeSysEx(const size_t size)
{
    std::vector<uint8_t> bytes(size);
    for (size_t i = 0; i < size; ++i)
        bytes[i] = static_cast<uint8_t>(i % 127);
    bytes.front() = 0xf0;
    bytes.back() = 0xf7;
    return bytes;
}

class Cable
{
public:
    Cable(DeviceType& type, const std::string& deviceName)
        : backend(type), name(deviceName), inputId(findId(Direction::Input)), outputId(findId(Direction::Output))
    {
        require(! inputId.empty() && ! outputId.empty(), "There is no input and output with this name");
        openInput();
        openOutput();
        settle();
    }

    std::vector<DeviceInfo> list()
    {
        std::string error;
        const std::vector<DeviceInfo> devices = backend.devices(error);
        require(error.empty(), "No list of devices. " + error);
        return devices;
    }

    std::string findId(const Direction direction)
    {
        for (const DeviceInfo& device : list())
        {
            if (device.direction == direction && device.name.find(name) != std::string::npos)
            {
                say((direction == Direction::Input ? "The input is " : "The output is ") + device.name);
                return device.id;
            }
        }
        return {};
    }

    // How many of the two ports are in the list, whatever else has a similar name. The list can fail while ports come
    // and go, which says nothing about these two and gives -1.
    int listedPorts()
    {
        std::string error;
        const std::vector<DeviceInfo> devices = backend.devices(error);
        if (! error.empty())
            return -1;
        return static_cast<int>(std::count_if(devices.begin(), devices.end(), [&](const DeviceInfo& device) {
            return device.id == (device.direction == Direction::Input ? inputId : outputId);
        }));
    }

    // A device can hold back the end of what it was sent before.
    void settle()
    {
        Message message;
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        while (read(message)) {}
    }

    void openInput()
    {
        std::string error;
        input.reset();
        input = backend.openInput(inputId, error);
        require(input != nullptr, "The input could not be opened. " + error);
    }

    void openOutput()
    {
        std::string error;
        output.reset();
        output = backend.openOutput(outputId, error);
        require(output != nullptr, "The output could not be opened. " + error);
    }

    void send(const std::vector<uint8_t>& bytes, const uint64_t time = 0)
    {
        Message message;
        message.bytes = bytes;
        message.hostTimeNs = time;
        std::string error;
        const bool sent = output->send(message, error);
        require(sent, "A message could not be sent. " + error);
    }

    // Some devices send active sensing on their own.
    bool read(Message& message)
    {
        while (input->read(message))
            if (message.bytes.front() != 0xfe)
                return true;
        return false;
    }

    void pass(const std::vector<uint8_t>& bytes, const std::string& what)
    {
        const double wire = static_cast<double>(bytes.size()) * secondsPerByte;
        const Clock::time_point start = Clock::now();
        const uint64_t before = hostTimeNs();
        Message received;
        send(bytes);
        require(waitFor([&] { return read(received); }, 10.0 + 2.0 * wire), what + " did not arrive");
        size_t same = 0;
        while (same < std::min(bytes.size(), received.bytes.size()) && received.bytes[same] == bytes[same])
            ++same;
        require(received.bytes == bytes, what + " arrived changed after " + std::to_string(same) + " bytes, with " +
                                         std::to_string(received.bytes.size()) + " of " + std::to_string(bytes.size()));
        require(received.hostTimeNs + tolerance > before && received.hostTimeNs < hostTimeNs() + tolerance,
                what + " has a time from another clock");
        say(what + " took " + rounded(secondsSince(start) * 1e3) + " ms, the cable alone takes " + rounded(wire * 1e3));
    }

    DeviceType& backend;
    const std::string name, inputId, outputId;
    std::unique_ptr<Input> input;
    std::unique_ptr<Output> output;
};

void checkMessages(Cable& cable)
{
    cable.pass({ 0x90, 60, 100 }, "A note");
    cable.pass({ 0xc5, 7 }, "A program change");
    cable.pass({ 0xe0, 1, 64 }, "A pitch bend");
    cable.pass({ 0xf8 }, "A clock tick");
    cable.pass({ 0xf0, 0x7d, 1, 2, 3, 0xf7 }, "A short SysEx message");
    for (const size_t size : { size_t(1000), size_t(5000), size_t(20000), maxMessageSize })
        cable.pass(makeSysEx(size), "A SysEx message of " + std::to_string(size) + " bytes");

    // As fast as the cable takes them, with fewer waiting than an output has room for
    const unsigned count = 2000, waiting = 200;
    const auto note = [](const unsigned i) {
        return std::vector<uint8_t>{ 0x90, static_cast<uint8_t>(i % 128), static_cast<uint8_t>(1 + i / 128) };
    };
    Message received;
    for (unsigned i = 0, sent = 0; i < count; ++i)
    {
        for (; sent < count && sent < i + waiting; ++sent)
            cable.send(note(sent));
        require(waitFor([&] { return cable.read(received); }, 10.0) && received.bytes == note(i),
                "Note " + std::to_string(i) + " of many did not arrive in its place");
    }
    say(std::to_string(count) + " notes in a row arrived in order");
}

void checkSchedule(Cable& cable)
{
    const std::vector<uint8_t> note = { 0x90, 61, 100 };
    std::vector<uint64_t> due(50, hostTimeNs() + 100000000);
    for (size_t i = 0; i < due.size(); ++i)
        cable.send(note, due[i] += i * 23000000);

    Message received;
    std::vector<double> late;
    for (const uint64_t time : due)
    {
        require(waitFor([&] { return cable.read(received); }, 10.0) && received.bytes == note,
                "A scheduled note did not arrive");
        late.push_back((static_cast<double>(received.hostTimeNs) - static_cast<double>(time)) / 1e6);
    }
    std::sort(late.begin(), late.end());
    const double median = late[late.size() / 2];
    say("Scheduled notes came " + rounded(late.front()) + " to " + rounded(late.back()) +
        " ms after their time, with a median of " + rounded(median) + " ms");
    require(median > -20.0 && median < 20.0, "Scheduled notes are off");

    cable.send(note, hostTimeNs() + 100000000);
    cable.output.reset();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    require(! cable.read(received), "A closed output sent a note that was still waiting");
}

void checkPorts(Cable& cable)
{
    // A new input counts from zero.
    require(cable.input->droppedPackets() == 0, "Packets were lost");
    cable.openOutput();
    cable.pass({ 0x80, 61, 0 }, "A note after the output was opened again");
    cable.openInput();
    cable.pass({ 0x80, 62, 0 }, "A note after the input was opened again");

    std::string error;
    cable.list();
    const bool changed = cable.backend.pollDeviceChanges(error);
    require(error.empty(), "No list of devices. " + error);
    require(! changed, "A change was reported without one");
    require(! cable.input->needsReconnect() && ! cable.output->needsReconnect(), "An open port was reported as gone");
    require(cable.input->droppedPackets() == 0, "Packets were lost after the input was opened again");
}

void checkUnplug(Cable& cable, const bool sysEx)
{
    cable.pass({ 0x90, 60, 100 }, "A note");
    std::string error;
    cable.backend.devices(error);

    Message message, received;
    message.bytes = sysEx ? makeSysEx(maxMessageSize) : std::vector<uint8_t>{ 0x90, 60, 1 };
    say("Unplug the device now");

    unsigned sentCount = 0, receivedCount = 0;
    bool listed = true, inputOpen = true, outputOpen = true;
    Clock::time_point lastSent = Clock::now(), lastLook = lastSent, lastReceived = lastSent, lastWhole = lastSent;
    const double patience = 10.0 + 2.0 * static_cast<double>(message.bytes.size()) * secondsPerByte;
    const bool noticed = waitFor([&] {
        const bool look = secondsSince(lastLook) > 0.1;
        // Once the device is gone, a message has to show that to the output.
        if ((sysEx ? receivedCount == sentCount : secondsSince(lastSent) > 0.004) || (look && ! listed))
        {
            sentCount += cable.output->send(message, error) ? 1 : 0;
            lastSent = Clock::now();
        }
        while (cable.read(received))
        {
            // One that is cut off when the device goes must not come out as a whole message.
            require(received.bytes == message.bytes, "A message arrived changed, with " +
                    std::to_string(received.bytes.size()) + " of " + std::to_string(message.bytes.size()) + " bytes");
            ++receivedCount;
            lastReceived = Clock::now();
        }
        if (! look)
            return false;

        lastLook = Clock::now();
        if (listed && cable.listedPorts() == 0)
        {
            say("The device is not in the list any more");
            listed = false;
        }
        if (inputOpen && cable.input->needsReconnect())
        {
            say("The input reports it");
            inputOpen = false;
        }
        if (outputOpen && cable.output->needsReconnect())
        {
            say("The output reports it");
            outputOpen = false;
        }
        // Until the device is unplugged, both ports have to work. After that they can notice it before the list does.
        if (listed && inputOpen && outputOpen)
        {
            lastWhole = lastLook;
            require(secondsSince(lastReceived) < patience, "Messages stopped arriving before the device was unplugged");
        }
        require(! listed || secondsSince(lastWhole) < 10.0,
                "An open port was reported as gone, but the device is still listed");
        return ! listed && ! inputOpen && ! outputOpen;
    }, 180.0);
    require(noticed, listed ? "The device was not unplugged" : "An open port did not notice that the device is gone");
    say("Sent " + std::to_string(sentCount) + " messages and received " + std::to_string(receivedCount));

    const Clock::time_point start = Clock::now();
    cable.input.reset();
    cable.output.reset();
    say("The ports took " + rounded(secondsSince(start) * 1e3) + " ms to close");
    require(cable.backend.openInput(cable.inputId, error) == nullptr
            && cable.backend.openOutput(cable.outputId, error) == nullptr, "A port of the missing device was opened");

    cable.backend.devices(error);
    say("Plug it in again now");
    // The change can be about another device.
    bool changed = false;
    require(waitFor([&] {
        changed = cable.backend.pollDeviceChanges(error) || changed;
        return changed && cable.listedPorts() == 2;
    }, 180.0), "The device did not come back with the IDs it had");
    // The system can list a device before it is ready.
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    cable.openInput();
    cable.openOutput();
    cable.settle();
    cable.pass({ 0x90, 62, 100 }, "A note after the device came back");
    cable.pass(makeSysEx(1000), "A SysEx message after that");
}

} // namespace

int main(const int argc, char** const argv)
{
    const std::string name = argc > 1 ? argv[1] : "";
    const bool unplug = argc > 2 && std::string(argv[2]) == "unplug";
    const bool sysEx = argc > 3 && std::string(argv[3]) == "sysex";
    if (argc > 4 || (argc > 1 && name.empty()) || (argc > 2 && ! unplug) || (argc > 3 && ! sysEx))
    {
        std::fputs(usage, stderr);
        return 2;
    }

    try
    {
        std::string error;
        const std::vector<Backend> backends = DeviceType::availableBackends();
        require(! backends.empty(), "This build has no MIDI backend");
        const std::unique_ptr<DeviceType> backend = DeviceType::create(backends.front(), error);
        require(backend != nullptr, "The MIDI backend is unavailable. " + error);

        if (argc == 1)
        {
            const std::vector<DeviceInfo> devices = backend->devices(error);
            require(error.empty(), "No list of devices. " + error);
            for (const DeviceInfo& device : devices)
                std::printf("%s %s\n", device.direction == Direction::Input ? "input " : "output", device.name.c_str());
            return 0;
        }

        say(std::string("Checking ") + backendName(backends.front()) + " with " + name);
        Cable cable(*backend, name);
        if (unplug)
        {
            checkUnplug(cable, sysEx);
        }
        else
        {
            checkMessages(cable);
            checkSchedule(cable);
            checkPorts(cable);
        }
        say("Passed");
    }
    catch (const std::exception& error)
    {
        say(std::string("Failed: ") + error.what());
        return 1;
    }
    return 0;
}
