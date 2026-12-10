// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC
#include "AudioBackends.hpp"
#include "WasapiFormats.hpp"

#include <avrt.h>
#include <propkeydef.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmdeviceapi.h>

#include <atomic>
#include <cstdio>
#include <mutex>
#include <system_error>
#include <thread>

START_NAMESPACE_DAF
namespace Audio {
namespace detail {
namespace {

using namespace wasapi;

const DWORD standardRates[] = {48000, 44100, 96000, 88200, 192000, 176400, 384000,
                               352800, 32000, 22050, 16000, 11025, 8000};

class ComApartment {
public:
    ComApartment() noexcept : status(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
    ~ComApartment() { if (SUCCEEDED(status)) CoUninitialize(); }
    HRESULT status;
};

class Event {
public:
    Event() noexcept : handle(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {}
    ~Event() { if (handle != nullptr) CloseHandle(handle); }
    Event(const Event&) = delete;
    Event& operator=(const Event&) = delete;
    const HANDLE handle;
};

std::string errorMessage(const char* operation, const HRESULT status)
{
    char code[11];
    std::snprintf(code, sizeof(code), "0x%08lX", static_cast<unsigned long>(status));
    return std::string("WASAPI ") + operation + " (" + code + ")";
}

std::string utf8(const wchar_t* const wide)
{
    if (!wide || !*wide)
        return {};
    const int length = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
    if (length <= 0)
        return {};
    std::string result(static_cast<size_t>(length), '\0');
    if (!WideCharToMultiByte(CP_UTF8, 0, wide, -1, &result[0], length, nullptr, nullptr))
        return {};
    result.pop_back();
    return result;
}

std::wstring wide(const std::string& text)
{
    if (text.empty())
        return {};
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.c_str(), -1, nullptr, 0);
    if (length <= 0)
        return {};
    std::wstring result(static_cast<size_t>(length), L'\0');
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.c_str(), -1, &result[0], length))
        return {};
    result.pop_back();
    return result;
}

HRESULT getEnumerator(ComPtr<IMMDeviceEnumerator>& enumerator) noexcept
{
    return CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                            __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(enumerator.put()));
}

std::string endpointId(IMMDevice& device)
{
    LPWSTR id = nullptr;
    const HRESULT status = device.GetId(&id);
    const TaskMemory<wchar_t> cleanup(id);
    return SUCCEEDED(status) ? utf8(id) : std::string();
}

std::string defaultEndpointId(IMMDeviceEnumerator& enumerator, const EDataFlow flow)
{
    ComPtr<IMMDevice> device;
    return SUCCEEDED(enumerator.GetDefaultAudioEndpoint(flow, eConsole, device.put()))
         ? endpointId(*device) : std::string();
}

std::string endpointName(IMMDevice& device, const std::string& fallback)
{
    ComPtr<IPropertyStore> properties;
    if (FAILED(device.OpenPropertyStore(STGM_READ, properties.put())))
        return fallback;
    struct PropertyValue {
        ~PropertyValue() { PropVariantClear(&value); }
        PROPVARIANT value{};
    } property;
    const std::string name = SUCCEEDED(properties->GetValue(PKEY_Device_FriendlyName, &property.value))
                          && property.value.vt == VT_LPWSTR ? utf8(property.value.pwszVal) : std::string();
    return name.empty() ? fallback : name;
}

HRESULT activate(IMMDevice& endpoint, ComPtr<IAudioClient>& client) noexcept
{
    return endpoint.Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                             reinterpret_cast<void**>(client.put()));
}

HRESULT mixFormat(IAudioClient& client, Format& result) noexcept
{
    WAVEFORMATEX* format = nullptr;
    const HRESULT status = client.GetMixFormat(&format);
    const TaskMemory<WAVEFORMATEX> cleanup(format);
    if (FAILED(status))
        return status;
    return format && fromWaveFormat(*format, result) ? S_OK : AUDCLNT_E_UNSUPPORTED_FORMAT;
}

std::string channelName(const DWORD speaker, const EDataFlow flow, const unsigned int index)
{
    switch (speaker)
    {
    case SPEAKER_FRONT_LEFT:   return "Front Left";
    case SPEAKER_FRONT_RIGHT:  return "Front Right";
    case SPEAKER_FRONT_CENTER: return "Front Center";
    case SPEAKER_LOW_FREQUENCY: return "Low Frequency";
    case SPEAKER_BACK_LEFT:    return "Back Left";
    case SPEAKER_BACK_RIGHT:   return "Back Right";
    case SPEAKER_BACK_CENTER:  return "Back Center";
    case SPEAKER_SIDE_LEFT:    return "Side Left";
    case SPEAKER_SIDE_RIGHT:   return "Side Right";
    default:                   return (flow == eCapture ? "Input " : "Output ") + std::to_string(index + 1);
    }
}

