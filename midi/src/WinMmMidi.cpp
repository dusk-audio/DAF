// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC
#include "WinMmMidi.hpp"

#include <mmddk.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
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

struct CaptureGeneration {
    uint16_t definite;
    uint16_t possible;
};

struct InputPacket {
    UINT message;
    DWORD data;
    DWORD milliseconds;
    CaptureGeneration generation;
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

// WinMM returns a capture buffer when full or when the SysEx completes.
// A supported SysEx can fit in one header, and the pool can absorb a burst.
constexpr std::size_t captureBuffers = 16;

class CaptureHeaders {
public:
    void beginAdd(unsigned int index) noexcept
    {
        state_.fetch_or(pendingBit(index), std::memory_order_acq_rel);
    }

    void finishAdd(unsigned int index, bool success) noexcept
    {
        const uint64_t pending = pendingBit(index);
        const uint64_t queued = success ? uint64_t{1} << index : 0;
        uint64_t state = state_.load(std::memory_order_acquire);
        // A synchronous callback can return the header before the add finishes.
        while ((state & pending) &&
               !state_.compare_exchange_weak(state, (state & ~pending) | queued, std::memory_order_acq_rel)) {}
    }

    CaptureGeneration returned(unsigned int index) noexcept
    {
        const uint64_t returned = (uint64_t{1} << index) | pendingBit(index);
        uint64_t state = state_.load(std::memory_order_acquire);
        uint64_t next;
        do
        {
            next = state & ~returned;
            if ((next & queuedMask) == 0)
            {
                if ((next & pendingMask) == 0)
                    next += definiteStep;
                else
                    next = (next & ~possibleMask) | ((next + possibleStep) & possibleMask);
            }
        } while (!state_.compare_exchange_weak(state, next, std::memory_order_acq_rel));
        // The bytes in the last available header precede any unbuffered data.
        return generationOf(state);
    }

    CaptureGeneration generation() const noexcept
    {
        return generationOf(state_.load(std::memory_order_acquire));
    }

private:
    static_assert(captureBuffers <= 16, "Capture masks allow 16 headers");
    static constexpr uint64_t queuedMask = UINT16_MAX;
    static constexpr uint64_t pendingMask = queuedMask << 16;
    static constexpr uint64_t possibleMask = queuedMask << 32;
    static constexpr uint64_t possibleStep = uint64_t{1} << 32;
    static constexpr uint64_t definiteStep = uint64_t{1} << 48;

    static uint64_t pendingBit(unsigned int index) noexcept { return uint64_t{1} << (index + 16); }

    static CaptureGeneration generationOf(uint64_t state) noexcept
    {
        return {static_cast<uint16_t>(state >> 48), static_cast<uint16_t>(state >> 32)};
    }

    // Queued and pending header masks, then possible and definite exhaustion generations.
    std::atomic<uint64_t> state_{0};
};

struct CaptureBuffer {
    std::array<uint8_t, maxMessageSize> bytes;
    MIDIHDR header{};
    std::atomic<bool> returnedAfterDrop{false};
    bool prepared = false;
};

struct CaptureState {
    explicit CaptureState(const WinMmApi& entryPoints) : api(entryPoints)
    {
        removalCheck.lpData = &removalCheckByte;
        removalCheck.dwBufferLength = 1;
    }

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
    MIDIHDR removalCheck{};
    char removalCheckByte = 0;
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
    const auto generation = longMessage ? state.headers.returned(payload) : state.headers.generation();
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
        status = state_->api.inputStart(state_->device);
        if (status != MMSYSERR_NOERROR)
        {
            error = errorText("start MIDI input", status);
            return false;
        }
        // The driver counts from the end of this call, which can take some milliseconds.
        started_ = hostTimeNs();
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

