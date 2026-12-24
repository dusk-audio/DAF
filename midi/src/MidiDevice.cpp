// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#include "MidiBackends.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <exception>
#include <list>
#include <mutex>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>

#if defined(_WIN32)
# ifndef NOMINMAX
#  define NOMINMAX
# endif
# include <windows.h>
# ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#  define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
# endif
#elif defined(__APPLE__)
# include <mach/mach.h>
# include <mach/mach_time.h>
# include <pthread.h>
#endif

START_NAMESPACE_DAF
namespace Midi {
namespace {

bool lessDevice(const DeviceInfo& a, const DeviceInfo& b)
{
    return std::tie(a.direction, a.id, a.name) < std::tie(b.direction, b.id, b.name);
}

unsigned messageSize(uint8_t status) noexcept
{
    if (status < 0x80)
        return 0;
    if (status < 0xf0)
        return status >= 0xc0 && status < 0xe0 ? 2 : 3;
    switch (status)
    {
    case 0xf1: case 0xf3: return 2;
    case 0xf2: return 3;
    case 0xf6: case 0xf8: case 0xfa: case 0xfb: case 0xfc: case 0xfe: case 0xff: return 1;
    default: return 0;
    }
}

bool completeMessage(const std::vector<uint8_t>& bytes)
{
    if (bytes.empty() || bytes.size() > maxMessageSize)
        return false;
    const bool systemExclusive = bytes.front() == 0xf0;
    if (systemExclusive ? bytes.size() < 2 || bytes.back() != 0xf7 : messageSize(bytes.front()) != bytes.size())
        return false;
    return std::all_of(bytes.begin() + 1, systemExclusive ? bytes.end() - 1 : bytes.end(),
                       [](uint8_t byte) { return byte < 0x80; });
}

class Decoder {
public:
    void reset() noexcept
    {
        fBytes.clear();
        fRunningStatus = 0;
        fExpectedSize = 0;
        fSystemExclusive = false;
    }

    bool feed(uint8_t byte, uint64_t time, Message& message, bool& consumed)
    {
        consumed = true;
        // Real-time messages can occur between any two bytes of another message.
        if (byte >= 0xf8)
        {
            if (!messageSize(byte))
                return false;
            message.bytes.assign(1, byte);
            message.hostTimeNs = time;
            return true;
        }

        if (byte >= 0x80 && fSystemExclusive)
        {
            fSystemExclusive = false;
            if (!fBytes.empty())
            {
                // A non-real-time status also ends SysEx. Return a complete
                // message, then decode the new status on the next read.
                fBytes.push_back(0xf7);
                consumed = byte == 0xf7;
                return emit(message);
            }
        }
        if (byte >= 0x80)
        {
            reset();
            fRunningStatus = byte < 0xf0 ? byte : 0;
            fExpectedSize = messageSize(byte);
            fSystemExclusive = byte == 0xf0;
            if (!fExpectedSize && !fSystemExclusive)
                return false;
            fBytes.push_back(byte);
            fTime = time;
        }
        else if (fSystemExclusive)
        {
            if (fBytes.size() == maxMessageSize - 1)
                fBytes.clear(); // Drop this SysEx, including later fragments through its end.
            else if (!fBytes.empty())
                fBytes.push_back(byte);
            return false;
        }
        else
        {
            if (fBytes.empty())
            {
                if (!fRunningStatus)
                    return false;
                fExpectedSize = messageSize(fRunningStatus);
                fBytes.push_back(fRunningStatus);
                fTime = time;
            }
            fBytes.push_back(byte);
        }
        return fExpectedSize && fBytes.size() == fExpectedSize && emit(message);
    }

private:
    bool emit(Message& message)
    {
        message.bytes.assign(fBytes.begin(), fBytes.end());
        message.hostTimeNs = fTime;
        fBytes.clear();
        return true;
    }

    std::vector<uint8_t> fBytes;
    uint64_t fTime = 0;
    uint8_t fRunningStatus = 0;
    unsigned fExpectedSize = 0;
    bool fSystemExclusive = false;
};

} // namespace

const char* backendName(Backend backend) noexcept
{
    switch (backend)
    {
    case Backend::ALSA: return "ALSA";
    case Backend::CoreMIDI: return "CoreMIDI";
    case Backend::WinMM: return "WinMM";
    }
    return "Unknown MIDI backend";
}

uint64_t hostTimeNs() noexcept
{
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count());
}

// Older application-defined outputs may only support single-message sends.
BatchResult Output::sendBatch(int, const std::vector<Message>&, std::string& error)
{
    error = "This MIDI output does not support whole batches";
    return BatchResult::Rejected;
}

std::vector<Backend> DeviceType::availableBackends()
{
    return {
#ifdef DAF_MIDI_ALSA
        Backend::ALSA,
#endif
#ifdef DAF_MIDI_COREMIDI
        Backend::CoreMIDI,
#endif
#ifdef DAF_MIDI_WINMM
        Backend::WinMM,
#endif
    };
}

