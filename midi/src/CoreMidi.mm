// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#include "MidiBackends.hpp"

#include <CoreMIDI/CoreMIDI.h>
#include <dlfcn.h>
#include <mach/mach_time.h>
#include <pthread.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <limits>
#include <mutex>
#include <system_error>
#include <thread>

START_NAMESPACE_DAF
namespace Midi {
namespace detail {
namespace {

// CoreMIDI can call the notification function of a client that was already disposed, and the thread below does not end.
// Neither must find a plug-in unloaded.
void stayLoaded() noexcept
{
    Dl_info image{};
    if (dladdr(reinterpret_cast<const void*>(&stayLoaded), &image) != 0)
        dlopen(image.dli_fname, RTLD_LAZY | RTLD_NOLOAD | RTLD_NODELETE);
}

// CoreMIDI updates the devices of a process on the run loop of the thread that creates its first client, and calls
// the notification functions of all its clients there. The main thread of an AppKit application is the best one.
bool onApplicationThread() noexcept
{
    const auto application = static_cast<void* const*>(dlsym(RTLD_DEFAULT, "NSApp"));
    return pthread_main_np() != 0 && application != nullptr && *application != nullptr;
}

// Anywhere else, nobody may ever run that run loop, so a thread of its own does.
OSStatus createClientOnOwnThread(MIDIClientRef& client)
{
    OSStatus status = noErr;
    std::atomic<bool> created{false};
    std::thread([&] {
        pthread_setname_np("DAF MIDI devices");
        status = MIDIClientCreate(CFSTR("DAF MIDI"), nullptr, nullptr, &client);
        created.store(true, std::memory_order_release);
        // If this was not the first client, the run loop has nothing to do and the thread ends.
        // The notification function of another client can stop the run loop, which has to go on then.
        while (CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1.0e10, false) != kCFRunLoopRunFinished) {}
    }).detach();
    while (!created.load(std::memory_order_acquire))
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    return status;
}

MIDIClientRef processClient(std::string& error)
{
    // CoreMIDI can refuse later clients after the last client is disposed.
    // The process owns this client, which has no callback into DAF.
    static std::mutex mutex;
    static MIDIClientRef client = 0;
    const std::lock_guard<std::mutex> lock(mutex);
    if (client == 0)
    {
        MIDIClientRef created = 0;
        OSStatus status = noErr;
        stayLoaded();
        try
        {
            status = onApplicationThread() ? MIDIClientCreate(CFSTR("DAF MIDI"), nullptr, nullptr, &created)
                                           : createClientOnOwnThread(created);
        }
        catch (const std::system_error& exception)
        {
            error = std::string("Could not start the CoreMIDI thread. ") + exception.what();
            return 0;
        }
        if (status != noErr || created == 0)
        {
            error = "CoreMIDI could not create a client (" + std::to_string(status) + ")";
            return 0;
        }
        client = created;
    }
    return client;
}

std::string stringProperty(MIDIObjectRef object, CFStringRef property)
{
    CFStringRef value = nullptr;
    if (MIDIObjectGetStringProperty(object, property, &value) != noErr || value == nullptr)
        return {};
    const std::unique_ptr<const void, decltype(&CFRelease)> owner(value, CFRelease);
    const auto bytes = CFStringGetMaximumSizeForEncoding(CFStringGetLength(value), kCFStringEncodingUTF8);
    if (bytes < 0 || bytes == std::numeric_limits<CFIndex>::max())
        return {};
    std::vector<char> utf8(static_cast<size_t>(bytes) + 1);
    return CFStringGetCString(value, utf8.data(), bytes + 1, kCFStringEncodingUTF8) ? utf8.data() : "";
}

bool endpointIdentity(MIDIEndpointRef endpoint, SInt32& uid) noexcept
{
    if (endpoint == 0 || MIDIObjectGetIntegerProperty(endpoint, kMIDIPropertyUniqueID, &uid) != noErr ||
        uid == kMIDIInvalidUniqueID)
        return false;
    SInt32 offline = 0;
    return MIDIObjectGetIntegerProperty(endpoint, kMIDIPropertyOffline, &offline) != noErr || offline == 0;
}

bool endpointMatches(MIDIEndpointRef endpoint, SInt32 uid) noexcept
{
    MIDIObjectRef found = 0;
    SInt32 current = 0;
    return MIDIObjectFindByUniqueID(uid, &found, nullptr) == noErr && found == endpoint &&
           endpointIdentity(endpoint, current) && current == uid;
}

std::string endpointId(SInt32 uid)
{
    return "coremidi:" + std::to_string(uid);
}

std::vector<MIDIEndpointRef> endpoints(Direction direction)
{
    const bool input = direction == Direction::Input;
    std::vector<MIDIEndpointRef> list, previous;
    // The list can change on another thread between two calls, and would then lack an endpoint that is still there.
    do
    {
        previous.swap(list);
        list.resize(input ? MIDIGetNumberOfSources() : MIDIGetNumberOfDestinations());
        for (size_t i = 0; i < list.size(); ++i)
            list[i] = input ? MIDIGetSource(i) : MIDIGetDestination(i);
    } while (list != previous);
    return list;
}

template<class Visitor>
void forEachEndpoint(Direction direction, Visitor visit)
{
    for (const auto endpoint : endpoints(direction))
    {
        SInt32 uid = 0;
        if (endpointIdentity(endpoint, uid) && !visit(endpoint, uid))
            return;
    }
}

MIDIEndpointRef findEndpoint(const std::string& id, Direction direction, SInt32& uid)
{
    MIDIEndpointRef result = 0;
    forEachEndpoint(direction, [&](MIDIEndpointRef candidate, SInt32 candidateUID) {
        if (endpointId(candidateUID) != id)
            return true;
        result = candidate;
        uid = candidateUID;
        return false;
    });
    return result;
}

struct ClockAnchor {
    ClockAnchor(mach_timebase_info_data_t ratio) noexcept : timebase(ratio)
    {
        const auto before = mach_absolute_time();
        nanos = hostTimeNs();
        ticks = before + (mach_absolute_time() - before) / 2;
    }

