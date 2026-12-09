// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC
#include "AudioBackends.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <system_error>
#include <thread>

START_NAMESPACE_DAF
namespace Audio {
namespace {

DeviceInfo dummyDevice()
{
    DeviceInfo device;
    device.id = "dummy";
    device.name = "Dummy";
    device.inputChannels = {"Input 1", "Input 2"};
    device.outputChannels = {"Output 1", "Output 2"};
    device.sampleRates = {44100.0, 48000.0, 88200.0, 96000.0};
    device.bufferSizes = {32, 64, 128, 256, 512, 1024, 2048, 4096};
    device.defaultSampleRate = 48000.0;
    device.preferredBufferSize = 256;
    device.minBufferSize = device.bufferSizes.front();
    device.maxBufferSize = device.bufferSizes.back();
    device.defaultInput = true;
    device.defaultOutput = true;
    return device;
}

class DummyStream final : public Stream {
public:
    DummyStream(const StreamInfo& settings, const Callback callback)
        : settings(settings), callback(callback),
          inputData(settings.inputChannels * settings.bufferSize),
          outputData(settings.outputChannels * settings.bufferSize),
          input(settings.inputChannels), output(settings.outputChannels)
    {
        for (uint32_t i = 0; i < settings.inputChannels; ++i)
            input[i] = inputData.data() + i * settings.bufferSize;
        for (uint32_t i = 0; i < settings.outputChannels; ++i)
            output[i] = outputData.data() + i * settings.bufferSize;
    }

    ~DummyStream() override { stop(); }

    bool start(std::string& error) override
    {
        error.clear();
        if (worker.joinable())
            return true;

        stopping = false;
        try
        {
            worker = std::thread(&DummyStream::run, this);
        }
        catch (const std::system_error& exception)
        {
            error = exception.what();
            return false;
        }
        return true;
    }

    void stop() noexcept override
    {
        if (!worker.joinable())
            return;
        {
            const std::lock_guard<std::mutex> lock(mutex);
            stopping = true;
        }
        wake.notify_one();
        worker.join();
    }

    StreamInfo info() const noexcept override { return settings; }
    uint64_t xruns() const noexcept override { return overruns.load(std::memory_order_relaxed); }

private:
    const StreamInfo settings;
    const Callback callback;
    std::vector<float> inputData, outputData;
    std::vector<const float*> input;
    std::vector<float*> output;
    std::mutex mutex;
    std::condition_variable wake;
    bool stopping = false;
    std::thread worker;
    std::atomic<uint64_t> overruns{0};

    void run()
    {
        using namespace std::chrono;
        using Clock = steady_clock;
        const auto period = duration_cast<Clock::duration>(duration<double>(settings.bufferSize / settings.sampleRate));
        auto deadline = Clock::now();
        uint64_t position = 0;
        for (;;)
        {
            {
                std::unique_lock<std::mutex> lock(mutex);
                if (wake.wait_until(lock, deadline, [this] { return stopping; }))
                    return;
            }

            const auto start = duration_cast<nanoseconds>(Clock::now().time_since_epoch()).count();
            callback.process(callback.userData, input.empty() ? nullptr : input.data(),
                             output.empty() ? nullptr : output.data(), settings.bufferSize,
                             CallbackTime{static_cast<uint64_t>(start), position});
            position += settings.bufferSize;
            deadline += period;
            const auto now = Clock::now();
            if (now > deadline)
            {
                overruns.fetch_add(1, std::memory_order_relaxed);
                deadline = now + period;
            }
        }
    }
};

class DummyDevice final : public DeviceType {
public:
    std::vector<DeviceInfo> devices(Mode, std::string& error) override
    {
        error.clear();
        return {dummyDevice()};
    }

