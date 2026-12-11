// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#include "midi/MidiDevice.hpp"

#include <CoreMIDI/CoreMIDI.h>
#include <mach/mach_time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <iostream>
#include <limits>
#include <thread>

namespace Midi = DAF_NAMESPACE::Midi;

namespace {

int fail(const std::string& message)
{
    std::cerr << message << '\n';
    return 1;
}

template<class Predicate>
bool waitFor(Predicate ready)
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    do
    {
        if (ready())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < until);
    return false;
}

std::string findId(const std::vector<Midi::DeviceInfo>& devices, const std::string& name, Midi::Direction direction)
{
    for (const auto& device : devices)
        if (device.name == name && device.direction == direction)
            return device.id;
    return {};
}

// Keep the fixture in byte-packet mode so it can inject fragmented MIDI 1.0
// messages. The virtual endpoints exist only for this test process.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
class VirtualEndpoints {
public:
    VirtualEndpoints()
        : sourceName("DAF Test MIDI Source " + std::to_string(getpid())),
          destinationName("DAF Test MIDI Destination " + std::to_string(getpid())) {}

    ~VirtualEndpoints()
    {
        closeDestination();
        closeSource();
    }

    bool create()
    {
        if (MIDIClientCreate(CFSTR("DAF CoreMIDI test"), nullptr, nullptr, &client) != noErr || !createSource(0))
            return false;

        const auto name = CFStringCreateWithCString(nullptr, destinationName.c_str(), kCFStringEncodingUTF8);
        if (name == nullptr)
            return false;
        const auto forwarding = source;
        const auto status = MIDIDestinationCreateWithBlock(client, name, &destination,
            ^(const MIDIPacketList* packets, void*) {
                const auto endpoint = forwarding->load(std::memory_order_acquire);
                if (endpoint != 0)
                    MIDIReceived(endpoint, packets);
            });
        CFRelease(name);
        return status == noErr;
    }

    bool createSource(SInt32 uid)
    {
        const auto name = CFStringCreateWithCString(nullptr, sourceName.c_str(), kCFStringEncodingUTF8);
        if (name == nullptr)
            return false;
        MIDIEndpointRef endpoint = 0;
        const auto status = MIDISourceCreate(client, name, &endpoint);
        CFRelease(name);
        if (status != noErr)
            return false;
        source->store(endpoint, std::memory_order_release);
        return uid == 0 || MIDIObjectSetIntegerProperty(endpoint, kMIDIPropertyUniqueID, uid) == noErr;
    }

    void closeSource()
    {
        const auto endpoint = source->exchange(0, std::memory_order_acq_rel);
        if (endpoint != 0)
            MIDIEndpointDispose(endpoint);
    }

    void closeDestination()
    {
        if (destination != 0)
        {
            MIDIEndpointDispose(destination);
            destination = 0;
        }
    }

    bool sourceUID(SInt32& uid) const
    {
        return MIDIObjectGetIntegerProperty(source->load(), kMIDIPropertyUniqueID, &uid) == noErr;
    }

    bool emit(const std::vector<uint8_t>& data, MIDITimeStamp time)
    {
        alignas(MIDIPacketList) std::array<uint8_t, 1024> storage{};
        auto* const list = reinterpret_cast<MIDIPacketList*>(storage.data());
        return MIDIPacketListAdd(list, storage.size(), MIDIPacketListInit(list), time, data.size(), data.data()) != nullptr &&
               MIDIReceived(source->load(), list) == noErr;
    }

    const std::string sourceName;
    const std::string destinationName;

private:
    MIDIClientRef client = 0;
    MIDIEndpointRef destination = 0;
    const std::shared_ptr<std::atomic<MIDIEndpointRef>> source = std::make_shared<std::atomic<MIDIEndpointRef>>(0);
};
#pragma clang diagnostic pop

} // namespace

