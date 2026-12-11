// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#include "MidiBackends.hpp"

#include <alsa/asoundlib.h>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <mutex>
#include <poll.h>
#include <sys/eventfd.h>
#include <thread>
#include <unistd.h>

START_NAMESPACE_DAF
namespace Midi {
namespace detail {
namespace {

using Sequence = std::unique_ptr<snd_seq_t, decltype(&snd_seq_close)>;
using Codec = std::unique_ptr<snd_midi_event_t, decltype(&snd_midi_event_free)>;

bool checkAlsa(int result, const char* operation, std::string& error)
{
    if (result >= 0)
        return true;
    error = std::string(operation) + ": " + snd_strerror(result);
    return false;
}

Sequence openSequence(int streams, std::string& error)
{
    snd_seq_t* raw = nullptr;
    const int result = snd_seq_open(&raw, "default", streams, SND_SEQ_NONBLOCK);
    return Sequence(checkAlsa(result, "Open ALSA sequencer", error) ? raw : nullptr, snd_seq_close);
}

Codec makeCodec(std::size_t size, std::string& error)
{
    snd_midi_event_t* raw = nullptr;
    const int result = snd_midi_event_new(size, &raw);
    return Codec(checkAlsa(result, "Create ALSA MIDI byte codec", error) ? raw : nullptr, snd_midi_event_free);
}

bool sameAddress(snd_seq_addr_t a, snd_seq_addr_t b) noexcept
{
    return a.client == b.client && a.port == b.port;
}

struct Endpoint {
    DeviceInfo info;
    snd_seq_addr_t address;
};

std::string idPart(const std::string& name)
{
    return std::to_string(name.size()) + ":" + name;
}

bool discover(snd_seq_t* seq, std::vector<Endpoint>& endpoints, std::string& error)
{
    snd_seq_client_info_t* clientInfo;
    snd_seq_client_info_alloca(&clientInfo);
    snd_seq_port_info_t* portInfo;
    snd_seq_port_info_alloca(&portInfo);

    snd_seq_client_info_set_client(clientInfo, -1);
    int clientResult;
    while ((clientResult = snd_seq_query_next_client(seq, clientInfo)) >= 0)
    {
        const int client = snd_seq_client_info_get_client(clientInfo);
        if (client == SND_SEQ_CLIENT_SYSTEM || client == snd_seq_client_id(seq))
            continue;

        const std::string clientName = snd_seq_client_info_get_name(clientInfo);
        std::string cardName;
        if (snd_seq_client_info_get_type(clientInfo) == SND_SEQ_KERNEL_CLIENT)
        {
            const int card = snd_seq_client_info_get_card(clientInfo);
            if (card >= 0)
            {
                std::ifstream id("/sys/class/sound/card" + std::to_string(card) + "/id");
                std::getline(id, cardName);
            }
        }
        const std::string clientKey = "alsa-seq:" + idPart(cardName) + idPart(clientName);
        snd_seq_port_info_set_client(portInfo, client);
        snd_seq_port_info_set_port(portInfo, -1);
        int portResult;
        while ((portResult = snd_seq_query_next_port(seq, portInfo)) >= 0)
        {
            const unsigned caps = snd_seq_port_info_get_capability(portInfo);
            if (caps & SND_SEQ_PORT_CAP_NO_EXPORT)
                continue;

            constexpr unsigned source = SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ;
            constexpr unsigned sink = SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE;
            if ((caps & source) != source && (caps & sink) != sink)
                continue;

            const std::string portName = snd_seq_port_info_get_name(portInfo);
            const std::string id = clientKey + idPart(portName);
            const std::string name = clientName == portName ? clientName : clientName + " - " + portName;
            const snd_seq_addr_t address{
                static_cast<unsigned char>(client),
                static_cast<unsigned char>(snd_seq_port_info_get_port(portInfo))
            };
            if ((caps & source) == source)
                endpoints.push_back({{id, name, Direction::Input}, address});
            if ((caps & sink) == sink)
                endpoints.push_back({{id, name, Direction::Output}, address});
        }
        if (portResult != -ENOENT && !checkAlsa(portResult, "Enumerate ALSA sequencer ports", error))
            return false;
    }
    return clientResult == -ENOENT || checkAlsa(clientResult, "Enumerate ALSA sequencer clients", error);
}

bool resolve(snd_seq_t* seq, const std::string& id, Direction direction,
             snd_seq_addr_t& address, std::string& error)
{
    std::vector<Endpoint> endpoints;
    if (!discover(seq, endpoints, error))
        return false;

    bool found = false;
    for (const auto& entry : endpoints)
    {
        if (entry.info.id != id || entry.info.direction != direction)
            continue;
        // ALSA does not supply a persistent identity for equally named application ports.
        if (found)
        {
            error = "ALSA MIDI endpoint has an ambiguous client and port name";
            return false;
        }
        address = entry.address;
        found = true;
    }
    if (!found)
        error = "ALSA MIDI endpoint is unavailable";
    return found;
}

int subscriptionStatus(snd_seq_t* seq, snd_seq_addr_t source, snd_seq_addr_t destination)
{
    snd_seq_port_subscribe_t* subscription;
    snd_seq_port_subscribe_alloca(&subscription);
    snd_seq_port_subscribe_set_sender(subscription, &source);
    snd_seq_port_subscribe_set_dest(subscription, &destination);
    return snd_seq_get_port_subscription(seq, subscription);
}

bool verifyEndpoint(snd_seq_t* seq, const std::string& id, Direction direction,
                    snd_seq_addr_t source, snd_seq_addr_t destination, std::string& error)
{
    // The endpoint could have disappeared and its native address been reused
    // between resolution and subscription. Confirm the ID on the new route.
    snd_seq_addr_t current{};
    if (!resolve(seq, id, direction, current, error))
        return false;
    if (!sameAddress(current, direction == Direction::Input ? source : destination))
    {
        error = "ALSA MIDI endpoint changed while opening";
        return false;
    }
    return checkAlsa(subscriptionStatus(seq, source, destination), "ALSA MIDI subscription was lost", error);
}

class AlsaInput final : public QueuedInput {
public:
    AlsaInput(Sequence seq, Codec codec, snd_seq_addr_t source)
        : fSequence(std::move(seq)), fCodec(std::move(codec)), fSource(source) {}

