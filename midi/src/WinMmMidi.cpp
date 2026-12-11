// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC
#include "WinMmMidi.hpp"

#include <mmddk.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

START_NAMESPACE_DAF
namespace Midi {
namespace detail {
namespace {

std::string fromWide(const wchar_t* text, std::size_t capacity)
{
    const wchar_t* const end = std::find(text, text + capacity, L'\0');
    if (end == text || end == text + capacity)
        return {};
    const int length = static_cast<int>(end - text);
    const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, length, nullptr, 0, nullptr, nullptr);
    if (bytes <= 0)
        return {};
    std::string result(static_cast<std::size_t>(bytes), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, length, &result[0], bytes, nullptr, nullptr) != bytes)
        return {};
    return result;
}

std::string interfaceName(const WinMmApi& api, Direction direction, UINT index)
{
    // System-intercepted messages operate on a device index cast to a handle.
    const UINT_PTR device = index;
    const auto query = [&](UINT message, void* buffer, DWORD_PTR size) {
        const DWORD_PTR data = reinterpret_cast<DWORD_PTR>(buffer);
        return direction == Direction::Input
             ? api.inputMessage(reinterpret_cast<HMIDIIN>(device), message, data, size)
             : api.outputMessage(reinterpret_cast<HMIDIOUT>(device), message, data, size);
    };
    ULONG bytes = 0;
    if (query(DRV_QUERYDEVICEINTERFACESIZE, &bytes, 0) != MMSYSERR_NOERROR ||
        bytes < sizeof(wchar_t) || bytes % sizeof(wchar_t) != 0 || bytes > 16384)
        return {};
    std::vector<wchar_t> name(bytes / sizeof(wchar_t));
    if (query(DRV_QUERYDEVICEINTERFACE, name.data(), bytes) != MMSYSERR_NOERROR)
        return {};
    return fromWide(name.data(), name.size());
}

struct Endpoint {
    UINT index;
    DeviceInfo info;
};

template<class Caps>
Endpoint describe(const WinMmApi& api, Direction direction, UINT index, const Caps& caps)
{
    std::string id = direction == Direction::Input ? "winmm:in:" : "winmm:out:";
    std::string name = fromWide(caps.szPname, MAXPNAMELEN);
    const std::string native = interfaceName(api, direction, index);
    if (!native.empty())
        id += "interface:" + native;
    else if (!name.empty())
        id += "legacy:" + std::to_string(caps.wMid) + ":" + std::to_string(caps.wPid) + ":" + name;
    else
        id.clear();
    if (name.empty())
        name = direction == Direction::Input ? "MIDI input" : "MIDI output";
    return Endpoint{index, DeviceInfo{std::move(id), std::move(name), direction}};
}

std::vector<Endpoint> endpoints(const WinMmApi& api, Direction direction)
{
    const UINT count = direction == Direction::Input ? api.inputCount() : api.outputCount();
    std::vector<Endpoint> result;
    for (UINT index = 0; index < count; ++index)
    {
        if (direction == Direction::Input)
        {
            MIDIINCAPSW caps{};
            if (api.inputCaps(index, &caps, sizeof(caps)) == MMSYSERR_NOERROR)
                result.push_back(describe(api, direction, index, caps));
        }
        else
        {
            MIDIOUTCAPSW caps{};
            if (api.outputCaps(index, &caps, sizeof(caps)) == MMSYSERR_NOERROR)
                result.push_back(describe(api, direction, index, caps));
        }
    }
    return result;
}

bool resolve(const WinMmApi& api, Direction direction, const std::string& id, UINT& index, std::string& error)
{
    const auto ports = endpoints(api, direction);
    bool found = false;
    for (const auto& port : ports)
    {
        if (id.empty() || port.info.id != id)
            continue;
        if (found)
        {
            error = "WinMM MIDI device ID is ambiguous";
            return false;
        }
        found = true;
        index = port.index;
    }
    if (!found)
        error = "WinMM MIDI device is unavailable";
    return found;
}

bool verifyOpenDevice(const WinMmApi& api, Direction direction, const std::string& id, UINT index,
                      std::string& error)
{
    // WinMM's interface name query only supports indices. Recheck the mapping
    // after opening, before this handle can receive or send MIDI data.
    UINT currentIndex = 0;
    if (resolve(api, direction, id, currentIndex, error) && currentIndex == index)
        return true;
    error = "WinMM MIDI devices changed while opening the device";
    return false;
}

std::string errorText(const char* operation, MMRESULT status)
{
    return std::string("WinMM could not ") + operation + " (" + std::to_string(status) + ")";
}

std::size_t shortMessageLength(uint8_t status) noexcept
{
    if (status < 0x80 || status == 0xf0)
        return 0;
    if (status < 0xf0)
        return (status & 0xe0) == 0xc0 ? 2 : 3;
    if (status == 0xf1 || status == 0xf3)
        return 2;
    return status == 0xf2 ? 3 : 1;
}

struct InputPacket {
    UINT message;
    DWORD data;
    DWORD milliseconds;
    uint32_t nativeGeneration;
    uint32_t dropSequence;
};

// WinMM can return input buffers on a control call as well as on the driver's
// thread. Sequence counters let multiple callbacks publish to one worker.
class CallbackQueue {
public:
    CallbackQueue() noexcept
    {
        for (uint32_t i = 0; i < capacity; ++i)
            entries_[i].sequence.store(i, std::memory_order_relaxed);
    }
    bool push(InputPacket packet) noexcept
    {
        uint64_t cursor = write_.load(std::memory_order_relaxed);
        for (unsigned int attempt = 0; attempt < 8; ++attempt)
        {
            const uint32_t position = static_cast<uint32_t>(cursor);
            Entry& entry = entries_[position % capacity];
            const bool available = entry.sequence.load(std::memory_order_acquire) == position;
            const uint64_t next = available ? (cursor & ~uint64_t{UINT32_MAX}) | uint32_t(position + 1)
                                            : cursor + loss;
            if (!write_.compare_exchange_weak(cursor, next, std::memory_order_acq_rel))
                continue;
            if (!available)
                return false;
            packet.dropSequence = static_cast<uint32_t>(cursor >> 32);
            entry.packet = packet;
            entry.sequence.store(position + 1, std::memory_order_release);
            return true;
        }
        write_.fetch_add(loss, std::memory_order_acq_rel);
        return false;
    }
    bool pop(InputPacket& packet) noexcept
    {
        Entry& entry = entries_[nextRead_ % capacity];
        if (entry.sequence.load(std::memory_order_acquire) != nextRead_ + 1)
            return false;
        packet = entry.packet;
        entry.sequence.store(nextRead_ + capacity, std::memory_order_release);
        ++nextRead_;
        return true;
    }
    bool idleLosses(uint32_t& drops) const noexcept
    {
        const uint64_t cursor = write_.load(std::memory_order_acquire);
        drops = static_cast<uint32_t>(cursor >> 32);
        return nextRead_ == static_cast<uint32_t>(cursor);
    }

private:
    static constexpr uint32_t capacity = 1024;
    static constexpr uint64_t loss = uint64_t{1} << 32;
    struct Entry {
        std::atomic<uint32_t> sequence{0};
        InputPacket packet{};
    };
    std::array<Entry, capacity> entries_;
    // Reserve the position or publish a loss in the same atomic operation.
    std::atomic<uint64_t> write_{0};
    uint32_t nextRead_ = 0;
};

class WakeEvent {
public:
    WakeEvent() noexcept : handle(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {}
    ~WakeEvent() { if (handle) CloseHandle(handle); }
    WakeEvent(const WakeEvent&) = delete;
    WakeEvent& operator=(const WakeEvent&) = delete;
    const HANDLE handle;
};

class CallbackActivity {
public:
    explicit CallbackActivity(std::atomic<unsigned int>& active) noexcept : active_(active)
    {
        active_.fetch_add(1, std::memory_order_relaxed);
    }
    ~CallbackActivity() { active_.fetch_sub(1, std::memory_order_release); }

