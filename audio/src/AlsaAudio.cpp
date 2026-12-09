// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#include "AudioBackends.hpp"

#include <alsa/asoundlib.h>
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <pthread.h>
#include <system_error>
#include <thread>

START_NAMESPACE_DAF
namespace Audio {
namespace detail {
namespace {

constexpr unsigned maxChannels = 256;
constexpr unsigned maxFrames = 65536;

using PcmHandle = std::unique_ptr<snd_pcm_t, decltype(&snd_pcm_close)>;
using CardHandle = std::unique_ptr<snd_ctl_t, decltype(&snd_ctl_close)>;

PcmHandle openPcm(const std::string& id, const bool capture, int& result)
{
    snd_pcm_t* pcm = nullptr;
    result = snd_pcm_open(&pcm, id.c_str(), capture ? SND_PCM_STREAM_CAPTURE : SND_PCM_STREAM_PLAYBACK,
                          SND_PCM_NONBLOCK);
    return PcmHandle(result >= 0 ? pcm : nullptr, snd_pcm_close);
}

struct Capabilities {
    std::vector<std::string> channels;
    std::vector<double> rates;
    std::vector<uint32_t> sizes;
    uint32_t minimum = 0;
    uint32_t maximum = 0;
};

Capabilities probe(const std::string& id, const bool capture)
{
    Capabilities result;
    int status = 0;
    const PcmHandle pcm = openPcm(id, capture, status);
    if (!pcm)
        return result;

    snd_pcm_hw_params_t* params;
    snd_pcm_hw_params_alloca(&params);
    if (snd_pcm_hw_params_any(pcm.get(), params) < 0)
        return result;

    unsigned channels = 0;
    snd_pcm_hw_params_get_channels_max(params, &channels);
    channels = std::min(channels, maxChannels);
    snd_pcm_chmap_query_t** const maps = snd_pcm_query_chmaps(pcm.get());
    const snd_pcm_chmap_t* channelMap = nullptr;
    for (unsigned i = 0; maps && maps[i]; ++i)
        if (maps[i]->map.channels == channels)
        {
            channelMap = &maps[i]->map;
            break;
        }
    for (unsigned channel = 0; channel < channels; ++channel)
    {
        const char* const name = channelMap
            ? snd_pcm_chmap_long_name(static_cast<snd_pcm_chmap_position>(channelMap->pos[channel]))
            : nullptr;
        result.channels.push_back(name && *name ? name
                                               : (capture ? "Input " : "Output ") + std::to_string(channel + 1));
    }
    if (maps)
        snd_pcm_free_chmaps(maps);

    for (const unsigned rate : {8000U, 16000U, 22050U, 32000U, 44100U, 48000U, 88200U,
                                96000U, 176400U, 192000U, 352800U, 384000U})
        if (snd_pcm_hw_params_test_rate(pcm.get(), params, rate, 0) >= 0)
            result.rates.push_back(rate);

    snd_pcm_uframes_t minimum = 0, maximum = 0;
    snd_pcm_hw_params_get_period_size_min(params, &minimum, nullptr);
    snd_pcm_hw_params_get_period_size_max(params, &maximum, nullptr);
    result.minimum = static_cast<uint32_t>(std::min<snd_pcm_uframes_t>(minimum, maxFrames));
    result.maximum = static_cast<uint32_t>(std::min<snd_pcm_uframes_t>(maximum, maxFrames));
    for (const unsigned frames : {32U, 64U, 128U, 256U, 512U, 1024U, 2048U, 4096U, 8192U})
        if (snd_pcm_hw_params_test_period_size(pcm.get(), params, frames, 0) >= 0)
            result.sizes.push_back(frames);
    return result;
}

template<class T>
std::vector<T> commonValues(const std::vector<T>& a, const std::vector<T>& b, const bool duplex)
{
    if (!duplex)
        return a.empty() ? b : a;
    std::vector<T> result;
    for (const T value : a)
        if (std::find(b.begin(), b.end(), value) != b.end())
            result.push_back(value);
    return result;
}

DeviceInfo describe(const std::string& id, const std::string& label, bool input, bool output)
{
    DeviceInfo info;
    info.id = id;
    info.name = label;
    Capabilities in = input ? probe(id, true) : Capabilities{};
    Capabilities out = output ? probe(id, false) : Capabilities{};
    const bool duplex = !in.channels.empty() && !out.channels.empty();
    info.sampleRates = commonValues(in.rates, out.rates, duplex);
    info.bufferSizes = commonValues(in.sizes, out.sizes, duplex);
    info.minBufferSize = std::max(in.minimum, out.minimum);
    info.maxBufferSize = duplex ? std::min(in.maximum, out.maximum) : std::max(in.maximum, out.maximum);
    if (!info.sampleRates.empty())
        info.defaultSampleRate = std::find(info.sampleRates.begin(), info.sampleRates.end(), 48000.0)
                               != info.sampleRates.end() ? 48000.0 : info.sampleRates.front();
    if (!info.bufferSizes.empty())
    {
        const auto preferred = std::lower_bound(info.bufferSizes.begin(), info.bufferSizes.end(), 256U);
        info.preferredBufferSize = preferred == info.bufferSizes.end() ? info.bufferSizes.back() : *preferred;
    }
    info.inputChannels = std::move(in.channels);
    info.outputChannels = std::move(out.channels);
    return info;
}

struct HardwareEndpoint {
    std::string id;
    std::string name;
    bool input;
    bool output;
};

std::vector<HardwareEndpoint> scanHardware(std::string& error)
{
    std::vector<HardwareEndpoint> devices;
    int card = -1;
    int status;
    while ((status = snd_card_next(&card)) >= 0 && card >= 0)
    {
        snd_ctl_t* ctl = nullptr;
        const std::string index = "hw:" + std::to_string(card);
        if (snd_ctl_open(&ctl, index.c_str(), SND_CTL_NONBLOCK) < 0)
            continue;
        const CardHandle handle(ctl, snd_ctl_close);
        snd_ctl_card_info_t* cardInfo;
        snd_ctl_card_info_alloca(&cardInfo);
        if (snd_ctl_card_info(handle.get(), cardInfo) < 0)
            continue;
        const std::string id = std::string("hw:CARD=") + snd_ctl_card_info_get_id(cardInfo);
        const std::string label = snd_ctl_card_info_get_name(cardInfo);

        snd_pcm_info_t* pcmInfo;
        snd_pcm_info_alloca(&pcmInfo);
        int device = -1;
        while (snd_ctl_pcm_next_device(handle.get(), &device) >= 0 && device >= 0)
        {
            snd_pcm_info_set_device(pcmInfo, static_cast<unsigned>(device));
            snd_pcm_info_set_subdevice(pcmInfo, 0);
            snd_pcm_info_set_stream(pcmInfo, SND_PCM_STREAM_CAPTURE);
            const bool input = snd_ctl_pcm_info(handle.get(), pcmInfo) >= 0;
            std::string name = input ? snd_pcm_info_get_name(pcmInfo) : "";
            snd_pcm_info_set_stream(pcmInfo, SND_PCM_STREAM_PLAYBACK);
            const bool output = snd_ctl_pcm_info(handle.get(), pcmInfo) >= 0;
            if (output && name.empty())
                name = snd_pcm_info_get_name(pcmInfo);
            if (input || output)
                devices.push_back({id + ",DEV=" + std::to_string(device),
                                   name.empty() ? label : label + " - " + name, input, output});
        }
    }
    if (status < 0)
    {
        error = snd_strerror(status);
        return {};
    }

    std::sort(devices.begin(), devices.end(), [](const HardwareEndpoint& a, const HardwareEndpoint& b) {
        return a.id < b.id;
    });
    error.clear();
    return devices;
}

std::vector<DeviceInfo> scanAlsa(const Mode mode, std::string& error)
{
    const auto hardware = scanHardware(error);
    if (!error.empty())
        return {};
    std::vector<DeviceInfo> devices;
    if (mode == Mode::Shared)
    {
        DeviceInfo fallback = describe("default", "System Default", true, true);
        if (!fallback.inputChannels.empty() || !fallback.outputChannels.empty())
            devices.push_back(std::move(fallback));
    }
    for (const HardwareEndpoint& endpoint : hardware)
        devices.push_back(describe(endpoint.id, endpoint.name, endpoint.input, endpoint.output));

    bool haveInput = false, haveOutput = false;
    for (DeviceInfo& info : devices)
    {
        info.defaultInput = !haveInput && !info.inputChannels.empty();
        info.defaultOutput = !haveOutput && !info.outputChannels.empty();
        haveInput |= info.defaultInput;
        haveOutput |= info.defaultOutput;
    }
    error.clear();
    return devices;
}

std::string defaultAlsaConfiguration()
{
    snd_config_t* configuration = nullptr;
    if (snd_config_update_ref(&configuration) < 0)
        return {};
    snd_config_t* definition = nullptr;
    std::string result;
    if (snd_config_search_definition(configuration, "pcm", "default", &definition) >= 0)
    {
        snd_output_t* output = nullptr;
        if (snd_output_buffer_open(&output) >= 0)
        {
            if (snd_config_save(definition, output) >= 0)
            {
                char* buffer = nullptr;
                const std::size_t size = snd_output_buffer_string(output, &buffer);
                if (buffer)
                    result.assign(buffer, size);
            }
            snd_output_close(output);
        }
        snd_config_delete(definition);
    }
    snd_config_unref(configuration);
    return result;
}

struct Pcm {
    PcmHandle handle{nullptr, snd_pcm_close};
    snd_pcm_format_t format = SND_PCM_FORMAT_UNKNOWN;
    unsigned hardwareChannels = 0;
    unsigned sampleBytes = 0;
    unsigned period = 0;
    unsigned capacity = 0;
    std::vector<uint8_t> interleaved;
    std::vector<float> planar;

