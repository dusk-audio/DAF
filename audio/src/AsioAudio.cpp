// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#include "AudioBackends.hpp"

#ifndef NOMINMAX
# define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>
#include <objbase.h>
#include <iasiodrv.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstring>
#include <limits>
#include <thread>

START_NAMESPACE_DAF
namespace Audio {
namespace detail {
namespace {

std::string utf8(const std::wstring& text)
{
    if (text.empty())
        return {};
    const int length = static_cast<int>(text.size());
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, text.data(), length, nullptr, 0, nullptr, nullptr);
    if (bytes <= 0)
        return {};
    std::string result(static_cast<size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), length, &result[0], bytes, nullptr, nullptr);
    return result;
}

std::string driverText(const char* text)
{
    const int units = MultiByteToWideChar(CP_ACP, 0, text, -1, nullptr, 0);
    if (units <= 1)
        return {};
    std::wstring result(static_cast<size_t>(units), L'\0');
    MultiByteToWideChar(CP_ACP, 0, text, -1, &result[0], units);
    result.resize(static_cast<size_t>(units - 1));
    return utf8(result);
}

struct DriverRegistration {
    GUID guid;
    std::string id;
    std::string name;
};

struct RegistryKey {
    HKEY handle = nullptr;
    ~RegistryKey() { if (handle != nullptr) RegCloseKey(handle); }
};

std::wstring registryString(HKEY key, const wchar_t* subkey, const wchar_t* name)
{
    DWORD bytes = 0;
    if (RegGetValueW(key, subkey, name, RRF_RT_REG_SZ, nullptr, nullptr, &bytes) != ERROR_SUCCESS
        || bytes < sizeof(wchar_t) || bytes % sizeof(wchar_t) != 0)
        return {};
    std::wstring result(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(key, subkey, name, RRF_RT_REG_SZ, nullptr, &result[0], &bytes) != ERROR_SUCCESS)
        return {};
    result.resize(std::char_traits<wchar_t>::length(result.c_str()));
    return result;
}

std::vector<DriverRegistration> registeredDrivers(std::string& error)
{
    error.clear();
    RegistryKey key;
    const LSTATUS status = RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ASIO", 0, KEY_READ, &key.handle);
    if (status == ERROR_FILE_NOT_FOUND)
        return {};
    if (status != ERROR_SUCCESS)
    {
        error = "ASIO could not read the registered drivers (" + std::to_string(status) + ")";
        return {};
    }

    std::vector<DriverRegistration> drivers;
    for (DWORD index = 0;; ++index)
    {
        wchar_t subkey[256]{};
        DWORD chars = static_cast<DWORD>(sizeof(subkey) / sizeof(subkey[0]));
        const LSTATUS enumerated = RegEnumKeyExW(key.handle, index, subkey, &chars, nullptr, nullptr, nullptr, nullptr);
        if (enumerated == ERROR_NO_MORE_ITEMS)
            break;
        if (enumerated != ERROR_SUCCESS)
        {
            error = "ASIO registry enumeration failed (" + std::to_string(enumerated) + ")";
            return {};
        }
        const auto clsid = registryString(key.handle, subkey, L"CLSID");
        DriverRegistration driver{};
        if (clsid.empty() || FAILED(CLSIDFromString(clsid.c_str(), &driver.guid)))
            continue;
        wchar_t canonical[40]{};
        if (StringFromGUID2(driver.guid, canonical, 40) == 0)
            continue;
        driver.id = utf8(canonical);
        const auto description = registryString(key.handle, subkey, L"Description");
        driver.name = utf8(description.empty() ? subkey : description);
        if (std::none_of(drivers.begin(), drivers.end(), [&](const DriverRegistration& other) {
                return other.id == driver.id;
            }))
            drivers.push_back(std::move(driver));
    }
    return drivers;
}

std::atomic<bool> driverTaken{false};
std::atomic<uint64_t> deviceRevision{0};

class Driver {
public:
    ~Driver()
    {
        unload();
        if (fInitializedCOM)
            CoUninitialize();
        if (fAcquired)
            driverTaken.store(false, std::memory_order_release);
    }

    Driver() = default;
    Driver(const Driver&) = delete;
    Driver& operator=(const Driver&) = delete;

    bool load(const DriverRegistration& registration, void* window, std::string& error)
    {
        if (!fAcquired)
        {
            if (driverTaken.exchange(true, std::memory_order_acquire))
            {
                error = "Another ASIO driver is already open in this process";
                return false;
            }
            fAcquired = true;
            const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            if (FAILED(com) && com != RPC_E_CHANGED_MODE)
            {
                error = "ASIO could not initialize COM (" + std::to_string(com) + ")";
                return false;
            }
            fInitializedCOM = SUCCEEDED(com);
        }

        const HRESULT loaded = CoCreateInstance(registration.guid, nullptr, CLSCTX_INPROC_SERVER,
                                                registration.guid, reinterpret_cast<void**>(&fNative));
        if (FAILED(loaded) || fNative == nullptr)
        {
            error = "Could not load ASIO driver " + registration.name + " (" + std::to_string(loaded) + ")";
            return false;
        }
        if (window == nullptr)
        {
            window = GetActiveWindow();
            if (window == nullptr)
                window = GetDesktopWindow();
        }
        if (!fNative->init(window))
        {
            char explanation[124]{};
            fNative->getErrorMessage(explanation);
            explanation[sizeof(explanation) - 1] = '\0';
            error = "Could not initialize ASIO driver " + registration.name;
            if (explanation[0] != '\0')
                error += ". " + driverText(explanation);
            unload();
            return false;
        }
        return true;
    }

