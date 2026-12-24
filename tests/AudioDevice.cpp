// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC
#include "audio/AudioDevice.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <iostream>
#include <limits>
#include <thread>

namespace Audio = DAF_NAMESPACE::Audio;

namespace {

int fail(const std::string& message)
{
    std::cerr << message << '\n';
    return 1;
}

struct Probe {
    uint32_t inputs = 0;
    uint32_t outputs = 0;
    uint32_t expectedFrames = 0;
    uint64_t checkInputAfter = 0;
    unsigned silentBlocks = 0;
    bool forceOverrun = false;
    bool valid = true;
    uint64_t previousHostTime = 0;
    uint64_t nextFrame = 0;
    std::atomic<unsigned> callbacks{0};

    static void process(void* const data, const float* const* const input, float* const* const output,
                        const uint32_t frames, const Audio::CallbackTime& time)
    {
        auto& probe = *static_cast<Probe*>(data);
        const unsigned count = probe.callbacks.load(std::memory_order_relaxed);
        if (probe.forceOverrun && !count)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));

        probe.valid = probe.valid && frames > 0 && time.hostTimeNs >= probe.previousHostTime &&
                      time.samplePosition >= probe.nextFrame && (input != nullptr) == (probe.inputs > 0) &&
                      (output != nullptr) == (probe.outputs > 0);
        if (probe.expectedFrames)
        {
            probe.valid = probe.valid && frames == probe.expectedFrames && time.samplePosition == probe.nextFrame;
            if (input != nullptr)
                for (uint32_t channel = 0; channel < probe.inputs; ++channel)
                    probe.valid = probe.valid && std::all_of(input[channel], input[channel] + frames,
                                                             [](float sample) { return sample == 0.0f; });
        }
        if (probe.checkInputAfter && time.samplePosition >= probe.checkInputAfter && input)
        {
            bool silent = true;
            for (uint32_t channel = 0; channel < probe.inputs && silent; ++channel)
                silent = std::all_of(input[channel], input[channel] + frames,
                                     [](float sample) { return sample == 0.0f; });
            if (silent)
                ++probe.silentBlocks;
        }
        if (output != nullptr)
            for (uint32_t channel = 0; channel < probe.outputs; ++channel)
                std::fill_n(output[channel], frames, 0.0f);

        probe.previousHostTime = time.hostTimeNs;
        probe.nextFrame = time.samplePosition + frames;
        probe.callbacks.store(count + 1, std::memory_order_release);
    }

    bool wait() const
    {
        const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(4);
        while (callbacks.load(std::memory_order_acquire) < 3)
        {
            if (std::chrono::steady_clock::now() >= limit)
                return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return true;
    }

    void reset()
    {
        valid = true;
        silentBlocks = 0;
        previousHostTime = nextFrame = 0;
        callbacks.store(0, std::memory_order_relaxed);
    }
};

