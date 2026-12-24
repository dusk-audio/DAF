// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#include "midi/src/MidiBackends.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <limits>
#include <mutex>
#include <thread>
#include <utility>

namespace Midi = DAF_NAMESPACE::Midi;
namespace {

bool expect(bool condition, const char* message)
{
    if (!condition)
        std::cerr << message << '\n';
    return condition;
}

class TestInput : public Midi::detail::QueuedInput {
public:
    bool append(std::initializer_list<uint8_t> bytes, uint64_t time)
    {
        return pushBytes(bytes.begin(), bytes.size(), time);
    }

    bool append(const std::vector<uint8_t>& bytes, uint64_t time)
    {
        return pushBytes(bytes.data(), bytes.size(), time);
    }

    using QueuedInput::markDisconnected;
    using QueuedInput::noteDroppedPacket;
};

bool readIs(Midi::Input& input, std::initializer_list<uint8_t> bytes, uint64_t time)
{
    Midi::Message message;
    return input.read(message) && message.hostTimeNs == time && message.bytes == std::vector<uint8_t>(bytes);
}

bool decodeInput()
{
    TestInput input;
    Midi::Message message;
    if (!expect(input.append({0x90, 60}, 10) && !input.read(message) &&
                input.append({0xf8, 100, 61, 99, 0xf2, 1}, 20) &&
                readIs(input, {0xf8}, 20) && readIs(input, {0x90, 60, 100}, 10) &&
                readIs(input, {0x90, 61, 99}, 20) && !input.read(message) &&
                input.append({2, 62, 95, 0xc1, 4, 5}, 30) &&
                readIs(input, {0xf2, 1, 2}, 20) && readIs(input, {0xc1, 4}, 30) &&
                readIs(input, {0xc1, 5}, 30) && !input.read(message),
                "Partial messages, running status, system common and real-time decoding"))
        return false;

    if (!expect(input.append({0xf0, 0x7d, 1}, 40) && input.append({0xfa, 2, 0xf7}, 41) &&
                readIs(input, {0xfa}, 41) && readIs(input, {0xf0, 0x7d, 1, 2, 0xf7}, 40),
                "Fragmented SysEx with an interleaved real-time event"))
        return false;
    if (!expect(input.append({0xf0, 0x7d, 3, 0xc0, 7}, 42) &&
                readIs(input, {0xf0, 0x7d, 3, 0xf7}, 42) && readIs(input, {0xc0, 7}, 42),
                "A new status ends SysEx and begins the next message"))
        return false;

    std::vector<uint8_t> maximum(Midi::maxMessageSize, 3);
    maximum.front() = 0xf0;
    maximum.back() = 0xf7;
    if (!expect(input.append(maximum, 50) && input.read(message) && message.hostTimeNs == 50 &&
                message.bytes == maximum, "Maximum SysEx across queue chunks"))
        return false;

    maximum.back() = 3;
    return expect(input.append(maximum, 60) && input.append({0xf7, 0x80, 60, 0}, 61) &&
                  readIs(input, {0x80, 60, 0}, 61) && !input.read(message),
                  "Oversized fragmented SysEx is skipped and the next note survives");
}

bool inputDiscontinuity()
{
    TestInput input;
    Midi::Message message;
    if (!expect(input.append({0x90, 30, 99, 31, 98, 0xf0, 0x7d}, 1), "Queue initial packet"))
        return false;
    input.noteDroppedPacket();
    if (!expect(input.append({1, 2, 0xf7, 0x80, 30, 0}, 2) &&
                readIs(input, {0x90, 30, 99}, 1) && readIs(input, {0x90, 31, 98}, 1) &&
                readIs(input, {0x80, 30, 0}, 2) && !input.read(message),
                "Loss breaks partial SysEx without discarding earlier complete messages"))
        return false;

    if (!expect(input.append({0x90, 30, 100, 31}, 3), "Queue note and partial running status"))
        return false;
    input.noteDroppedPacket();
    if (!expect(input.append({100, 0xb0, 64, 0}, 4) && readIs(input, {0x90, 30, 100}, 3) &&
                readIs(input, {0xb0, 64, 0}, 4), "Loss resets running status"))
        return false;

    unsigned packets = 0;
    while (packets < 1024 && input.append({0xf8}, 10))
        ++packets;
    if (!expect(packets > 0 && packets < 1024 && input.droppedPackets() == 3, "Full input queue reports loss"))
        return false;
    for (unsigned i = 0; i < packets; ++i)
        if (!expect(readIs(input, {0xf8}, 10), "Full queue preserves accepted messages"))
            return false;
    input.markDisconnected();
    return expect(input.needsReconnect() && !input.read(message), "Input exposes a disconnected endpoint");
}

bool concurrentInput()
{
    TestInput input;
    std::vector<uint64_t> accepted[2];
    std::vector<uint64_t> received;
    constexpr unsigned packets = 4096;
    received.reserve(packets * 2);
    std::atomic<unsigned> done{0};
    const auto produce = [&](unsigned producer) {
        accepted[producer].reserve(packets);
        for (unsigned i = 0; i < packets; ++i)
        {
            const unsigned position = i * 2 + producer;
            if (input.append({0x90, static_cast<uint8_t>(position % 128), 64}, position + 1))
                accepted[producer].push_back(position + 1);
        }
        done.fetch_add(1, std::memory_order_release);
    };
    std::thread first(produce, 0), second(produce, 1);

    Midi::Message message;
    bool intact = true;
    uint64_t last[2] = {};
    for (;;)
    {
        const bool finished = done.load(std::memory_order_acquire) == 2;
        if (input.read(message))
        {
            received.push_back(message.hostTimeNs);
            const unsigned producer = static_cast<unsigned>((message.hostTimeNs - 1) % 2);
            intact &= message.bytes.size() == 3 && message.bytes[0] == 0x90 &&
                      message.bytes[1] == (message.hostTimeNs - 1) % 128 && message.bytes[2] == 64 &&
                      message.hostTimeNs > last[producer];
            last[producer] = message.hostTimeNs;
        }
        else if (finished)
            break;
        else
            std::this_thread::yield();
    }
    first.join();
    second.join();
    std::vector<uint64_t> expected;
    std::merge(accepted[0].begin(), accepted[0].end(), accepted[1].begin(), accepted[1].end(),
               std::back_inserter(expected));
    std::sort(received.begin(), received.end());
    return expect(intact && !expected.empty() && expected == received &&
                  expected.size() + input.droppedPackets() == packets * 2,
                  "Concurrent input preserves accepted packet data, timestamps, order and loss accounting");
}

class TestDeviceType : public Midi::DeviceType {
public:
    std::vector<Midi::DeviceInfo> endpoints;
    bool unavailable = false;