    // Windows MIDI Services, which is behind WinMM in current versions of Windows 11, does not close the
    // input of a device that is gone. The open handle stays silent, even when the device comes back, and
    // it takes no more buffers.
    bool needsReconnect() const noexcept override
    {
        const uint64_t now = hostTimeNs();
        if (!removed_ && now >= nextRemovalCheck_)
        {
            nextRemovalCheck_ = now + 500000000;
            MIDIHDR& header = state_->removalCheck;
            MMRESULT status = state_->api.inputPrepare(state_->device, &header, sizeof(header));
            // WinMM does not ask the driver about a header that is still prepared, after a removal between these calls.
            if (status == MMSYSERR_NOERROR)
                status = state_->api.inputUnprepare(state_->device, &header, sizeof(header));
            removed_ = status == MMSYSERR_NODRIVER;
        }
        return removed_ || QueuedInput::needsReconnect();
    }

private:
    MMRESULT addBuffer(CaptureBuffer& buffer) noexcept
    {
        const auto index = static_cast<unsigned int>(buffer.header.dwUser);
        state_->headers.beginAdd(index);
        const MMRESULT status = state_->api.inputAdd(state_->device, &buffer.header, sizeof(buffer.header));
        state_->headers.finishAdd(index, status == MMSYSERR_NOERROR);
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

    void discardIncompleteAfterPossibleGap() noexcept
    {
        if (possibleGap_)
        {
            breakInputStream();
            possibleGap_ = false;
        }
    }

    void deliver(const InputPacket& packet) noexcept
    {
        reportLossThrough(packet.dropSequence);
        // Native completions can enter the raw queue in a different order
        // from their header returns. Never join bytes across an exhausted pool.
        const auto generationChange = static_cast<uint16_t>(packet.generation.definite - nativeGeneration_.definite);
        const auto possibleChange = static_cast<uint16_t>(packet.generation.possible - nativeGeneration_.possible);
        const bool stale = generationChange > UINT16_MAX / 2 ||
                           (generationChange == 0 && possibleChange > UINT16_MAX / 2);
        if (generationChange && !stale)
        {
            nativeGeneration_ = packet.generation;
            breakInputStream();
            possibleGap_ = false;
        }
        else if (possibleChange && !stale)
        {
            nativeGeneration_.possible = packet.generation.possible;
            possibleGap_ = true;
        }
        if (packet.message == MIM_LONGDATA || packet.message == MIM_LONGERROR)
        {
            auto& buffer = state_->buffers[packet.data];
            const DWORD bytes = buffer.header.dwBytesRecorded;
            if (!stale && packet.message == MIM_LONGDATA && bytes <= buffer.bytes.size())
            {
                // A replacement may already have been queued. Preserve a
                // continuation with explicit EOX, but don't synthesize EOX
                // if another message starts before it.
                if (possibleGap_)
                {
                    const auto end = buffer.bytes.begin() + bytes;
                    const auto status = std::find_if(buffer.bytes.begin(), end, [](uint8_t byte) {
                        return byte >= 0x80 && byte < 0xf8;
                    });
                    if (status != end && *status != 0xf7)
                        discardIncompleteAfterPossibleGap();
                }
                pushBytes(buffer.bytes.data(), bytes, inputTime(started_, packet.milliseconds));
            }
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
            {
                // Non-real-time short status can implicitly end SysEx. If
                // capture may have stopped, that would publish a partial message.
                if (bytes[0] < 0xf7)
                    discardIncompleteAfterPossibleGap();
                pushBytes(bytes, length, inputTime(started_, packet.milliseconds));
            }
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
    // Used by needsReconnect() on the control thread only
    mutable uint64_t nextRemovalCheck_ = 0;
    mutable bool removed_ = false;
    uint64_t started_ = 0;
    uint32_t reportedDrops_ = 0;
    CaptureGeneration nativeGeneration_{};
    bool possibleGap_ = false;
};

struct OutputBuffer {
    std::array<uint8_t, maxMessageSize> bytes;
    MIDIHDR header{};
    std::atomic<bool> inFlight{false};
    bool prepared = false;
};

HMODULE retainOutputModule() noexcept
{
    HMODULE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                       reinterpret_cast<LPCWSTR>(&retainOutputModule), &module);
    return module;
}

class DeferredOutputJoin {
public:
    DeferredOutputJoin() : work_(CreateThreadpoolWork(&join, this, nullptr)) {}

    ~DeferredOutputJoin()
    {
        if (work_)
            CloseThreadpoolWork(work_);
        if (module_)
            FreeLibrary(module_);
    }

    bool ready() const noexcept { return work_ && module_; }

    static void start(std::unique_ptr<DeferredOutputJoin> task, std::thread& worker) noexcept
    {
        task->worker_ = std::move(worker);
        const PTP_WORK work = task.release()->work_;
        SubmitThreadpoolWork(work);
    }

private:
    static void CALLBACK join(PTP_CALLBACK_INSTANCE instance, void* context, PTP_WORK) noexcept
    {
        std::unique_ptr<DeferredOutputJoin> task(static_cast<DeferredOutputJoin*>(context));
        CallbackMayRunLong(instance);
        task->worker_.join();
        // Both the C++ thread entry and the native cleanup are finished. Let
        // Windows release the module after this callback returns as well.
        FreeLibraryWhenCallbackReturns(instance, task->module_);
        task->module_ = nullptr;
    }

    HMODULE module_ = retainOutputModule();
    const PTP_WORK work_;
    std::thread worker_;
};

struct OutputState {
    explicit OutputState(const WinMmApi& entryPoints) : api(entryPoints) {}
    ~OutputState() { if (module) FreeLibrary(module); }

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

    enum : unsigned { cancelled = 1, disconnected = 2, submitting = 4 };
    const WinMmApi api;
    // A close failure can leave this WinMM callback registered after the
    // scheduler has exited and released its own reference to the module.
    const HMODULE module = retainOutputModule();
    HMIDIOUT device = nullptr;
    OutputState* nextClose = nullptr;
    WakeEvent completed;
    std::array<OutputBuffer, 4> buffers;
    std::atomic<unsigned int> callbacks{0};
    std::atomic<unsigned int> submission{0};
};

DeferredCloses<OutputState> outputCloses;

void CALLBACK outputCallback(HMIDIOUT, UINT message, DWORD_PTR context, DWORD_PTR data, DWORD_PTR)
{
    auto& state = *reinterpret_cast<OutputState*>(context);
    const CallbackActivity activity(state.callbacks);
    if (message == MOM_CLOSE)
    {
        state.submission.fetch_or(OutputState::disconnected, std::memory_order_release);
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
        deferredJoin_.reset(new DeferredOutputJoin);
        if (!state_->module || !deferredJoin_->ready())
        {
            error = "WinMM could not retain the output worker for asynchronous close";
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

    bool needsReconnect() const noexcept override
    {
        // MOM_CLOSE can arrive while the scheduler is asleep. Read the callback
        // cookie directly so it never needs a pointer back to the scheduler.
        return (state_->submission.load(std::memory_order_acquire) & OutputState::disconnected) != 0;
    }

    void cancelPending() noexcept override
    {
        const auto previous = state_->submission.fetch_or(OutputState::cancelled, std::memory_order_acq_rel);
        closeInBackground_ = (previous & OutputState::submitting) != 0;
        SetEvent(state_->completed.handle);
    }

    bool deferWorkerJoin(std::thread& worker) noexcept override
    {
        if (!closeInBackground_)
            return false;
        DeferredOutputJoin::start(std::move(deferredJoin_), worker);
        return true;
    }

    bool transmit(const uint8_t* bytes, std::size_t size, std::string& error) override
    {
        using namespace std::chrono;
        if (stopped())
        {
            error = "WinMM MIDI output disconnected. Close and reopen the port";
            return false;
        }

        // A full buffer pool and a driver returning NOTREADY can both be
        // waiting for the same SysEx to drain. Give them one deadline, with
        // the MIDI DIN wire time of all outstanding bytes plus two seconds.
        auto allowance = microseconds(seconds(2));
        for (const auto& buffer : state_->buffers)
            if (buffer.inFlight.load(std::memory_order_acquire))
                allowance += microseconds(320) * buffer.header.dwBufferLength;
        const auto deadline = steady_clock::now() + allowance;
        if (bytes[0] == 0xf0)
            return sendLong(bytes, size, deadline, error);

        DWORD packed = 0;
        for (std::size_t i = 0; i < size; ++i)
            packed |= DWORD(bytes[i]) << (i * 8);
        return submit([&] { return state_->api.outputShort(state_->device, packed); }, "send MIDI output", deadline, error);
    }

private:
    using Deadline = std::chrono::steady_clock::time_point;

    bool stopped() const noexcept
    {
        return (state_->submission.load(std::memory_order_acquire) &
                (OutputState::cancelled | OutputState::disconnected)) != 0;
    }

    bool waitForCompletion(bool retryNotReady, Deadline deadline, std::string& error)
    {
        using namespace std::chrono;
        const auto start = steady_clock::now();
        if (stopped() || start >= deadline)
            return false;
        // A driver that returns NOTREADY may have no pending completion.
        const DWORD remaining = static_cast<DWORD>(duration_cast<milliseconds>(deadline - start).count()) + 1;
        const DWORD timeout = std::min<DWORD>(retryNotReady ? 10 : 500, remaining);
        const DWORD status = WaitForSingleObject(state_->completed.handle, timeout);
        const auto now = steady_clock::now();
        if (stopped() || now >= deadline || (status != WAIT_OBJECT_0 && status != WAIT_TIMEOUT))
            return false;
        // Some drivers do not signal removal while there are pending messages
        // or while every send reports NOTREADY. Poll without scanning on each retry.
        if (now < nextRemovalCheck_)
            return true;
        nextRemovalCheck_ = now + milliseconds(500);
        UINT index = 0;
        return resolve(state_->api, Direction::Output, id_, index, error) && !stopped() && steady_clock::now() < deadline;
    }

    template<class Send>
    bool submit(Send send, const char* operation, Deadline deadline, std::string& error)
    {
        using namespace std::chrono;
        for (;;)
        {
            // Admission and cancellation compete in one atomic operation.
            // An admitted driver call may block without holding a lock.
            unsigned int expected = 0;
            if (!state_->submission.compare_exchange_strong(expected, OutputState::submitting,
                                                            std::memory_order_acq_rel))
            {
                error = "WinMM MIDI output stopped before submission";
                return false;
            }
            const MMRESULT status = send();
            state_->submission.fetch_and(~unsigned(OutputState::submitting), std::memory_order_release);
            if (status == MMSYSERR_NOERROR)
                return true;
            if (status == MIDIERR_NOTREADY && waitForCompletion(true, deadline, error))
                continue;
            if (error.empty())
                error = status == MIDIERR_NOTREADY && steady_clock::now() >= deadline && !stopped()
                      ? "WinMM MIDI output stayed busy. Close and reopen the port"
                      : errorText(operation, status);
            return false;
        }
    }

    bool sendLong(const uint8_t* bytes, std::size_t size, Deadline deadline, std::string& error)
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
                }, "send SysEx output", deadline, error);
            }
        } while (waitForCompletion(false, deadline, error));
        if (error.empty())
            error = !stopped() && std::chrono::steady_clock::now() >= deadline
                  ? "WinMM timed out waiting for a SysEx output buffer. Close and reopen the port"
                  : "WinMM MIDI output stopped before a SysEx buffer became available";
        return false;
    }

    std::unique_ptr<OutputState> state_;
    std::unique_ptr<DeferredOutputJoin> deferredJoin_;
    std::string id_;
    Deadline nextRemovalCheck_{};
    bool closeInBackground_ = false;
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
