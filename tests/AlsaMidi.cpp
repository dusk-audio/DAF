// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#include "../midi/MidiDevice.hpp"

#include <alsa/asoundlib.h>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <unistd.h>

namespace {

using namespace DAF_NAMESPACE::Midi;
using Sequence = std::unique_ptr<snd_seq_t, decltype(&snd_seq_close)>;
using namespace std::chrono;

void require(bool condition, const std::string& message)
{
    if (!condition)
        throw std::runtime_error(message);
}

int checkAlsa(int result, const char* operation)
{
    if (result < 0)
        throw std::runtime_error(std::string(operation) + ": " + snd_strerror(result));
    return result;
}

template<class Predicate>
void waitFor(Predicate done, const char* description)
{
    const auto deadline = steady_clock::now() + seconds(3);
    while (!done())
    {
        require(steady_clock::now() < deadline, description);
        std::this_thread::sleep_for(milliseconds(1));
    }
}

Sequence makeClient(const std::string& name)
{
    snd_seq_t* raw = nullptr;
    checkAlsa(snd_seq_open(&raw, "default", SND_SEQ_OPEN_DUPLEX, SND_SEQ_NONBLOCK), "Open sequencer fixture");
    Sequence seq(raw, snd_seq_close);
    checkAlsa(snd_seq_set_client_name(seq.get(), name.c_str()), "Name sequencer fixture");
    return seq;
}

int makePort(snd_seq_t* seq, unsigned extraType = 0)
{
    return checkAlsa(snd_seq_create_simple_port(seq, "Duplex: MIDI",
        SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ | SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE,
        SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION | extraType), "Create sequencer fixture port");
}

int enableArrivalTimestamps(snd_seq_t* seq, int port)
{
    const int queue = checkAlsa(snd_seq_alloc_queue(seq), "Allocate the fixture's timestamp queue");
    checkAlsa(snd_seq_start_queue(seq, queue, nullptr), "Start the fixture's timestamp queue");
    checkAlsa(snd_seq_drain_output(seq), "Flush the fixture's timestamp queue start");

    snd_seq_port_info_t* info;
    snd_seq_port_info_alloca(&info);
    checkAlsa(snd_seq_get_port_info(seq, port, info), "Get the fixture's MIDI port info");
    snd_seq_port_info_set_timestamping(info, 1);
    snd_seq_port_info_set_timestamp_real(info, 1);
    snd_seq_port_info_set_timestamp_queue(info, queue);
    checkAlsa(snd_seq_set_port_info(seq, port, info), "Timestamp incoming MIDI events");
    return queue;
}

uint64_t toNanoseconds(const snd_seq_real_time_t& time)
{
    return uint64_t(time.tv_sec) * 1000000000 + time.tv_nsec;
}

std::string deviceId(DeviceType& type, const std::string& name, Direction direction)
{
    std::string error;
    const auto ports = type.devices(error);
    require(error.empty(), error);
    const auto endpoint = std::find_if(ports.begin(), ports.end(), [&](const DeviceInfo& info) {
        return info.name == name && info.direction == direction;
    });
    require(endpoint != ports.end(), "ALSA virtual port not found: " + name);
    return endpoint->id;
}

snd_seq_addr_t testSubscriber(snd_seq_t* seq, int port, snd_seq_query_subs_type_t type = SND_SEQ_QUERY_SUBS_READ)
{
    snd_seq_query_subscribe_t* query;
    snd_seq_query_subscribe_alloca(&query);
    snd_seq_query_subscribe_set_client(query, snd_seq_client_id(seq));
    snd_seq_query_subscribe_set_port(query, port);
    snd_seq_query_subscribe_set_type(query, type);
    checkAlsa(snd_seq_query_port_subscribers(seq, query), "Find the fixture's DAF MIDI subscription");
    require(snd_seq_query_subscribe_get_num_subs(query) == 1, "Unexpected fixture subscription");
    return *snd_seq_query_subscribe_get_addr(query);
}

void inject(snd_seq_t* seq, int port, snd_seq_addr_t dest, snd_seq_event_t& event)
{
    snd_seq_ev_set_source(&event, static_cast<unsigned char>(port));
    snd_seq_ev_set_dest(&event, dest.client, dest.port);
    snd_seq_ev_set_direct(&event);
    checkAlsa(snd_seq_event_output_direct(seq, &event), "Inject MIDI into DAF input");
}

Message readInput(Input& input)
{
    Message message;
    waitFor([&] { return input.read(message); }, "Timed out waiting for DAF MIDI input");
    return message;
}

struct ReceivedOutput {
    std::vector<uint8_t> bytes;
    uint64_t firstTimeNs = 0;
    uint64_t lastTimeNs = 0;
};

ReceivedOutput readOutput(snd_seq_t* seq, snd_midi_event_t* codec, std::size_t size)
{
    ReceivedOutput output;
    waitFor([&] {
        while (output.bytes.size() < size)
        {
            snd_seq_event_t* event = nullptr;
            const int result = snd_seq_event_input(seq, &event);
            if (result == -EAGAIN || result == -EINTR)
                return false;
            checkAlsa(result, "Read native MIDI output");
            require((event->flags & SND_SEQ_TIME_STAMP_MASK) == SND_SEQ_TIME_STAMP_REAL,
                    "No ALSA arrival timestamp on received MIDI output");
            output.lastTimeNs = toNanoseconds(event->time.time);
            if (output.bytes.empty())
                output.firstTimeNs = output.lastTimeNs;
            if (event->type == SND_SEQ_EVENT_SYSEX)
            {
                const auto* data = static_cast<const uint8_t*>(event->data.ext.ptr);
                output.bytes.insert(output.bytes.end(), data, data + event->data.ext.len);
            }
            else
            {
                uint8_t data[16];
                const long length = snd_midi_event_decode(codec, data, sizeof(data), event);
                if (length > 0)
                    output.bytes.insert(output.bytes.end(), data, data + length);
            }
            require(output.bytes.size() <= size, "Native MIDI output exceeded the expected size");
        }
        return true;
    }, "Timed out waiting for native MIDI output");
    return output;
}

void testPacedOutput(DeviceType& type, snd_midi_event_t* codec, const Message& longSysex)
{
    const std::string clientName = "DAF ALSA hardware pacing " + std::to_string(getpid());
    auto seq = makeClient(clientName);
    const int port = makePort(seq.get(), SND_SEQ_PORT_TYPE_HARDWARE);
    enableArrivalTimestamps(seq.get(), port);
    std::string error;
    auto output = type.openOutput(deviceId(type, clientName + " - Duplex: MIDI", Direction::Output), error);
    require(output != nullptr, "Open hardware-paced fixture output: " + error);

    Message sysex;
    sysex.bytes.assign(2048, 0x42);
    sysex.bytes.front() = 0xf0;
    sysex.bytes.back() = 0xf7;
    Message note;
    note.bytes = {0x90, 60, 100};
    require(output->send(sysex, error), "Queue hardware-paced SysEx: " + error);
    require(output->send(note, error), "Queue note after hardware-paced SysEx: " + error);
    const auto receivedSysex = readOutput(seq.get(), codec, sysex.bytes.size());
    const auto receivedNote = readOutput(seq.get(), codec, note.bytes.size());
    // Each 1024-byte chunk takes 327.68 ms at the MIDI DIN rate.
    constexpr uint64_t minChunkTimeNs = 320000000;
    require(receivedSysex.bytes == sysex.bytes && receivedNote.bytes == note.bytes &&
            receivedSysex.lastTimeNs >= receivedSysex.firstTimeNs + minChunkTimeNs &&
            receivedNote.firstTimeNs >= receivedSysex.lastTimeNs + minChunkTimeNs,
            "Hardware-paced output did not reserve wire time for each SysEx chunk");

    require(output->send(longSysex, error), "Queue SysEx before hardware-paced endpoint removal: " + error);
    const auto prefix = readOutput(seq.get(), codec, 1024);
    require(std::equal(prefix.bytes.begin(), prefix.bytes.end(), longSysex.bytes.begin()),
            "Hardware-paced output altered the first SysEx chunk");
    seq.reset();
    waitFor([&] { return output->needsReconnect(); }, "ALSA did not report a route lost mid-SysEx");
}

void runTest()
{
    std::string error;
    auto type = DeviceType::create(Backend::ALSA, error);
    require(type != nullptr, error);
    require(!type->pollDeviceChanges(error) && error.empty(), "Could not establish the ALSA device baseline: " + error);
    const std::string clientName = "DAF ALSA test " + std::to_string(getpid());
    const std::string deviceName = clientName + " - Duplex: MIDI";
    auto seq = makeClient(clientName);
    const int port = makePort(seq.get());
    const int queue = enableArrivalTimestamps(seq.get(), port);
    const int originalClient = snd_seq_client_id(seq.get());
    checkAlsa(snd_seq_set_client_pool_input(seq.get(), 2000), "Allocate the fixture's receive buffer");
    require(type->pollDeviceChanges(error), "ALSA device addition was not reported: " + error);
    const std::string inputId = deviceId(*type, deviceName, Direction::Input);
    const std::string outputId = deviceId(*type, deviceName, Direction::Output);
    auto duplicate = makeClient(clientName);
    makePort(duplicate.get());
    require(!type->openInput(inputId, error) && error.find("ambiguous") != std::string::npos,
            "ALSA opened an ambiguous input ID");
    duplicate.reset();

    auto input = type->openInput(inputId, error);
    require(input != nullptr, "Open fixture input: " + error);
    auto output = type->openOutput(outputId, error);
    require(output != nullptr, "Open fixture output: " + error);
    require(!type->pollDeviceChanges(error) && error.empty(), "DAF's private ports were exposed: " + error);

    const snd_seq_addr_t dest = testSubscriber(seq.get(), port);
    const snd_seq_addr_t source = testSubscriber(seq.get(), port, SND_SEQ_QUERY_SUBS_WRITE);
    auto unrelated = makeClient("DAF ALSA route constraint test");
    const int unrelatedPort = makePort(unrelated.get());
    require(snd_seq_connect_from(unrelated.get(), unrelatedPort, source.client, source.port) < 0,
            "An unrelated ALSA port could subscribe to the DAF output");
    require(snd_seq_connect_to(unrelated.get(), unrelatedPort, dest.client, dest.port) < 0,
            "An unrelated ALSA port could subscribe to the DAF input");
    unrelated.reset();

    const uint64_t beforeInput = hostTimeNs();
    uint8_t first[] = {0xf0, 0x01};
    uint8_t last[] = {0x02, 0xf7};
    snd_seq_event_t packet{};
    snd_seq_ev_set_sysex(&packet, sizeof(first), first);
    inject(seq.get(), port, dest, packet);
    packet = {};
    packet.type = SND_SEQ_EVENT_CLOCK;
    inject(seq.get(), port, dest, packet);
    snd_seq_ev_set_sysex(&packet, sizeof(last), last);
    inject(seq.get(), port, dest, packet);
    const auto clock = readInput(*input);
    const auto sysex = readInput(*input);
    require(clock.bytes == std::vector<uint8_t>({0xf8}), "Interleaved MIDI clock was lost");
    require(sysex.bytes == std::vector<uint8_t>({0xf0, 1, 2, 0xf7}), "Split native SysEx did not reassemble");
    require(sysex.hostTimeNs >= beforeInput && sysex.hostTimeNs <= clock.hostTimeNs &&
            clock.hostTimeNs <= hostTimeNs() && input->droppedPackets() == 0,
            "Native MIDI input timestamp or loss counter was incorrect");

    snd_midi_event_t* rawCodec = nullptr;
    checkAlsa(snd_midi_event_new(0, &rawCodec), "Initialize fixture MIDI decoder");
    const std::unique_ptr<snd_midi_event_t, decltype(&snd_midi_event_free)> codec(rawCodec, snd_midi_event_free);
    snd_midi_event_no_status(codec.get(), 1);
    Message note;
    note.bytes = {0x90, 60, 100};
    snd_seq_queue_status_t* queueStatus;
    snd_seq_queue_status_alloca(&queueStatus);
    checkAlsa(snd_seq_get_queue_status(seq.get(), queue, queueStatus), "Sample the fixture's timestamp queue");
    // Sample host time after the kernel clock so a delay between reads makes
    // the earliest expected arrival conservative. Allow 5 ms of timer jitter.
    const uint64_t delayNs = 50000000;
    note.hostTimeNs = hostTimeNs() + delayNs;
    const uint64_t earliestArrivalNs = toNanoseconds(*snd_seq_queue_status_get_real_time(queueStatus)) +
                                       delayNs - 5000000;
    require(output->send(note, error), "Queue MIDI note: " + error);
    const auto receivedNote = readOutput(seq.get(), codec.get(), note.bytes.size());
    require(receivedNote.bytes == note.bytes && receivedNote.firstTimeNs >= earliestArrivalNs,
            "Scheduled ALSA note was wrong or arrived early");

    // A jittery second block releases the first one's note and sustain pedal.
    // Verify the wire order, including an earlier release from another stream.
    Message down, up, off, other;
    down.bytes = std::vector<uint8_t>{0xb0, 64, 127};
    up.bytes = std::vector<uint8_t>{0xb0, 64, 0};
    off.bytes = std::vector<uint8_t>{0x80, 60, 0};
    other.bytes = std::vector<uint8_t>{0x81, 62, 0};
    down.hostTimeNs = hostTimeNs() + 51000000;
    up.hostTimeNs = off.hostTimeNs = down.hostTimeNs - 1000000;
    other.hostTimeNs = down.hostTimeNs - 2000000;
    require(output->sendBatch(1, {down}, error) == BatchResult::Queued &&
            output->sendBatch(1, {off, up}, error) == BatchResult::Queued &&
            output->sendBatch(2, {other}, error) == BatchResult::Queued, "Schedule ALSA batches: " + error);
    for (const Message* expected : {&other, &down, &off, &up})
        require(readOutput(seq.get(), codec.get(), expected->bytes.size()).bytes == expected->bytes,
                "ALSA delivered the batched note-offs and pedal events out of order");

    Message longSysex;
    longSysex.bytes.assign(maxMessageSize, 0x42);
    longSysex.bytes.front() = 0xf0;
    longSysex.bytes.back() = 0xf7;
    for (std::size_t i = 0; i < longSysex.bytes.size(); i += 1024)
    {
        snd_seq_ev_set_sysex(&packet, 1024, longSysex.bytes.data() + i);
        inject(seq.get(), port, dest, packet);
        std::this_thread::sleep_for(milliseconds(1));
    }
    require(readInput(*input).bytes == longSysex.bytes && input->droppedPackets() == 0,
            "ALSA altered maximum size SysEx input");
    require(output->send(longSysex, error), "Queue maximum size SysEx: " + error);
    require(readOutput(seq.get(), codec.get(), longSysex.bytes.size()).bytes == longSysex.bytes,
            "ALSA altered maximum size SysEx");
    testPacedOutput(*type, codec.get(), longSysex);

    seq.reset();
    waitFor([&] { return input->needsReconnect(); }, "ALSA input did not report a removed endpoint");
    require(type->pollDeviceChanges(error), "ALSA device removal was not reported: " + error);
    auto decoy = makeClient("DAF ALSA test address reservation");
    makePort(decoy.get());
    auto reopened = makeClient(clientName);
    const int reopenedPort = makePort(reopened.get());
    require(snd_seq_client_id(reopened.get()) != originalClient, "Expected a new ALSA client address");
    require(type->pollDeviceChanges(error), "ALSA endpoint return was not reported: " + error);
    require(deviceId(*type, deviceName, Direction::Input) == inputId &&
            deviceId(*type, deviceName, Direction::Output) == outputId,
            "ALSA MIDI endpoint ID depended on the current sequencer address");
    require(output->send(note, error), "Queue a message after removing the native output endpoint: " + error);
    waitFor([&] { return output->needsReconnect(); }, "ALSA output did not report the lost subscription");
    auto reconnected = type->openInput(inputId, error);
    require(reconnected != nullptr, "Could not reconnect with the same ALSA MIDI endpoint ID: " + error);
    checkAlsa(snd_seq_delete_simple_port(reopened.get(), reopenedPort), "Remove the fixture's MIDI port");
    waitFor([&] { return reconnected->needsReconnect(); }, "ALSA input did not report a removed port");
}

} // namespace

int main()
{
    if (access("/dev/snd/seq", R_OK | W_OK) != 0)
    {
        std::cout << "ALSA sequencer device is unavailable\n";
        return 77;
    }
    try
    {
        runTest();
        std::cout << "ALSA MIDI virtual duplex test passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
