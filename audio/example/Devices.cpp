// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC
#include "audio/AudioDevice.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <thread>

namespace Audio = DAF_NAMESPACE::Audio;

namespace {

struct Tone {
    uint32_t channels = 0;
    double phase = 0.0;
    double step = 0.0;
};

void renderTone(void* const data, const float* const*, float* const* const output,
                const uint32_t frames, const Audio::CallbackTime&)
{
    auto& tone = *static_cast<Tone*>(data);
    const double cycle = 6.283185307179586;
    for (uint32_t frame = 0; frame < frames; ++frame)
    {
        const float sample = 0.075f * static_cast<float>(std::sin(tone.phase));
        for (uint32_t channel = 0; channel < tone.channels; ++channel)
            output[channel][frame] = sample;
        tone.phase += tone.step;
        if (tone.phase >= cycle)
            tone.phase -= cycle;
    }
}

void listDevices()
{
    for (const Audio::Backend backend : Audio::DeviceType::availableBackends())
    {
        std::string error;
        const auto type = Audio::DeviceType::create(backend, error);
        const auto devices = type ? type->devices(Audio::Mode::Shared, error) : std::vector<Audio::DeviceInfo>();
        std::cout << Audio::backendName(backend) << '\n';
        for (const auto& device : devices)
            std::cout << "  " << device.id << "  " << device.name << "  "
                      << device.inputChannels.size() << " in / " << device.outputChannels.size() << " out\n";
        if (!error.empty())
            std::cerr << "  " << error << '\n';
    }
}

int play(const std::string& backendName, const std::string& deviceId)
{
    std::string error;
    for (const Audio::Backend backend : Audio::DeviceType::availableBackends())
    {
        if (backendName != Audio::backendName(backend))
            continue;

        const auto type = Audio::DeviceType::create(backend, error);
        if (!type)
            break;
        const auto devices = type->devices(Audio::Mode::Shared, error);
        const auto selected = std::find_if(devices.begin(), devices.end(), [&](const Audio::DeviceInfo& device) {
            return !device.outputChannels.empty() && (deviceId.empty() ? device.defaultOutput : device.id == deviceId);
        });
        if (selected == devices.end())
        {
            if (error.empty())
                error = "Output device unavailable";
            break;
        }

        Tone tone;
        Audio::StreamConfig config;
        config.outputDevice = selected->id;
        config.outputChannels = static_cast<uint32_t>(std::min<size_t>(2, selected->outputChannels.size()));
        auto stream = type->open(config, {renderTone, &tone}, error);
        if (!stream)
            break;
        const Audio::StreamInfo info = stream->info();
        tone.channels = info.outputChannels;
        tone.step = 6.283185307179586 * 440.0 / info.sampleRate;
        if (!stream->start(error))
            break;
        std::this_thread::sleep_for(std::chrono::seconds(1));
        stream->stop();
        std::cout << info.sampleRate << " Hz, " << info.bufferSize << " frames, " << stream->xruns() << " xruns\n";
        return 0;
    }
    std::cerr << (error.empty() ? "Unknown backend" : error) << '\n';
    return 1;
}

} // namespace

int main(const int argc, char* argv[])
{
    if (argc == 1)
    {
        listDevices();
        return 0;
    }
    if ((argc == 3 || argc == 4) && std::string(argv[1]) == "--tone")
        return play(argv[2], argc == 4 ? argv[3] : "");
    std::cerr << "Usage: daf-audio-devices [--tone BACKEND [DEVICE_ID]]\n";
    return 1;
}