    bool configure(const std::string& id, bool capture, unsigned requestedChannels, unsigned& rate,
                   bool exactRate, unsigned& frames, bool exactFrames, std::string& error)
    {
        if (requestedChannels == 0)
            return true;

        int status = 0;
        handle = openPcm(id, capture, status);
        const auto failed = [&](const char* operation) {
            error = std::string("ALSA ") + operation + " for " + id + ": " + snd_strerror(status);
            return false;
        };
        if (!handle)
            return failed("open");

        snd_pcm_t* const pcm = handle.get();
        snd_pcm_hw_params_t* params;
        snd_pcm_hw_params_alloca(&params);
        if ((status = snd_pcm_hw_params_any(pcm, params)) < 0 ||
            (status = snd_pcm_hw_params_set_access(pcm, params, SND_PCM_ACCESS_RW_INTERLEAVED)) < 0 ||
            (status = snd_pcm_hw_params_set_channels_min(pcm, params, &requestedChannels)) < 0)
            return failed("configure access and channels");

        constexpr snd_pcm_format_t formats[] = {
            SND_PCM_FORMAT_S32, SND_PCM_FORMAT_S16, SND_PCM_FORMAT_S24, SND_PCM_FORMAT_S24_3LE, SND_PCM_FORMAT_FLOAT
        };
        for (const snd_pcm_format_t candidate : formats)
            if ((status = snd_pcm_hw_params_set_format(pcm, params, candidate)) >= 0)
            {
                format = candidate;
                break;
            }
        if (format == SND_PCM_FORMAT_UNKNOWN)
            return failed("select format");

        hardwareChannels = requestedChannels;
        if ((status = snd_pcm_hw_params_set_channels_near(pcm, params, &hardwareChannels)) < 0 ||
            hardwareChannels > maxChannels)
        {
            if (status >= 0)
                status = -EINVAL;
            return failed("select channel count");
        }

        const unsigned targetRate = rate;
        snd_pcm_uframes_t targetFrames = frames;
        snd_pcm_uframes_t actualFrames = targetFrames;
        unsigned periods = 3;
        if ((status = snd_pcm_hw_params_set_rate_near(pcm, params, &rate, nullptr)) < 0 ||
            (status = snd_pcm_hw_params_set_period_size_near(pcm, params, &actualFrames, nullptr)) < 0 ||
            (status = snd_pcm_hw_params_set_periods_near(pcm, params, &periods, nullptr)) < 0 ||
            (status = snd_pcm_hw_params(pcm, params)) < 0)
            return failed("configure PCM");

        snd_pcm_uframes_t buffer = 0;
        if ((status = snd_pcm_get_params(pcm, &buffer, &actualFrames)) < 0 ||
            (exactRate && targetRate != rate) || (exactFrames && targetFrames != actualFrames) ||
            actualFrames == 0 || actualFrames > maxFrames || buffer > std::numeric_limits<unsigned>::max())
        {
            if (status >= 0)
                status = -EINVAL;
            return failed("negotiate sample rate and buffer size");
        }

        period = frames = static_cast<unsigned>(actualFrames);
        capacity = static_cast<unsigned>(buffer);
        sampleBytes = static_cast<unsigned>(snd_pcm_format_physical_width(format)) / 8;
        snd_pcm_sw_params_t* software;
        snd_pcm_sw_params_alloca(&software);
        if ((status = snd_pcm_sw_params_current(pcm, software)) < 0 ||
            (status = snd_pcm_sw_params_set_avail_min(pcm, software, period)) < 0 ||
            (status = snd_pcm_sw_params_set_start_threshold(pcm, software, capture ? 1 : period)) < 0 ||
            (status = snd_pcm_sw_params_set_stop_threshold(pcm, software, buffer)) < 0 ||
            (status = snd_pcm_sw_params(pcm, software)) < 0)
            return failed("configure scheduling");

        interleaved.resize(static_cast<std::size_t>(period) * hardwareChannels * sampleBytes);
        return true;
    }

