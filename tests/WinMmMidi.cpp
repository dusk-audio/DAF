// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC
#undef NDEBUG
#include "midi/src/WinMmMidi.hpp"

#include <mmddk.h>
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <cwchar>
#include <mutex>
#include <thread>

using namespace DAF_NAMESPACE::Midi;
using namespace DAF_NAMESPACE::Midi::detail;

namespace {

struct NativeDevice {
    const wchar_t* name;
    const wchar_t* path;
    bool valid = true;

    NativeDevice(const wchar_t* name, const wchar_t* path, bool valid = true)
        : name(name), path(path), valid(valid) {}
};

struct SentPacket {
    uint64_t time;
    DWORD packed;
    MIDIHDR* header;
    std::vector<uint8_t> bytes;
};

using InputCallback = void (CALLBACK*)(HMIDIIN, UINT, DWORD_PTR, DWORD_PTR, DWORD_PTR);
using OutputCallback = void (CALLBACK*)(HMIDIOUT, UINT, DWORD_PTR, DWORD_PTR, DWORD_PTR);

struct Fixture;
Fixture* fixture = nullptr;
thread_local bool inDriverCallback = false;

struct DriverCall {
    DriverCall() { assert(!inDriverCallback); inDriverCallback = true; }
    ~DriverCall() { inDriverCallback = false; }
};

struct Fixture {
    Fixture() { assert(fixture == nullptr); fixture = this; }
    ~Fixture() { fixture = nullptr; }

    std::vector<NativeDevice> inputDevices{
        {L"Keys \u00e9", L"\\\\?\\MIDI#keys"}, {L"Unavailable", L"bad", false}, {L"Other Keys", L"other"},
        {L"Legacy Twin", nullptr}, {L"Legacy Twin", nullptr}, {L"Legacy Single", nullptr}};
    std::vector<NativeDevice> outputDevices{{L"Output", L"output"}};
    std::mutex mutex;
    std::condition_variable ready;
    std::vector<MIDIHDR*> inputBuffers;
    std::vector<MIDIHDR*> outputBuffers;
    std::vector<SentPacket> sent;
    std::vector<uint8_t> synchronousInput;
    InputCallback input = nullptr;
    OutputCallback output = nullptr;
    DWORD_PTR inputCookie = 0, outputCookie = 0;
    unsigned inputIndex = 99, outputIndex = 99;
    unsigned inputPrepared = 0, inputUnprepared = 0, inputStarts = 0, inputCloses = 0;
    unsigned outputPrepared = 0, outputUnprepared = 0, outputCloses = 0, outputResets = 0;
    unsigned shortOutputAttempts = 0, longOutputAttempts = 0;
    std::size_t sendsAtLastScan = 0;
    unsigned failInputPrepareAt = 0;
    bool inputRemoved = false, removeInputInPrepare = false;
    uint64_t inputStarted = 0;
    unsigned failInputCloses = 0, failOutputCloses = 0;
    bool moveInputOnOpen = false, moveOutputOnOpen = false;
    bool pauseRecycle = false, pauseRecycleAfterQueue = false, recyclePaused = false;
    bool pauseOutputPrepare = false, outputPreparePaused = false;
    bool pauseOutputLong = false, outputLongPaused = false, controlCloseReturned = false;
    std::atomic<bool> deferOutputDone{false};
    std::atomic<bool> outputNotReady{false};
    std::atomic<bool> outputPresent{true};

    static HMIDIIN inputHandle() { return reinterpret_cast<HMIDIIN>(1); }
    static HMIDIOUT outputHandle() { return reinterpret_cast<HMIDIOUT>(2); }