std::vector<std::string> channelNames(const Format& format, const EDataFlow flow)
{
    std::vector<std::string> channels;
    DWORD mask = speakerMask(format, format.wave.Format.nChannels);
    for (unsigned int i = 0; i < format.wave.Format.nChannels; ++i)
    {
        const DWORD speaker = mask & (~mask + 1);
        channels.push_back(channelName(speaker, flow, i));
        mask &= ~speaker;
    }
    return channels;
}

AUDCLNT_SHAREMODE shareMode(const Mode mode) noexcept
{
    return mode == Mode::Exclusive ? AUDCLNT_SHAREMODE_EXCLUSIVE : AUDCLNT_SHAREMODE_SHARED;
}

void describeDevice(IAudioClient& client, const EDataFlow flow, const Format& mix,
                    const AUDCLNT_SHAREMODE mode, DeviceInfo& info)
{
    (flow == eCapture ? info.inputChannels : info.outputChannels) = channelNames(mix, flow);
    const DWORD mixRate = mix.wave.Format.nSamplesPerSec;
    const WORD channels = mix.wave.Format.nChannels;
    Format preferred{};
    if (findFormat(client, mode, mix, mixRate, channels, preferred))
    {
        info.sampleRates.push_back(mixRate);
        info.defaultSampleRate = mixRate;
    }
    for (const DWORD rate : standardRates)
    {
        Format supported{};
        if (rate != mixRate && findFormat(client, mode, mix, rate, channels, supported))
        {
            info.sampleRates.push_back(rate);
            if (!info.defaultSampleRate)
            {
                info.defaultSampleRate = rate;
                preferred = supported;
            }
        }
    }
    std::sort(info.sampleRates.begin(), info.sampleRates.end());
    if (!info.defaultSampleRate)
        return;

    Periods periods{};
#ifdef __IAudioClient3_INTERFACE_DEFINED__
    ComPtr<IAudioClient3> client3;
    if (mode == AUDCLNT_SHAREMODE_SHARED)
        client.QueryInterface(__uuidof(IAudioClient3), reinterpret_cast<void**>(client3.put()));
    if (!client3 || !sharedEnginePeriods(*client3, preferred, periods))
#endif
    {
        if (FAILED(devicePeriods(client, preferred, mode, periods)))
            return;
    }
    info.preferredBufferSize = periods.preferred;
    info.minBufferSize = periods.minimum;
    info.maxBufferSize = periods.maximum;
    if (mode == AUDCLNT_SHAREMODE_EXCLUSIVE)
    {
        // GetDevicePeriod reports scheduling intervals. An exclusive buffer's
        // actual frame count is available only after initialization and alignment.
        info.bufferSizeHintsAreEstimates = true;
        return;
    }
    if (periods.fundamental && (periods.maximum - periods.minimum) / periods.fundamental <= 1024)
    {
        for (uint64_t frames = periods.minimum; frames <= periods.maximum; frames += periods.fundamental)
            info.bufferSizes.push_back(static_cast<uint32_t>(frames));
    }
    else
    {
        info.bufferSizes = {periods.minimum, periods.preferred};
        if (periods.maximum)
            info.bufferSizes.push_back(periods.maximum);
        std::sort(info.bufferSizes.begin(), info.bufferSizes.end());
        info.bufferSizes.erase(std::unique(info.bufferSizes.begin(), info.bufferSizes.end()), info.bufferSizes.end());
    }
}

class Notifications final : public IMMNotificationClient {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** result) override
    {
        if (!result)
            return E_POINTER;
        *result = nullptr;
        if (!IsEqualIID(id, __uuidof(IUnknown)) && !IsEqualIID(id, __uuidof(IMMNotificationClient)))
            return E_NOINTERFACE;
        *result = static_cast<IMMNotificationClient*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG remaining = --references_;
        if (!remaining)
            delete this;
        return remaining;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return notify(); }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return notify(); }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return notify(); }
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow, ERole role, LPCWSTR) override
    {
        return role == eConsole ? notify() : S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return notify(); }
    bool poll() noexcept { return changed_.exchange(false, std::memory_order_acq_rel); }
private:
    HRESULT notify() noexcept
    {
        changed_.store(true, std::memory_order_release);
        return S_OK;
    }
    std::atomic<ULONG> references_{1};
    std::atomic<bool> changed_{false};
};

struct Endpoint {
    Event ready;
    ComPtr<IMMDevice> device;
    ComPtr<IAudioClient> audio;
    Format mix{};
    Format stream{};
    uint32_t channels = 0;
    uint32_t buffer = 0;
    uint32_t period = 0;
    double latency = 0;