    float getSample(const uint8_t* const src) const noexcept
    {
        if (format == SND_PCM_FORMAT_FLOAT)
        {
            float value;
            std::memcpy(&value, src, sizeof(value));
            return value;
        }
        if (format == SND_PCM_FORMAT_S16)
        {
            int16_t value;
            std::memcpy(&value, src, sizeof(value));
            return value * (1.0f / 32768.0f);
        }
        if (format == SND_PCM_FORMAT_S32)
        {
            int32_t value;
            std::memcpy(&value, src, sizeof(value));
            return static_cast<float>(value * (1.0 / 2147483648.0));
        }
        int32_t value = 0;
        if (format == SND_PCM_FORMAT_S24)
            std::memcpy(&value, src, sizeof(value));
        else
            value = src[0] + (src[1] << 8) + (src[2] << 16);
        value &= 0xffffff;
        if (value >= 0x800000)
            value -= 0x1000000;
        return value * (1.0f / 8388608.0f);
    }

    void putSample(uint8_t* const dest, const float value) const noexcept
    {
        if (format == SND_PCM_FORMAT_FLOAT)
        {
            std::memcpy(dest, &value, sizeof(value));
            return;
        }
        const double scale = format == SND_PCM_FORMAT_S32 ? 2147483648.0
                           : format == SND_PCM_FORMAT_S16 ? 32768.0 : 8388608.0;
        const double sample = std::max(-scale, std::min(scale - 1.0, static_cast<double>(value) * scale));
        const int32_t word = static_cast<int32_t>(sample);
        if (format == SND_PCM_FORMAT_S16)
        {
            const int16_t shortWord = static_cast<int16_t>(word);
            std::memcpy(dest, &shortWord, sizeof(shortWord));
        }
        else if (format == SND_PCM_FORMAT_S24_3LE)
        {
            const uint32_t bits = static_cast<uint32_t>(word);
            for (unsigned byte = 0; byte < 3; ++byte)
                dest[byte] = static_cast<uint8_t>(bits >> (byte * 8));
        }
        else
            std::memcpy(dest, &word, sizeof(word));
    }
};

class AlsaStream final : public Stream {
public:
    explicit AlsaStream(Callback callback) : fCallback(callback) {}
    ~AlsaStream() override { stop(); }