    void unload() noexcept
    {
        if (fNative != nullptr)
        {
            fNative->Release();
            fNative = nullptr;
        }
    }

    IASIO* get() const noexcept { return fNative; }

    ASIOError controlPanel()
    {
        if (fPanelOpen)
            return ASE_InvalidMode;
        fPanelOpen = true;
        const auto result = fNative->controlPanel();
        fPanelOpen = false;
        return result;
    }

    bool panelOpen() const noexcept { return fPanelOpen; }

private:
    IASIO* fNative = nullptr;
    bool fInitializedCOM = false;
    bool fAcquired = false;
    bool fPanelOpen = false;
};

struct BufferRange {
    long minimum = 0;
    long maximum = 0;
    long preferred = 0;
    long granularity = 0;

    bool read(IASIO& driver)
    {
        return driver.getBufferSize(&minimum, &maximum, &preferred, &granularity) == ASE_OK
            && minimum > 0 && maximum >= minimum && preferred >= minimum && preferred <= maximum;
    }

    bool includes(long size) const noexcept
    {
        if (size == preferred)
            return true;
        if (size < minimum || size > maximum)
            return false;
        if (granularity > 0)
            return (size - minimum) % granularity == 0;
        if (granularity != -1 || size % minimum != 0)
            return false;
        const long multiple = size / minimum;
        return (multiple & (multiple - 1)) == 0;
    }

    std::vector<uint32_t> sizes() const
    {
        std::vector<uint32_t> result{static_cast<uint32_t>(preferred)};
        if (granularity == -1)
        {
            for (long size = minimum; size <= maximum;)
            {
                result.push_back(static_cast<uint32_t>(size));
                if (size > maximum / 2)
                    break;
                size *= 2;
            }
        }
        else if (granularity > 0)
        {
            const long steps = (maximum - minimum) / granularity;
            if (steps <= 1024)
            {
                for (long i = 0; i <= steps; ++i)
                    result.push_back(static_cast<uint32_t>(minimum + i * granularity));
            }
            else
            {
                result.push_back(static_cast<uint32_t>(minimum));
                for (long size = 32; size <= 8192; size *= 2)
                    if (includes(size))
                        result.push_back(static_cast<uint32_t>(size));
                result.push_back(static_cast<uint32_t>(minimum + steps * granularity));
            }
        }
        std::sort(result.begin(), result.end());
        result.erase(std::unique(result.begin(), result.end()), result.end());
        return result;
    }
};

struct SampleFormat {
    unsigned bytes;
    unsigned integerBits;
};

SampleFormat sampleFormat(ASIOSampleType type) noexcept
{
    switch (type)
    {
    case ASIOSTInt16LSB:    return {2, 16};
    case ASIOSTInt24LSB:    return {3, 24};
    case ASIOSTInt32LSB:    return {4, 32};
    case ASIOSTInt32LSB16:  return {4, 16};
    case ASIOSTInt32LSB18:  return {4, 18};
    case ASIOSTInt32LSB20:  return {4, 20};
    case ASIOSTInt32LSB24:  return {4, 24};
    case ASIOSTFloat32LSB:  return {4, 0};
    case ASIOSTFloat64LSB:  return {8, 0};
    default:              return {};
    }
}

void readSamples(const void* input, float* output, uint32_t frames, const SampleFormat& format) noexcept
{
    if (format.integerBits == 0 && format.bytes == sizeof(float))
    {
        std::memcpy(output, input, frames * sizeof(float));
        return;
    }
    const auto* bytes = static_cast<const unsigned char*>(input);
    if (format.integerBits == 0)
    {
        for (uint32_t frame = 0; frame < frames; ++frame, bytes += sizeof(double))
        {
            double sample;
            std::memcpy(&sample, bytes, sizeof(sample));
            output[frame] = static_cast<float>(sample);
        }
        return;
    }
    const uint64_t sign = uint64_t{1} << (format.integerBits - 1);
    const uint64_t modulus = sign << 1;
    const double inverseScale = 1.0 / static_cast<double>(sign);
    for (uint32_t frame = 0; frame < frames; ++frame, bytes += format.bytes)
    {
        uint32_t word = 0;
        std::memcpy(&word, bytes, format.bytes);
        const uint64_t bits = word & (modulus - 1);
        const int64_t sample = bits >= sign ? static_cast<int64_t>(bits) - static_cast<int64_t>(modulus)
                                            : static_cast<int64_t>(bits);
        output[frame] = static_cast<float>(static_cast<double>(sample) * inverseScale);
    }
}

void writeSamples(const float* input, void* output, uint32_t frames, const SampleFormat& format) noexcept
{
    if (format.integerBits == 0 && format.bytes == sizeof(float))
    {
        std::memcpy(output, input, frames * sizeof(float));
        return;
    }
    auto* bytes = static_cast<unsigned char*>(output);
    if (format.integerBits == 0)
    {
        for (uint32_t frame = 0; frame < frames; ++frame, bytes += sizeof(double))
        {
            const double sample = input[frame];
            std::memcpy(bytes, &sample, sizeof(sample));
        }
        return;
    }
    const int64_t scale = int64_t{1} << (format.integerBits - 1);
    for (uint32_t frame = 0; frame < frames; ++frame, bytes += format.bytes)
    {
        const double sample = input[frame];
        int64_t word = 0;
        if (sample >= 1.0)
            word = scale - 1;
        else if (sample <= -1.0)
            word = -scale;
        else if (std::isfinite(sample))
            word = std::min<int64_t>(scale - 1, std::llround(sample * static_cast<double>(scale)));
        const uint32_t bits = static_cast<uint32_t>(word);
        std::memcpy(bytes, &bits, format.bytes);
    }
}

ASIOChannelInfo channelInfo(IASIO& driver, bool input, long channel)
{
    ASIOChannelInfo info{};
    info.isInput = input ? ASIOTrue : ASIOFalse;
    info.channel = channel;
    info.type = ASIOSTLastEntry;
    if (driver.getChannelInfo(&info) != ASE_OK)
    {
        info.name[0] = '\0';
        info.type = ASIOSTLastEntry;
    }
    info.name[sizeof(info.name) - 1] = '\0';
    return info;
}

std::vector<std::string> channelNames(IASIO& driver, bool input, long channels)
{
    std::vector<std::string> names;
    for (long index = 0; index < channels; ++index)
    {
        auto name = driverText(channelInfo(driver, input, index).name);
        if (name.empty())
            name = (input ? "Input " : "Output ") + std::to_string(index + 1);
        names.push_back(std::move(name));
    }
    return names;
}

bool currentRate(IASIO& driver, double& rate)
{
    return driver.getSampleRate(&rate) == ASE_OK && rate > 0 && std::isfinite(rate);
}

class RateSetting {
public:
    explicit RateSetting(IASIO& driver) : fDriver(driver)
    {
        if (!currentRate(fDriver, fPrevious))
            fPrevious = 0.0;
    }