    void receiveShort(DWORD packed, DWORD time)
    {
        DriverCall guard;
        input(inputHandle(), MIM_DATA, inputCookie, packed, time);
    }
    void capture(const std::vector<uint8_t>& bytes, DWORD time, UINT kind = MIM_LONGDATA)
    {
        MIDIHDR* header;
        {
            const std::lock_guard<std::mutex> lock(mutex);
            assert(!inputBuffers.empty());
            header = inputBuffers.front();
            inputBuffers.erase(inputBuffers.begin());
        }
        inputDone(header, bytes, time, kind);
    }
    void inputDone(MIDIHDR* header, const std::vector<uint8_t>& bytes, DWORD time, UINT kind)
    {
        assert(bytes.size() <= header->dwBufferLength);
        header->dwFlags = MHDR_PREPARED | MHDR_DONE;
        header->dwBytesRecorded = static_cast<DWORD>(bytes.size());
        std::memcpy(header->lpData, bytes.data(), bytes.size());
        DriverCall guard;
        input(inputHandle(), kind, inputCookie, reinterpret_cast<DWORD_PTR>(header), time);
    }
    void waitForSends(std::size_t count)
    {
        std::unique_lock<std::mutex> lock(mutex);
        assert(ready.wait_for(lock, std::chrono::seconds(3), [&] { return sent.size() >= count; }));
    }
    void queueSysExBurst(Output& port, std::size_t length)
    {
        deferOutputDone.store(true);
        std::string error;
        Message message;
        message.bytes.assign(length, 1);
        message.bytes.front() = 0xf0;
        message.bytes.back() = 0xf7;
        for (unsigned i = 0; i < 5; ++i)
            assert(port.send(message, error));
        message.bytes = {0xb0, 64, 0};
        assert(port.send(message, error));

        // The worker checks for device removal while waiting for a callback
        // to free one of the four headers. Wait until it has entered that loop.
        std::unique_lock<std::mutex> lock(mutex);
        assert(ready.wait_for(lock, std::chrono::seconds(3), [&] { return sendsAtLastScan == 4; }));
    }
    void waitForOutputAttempts(unsigned count, bool sysEx = false)
    {
        std::unique_lock<std::mutex> lock(mutex);
        assert(ready.wait_for(lock, std::chrono::seconds(3), [&] {
            return (sysEx ? longOutputAttempts : shortOutputAttempts) >= count;
        }));
    }
    void waitForOutputCloses(unsigned count)
    {
        std::unique_lock<std::mutex> lock(mutex);
        assert(ready.wait_for(lock, std::chrono::seconds(3), [&] { return outputCloses >= count; }));
    }
    void waitForBuffers(std::size_t count)
    {
        std::unique_lock<std::mutex> lock(mutex);
        assert(ready.wait_for(lock, std::chrono::seconds(3), [&] { return inputBuffers.size() >= count; }));
    }
    void waitForRecyclePause()
    {
        std::unique_lock<std::mutex> lock(mutex);
        assert(ready.wait_for(lock, std::chrono::seconds(3), [&] { return recyclePaused; }));
    }
    void pauseNextRecycle(bool afterQueue = false)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        recyclePaused = false;
        pauseRecycle = true;
        pauseRecycleAfterQueue = afterQueue;
    }
    void maybePauseRecycle(std::unique_lock<std::mutex>& lock, bool queued)
    {
        if (!pauseRecycle || pauseRecycleAfterQueue != queued)
            return;
        recyclePaused = true;
        ready.notify_all();
        assert(ready.wait_for(lock, std::chrono::seconds(3), [&] { return !pauseRecycle; }));
    }
    void resumeRecycle(const std::vector<uint8_t>& synchronous = {})
    {
        const std::lock_guard<std::mutex> lock(mutex);
        synchronousInput = synchronous;
        pauseRecycle = false;
        ready.notify_all();
    }
    void pauseNextOutputPrepare()
    {
        const std::lock_guard<std::mutex> lock(mutex);
        pauseOutputPrepare = true;
    }
    void waitForOutputPreparePause()
    {
        std::unique_lock<std::mutex> lock(mutex);
        assert(ready.wait_for(lock, std::chrono::seconds(3), [&] { return outputPreparePaused; }));
    }
    void resumeOutputPrepare()
    {
        const std::lock_guard<std::mutex> lock(mutex);
        pauseOutputPrepare = false;
        ready.notify_all();
    }
    void waitForOutputLongPause()
    {
        std::unique_lock<std::mutex> lock(mutex);
        assert(ready.wait_for(lock, std::chrono::seconds(3), [&] { return outputLongPaused; }));
    }
    void noteControlCloseReturned()
    {
        const std::lock_guard<std::mutex> lock(mutex);
        controlCloseReturned = true;
        ready.notify_all();
    }
    void releaseDriverAfterControlClose()
    {
        std::unique_lock<std::mutex> lock(mutex);
        assert(ready.wait_for(lock, std::chrono::seconds(3), [&] { return controlCloseReturned; }));
        assert(outputCloses == 0);
        pauseOutputLong = false;
        ready.notify_all();
    }
    void disconnectOutput()
    {
        DriverCall guard;
        output(outputHandle(), MOM_CLOSE, outputCookie, 0, 0);
    }
    void outputDone(MIDIHDR* header)
    {
        header->dwFlags = MHDR_PREPARED | MHDR_DONE;
        DriverCall guard;
        output(outputHandle(), MOM_DONE, outputCookie, reinterpret_cast<DWORD_PTR>(header), 0);
    }
    void completeOldestOutput()
    {
        MIDIHDR* header;
        {
            const std::lock_guard<std::mutex> lock(mutex);
            assert(!outputBuffers.empty());
            header = outputBuffers.front();
            outputBuffers.erase(outputBuffers.begin());
        }
        outputDone(header);
    }

    template<class Caps>
    static MMRESULT caps(const std::vector<NativeDevice>& devices, UINT_PTR index, Caps* caps, UINT bytes)
    {
        assert(!inDriverCallback && index < devices.size() && bytes == sizeof(Caps));
        const auto& d = devices[index];
        if (!d.valid)
            return MMSYSERR_BADDEVICEID;
        *caps = Caps{};
        caps->wMid = 7;
        caps->wPid = 11;
        const std::size_t length = std::wcslen(d.name);
        assert(length < MAXPNAMELEN);
        std::copy_n(d.name, length, caps->szPname);
        return MMSYSERR_NOERROR;
    }

    static MMRESULT query(const std::vector<NativeDevice>& devices, UINT_PTR index, UINT message, DWORD_PTR data,
                          DWORD_PTR size)
    {
        assert(!inDriverCallback && index < devices.size() && data);
        const auto* path = devices[index].path;
        if (!path)
            return MMSYSERR_NOTSUPPORTED;
        const auto bytes = (std::wcslen(path) + 1) * sizeof(wchar_t);
        if (message == DRV_QUERYDEVICEINTERFACESIZE)
        {
            assert(size == 0);
            *reinterpret_cast<ULONG*>(data) = static_cast<ULONG>(bytes);
        }
        else
        {
            assert(message == DRV_QUERYDEVICEINTERFACE && size >= bytes);
            std::memcpy(reinterpret_cast<void*>(data), path, bytes);
        }
        return MMSYSERR_NOERROR;
    }

