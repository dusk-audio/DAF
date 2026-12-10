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
constexpr unsigned standardRates[] = {
    48000, 44100, 96000, 88200, 192000, 176400, 32000, 22050, 16000, 8000, 352800, 384000
};
constexpr unsigned standardPeriods[] = {256, 128, 512, 64, 1024, 32, 2048, 4096, 8192};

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

    for (const unsigned rate : standardRates)
        if (snd_pcm_hw_params_test_rate(pcm.get(), params, rate, 0) >= 0)
            result.rates.push_back(rate);
    std::sort(result.rates.begin(), result.rates.end());

    snd_pcm_uframes_t minimum = 0, maximum = 0;
    snd_pcm_hw_params_get_period_size_min(params, &minimum, nullptr);
    snd_pcm_hw_params_get_period_size_max(params, &maximum, nullptr);
    result.minimum = static_cast<uint32_t>(std::min<snd_pcm_uframes_t>(minimum, maxFrames));
    result.maximum = static_cast<uint32_t>(std::min<snd_pcm_uframes_t>(maximum, maxFrames));
    for (const unsigned frames : standardPeriods)
        if (snd_pcm_hw_params_test_period_size(pcm.get(), params, frames, 0) >= 0)
            result.sizes.push_back(frames);
    std::sort(result.sizes.begin(), result.sizes.end());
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
        const bool eligible = mode == Mode::Exclusive || info.id == "default";
        info.defaultInput = eligible && !haveInput && !info.inputChannels.empty();
        info.defaultOutput = eligible && !haveOutput && !info.outputChannels.empty();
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
    bool captureTimestamp = false;
    std::vector<uint8_t> interleaved;
    std::vector<float> planar;

    static bool fail(const char* operation, const std::string& id, const int status, std::string& error)
    {
        error = std::string("ALSA ") + operation + " for " + id + ": " + snd_strerror(status);
        return false;
    }

    bool prepareConfig(const std::string& id, bool capture, unsigned requestedChannels,
                       snd_pcm_hw_params_t* params, std::string& error)
    {
        if (requestedChannels == 0)
            return true;

        int status = 0;
        handle = openPcm(id, capture, status);
        if (!handle)
            return fail("open", id, status, error);

        snd_pcm_t* const pcm = handle.get();
        if ((status = snd_pcm_hw_params_any(pcm, params)) < 0 ||
            (status = snd_pcm_hw_params_set_access(pcm, params, SND_PCM_ACCESS_RW_INTERLEAVED)) < 0 ||
            (status = snd_pcm_hw_params_set_channels_min(pcm, params, &requestedChannels)) < 0)
            return fail("configure access and channels", id, status, error);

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
            return fail("select format", id, status, error);

        hardwareChannels = requestedChannels;
        if ((status = snd_pcm_hw_params_set_channels_near(pcm, params, &hardwareChannels)) < 0 ||
            hardwareChannels > maxChannels)
            return fail("select channel count", id, status < 0 ? status : -EINVAL, error);
        return true;
    }

    bool choose(const snd_pcm_hw_params_t* base, snd_pcm_hw_params_t* params,
                const unsigned rate, const unsigned frames) const
    {
        if (!handle)
            return true;
        snd_pcm_hw_params_copy(params, base);
        unsigned periods = 3;
        return snd_pcm_hw_params_set_rate(handle.get(), params, rate, 0) >= 0 &&
               snd_pcm_hw_params_set_period_size(handle.get(), params, frames, 0) >= 0 &&
               snd_pcm_hw_params_set_periods_near(handle.get(), params, &periods, nullptr) >= 0;
    }

    bool commit(const std::string& id, bool capture, snd_pcm_hw_params_t* params,
                const unsigned rate, const unsigned frames, std::string& error)
    {
        if (!handle)
            return true;
        snd_pcm_t* const pcm = handle.get();
        int status = snd_pcm_hw_params(pcm, params);
        if (status < 0)
            return fail("configure PCM", id, status, error);
        snd_pcm_uframes_t buffer = 0, actualFrames = 0;
        unsigned actualRate = 0;
        if ((status = snd_pcm_get_params(pcm, &buffer, &actualFrames)) < 0 ||
            (status = snd_pcm_hw_params_get_rate(params, &actualRate, nullptr)) < 0 ||
            actualRate != rate || actualFrames != frames || buffer > std::numeric_limits<unsigned>::max())
            return fail("negotiate sample rate and buffer size", id, status < 0 ? status : -EINVAL, error);

        period = frames;
        capacity = static_cast<unsigned>(buffer);
        sampleBytes = static_cast<unsigned>(snd_pcm_format_physical_width(format)) / 8;
        snd_pcm_sw_params_t* software;
        snd_pcm_sw_params_alloca(&software);
        if ((status = snd_pcm_sw_params_current(pcm, software)) < 0 ||
            (status = snd_pcm_sw_params_set_avail_min(pcm, software, period)) < 0 ||
            (status = snd_pcm_sw_params_set_start_threshold(pcm, software, capture ? 1 : period)) < 0 ||
            (status = snd_pcm_sw_params_set_stop_threshold(pcm, software, buffer)) < 0)
            return fail("configure scheduling", id, status, error);

        if (capture && snd_pcm_sw_params_set_tstamp_type(pcm, software, SND_PCM_TSTAMP_TYPE_MONOTONIC) >= 0 &&
            snd_pcm_sw_params_set_tstamp_mode(pcm, software, SND_PCM_TSTAMP_ENABLE) >= 0 &&
            snd_pcm_sw_params(pcm, software) >= 0)
            captureTimestamp = true;
        else
        {
            snd_pcm_sw_params_set_tstamp_mode(pcm, software, SND_PCM_TSTAMP_NONE);
            if ((status = snd_pcm_sw_params(pcm, software)) < 0)
                return fail("configure scheduling", id, status, error);
        }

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

void appendChoice(std::vector<unsigned>& values, const unsigned choice)
{
    if (choice && std::find(values.begin(), values.end(), choice) == values.end())
        values.push_back(choice);
}

void appendRateChoices(std::vector<unsigned>& rates, const Pcm& device,
                       const snd_pcm_hw_params_t* base, const unsigned frames)
{
    if (!device.handle)
        return;
    snd_pcm_hw_params_t* trial;
    snd_pcm_hw_params_alloca(&trial);
    snd_pcm_hw_params_copy(trial, base);
    if (frames && snd_pcm_hw_params_set_period_size(device.handle.get(), trial, frames, 0) < 0)
        return;
    unsigned choice = 48000;
    if (snd_pcm_hw_params_set_rate_near(device.handle.get(), trial, &choice, nullptr) >= 0)
        appendChoice(rates, choice);
}

void appendPeriodChoices(std::vector<unsigned>& periods, const Pcm& device,
                         const snd_pcm_hw_params_t* base, const unsigned rate)
{
    if (!device.handle)
        return;
    snd_pcm_hw_params_t* trial;
    snd_pcm_hw_params_alloca(&trial);
    snd_pcm_hw_params_copy(trial, base);
    if (snd_pcm_hw_params_set_rate(device.handle.get(), trial, rate, 0) < 0)
        return;
    snd_pcm_uframes_t choice = 256;
    if (snd_pcm_hw_params_set_period_size_near(device.handle.get(), trial, &choice, nullptr) >= 0 &&
        choice <= maxFrames)
        appendChoice(periods, static_cast<unsigned>(choice));
}

template<class Value, class Accept>
bool findCommonSetting(const Pcm& input, const snd_pcm_hw_params_t* inBase,
                       const Pcm& output, const snd_pcm_hw_params_t* outBase,
                       const unsigned preferred, const unsigned maximum,
                       int (*setMin)(snd_pcm_t*, snd_pcm_hw_params_t*, Value*, int*),
                       int (*setFirst)(snd_pcm_t*, snd_pcm_hw_params_t*, Value*, int*),
                       Accept accept)
{
    snd_pcm_hw_params_t* trial;
    snd_pcm_hw_params_alloca(&trial);
    const auto next = [&](const Pcm& device, const snd_pcm_hw_params_t* base,
                          const unsigned lower, const unsigned upper) -> unsigned {
        snd_pcm_hw_params_copy(trial, base);
        Value candidate = lower;
        int direction = 0;
        if (setMin(device.handle.get(), trial, &candidate, &direction) < 0 ||
            setFirst(device.handle.get(), trial, &candidate, &direction) < 0 ||
            candidate < lower || candidate > upper || (candidate == upper && direction > 0))
            return 0;
        return static_cast<unsigned>(candidate) + (direction > 0 ? 1U : 0U);
    };

    // A different minimum rules out every setting below the larger minimum.
    // Advance directly to that value, even if either PCM skips many integers.
    const auto search = [&](unsigned lower, const unsigned upper) {
        while (lower <= upper)
        {
            const unsigned in = next(input, inBase, lower, upper);
            const unsigned out = next(output, outBase, lower, upper);
            if (!in || !out)
                return false;
            if (in != out)
            {
                lower = std::max(in, out);
                continue;
            }
            if (accept(in))
                return true;
            if (in == upper)
                return false;
            lower = in + 1;
        }
        return false;
    };
    return search(preferred, maximum) || search(1, preferred - 1);
}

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
        snd_pcm_hw_params_t *inBase, *outBase, *inParams, *outParams;
        snd_pcm_hw_params_alloca(&inBase);
        snd_pcm_hw_params_alloca(&outBase);
        snd_pcm_hw_params_alloca(&inParams);
        snd_pcm_hw_params_alloca(&outParams);
        if (!fPlayback.prepareConfig(output, false, config.outputChannels, outBase, error) ||
            !fCapture.prepareConfig(input, true, config.inputChannels, inBase, error))
            return false;

        const auto tryFormat = [&](const unsigned candidateRate, const unsigned candidateFrames) {
            if (!fPlayback.choose(outBase, outParams, candidateRate, candidateFrames) ||
                !fCapture.choose(inBase, inParams, candidateRate, candidateFrames))
                return false;
            rate = candidateRate;
            frames = candidateFrames;
            return true;
        };

        std::vector<unsigned> rates{rate};
        if (!config.sampleRate)
        {
            appendRateChoices(rates, fPlayback, outBase, config.bufferSize);
            appendRateChoices(rates, fCapture, inBase, config.bufferSize);
            for (const auto candidate : standardRates)
                appendChoice(rates, candidate);
        }
        bool selected = false;
        for (const unsigned candidateRate : rates)
        {
            std::vector<unsigned> periods{frames};
            if (!config.bufferSize)
            {
                appendPeriodChoices(periods, fPlayback, outBase, candidateRate);
                appendPeriodChoices(periods, fCapture, inBase, candidateRate);
                for (const auto candidate : standardPeriods)
                    appendChoice(periods, candidate);
            }
            for (const unsigned candidateFrames : periods)
                if (tryFormat(candidateRate, candidateFrames))
                {
                    selected = true;
                    break;
                }
            if (selected)
                break;
        }

        if (!selected && fCapture.handle && fPlayback.handle)
        {
            if (!config.bufferSize)
            {
                snd_pcm_hw_params_t *inFixed, *outFixed;
                snd_pcm_hw_params_alloca(&inFixed);
                snd_pcm_hw_params_alloca(&outFixed);
                const auto constrainRate = [](const Pcm& device, const snd_pcm_hw_params_t* base,
                                              snd_pcm_hw_params_t* fixed, const unsigned candidateRate) {
                    snd_pcm_hw_params_copy(fixed, base);
                    return snd_pcm_hw_params_set_rate(device.handle.get(), fixed, candidateRate, 0) >= 0 &&
                           snd_pcm_hw_params_set_period_size_integer(device.handle.get(), fixed) >= 0;
                };
                for (const unsigned candidateRate : rates)
                {
                    if (!constrainRate(fCapture, inBase, inFixed, candidateRate) ||
                        !constrainRate(fPlayback, outBase, outFixed, candidateRate))
                        continue;
                    const auto tryPeriod = [&](const unsigned period) { return tryFormat(candidateRate, period); };
                    if ((selected = findCommonSetting(fCapture, inFixed, fPlayback, outFixed, 256, maxFrames,
                                                      snd_pcm_hw_params_set_period_size_min,
                                                      snd_pcm_hw_params_set_period_size_first, tryPeriod)))
                        break;
                }
            }
            if (!selected && !config.sampleRate)
            {
                snd_pcm_hw_params_t *inAtPeriod, *outAtPeriod;
                snd_pcm_hw_params_alloca(&inAtPeriod);
                snd_pcm_hw_params_alloca(&outAtPeriod);
                const auto searchRates = [&](const unsigned period) {
                    snd_pcm_hw_params_copy(inAtPeriod, inBase);
                    snd_pcm_hw_params_copy(outAtPeriod, outBase);
                    if (snd_pcm_hw_params_set_period_size(fCapture.handle.get(), inAtPeriod, period, 0) < 0 ||
                        snd_pcm_hw_params_set_period_size(fPlayback.handle.get(), outAtPeriod, period, 0) < 0)
                        return false;
                    const auto tryRate = [&](const unsigned candidateRate) { return tryFormat(candidateRate, period); };
                    return findCommonSetting(fCapture, inAtPeriod, fPlayback, outAtPeriod,
                                             48000, std::numeric_limits<unsigned>::max(),
                                             snd_pcm_hw_params_set_rate_min, snd_pcm_hw_params_set_rate_first, tryRate);
                };
                if (config.bufferSize)
                    selected = searchRates(frames);
                else
                {
                    // Avoid searching the rate range of a period one PCM cannot use.
                    snd_pcm_hw_params_t *inPeriods, *outPeriods;
                    snd_pcm_hw_params_alloca(&inPeriods);
                    snd_pcm_hw_params_alloca(&outPeriods);
                    snd_pcm_hw_params_copy(inPeriods, inBase);
                    snd_pcm_hw_params_copy(outPeriods, outBase);
                    selected = snd_pcm_hw_params_set_period_size_integer(fCapture.handle.get(), inPeriods) >= 0 &&
                               snd_pcm_hw_params_set_period_size_integer(fPlayback.handle.get(), outPeriods) >= 0 &&
                               findCommonSetting(fCapture, inPeriods, fPlayback, outPeriods, 256, maxFrames,
                                                 snd_pcm_hw_params_set_period_size_min,
                                                 snd_pcm_hw_params_set_period_size_first, searchRates);
                }
            }
        }

        if (!selected)
        {
            error = "ALSA PCMs do not share a supported rate and buffer size for the requested configuration";
            return false;
        }
        if (!fPlayback.commit(output, false, outParams, rate, frames, error) ||
            !fCapture.commit(input, true, inParams, rate, frames, error))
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
        if (needsRestart())
        {
            error = "ALSA stream stopped after a device failure and must be reopened";
            return false;
        }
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
    bool needsRestart() const noexcept override { return fNeedsRestart.load(std::memory_order_acquire); }

private:
    bool transfer(Pcm& pcm, const bool capture, uint64_t& blockTime) noexcept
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
                if (capture && !offset)
                    blockTime = captureStartTime(static_cast<unsigned>(amount));
                offset += static_cast<unsigned>(amount);
                continue;
            }

            if (amount >= 0 || amount == -EAGAIN || amount == -EINTR)
                continue;
            if (!fRunning.load(std::memory_order_acquire))
                return false;
            fXruns.fetch_add(1, std::memory_order_relaxed);

            const bool suspended = amount == -ESTRPIPE;
            if (suspended)
            {
                int status = -EAGAIN;
                while (status == -EAGAIN && fRunning.load(std::memory_order_acquire))
                {
                    status = snd_pcm_resume(handle);
                    if (status == -EAGAIN)
                        std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                if (!fRunning.load(std::memory_order_acquire))
                    return false;
                if (status >= 0 && snd_pcm_state(handle) != SND_PCM_STATE_SUSPENDED)
                    continue; // Resume preserves the device buffer and this block's offset.
            }

            if ((amount != -EPIPE && !suspended) || snd_pcm_prepare(handle) < 0 ||
                (capture && snd_pcm_start(handle) < 0))
            {
                if (fRunning.load(std::memory_order_acquire))
                    fNeedsRestart.store(true, std::memory_order_release);
                return false;
            }
            // After suspend + prepare the queued playback prefix was discarded.
            // A capture prepare always invalidates an incomplete read.
            if (capture || suspended)
                offset = 0;
            if (capture)
                blockTime = 0;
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

    static uint64_t monotonicNow() noexcept
    {
        const auto now = std::chrono::steady_clock::now().time_since_epoch();
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
    }

    uint64_t captureStartTime(const unsigned framesRead) noexcept
    {
        snd_htimestamp_t timestamp{};
        snd_pcm_uframes_t pending = 0;
        uint64_t now;
        if (fCapture.captureTimestamp && snd_pcm_htimestamp(fCapture.handle.get(), &pending, &timestamp) >= 0 &&
            (timestamp.tv_sec > 0 || timestamp.tv_nsec > 0))
        {
            now = static_cast<uint64_t>(timestamp.tv_sec) * 1000000000U + static_cast<uint64_t>(timestamp.tv_nsec);
            pending = std::min<snd_pcm_uframes_t>(pending, fCapture.capacity);
        }
        else
        {
            now = monotonicNow();
            pending = 0;
        }
        // Timestamp and unread count describe the same capture head position.
        const uint64_t age = (static_cast<uint64_t>(pending) + framesRead) * 1000000000U /
                             static_cast<unsigned>(fInfo.sampleRate);
        return now > age ? now - age : 0;
    }

    void run() noexcept
    {
        sched_param priority{};
        priority.sched_priority = sched_get_priority_min(SCHED_FIFO);
        pthread_setschedparam(pthread_self(), SCHED_FIFO, &priority);

        uint64_t position = 0;
        uint64_t previousTime = 0;
        const unsigned frames = fInfo.bufferSize;
        fCaptureDelay.store(fCapture.period, std::memory_order_relaxed);
        fPlaybackDelay.store(fPlayback.period, std::memory_order_relaxed);
        while (fRunning.load(std::memory_order_acquire))
        {
            uint64_t blockTime = 0;
            if (fCapture.handle)
            {
                if (!transfer(fCapture, true, blockTime))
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
            previousTime = std::max(previousTime, fCapture.handle ? blockTime : monotonicNow());
            const CallbackTime time{previousTime, position};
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
                if (!transfer(fPlayback, false, blockTime))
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
    std::atomic<bool> fNeedsRestart{false};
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
        if (config.mode == Mode::Shared)
        {
            if (input.empty())
                input = "default";
            if (output.empty())
                output = "default";
        }
        else if ((config.inputChannels != 0 && input.empty()) || (config.outputChannels != 0 && output.empty()))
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