    HRESULT find(IMMDeviceEnumerator& enumerator, const EDataFlow flow, const std::string& id,
                 const uint32_t requestedChannels)
    {
        channels = requestedChannels;
        if (!channels)
            return S_OK;
        if (!ready.handle)
            return E_OUTOFMEMORY;
        HRESULT status;
        if (id.empty())
        {
            status = enumerator.GetDefaultAudioEndpoint(flow, eConsole, device.put());
        }
        else
        {
            const std::wstring name = wide(id);
            if (name.empty())
                return E_INVALIDARG;
            status = enumerator.GetDevice(name.c_str(), device.put());
        }
        if (FAILED(status))
            return status;
        ComPtr<IMMEndpoint> endpoint;
        EDataFlow actualFlow = eAll;
        if (FAILED(status = device.query(endpoint)) || FAILED(status = endpoint->GetDataFlow(&actualFlow)))
            return status;
        if (actualFlow != flow)
            return E_INVALIDARG;
        if (FAILED(status = activate(*device, audio)))
            return status;
        if (FAILED(status = mixFormat(*audio, mix)))
            return status;
        return channels <= mix.wave.Format.nChannels ? S_OK : E_INVALIDARG;
    }

    bool choose(const AUDCLNT_SHAREMODE mode, const DWORD rate) noexcept
    {
        return !channels || findFormat(*audio, mode, mix, rate, static_cast<WORD>(channels), stream);
    }

    HRESULT initialize(const AUDCLNT_SHAREMODE mode, const uint32_t frames) noexcept
    {
        if (!channels)
            return S_OK;
        Periods periods{};
        HRESULT status = E_FAIL;
        const DWORD rate = stream.wave.Format.nSamplesPerSec;
        const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
#ifdef __IAudioClient3_INTERFACE_DEFINED__
        ComPtr<IAudioClient3> client3;
        if (mode == AUDCLNT_SHAREMODE_SHARED)
            audio.query(client3);
        if (client3 && sharedEnginePeriods(*client3, stream, periods))
        {
            period = frames ? frames : periods.preferred;
            if (period < periods.minimum || period > periods.maximum || period % periods.fundamental)
                return AUDCLNT_E_INVALID_DEVICE_PERIOD;
            status = client3->InitializeSharedAudioStream(flags, period, &stream.wave.Format, nullptr);
            if (FAILED(status))
            {
                client3.reset();
                if (FAILED(status = activate(*device, audio)))
                    return status;
                status = E_FAIL;
            }
        }
#endif
        if (FAILED(status))
        {
            if (FAILED(status = devicePeriods(*audio, stream, mode, periods)))
                return status;
            period = frames ? frames : periods.preferred;
            if (period < periods.minimum || (periods.maximum && period > periods.maximum))
                return AUDCLNT_E_INVALID_DEVICE_PERIOD;
            const REFERENCE_TIME duration = framesToPeriod(period, rate);
            const bool exclusive = mode == AUDCLNT_SHAREMODE_EXCLUSIVE;
            status = audio->Initialize(mode, flags, duration, exclusive ? duration : 0,
                                       &stream.wave.Format, nullptr);
            if (exclusive && !frames && status == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED)
            {
                UINT32 aligned = 0;
                if (FAILED(status = audio->GetBufferSize(&aligned)))
                    return status;
                period = aligned;
                if (!period)
                    return E_FAIL;
                if (FAILED(status = activate(*device, audio)))
                    return status;
                const REFERENCE_TIME alignedDuration = framesToPeriod(period, rate);
                status = audio->Initialize(mode, flags, alignedDuration, alignedDuration, &stream.wave.Format, nullptr);
            }
        }
        if (FAILED(status))
            return status;
        if (FAILED(status = audio->SetEventHandle(ready.handle)) || FAILED(status = audio->GetBufferSize(&buffer)))
            return status;
        if (mode == AUDCLNT_SHAREMODE_EXCLUSIVE && !frames)
            period = buffer;
        if (!period || buffer < period || (mode == AUDCLNT_SHAREMODE_EXCLUSIVE && buffer != period))
            return AUDCLNT_E_INVALID_DEVICE_PERIOD;
        REFERENCE_TIME nativeLatency = 0;
        if (SUCCEEDED(audio->GetStreamLatency(&nativeLatency)))
            latency = static_cast<double>(nativeLatency) / 10000000.0;
        return S_OK;
    }
};

uint64_t framesToNs(const uint64_t frames, const DWORD rate) noexcept
{
    return frames / rate * 1000000000ull + frames % rate * 1000000000ull / rate;
}