    bool initialize(const StreamConfig& config, const std::string& input, const std::string& output,
                    std::string& error)
    {
        if (config.inputChannels > maxChannels || config.outputChannels > maxChannels ||
            config.bufferSize > maxFrames || config.sampleRate > std::numeric_limits<unsigned>::max() ||
            config.sampleRate != std::floor(config.sampleRate))
        {
            error = "ALSA stream configuration is out of range";
            return false;
        }
        unsigned rate = config.sampleRate == 0 ? 48000U : static_cast<unsigned>(config.sampleRate);
        unsigned frames = config.bufferSize == 0 ? 256U : config.bufferSize;
        if (!fPlayback.configure(output, false, config.outputChannels, rate, config.sampleRate != 0,
                                 frames, config.bufferSize != 0, error) ||
            !fCapture.configure(input, true, config.inputChannels, rate, config.sampleRate != 0 || fPlayback.handle,
                                frames, config.bufferSize != 0 || fPlayback.handle, error))
            return false;

        fInfo.inputChannels = config.inputChannels;
        fInfo.outputChannels = config.outputChannels;
        fInfo.sampleRate = rate;
        fInfo.bufferSize = frames;
        fInfo.inputLatency = fCapture.handle ? static_cast<double>(fCapture.period) / rate : 0.0;
        fInfo.outputLatency = fPlayback.handle ? static_cast<double>(fPlayback.period) / rate : 0.0;
        fCaptureDelay.store(fCapture.period, std::memory_order_relaxed);
        fPlaybackDelay.store(fPlayback.period, std::memory_order_relaxed);
        fCapture.planar.resize(static_cast<std::size_t>(frames) * config.inputChannels);
        fPlayback.planar.resize(static_cast<std::size_t>(frames) * config.outputChannels);
        for (unsigned channel = 0; channel < config.inputChannels; ++channel)
            fInput.push_back(fCapture.planar.data() + static_cast<std::size_t>(frames) * channel);
        for (unsigned channel = 0; channel < config.outputChannels; ++channel)
            fOutput.push_back(fPlayback.planar.data() + static_cast<std::size_t>(frames) * channel);
        error.clear();
        return true;
    }