    static UINT WINAPI inputCount() { return static_cast<UINT>(fixture->inputDevices.size()); }
    static UINT WINAPI outputCount()
    {
        const std::lock_guard<std::mutex> lock(fixture->mutex);
        fixture->sendsAtLastScan = fixture->sent.size();
        fixture->ready.notify_all();
        return fixture->outputPresent.load() ? static_cast<UINT>(fixture->outputDevices.size()) : 0;
    }
    static MMRESULT WINAPI inputCaps(UINT_PTR index, LPMIDIINCAPSW result, UINT bytes)
    { return caps(fixture->inputDevices, index, result, bytes); }
    static MMRESULT WINAPI outputCaps(UINT_PTR index, LPMIDIOUTCAPSW result, UINT bytes)
    { return caps(fixture->outputDevices, index, result, bytes); }
    static MMRESULT WINAPI inputMessage(HMIDIIN index, UINT message, DWORD_PTR data, DWORD_PTR size)
    { return query(fixture->inputDevices, reinterpret_cast<UINT_PTR>(index), message, data, size); }
    static MMRESULT WINAPI outputMessage(HMIDIOUT index, UINT message, DWORD_PTR data, DWORD_PTR size)
    { return query(fixture->outputDevices, reinterpret_cast<UINT_PTR>(index), message, data, size); }

    static MMRESULT WINAPI inputOpen(LPHMIDIIN handle, UINT index, DWORD_PTR callback, DWORD_PTR cookie, DWORD flags)
    {
        assert(!inDriverCallback && (flags & CALLBACK_TYPEMASK) == CALLBACK_FUNCTION);
        fixture->inputIndex = index;
        if (fixture->moveInputOnOpen)
            std::swap(fixture->inputDevices[0], fixture->inputDevices[2]);
        fixture->input = reinterpret_cast<InputCallback>(callback);
        fixture->inputCookie = cookie;
        *handle = inputHandle();
        return MMSYSERR_NOERROR;
    }
    static MMRESULT WINAPI inputPrepare(HMIDIIN, LPMIDIHDR header, UINT size)
    {
        assert(!inDriverCallback && size == sizeof(*header) && header->lpData && header->dwBufferLength);
        if (header->dwFlags & MHDR_PREPARED)
            return MMSYSERR_NOERROR;
        if (fixture->inputRemoved)
            return MMSYSERR_NODRIVER;
        ++fixture->inputPrepared;
        if (fixture->inputPrepared == fixture->failInputPrepareAt)
            return MMSYSERR_NOMEM;
        header->dwFlags = MHDR_PREPARED;
        fixture->inputRemoved = fixture->removeInputInPrepare;
        return MMSYSERR_NOERROR;
    }
    static MMRESULT WINAPI inputAdd(HMIDIIN, LPMIDIHDR header, UINT size)
    {
        assert(!inDriverCallback && size == sizeof(*header) && (header->dwFlags & MHDR_PREPARED));
        std::unique_lock<std::mutex> lock(fixture->mutex);
        fixture->maybePauseRecycle(lock, false);
        assert(std::find(fixture->inputBuffers.begin(), fixture->inputBuffers.end(), header) == fixture->inputBuffers.end());
        if (!fixture->synchronousInput.empty())
        {
            std::vector<uint8_t> bytes;
            bytes.swap(fixture->synchronousInput);
            lock.unlock();
            fixture->inputDone(header, bytes, 0, MIM_LONGDATA);
            return MMSYSERR_NOERROR;
        }
        header->dwFlags = MHDR_PREPARED | MHDR_INQUEUE;
        fixture->inputBuffers.push_back(header);
        fixture->ready.notify_all();
        fixture->maybePauseRecycle(lock, true);
        return MMSYSERR_NOERROR;
    }
    static MMRESULT WINAPI inputStart(HMIDIIN)
    {
        assert(!inDriverCallback);
        ++fixture->inputStarts;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        fixture->inputStarted = hostTimeNs();
        return MMSYSERR_NOERROR;
    }
    static MMRESULT WINAPI inputReset(HMIDIIN)
    {
        assert(!inDriverCallback);
        const auto returned = std::move(fixture->inputBuffers);
        fixture->inputBuffers.clear();
        for (auto* header : returned)
        {
            header->dwFlags = MHDR_PREPARED | MHDR_DONE;
            header->dwBytesRecorded = 0;
            DriverCall guard;
            fixture->input(inputHandle(), MIM_LONGDATA, fixture->inputCookie, reinterpret_cast<DWORD_PTR>(header), 0);
        }
        return MMSYSERR_NOERROR;
    }
    static MMRESULT WINAPI inputUnprepare(HMIDIIN, LPMIDIHDR header, UINT)
    {
        assert(!inDriverCallback && !(header->dwFlags & MHDR_INQUEUE));
        if (fixture->inputRemoved)
            return MMSYSERR_NODRIVER;
        ++fixture->inputUnprepared;
        header->dwFlags = 0;
        return MMSYSERR_NOERROR;
    }
    static MMRESULT WINAPI inputClose(HMIDIIN)
    {
        assert(!inDriverCallback && fixture->inputBuffers.empty());
        ++fixture->inputCloses;
        if (fixture->failInputCloses > 0)
        {
            --fixture->failInputCloses;
            return MMSYSERR_NOMEM;
        }
        DriverCall guard;
        fixture->input(inputHandle(), MIM_CLOSE, fixture->inputCookie, 0, 0);
        return MMSYSERR_NOERROR;
    }
    static MMRESULT WINAPI outputOpen(LPHMIDIOUT handle, UINT index, DWORD_PTR callback, DWORD_PTR cookie, DWORD flags)
    {
        assert(!inDriverCallback && index < fixture->outputDevices.size() && flags == CALLBACK_FUNCTION);
        fixture->outputIndex = index;
        if (fixture->moveOutputOnOpen)
            std::swap(fixture->outputDevices[0], fixture->outputDevices[1]);
        fixture->output = reinterpret_cast<OutputCallback>(callback);
        fixture->outputCookie = cookie;
        *handle = outputHandle();
        return MMSYSERR_NOERROR;
    }
    static MMRESULT WINAPI outputPrepare(HMIDIOUT, LPMIDIHDR header, UINT size)
    {
        assert(!inDriverCallback && size == sizeof(*header) && header->lpData && header->dwBufferLength && !header->dwFlags);
        std::unique_lock<std::mutex> lock(fixture->mutex);
        if (fixture->pauseOutputPrepare)
        {
            fixture->outputPreparePaused = true;
            fixture->ready.notify_all();
            assert(fixture->ready.wait_for(lock, std::chrono::seconds(3), [] { return !fixture->pauseOutputPrepare; }));
        }
        ++fixture->outputPrepared;
        header->dwFlags = MHDR_PREPARED;
        return MMSYSERR_NOERROR;
    }
    static MMRESULT WINAPI outputShort(HMIDIOUT, DWORD packed)
    {
        assert(!inDriverCallback);
        const std::lock_guard<std::mutex> lock(fixture->mutex);
        ++fixture->shortOutputAttempts;
        fixture->ready.notify_all();
        if (fixture->outputNotReady.load())
            return MIDIERR_NOTREADY;
        fixture->sent.push_back({hostTimeNs(), packed, nullptr, {}});
        return MMSYSERR_NOERROR;
    }
    static MMRESULT WINAPI outputLong(HMIDIOUT, LPMIDIHDR header, UINT size)
    {
        assert(!inDriverCallback && size == sizeof(*header) && header->dwFlags == MHDR_PREPARED);
        const bool defer = fixture->deferOutputDone.load();
        {
            std::unique_lock<std::mutex> lock(fixture->mutex);
            ++fixture->longOutputAttempts;
            fixture->ready.notify_all();
            if (fixture->outputNotReady.load())
                return MIDIERR_NOTREADY;
            header->dwFlags = MHDR_PREPARED | MHDR_INQUEUE;
            const auto* begin = reinterpret_cast<const uint8_t*>(header->lpData);
            fixture->sent.push_back({hostTimeNs(), 0, header, {begin, begin + header->dwBufferLength}});
            if (defer)
                fixture->outputBuffers.push_back(header);
            fixture->ready.notify_all();
            if (fixture->pauseOutputLong)
            {
                fixture->outputLongPaused = true;
                fixture->ready.notify_all();
                assert(fixture->ready.wait_for(lock, std::chrono::seconds(5), [] { return !fixture->pauseOutputLong; }));
            }
        }
        if (!defer)
            fixture->outputDone(header);
        return MMSYSERR_NOERROR;
    }
    static MMRESULT WINAPI outputReset(HMIDIOUT)
    {
        assert(!inDriverCallback);
        ++fixture->outputResets;
        for (auto* header : fixture->outputBuffers)
            fixture->outputDone(header);
        fixture->outputBuffers.clear();
        return MMSYSERR_NOERROR;
    }
    static MMRESULT WINAPI outputUnprepare(HMIDIOUT, LPMIDIHDR header, UINT)
    {
        assert(!inDriverCallback && !(header->dwFlags & MHDR_INQUEUE));
        ++fixture->outputUnprepared;
        header->dwFlags = 0;
        return MMSYSERR_NOERROR;
    }
    static MMRESULT WINAPI outputClose(HMIDIOUT)
    {
        const std::lock_guard<std::mutex> lock(fixture->mutex);
        assert(!inDriverCallback && fixture->outputBuffers.empty());
        ++fixture->outputCloses;
        if (fixture->failOutputCloses > 0)
        {
            --fixture->failOutputCloses;
            return MMSYSERR_NOMEM;
        }
        fixture->disconnectOutput();
        fixture->ready.notify_all();
        return MMSYSERR_NOERROR;
    }