uint64_t clockTimeNs() noexcept
{
    LARGE_INTEGER ticks{}, frequency{};
    QueryPerformanceCounter(&ticks);
    QueryPerformanceFrequency(&frequency);
    const uint64_t count = static_cast<uint64_t>(ticks.QuadPart);
    const uint64_t scale = static_cast<uint64_t>(frequency.QuadPart);
    return count / scale * 1000000000ull + count % scale * 1000000000ull / scale;
}

class CaptureFifo {
public:
    void resize(const uint32_t channels, const uint32_t capacity)
    {
        channels_ = channels;
        capacity_ = capacity;
        data_.resize(size_t(channels) * capacity);
    }
    void reset() noexcept { read_ = count_ = 0; }
    uint32_t size() const noexcept { return count_; }
    uint64_t time() const noexcept { return time_; }
    bool push(const BYTE* const input, const uint32_t count, const uint64_t time,
              const Format& format, const DWORD rate) noexcept
    {
        const uint32_t skipped = count > capacity_ ? count - capacity_ : 0;
        const uint32_t incoming = count - skipped;
        const uint32_t discarded = count_ + incoming > capacity_ ? count_ + incoming - capacity_ : 0;
        discard(discarded, rate);
        if (!count_)
            time_ = time + framesToNs(skipped, rate);
        uint32_t next = (read_ + count_) % capacity_;
        for (uint32_t frame = skipped; frame < count; ++frame)
        {
            const BYTE* const interleaved = input ? input + size_t(frame) * format.wave.Format.nBlockAlign : nullptr;
            for (uint32_t ch = 0; ch < channels_; ++ch)
                data_[size_t(ch) * capacity_ + next] = interleaved ? readSample(interleaved + ch * format.bytes, format) : 0.0f;
            if (++next == capacity_)
                next = 0;
        }
        count_ += incoming;
        return skipped || discarded;
    }
    uint32_t pop(float* output, const uint32_t frames, const DWORD rate) noexcept
    {
        const uint32_t count = std::min(count_, frames);
        const uint32_t first = std::min(count, capacity_ - read_);
        const uint32_t second = count - first;
        for (uint32_t ch = 0; ch < channels_; ++ch)
        {
            const float* const source = data_.data() + size_t(ch) * capacity_;
            float* const dest = output + size_t(ch) * frames;
            std::copy_n(source + read_, first, dest);
            std::copy_n(source, second, dest + first);
            std::fill(dest + count, dest + frames, 0.0f);
        }
        discard(count, rate);
        return count;
    }
private:
    void discard(const uint32_t count, const DWORD rate) noexcept
    {
        read_ = (read_ + count) % capacity_;
        count_ -= count;
        time_ += framesToNs(count, rate);
    }
    std::vector<float> data_;
    uint64_t time_ = 0;
    uint32_t channels_ = 0, capacity_ = 0, read_ = 0, count_ = 0;
};

struct NativeStream {
    Endpoint input;
    Endpoint output;
    ComPtr<IAudioCaptureClient> capture;
    ComPtr<IAudioRenderClient> render;
    ComPtr<IAudioClock> clock;
    UINT64 clockFrequency = 0;
    StreamInfo info;
    DWORD rate = 0;
    const bool exclusive;
    CaptureFifo fifo;
    std::vector<float> inputData;
    std::vector<float> outputData;
    std::vector<const float*> inputPlanes;
    std::vector<float*> outputPlanes;
    uint64_t samplePosition = 0;
    uint64_t renderedFrames = 0;
    uint64_t lastTime = 0;
    bool receivedInput = false;

    explicit NativeStream(const bool exclusiveMode) : exclusive(exclusiveMode) {}

    bool chooseRate(const AUDCLNT_SHAREMODE mode, const DWORD next) noexcept
    {
        if (!input.choose(mode, next) || !output.choose(mode, next))
            return false;
        rate = next;
        return true;
    }