    bool start(std::string& error) override
    {
        if (fRunning.load(std::memory_order_acquire))
        {
            error.clear();
            return true;
        }
        stop();
        int status = 0;
        if ((fPlayback.handle && (status = snd_pcm_prepare(fPlayback.handle.get())) < 0) ||
            (fCapture.handle && ((status = snd_pcm_prepare(fCapture.handle.get())) < 0 ||
                                 (status = snd_pcm_start(fCapture.handle.get())) < 0)))
        {
            error = std::string("ALSA start: ") + snd_strerror(status);
            return false;
        }

        fRunning.store(true, std::memory_order_release);
        try {
            fWorker = std::thread(&AlsaStream::run, this);
        } catch (const std::system_error& e) {
            stop();
            error = e.what();
            return false;
        }
        error.clear();
        return true;
    }

    void stop() noexcept override
    {
        fRunning.store(false, std::memory_order_release);
        if (fWorker.joinable())
            fWorker.join();
        if (fCapture.handle)
            snd_pcm_drop(fCapture.handle.get());
        if (fPlayback.handle)
            snd_pcm_drop(fPlayback.handle.get());
    }

    StreamInfo info() const noexcept override
    {
        StreamInfo info = fInfo;
        if (fCapture.handle)
            info.inputLatency = static_cast<double>(fCaptureDelay.load(std::memory_order_relaxed)) / info.sampleRate;
        if (fPlayback.handle)
            info.outputLatency = static_cast<double>(fPlaybackDelay.load(std::memory_order_relaxed)) / info.sampleRate;
        return info;
    }