std::unique_ptr<DeviceType> DeviceType::create(Backend backend, std::string& error)
{
    error.clear();
    switch (backend)
    {
#ifdef DAF_MIDI_ALSA
    case Backend::ALSA: return detail::makeAlsaMidi();
#endif
#ifdef DAF_MIDI_COREMIDI
    case Backend::CoreMIDI: return detail::makeCoreMidi();
#endif
#ifdef DAF_MIDI_WINMM
    case Backend::WinMM: return detail::makeWinMmMidi();
#endif
    default: break;
    }
    error = std::string(backendName(backend)) + " is unavailable in this build";
    return {};
}

std::vector<DeviceInfo> DeviceType::devices(std::string& error)
{
    error.clear();
    std::vector<DeviceInfo> snapshot;
    if (!scan(snapshot, error))
        return {};
    std::sort(snapshot.begin(), snapshot.end(), lessDevice);
    fDevices = snapshot;
    fHasBaseline = true;
    return snapshot;
}

bool DeviceType::pollDeviceChanges(std::string& error)
{
    error.clear();
    std::vector<DeviceInfo> snapshot;
    if (!scan(snapshot, error))
        return false;
    std::sort(snapshot.begin(), snapshot.end(), lessDevice);
    const bool changed = fHasBaseline &&
        (snapshot.size() != fDevices.size() || !std::equal(snapshot.begin(), snapshot.end(), fDevices.begin(),
            [](const DeviceInfo& a, const DeviceInfo& b) { return !lessDevice(a, b) && !lessDevice(b, a); }));
    fDevices = std::move(snapshot);
    fHasBaseline = true;
    return changed;
}

namespace detail {

struct QueuedInput::Data {
    static constexpr unsigned chunkSize = 256;
    static constexpr unsigned capacity = 512;
    static constexpr uint64_t writing = 1;
    static constexpr uint64_t generationStep = 2;

    struct Chunk {
        uint64_t time;
        uint64_t generation;
        unsigned size;
        uint8_t bytes[chunkSize];
    };

    std::array<Chunk, capacity> chunks;
    std::atomic<unsigned> nextWrite{0}, nextRead{0};
    // Claiming the producer also captures the decoder generation.
    std::atomic<uint64_t> producer{0};
    std::atomic<uint64_t> dropped{0};
    std::atomic<bool> disconnected{false};
    Decoder decoder;
    uint64_t readGeneration = 0;
    unsigned readOffset = 0;
};

QueuedInput::QueuedInput() : fData(new Data) {}
QueuedInput::~QueuedInput() = default;

bool QueuedInput::pushBytes(const uint8_t* bytes, std::size_t size, uint64_t time) noexcept
{
    if (!size)
        return true;
    auto& data = *fData;
    uint64_t state = data.producer.load(std::memory_order_relaxed);
    if (!bytes || size > maxMessageSize || (state & Data::writing) ||
        !data.producer.compare_exchange_strong(state, state | Data::writing, std::memory_order_acquire,
                                               std::memory_order_relaxed))
    {
        noteDroppedPacket();
        return false;
    }
    const uint64_t generation = state / Data::generationStep;

    unsigned write = data.nextWrite.load(std::memory_order_relaxed);
    const unsigned needed = static_cast<unsigned>((size + Data::chunkSize - 1) / Data::chunkSize);
    if (needed > Data::capacity - (write - data.nextRead.load(std::memory_order_acquire)))
    {
        noteDroppedPacket();
        data.producer.fetch_and(~Data::writing, std::memory_order_release);
        return false;
    }
    do
    {
        auto& chunk = data.chunks[write++ % Data::capacity];
        chunk.time = time;
        chunk.generation = generation;
        chunk.size = static_cast<unsigned>(std::min(size, static_cast<std::size_t>(Data::chunkSize)));
        std::memcpy(chunk.bytes, bytes, chunk.size);
        bytes += chunk.size;
        size -= chunk.size;
    } while (size);
    // A whole native packet becomes visible at once, including all of its SysEx chunks.
    data.nextWrite.store(write, std::memory_order_release);
    data.producer.fetch_and(~Data::writing, std::memory_order_release);
    return true;
}

void QueuedInput::breakInputStream() noexcept
{
    fData->producer.fetch_add(Data::generationStep, std::memory_order_relaxed);
}

void QueuedInput::noteDroppedPacket() noexcept
{
    breakInputStream();
    fData->dropped.fetch_add(1, std::memory_order_relaxed);
}

void QueuedInput::markDisconnected() noexcept
{
    fData->disconnected.store(true, std::memory_order_release);
}

uint64_t QueuedInput::droppedPackets() const noexcept
{
    return fData->dropped.load(std::memory_order_relaxed);
}

bool QueuedInput::needsReconnect() const noexcept
{
    return fData->disconnected.load(std::memory_order_acquire);
}

bool QueuedInput::read(Message& message)
{
    auto& data = *fData;
    unsigned read = data.nextRead.load(std::memory_order_relaxed);
    const unsigned end = data.nextWrite.load(std::memory_order_acquire);
    while (read != end)
    {
        const auto& chunk = data.chunks[read % Data::capacity];
        if (data.readGeneration != chunk.generation)
        {
            data.decoder.reset();
            data.readGeneration = chunk.generation;
        }

        bool consumed;
        const bool complete = data.decoder.feed(chunk.bytes[data.readOffset], chunk.time, message, consumed);
        if (consumed && ++data.readOffset == chunk.size)
        {
            data.readOffset = 0;
            data.nextRead.store(++read, std::memory_order_release);
        }
        if (complete)
            return true;
    }
    return false;
}

namespace {

// Wakes the output worker for a new message or when the next one is due. On Windows, a condition variable only
// times out with a tick of the system clock, up to 16 ms late.
class WorkerSignal {
public:
#ifdef _WIN32
    WorkerSignal()
        : fHandles{CreateEventW(nullptr, FALSE, FALSE, nullptr),
                   CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS)}
    {
        // The precise timers came with Windows 10 1803.
        if (!fHandles[1])
            fHandles[1] = CreateWaitableTimerW(nullptr, FALSE, nullptr);
        if (fHandles[0] && fHandles[1])
            return;
        const std::error_code code(static_cast<int>(GetLastError()), std::system_category());
        closeHandles();
        throw std::system_error(code, "MIDI output could not create a timer");
    }