    HRESULT open(const StreamConfig& config, const char*& operation)
    {
        ComPtr<IMMDeviceEnumerator> enumerator;
        operation = "could not enumerate audio endpoints";
        HRESULT status = getEnumerator(enumerator);
        if (FAILED(status))
            return status;
        operation = "could not open the capture endpoint";
        if (FAILED(status = input.find(*enumerator, eCapture, config.inputDevice, config.inputChannels)))
            return status;
        operation = "could not open the render endpoint";
        if (FAILED(status = output.find(*enumerator, eRender, config.outputDevice, config.outputChannels)))
            return status;

        operation = "does not support the requested sample rate and channels";
        const AUDCLNT_SHAREMODE mode = shareMode(config.mode);
        if (config.sampleRate)
        {
            if (config.sampleRate > std::numeric_limits<DWORD>::max() || std::floor(config.sampleRate) != config.sampleRate
                || !chooseRate(mode, static_cast<DWORD>(config.sampleRate)))
                return AUDCLNT_E_UNSUPPORTED_FORMAT;
        }
        else
        {
            const DWORD preferred = output.channels ? output.mix.wave.Format.nSamplesPerSec : input.mix.wave.Format.nSamplesPerSec;
            if (!chooseRate(mode, preferred))
            {
                for (const DWORD candidate : standardRates)
                    if (candidate != preferred && chooseRate(mode, candidate))
                        break;
            }
            if (!rate)
                return AUDCLNT_E_UNSUPPORTED_FORMAT;
        }
        operation = "could not initialize the render buffer";
        if (FAILED(status = output.initialize(mode, config.bufferSize)))
            return status;
        operation = "could not initialize the capture buffer";
        // In duplex, the render endpoint sets the callback size. The capture endpoint
        // keeps its own hardware period, since the two devices need not support the same one.
        if (FAILED(status = input.initialize(mode, output.channels ? 0 : config.bufferSize)))
            return status;

        info.inputChannels = input.channels;
        info.outputChannels = output.channels;
        info.sampleRate = rate;
        info.bufferSize = output.channels ? output.period : input.period;
        info.inputLatency = input.latency;
        info.outputLatency = output.latency;
        if (input.channels)
        {
            operation = "could not acquire the capture service";
            if (FAILED(status = input.audio->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(capture.put()))))
                return status;
            const uint64_t capacity = uint64_t(input.buffer) + uint64_t(info.bufferSize) * 4;
            if (capacity * input.channels > 16 * 1024 * 1024)
                return E_OUTOFMEMORY;
            fifo.resize(input.channels, static_cast<uint32_t>(capacity));
            inputData.resize(size_t(info.bufferSize) * input.channels);
            inputPlanes.resize(input.channels);
            for (uint32_t ch = 0; ch < input.channels; ++ch)
                inputPlanes[ch] = inputData.data() + size_t(ch) * info.bufferSize;
        }
        if (output.channels)
        {
            operation = "could not acquire the render service";
            if (FAILED(status = output.audio->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(render.put()))))
                return status;
            if (SUCCEEDED(output.audio->GetService(__uuidof(IAudioClock), reinterpret_cast<void**>(clock.put()))))
                clock->GetFrequency(&clockFrequency);
            if (uint64_t(info.bufferSize) * output.channels > 16 * 1024 * 1024)
                return E_OUTOFMEMORY;
            outputData.resize(size_t(info.bufferSize) * output.channels);
            outputPlanes.resize(output.channels);
            for (uint32_t ch = 0; ch < output.channels; ++ch)
                outputPlanes[ch] = outputData.data() + size_t(ch) * info.bufferSize;
        }
        return S_OK;
    }

    HRESULT start() noexcept
    {
        fifo.reset();
        samplePosition = renderedFrames = lastTime = 0;
        receivedInput = false;
        HRESULT status;
        if (render)
        {
            ResetEvent(output.ready.handle);
            BYTE* silence = nullptr;
            if (FAILED(status = render->GetBuffer(output.buffer, &silence))
                || FAILED(status = render->ReleaseBuffer(output.buffer, AUDCLNT_BUFFERFLAGS_SILENT)))
                return status;
            renderedFrames = output.buffer;
        }
        if (capture)
        {
            ResetEvent(input.ready.handle);
            if (FAILED(status = input.audio->Start()))
                return status;
        }
        return render ? output.audio->Start() : S_OK;
    }

    bool stop() noexcept
    {
        const bool renderStopInvalidated = output.audio && output.audio->Stop() == AUDCLNT_E_DEVICE_INVALIDATED;
        const bool captureStopInvalidated = input.audio && input.audio->Stop() == AUDCLNT_E_DEVICE_INVALIDATED;
        const bool renderResetInvalidated = output.audio && output.audio->Reset() == AUDCLNT_E_DEVICE_INVALIDATED;
        const bool captureResetInvalidated = input.audio && input.audio->Reset() == AUDCLNT_E_DEVICE_INVALIDATED;
        return renderStopInvalidated || captureStopInvalidated || renderResetInvalidated || captureResetInvalidated;
    }

    HRESULT readCapture(std::atomic<uint64_t>& xruns) noexcept
    {
        while (true)
        {
            UINT32 frames = 0;
            if (!exclusive)
            {
                const HRESULT status = capture->GetNextPacketSize(&frames);
                if (FAILED(status) || !frames)
                    return status;
            }
            BYTE* data = nullptr;
            DWORD flags = 0;
            UINT64 qpc = 0;
            HRESULT status = capture->GetBuffer(&data, &frames, &flags, nullptr, &qpc);
            if (status == AUDCLNT_S_BUFFER_EMPTY || FAILED(status))
                return status;
            if (receivedInput && (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY))
            {
                ++xruns;
                fifo.reset();
            }
            receivedInput = true;
            const uint64_t time = (flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) || !qpc ? clockTimeNs() : qpc * 100;
            if (fifo.push(flags & AUDCLNT_BUFFERFLAGS_SILENT ? nullptr : data, frames, time, input.stream, rate))
                ++xruns;
            status = capture->ReleaseBuffer(frames);
            if (FAILED(status) || exclusive)
                return status;
        }
    }

    void processBlock(const Callback callback, const uint64_t hostTime, std::atomic<uint64_t>& xruns) noexcept
    {
        const uint32_t frames = info.bufferSize;
        if (capture && fifo.pop(inputData.data(), frames, rate) < frames && samplePosition)
            ++xruns;
        const CallbackTime time = {std::max(lastTime, hostTime), samplePosition};
        callback.process(callback.userData, capture ? inputPlanes.data() : nullptr,
                         render ? outputPlanes.data() : nullptr, frames, time);
        samplePosition += frames;
        lastTime = time.hostTimeNs;
    }

    void processCapture(const Callback callback, std::atomic<uint64_t>& xruns) noexcept
    {
        while (fifo.size() >= info.bufferSize)
            processBlock(callback, fifo.time(), xruns);
    }

    HRESULT processRender(const Callback callback, std::atomic<uint64_t>& xruns) noexcept
    {
        UINT32 padding = 0;
        if (!exclusive)
        {
            const HRESULT result = output.audio->GetCurrentPadding(&padding);
            if (FAILED(result))
                return result;
            if (padding > output.buffer)
                return E_FAIL;
        }
        uint32_t available = output.buffer - padding;
        const uint32_t frames = info.bufferSize;
        UINT64 devicePosition = 0, deviceQpc = 0;
        uint64_t firstSampleTime = clockTimeNs() + framesToNs(padding, rate);
        const HRESULT clockStatus = clockFrequency ? clock->GetPosition(&devicePosition, &deviceQpc) : S_FALSE;
        if (clockStatus == AUDCLNT_E_DEVICE_INVALIDATED)
            return clockStatus;
        if (clockStatus == S_OK && deviceQpc)
        {
            const auto played = static_cast<uint64_t>(static_cast<long double>(devicePosition) * rate / clockFrequency);
            if (played > renderedFrames)
            {
                ++xruns;
                renderedFrames = played;
            }
            firstSampleTime = deviceQpc * 100 + framesToNs(renderedFrames - played, rate);
        }
        while (available >= frames)
        {
            const uint64_t before = clockTimeNs();
            BYTE* data = nullptr;
            HRESULT status = render->GetBuffer(frames, &data);
            if (FAILED(status))
                return status;
            processBlock(callback, firstSampleTime, xruns);
            const WORD stride = output.stream.wave.Format.nBlockAlign;
            if (output.channels < output.stream.wave.Format.nChannels)
                std::memset(data, 0, size_t(frames) * stride);
            for (uint32_t frame = 0; frame < frames; ++frame)
            {
                BYTE* const interleaved = data + size_t(frame) * stride;
                for (uint32_t ch = 0; ch < output.channels; ++ch)
                    writeSample(interleaved + ch * output.stream.bytes, outputPlanes[ch][frame], output.stream);
            }
            if (FAILED(status = render->ReleaseBuffer(frames, 0)))
                return status;
            if (clockTimeNs() - before > framesToNs(std::max(frames, padding), rate))
                ++xruns;
            available -= frames;
            renderedFrames += frames;
            firstSampleTime += framesToNs(frames, rate);
        }
        return S_OK;
    }

    HRESULT processReadyBuffers(const bool captureReady, const bool renderReady, const Callback callback,
                                std::atomic<uint64_t>& xruns) noexcept
    {
        if (captureReady)
        {
            const HRESULT status = readCapture(xruns);
            if (status == AUDCLNT_E_BUFFER_ERROR)
                ++xruns;
            else if (FAILED(status))
                return status;
            else if (!render)
                processCapture(callback, xruns);
        }
        return renderReady ? processRender(callback, xruns) : S_OK;
    }
};