    WinMmApi api() const
    {
        WinMmApi result;
        result.inputCount = inputCount;
        result.outputCount = outputCount;
        result.inputCaps = inputCaps;
        result.outputCaps = outputCaps;
        result.inputMessage = inputMessage;
        result.outputMessage = outputMessage;
        result.inputOpen = inputOpen;
        result.inputPrepare = inputPrepare;
        result.inputAdd = inputAdd;
        result.inputStart = inputStart;
        result.inputReset = inputReset;
        result.inputUnprepare = inputUnprepare;
        result.inputClose = inputClose;
        result.outputOpen = outputOpen;
        result.outputPrepare = outputPrepare;
        result.outputShort = outputShort;
        result.outputLong = outputLong;
        result.outputReset = outputReset;
        result.outputUnprepare = outputUnprepare;
        result.outputClose = outputClose;
        return result;
    }
};

std::string deviceId(DeviceType& type, Direction direction, const std::string& name)
{
    std::string error;
    const auto devices = type.devices(error);
    assert(error.empty());
    const auto it = std::find_if(devices.begin(), devices.end(), [&](const DeviceInfo& info) {
        return info.direction == direction && info.name == name;
    });
    assert(it != devices.end());
    return it->id;
}

Message receive(Input& port)
{
    Message message;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!port.read(message))
    {
        assert(std::chrono::steady_clock::now() < until);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return message;
}

