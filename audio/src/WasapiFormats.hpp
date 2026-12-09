// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC
#pragma once

#ifndef NOMINMAX
# define NOMINMAX
#endif
#include <windows.h>
#include <audioclient.h>
#include <mmreg.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>

START_NAMESPACE_DAF
namespace Audio {
namespace detail {
namespace wasapi {

template<class T>
class ComPtr {
public:
    ComPtr() = default;
    ~ComPtr() { reset(); }
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;
    T* operator->() const noexcept { return pointer_; }
    T& operator*() const noexcept { return *pointer_; }
    explicit operator bool() const noexcept { return pointer_ != nullptr; }
    void reset() noexcept
    {
        if (pointer_ != nullptr)
            pointer_->Release();
        pointer_ = nullptr;
    }
    T** put() noexcept
    {
        reset();
        return &pointer_;
    }
    template<class U>
    HRESULT query(ComPtr<U>& other) const noexcept
    {
        return pointer_->QueryInterface(__uuidof(U), reinterpret_cast<void**>(other.put()));
    }
private:
    T* pointer_ = nullptr;
};

struct FreeTaskMemory {
    void operator()(void* pointer) const noexcept { CoTaskMemFree(pointer); }
};
template<class T> using TaskMemory = std::unique_ptr<T, FreeTaskMemory>;

struct Format {
    WAVEFORMATEXTENSIBLE wave{};
    bool floating = false;
    uint16_t bytes = 0;
};

inline GUID waveSubtype(const DWORD tag) noexcept
{
    GUID guid = {tag, 0, 0x0010, {0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71}};
    return guid;
}

inline bool fromWaveFormat(const WAVEFORMATEX& wave, Format& format) noexcept
{
    if (!wave.nChannels || !wave.nSamplesPerSec || wave.wBitsPerSample % 8)
        return false;
    const WORD bytes = static_cast<WORD>(wave.wBitsPerSample / 8);
    if (wave.nBlockAlign != wave.nChannels * bytes)
        return false;

    format = Format{};
    format.wave.Format = wave;
    format.wave.Format.cbSize = 0;
    format.bytes = bytes;
    if (wave.wFormatTag == WAVE_FORMAT_EXTENSIBLE)
    {
        if (wave.cbSize < sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX))
            return false;
        format.wave = reinterpret_cast<const WAVEFORMATEXTENSIBLE&>(wave);
        format.wave.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        format.floating = !!IsEqualGUID(format.wave.SubFormat, waveSubtype(WAVE_FORMAT_IEEE_FLOAT));
        if (!format.floating && !IsEqualGUID(format.wave.SubFormat, waveSubtype(WAVE_FORMAT_PCM)))
            return false;
    }
    else
    {
        format.floating = wave.wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
        if (!format.floating && wave.wFormatTag != WAVE_FORMAT_PCM)
            return false;
    }
    return format.floating ? (bytes == 4 || bytes == 8) : (bytes >= 2 && bytes <= 4);
}

inline Format atRate(const Format& format, const DWORD rate) noexcept
{
    Format result = format;
    result.wave.Format.nSamplesPerSec = rate;
    result.wave.Format.nAvgBytesPerSec = rate * result.wave.Format.nBlockAlign;
    return result;
}

inline Format makeFormat(const DWORD rate, const WORD channels, const DWORD channelMask,
                         const WORD bits, const WORD validBits, const bool floating,
                         const bool extensible) noexcept
{
    Format result{};
    WAVEFORMATEX& wave = result.wave.Format;
    const WORD tag = floating ? WAVE_FORMAT_IEEE_FLOAT : WAVE_FORMAT_PCM;
    wave.wFormatTag = extensible ? WAVE_FORMAT_EXTENSIBLE : tag;
    wave.nChannels = channels;
    wave.nBlockAlign = static_cast<WORD>(channels * (bits / 8));
    wave.nSamplesPerSec = rate;
    wave.nAvgBytesPerSec = rate * wave.nBlockAlign;
    wave.wBitsPerSample = bits;
    if (extensible)
    {
        wave.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        result.wave.Samples.wValidBitsPerSample = validBits;
        result.wave.dwChannelMask = channelMask;
        result.wave.SubFormat = waveSubtype(tag);
    }
    result.floating = floating;
    result.bytes = static_cast<uint16_t>(bits / 8);
    return result;
}

inline DWORD speakerMask(const Format& mix, const WORD channels) noexcept
{
    if (channels == mix.wave.Format.nChannels && mix.wave.dwChannelMask)
        return mix.wave.dwChannelMask;
    if (channels == 1)
        return SPEAKER_FRONT_CENTER;
    if (channels == 2)
        return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    return 0;
}

inline bool supportsFormat(IAudioClient& client, const AUDCLNT_SHAREMODE mode,
                           const Format& format) noexcept
{
    WAVEFORMATEX* closest = nullptr;
    const HRESULT status = client.IsFormatSupported(mode, &format.wave.Format,
                                                    mode == AUDCLNT_SHAREMODE_SHARED ? &closest : nullptr);
    CoTaskMemFree(closest);
    return status == S_OK;
}

inline bool findFormat(IAudioClient& client, const AUDCLNT_SHAREMODE mode, const Format& mix,
                       const DWORD rate, const WORD requestedChannels, Format& result) noexcept
{
    const WORD nativeChannels = mix.wave.Format.nChannels;
    if (requestedChannels > nativeChannels || nativeChannels > std::numeric_limits<WORD>::max() / 8u
        || rate > std::numeric_limits<DWORD>::max() / (nativeChannels * 8u))
        return false;

    const Format preferred = atRate(mix, rate);
    if ((mode == AUDCLNT_SHAREMODE_SHARED && rate == mix.wave.Format.nSamplesPerSec)
        || supportsFormat(client, mode, preferred))
    {
        result = preferred;
        return true;
    }

    struct Encoding { WORD bits; WORD validBits; bool floating; };
    static const Encoding encodings[] = {
        {32, 32, true}, {32, 24, false}, {24, 24, false}, {32, 32, false}, {16, 16, false}
    };
    const WORD channelCounts[] = {nativeChannels, requestedChannels};
    for (unsigned int i = 0; i < 2; ++i)
    {
        const WORD channels = channelCounts[i];
        if (i && channels == nativeChannels)
            break;
        for (const Encoding& encoding : encodings)
        {
            const Format extensible = makeFormat(rate, channels, speakerMask(mix, channels),
                                                encoding.bits, encoding.validBits, encoding.floating, true);
            if (supportsFormat(client, mode, extensible))
            {
                result = extensible;
                return true;
            }
            // Some mono and stereo drivers accept only a non-extensible wave format.
            if (channels <= 2 && encoding.bits == encoding.validBits)
            {
                const Format basic = makeFormat(rate, channels, 0, encoding.bits,
                                                encoding.validBits, encoding.floating, false);
                if (supportsFormat(client, mode, basic))
                {
                    result = basic;
                    return true;
                }
            }
        }
    }
    return false;
}

inline REFERENCE_TIME framesToPeriod(const uint32_t frames, const DWORD rate) noexcept
{
    return (uint64_t(frames) * 10000000 + rate / 2) / rate;
}

inline uint32_t periodToFrames(const REFERENCE_TIME period, const DWORD rate) noexcept
{
    return period > 0 ? static_cast<uint32_t>((uint64_t(period) * rate + 5000000) / 10000000) : 0;
}

struct Periods {
    uint32_t preferred = 0;
    uint32_t fundamental = 0;
    uint32_t minimum = 0;
    uint32_t maximum = 0;
};

#ifdef __IAudioClient3_INTERFACE_DEFINED__
inline bool sharedEnginePeriods(IAudioClient3& client, const Format& format, Periods& periods) noexcept
{
    UINT32 preferred = 0, fundamental = 0, minimum = 0, maximum = 0;
    if (FAILED(client.GetSharedModeEnginePeriod(&format.wave.Format, &preferred, &fundamental, &minimum, &maximum))
        || !preferred || !fundamental || !minimum || !maximum)
        return false;
    periods.preferred = preferred;
    periods.fundamental = fundamental;
    periods.minimum = minimum;
    periods.maximum = maximum;
    return true;
}
#endif

inline HRESULT devicePeriods(IAudioClient& client, const Format& format,
                             const AUDCLNT_SHAREMODE mode, Periods& periods) noexcept
{
    REFERENCE_TIME defaultPeriod = 0, minimumPeriod = 0;
    const HRESULT status = client.GetDevicePeriod(&defaultPeriod, &minimumPeriod);
    if (FAILED(status))
        return status;
    const DWORD rate = format.wave.Format.nSamplesPerSec;
    periods.preferred = periodToFrames(defaultPeriod, rate);
    periods.minimum = mode == AUDCLNT_SHAREMODE_EXCLUSIVE ? periodToFrames(minimumPeriod, rate) : periods.preferred;
    periods.maximum = mode == AUDCLNT_SHAREMODE_EXCLUSIVE ? 0 : periods.preferred;
    return periods.preferred && periods.minimum ? S_OK : E_FAIL;
}

inline float readSample(const BYTE* const sample, const Format& format) noexcept
{
    if (format.floating)
    {
        if (format.bytes == 4)
        {
            float value;
            std::memcpy(&value, sample, sizeof(value));
            return value;
        }
        double value;
        std::memcpy(&value, sample, sizeof(value));
        return static_cast<float>(value);
    }
    if (format.bytes == 2)
    {
        int16_t value;
        std::memcpy(&value, sample, sizeof(value));
        return value * (1.0f / 32768.0f);
    }
    // The extensible PCM format puts any unused bits at the low end.
    int32_t value = 0;
    if (format.bytes == 3)
        std::memcpy(reinterpret_cast<BYTE*>(&value) + 1, sample, 3);
    else
        std::memcpy(&value, sample, sizeof(value));
    return static_cast<float>(value * (1.0 / 2147483648.0));
}

inline void writeSample(BYTE* const sample, float value, const Format& format) noexcept
{
    if (format.floating)
    {
        if (format.bytes == 4)
            std::memcpy(sample, &value, sizeof(value));
        else
        {
            const double converted = value;
            std::memcpy(sample, &converted, sizeof(converted));
        }
        return;
    }
    if (!std::isfinite(value))
        value = 0.0f;
    const unsigned int containerBits = format.bytes * 8;
    const unsigned int requestedBits = format.wave.Samples.wValidBitsPerSample;
    const unsigned int bits = requestedBits && requestedBits <= containerBits ? requestedBits : containerBits;
    const int64_t fullScale = int64_t(1) << (bits - 1);
    const int64_t rounded = static_cast<int64_t>(std::round(std::max(-1.0f, std::min(value, 1.0f)) * fullScale));
    const int64_t clipped = std::min(fullScale - 1, rounded);
    const uint32_t encoded = static_cast<uint32_t>(clipped) << (containerBits - bits);
    std::memcpy(sample, &encoded, format.bytes);
}

} // namespace wasapi
} // namespace detail
} // namespace Audio
END_NAMESPACE_DAF