class WasapiStream final : public Stream {
public:
    WasapiStream(const StreamConfig& config, const Callback callback) : config_(config), callback_(callback) {}
    ~WasapiStream() override
    {
        if (thread_.joinable())
        {
            if (opened_)
                command(Command::Close);
            thread_.join();
        }
    }
    bool open(std::string& error)
    {
        if (!request_.handle || !reply_.handle)
        {
            error = "WASAPI could not create stream events";
            return false;
        }
        try
        {
            thread_ = std::thread(&WasapiStream::run, this);
        }
        catch (const std::system_error& exception)
        {
            error = std::string("WASAPI could not start the event thread: ") + exception.what();
            return false;
        }
        WaitForSingleObject(reply_.handle, INFINITE);
        const HRESULT status = status_.load(std::memory_order_acquire);
        if (FAILED(status))
        {
            error = errorMessage(openOperation_, status);
            return false;
        }
        opened_ = true;
        return true;
    }
    bool start(std::string& error) override
    {
        error.clear();
        const HRESULT status = command(Command::Start);
        if (FAILED(status))
            error = errorMessage("could not start the stream", status);
        return SUCCEEDED(status);
    }
    void stop() noexcept override { command(Command::Stop); }
    StreamInfo info() const noexcept override { return info_; }
    uint64_t xruns() const noexcept override { return xruns_.load(std::memory_order_relaxed); }
    bool needsRestart() const noexcept override { return invalidated_.load(std::memory_order_acquire); }

private:
    enum class Command { Start, Stop, Close };