    static void wait(const std::atomic<unsigned int>& active) noexcept
    {
        while (active.load(std::memory_order_acquire) != 0)
            std::this_thread::yield();
    }

private:
    std::atomic<unsigned int>& active_;
};

// A live WinMM handle can still call back after close fails. Retry briefly
// here, then keep the handle and cookie for the next open or close rather than
// starting a thread that could outlive the module.
template<class State>
class DeferredCloses {
public:
    void close(std::unique_ptr<State> state) noexcept
    {
        retry();
        if (state->tryClose())
            return;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (!state->tryClose())
            retain(std::move(state));
    }

    void retry() noexcept
    {
        State* next = pending_.exchange(nullptr, std::memory_order_acquire);
        while (next)
        {
            std::unique_ptr<State> state(next);
            next = state->nextClose;
            if (!state->tryClose())
                retain(std::move(state));
        }
    }

private:
    void retain(std::unique_ptr<State> state) noexcept
    {
        // Ownership transfers to the list without an allocation, even when
        // WinMM failed to close because it ran out of memory.
        State* const retained = state.release();
        State* previous = pending_.load(std::memory_order_relaxed);
        do
        {
            retained->nextClose = previous;
        } while (!pending_.compare_exchange_weak(previous, retained, std::memory_order_acq_rel,
                                                  std::memory_order_relaxed));
    }