    uint64_t toHostTime(MIDITimeStamp timestamp) const noexcept
    {
        if (timestamp == 0)
            return nanos;
        const bool future = timestamp >= ticks;
        const uint64_t difference = future ? timestamp - ticks : ticks - timestamp;
        const auto delta = static_cast<__uint128_t>(difference) * timebase.numer / timebase.denom;
        const auto maximum = std::numeric_limits<uint64_t>::max();
        if (future)
            return delta <= maximum - nanos ? nanos + static_cast<uint64_t>(delta) : maximum;
        return delta <= nanos ? nanos - static_cast<uint64_t>(delta) : 0;
    }

    mach_timebase_info_data_t timebase;
    uint64_t nanos = 0;
    uint64_t ticks = 0;
};

// These packet APIs deliver MIDI 1.0 bytes, including partial SysEx packets,
// to the same packet decoder used by the other backends.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
OSStatus createByteInput(MIDIClientRef client, MIDIPortRef* port, MIDIReadBlock callback) noexcept
{
    return MIDIInputPortCreateWithBlock(client, CFSTR("DAF MIDI input"), port, callback);
}

OSStatus sendBytePacket(MIDIPortRef port, MIDIEndpointRef destination, void* storage, size_t capacity,
                        const uint8_t* bytes, size_t size) noexcept
{
    auto* const list = static_cast<MIDIPacketList*>(storage);
    if (MIDIPacketListAdd(list, capacity, MIDIPacketListInit(list), 0, size, bytes) == nullptr)
        return kMIDIMessageSendErr;
    return MIDISend(port, destination, list);
}
#pragma clang diagnostic pop

class CoreMidiInput final : public QueuedInput {
public:
    CoreMidiInput(MIDIEndpointRef endpoint, SInt32 uid)
        : fEndpoint(endpoint), fUid(uid), fCallbacks(std::make_shared<CallbackState>(*this)) {}

    ~CoreMidiInput() override
    {
        fCallbacks->users.fetch_or(closed, std::memory_order_acq_rel);
        if (fPort != 0)
        {
            MIDIPortDisconnectSource(fPort, fEndpoint);
            MIDIPortDispose(fPort);
        }
        if (fClient != 0)
            MIDIClientDispose(fClient);
        while ((fCallbacks->users.load(std::memory_order_acquire) & ~closed) != 0)
            std::this_thread::yield();
    }