    HRESULT command(const Command next) noexcept
    {
        const std::lock_guard<std::mutex> lock(control_);
        command_.store(next, std::memory_order_release);
        SetEvent(request_.handle);
        WaitForSingleObject(reply_.handle, INFINITE);
        return status_.load(std::memory_order_acquire);
    }
    void reply(const HRESULT status) noexcept
    {
        status_.store(status, std::memory_order_release);
        SetEvent(reply_.handle);
    }
    void stopNative(NativeStream& native, const HRESULT failure = S_OK) noexcept
    {
        if (failure == AUDCLNT_E_DEVICE_INVALIDATED)
            invalidated_.store(true, std::memory_order_release);
        if (native.stop())
            invalidated_.store(true, std::memory_order_release);
    }
    HRESULT startNative(NativeStream& native) noexcept
    {
        if (needsRestart())
            return AUDCLNT_E_DEVICE_INVALIDATED;
        const HRESULT status = native.start();
        if (FAILED(status))
            stopNative(native, status);
        return status;
    }
    void run() noexcept
    {
        const ComApartment apartment;
        NativeStream native(config_.mode == Mode::Exclusive);
        HRESULT status = apartment.status;
        if (SUCCEEDED(status))
        {
            try
            {
                status = native.open(config_, openOperation_);
            }
            catch (const std::exception&)
            {
                status = E_OUTOFMEMORY;
            }
        }
        info_ = native.info;
        reply(status);
        if (FAILED(status))
            return;

        DWORD audioTask = 0;
        const HANDLE priority = AvSetMmThreadCharacteristicsW(L"Pro Audio", &audioTask);
        bool running = false;
        HANDLE waits[3] = {request_.handle, nullptr, nullptr};
        DWORD count = 1, captureIndex = 0, renderIndex = 0;
        if (native.render)
        {
            renderIndex = count;
            waits[count++] = native.output.ready.handle;
        }
        if (native.capture)
        {
            captureIndex = count;
            waits[count++] = native.input.ready.handle;
        }

        while (true)
        {
            const DWORD ready = WaitForMultipleObjects(running ? count : 1, waits, FALSE, INFINITE);
            if (ready == WAIT_OBJECT_0)
            {
                const Command next = command_.load(std::memory_order_acquire);
                status = S_OK;
                if (next == Command::Start && !running)
                {
                    status = startNative(native);
                    running = SUCCEEDED(status);
                }
                else if (next != Command::Start && running)
                {
                    stopNative(native);
                    running = false;
                }
                reply(status);
                if (next == Command::Close)
                    break;
            }
            else if (running)
            {
                if (ready < WAIT_OBJECT_0 + count)
                {
                    const bool renderReady = renderIndex && ready == WAIT_OBJECT_0 + renderIndex;
                    const bool captureReady = captureIndex && (ready == WAIT_OBJECT_0 + captureIndex ||
                        (renderReady && WaitForSingleObject(native.input.ready.handle, 0) == WAIT_OBJECT_0));
                    status = native.processReadyBuffers(captureReady, renderReady, callback_, xruns_);
                }
                else
                {
                    status = E_FAIL;
                }
                if (FAILED(status))
                {
                    ++xruns_;
                    if (status != AUDCLNT_E_BUFFER_ERROR)
                    {
                        stopNative(native, status);
                        running = false;
                    }
                }
            }
        }
        if (priority)
            AvRevertMmThreadCharacteristics(priority);
    }

    const StreamConfig config_;
    const Callback callback_;
    Event request_;
    Event reply_;
    std::atomic<HRESULT> status_{E_FAIL};
    std::atomic<Command> command_{Command::Stop};
    std::atomic<uint64_t> xruns_{0};
    std::atomic<bool> invalidated_{false};
    std::mutex control_;
    std::thread thread_;
    StreamInfo info_;
    const char* openOperation_ = "could not initialize COM";
    bool opened_ = false;
};