    ~AlsaInput() override
    {
        if (fWorker.joinable())
        {
            fClosing.store(true, std::memory_order_release);
            const uint64_t wake = 1;
            while (write(fWake, &wake, sizeof(wake)) == -1 && errno == EINTR) {}
            fWorker.join();
        }
        if (fWake >= 0)
            close(fWake);
    }

    bool start(const std::string& id, std::string& error)
    {
        snd_seq_t* const seq = fSequence.get();
        // A native packet and its ALSA header must fit in one input-buffer read.
        // The kernel's separate receive pool can reject a single 65,536-byte
        // SysEx event before handle() sees it, regardless of the read buffer size.
        // Send large messages in fragments for reassembly by the MIDI decoder.
        if (!checkAlsa(snd_seq_set_input_buffer_size(seq, maxMessageSize + 4096),
                       "Allocate ALSA sequencer input buffer", error) ||
            !checkAlsa(snd_seq_set_client_pool_input(seq, 2000),
                       "Allocate ALSA sequencer input pool", error))
            return false;

        const int port = snd_seq_create_simple_port(seq, "Input",
            SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_NO_EXPORT,
            SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
        if (!checkAlsa(port, "Create ALSA MIDI input port", error))
            return false;
        fDestination = {static_cast<unsigned char>(snd_seq_client_id(seq)), static_cast<unsigned char>(port)};
        if (!checkAlsa(snd_seq_connect_from(seq, port, SND_SEQ_CLIENT_SYSTEM, SND_SEQ_PORT_SYSTEM_ANNOUNCE),
                       "Subscribe to ALSA sequencer announcements", error) ||
            !checkAlsa(snd_seq_connect_from(seq, port, fSource.client, fSource.port),
                       "Subscribe to ALSA MIDI input", error) ||
            !verifyEndpoint(seq, id, Direction::Input, fSource, fDestination, error))
            return false;

        const int count = snd_seq_poll_descriptors_count(seq, POLLIN);
        if (count <= 0)
            return checkAlsa(count ? count : -ENODEV, "Find ALSA sequencer input descriptors", error);
        fWake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        if (fWake < 0)
            return checkAlsa(-errno, "Create ALSA MIDI wake descriptor", error);

        fPoll.resize(static_cast<std::size_t>(count));
        const int filled = snd_seq_poll_descriptors(seq, fPoll.data(), static_cast<unsigned>(count), POLLIN);
        if (filled <= 0)
            return checkAlsa(filled ? filled : -ENODEV, "Read ALSA sequencer input descriptors", error);
        fPoll.resize(static_cast<std::size_t>(filled));
        fPoll.push_back({fWake, POLLIN, 0});
        fWorker = std::thread(&AlsaInput::run, this);
        return true;
    }

private:
    bool handle(const snd_seq_event_t& event) noexcept
    {
        if (event.source.client == SND_SEQ_CLIENT_SYSTEM &&
            event.source.port == SND_SEQ_PORT_SYSTEM_ANNOUNCE)
        {
            if (event.type == SND_SEQ_EVENT_CLIENT_EXIT)
                return event.data.addr.client != fSource.client;
            if (event.type == SND_SEQ_EVENT_PORT_EXIT)
                return !sameAddress(event.data.addr, fSource);
            if (event.type == SND_SEQ_EVENT_PORT_UNSUBSCRIBED)
                return !sameAddress(event.data.connect.sender, fSource) ||
                       !sameAddress(event.data.connect.dest, fDestination);
            return true;
        }
        if (!sameAddress(event.source, fSource))
            return true;

        const uint64_t time = hostTimeNs();
        if (event.type == SND_SEQ_EVENT_SYSEX)
        {
            if ((event.flags & SND_SEQ_EVENT_LENGTH_MASK) == SND_SEQ_EVENT_LENGTH_VARIABLE &&
                event.data.ext.len != 0)
                pushBytes(static_cast<const uint8_t*>(event.data.ext.ptr), event.data.ext.len, time);
            else
                noteDroppedPacket();
        }
        else
        {
            uint8_t bytes[16];
            const long size = snd_midi_event_decode(fCodec.get(), bytes, sizeof(bytes), &event);
            if (size > 0)
                pushBytes(bytes, static_cast<std::size_t>(size), time);
            else if (size < 0 && size != -ENOENT)
                noteDroppedPacket();
        }
        return true;
    }

    void run() noexcept
    {
        snd_seq_t* const seq = fSequence.get();
        snd_seq_port_subscribe_t* subscription;
        snd_seq_port_subscribe_alloca(&subscription);
        snd_seq_port_subscribe_set_sender(subscription, &fSource);
        snd_seq_port_subscribe_set_dest(subscription, &fDestination);

        while (!fClosing.load(std::memory_order_acquire))
        {
            const int ready = poll(fPoll.data(), fPoll.size(), -1);
            if (ready < 0 && errno == EINTR)
                continue;
            if (fPoll.back().revents)
                return;
            unsigned short events = 0;
            if (ready < 0 ||
                snd_seq_poll_descriptors_revents(seq, fPoll.data(), static_cast<unsigned>(fPoll.size() - 1), &events) < 0 ||
                (events & (POLLERR | POLLHUP | POLLNVAL)))
                break;

            while (!fClosing.load(std::memory_order_acquire))
            {
                snd_seq_event_t* event = nullptr;
                const int result = snd_seq_event_input(seq, &event);
                if (result == -EAGAIN)
                    break;
                if (result == -ENOSPC)
                {
                    noteDroppedPacket();
                    // Announcements can also be lost on overrun. Verify the existing route.
                    if (snd_seq_get_port_subscription(seq, subscription) >= 0)
                        continue;
                }
                if (result == -EINTR)
                    continue;
                if (result < 0 || (event && !handle(*event)))
                {
                    markDisconnected();
                    return;
                }
            }
        }
        if (!fClosing.load(std::memory_order_relaxed))
            markDisconnected();
    }

    Sequence fSequence;
    Codec fCodec;
    snd_seq_addr_t fSource, fDestination{};
    int fWake = -1;
    std::vector<pollfd> fPoll;
    std::atomic<bool> fClosing{false};
    std::thread fWorker;
};

class AlsaOutput final : public OutputPort {
public:
    AlsaOutput(Sequence seq, Codec codec, snd_seq_addr_t source, snd_seq_addr_t destination, bool paceHardware)
        : fSequence(std::move(seq)), fCodec(std::move(codec)), fSource(source), fDestination(destination),
          fPaceHardware(paceHardware) {}