int dummy()
{
    std::string error;
    const auto compiled = Audio::DeviceType::availableBackends();
    if (std::find(compiled.begin(), compiled.end(), Audio::Backend::Dummy) == compiled.end())
        return fail("Dummy backend was missing from the compiled list");
    auto backend = Audio::DeviceType::create(Audio::Backend::Dummy, error);
    if (!backend)
        return fail(error);

    const auto devices = backend->devices(Audio::Mode::Shared, error);
    if (!error.empty() || devices.size() != 1 || !devices[0].defaultInput || !devices[0].defaultOutput ||
        devices[0].id.empty() || devices[0].inputChannels.size() != 2 || devices[0].outputChannels.size() != 2 ||
        devices[0].sampleRates.empty() || devices[0].bufferSizes.empty() || backend->pollDeviceChanges(error) ||
        !error.empty())
        return fail("Unexpected dummy device enumeration or change notice");

    Audio::StreamConfig invalid;
    Probe probe;
    const Audio::Callback callback{Probe::process, &probe};
    if (backend->open(invalid, {}, error) || error.empty())
        return fail("A stream opened without a callback");
    invalid.outputChannels = 0;
    if (backend->open(invalid, callback, error) || error.empty())
        return fail("A stream opened without a direction");
    invalid.outputChannels = 1;
    invalid.sampleRate = std::numeric_limits<double>::quiet_NaN();
    if (backend->open(invalid, callback, error) || error.empty())
        return fail("A stream accepted a non-finite sample rate");
    invalid.sampleRate = 0.0;
    invalid.outputDevice = "unknown";
    if (backend->open(invalid, callback, error) || error.empty())
        return fail("A stream opened an unknown device ID");
    invalid.outputDevice.clear();
    invalid.bufferSize = 17;
    if (backend->open(invalid, callback, error) || error.empty())
        return fail("A stream accepted an unavailable buffer size");

    Audio::StreamConfig config;
    config.inputChannels = 2;
    config.outputChannels = 2;
    config.inputDevice = config.outputDevice = devices[0].id;
    config.sampleRate = 48000.0;
    config.bufferSize = 128;
    auto stream = backend->open(config, callback, error);
    if (!stream)
        return fail(error);
    const Audio::StreamInfo info = stream->info();
    if (info.sampleRate != config.sampleRate || info.bufferSize != config.bufferSize ||
        info.inputChannels != config.inputChannels || info.outputChannels != config.outputChannels ||
        info.inputLatency <= 0 || info.outputLatency <= 0)
        return fail("Dummy stream negotiated incorrect settings");

    probe.inputs = info.inputChannels;
    probe.outputs = info.outputChannels;
    probe.expectedFrames = info.bufferSize;
    probe.forceOverrun = true;
    backend.reset(); // The device type is independent of the open stream.
    if (!stream->start(error) || !stream->start(error) || !probe.wait())
        return fail("Dummy stream failed to start: " + error);
    stream->stop();
    stream->stop();
    if (!probe.valid || stream->xruns() == 0)
        return fail("Dummy callback buffers or timing were wrong, or the overrun was missed");
    const unsigned stoppedCalls = probe.callbacks.load();
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    if (probe.callbacks.load() != stoppedCalls)
        return fail("Dummy callback continued after stop");

    probe.reset();
    probe.forceOverrun = false;
    if (!stream->start(error) || !probe.wait())
        return fail("Dummy stream failed to restart: " + error);
    stream.reset(); // Destruction must wait for the callback to finish too.
    if (!probe.valid)
        return fail("Dummy callback timeline did not restart at sample zero");
    std::cout << "Dummy device enumeration, negotiation, restart and callback quiescence passed\n";
    return 0;
}