class WasapiType final : public DeviceType {
public:
    ~WasapiType() override
    {
        if (thread_.joinable())
        {
            SetEvent(quit_.handle);
            thread_.join();
        }
    }
    bool open(std::string& error)
    {
        if (!quit_.handle || !ready_.handle)
        {
            error = "WASAPI could not create notification events";
            return false;
        }
        try
        {
            thread_ = std::thread(&WasapiType::watch, this);
        }
        catch (const std::system_error& exception)
        {
            error = std::string("WASAPI could not start the device notification thread: ") + exception.what();
            return false;
        }
        WaitForSingleObject(ready_.handle, INFINITE);
        const HRESULT status = status_.load(std::memory_order_acquire);
        if (FAILED(status))
            error = errorMessage("could not register endpoint notifications", status);
        return SUCCEEDED(status);
    }

    std::vector<DeviceInfo> devices(const Mode mode, std::string& error) override
    {
        error.clear();
        const ComApartment apartment;
        // An application may already have entered an STA on its control thread.
        if (FAILED(apartment.status) && apartment.status != RPC_E_CHANGED_MODE)
        {
            error = errorMessage("could not initialize COM", apartment.status);
            return {};
        }
        ComPtr<IMMDeviceEnumerator> enumerator;
        ComPtr<IMMDeviceCollection> endpoints;
        UINT count = 0;
        HRESULT status;
        if (FAILED(status = getEnumerator(enumerator))
            || FAILED(status = enumerator->EnumAudioEndpoints(eAll, DEVICE_STATE_ACTIVE, endpoints.put()))
            || FAILED(status = endpoints->GetCount(&count)))
        {
            error = errorMessage("could not list audio endpoints", status);
            return {};
        }
        const std::string defaultInput = defaultEndpointId(*enumerator, eCapture);
        const std::string defaultOutput = defaultEndpointId(*enumerator, eRender);
        std::vector<DeviceInfo> result;
        result.reserve(count);
        for (UINT index = 0; index < count; ++index)
        {
            ComPtr<IMMDevice> endpoint;
            ComPtr<IMMEndpoint> direction;
            ComPtr<IAudioClient> audio;
            EDataFlow flow = eAll;
            if (FAILED(endpoints->Item(index, endpoint.put())) || FAILED(endpoint.query(direction))
                || FAILED(direction->GetDataFlow(&flow)) || flow == eAll)
                continue;
            DeviceInfo info;
            info.id = endpointId(*endpoint);
            if (info.id.empty())
                continue;
            info.name = endpointName(*endpoint, info.id);
            info.defaultInput = info.id == defaultInput;
            info.defaultOutput = info.id == defaultOutput;
            Format mix{};
            if (SUCCEEDED(activate(*endpoint, audio)) && SUCCEEDED(mixFormat(*audio, mix)))
                describeDevice(*audio, flow, mix, shareMode(mode), info);
            result.push_back(std::move(info));
        }
        return result;
    }

    bool pollDeviceChanges(std::string& error) override
    {
        error.clear();
        return notifications_->poll();
    }

protected:
    std::unique_ptr<Stream> openStream(const StreamConfig& config, const Callback callback,
                                       std::string& error) override
    {
        std::unique_ptr<WasapiStream> stream(new WasapiStream(config, callback));
        return stream->open(error) ? std::unique_ptr<Stream>(stream.release()) : nullptr;
    }

private:
    struct ReleaseNotifications {
        void operator()(Notifications* pointer) const noexcept { pointer->Release(); }
    };

    void watch() noexcept
    {
        const ComApartment apartment;
        ComPtr<IMMDeviceEnumerator> enumerator;
        HRESULT status = apartment.status;
        if (SUCCEEDED(status) && SUCCEEDED(status = getEnumerator(enumerator)))
            status = enumerator->RegisterEndpointNotificationCallback(notifications_.get());
        status_.store(status, std::memory_order_release);
        SetEvent(ready_.handle);
        if (SUCCEEDED(status))
        {
            WaitForSingleObject(quit_.handle, INFINITE);
            enumerator->UnregisterEndpointNotificationCallback(notifications_.get());
        }
    }

    std::unique_ptr<Notifications, ReleaseNotifications> notifications_{new Notifications};
    Event quit_;
    Event ready_;
    std::atomic<HRESULT> status_{E_FAIL};
    std::thread thread_;
};

} // namespace

std::unique_ptr<DeviceType> createWasapi(std::string& error)
{
    std::unique_ptr<WasapiType> type(new WasapiType);
    return type->open(error) ? std::unique_ptr<DeviceType>(type.release()) : nullptr;
}

} // namespace detail
} // namespace Audio
END_NAMESPACE_DAF