void inputLifecycle()
{
    Fixture native;
    auto type = makeWinMmMidi(native.api());
    std::string error;
    const auto id = deviceId(*type, Direction::Input, "Keys \xc3\xa9");
    const auto fallback = deviceId(*type, Direction::Input, "Legacy Single");
    assert(id.find("\\\\?\\MIDI#keys") != std::string::npos && fallback.find("Legacy Single") != std::string::npos);
    const auto snapshot = type->devices(error);
    assert(snapshot.size() == 4 && error.empty());
    std::swap(native.inputDevices[0], native.inputDevices[2]);
    assert(!type->pollDeviceChanges(error) && error.empty());
    native.outputDevices.emplace_back(L"Added", L"new-output");
    assert(type->pollDeviceChanges(error) && !type->pollDeviceChanges(error));

    auto input = type->openInput(id, error);
    assert(input && error.empty() && native.inputIndex == 2 && native.inputStarts == 1);
    const auto buffers = native.inputBuffers.size();
    assert(buffers >= 2 && native.inputPrepared == buffers);
    type.reset(); // Open endpoints own their native entry points and handles.
    native.receiveShort(0x403c90, 0);
    const auto note = receive(*input);
    assert((note.bytes == std::vector<uint8_t>{0x90, 60, 64}));
    assert(note.hostTimeNs >= native.inputStarted && note.hostTimeNs <= hostTimeNs());
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    native.capture({0xf0, 1, 2}, 7);
    native.capture({3, 0xf7}, 8);
    const auto longMessage = receive(*input);
    assert((longMessage.bytes == std::vector<uint8_t>{0xf0, 1, 2, 3, 0xf7}));
    assert(longMessage.hostTimeNs == note.hostTimeNs + 7000000);
    native.waitForBuffers(buffers);

    native.capture({0xf0, 4}, 9);
    native.capture({5, 0xf7}, 10, MIM_LONGERROR);
    native.capture({0xf0, 6, 0xf7}, 11);
    assert((receive(*input).bytes == std::vector<uint8_t>{0xf0, 6, 0xf7}));
    assert(input->droppedPackets() == 1);

    native.waitForBuffers(buffers);
    std::vector<uint8_t> fullHeader(maxMessageSize, 7);
    fullHeader.front() = 0xf0;
    fullHeader.back() = 0xf7;
    native.capture(fullHeader, 12);
    assert(receive(*input).bytes == fullHeader);
    input.reset();
    assert(native.inputCloses == 1 && native.inputPrepared == native.inputUnprepared);
}

// Windows MIDI Services removes the device of an open input without closing it.
void inputRemovedSilently(const bool duringCheck)
{
    const auto untilNextCheck = std::chrono::milliseconds(600);
    Fixture native;
    const auto type = makeWinMmMidi(native.api());
    std::string error;
    const auto input = type->openInput(deviceId(*type, Direction::Input, "Other Keys"), error);
    assert(input && error.empty() && !input->needsReconnect());
    native.failInputPrepareAt = native.inputPrepared + 1;
    std::this_thread::sleep_for(untilNextCheck);
    assert(!input->needsReconnect());
    std::this_thread::sleep_for(untilNextCheck);
    assert(!input->needsReconnect());
    (duringCheck ? native.removeInputInPrepare : native.inputRemoved) = true;
    std::this_thread::sleep_for(untilNextCheck);
    assert(input->needsReconnect() && input->needsReconnect());
}

void failedInputOpen()
{
    Fixture native;
    native.failInputPrepareAt = 2;
    const auto type = makeWinMmMidi(native.api());
    std::string error;
    const auto id = deviceId(*type, Direction::Input, "Keys \xc3\xa9");
    assert(!type->openInput(id, error) && !error.empty());
    assert(native.inputStarts == 0 && native.inputCloses == 1 && native.inputUnprepared == 1);
}

void reindexDuringOpen()
{
    Fixture native;
    native.outputDevices.emplace_back(L"Other Output", L"other-output");
    const auto type = makeWinMmMidi(native.api());
    std::string error;
    const auto inputId = deviceId(*type, Direction::Input, "Keys \xc3\xa9");
    const auto outputId = deviceId(*type, Direction::Output, "Output");
    native.moveInputOnOpen = true;
    native.moveOutputOnOpen = true;
    assert(!type->openInput(inputId, error) && !error.empty());
    assert(native.inputPrepared == 0 && native.inputStarts == 0 && native.inputCloses == 1);
    assert(!type->openOutput(outputId, error) && !error.empty());
    assert(native.sent.empty() && native.outputCloses == 1);

    native.moveInputOnOpen = false;
    native.moveOutputOnOpen = false;
    auto input = type->openInput(inputId, error);
    assert(input && error.empty() && native.inputIndex == 2);
    auto output = type->openOutput(outputId, error);
    assert(output && error.empty() && native.outputIndex == 1);
}

void inputOverflowRecyclesBuffers()
{
    Fixture native;
    const auto type = makeWinMmMidi(native.api());
    std::string error;
    auto input = type->openInput(deviceId(*type, Direction::Input, "Keys \xc3\xa9"), error);
    assert(input && error.empty());
    const auto buffers = native.inputBuffers.size();
    native.pauseNextRecycle();
    native.capture({0xf0, 7}, 0);
    native.waitForRecyclePause();
    for (unsigned i = 0; i < 1024; ++i)
        native.receiveShort(0xf8, 0);
    native.capture({8, 0xf7}, 0); // The raw queue is full, but this header must still be returned.
    native.resumeRecycle();
    native.waitForBuffers(buffers);
    Message queued;
    while (input->read(queued))
        assert(queued.bytes == std::vector<uint8_t>{0xf8});
    assert(input->droppedPackets() > 0);
    native.capture({8, 0xf7}, 0);
    native.receiveShort(0xf8, 0);
    assert((receive(*input).bytes == std::vector<uint8_t>{0xf8}));
    native.capture({0xf0, 9, 0xf7}, 0);
    assert((receive(*input).bytes == std::vector<uint8_t>{0xf0, 9, 0xf7}));
}