    // Do not destroy cookies still owned by WinMM during static teardown.
    std::atomic<State*> pending_{nullptr};
};

constexpr std::size_t captureBufferSize = 4096;
constexpr std::size_t captureBuffers = maxMessageSize / captureBufferSize;
static_assert(captureBuffers <= 32, "The capture mask allows 32 headers");

class CaptureHeaders {
public:
    void beginAdd(unsigned int index) noexcept
    {
        // The driver can complete a buffer before midiInAddBuffer returns.
        state_.fetch_or(uint64_t{1} << index, std::memory_order_acq_rel);
    }

    void failedAdd(unsigned int index) noexcept
    {
        state_.fetch_and(~(uint64_t{1} << index), std::memory_order_acq_rel);
    }

    uint32_t returned(unsigned int index) noexcept
    {
        const uint64_t returned = uint64_t{1} << index;
        uint64_t state = state_.load(std::memory_order_acquire);
        uint64_t next;
        do
        {
            next = state & ~returned;
            // A header being added can already be available to WinMM. Only
            // reset once no queued or pending headers remain.
            if ((next & UINT32_MAX) == 0)
                next += uint64_t{1} << 32;
        } while (!state_.compare_exchange_weak(state, next, std::memory_order_acq_rel));
        // The bytes in the last available header precede any unbuffered data.
        return static_cast<uint32_t>(state >> 32);
    }

    uint32_t generation() const noexcept
    {
        return static_cast<uint32_t>(state_.load(std::memory_order_acquire) >> 32);
    }

private:
    // The mask of queued or pending headers, then the SysEx exhaustion generation.
    std::atomic<uint64_t> state_{0};
};

struct CaptureBuffer {
    std::array<uint8_t, captureBufferSize> bytes;
    MIDIHDR header{};
    std::atomic<bool> returnedAfterDrop{false};
    bool prepared = false;
};

struct CaptureState {
    explicit CaptureState(const WinMmApi& entryPoints) : api(entryPoints) {}

    bool tryClose() noexcept
    {
        if (!device)
            return true;
        if (std::any_of(buffers.begin(), buffers.end(), [](const CaptureBuffer& buffer) { return buffer.prepared; }))
            api.inputReset(device);
        for (auto& buffer : buffers)
            if (buffer.prepared && api.inputUnprepare(device, &buffer.header, sizeof(buffer.header)) == MMSYSERR_NOERROR)
                buffer.prepared = false;
        const MMRESULT status = api.inputClose(device);
        if (status != MMSYSERR_NOERROR && status != MMSYSERR_INVALHANDLE)
            return false;
        CallbackActivity::wait(callbacks);
        return true;
    }