    ~RateSetting()
    {
        double current = 0.0;
        if (fPrevious > 0 && fRequested != 0.0 && currentRate(fDriver, current) && current == fRequested)
            fDriver.setSampleRate(fPrevious);
    }

    double previous() const noexcept { return fPrevious; }

    bool apply(double rate)
    {
        if (rate == fPrevious)
            return true;
        if (fDriver.canSampleRate(rate) != ASE_OK)
            return false;
        fRequested = rate;
        return fDriver.setSampleRate(rate) == ASE_OK;
    }

    void keep() noexcept { fRequested = 0.0; }

private:
    IASIO& fDriver;
    double fPrevious = 0.0;
    double fRequested = 0.0;
};

DeviceInfo basicInfo(const DriverRegistration& registration, bool isDefault)
{
    DeviceInfo result;
    result.id = registration.id;
    result.name = registration.name;
    result.defaultInput = isDefault;
    result.defaultOutput = isDefault;
    return result;
}

DeviceInfo describe(const DriverRegistration& registration, IASIO& driver, bool isDefault)
{
    DeviceInfo result = basicInfo(registration, isDefault);
    long inputs = 0, outputs = 0;
    if (driver.getChannels(&inputs, &outputs) == ASE_OK)
    {
        result.inputChannels = channelNames(driver, true, inputs);
        result.outputChannels = channelNames(driver, false, outputs);
    }
    currentRate(driver, result.defaultSampleRate);
    if (!(result.defaultSampleRate > 0 && std::isfinite(result.defaultSampleRate)))
        result.defaultSampleRate = 0;
    constexpr double commonRates[] = {8000, 11025, 16000, 22050, 32000, 44100, 48000, 64000, 88200, 96000,
                                      176400, 192000, 352800, 384000};
    for (const double rate : commonRates)
        if (driver.canSampleRate(rate) == ASE_OK)
            result.sampleRates.push_back(rate);
    if (result.defaultSampleRate > 0
        && std::find(result.sampleRates.begin(), result.sampleRates.end(), result.defaultSampleRate) == result.sampleRates.end())
    {
        result.sampleRates.push_back(result.defaultSampleRate);
        std::sort(result.sampleRates.begin(), result.sampleRates.end());
    }

    BufferRange buffer;
    if (buffer.read(driver))
    {
        result.minBufferSize = static_cast<uint32_t>(buffer.minimum);
        result.maxBufferSize = static_cast<uint32_t>(buffer.maximum);
        result.preferredBufferSize = static_cast<uint32_t>(buffer.preferred);
        result.bufferSizes = buffer.sizes();
    }
    return result;
}

class AsioStream;
std::atomic<AsioStream*> callbackTarget{nullptr};
std::atomic<unsigned> callbackReaders{0};
thread_local AsioStream* controlStream = nullptr;

// ASIO callbacks have no user data. Closing the callback gate and waiting for
// readers ensures a pending notification cannot use a destroyed stream.
class CallbackReader {
public:
    CallbackReader()
    {
        callbackReaders.fetch_add(1);
        stream = callbackTarget.load();
    }