int nativeAudio(const std::string& name, const Audio::Mode mode, const bool duplex, const bool soak)
{
    std::string error;
    for (const auto type : Audio::DeviceType::availableBackends())
    {
        if (name != Audio::backendName(type))
            continue;
        const auto backend = Audio::DeviceType::create(type, error);
        if (!backend)
            return fail(error);
        const auto devices = backend->devices(mode, error);
        if (!error.empty())
            return fail(error);
        const auto selected = std::find_if(devices.begin(), devices.end(), [](const Audio::DeviceInfo& device) {
            return device.defaultOutput;
        });
        if (selected == devices.end())
        {
            std::cout << "No default render endpoint for " << name << '\n';
            return 77;
        }
        if (selected->outputChannels.empty())
            return fail("Could not determine the default render endpoint's channels for " + name);
        if (selected->bufferSizeHintsAreEstimates && !selected->bufferSizes.empty())
            return fail("The default render endpoint advertised its estimated buffer sizes as exact");

        Probe probe;
        Audio::StreamConfig config;
        config.mode = mode;
        config.outputChannels = static_cast<uint32_t>(std::min<size_t>(2, selected->outputChannels.size()));
        if (duplex)
        {
            const auto input = std::find_if(devices.begin(), devices.end(), [](const Audio::DeviceInfo& device) {
                return device.defaultInput;
            });
            if (input == devices.end())
            {
                std::cout << "No default capture endpoint for " << name << '\n';
                return 77;
            }
            if (input->inputChannels.empty())
                return fail("Could not determine the default capture endpoint's channels for " + name);
            config.inputChannels = static_cast<uint32_t>(std::min<size_t>(2, input->inputChannels.size()));
            std::cout << "Testing " << input->name << " (" << input->defaultSampleRate << " Hz) and "
                      << selected->name << " (" << selected->defaultSampleRate << " Hz)"
                      << (soak ? " for ten minutes with continuous nonzero input" : "") << std::endl;
        }
        auto stream = backend->open(config, {Probe::process, &probe}, error);
        if (!stream)
            return fail(error);
        const auto info = stream->info();
        if (info.inputChannels != config.inputChannels || info.outputChannels != config.outputChannels ||
            info.sampleRate <= 0.0 || !info.bufferSize)
            return fail("Native stream negotiated invalid settings");
        probe.inputs = info.inputChannels;
        probe.outputs = info.outputChannels;
        for (unsigned attempt = 0; attempt < 2; ++attempt)
        {
            probe.reset();
            if (soak && attempt == 1)
                probe.checkInputAfter = static_cast<uint64_t>(info.sampleRate);
            if (!stream->start(error))
                return fail(error);
            bool delivered = probe.wait();
            uint64_t warmupXruns = 0;
            if (probe.checkInputAfter && delivered)
            {
                std::this_thread::sleep_for(std::chrono::seconds(1));
                warmupXruns = stream->xruns();
                for (unsigned second = 0; second < 600; ++second)
                {
                    const unsigned before = probe.callbacks.load();
                    std::this_thread::sleep_for(std::chrono::seconds(1));
                    delivered = probe.callbacks.load() != before;
                    if (!delivered || stream->needsRestart())
                        break;
                }
            }
            const bool restart = stream->needsRestart();
            stream->stop();
            if (!delivered || !probe.valid || ((soak || type == Audio::Backend::WASAPI) && restart))
                return fail("Native stream failed to deliver correctly timed planar buffers after " +
                            std::to_string(probe.callbacks.load()) + " callbacks and " +
                            std::to_string(stream->xruns()) + " xruns" +
                            (restart ? " (driver requested restart)" : ""));
            if (probe.checkInputAfter)
            {
                std::cout << "Input latency " << info.inputLatency << " s, " << probe.silentBlocks
                          << " silent blocks, " << stream->xruns() - warmupXruns << " xruns after warmup\n";
                if (probe.silentBlocks || stream->xruns() != warmupXruns)
                    return fail("Duplex capture did not remain continuous");
            }
        }
        std::cout << name << (duplex ? " duplex " : " output ") << selected->name << " at "
                  << info.sampleRate << " Hz, " << info.bufferSize
                  << " frames, output latency " << info.outputLatency << " s\n";
        return 0;
    }
    return fail("Unavailable backend: " + name);
}

} // namespace

int main(const int argc, char* argv[])
{
    if (argc == 1)
        return dummy();
    if (argc >= 3 && std::string(argv[1]) == "--native")
    {
        const bool exclusive = argc >= 4 && std::string(argv[3]) == "--exclusive";
        const int next = exclusive ? 4 : 3;
        const std::string option = argc > next ? argv[next] : "";
        if (argc == next || (argc == next + 1 && (option == "--duplex" || option == "--duplex-soak")))
            return nativeAudio(argv[2], exclusive ? Audio::Mode::Exclusive : Audio::Mode::Shared,
                               option == "--duplex" || option == "--duplex-soak", option == "--duplex-soak");
    }
    return fail("Usage: audio-device-tests [--native BACKEND [--exclusive] [--duplex|--duplex-soak]]");
}