    ~WorkerSignal() { closeHandles(); }

    WorkerSignal(const WorkerSignal&) = delete;
    WorkerSignal& operator=(const WorkerSignal&) = delete;

    void notify() noexcept { SetEvent(fHandles[0]); }

    void wait(std::unique_lock<std::mutex>& lock)
    {
        lock.unlock();
        WaitForSingleObject(fHandles[0], INFINITE);
        lock.lock();
    }

    void waitFor(std::unique_lock<std::mutex>& lock, std::chrono::nanoseconds time)
    {
        LARGE_INTEGER due;
        due.QuadPart = -(time.count() + 99) / 100;
        SetWaitableTimer(fHandles[1], &due, 0, nullptr, nullptr, FALSE);
        lock.unlock();
        WaitForMultipleObjects(2, fHandles, FALSE, INFINITE);
        lock.lock();
    }

private:
    void closeHandles() noexcept
    {
        for (const HANDLE handle : fHandles)
            if (handle)
                CloseHandle(handle);
    }

    HANDLE fHandles[2];
#else
    void notify() noexcept { fCondition.notify_one(); }
    void wait(std::unique_lock<std::mutex>& lock) { fCondition.wait(lock); }
    void waitFor(std::unique_lock<std::mutex>& lock, std::chrono::nanoseconds time) { fCondition.wait_for(lock, time); }

private:
    std::condition_variable fCondition;
#endif
};

// Messages have to leave on time while the computer is busy as well.
void raiseWorkerPriority() noexcept
{
#if defined(_WIN32)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
#elif defined(__APPLE__)
    // Without this policy, macOS delays the timers of a thread by 10 ms and more to handle several at once.
    mach_timebase_info_data_t base;
    mach_timebase_info(&base);
    const auto ticks = [&base](const uint64_t microseconds) {
        return static_cast<uint32_t>(microseconds * 1000 * base.denom / base.numer);
    };
    thread_time_constraint_policy_data_t policy = { 0, ticks(500), ticks(1000), true };
    thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY,
                      reinterpret_cast<thread_policy_t>(&policy), THREAD_TIME_CONSTRAINT_POLICY_COUNT);
#endif
}

class OutputScheduler {
    struct Pending {
        Message message;
        int stream;
        bool inBatch;
    };

public:
    explicit OutputScheduler(std::unique_ptr<OutputPort> port) : fPort(std::move(port)) {}

    void close(std::thread& worker)
    {
        {
            const std::lock_guard<std::mutex> lock(fMutex);
            fClosing = true;
        }
        fPort->cancelPending();
        fReady.notify();
        if (!fPort->deferWorkerJoin(worker))
            worker.join();
    }