    ~CallbackReader() { callbackReaders.fetch_sub(1); }
    AsioStream* stream;
};

template<class T>
uint64_t timestampValue(const T& value) noexcept
{
#if NATIVE_INT64
    return static_cast<uint64_t>(value);
#else
    return (static_cast<uint64_t>(value.hi) << 32) | value.lo;
#endif
}

// The Windows ASIO clock is timeGetTime() in nanoseconds. Pair it with the
// steady clock before starting the driver so callback scheduling delay does
// not become part of the conversion.
constexpr uint64_t tickNanoseconds = 1000000;
constexpr uint64_t tickWrap = (uint64_t{1} << 32) * tickNanoseconds;

uint64_t steadyNanoseconds() noexcept
{
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count());
}

uint64_t asioHostTime(uint64_t driverTime, uint64_t now, uint64_t anchor, uint64_t anchorTick) noexcept
{
    // Use the nearest timer era, including around the 32-bit millisecond wrap.
    const uint64_t elapsed = now >= anchor ? now - anchor : 0;
    const uint64_t currentTick = (anchorTick + elapsed % tickWrap) % tickWrap;
    const uint64_t ahead = (driverTime % tickWrap + tickWrap - currentTick) % tickWrap;
    if (ahead <= tickWrap / 2)
        return now + std::min(ahead, std::numeric_limits<uint64_t>::max() - now);
    return now - std::min(tickWrap - ahead, now);
}

class AsioStream final : public Stream {
public:
    AsioStream(std::shared_ptr<Driver> driver, DriverRegistration registration, const StreamConfig& config, Callback cb)
        : fDriver(std::move(driver)), fRegistration(std::move(registration)), fConfig(config), fCallback(cb) {}

    ~AsioStream() override
    {
        stop();
        dispose();
        if (controlStream == this)
            controlStream = nullptr;
    }

    bool prepare(std::string& error)
    {
        IASIO& driver = *fDriver->get();
        long inputs = 0, outputs = 0;
        if (driver.getChannels(&inputs, &outputs) != ASE_OK || inputs < 0 || outputs < 0
            || fConfig.inputChannels > static_cast<uint32_t>(inputs)
            || fConfig.outputChannels > static_cast<uint32_t>(outputs)
            || static_cast<uint64_t>(fConfig.inputChannels) + fConfig.outputChannels > LONG_MAX)
        {
            error = "ASIO driver does not supply the requested channels";
            return false;
        }

        RateSetting rateSetting(driver);
        double rate = fConfig.sampleRate ? fConfig.sampleRate : rateSetting.previous();
        if (rate == 0.0)
        {
            for (const double fallback : {48000.0, 44100.0})
            {
                if (driver.canSampleRate(fallback) == ASE_OK)
                {
                    rate = fallback;
                    break;
                }
            }
        }
        if (rate == 0.0 || !rateSetting.apply(rate))
        {
            error = "ASIO driver could not set the requested sample rate";
            return false;
        }
        if (!currentRate(driver, rate))
        {
            error = "ASIO driver could not report its active sample rate";
            return false;
        }

        BufferRange range;
        if (!range.read(driver) || fConfig.bufferSize > LONG_MAX
            || (fConfig.bufferSize != 0 && !range.includes(static_cast<long>(fConfig.bufferSize))))
        {
            error = "ASIO driver does not support the requested buffer size";
            return false;
        }
        const auto frames = fConfig.bufferSize ? fConfig.bufferSize : static_cast<uint32_t>(range.preferred);
        if (fConfig.inputChannels > fInputs.max_size() / frames || fConfig.outputChannels > fOutputs.max_size() / frames)
        {
            error = "ASIO stream buffers are too large";
            return false;
        }

        fInfo.inputChannels = fConfig.inputChannels;
        fInfo.outputChannels = fConfig.outputChannels;
        fInfo.sampleRate = rate;
        fInfo.bufferSize = frames;
        fConfiguredRate.store(rate, std::memory_order_relaxed);

        fInputs.resize(static_cast<size_t>(fInfo.inputChannels) * frames);
        fOutputs.resize(static_cast<size_t>(fInfo.outputChannels) * frames);
        fInputPointers.resize(fInfo.inputChannels);
        fOutputPointers.resize(fInfo.outputChannels);
        for (uint32_t channel = 0; channel < fInfo.inputChannels; ++channel)
            fInputPointers[channel] = fInputs.data() + static_cast<size_t>(channel) * frames;
        for (uint32_t channel = 0; channel < fInfo.outputChannels; ++channel)
            fOutputPointers[channel] = fOutputs.data() + static_cast<size_t>(channel) * frames;

        fBuffers.clear();
        fFormats.clear();
        for (uint32_t channel = 0; channel < fInfo.inputChannels; ++channel)
            fBuffers.push_back({ASIOTrue, static_cast<long>(channel), {nullptr, nullptr}});
        for (uint32_t channel = 0; channel < fInfo.outputChannels; ++channel)
            fBuffers.push_back({ASIOFalse, static_cast<long>(channel), {nullptr, nullptr}});
        fOutputReady = fInfo.outputChannels != 0 && driver.outputReady() == ASE_OK;
        callbackTarget.store(this);
        fBuffersAttempted = true;
        const auto status = driver.createBuffers(fBuffers.data(), static_cast<long>(fBuffers.size()),
                                                  static_cast<long>(frames), &fCallbacks);
        if (status != ASE_OK)
        {
            dispose();
            error = "ASIO driver could not create stream buffers (" + std::to_string(status) + ")";
            return false;
        }
        for (const auto& buffer : fBuffers)
        {
            const auto format = sampleFormat(channelInfo(driver, buffer.isInput != ASIOFalse, buffer.channelNum).type);
            if (format.bytes == 0 || buffer.buffers[0] == nullptr || buffer.buffers[1] == nullptr)
            {
                dispose();
                error = "ASIO driver returned an unsupported channel format or missing buffer";
                return false;
            }
            fFormats.push_back(format);
        }
        rateSetting.keep();
        controlStream = this;
        return true;
    }