    void cancelPending() noexcept override
    {
        {
            const std::lock_guard<std::mutex> lock(fMutex);
            fCancelled = true;
        }
        fReady.notify_one();
    }

    bool transmit(const uint8_t* bytes, std::size_t size, std::string& error) override
    {
        using namespace std::chrono;
        std::unique_lock<std::mutex> lock(fMutex);
        snd_midi_event_reset_encode(fCodec.get());
        while (size)
        {
            if (fReady.wait_until(lock, fNextOutput, [this] { return fCancelled; }) || !checkRoute(error))
                return false;

            snd_seq_event_t event{};
            const long encoded = snd_midi_event_encode(fCodec.get(), bytes, static_cast<long>(size), &event);
            if (encoded <= 0 || event.type == SND_SEQ_EVENT_NONE)
            {
                error = "ALSA could not encode the complete MIDI message";
                return false;
            }
            snd_seq_ev_set_source(&event, fSource.port);
            // A removed subscription cannot forward any of the remaining message
            // to a replacement endpoint that reuses its numeric address.
            snd_seq_ev_set_subs(&event);
            snd_seq_ev_set_direct(&event);
            if (!checkAlsa(snd_seq_event_output_direct(fSequence.get(), &event),
                           "Send ALSA MIDI event", error))
                return false;
            bytes += encoded;
            size -= static_cast<std::size_t>(encoded);
            if (fPaceHardware)
            {
                // ALSA's RawMIDI bridge can discard writes that overfill its ring.
                // A DIN byte takes 10 bits at 31,250 bit/s. Budget that wire time
                // across both SysEx chunks and consecutive MIDI messages.
                fNextOutput = steady_clock::now() + microseconds(320) * encoded;
            }
            else if (size)
            {
                // Let software destinations drain their sequencer FIFO.
                fNextOutput = steady_clock::now() + milliseconds(1);
            }
        }
        // Direct writes can succeed with zero subscribers. Check again after
        // the last chunk in case the route disappeared during that write.
        return checkRoute(error);
    }

private:
    bool checkRoute(std::string& error) const
    {
        return checkAlsa(subscriptionStatus(fSequence.get(), fSource, fDestination),
                         "ALSA MIDI output subscription was lost", error);
    }