    BatchResult enqueue(const Message* messages, std::size_t count, int stream, bool inBatch, std::string& error)
    {
        if (count > outputQueueCapacity)
        {
            error = "MIDI batch exceeds the output queue capacity";
            return BatchResult::Rejected;
        }

        // Prepare all the nodes outside the worker lock. Nothing is published
        // if validation or a copy fails, even for the last message.
        std::list<Pending> batch;
        const uint64_t now = hostTimeNs();
        for (std::size_t i = 0; i < count; ++i)
        {
            if (!completeMessage(messages[i].bytes))
            {
                error = "Expected one complete MIDI 1.0 message of at most 65536 bytes";
                return BatchResult::Rejected;
            }
            batch.push_back({messages[i], stream, inBatch});
            if (!batch.back().message.hostTimeNs)
                batch.back().message.hostTimeNs = now;
        }
        const auto earlier = [](const Pending& a, const Pending& b) {
            return a.message.hostTimeNs < b.message.hostTimeNs;
        };
        batch.sort(earlier);

        const std::lock_guard<std::mutex> lock(fMutex);
        if (fPort->needsReconnect())
        {
            error = "MIDI output disconnected. Close and reopen the port";
            return BatchResult::Rejected;
        }
        if (fFailed.load(std::memory_order_relaxed))
        {
            error = fError;
            return BatchResult::Rejected;
        }
        if (count > outputQueueCapacity - fQueue.size())
        {
            error = "MIDI output queue is full";
            return BatchResult::QueueFull;
        }

        if (inBatch)
        {
            // A message already taken by the single worker cannot be overtaken.
            // Find the remaining tail without retaining a map of past stream IDs.
            const auto tail = std::find_if(fQueue.rbegin(), fQueue.rend(), [stream](const Pending& queued) {
                return queued.inBatch && queued.stream == stream;
            });
            if (tail != fQueue.rend())
                for (auto& item : batch)
                    item.message.hostTimeNs = std::max(item.message.hostTimeNs, tail->message.hostTimeNs);
        }
        // Stable sort before clamping preserves the order of events that
        // collapse to the same deadline. On ties merge keeps older sends first.
        fQueue.merge(batch, earlier);
        if (count)
            fReady.notify();
        error.clear();
        return BatchResult::Queued;
    }

    bool needsReconnect() const noexcept
    {
        return fFailed.load(std::memory_order_acquire) || fPort->needsReconnect();
    }

    void run()
    {
        using namespace std::chrono;
        raiseWorkerPriority();
        std::unique_lock<std::mutex> lock(fMutex);
        while (!fClosing)
        {
            if (fQueue.empty())
            {
                fReady.wait(lock);
                continue;
            }
            const uint64_t now = hostTimeNs();
            const uint64_t when = fQueue.front().message.hostTimeNs;
            if (when > now)
            {
                // Bound the conversion from an arbitrary user deadline to a signed duration.
                const uint64_t limit = duration_cast<nanoseconds>(hours(24)).count();
                fReady.waitFor(lock, nanoseconds(std::min(when - now, limit)));
                continue;
            }
            Message message = std::move(fQueue.front().message);
            fQueue.pop_front();
            lock.unlock();
            std::string error;
            bool sent = false;
            try {
                sent = fPort->transmit(message.bytes.data(), message.bytes.size(), error);
            } catch (const std::exception& exception) {
                error = exception.what();
            }
            lock.lock();
            if (fClosing)
                return;
            if (!sent)
            {
                fError = error.empty() ? "MIDI output failed. Close and reopen the port" : std::move(error);
                fFailed.store(true, std::memory_order_release);
                fQueue.clear();
                return;
            }
        }
    }

private:
    std::unique_ptr<OutputPort> fPort;
    std::mutex fMutex;
    WorkerSignal fReady;
    std::list<Pending> fQueue;
    std::string fError;
    bool fClosing = false;
    std::atomic<bool> fFailed{false};
};

class ScheduledOutput final : public Output {
public:
    explicit ScheduledOutput(std::unique_ptr<OutputPort> port)
        : fScheduler(std::make_shared<OutputScheduler>(std::move(port))),
          fWorker(&OutputScheduler::run, fScheduler) {}

    ~ScheduledOutput() override { fScheduler->close(fWorker); }

    bool send(const Message& message, std::string& error) override
    {
        return fScheduler->enqueue(&message, 1, 0, false, error) == BatchResult::Queued;
    }

    BatchResult sendBatch(int stream, const std::vector<Message>& messages, std::string& error) override
    {
        return fScheduler->enqueue(messages.data(), messages.size(), stream, true, error);
    }

    bool needsReconnect() const noexcept override { return fScheduler->needsReconnect(); }

private:
    std::shared_ptr<OutputScheduler> fScheduler;
    std::thread fWorker;
};

} // namespace

std::unique_ptr<Output> makeScheduledOutput(std::unique_ptr<OutputPort> port, std::string& error)
{
    try {
        auto output = std::unique_ptr<Output>(new ScheduledOutput(std::move(port)));
        error.clear();
        return output;
    } catch (const std::exception& exception) {
        error = exception.what();
        return {};
    }
}

} // namespace detail
} // namespace Midi
END_NAMESPACE_DAF