    bool start(std::string& error) override
    {
        checkClock();
        if (fState.load() & restartMask)
        {
            if (fDriver->panelOpen())
            {
                error = "Close the ASIO control panel before restarting the stream";
                return false;
            }
            stop();
            // Resync restarts the engine with the existing driver and buffers.
            // A full reset must be a separate close and open on the control
            // thread, never an unload triggered by the reset notification here.
            uint64_t state = fState.fetch_and(~resync) & ~resync;
            if (state & reopen)
            {
                error = "ASIO driver requested a reset. Close and reopen the stream";
                return false;
            }
            double rate = 0.0;
            BufferRange range;
            IASIO& driver = *fDriver->get();
            const bool rateAvailable = currentRate(driver, rate);
            const bool sameFormat = rateAvailable && rate == fInfo.sampleRate && range.read(driver) &&
                                    range.includes(static_cast<long>(fInfo.bufferSize)) &&
                                    (fConfig.bufferSize || static_cast<uint32_t>(range.preferred) == fInfo.bufferSize);
            if (!rateAvailable || !tryUpdateSampleRate(state, rate))
            {
                const bool resetPending = (fState.fetch_or(resync) & reopen) != 0;
                error = resetPending ? "ASIO driver requested a reset. Close and reopen the stream"
                                     : "ASIO clock changed or is unavailable. Retry start on the control thread";
                return false;
            }
            if (!sameFormat)
            {
                requestRestart(reopen);
                error = "ASIO format changed. Close and reopen the stream";
                return false;
            }
        }
        if (!fStarted)
        {
            const uint64_t state = fState.load();
            if (state & restartMask)
            {
                error = state & reopen ? "ASIO format changed. Close and reopen the stream"
                                       : "ASIO driver requested resynchronization. Retry start on the control thread";
                return false;
            }
            silence(0);
            silence(1);
            fNextSample = 0;
            fHaveSampleTime = false;
            fLastHostTime = 0;
            const uint64_t before = steadyNanoseconds();
            fHostAnchorTick = static_cast<uint64_t>(timeGetTime()) * tickNanoseconds;
            fHostAnchor = before + (steadyNanoseconds() - before) / 2;
            fAccepting.store(true);
            const auto status = fDriver->get()->start();
            if (status != ASE_OK || (fState.load() & restartMask))
            {
                fAccepting.store(false);
                fDriver->get()->stop();
                waitForCallbacks();
                if (status != ASE_OK)
                    error = "ASIO driver could not start (" + std::to_string(status) + ")";
                else if (fState.load() & reopen)
                    error = "ASIO driver requested a reset during start. Close and reopen the stream";
                else
                    error = "ASIO driver requested resynchronization during start. Retry start on the control thread";
                return false;
            }
            fStarted = true;
        }
        error.clear();
        return true;
    }

    void stop() noexcept override
    {
        if (!fStarted)
            return;
        fAccepting.store(false);
        fDriver->get()->stop();
        waitForCallbacks();
        fStarted = false;
    }