void inputHeaderExhaustion()
{
    Fixture native;
    const auto type = makeWinMmMidi(native.api());
    std::string error;
    auto input = type->openInput(deviceId(*type, Direction::Input, "Keys \xc3\xa9"), error);
    assert(input && error.empty());
    const auto buffers = native.inputBuffers.size();
    native.pauseNextRecycle(true);
    native.capture({0xf8}, 0);
    native.waitForRecyclePause();
    for (std::size_t i = 0; i < buffers; ++i)
        native.capture(i == 0 ? std::vector<uint8_t>{0xf0, 7} : std::vector<uint8_t>{8}, 0);
    // All headers have returned. A later continuation might follow data
    // lost at the driver, even if the driver reports no explicit error.
    native.resumeRecycle({9, 0xf7});
    native.waitForBuffers(buffers);
    native.receiveShort(0xf8, 0);
    assert((receive(*input).bytes == std::vector<uint8_t>{0xf8}));
    assert((receive(*input).bytes == std::vector<uint8_t>{0xf8}));
    assert(input->droppedPackets() == 0);

    native.pauseNextRecycle(true);
    native.capture({0xf8}, 0);
    native.waitForRecyclePause();
    native.capture({0xf0}, 0);
    for (std::size_t i = 1; i + 1 < buffers; ++i)
        native.capture({10}, 0);
    native.capture({0xf7}, 0);
    native.resumeRecycle();
    native.waitForBuffers(buffers);
    native.receiveShort(0xf8, 0);
    std::vector<uint8_t> expected(buffers, 10);
    expected.front() = 0xf0;
    expected.back() = 0xf7;
    assert((receive(*input).bytes == std::vector<uint8_t>{0xf8}));
    assert(receive(*input).bytes == expected);
    assert((receive(*input).bytes == std::vector<uint8_t>{0xf8}));
    assert(input->droppedPackets() == 0);
}

void inputPendingHeader()
{
    Fixture native;
    const auto type = makeWinMmMidi(native.api());
    std::string error;
    auto input = type->openInput(deviceId(*type, Direction::Input, "Keys \xc3\xa9"), error);
    assert(input && error.empty());
    const auto buffers = native.inputBuffers.size();
    native.pauseNextRecycle(true);
    native.capture({0xf8}, 0);
    native.waitForRecyclePause();
    for (std::size_t i = 1; i + 1 < buffers; ++i)
        native.capture({0xf8}, 0);
    native.capture({0xf0, 1}, 0);
    // The last header is already in the driver, although its inputAdd call
    // has yet to return. It completes the same contiguous SysEx message.
    native.receiveShort(0xf8, 0);
    native.capture({2, 0xf7}, 0);
    native.resumeRecycle();
    for (std::size_t i = 0; i < buffers; ++i)
        assert((receive(*input).bytes == std::vector<uint8_t>{0xf8}));
    assert((receive(*input).bytes == std::vector<uint8_t>{0xf0, 1, 2, 0xf7}));
    assert(input->droppedPackets() == 0);
}

void inputPossibleHeaderGap()
{
    Fixture native;
    const auto type = makeWinMmMidi(native.api());
    std::string error;
    auto input = type->openInput(deviceId(*type, Direction::Input, "Keys \xc3\xa9"), error);
    assert(input && error.empty());
    const auto buffers = native.inputBuffers.size();
    native.pauseNextRecycle();
    native.capture({0xf8}, 0);
    native.waitForRecyclePause();
    for (std::size_t i = 1; i + 1 < buffers; ++i)
        native.capture({0xf8}, 0);
    native.capture({0xf0, 1}, 0);
    // The pending replacement has not reached the driver. The tail of the
    // SysEx can disappear, but real-time and short messages still arrive.
    native.receiveShort(0xf8, 0);
    native.receiveShort(0x403c90, 0);
    native.resumeRecycle();
    for (std::size_t i = 0; i < buffers; ++i)
        assert((receive(*input).bytes == std::vector<uint8_t>{0xf8}));
    assert((receive(*input).bytes == std::vector<uint8_t>{0x90, 60, 64}));
    assert(input->droppedPackets() == 0);

    native.waitForBuffers(buffers);
    native.capture({0xf0, 2, 0xf7}, 0);
    assert((receive(*input).bytes == std::vector<uint8_t>{0xf0, 2, 0xf7}));
}

void closeRetries()
{
    Fixture native;
    const auto type = makeWinMmMidi(native.api());
    std::string error;
    const auto inputId = deviceId(*type, Direction::Input, "Keys \xc3\xa9");
    auto input = type->openInput(inputId, error);
    assert(input && error.empty());
    native.failInputCloses = 2;
    input.reset();
    assert(native.inputCloses == 2 && native.inputUnprepared == native.inputPrepared);
    native.receiveShort(0xf8, 0); // The driver still owns its callback cookie.
    input = type->openInput(inputId, error);
    assert(input && error.empty() && native.inputCloses == 3);
    input.reset();
    assert(native.inputCloses == 4 && native.inputUnprepared == native.inputPrepared);

    const auto outputId = deviceId(*type, Direction::Output, "Output");
    auto output = type->openOutput(outputId, error);
    assert(output && error.empty());
    native.failOutputCloses = 2;
    output.reset();
    assert(native.outputCloses == 2);
    native.disconnectOutput();
    output = type->openOutput(outputId, error);
    assert(output && error.empty() && native.outputCloses == 3);
    output.reset();
    assert(native.outputCloses == 4);
}