    const WinMmApi api;
    HMIDIIN device = nullptr;
    CaptureState* nextClose = nullptr;
    WakeEvent wake;
    CallbackQueue queue;
    CaptureHeaders headers;
    std::array<CaptureBuffer, captureBuffers> buffers;
    std::atomic<unsigned int> callbacks{0};
    std::atomic<bool> accepting{false};
    std::atomic<bool> disconnected{false};
};

DeferredCloses<CaptureState> captureCloses;

void CALLBACK inputCallback(HMIDIIN, UINT message, DWORD_PTR context, DWORD_PTR data, DWORD_PTR milliseconds)
{
    auto& state = *reinterpret_cast<CaptureState*>(context);
    const CallbackActivity activity(state.callbacks);
    if (!state.accepting.load(std::memory_order_acquire))
        return;
    if (message == MIM_CLOSE)
    {
        state.disconnected.store(true, std::memory_order_release);
        SetEvent(state.wake.handle);
        return;
    }
    const bool longMessage = message == MIM_LONGDATA || message == MIM_LONGERROR;
    if (!longMessage && message != MIM_DATA && message != MIM_MOREDATA && message != MIM_ERROR)
        return;

    DWORD payload = static_cast<DWORD>(data);
    if (longMessage)
    {
        const auto* const header = reinterpret_cast<const MIDIHDR*>(data);
        if (!header || header->dwUser >= state.buffers.size() || &state.buffers[header->dwUser].header != header)
            return;
        payload = static_cast<DWORD>(header->dwUser);
    }
    const uint32_t generation = longMessage ? state.headers.returned(payload) : state.headers.generation();
    if (!state.queue.push({message, payload, static_cast<DWORD>(milliseconds), generation, 0}) && longMessage)
        state.buffers[payload].returnedAfterDrop.store(true, std::memory_order_release);
    SetEvent(state.wake.handle);
}

uint64_t inputTime(uint64_t started, DWORD milliseconds) noexcept
{
    constexpr uint64_t wrap = (uint64_t{1} << 32) * 1000000;
    const uint64_t now = hostTimeNs();
    const uint64_t elapsed = now >= started ? now - started : 0;
    const uint64_t ahead = (uint64_t(milliseconds) * 1000000 + wrap - elapsed % wrap) % wrap;
    return ahead > wrap / 2 ? now - std::min(elapsed, wrap - ahead) : now;
}

class WinInput final : public QueuedInput {
public:
    explicit WinInput(const WinMmApi& api) : state_(new CaptureState(api)) {}
    ~WinInput() override
    {
        state_->accepting.store(false, std::memory_order_release);
        if (worker_.joinable())
        {
            SetEvent(state_->wake.handle);
            worker_.join();
        }
        captureCloses.close(std::move(state_));
    }

    bool open(UINT index, const std::string& id, std::string& error)
    {
        captureCloses.retry();
        if (!state_->wake.handle)
        {
            error = "WinMM could not create an input wake event";
            return false;
        }
        MMRESULT status = state_->api.inputOpen(&state_->device, index, reinterpret_cast<DWORD_PTR>(&inputCallback),
                                                reinterpret_cast<DWORD_PTR>(state_.get()), CALLBACK_FUNCTION | MIDI_IO_STATUS);
        if (status != MMSYSERR_NOERROR)
        {
            error = errorText("open MIDI input", status);
            return false;
        }
        if (!verifyOpenDevice(state_->api, Direction::Input, id, index, error))
            return false;
        state_->accepting.store(true, std::memory_order_release);
        for (std::size_t i = 0; i < state_->buffers.size(); ++i)
        {
            auto& buffer = state_->buffers[i];
            buffer.header.lpData = reinterpret_cast<LPSTR>(buffer.bytes.data());
            buffer.header.dwBufferLength = static_cast<DWORD>(buffer.bytes.size());
            buffer.header.dwUser = i;
            status = state_->api.inputPrepare(state_->device, &buffer.header, sizeof(buffer.header));
            if (status != MMSYSERR_NOERROR)
            {
                error = errorText("prepare a MIDI input buffer", status);
                return false;
            }
            buffer.prepared = true;
            status = addBuffer(buffer);
            if (status != MMSYSERR_NOERROR)
            {
                error = errorText("queue a MIDI input buffer", status);
                return false;
            }
        }
        started_ = hostTimeNs();
        status = state_->api.inputStart(state_->device);
        if (status != MMSYSERR_NOERROR)
        {
            error = errorText("start MIDI input", status);
            return false;
        }
        try
        {
            worker_ = std::thread(&WinInput::run, this);
        }
        catch (const std::system_error& exception)
        {
            error = std::string("WinMM could not start the input worker: ") + exception.what();
            return false;
        }
        return true;
    }

private:
    MMRESULT addBuffer(CaptureBuffer& buffer) noexcept
    {
        const auto index = static_cast<unsigned int>(buffer.header.dwUser);
        state_->headers.beginAdd(index);
        const MMRESULT status = state_->api.inputAdd(state_->device, &buffer.header, sizeof(buffer.header));
        if (status != MMSYSERR_NOERROR)
            state_->headers.failedAdd(index);
        return status;
    }