    std::unique_ptr<Midi::Input> openInput(const std::string&, std::string&) override { return {}; }
    std::unique_ptr<Midi::Output> openOutput(const std::string&, std::string&) override { return {}; }

protected:
    bool scan(std::vector<Midi::DeviceInfo>& devices, std::string& error) override
    {
        if (unavailable)
        {
            error = "injected enumeration failure";
            return false;
        }
        devices = endpoints;
        return true;
    }
};

bool deviceChanges()
{
    TestDeviceType type;
    std::string error;
    type.endpoints = {{"two", "Second", Midi::Direction::Output}, {"one", "First", Midi::Direction::Input}};
    const auto before = type.devices(error);
    if (!expect(before.size() == 2 && before.front().id == "one" && error.empty(), "Stable enumeration order"))
        return false;
    std::swap(type.endpoints.front(), type.endpoints.back());
    if (!expect(!type.pollDeviceChanges(error) && error.empty(), "Reordering is not hot-plug"))
        return false;
    type.unavailable = true;
    if (!expect(!type.pollDeviceChanges(error) && !error.empty(), "Scan failure preserves the last baseline"))
        return false;
    type.unavailable = false;
    type.endpoints.pop_back();
    return expect(type.pollDeviceChanges(error) && error.empty() && !type.pollDeviceChanges(error),
                  "Removal reports exactly one change");
}

struct OutputTrace {
    std::mutex mutex;
    std::condition_variable ready;
    std::vector<Midi::Message> messages;
    bool workerWaiting = false;
    bool releaseWorker = false;
    std::atomic<bool> fail{false};
};

class TestPort : public Midi::detail::OutputPort {
public:
    explicit TestPort(OutputTrace& trace) : fTrace(trace) {}