    uint64_t xruns() const noexcept override { return fXruns.load(std::memory_order_relaxed); }

private:
    bool transfer(Pcm& pcm, const bool capture) noexcept
    {
        snd_pcm_t* const handle = pcm.handle.get();
        const auto bytesPerFrame = pcm.hardwareChannels * pcm.sampleBytes;
        unsigned offset = 0;
        while (offset < pcm.period && fRunning.load(std::memory_order_acquire))
        {
            uint8_t* const buffer = pcm.interleaved.data() + static_cast<std::size_t>(offset) * bytesPerFrame;
            snd_pcm_sframes_t amount = capture ? snd_pcm_readi(handle, buffer, pcm.period - offset)
                                               : snd_pcm_writei(handle, buffer, pcm.period - offset);
            if (amount == -EAGAIN || amount == 0)
                amount = snd_pcm_wait(handle, 20);
            else if (amount > 0)
            {
                offset += static_cast<unsigned>(amount);
                continue;
            }

            if (amount >= 0 || amount == -EAGAIN || amount == -EINTR)
                continue;
            fXruns.fetch_add(1, std::memory_order_relaxed);
            if ((amount != -EPIPE && amount != -ESTRPIPE) || snd_pcm_prepare(handle) < 0 ||
                (capture && snd_pcm_start(handle) < 0))
                return false;
            offset = 0;
        }
        return offset == pcm.period;
    }

    static void updateDelay(Pcm& pcm, std::atomic<unsigned>& delay) noexcept
    {
        snd_pcm_sframes_t frames = 0;
        if (snd_pcm_delay(pcm.handle.get(), &frames) >= 0 && frames >= 0)
            delay.store(static_cast<unsigned>(std::min<snd_pcm_sframes_t>(frames, pcm.capacity)),
                        std::memory_order_relaxed);
    }

    void run() noexcept
    {
        sched_param priority{};
        priority.sched_priority = sched_get_priority_min(SCHED_FIFO);
        pthread_setschedparam(pthread_self(), SCHED_FIFO, &priority);

        uint64_t position = 0;
        const unsigned frames = fInfo.bufferSize;
        fCaptureDelay.store(fCapture.period, std::memory_order_relaxed);
        fPlaybackDelay.store(fPlayback.period, std::memory_order_relaxed);
        while (fRunning.load(std::memory_order_acquire))
        {
            if (fCapture.handle)
            {
                if (!transfer(fCapture, true))
                    break;
                for (unsigned sample = 0; sample < frames; ++sample)
                {
                    const uint8_t* const row = fCapture.interleaved.data() +
                        static_cast<std::size_t>(sample) * fCapture.hardwareChannels * fCapture.sampleBytes;
                    for (unsigned channel = 0; channel < fInfo.inputChannels; ++channel)
                        fCapture.planar[static_cast<std::size_t>(channel) * frames + sample] =
                            fCapture.getSample(row + channel * fCapture.sampleBytes);
                }
                updateDelay(fCapture, fCaptureDelay);
            }
            if (!fRunning.load(std::memory_order_acquire))
                break;

            std::fill(fPlayback.planar.begin(), fPlayback.planar.end(), 0.0f);
            const auto now = std::chrono::steady_clock::now().time_since_epoch();
            const CallbackTime time{static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count()),
                                    position};
            fCallback.process(fCallback.userData, fInput.empty() ? nullptr : fInput.data(),
                              fOutput.empty() ? nullptr : fOutput.data(), frames, time);
            position += frames;

            if (fPlayback.handle)
            {
                std::fill(fPlayback.interleaved.begin(), fPlayback.interleaved.end(), 0);
                for (unsigned sample = 0; sample < frames; ++sample)
                {
                    uint8_t* const row = fPlayback.interleaved.data() +
                        static_cast<std::size_t>(sample) * fPlayback.hardwareChannels * fPlayback.sampleBytes;
                    for (unsigned channel = 0; channel < fInfo.outputChannels; ++channel)
                        fPlayback.putSample(row + channel * fPlayback.sampleBytes, fOutput[channel][sample]);
                }
                if (!transfer(fPlayback, false))
                    break;
                updateDelay(fPlayback, fPlaybackDelay);
            }
        }
        fRunning.store(false, std::memory_order_release);
    }