    void recycle(CaptureBuffer& buffer) noexcept
    {
        buffer.header.dwBytesRecorded = 0;
        const MMRESULT status = addBuffer(buffer);
        if (status != MMSYSERR_NOERROR)
        {
            noteDroppedPacket();
            // This header cannot be replenished. The application can reopen
            // and configure a fresh set of capture buffers.
            markDisconnected();
        }
    }

    void reportLossThrough(uint32_t sequence) noexcept
    {
        while (reportedDrops_ != sequence)
        {
            noteDroppedPacket();
            ++reportedDrops_;
        }
    }

    void deliver(const InputPacket& packet) noexcept
    {
        reportLossThrough(packet.dropSequence);
        // Native completions can enter the raw queue in a different order
        // from their header returns. Never join bytes across an exhausted pool.
        const uint32_t generationChange = packet.nativeGeneration - nativeGeneration_;
        const bool stale = generationChange > UINT32_MAX / 2;
        if (generationChange && !stale)
        {
            nativeGeneration_ = packet.nativeGeneration;
            breakInputStream();
        }
        if (packet.message == MIM_LONGDATA || packet.message == MIM_LONGERROR)
        {
            auto& buffer = state_->buffers[packet.data];
            const DWORD bytes = buffer.header.dwBytesRecorded;
            if (!stale && packet.message == MIM_LONGDATA && bytes <= buffer.bytes.size())
                pushBytes(buffer.bytes.data(), bytes, inputTime(started_, packet.milliseconds));
            else
                noteDroppedPacket();
            recycle(buffer);
        }
        else if (stale || packet.message == MIM_ERROR)
        {
            noteDroppedPacket();
        }
        else
        {
            const uint8_t bytes[] = {static_cast<uint8_t>(packet.data), static_cast<uint8_t>(packet.data >> 8),
                                     static_cast<uint8_t>(packet.data >> 16)};
            const auto length = shortMessageLength(bytes[0]);
            if (length)
                pushBytes(bytes, length, inputTime(started_, packet.milliseconds));
            else
                noteDroppedPacket();
        }
    }

    void run() noexcept
    {
        while (state_->accepting.load(std::memory_order_acquire))
        {
            if (WaitForSingleObject(state_->wake.handle, INFINITE) != WAIT_OBJECT_0)
            {
                markDisconnected();
                return;
            }
            if (state_->disconnected.load(std::memory_order_acquire))
            {
                markDisconnected();
                return;
            }
            InputPacket packet{};
            while (state_->accepting.load(std::memory_order_acquire) && state_->queue.pop(packet))
                deliver(packet);

            uint32_t losses = 0;
            if (state_->queue.idleLosses(losses))
                reportLossThrough(losses);
            for (auto& buffer : state_->buffers)
            {
                if (!state_->accepting.load(std::memory_order_acquire))
                    return;
                if (buffer.returnedAfterDrop.exchange(false, std::memory_order_acq_rel))
                    recycle(buffer);
            }
        }
    }

    std::unique_ptr<CaptureState> state_;
    std::thread worker_;
    uint64_t started_ = 0;
    uint32_t reportedDrops_ = 0;
    uint32_t nativeGeneration_ = 0;
};

struct OutputBuffer {
    std::array<uint8_t, maxMessageSize> bytes;
    MIDIHDR header{};
    std::atomic<bool> inFlight{false};
    bool prepared = false;
};

struct OutputState {
    explicit OutputState(const WinMmApi& entryPoints) : api(entryPoints) {}

    bool tryClose() noexcept
    {
        if (!device)
            return true;
        if (std::any_of(buffers.begin(), buffers.end(), [](const OutputBuffer& buffer) {
                return buffer.inFlight.load(std::memory_order_acquire);
            }))
            api.outputReset(device);
        for (auto& buffer : buffers)
            if (buffer.prepared && api.outputUnprepare(device, &buffer.header, sizeof(buffer.header)) == MMSYSERR_NOERROR)
                buffer.prepared = false;
        const MMRESULT status = api.outputClose(device);
        if (status != MMSYSERR_NOERROR && status != MMSYSERR_INVALHANDLE)
            return false;
        CallbackActivity::wait(callbacks);
        return true;
    }

