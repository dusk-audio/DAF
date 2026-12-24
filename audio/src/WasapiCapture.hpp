// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC
#pragma once

#include "../../daf/src/DafDefines.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

START_NAMESPACE_DAF
namespace Audio {
namespace detail {
namespace wasapi {

inline uint64_t framesToNs(const uint64_t frames, const uint32_t rate) noexcept
{
    return frames / rate * 1000000000ull + frames % rate * 1000000000ull / rate;
}

// Capture-only streams drain complete blocks directly. In duplex, render is the
// master clock. Hold enough input for packet boundaries to move in either
// direction, then track small clock differences with a fractional read position.
class CaptureFifo {
public:
    bool configure(const uint32_t channels, const uint32_t rate, const uint32_t capturePeriod,
                   const uint32_t captureBuffer, const uint32_t block, const uint32_t renderBuffer)
    {
        // Allow for multiple render callbacks in a single wakeup. Even at tiny
        // device periods, leave room for filter lookahead and clock tracking.
        const uint32_t quantum = std::max(std::max(capturePeriod, block), std::max(64u, rate / 250));
        const uint64_t reserve = renderBuffer ? uint64_t(quantum) * 2 + (renderBuffer - block) : 0;
        // All pending capture can arrive before a full render buffer is drained.
        const uint64_t capacity = renderBuffer ? 2 * reserve + std::max({quantum, captureBuffer, renderBuffer})
                                               : uint64_t(captureBuffer) + uint64_t(block) * 4;
        if (capacity + radius > (16 * 1024 * 1024) / channels)
            return false;
        channels_ = channels;
        rate_ = rate;
        quantum_ = quantum;
        reserve_ = static_cast<uint32_t>(reserve);
        capacity_ = static_cast<uint32_t>(capacity);
        stride_ = capacity_ + radius; // retain filter history across ring wrap
        data_.resize(size_t(channels) * stride_);
        if (reserve_)
            buildFilter();
        reset();
        return true;
    }

    void reset() noexcept
    {
        read_ = count_ = warmup_ = 0;
        primed_ = haveReference_ = packetTimeValid_ = false;
        useClock_ = true;
        fill_ = reserve_;
        phase_ = correction_ = 0.0;
        for (uint32_t ch = 0; ch < channels_; ++ch)
            std::fill_n(data_.data() + size_t(ch + 1) * stride_ - radius, radius, 0.0f);
    }

    uint32_t size() const noexcept { return count_; }
    uint64_t time() const noexcept { return time_; }
    double latency() const noexcept { return double(reserve_) / rate_; }

    // The reader decodes one sample from the current endpoint packet.
    template<class Reader>
    bool push(const uint32_t count, const uint64_t time, Reader sample, const bool timeValid = true) noexcept
    {
        const uint32_t skipped = count > capacity_ ? count - capacity_ : 0;
        const uint32_t incoming = count - skipped;
        const uint32_t discarded = count_ + incoming > capacity_ ? count_ + incoming - capacity_ : 0;
        discard(discarded);
        packetTime_ = time + framesToNs(skipped, rate_);
        packetTimeValid_ = timeValid;
        packetFrames_ = incoming;
        if (!count_)
            time_ = packetTime_;
        uint32_t next = (read_ + count_) % stride_;
        for (uint32_t frame = skipped; frame < count; ++frame)
        {
            for (uint32_t ch = 0; ch < channels_; ++ch)
                data_[size_t(ch) * stride_ + next] = sample(frame, ch);
            if (++next == stride_)
                next = 0;
        }
        count_ += incoming;
        return skipped || discarded;
    }

    // False indicates a real underrun. During prefill, leave the incoming
    // samples queued and feed silence to the render callback.
    bool pop(float* output, const uint32_t frames, const uint64_t renderTime, const bool timeValid = true,
             const uint32_t pendingFrames = 0) noexcept
    {
        // Keep the full reserve after all callbacks due on this wakeup.
        if (reserve_ && !primed_ && count_ < reserve_ + frames + pendingFrames)
        {
            std::fill_n(output, size_t(frames) * channels_, 0.0f);
            if (warmup_ >= capacity_)
                return false;
            warmup_ += frames;
            return true;
        }
        if (count_ < frames + (reserve_ ? lookahead(frames) : 0))
        {
            std::fill_n(output, size_t(frames) * channels_, 0.0f);
            reset();
            return false;
        }

        if (reserve_)
            trackClock(frames, renderTime, timeValid, pendingFrames);
        if (phase_ != 0.0 || correction_ != 0.0)
            resample(output, frames);
        else
        {
            const uint32_t first = std::min(frames, stride_ - read_);
            for (uint32_t ch = 0; ch < channels_; ++ch)
            {
                const float* const source = data_.data() + size_t(ch) * stride_;
                float* const dest = output + size_t(ch) * frames;
                std::copy_n(source + read_, first, dest);
                std::copy_n(source, frames - first, dest + first);
            }
            discard(frames);
        }
        return true;
    }

private:
    // Include the largest positive rate correction and fractional read position.
    static constexpr uint32_t lookahead(const uint32_t frames) noexcept
    {
        return radius + frames / 1000 + 2;
    }