    bool connect(std::string& error)
    {
        if (mach_timebase_info(&fTimebase) != KERN_SUCCESS || fTimebase.denom == 0)
        {
            error = "CoreMIDI could not read the host clock";
            return false;
        }
        const auto callbacks = fCallbacks;
        auto status = MIDIClientCreateWithBlock(CFSTR("DAF MIDI source"), &fClient, ^(const MIDINotification* notice) {
            CallbackAccess access(*callbacks);
            if (access.admitted)
                callbacks->owner.deviceChanged(notice);
        });
        if (status == noErr)
            status = createByteInput(fClient, &fPort, ^(const MIDIPacketList* packets, void*) {
                CallbackAccess access(*callbacks);
                if (access.admitted)
                    callbacks->owner.receive(packets);
            });
        if (status == noErr)
            status = MIDIPortConnectSource(fPort, fEndpoint, nullptr);
        if (status != noErr)
        {
            error = "CoreMIDI could not connect the input (" + std::to_string(status) + ")";
            return false;
        }
        if (needsReconnect())
        {
            error = "CoreMIDI input disconnected while opening";
            return false;
        }
        return true;
    }

    bool needsReconnect() const noexcept override
    {
        // A client may poll without running a CoreMIDI notification run loop.
        if (!fDisconnected.load(std::memory_order_acquire) && !endpointMatches(fEndpoint, fUid))
            fDisconnected.store(true, std::memory_order_release);
        return fDisconnected.load(std::memory_order_acquire);
    }

private:
    static constexpr uint32_t closed = uint32_t{1} << 31;

    struct CallbackState {
        explicit CallbackState(CoreMidiInput& input) : owner(input) {}
        CoreMidiInput& owner;
        std::atomic<uint32_t> users{0};
    };

    struct CallbackAccess {
        explicit CallbackAccess(CallbackState& callbacks)
            : state(callbacks), admitted((state.users.fetch_add(1, std::memory_order_acq_rel) & closed) == 0) {}

        ~CallbackAccess() { state.users.fetch_sub(1, std::memory_order_release); }

        CallbackState& state;
        const bool admitted;
    };

    void deviceChanged(const MIDINotification* notice) noexcept
    {
        if (notice->messageID == kMIDIMsgObjectRemoved && notice->messageSize >= sizeof(MIDIObjectAddRemoveNotification))
        {
            const auto* const removed = reinterpret_cast<const MIDIObjectAddRemoveNotification*>(notice);
            if (removed->child == fEndpoint)
            {
                disconnect();
                return;
            }
        }
        else if (notice->messageID == kMIDIMsgPropertyChanged)
        {
            if (notice->messageSize < sizeof(MIDIObjectPropertyChangeNotification))
                return;
            const auto* const change = reinterpret_cast<const MIDIObjectPropertyChangeNotification*>(notice);
            if (change->propertyName == nullptr)
                return;
            // The owning device can report offline while the endpoint still exists.
            // Recheck this endpoint's inherited property, regardless of who sent the notice.
            if (!CFEqual(change->propertyName, kMIDIPropertyOffline) &&
                (change->object != fEndpoint || !CFEqual(change->propertyName, kMIDIPropertyUniqueID)))
                return;
        }
        else if (notice->messageID != kMIDIMsgSetupChanged)
        {
            return;
        }

        if (!endpointMatches(fEndpoint, fUid))
            disconnect();
    }

    void disconnect() noexcept
    {
        fDisconnected.store(true, std::memory_order_release);
        markDisconnected();
    }

    void receive(const MIDIPacketList* packets) noexcept
    {
        if (fDisconnected.load(std::memory_order_acquire))
            return;
        // The platform receive thread is normally the sole producer. Drop a
        // concurrent callback without waiting so the input queue stays SPSC.
        if (fReceiving.test_and_set(std::memory_order_acquire))
        {
            noteDroppedPacket();
            return;
        }
        const ClockAnchor anchor(fTimebase);
        const auto* packet = &packets->packet[0];
        for (UInt32 i = 0; i < packets->numPackets; ++i)
        {
            if (packet->length != 0)
                pushBytes(packet->data, packet->length, anchor.toHostTime(packet->timeStamp));
            packet = MIDIPacketNext(packet);
        }
        fReceiving.clear(std::memory_order_release);
    }