    const WinMmApi api;
    HMIDIOUT device = nullptr;
    OutputState* nextClose = nullptr;
    WakeEvent completed;
    std::array<OutputBuffer, 4> buffers;
    std::atomic<unsigned int> callbacks{0};
    std::atomic<bool> cancelled{false};
    std::atomic<bool> disconnected{false};
};

DeferredCloses<OutputState> outputCloses;

void CALLBACK outputCallback(HMIDIOUT, UINT message, DWORD_PTR context, DWORD_PTR data, DWORD_PTR)
{
    auto& state = *reinterpret_cast<OutputState*>(context);
    const CallbackActivity activity(state.callbacks);
    if (message == MOM_CLOSE)
    {
        state.disconnected.store(true, std::memory_order_release);
        SetEvent(state.completed.handle);
    }
    if (message != MOM_DONE)
        return;
    const auto* const header = reinterpret_cast<const MIDIHDR*>(data);
    if (header && header->dwUser < state.buffers.size() && &state.buffers[header->dwUser].header == header)
    {
        state.buffers[header->dwUser].inFlight.store(false, std::memory_order_release);
        SetEvent(state.completed.handle);
    }
}

class WinOutput final : public OutputPort {
public:
    explicit WinOutput(const WinMmApi& api) : state_(new OutputState(api)) {}
    ~WinOutput() override
    {
        outputCloses.close(std::move(state_));
    }

    bool open(UINT index, const std::string& id, std::string& error)
    {
        outputCloses.retry();
        if (!state_->completed.handle)
        {
            error = "WinMM could not create an output completion event";
            return false;
        }
        const MMRESULT status = state_->api.outputOpen(&state_->device, index,
                                                       reinterpret_cast<DWORD_PTR>(&outputCallback),
                                                       reinterpret_cast<DWORD_PTR>(state_.get()), CALLBACK_FUNCTION);
        if (status != MMSYSERR_NOERROR)
        {
            error = errorText("open MIDI output", status);
            return false;
        }
        if (!verifyOpenDevice(state_->api, Direction::Output, id, index, error))
            return false;
        id_ = id;
        return true;
    }

    void cancelPending() noexcept override
    {
        {
            const std::lock_guard<std::mutex> lock(submitMutex_);
            state_->cancelled.store(true, std::memory_order_release);
        }
        SetEvent(state_->completed.handle);
    }

    bool transmit(const uint8_t* bytes, std::size_t size, std::string& error) override
    {
        if (state_->disconnected.load(std::memory_order_acquire))
        {
            error = "WinMM MIDI output disconnected";
            return false;
        }
        if (bytes[0] == 0xf0)
            return sendLong(bytes, size, error);

        DWORD packed = 0;
        for (std::size_t i = 0; i < size; ++i)
            packed |= DWORD(bytes[i]) << (i * 8);
        return submit([&] { return state_->api.outputShort(state_->device, packed); }, "send MIDI output", error);
    }

private:
    bool stopped() const noexcept
    {
        return state_->cancelled.load(std::memory_order_acquire) ||
               state_->disconnected.load(std::memory_order_acquire);
    }

    bool waitForCompletion(bool retryNotReady, std::string& error)
    {
        if (stopped())
            return false;
        // A driver that returns NOTREADY may have no pending completion.
        const DWORD status = WaitForSingleObject(state_->completed.handle, retryNotReady ? 10 : 500);
        if (stopped() || (status != WAIT_OBJECT_0 && status != WAIT_TIMEOUT))
            return false;
        // Some drivers do not signal removal while there are pending messages
        // or while every send reports NOTREADY. Poll without scanning on each retry.
        const uint64_t now = hostTimeNs();
        if (now < nextRemovalCheck_)
            return true;
        nextRemovalCheck_ = now + 500000000;
        UINT index = 0;
        return resolve(state_->api, Direction::Output, id_, index, error);
    }