void outputLifecycle()
{
    Fixture native;
    auto type = makeWinMmMidi(native.api());
    const auto id = deviceId(*type, Direction::Output, "Output");
    std::string error;
    auto output = type->openOutput(id, error);
    assert(output && error.empty());
    type.reset();
    Message message;
    message.hostTimeNs = UINT64_MAX;
    message.bytes = {0x82, 60, 0};
    assert(output->send(message, error));
    message.hostTimeNs = 0;
    message.bytes = {0x92, 60, 64};
    assert(output->send(message, error));
    native.waitForSends(1);
    const uint64_t when = hostTimeNs() + 100000000;
    message.hostTimeNs = when;
    message.bytes = {0xc2, 12};
    assert(output->send(message, error));
    native.waitForSends(2);
    assert(native.sent[0].packed == 0x403c92 && native.sent[1].packed == 0x0cc2 && native.sent[1].time >= when);

    message.hostTimeNs = 0;
    message.bytes = {0xf0, 1, 0xf7};
    assert(output->send(message, error));
    native.waitForSends(3);
    assert(native.sent[2].bytes == message.bytes);
    message.bytes.assign(maxMessageSize, 2);
    message.bytes.front() = 0xf0;
    message.bytes.back() = 0xf7;
    assert(output->send(message, error));
    native.waitForSends(4);
    assert(native.sent[3].bytes == message.bytes && native.sent[2].header == native.sent[3].header);

    native.deferOutputDone.store(true);
    message.bytes = {0xf0, 3, 0xf7};
    assert(output->send(message, error));
    native.waitForSends(5);
    output.reset();
    native.waitForOutputCloses(1);
    assert(native.sent.size() == 5 && native.outputCloses == 1 && native.outputResets == 1);
    assert(native.outputPrepared == 3 && native.outputUnprepared == native.outputPrepared);
}

void outputWaitsForDriverAndCancels()
{
    Fixture native;
    const auto type = makeWinMmMidi(native.api());
    std::string error;
    auto output = type->openOutput(deviceId(*type, Direction::Output, "Output"), error);
    assert(output && error.empty());
    // A single 8192-byte message takes over 2.6 seconds at MIDI DIN speed.
    native.queueSysExBurst(*output, 8192);
    std::this_thread::sleep_for(std::chrono::seconds(2));
    assert(!output->needsReconnect());
    native.completeOldestOutput();
    native.waitForSends(6);
    assert(native.sent[4].header == native.sent[0].header && native.sent[5].packed == 0x40b0);

    native.outputNotReady.store(true);
    Message message;
    message.bytes = {0x92, 60, 64};
    assert(output->send(message, error));
    native.waitForOutputAttempts(3);
    const auto closeStarted = std::chrono::steady_clock::now();
    output.reset();
    assert(std::chrono::steady_clock::now() - closeStarted < std::chrono::seconds(2));
    native.waitForOutputCloses(1);
    assert(native.sent.size() == 6 && native.outputCloses == 1 && native.outputResets == 1);
}

void waitForReconnect(const Output& output)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!output.needsReconnect())
    {
        assert(std::chrono::steady_clock::now() < deadline);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

void outputMissingCompletions()
{
    Fixture native;
    const auto type = makeWinMmMidi(native.api());
    std::string error;
    auto output = type->openOutput(deviceId(*type, Direction::Output, "Output"), error);
    assert(output && error.empty());
    native.queueSysExBurst(*output, 3);
    waitForReconnect(*output);
    assert(hostTimeNs() - native.sent[3].time >= 2000000000);
    Message message;
    message.bytes = {0xb0, 64, 0};
    assert(!output->send(message, error));
    assert(error.find("SysEx") != std::string::npos && error.find("reopen") != std::string::npos);
    assert(output->sendBatch(0, std::vector<Message>(2, message), error) == BatchResult::Rejected);
    assert(error.find("SysEx") != std::string::npos && error.find("reopen") != std::string::npos);
    // A timeout does not return ownership of the driver's buffers. A late
    // completion must still be safe and must not revive the failed port.
    assert(native.outputBuffers.size() == 4 && native.outputUnprepared == 0);
    native.completeOldestOutput();
    assert(output->needsReconnect());
    output.reset();
    assert(native.sent.size() == 4 && native.outputResets == 1 && native.outputUnprepared == 4);
}

void outputCloseDuringBufferWait(bool disconnect)
{
    Fixture native;
    const auto type = makeWinMmMidi(native.api());
    std::string error;
    auto output = type->openOutput(deviceId(*type, Direction::Output, "Output"), error);
    assert(output && !output->needsReconnect());
    native.queueSysExBurst(*output, maxMessageSize);
    if (disconnect)
    {
        native.disconnectOutput();
        assert(output->needsReconnect());
        Message message;
        message.bytes = {0xb0, 64, 0};
        assert(!output->send(message, error) && error.find("reopen") != std::string::npos);
    }
    const auto start = std::chrono::steady_clock::now();
    output.reset();
    assert(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));
    assert(native.sent.size() == 4 && native.outputCloses == 1);
    assert(native.outputResets == 1 && native.outputUnprepared == 4);
}

