// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC
#include "audio/src/WasapiCapture.hpp"

#include <iostream>

namespace {

using namespace DAF_NAMESPACE::Audio::detail::wasapi;

const uint32_t rate = 48000;

// A continuous, nonzero ramp makes gaps and jumps visible at packet boundaries.
float sample(const uint64_t frame)
{
    const uint32_t i = static_cast<uint32_t>(frame % 16384);
    return 0.25f + float(i < 8192 ? i : 16384 - i) / 16384.0f;
}

enum class Timing { CaptureClock, Nominal, NominalOffset, NominalBursts };

bool drift(const int ppm, const uint32_t packet, const uint32_t block, const Timing timing = Timing::CaptureClock)
{
    CaptureFifo fifo;
    const bool nominal = timing != Timing::CaptureClock;
    const bool bursts = timing == Timing::NominalBursts;
    const uint32_t renderBuffer = bursts ? 2 * block : block;
    if (!fifo.configure(1, rate, packet, bursts ? 2 * packet : packet, block, renderBuffer))
        return false;
    const uint64_t scale = static_cast<uint64_t>(1000000 + ppm);
    const double ratio = static_cast<double>(scale) * 1e-6;
    const double captureRate = nominal ? rate : rate * ratio;
    const uint64_t base = 20000000000ull;
    uint64_t captured = 0, delivered = 0;
    std::vector<float> output(block);
    float previous = 0.0f;
    uint32_t low = UINT32_MAX, high = 0;
    for (uint64_t render = block; render <= rate * 600; render += block)
    {
        // On a late wakeup the driver can hand us all pending capture packets
        // before we render either block. Test both periodic and variable bursts.
        const bool twoBlocks = bursts && (ppm < 0 ? (render / block) % 2 == 1 : (render / block) % 3 == 2);
        const uint64_t ready = twoBlocks ? render + block : render;
        while ((captured + packet) * 1000000 <= ready * scale)
        {
            // The packet timestamp denotes its first sample and is quantized
            // to 100 ns, like the QPC value from IAudioCaptureClient::GetBuffer.
            const uint64_t ticks = static_cast<uint64_t>(double(captured) * 1e7 / captureRate + 0.5);
            // A one-frame timestamp error on the packet that primes the FIFO
            // must not keep a slow capture clock just above the fallback threshold.
            const uint64_t offset = timing == Timing::NominalOffset && captured == 2 * packet ? 20800 : 0;
            if (fifo.push(packet, base + ticks * 100 - offset, [captured](uint32_t frame, uint32_t) {
                    return sample(captured + frame);
                }))
                return false;
            captured += packet;
        }
        if (!fifo.pop(output.data(), block, base + framesToNs(render, rate), true, twoBlocks ? block : 0))
            return false;
        if (render < rate && !delivered && output[0] == 0.0f)
            continue;
        low = std::min(low, fifo.size());
        high = std::max(high, fifo.size());
        for (const float value : output)
        {
            if (!(value > 0.24f && value < 0.76f) || (delivered && std::abs(value - previous) > 0.0001f))
                return false;
            if (!ppm && value != sample(delivered))
                return false;
            previous = value;
            ++delivered;
        }
        if (!nominal)
        {
            const uint64_t consumed = captured - fifo.size();
            const double expected = double(delivered) * ratio;
            if (std::abs(expected - double(consumed)) > 8.0)
                return false;
        }
    }
    std::cout << ppm << " ppm, " << packet << "/" << block << " frames, FIFO after render "
              << low << ".." << high << (nominal ? " (nominal timestamps)" : "")
              << (timing == Timing::NominalOffset ? " (priming offset)" : "")
              << (bursts ? " (batched render)" : "") << '\n';
    return delivered > rate * 599 && low > 0 && high <= 4 * std::max(block, packet) + 2 * (renderBuffer - block);
}

// The first input sample must reach the same callback whether the driver
// wakes us once per block or hands us a whole render buffer at a time.
bool prefill(const uint32_t blocksPerWake)
{
    CaptureFifo fifo;
    const uint32_t block = 480, buffer = 2 * block, reserve = 3 * block;
    if (!fifo.configure(1, rate, block, buffer, block, buffer) || fifo.latency() != double(reserve) / rate)
        return false;
    uint32_t captured = 0;
    for (uint32_t render = 0; render < 8 * block; render += block)
    {
        if (captured == render)
            for (uint32_t i = 0; i < blocksPerWake; ++i)
            {
                if (fifo.push(block, framesToNs(captured, rate), [captured](uint32_t frame, uint32_t) {
                        return sample(captured + frame);
                    }))
                    return false;
                captured += block;
            }
        float output[block];
        if (!fifo.pop(output, block, framesToNs(render + buffer, rate), true, captured - render - block))
            return false;
        if (output[0] != (render < reserve ? 0.0f : sample(render - reserve)))
            return false;
    }
    return fifo.size() == reserve;
}

// Vary the packet phase and service two render blocks in one wakeup. Lose the
// capture timestamp at priming and both timestamps intermittently thereafter.
// These clocks are locked, so no sample-rate correction should be necessary.
bool bursts()
{
    CaptureFifo fifo;
    if (!fifo.configure(1, rate, 128, 128, 480, 960))
        return false;
    uint32_t captured = 0, rendered = 0, delivered = 0;
    for (uint32_t wake = 0; wake < 1000; ++wake)
    {
        const uint32_t target = rendered + (wake % 3 ? 480 : 960);
        const uint32_t ready = wake % 2 ? target - 24 : target + 24;
        const bool captureTimeValid = wake % 13 != 2;
        const bool renderTimeValid = wake % 17 != 3;
        while (captured + 128 <= ready)
        {
            const uint64_t time = framesToNs(captureTimeValid ? captured : ready, rate);
            if (fifo.push(128, time, [captured](uint32_t frame, uint32_t) {
                    return sample(captured + frame);
                }, captureTimeValid))
                return false;
            captured += 128;
        }
        while (rendered < target)
        {
            float output[480];
            rendered += 480;
            const uint64_t time = framesToNs(renderTimeValid ? rendered : ready, rate);
            if (!fifo.pop(output, 480, time, renderTimeValid, target - rendered))
                return false;
            if (!delivered && output[0] == 0.0f)
                continue;
            for (float value : output)
                if (value != sample(delivered++))
                    return false;
        }
    }
    return delivered > 0;
}

bool controls()
{
    CaptureFifo fifo;
    float output[2 * 480]{};
    const auto read = [](uint32_t frame, uint32_t ch) { return float(frame + 1000 * ch); };
    // Input-only streams keep their first-sample time and exact planar data.
    if (!fifo.configure(2, rate, 480, 480, 480, 0) || fifo.latency() != 0.0 ||
        fifo.push(960, 100, read) || fifo.time() != 100 || !fifo.pop(output, 480, 0) ||
        fifo.time() != 10000100 || !fifo.pop(output, 480, 0) || fifo.size())
        return false;
    for (uint32_t frame = 0; frame < 480; ++frame)
        if (output[frame] != read(frame + 480, 0) || output[480 + frame] != read(frame + 480, 1))
            return false;

    // Genuine loss still reports an xrun. Reset primes again without old samples.
    if (!fifo.configure(2, rate, 480, 480, 480, 480) || fifo.latency() != 0.02 ||
        fifo.push(1440, 0, read) || !fifo.pop(output, 480, 30000000) ||
        !fifo.pop(output, 480, 40000000) || fifo.pop(output, 480, 50000000))
        return false;
    fifo.reset();
    if (fifo.push(480, 0, read) || !fifo.pop(output, 480, 10000000) || fifo.size() != 480)
        return false;
    for (float value : output)
        if (value != 0.0f)
            return false;
    return fifo.push(2400, 10000000, read);
}

} // namespace

int main()
{
    if (!controls() || !prefill(1) || !prefill(2) || !bursts())
    {
        std::cerr << "Unexpected capture-only, prefill or xrun behavior\n";
        return 1;
    }
    for (const int ppm : {0, -100, 100})
        if (!drift(ppm, 480, 480))
        {
            std::cerr << "Duplex capture failed at " << ppm << " ppm\n";
            return 1;
        }
    if (!drift(-100, 480, 128) || !drift(100, 480, 480, Timing::Nominal) ||
        !drift(-100, 480, 480, Timing::Nominal) || !drift(-100, 480, 480, Timing::NominalOffset) ||
        !drift(100, 480, 480, Timing::NominalBursts) ||
        !drift(-100, 480, 480, Timing::NominalBursts))
    {
        std::cerr << "Duplex capture failed with unequal periods or nominal timestamps\n";
        return 1;
    }
    return 0;
}