    template<class Send>
    bool submit(Send send, const char* operation, std::string& error)
    {
        for (;;)
        {
            MMRESULT status;
            {
                // Cancellation and native submission use the same lock. A
                // completed buffer cannot start another send after cancellation.
                const std::lock_guard<std::mutex> lock(submitMutex_);
                if (stopped())
                {
                    error = "WinMM MIDI output stopped before submission";
                    return false;
                }
                status = send();
            }
            if (status == MMSYSERR_NOERROR)
                return true;
            if (status != MIDIERR_NOTREADY || !waitForCompletion(true, error))
            {
                if (error.empty())
                    error = errorText(operation, status);
                return false;
            }
        }
    }

    bool sendLong(const uint8_t* bytes, std::size_t size, std::string& error)
    {
        do
        {
            for (std::size_t i = 0; i < state_->buffers.size(); ++i)
            {
                auto& buffer = state_->buffers[i];
                if (buffer.inFlight.load(std::memory_order_acquire))
                    continue;
                if (buffer.prepared)
                {
                    const MMRESULT status = state_->api.outputUnprepare(state_->device, &buffer.header, sizeof(buffer.header));
                    if (status != MMSYSERR_NOERROR)
                    {
                        error = errorText("recycle a SysEx output buffer", status);
                        return false;
                    }
                    buffer.prepared = false;
                }

                std::memcpy(buffer.bytes.data(), bytes, size);
                buffer.header = MIDIHDR{};
                buffer.header.lpData = reinterpret_cast<LPSTR>(buffer.bytes.data());
                buffer.header.dwBufferLength = static_cast<DWORD>(size);
                buffer.header.dwUser = i;
                const MMRESULT status = state_->api.outputPrepare(state_->device, &buffer.header, sizeof(buffer.header));
                if (status != MMSYSERR_NOERROR)
                {
                    error = errorText("prepare a SysEx output buffer", status);
                    return false;
                }
                buffer.prepared = true;
                return submit([&] {
                    buffer.inFlight.store(true, std::memory_order_release);
                    const MMRESULT result = state_->api.outputLong(state_->device, &buffer.header, sizeof(buffer.header));
                    if (result != MMSYSERR_NOERROR)
                        buffer.inFlight.store(false, std::memory_order_release);
                    return result;
                }, "send SysEx output", error);
            }
        } while (waitForCompletion(false, error));
        if (error.empty())
            error = "WinMM MIDI output stopped before a SysEx buffer became available";
        return false;
    }

    std::unique_ptr<OutputState> state_;
    std::mutex submitMutex_;
    std::string id_;
    uint64_t nextRemovalCheck_ = 0;
};

class WinMmDevices final : public DeviceType {
public:
    explicit WinMmDevices(const WinMmApi& api) : api_(api) {}

    std::unique_ptr<Input> openInput(const std::string& id, std::string& error) override
    {
        error.clear();
        UINT index = 0;
        if (!resolve(api_, Direction::Input, id, index, error))
            return nullptr;
        std::unique_ptr<WinInput> input(new WinInput(api_));
        return input->open(index, id, error) ? std::unique_ptr<Input>(input.release()) : nullptr;
    }

    std::unique_ptr<Output> openOutput(const std::string& id, std::string& error) override
    {
        error.clear();
        UINT index = 0;
        if (!resolve(api_, Direction::Output, id, index, error))
            return nullptr;
        std::unique_ptr<WinOutput> output(new WinOutput(api_));
        return output->open(index, id, error) ? makeScheduledOutput(std::move(output), error) : nullptr;
    }

protected:
    bool scan(std::vector<DeviceInfo>& devices, std::string&) override
    {
        for (const Direction direction : {Direction::Input, Direction::Output})
        {
            const auto ports = endpoints(api_, direction);
            for (const auto& port : ports)
            {
                if (!port.info.id.empty() && std::count_if(ports.begin(), ports.end(), [&](const Endpoint& candidate) {
                        return candidate.info.id == port.info.id;
                    }) == 1)
                    devices.push_back(port.info);
            }
        }
        return true;
    }

private:
    const WinMmApi api_;
};

} // namespace

std::unique_ptr<DeviceType> makeWinMmMidi(const WinMmApi& api)
{
    return std::unique_ptr<DeviceType>(new WinMmDevices(api));
}

std::unique_ptr<DeviceType> makeWinMmMidi()
{
    return makeWinMmMidi(WinMmApi{});
}

} // namespace detail
} // namespace Midi
END_NAMESPACE_DAF