    void trackClock(const uint32_t frames, const uint64_t renderTime, const bool renderTimeValid,
                    const uint32_t pendingFrames) noexcept
    {
        primed_ = true;

        // Some drivers timestamp against the nominal rate even as packets
        // arrive faster or slower. Switch to fill feedback near the limits.
        // Estimate the depth after draining this entire wakeup. Counting the
        // blocks still due for render as spare input can mask a slow capture clock.
        const double depth = double(count_) - frames - pendingFrames - phase_;
        fill_ += (depth - fill_) * frames / (frames + 0.2 * rate_);
        // A fast capture clock naturally approaches the low mark just before
        // supplying an extra packet. Otherwise leave room for a missed packet
        // plus filter lookahead, even with a small bias in the first timestamp.
        const bool fastCapture = correction_ * rate_ > 0.02;
        if (std::abs(fill_ - reserve_) > reserve_ - quantum_ - 0.5 ||
            (!fastCapture && fill_ <= quantum_ + lookahead(frames)))
            useClock_ = false;
        double error = fill_ - reserve_;
        if (useClock_)
        {
            // A fallback host timestamp marks the wakeup, not a device sample.
            // Hold the previous correction until both device times are valid.
            if (!packetTimeValid_ || !renderTimeValid)
                return;
            // Project the newest packet's QPC timestamp back to the next unread
            // sample. The initial offset includes both endpoints' fixed latencies.
            const double lag = (double(renderTime) - double(packetTime_)) * rate_ * 1e-9
                             + count_ - packetFrames_ - phase_;
            if (!haveReference_)
            {
                initialLag_ = lag;
                haveReference_ = true;
            }
            error = lag - initialLag_;
        }

        // Correct a phase error over one second. Smooth scheduler jitter over
        // 100 ms and ignore QPC rounding, so locked clocks can copy exactly.
        const double target = std::abs(error) < 0.02 ? 0.0
                            : std::max(-0.001, std::min(error / rate_, 0.001));
        correction_ += (target - correction_) * frames / (frames + 0.1 * rate_);
    }

    // A normalized Blackman-windowed sinc. Precompute all phases before start.
    static constexpr uint32_t radius = 24, taps = 2 * radius, phases = 128;

    void buildFilter()
    {
        filter_.resize((phases + 1) * taps);
        const double pi = std::acos(-1.0);
        for (uint32_t phase = 0; phase <= phases; ++phase)
        {
            float* const kernel = filter_.data() + phase * taps;
            double sum = 0.0;
            for (uint32_t i = 0; i < taps; ++i)
            {
                const double x = (double(i) - (radius - 1) - double(phase) / phases) * pi;
                const double window = 0.42 + 0.5 * std::cos(x / radius) + 0.08 * std::cos(2 * x / radius);
                kernel[i] = static_cast<float>(x == 0.0 ? 1.0 : window * std::sin(x) / x);
                sum += kernel[i];
            }
            for (uint32_t i = 0; i < taps; ++i)
                kernel[i] = static_cast<float>(kernel[i] / sum);
        }
    }

    void resample(float* const output, const uint32_t frames) noexcept
    {
        double position = phase_;
        for (uint32_t frame = 0; frame < frames; ++frame)
        {
            const uint32_t offset = static_cast<uint32_t>(position);
            const double fraction = (position - offset) * phases;
            const uint32_t phase = static_cast<uint32_t>(fraction);
            const float weight = static_cast<float>(fraction - phase);
            const float* const a = filter_.data() + phase * taps;
            const float* const b = a + taps;
            const uint32_t first = (read_ + offset + stride_ - (radius - 1)) % stride_;
            for (uint32_t ch = 0; ch < channels_; ++ch)
            {
                const float* const source = data_.data() + size_t(ch) * stride_;
                const float* samples = source + first;
                float wrapped[taps];
                if (stride_ - first < taps)
                {
                    const uint32_t count = stride_ - first;
                    std::copy_n(samples, count, wrapped);
                    std::copy_n(source, taps - count, wrapped + count);
                    samples = wrapped;
                }
                double sum = 0.0;
                for (uint32_t tap = 0; tap < taps; ++tap)
                    sum += samples[tap] * (a[tap] + weight * (b[tap] - a[tap]));
                output[size_t(ch) * frames + frame] = static_cast<float>(sum);
            }
            position += 1.0 + correction_;
        }
        const uint32_t consumed = static_cast<uint32_t>(position);
        phase_ = position - consumed;
        discard(consumed);
    }

    void discard(const uint32_t count) noexcept
    {
        read_ = (read_ + count) % stride_;
        count_ -= count;
        time_ += framesToNs(count, rate_);
    }

    std::vector<float> data_, filter_;
    uint64_t time_ = 0, packetTime_ = 0;
    uint32_t channels_ = 0, rate_ = 0, quantum_ = 0, reserve_ = 0, capacity_ = 0, stride_ = 0;
    uint32_t read_ = 0, count_ = 0, warmup_ = 0, packetFrames_ = 0;
    double initialLag_ = 0.0, phase_ = 0.0, correction_ = 0.0, fill_ = 0.0;
    bool primed_ = false, useClock_ = true;
    bool haveReference_ = false, packetTimeValid_ = false;
};

} // namespace wasapi
} // namespace detail
} // namespace Audio
END_NAMESPACE_DAF