int main()
{
    std::string error;
    auto backend = Midi::DeviceType::create(Midi::Backend::CoreMIDI, error);
    if (!backend || backend->pollDeviceChanges(error) || !error.empty())
        return fail("Could not establish the CoreMIDI device baseline. " + error);

    VirtualEndpoints endpoints;
    if (!endpoints.create())
        return fail("Could not create CoreMIDI virtual endpoints");
    if (!waitFor([&] { return backend->pollDeviceChanges(error); }))
        return fail("CoreMIDI virtual endpoint addition was not reported");
    const auto devices = backend->devices(error);
    const auto inputId = findId(devices, endpoints.sourceName, Midi::Direction::Input);
    const auto outputId = findId(devices, endpoints.destinationName, Midi::Direction::Output);
    if (!error.empty() || inputId.empty() || outputId.empty() || inputId == outputId)
        return fail("The virtual endpoints do not have distinct CoreMIDI IDs");
    if (backend->openOutput(inputId, error) || error.empty())
        return fail("CoreMIDI accepted the input ID as an output");

    auto input = backend->openInput(inputId, error);
    if (!input)
        return fail("Could not open the virtual input. " + error);
    auto output = backend->openOutput(outputId, error);
    if (!output)
        return fail("Could not open the virtual output. " + error);
    backend.reset();

    mach_timebase_info_data_t timebase{};
    if (mach_timebase_info(&timebase) != KERN_SUCCESS || timebase.numer == 0 || timebase.denom == 0)
        return fail("Could not read the CoreMIDI test clock");
    const uint64_t past = 20000000;
    // Bound the paired sample even if the test thread is descheduled between reads.
    const auto earliestTime = Midi::hostTimeNs() - past;
    const auto ticks = mach_absolute_time() - past * timebase.denom / timebase.numer;
    const auto latestTime = Midi::hostTimeNs() - past;
    const std::vector<uint8_t> note{0x90, 60, 100};
    Midi::Message received;
    const auto read = [&] { return waitFor([&] { return input->read(received); }); };
    if (!endpoints.emit(note, ticks) || !read() || received.bytes != note ||
        received.hostTimeNs + 5000000 < earliestTime || received.hostTimeNs > latestTime + 5000000)
        return fail("CoreMIDI did not preserve the note bytes or host timestamp");

    if (!endpoints.emit({0xf0, 0x7d, 1}, ticks) || !endpoints.emit({0xf8}, ticks) ||
        !endpoints.emit({2, 0xf7}, ticks) || !read() || received.bytes != std::vector<uint8_t>{0xf8} ||
        !read() || received.bytes != std::vector<uint8_t>({0xf0, 0x7d, 1, 2, 0xf7}))
        return fail("CoreMIDI did not carry interleaved realtime and fragmented SysEx");

    Midi::Message scheduled;
    scheduled.hostTimeNs = Midi::hostTimeNs() + 100000000;
    scheduled.bytes = note;
    if (!output->send(scheduled, error) || !read() || received.bytes != note ||
        received.hostTimeNs + 5000000 < scheduled.hostTimeNs)
        return fail("CoreMIDI scheduled output failed. " + error);

    Midi::Message sysex;
    sysex.bytes.resize(Midi::maxMessageSize);
    sysex.bytes.front() = 0xf0;
    sysex.bytes.back() = 0xf7;
    for (size_t i = 1; i + 1 < sysex.bytes.size(); ++i)
        sysex.bytes[i] = static_cast<uint8_t>(i % 128);
    if (!output->send(sysex, error) || !read() || received.bytes != sysex.bytes)
        return fail("CoreMIDI large SysEx loopback failed. " + error);

    scheduled.hostTimeNs = std::numeric_limits<uint64_t>::max();
    if (!output->send(scheduled, error))
        return fail("Could not queue a message for the output close test. " + error);
    output.reset();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    if (input->read(received))
        return fail("The closed CoreMIDI output sent an unsent message");

    backend = Midi::DeviceType::create(Midi::Backend::CoreMIDI, error);
    if (!backend || backend->pollDeviceChanges(error) || !error.empty())
        return fail("Could not establish the CoreMIDI removal baseline");
    SInt32 uid = 0;
    if (!endpoints.sourceUID(uid) || uid == 0)
        return fail("Could not read the CoreMIDI test source UID");
    endpoints.closeSource();
    if (!waitFor([&] { return backend->pollDeviceChanges(error); }))
        return fail("CoreMIDI enumeration did not report source removal. " + error);
    if (!waitFor([&] { return input->needsReconnect(); }))
        return fail("The open CoreMIDI input did not report source removal");
    input.reset();

    if (!endpoints.createSource(uid) || !waitFor([&] { return backend->pollDeviceChanges(error); }))
        return fail("Could not recreate and detect the CoreMIDI source");
    if (findId(backend->devices(error), endpoints.sourceName, Midi::Direction::Input) != inputId)
        return fail("The recreated CoreMIDI source changed its persistent ID");
    input = backend->openInput(inputId, error);
    if (!input || !endpoints.emit(note, mach_absolute_time()) || !read() || received.bytes != note)
        return fail("CoreMIDI could not reopen the source by its persistent ID");

    output = backend->openOutput(outputId, error);
    if (!output)
        return fail("Could not reopen the CoreMIDI output for the removal test. " + error);
    endpoints.closeDestination();
    scheduled.hostTimeNs = 0;
    if (!output->send(scheduled, error) || !waitFor([&] { return output->needsReconnect(); }) || input->read(received))
        return fail("The open CoreMIDI output did not reject a removed destination");

    std::cout << "CoreMIDI virtual routing, timestamps, scheduling, SysEx, close and reconnect passed\n";
    return 0;
}