void outputIdleDisconnect(bool pending)
{
    Fixture native;
    const auto type = makeWinMmMidi(native.api());
    std::string error;
    const auto id = deviceId(*type, Direction::Output, "Output");
    auto output = type->openOutput(id, error);
    assert(output && !output->needsReconnect());
    Message message;
    message.bytes = {0xb0, 64, 0};
    if (pending)
    {
        message.hostTimeNs = UINT64_MAX;
        assert(output->send(message, error));
        message.hostTimeNs = 0;
    }
    native.disconnectOutput();
    assert(output->needsReconnect());
    assert(!output->send(message, error));
    assert(error.find("disconnected") != std::string::npos && error.find("reopen") != std::string::npos);
    assert(output->sendBatch(0, std::vector<Message>(2, message), error) == BatchResult::Rejected);
    assert(error.find("disconnected") != std::string::npos && error.find("reopen") != std::string::npos);
    output.reset();
    assert(native.outputCloses == 1 && native.sent.empty());

    output = type->openOutput(id, error);
    assert(output && error.empty() && !output->needsReconnect());
    assert(output->send(message, error));
    native.waitForSends(1);
    output.reset();
    native.waitForOutputCloses(2);
    assert(native.sent.size() == 1 && native.sent[0].packed == 0x40b0);
}

void outputCloseDuringSynchronousSend(bool disconnect)
{
    Fixture native;
    const auto type = makeWinMmMidi(native.api());
    std::string error;
    auto output = type->openOutput(deviceId(*type, Direction::Output, "Output"), error);
    assert(output && error.empty());
    native.pauseOutputLong = true;
    Message message;
    message.bytes = {0xf0, 1, 0xf7};
    assert(output->send(message, error));
    native.waitForOutputLongPause();
    assert(output->send(message, error));
    if (disconnect)
    {
        // The callback can report a disconnect while the worker is still
        // inside midiOutLongMsg. Neither the query nor close can wait on it.
        native.disconnectOutput();
        assert(output->needsReconnect());
        assert(!output->send(message, error) && error.find("reopen") != std::string::npos);
    }
    std::thread control([&] {
        output.reset();
        native.noteControlCloseReturned();
    });
    native.releaseDriverAfterControlClose();
    control.join();
    native.waitForOutputCloses(1);
    assert(native.sent.size() == 1 && native.outputUnprepared == 1 && native.outputCloses == 1);
}

void outputBusyRetryDeadline(bool sysEx)
{
    Fixture native;
    const auto type = makeWinMmMidi(native.api());
    std::string error;
    auto output = type->openOutput(deviceId(*type, Direction::Output, "Output"), error);
    assert(output && error.empty());
    native.outputNotReady.store(true);
    Message message;
    message.bytes = sysEx ? std::vector<uint8_t>{0xf0, 1, 0xf7} : std::vector<uint8_t>{0x92, 60, 64};
    assert(output->send(message, error));
    native.waitForOutputAttempts(2, sysEx);
    native.outputNotReady.store(false);
    native.waitForSends(1);
    assert(!output->needsReconnect());

    native.outputNotReady.store(true);
    assert(output->send(message, error));
    waitForReconnect(*output);
    assert(!output->send(message, error) && error.find("stayed busy") != std::string::npos);
    assert(native.sent.size() == 1);
}

void outputUnplugDuringRetry(bool sysEx)
{
    Fixture native;
    const auto type = makeWinMmMidi(native.api());
    std::string error;
    auto output = type->openOutput(deviceId(*type, Direction::Output, "Output"), error);
    assert(output && error.empty());
    native.outputNotReady.store(true);
    Message message;
    message.bytes = sysEx ? std::vector<uint8_t>{0xf0, 1, 0xf7} : std::vector<uint8_t>{0x92, 60, 64};
    assert(output->send(message, error));
    native.waitForOutputAttempts(2, sysEx);
    native.outputPresent.store(false);
    waitForReconnect(*output);
    assert(!output->send(message, error) && error.find("unavailable") != std::string::npos);
    assert(native.sent.empty());
}

void outputDisconnectBeforeSubmission()
{
    Fixture native;
    const auto type = makeWinMmMidi(native.api());
    std::string error;
    auto output = type->openOutput(deviceId(*type, Direction::Output, "Output"), error);
    assert(output && error.empty());
    native.queueSysExBurst(*output, 3);
    native.pauseNextOutputPrepare();
    native.completeOldestOutput();
    native.waitForOutputPreparePause();
    native.disconnectOutput();
    assert(output->needsReconnect());
    native.resumeOutputPrepare();
    output.reset();
    assert(native.sent.size() == 4);
}

void outputUnplugWhileWaiting()
{
    Fixture native;
    const auto type = makeWinMmMidi(native.api());
    std::string error;
    auto output = type->openOutput(deviceId(*type, Direction::Output, "Output"), error);
    assert(output && error.empty());
    native.queueSysExBurst(*output, 3);
    native.outputPresent.store(false);
    waitForReconnect(*output);
    Message message;
    message.bytes = {0xb0, 64, 0};
    assert(!output->send(message, error) && error.find("unavailable") != std::string::npos);
    output.reset();
    assert(native.sent.size() == 4 && native.outputCloses == 1 && native.outputResets == 1);
}

} // namespace

int main()
{
    inputLifecycle();
    inputRemovedSilently(false);
    inputRemovedSilently(true);
    failedInputOpen();
    reindexDuringOpen();
    inputOverflowRecyclesBuffers();
    inputHeaderExhaustion();
    inputPendingHeader();
    inputPossibleHeaderGap();
    closeRetries();
    outputLifecycle();
    outputWaitsForDriverAndCancels();
    outputMissingCompletions();
    outputCloseDuringBufferWait(false);
    outputCloseDuringBufferWait(true);
    outputIdleDisconnect(false);
    outputIdleDisconnect(true);
    outputCloseDuringSynchronousSend(false);
    outputCloseDuringSynchronousSend(true);
    outputBusyRetryDeadline(false);
    outputBusyRetryDeadline(true);
    outputUnplugDuringRetry(false);
    outputUnplugDuringRetry(true);
    outputDisconnectBeforeSubmission();
    outputUnplugWhileWaiting();
}