    Callback fCallback;
    Pcm fCapture, fPlayback;
    StreamInfo fInfo;
    std::vector<const float*> fInput;
    std::vector<float*> fOutput;
    std::atomic<unsigned> fCaptureDelay{0}, fPlaybackDelay{0};
    std::atomic<uint64_t> fXruns{0};
    std::atomic<bool> fRunning{false};
    std::thread fWorker;
};

class AlsaDeviceType final : public DeviceType {
public:
    std::vector<DeviceInfo> devices(const Mode mode, std::string& error) override
    {
        return scanAlsa(mode, error);
    }

    bool pollDeviceChanges(std::string& error) override
    {
        // Opening an exclusive PCM can make its capability query fail while the
        // physical device is still present. Poll the control devices instead.
        const auto current = scanHardware(error);
        if (!error.empty())
            return false;
        std::vector<std::string> snapshot;
        snapshot.push_back(defaultAlsaConfiguration());
        for (const HardwareEndpoint& endpoint : current)
            snapshot.push_back(endpoint.id + '\n' + endpoint.name + '\n'
                               + std::to_string(endpoint.input) + std::to_string(endpoint.output));
        const bool changed = fHaveSnapshot && snapshot != fSnapshot;
        fSnapshot.swap(snapshot);
        fHaveSnapshot = true;
        return changed;
    }

protected:
    std::unique_ptr<Stream> openStream(const StreamConfig& config, const Callback callback,
                                       std::string& error) override
    {
        std::string input = config.inputDevice;
        std::string output = config.outputDevice;
        if ((config.inputChannels != 0 && input.empty()) || (config.outputChannels != 0 && output.empty()))
        {
            for (const DeviceInfo& info : scanAlsa(config.mode, error))
            {
                if (input.empty() && info.defaultInput)
                    input = info.id;
                if (output.empty() && info.defaultOutput)
                    output = info.id;
            }
            if (!error.empty())
                return nullptr;
            if ((config.inputChannels && input.empty()) || (config.outputChannels && output.empty()))
            {
                error = "ALSA has no default PCM for the requested direction";
                return nullptr;
            }
        }
        if (config.mode == Mode::Exclusive &&
            ((config.inputChannels && input.compare(0, 3, "hw:") != 0) ||
             (config.outputChannels && output.compare(0, 3, "hw:") != 0)))
        {
            error = "ALSA exclusive mode requires a hardware PCM";
            return nullptr;
        }
        std::unique_ptr<AlsaStream> stream(new AlsaStream(callback));
        if (!stream->initialize(config, input, output, error))
            return nullptr;
        return std::unique_ptr<Stream>(stream.release());
    }

private:
    bool fHaveSnapshot = false;
    std::vector<std::string> fSnapshot;
};

} // namespace

std::unique_ptr<DeviceType> createAlsa(std::string& error)
{
    error.clear();
    return std::unique_ptr<DeviceType>(new AlsaDeviceType);
}

} // namespace detail
} // namespace Audio
END_NAMESPACE_DAF