    bool pollDeviceChanges(std::string& error) override
    {
        error.clear();
        return false;
    }

private:
    std::unique_ptr<Stream> openStream(const StreamConfig& config, const Callback callback, std::string& error) override
    {
        const DeviceInfo device = dummyDevice();
        if ((config.inputChannels && !config.inputDevice.empty() && config.inputDevice != device.id) ||
            (config.outputChannels && !config.outputDevice.empty() && config.outputDevice != device.id))
        {
            error = "Unknown dummy device";
            return nullptr;
        }
        if (config.inputChannels > device.inputChannels.size() || config.outputChannels > device.outputChannels.size())
        {
            error = "Dummy channel count is unavailable";
            return nullptr;
        }

        StreamInfo settings;
        settings.inputChannels = config.inputChannels;
        settings.outputChannels = config.outputChannels;
        settings.sampleRate = config.sampleRate ? config.sampleRate : device.defaultSampleRate;
        settings.bufferSize = config.bufferSize ? config.bufferSize : device.preferredBufferSize;
        if (std::find(device.sampleRates.begin(), device.sampleRates.end(), settings.sampleRate) == device.sampleRates.end() ||
            std::find(device.bufferSizes.begin(), device.bufferSizes.end(), settings.bufferSize) == device.bufferSizes.end())
        {
            error = "Dummy sample rate or buffer size is unavailable";
            return nullptr;
        }

        const double duration = settings.bufferSize / settings.sampleRate;
        settings.inputLatency = settings.inputChannels ? duration : 0.0;
        settings.outputLatency = settings.outputChannels ? duration : 0.0;
        return std::unique_ptr<Stream>(new DummyStream(settings, callback));
    }
};

} // namespace

const char* backendName(const Backend backend) noexcept
{
    switch (backend)
    {
    case Backend::Dummy: return "dummy";
    case Backend::ALSA: return "alsa";
    case Backend::PipeWire: return "pipewire";
    case Backend::CoreAudio: return "coreaudio";
    case Backend::WASAPI: return "wasapi";
    case Backend::ASIO: return "asio";
    }
    return "unknown";
}

std::vector<Backend> DeviceType::availableBackends()
{
    return {
        Backend::Dummy,
#ifdef DAF_AUDIO_ALSA
        Backend::ALSA,
#endif
#ifdef DAF_AUDIO_PIPEWIRE
        Backend::PipeWire,
#endif
#ifdef DAF_AUDIO_COREAUDIO
        Backend::CoreAudio,
#endif
#ifdef DAF_AUDIO_WASAPI
        Backend::WASAPI,
#endif
#ifdef DAF_AUDIO_ASIO
        Backend::ASIO,
#endif
    };
}

std::unique_ptr<DeviceType> DeviceType::create(const Backend backend, std::string& error)
{
    error.clear();
    switch (backend)
    {
    case Backend::Dummy: return std::unique_ptr<DeviceType>(new DummyDevice);
#ifdef DAF_AUDIO_ALSA
    case Backend::ALSA: return detail::createAlsa(error);
#endif
#ifdef DAF_AUDIO_PIPEWIRE
    case Backend::PipeWire: return detail::createPipeWire(error);
#endif
#ifdef DAF_AUDIO_COREAUDIO
    case Backend::CoreAudio: return detail::createCoreAudio(error);
#endif
#ifdef DAF_AUDIO_WASAPI
    case Backend::WASAPI: return detail::createWasapi(error);
#endif
#ifdef DAF_AUDIO_ASIO
    case Backend::ASIO: return detail::createAsio(error);
#endif
    default:
        error = "This audio backend is unavailable in the build";
        return nullptr;
    }
}

std::unique_ptr<Stream> DeviceType::open(const StreamConfig& config, const Callback callback, std::string& error)
{
    error.clear();
    if (!callback.process || (!config.inputChannels && !config.outputChannels) ||
        !std::isfinite(config.sampleRate) || config.sampleRate < 0.0)
    {
        error = "Audio stream needs a callback, a channel direction and a valid sample rate";
        return nullptr;
    }
    return openStream(config, callback, error);
}

bool DeviceType::showControlPanel(const std::string&, void*, std::string& error)
{
    error = "This audio backend has no driver control panel";
    return false;
}

} // namespace Audio
END_NAMESPACE_DAF