    bool transmit(const uint8_t* bytes, std::size_t size, std::string& error) override
    {
        if (size == 1 && bytes[0] == 0xf8)
        {
            std::unique_lock<std::mutex> lock(fTrace.mutex);
            fTrace.workerWaiting = true;
            fTrace.ready.notify_one();
            fTrace.ready.wait(lock, [this] { return fTrace.releaseWorker; });
            return true;
        }
        if (fTrace.fail.load())
        {
            error = "injected output failure";
            return false;
        }
        Midi::Message message;
        message.hostTimeNs = Midi::hostTimeNs();
        message.bytes.assign(bytes, bytes + size);
        const std::lock_guard<std::mutex> lock(fTrace.mutex);
        fTrace.messages.push_back(std::move(message));
        return true;
    }

    void cancelPending() noexcept override
    {
        const std::lock_guard<std::mutex> lock(fTrace.mutex);
        fTrace.releaseWorker = true;
        fTrace.ready.notify_one();
    }

private:
    OutputTrace& fTrace;
};

template<class Ready>
bool waitFor(Ready ready)
{
    using namespace std::chrono;
    const auto deadline = steady_clock::now() + seconds(2);
    while (!ready())
    {
        if (steady_clock::now() >= deadline)
            return false;
        std::this_thread::sleep_for(milliseconds(1));
    }
    return true;
}

Midi::Message event(uint64_t time, std::initializer_list<uint8_t> bytes)
{
    Midi::Message message;
    message.hostTimeNs = time;
    message.bytes = bytes;
    return message;
}

// Hold the worker in a transmission so queue pressure and ordering do not
// depend on how long the test thread takes to prepare successive sends.
bool holdWorker(Midi::Output& output, OutputTrace& trace)
{
    std::string error;
    if (!expect(output.send(event(0, {0xf8}), error), "Start the blocking test transmission"))
        return false;
    std::unique_lock<std::mutex> lock(trace.mutex);
    return expect(trace.ready.wait_for(lock, std::chrono::seconds(2), [&] { return trace.workerWaiting; }),
                  "Worker reached the blocking test transmission");
}

void releaseWorker(OutputTrace& trace)
{
    const std::lock_guard<std::mutex> lock(trace.mutex);
    trace.releaseWorker = true;
    trace.ready.notify_one();
}

bool delivered(OutputTrace& trace, std::size_t count)
{
    return expect(waitFor([&] {
        const std::lock_guard<std::mutex> lock(trace.mutex);
        return trace.messages.size() == count;
    }), "Scheduled messages reached the port");
}

bool scheduledOutput()
{
    OutputTrace trace;
    std::string error;
    auto output = Midi::detail::makeScheduledOutput(std::unique_ptr<TestPort>(new TestPort(trace)), error);
    if (!expect(output != nullptr, "Start MIDI output scheduler"))
        return false;

    Midi::Message message;
    message.bytes = {0xf0, 0x7d};
    if (!expect(!output->send(message, error) && !error.empty(), "Reject incomplete outgoing SysEx"))
        return false;

    if (!holdWorker(*output, trace))
        return false;

    const auto due = Midi::hostTimeNs() + 40000000U;
    message.bytes = {0xf0, 0x7d, 1, 0xf7};
    message.hostTimeNs = due + 30000000U;
    if (!expect(output->send(message, error), "Schedule future SysEx"))
        return false;
    message.bytes = {0x90, 60, 100};
    message.hostTimeNs = due;
    if (!expect(output->send(message, error), "Schedule earlier note"))
        return false;
    message.bytes = {0x80, 60, 0};
    if (!expect(output->send(message, error), "Schedule equal-time note-off"))
        return false;
    releaseWorker(trace);
    if (!delivered(trace, 3))
        return false;
    {
        const std::lock_guard<std::mutex> lock(trace.mutex);
        const auto& sent = trace.messages;
        if (!expect(sent[0].bytes.front() == 0x90 && sent[1].bytes.front() == 0x80 && sent[2].bytes.front() == 0xf0 &&
                    sent[0].hostTimeNs >= due && sent[2].hostTimeNs >= due + 30000000U,
                    "Output respects deadlines and FIFO order for equal timestamps"))
            return false;
    }

    message.hostTimeNs = std::numeric_limits<uint64_t>::max();
    if (!expect(output->send(message, error), "Accept a far-future deadline"))
        return false;
    output.reset();
    if (!expect(trace.messages.size() == 3, "Closing output cancels queued messages"))
        return false;

    output = Midi::detail::makeScheduledOutput(std::unique_ptr<TestPort>(new TestPort(trace)), error);
    if (!expect(output != nullptr, "Reopen MIDI output scheduler"))
        return false;
    trace.fail.store(true);
    message.hostTimeNs = 0;
    return expect(output->send(message, error) && waitFor([&] { return output->needsReconnect(); }) &&
                  !output->send(message, error) && error == "injected output failure" &&
                  output->sendBatch(1, {message}, error) == Midi::BatchResult::Rejected &&
                  error == "injected output failure",
                  "Native output failure is observable by the caller");
}

bool orderedBatches()
{
    using Midi::BatchResult;
    OutputTrace trace;
    std::string error;
    auto output = Midi::detail::makeScheduledOutput(std::unique_ptr<TestPort>(new TestPort(trace)), error);
    if (!output || !holdWorker(*output, trace))
        return false;

    const uint64_t ms = 1000000;
    const uint64_t now = Midi::hostTimeNs();
    const auto down = event(now + 51 * ms, {0xb0, 64, 127});
    const auto note = event(now + 45 * ms, {0x90, 60, 100});
    const auto up = event(now + 50 * ms, {0xb0, 64, 0});
    const auto off = event(now + 49 * ms, {0x80, 60, 0});
    const auto other = event(now + 48 * ms, {0x91, 62, 100});
    const auto single = event(now + 48 * ms, {0x81, 62, 0});
    const auto equal = event(down.hostTimeNs, {0xb0, 123, 0});
    if (!expect(output->sendBatch(0, {down, note}, error) == BatchResult::Queued &&
                output->sendBatch(0, {up, off, equal}, error) == BatchResult::Queued &&
                output->sendBatch(-1, {other}, error) == BatchResult::Queued &&
                output->send(single, error) && error.empty(), "Schedule two streams and an independent message"))
        return false;

    releaseWorker(trace);
    const Midi::Message expected[] = {note, other, single, down, off, up, equal};
    if (!delivered(trace, 7))
        return false;
    output.reset();
    for (std::size_t i = 0; i < trace.messages.size(); ++i)
        if (!expect(trace.messages[i].bytes == expected[i].bytes &&
                    trace.messages[i].hostTimeNs >= expected[i].hostTimeNs,
                    "Sort before clamping a one-ms reversal, keeping other streams independent"))
            return false;
    return true;
}

bool batchPressure()
{
    using Midi::BatchResult;
    OutputTrace trace;
    std::string error;
    auto output = Midi::detail::makeScheduledOutput(std::unique_ptr<TestPort>(new TestPort(trace)), error);
    if (!output || !holdWorker(*output, trace))
        return false;

    std::vector<Midi::Message> panic, releases;
    for (uint8_t channel = 0; channel < 16; ++channel)
    {
        const uint8_t status = 0xb0 | channel;
        for (const uint8_t controller : {64, 123, 120})
            panic.push_back(event(0, {status, controller, 0}));
        releases.push_back(event(0, {static_cast<uint8_t>(0x80 | channel), 60, 0}));
    }
    const std::vector<Midi::Message> oversized(Midi::outputQueueCapacity + 1, panic.front());
    if (!expect(output->sendBatch(3, oversized, error) == BatchResult::Rejected && !error.empty() &&
                output->sendBatch(3, {panic.front(), event(0, {0x80, 60})}, error) == BatchResult::Rejected &&
                !error.empty(), "Reject an oversized batch or malformed tail without queuing a prefix"))
        return false;
    for (int i = 0; i < 5; ++i)
        if (!expect(output->sendBatch(3, panic, error) == BatchResult::Queued && error.empty(),
                    "Queue five complete 48-message panics"))
            return false;
    if (!expect(output->sendBatch(3, panic, error) == BatchResult::QueueFull && !error.empty() &&
                output->sendBatch(3, releases, error) == BatchResult::Queued && error.empty() &&
                !output->send(panic.front(), error), "Refuse all of the sixth panic, leaving 16 slots for note-offs"))
        return false;

    releaseWorker(trace);
    if (!delivered(trace, 256) ||
        !expect(output->sendBatch(3, panic, error) == BatchResult::Queued && error.empty(),
                "Retry the entire panic after space becomes available") || !delivered(trace, 304))
        return false;
    output.reset();
    for (std::size_t i = 0; i < trace.messages.size(); ++i)
    {
        const auto& expected = i < 240 ? panic[i % 48] : i < 256 ? releases[i - 240] : panic[i - 256];
        if (!expect(trace.messages[i].bytes == expected.bytes, "Every accepted reset and release arrives in order"))
            return false;
    }
    return true;
}

bool measureOutput(double& typicallyLate)
{
    OutputTrace trace;
    std::string error;
    auto output = Midi::detail::makeScheduledOutput(std::unique_ptr<TestPort>(new TestPort(trace)), error);
    if (!expect(output != nullptr, "Start MIDI output scheduler for timed messages"))
        return false;

    // Not in step with any timer of the system
    const std::size_t count = 30;
    std::vector<uint64_t> due(count, Midi::hostTimeNs() + 20000000U);
    for (std::size_t i = 1; i < count; ++i)
        due[i] = due[i - 1] + 25000000U + i * 710000U;
    Midi::Message message;
    message.bytes = {0x90, 60, 100};
    for (const uint64_t time : due)
    {
        message.hostTimeNs = time;
        if (!expect(output->send(message, error), "Schedule a timed message"))
            return false;
    }
    if (!expect(waitFor([&] {
            const std::lock_guard<std::mutex> lock(trace.mutex);
            return trace.messages.size() == count;
        }), "Timed messages reached the port"))
        return false;

    const std::lock_guard<std::mutex> lock(trace.mutex);
    std::vector<double> late;
    for (std::size_t i = 0; i < count; ++i)
        late.push_back((static_cast<double>(trace.messages[i].hostTimeNs) - static_cast<double>(due[i])) / 1e6);
    std::sort(late.begin(), late.end());
    typicallyLate = late[count / 2];
    std::cout << "Messages left " << typicallyLate << " ms late, " << late.back() << " ms at most\n";
    return true;
}

// A musician hears notes that are 10 ms late, as they are when the worker waits with the timer of an ordinary thread
// on Windows and macOS.
bool outputOnTime()
{
    for (int attempt = 0; attempt < 3; ++attempt)
    {
        double typicallyLate = 0.0;
        if (!measureOutput(typicallyLate))
            return false;
        if (typicallyLate < 3.0)
            return true;
        // The computer may have been busy.
    }
    return expect(false, "Messages leave on time");
}

} // namespace

int main()
{
    const bool passed = decodeInput() && inputDiscontinuity() && concurrentInput() &&
                        deviceChanges() && scheduledOutput() && orderedBatches() && batchPressure() && outputOnTime();
    if (passed)
        std::cout << "MIDI decoder, queue, enumeration and scheduling passed\n";
    return passed ? 0 : 1;
}