    const MIDIEndpointRef fEndpoint;
    const SInt32 fUid;
    std::shared_ptr<CallbackState> fCallbacks;
    MIDIClientRef fClient = 0;
    MIDIPortRef fPort = 0;
    mach_timebase_info_data_t fTimebase{};
    mutable std::atomic<bool> fDisconnected{false};
    std::atomic_flag fReceiving = ATOMIC_FLAG_INIT;
};

class CoreMidiOutputPort final : public OutputPort {
public:
    CoreMidiOutputPort(MIDIEndpointRef endpoint, SInt32 uid) : fEndpoint(endpoint), fUid(uid) {}

    ~CoreMidiOutputPort() override
    {
        if (fPort != 0)
            MIDIPortDispose(fPort);
    }

    bool open(MIDIClientRef client, std::string& error)
    {
        const auto status = MIDIOutputPortCreate(client, CFSTR("DAF MIDI output"), &fPort);
        if (status == noErr)
            return true;
        error = "CoreMIDI could not open the output (" + std::to_string(status) + ")";
        return false;
    }

    bool transmit(const uint8_t* bytes, size_t size, std::string& error) override
    {
        if (!endpointMatches(fEndpoint, fUid))
        {
            error = "CoreMIDI output disconnected";
            return false;
        }
        while (size != 0)
        {
            // Leave room for the list and packet headers in the 64 KiB list.
            const auto chunk = std::min<size_t>(size, 65500);
            const auto status = sendBytePacket(fPort, fEndpoint, fStorage.data(), fStorage.size(), bytes, chunk);
            if (status != noErr)
            {
                error = "CoreMIDI could not send the message (" + std::to_string(status) + ")";
                return false;
            }
            bytes += chunk;
            size -= chunk;
        }
        return true;
    }

private:
    const MIDIEndpointRef fEndpoint;
    const SInt32 fUid;
    MIDIPortRef fPort = 0;
    alignas(MIDIPacketList) std::array<uint8_t, 65536> fStorage{};
};

class CoreMidiDevices final : public DeviceType {
public:
    std::unique_ptr<Input> openInput(const std::string& id, std::string& error) override
    {
        error.clear();
        if (processClient(error) == 0)
            return nullptr;
        SInt32 uid = 0;
        const auto endpoint = findEndpoint(id, Direction::Input, uid);
        if (endpoint == 0)
        {
            error = "CoreMIDI input is unavailable";
            return nullptr;
        }
        std::unique_ptr<CoreMidiInput> input(new CoreMidiInput(endpoint, uid));
        if (!input->connect(error))
            return nullptr;
        return input;
    }

    std::unique_ptr<Output> openOutput(const std::string& id, std::string& error) override
    {
        error.clear();
        const auto client = processClient(error);
        if (client == 0)
            return nullptr;
        SInt32 uid = 0;
        const auto endpoint = findEndpoint(id, Direction::Output, uid);
        if (endpoint == 0)
        {
            error = "CoreMIDI output is unavailable";
            return nullptr;
        }
        std::unique_ptr<CoreMidiOutputPort> port(new CoreMidiOutputPort(endpoint, uid));
        if (!port->open(client, error))
            return nullptr;
        return makeScheduledOutput(std::move(port), error);
    }

protected:
    bool scan(std::vector<DeviceInfo>& devices, std::string& error) override
    {
        if (processClient(error) == 0)
            return false;
        for (const auto direction : {Direction::Input, Direction::Output})
        {
            forEachEndpoint(direction, [&](MIDIEndpointRef endpoint, SInt32 uid) {
                auto id = endpointId(uid);
                auto name = stringProperty(endpoint, kMIDIPropertyDisplayName);
                if (name.empty())
                    name = stringProperty(endpoint, kMIDIPropertyName);
                if (name.empty())
                {
                    // The endpoint can go away on another thread after its ID was read.
                    if (!endpointMatches(endpoint, uid))
                        return true;
                    name = id;
                }
                devices.push_back({std::move(id), std::move(name), direction});
                return true;
            });
        }
        return true;
    }
};

} // namespace

std::unique_ptr<DeviceType> makeCoreMidi()
{
    return std::unique_ptr<DeviceType>(new CoreMidiDevices);
}

} // namespace detail
} // namespace Midi
END_NAMESPACE_DAF