    Sequence fSequence;
    Codec fCodec;
    snd_seq_addr_t fSource, fDestination;
    const bool fPaceHardware;
    std::mutex fMutex;
    std::condition_variable fReady;
    std::chrono::steady_clock::time_point fNextOutput;
    bool fCancelled = false;
};

class AlsaDeviceType final : public DeviceType {
public:
    std::unique_ptr<Input> openInput(const std::string& id, std::string& error) override
    {
        error.clear();
        auto seq = openSequence(SND_SEQ_OPEN_INPUT, error);
        snd_seq_addr_t source{};
        if (!seq || !resolve(seq.get(), id, Direction::Input, source, error) ||
            !checkAlsa(snd_seq_set_client_name(seq.get(), "DAF MIDI input"), "Name ALSA MIDI input", error))
            return {};
        auto codec = makeCodec(0, error);
        if (!codec)
            return {};
        snd_midi_event_no_status(codec.get(), 1);
        try
        {
            std::unique_ptr<AlsaInput> input(new AlsaInput(std::move(seq), std::move(codec), source));
            if (input->start(id, error))
                return std::unique_ptr<Input>(input.release());
        }
        catch (const std::exception& exception)
        {
            error = exception.what();
        }
        return {};
    }

    std::unique_ptr<Output> openOutput(const std::string& id, std::string& error) override
    {
        error.clear();
        auto seq = openSequence(SND_SEQ_OPEN_OUTPUT, error);
        snd_seq_addr_t destination{};
        if (!seq || !resolve(seq.get(), id, Direction::Output, destination, error) ||
            !checkAlsa(snd_seq_set_client_name(seq.get(), "DAF MIDI output"), "Name ALSA MIDI output", error))
            return {};
        // The codec splits long SysEx into bounded ALSA variable events.
        auto codec = makeCodec(1024, error);
        if (!codec)
            return {};
        const int port = snd_seq_create_simple_port(seq.get(), "Output",
            SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_NO_EXPORT,
            SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
        if (!checkAlsa(port, "Create ALSA MIDI output port", error) ||
            !checkAlsa(snd_seq_connect_to(seq.get(), port, destination.client, destination.port),
                       "Subscribe to ALSA MIDI output", error))
            return {};
        const snd_seq_addr_t source{static_cast<unsigned char>(snd_seq_client_id(seq.get())),
                                    static_cast<unsigned char>(port)};
        try
        {
            if (!verifyEndpoint(seq.get(), id, Direction::Output, source, destination, error))
                return {};
            snd_seq_port_info_t* info;
            snd_seq_port_info_alloca(&info);
            if (!checkAlsa(snd_seq_get_any_port_info(seq.get(), destination.client, destination.port, info),
                           "Get ALSA MIDI output port info", error))
                return {};
            const bool paceHardware = (snd_seq_port_info_get_type(info) & SND_SEQ_PORT_TYPE_HARDWARE) != 0;
            std::unique_ptr<OutputPort> output(new AlsaOutput(std::move(seq), std::move(codec), source, destination,
                                                            paceHardware));
            return makeScheduledOutput(std::move(output), error);
        }
        catch (const std::exception& exception)
        {
            error = exception.what();
            return {};
        }
    }

protected:
    bool scan(std::vector<DeviceInfo>& devices, std::string& error) override
    {
        auto seq = openSequence(SND_SEQ_OPEN_INPUT, error);
        std::vector<Endpoint> endpoints;
        if (!seq || !discover(seq.get(), endpoints, error))
            return false;
        for (auto& endpoint : endpoints)
            devices.push_back(std::move(endpoint.info));
        return true;
    }
};

} // namespace

std::unique_ptr<DeviceType> makeAlsaMidi()
{
    return std::unique_ptr<DeviceType>(new AlsaDeviceType);
}

} // namespace detail
} // namespace Midi
END_NAMESPACE_DAF