    StreamInfo info() const noexcept override
    {
        StreamInfo result = fInfo;
        long input = 0, output = 0;
        if (fBuffersAttempted && fDriver->get()->getLatencies(&input, &output) == ASE_OK)
        {
            if (result.inputChannels && input > 0)
                result.inputLatency = static_cast<double>(input) / result.sampleRate;
            if (result.outputChannels && output > 0)
                result.outputLatency = static_cast<double>(output) / result.sampleRate;
        }
        return result;
    }

    bool needsRestart() const noexcept override
    {
        checkClock();
        return (fState.load() & restartMask) != 0;
    }
    uint64_t xruns() const noexcept override { return fOverruns.load(std::memory_order_relaxed); }

    std::shared_ptr<Driver> driverFor(const std::string& id) const
    {
        return fRegistration.id == id && fDriver->get() != nullptr ? fDriver : nullptr;
    }

private:
    enum StateBit : uint64_t {
        resync = 1, reopen = 2, restartMask = resync | reopen,
        clockLost = 4, clockRecovery = 8, clockGenerationStep = 16
    };

    static void waitForCallbacks() noexcept
    {
        while (callbackReaders.load() != 0)
            std::this_thread::yield();
    }

    void dispose() noexcept
    {
        if (!fBuffersAttempted)
            return;
        callbackTarget.store(nullptr);
        waitForCallbacks();
        fDriver->get()->disposeBuffers();
        fBuffersAttempted = false;
    }

    void requestRestart(StateBit reason) const noexcept
    {
        if (!(fState.fetch_or(reason) & reason))
            deviceRevision.fetch_add(1, std::memory_order_relaxed);
    }

    bool tryUpdateSampleRate(uint64_t& state, double rate) const noexcept
    {
        const bool known = rate > 0.0 && std::isfinite(rate);
        const bool changed = known && rate != fConfiguredRate.load(std::memory_order_relaxed);
        // A repeated clock-loss notification must also supersede a rate poll.
        uint64_t next = (state + clockGenerationStep) & ~clockLost;
        if (!known)
            next |= clockLost | clockRecovery;
        if (changed)
            next |= reopen;
        if (!fState.compare_exchange_strong(state, next))
            return false;
        if (changed && !(state & reopen))
            deviceRevision.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    void updateSampleRate(double rate) const noexcept
    {
        uint64_t state = fState.load();
        while (!tryUpdateSampleRate(state, rate)) {}
    }

    void checkClock() const noexcept
    {
        // Legacy callbacks may have no valid rate in their timing data.
        // Check the native rate from the control thread while it is unknown.
        uint64_t state = fState.load();
        double rate = 0.0;
        if ((state & clockLost) && !(state & reopen) && !fDriver->panelOpen() &&
            currentRate(*fDriver->get(), rate))
            tryUpdateSampleRate(state, rate);
    }

    static void onBufferSwitch(long index, ASIOBool) noexcept
    {
        CallbackReader guard;
        if (auto* stream = guard.stream)
            stream->process(nullptr, index);
    }

    static ASIOTime* onBufferSwitchTime(ASIOTime* time, long index, ASIOBool) noexcept
    {
        CallbackReader guard;
        if (auto* stream = guard.stream)
            stream->process(time != nullptr ? &time->timeInfo : nullptr, index);
        return time;
    }

    static void onSampleRate(ASIOSampleRate rate) noexcept
    {
        CallbackReader guard;
        if (auto* stream = guard.stream)
            stream->updateSampleRate(rate);
    }

    static long onMessage(long selector, long value, void*, double*) noexcept
    {
        if (selector == kAsioSelectorSupported)
        {
            switch (value)
            {
            case kAsioEngineVersion:
            case kAsioResetRequest:
            case kAsioResyncRequest:
            case kAsioLatenciesChanged:
            case kAsioSupportsTimeInfo:
            case kAsioOverload:
                return 1;
            default:
                return 0;
            }
        }
        if (selector == kAsioEngineVersion)
            return 2;
        if (selector == kAsioSupportsTimeInfo)
            return 1;

        CallbackReader guard;
        auto* const stream = guard.stream;
        if (stream == nullptr)
            return 0;
        switch (selector)
        {
        case kAsioResyncRequest:
            stream->fOverruns.fetch_add(1, std::memory_order_relaxed);
            stream->requestRestart(resync);
            return 1;
        case kAsioResetRequest:
            stream->requestRestart(reopen);
            return 1;
        case kAsioLatenciesChanged:
            deviceRevision.fetch_add(1, std::memory_order_relaxed);
            return 1;
        case kAsioOverload:
            stream->fOverruns.fetch_add(1, std::memory_order_relaxed);
            return 1;
        default:
            return 0;
        }
    }

    CallbackTime blockTime(const AsioTimeInfo* timing, const uint64_t state) noexcept
    {
        AsioTimeInfo legacy{};
        if (timing == nullptr
            && fDriver->get()->getSamplePosition(&legacy.samplePosition, &legacy.systemTime) == ASE_OK)
        {
            legacy.flags = kSamplePositionValid | kSystemTimeValid;
            timing = &legacy;
        }

        uint64_t position = fNextSample;
        // A source switch can change the counter's origin even when it moves
        // forward. During clock recovery, a continuing counter measures lost frames.
        if (timing != nullptr && (timing->flags & kClockSourceChanged) && !(state & clockRecovery))
            fHaveSampleTime = false;
        if (timing != nullptr && (timing->flags & kSamplePositionValid))
        {
            const uint64_t raw = timestampValue(timing->samplePosition);
            if (!fHaveSampleTime || raw < fLastDriverSample)
            {
                fSampleOrigin = raw;
                fSampleBase = position;
                fHaveSampleTime = true;
            }
            fLastDriverSample = raw;
            const uint64_t elapsed = raw - fSampleOrigin;
            if (elapsed <= std::numeric_limits<uint64_t>::max() - fSampleBase)
                position = std::max(position, fSampleBase + elapsed);
        }
        fNextSample = position + std::min<uint64_t>(fInfo.bufferSize, std::numeric_limits<uint64_t>::max() - position);

        const uint64_t now = steadyNanoseconds();
        uint64_t host = now;
        if (timing != nullptr && (timing->flags & kSystemTimeValid))
            host = asioHostTime(timestampValue(timing->systemTime), now, fHostAnchor, fHostAnchorTick);
        fLastHostTime = std::max(fLastHostTime, host);
        return {fLastHostTime, position};
    }

    void silence(long index) noexcept
    {
        for (size_t channel = fInfo.inputChannels; channel < fBuffers.size(); ++channel)
            std::memset(fBuffers[channel].buffers[index], 0, static_cast<size_t>(fInfo.bufferSize) * fFormats[channel].bytes);
    }

    void process(const AsioTimeInfo* timing, long index) noexcept
    {
        if (!fAccepting.load() || (index != 0 && index != 1))
            return;
        if (fProcessing.test_and_set(std::memory_order_acquire))
        {
            fOverruns.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        if (timing != nullptr && ((timing->flags & kSampleRateChanged) || (fState.load() & clockLost)))
        {
            if (timing->flags & kSampleRateValid)
                updateSampleRate(timing->sampleRate);
            else if (timing->flags & kSampleRateChanged)
                updateSampleRate(0.0);
        }

        const CallbackTime time = blockTime(timing, fState.load());
        uint64_t deliveryState = fState.load();
        if (deliveryState & (restartMask | clockLost))
            silence(index);
        else
        {
            const uint32_t frames = fInfo.bufferSize;
            for (uint32_t in = 0; in < fInfo.inputChannels; ++in)
                readSamples(fBuffers[in].buffers[index], fInputs.data() + static_cast<size_t>(in) * frames, frames, fFormats[in]);
            fCallback.process(fCallback.userData, fInputPointers.empty() ? nullptr : fInputPointers.data(),
                               fOutputPointers.empty() ? nullptr : fOutputPointers.data(), frames, time);
            // Consume only the recovery that admitted this callback. A new
            // clock notice during delivery needs its own recovery.
            if (deliveryState & clockRecovery)
                fState.compare_exchange_strong(deliveryState, deliveryState & ~clockRecovery);
            for (uint32_t out = 0; out < fInfo.outputChannels; ++out)
            {
                const auto channel = static_cast<size_t>(out) + fInfo.inputChannels;
                writeSamples(fOutputPointers[out], fBuffers[channel].buffers[index], frames, fFormats[channel]);
            }
        }
        if (fOutputReady)
            fDriver->get()->outputReady();
        fProcessing.clear(std::memory_order_release);
    }

    std::shared_ptr<Driver> fDriver;
    DriverRegistration fRegistration;
    StreamConfig fConfig;
    Callback fCallback;
    StreamInfo fInfo;
    std::vector<ASIOBufferInfo> fBuffers;
    std::vector<SampleFormat> fFormats;
    std::vector<float> fInputs, fOutputs;
    std::vector<const float*> fInputPointers;
    std::vector<float*> fOutputPointers;
    ASIOCallbacks fCallbacks{onBufferSwitch, onSampleRate, onMessage, onBufferSwitchTime};
    bool fBuffersAttempted = false;
    bool fOutputReady = false;
    bool fStarted = false;
    std::atomic<double> fConfiguredRate{0.0};
    std::atomic<bool> fAccepting{false};
    // Low bits hold stream flags. The remaining bits version clock notices.
    mutable std::atomic<uint64_t> fState{0};
    std::atomic<uint64_t> fOverruns{0};
    std::atomic_flag fProcessing = ATOMIC_FLAG_INIT;
    uint64_t fNextSample = 0;
    uint64_t fSampleBase = 0;
    uint64_t fSampleOrigin = 0;
    uint64_t fLastDriverSample = 0;
    uint64_t fHostAnchorTick = 0;
    uint64_t fHostAnchor = 0;
    uint64_t fLastHostTime = 0;
    bool fHaveSampleTime = false;
};

const DriverRegistration* selectDriver(const std::vector<DriverRegistration>& drivers, const std::string& id)
{
    for (const auto& driver : drivers)
        if (id.empty() || driver.id == id)
            return &driver;
    return nullptr;
}

std::vector<std::string> registrationNames(const std::vector<DriverRegistration>& drivers)
{
    std::vector<std::string> result;
    result.reserve(drivers.size());
    for (const auto& driver : drivers)
        result.push_back(driver.id + driver.name);
    return result;
}

class AsioDevices final : public DeviceType {
public:
    explicit AsioDevices(const std::vector<DriverRegistration>& drivers)
        : fRegistrations(registrationNames(drivers)) {}

    std::vector<DeviceInfo> devices(Mode, std::string& error) override
    {
        const auto drivers = registeredDrivers(error);
        std::vector<DeviceInfo> result;
        for (const auto& registration : drivers)
        {
            const bool isDefault = result.empty();
            Driver probe;
            std::string probeError;
            const auto active = controlStream != nullptr ? controlStream->driverFor(registration.id) : nullptr;
            if (active || probe.load(registration, nullptr, probeError))
                result.push_back(describe(registration, *(active ? active->get() : probe.get()), isDefault));
            else
            {
                const auto cached = std::find_if(fDeviceCache.begin(), fDeviceCache.end(), [&](const DeviceInfo& device) {
                    return device.id == registration.id;
                });
                auto info = cached == fDeviceCache.end() ? basicInfo(registration, isDefault) : *cached;
                info.name = registration.name;
                info.defaultInput = info.defaultOutput = isDefault;
                result.push_back(std::move(info));
            }
        }
        if (error.empty())
            fDeviceCache = result;
        return result;
    }

    bool pollDeviceChanges(std::string& error) override
    {
        const auto drivers = registeredDrivers(error);
        if (!error.empty())
            return false;
        auto registrations = registrationNames(drivers);
        const auto revision = deviceRevision.load(std::memory_order_relaxed);
        const bool changed = revision != fLastRevision || registrations != fRegistrations;
        fLastRevision = revision;
        fRegistrations = std::move(registrations);
        return changed;
    }

    bool showControlPanel(const std::string& id, void* window, std::string& error) override
    {
        const auto drivers = registeredDrivers(error);
        const auto* const registration = selectDriver(drivers, id);
        if (registration == nullptr)
        {
            if (error.empty())
                error = "No matching ASIO driver is registered";
            return false;
        }
        auto driver = controlStream != nullptr ? controlStream->driverFor(registration->id) : nullptr;
        if (!driver)
        {
            driver = std::make_shared<Driver>();
            if (!driver->load(*registration, window, error))
                return false;
        }
        const auto status = driver->controlPanel();
        if (status != ASE_OK)
        {
            error = "ASIO driver could not open its control panel (" + std::to_string(status) + ")";
            return false;
        }
        deviceRevision.fetch_add(1, std::memory_order_relaxed);
        error.clear();
        return true;
    }

private:
    std::unique_ptr<Stream> openStream(const StreamConfig& config, Callback callback, std::string& error) override
    {
        const auto drivers = registeredDrivers(error);
        if (!error.empty())
            return nullptr;
        const auto* input = config.inputChannels && !config.inputDevice.empty() ? selectDriver(drivers, config.inputDevice) : nullptr;
        const auto* output = config.outputChannels && !config.outputDevice.empty() ? selectDriver(drivers, config.outputDevice) : nullptr;
        if ((config.inputChannels && !config.inputDevice.empty() && input == nullptr)
            || (config.outputChannels && !config.outputDevice.empty() && output == nullptr))
        {
            error = "No matching ASIO driver is registered";
            return nullptr;
        }
        if (input != nullptr && output != nullptr && input != output)
        {
            error = "An ASIO stream must use the same driver for its inputs and outputs";
            return nullptr;
        }
        const auto* registration = output != nullptr ? output : input != nullptr ? input : selectDriver(drivers, {});
        if (registration == nullptr)
        {
            error = "No ASIO driver is registered";
            return nullptr;
        }
        auto driver = std::make_shared<Driver>();
        if (!driver->load(*registration, nullptr, error))
            return nullptr;
        std::unique_ptr<AsioStream> stream(new AsioStream(std::move(driver), *registration, config, callback));
        if (!stream->prepare(error))
            return nullptr;
        error.clear();
        return stream;
    }

    std::vector<std::string> fRegistrations;
    std::vector<DeviceInfo> fDeviceCache;
    uint64_t fLastRevision = deviceRevision.load(std::memory_order_relaxed);
};

} // namespace

std::unique_ptr<DeviceType> createAsio(std::string& error)
{
    const auto drivers = registeredDrivers(error);
    if (!error.empty())
        return nullptr;
    return std::unique_ptr<DeviceType>(new AsioDevices(drivers));
}

} // namespace detail
} // namespace Audio
END_NAMESPACE_DAF
