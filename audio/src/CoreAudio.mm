// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#include "AudioBackends.hpp"

#import <AVFoundation/AVFoundation.h>
#include <Block.h>
#include <CoreAudio/CoreAudio.h>
#include <CoreAudio/HostTime.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <limits>
#include <mutex>
#include <thread>

START_NAMESPACE_DAF
namespace Audio {
namespace detail {
namespace {

constexpr AudioObjectID systemObject = kAudioObjectSystemObject;
constexpr AudioObjectPropertyScope inputScope = kAudioDevicePropertyScopeInput;
constexpr AudioObjectPropertyScope outputScope = kAudioDevicePropertyScopeOutput;

AudioObjectPropertyAddress address(AudioObjectPropertySelector selector,
                                   AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal,
                                   AudioObjectPropertyElement element = 0) noexcept
{
    return {selector, scope, element};
}

bool read(AudioObjectID object, const AudioObjectPropertyAddress& property, UInt32& bytes, void* data) noexcept
{
    return AudioObjectGetPropertyData(object, &property, 0, nullptr, &bytes, data) == noErr;
}

template<class T>
bool read(AudioObjectID object, const AudioObjectPropertyAddress& property, T& value) noexcept
{
    UInt32 bytes = sizeof(T);
    return read(object, property, bytes, &value) && bytes == sizeof(T);
}

template<class T>
T value(AudioObjectID object, const AudioObjectPropertyAddress& property, T fallback = {}) noexcept
{
    T result{};
    return read(object, property, result) ? result : fallback;
}

template<class T>
bool readArray(AudioObjectID object, const AudioObjectPropertyAddress& property, std::vector<T>& result)
{
    // A device can disappear or change shape between the size and data queries.
    for (int attempt = 0; attempt < 2; ++attempt)
    {
        UInt32 bytes = 0;
        if (AudioObjectGetPropertyDataSize(object, &property, 0, nullptr, &bytes) != noErr || bytes % sizeof(T))
            return false;
        result.resize(bytes / sizeof(T));
        if (bytes == 0 || (read(object, property, bytes, result.data()) && bytes % sizeof(T) == 0))
        {
            result.resize(bytes / sizeof(T));
            return true;
        }
    }
    result.clear();
    return false;
}

template<class T>
bool write(AudioObjectID object, const AudioObjectPropertyAddress& property, T wanted) noexcept
{
    return AudioObjectSetPropertyData(object, &property, 0, nullptr, sizeof(T), &wanted) == noErr;
}

enum class SettingResult { Applied, Pending, Superseded };

template<class T>
SettingResult waitForSetting(AudioObjectID object, const AudioObjectPropertyAddress& property,
                             T previous, T wanted) noexcept
{
    // HAL property writes can take effect asynchronously.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    do
    {
        T current{};
        if (read(object, property, current))
        {
            if (current == wanted)
                return SettingResult::Applied;
            if (current != previous)
                return SettingResult::Superseded;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } while (std::chrono::steady_clock::now() < deadline);
    return SettingResult::Pending;
}

enum class SettingPhase { Idle, WritePending, Applied, RollbackPending };

class SettingListener {
public:
    SettingListener() = default;
    SettingListener(const SettingListener&) = delete;
    SettingListener& operator=(const SettingListener&) = delete;

    ~SettingListener()
    {
        if (fListener != nullptr)
        {
            AudioObjectRemovePropertyListenerBlock(fDevice, &fProperty, nullptr, fListener);
            Block_release(fListener);
        }
    }

    void add(AudioDeviceID device, const AudioObjectPropertyAddress& property,
             AudioObjectPropertyListenerBlock listener) noexcept
    {
        const auto block = Block_copy(listener);
        if (AudioObjectAddPropertyListenerBlock(device, &property, nullptr, block) != noErr)
        {
            Block_release(block);
            return;
        }
        fDevice = device;
        fProperty = property;
        fListener = block;
    }

private:
    AudioDeviceID fDevice = kAudioObjectUnknown;
    AudioObjectPropertyAddress fProperty{};
    AudioObjectPropertyListenerBlock fListener = nullptr;
};

template<class T>
struct SettingEvidence {
    static constexpr uint64_t phaseMask = 3;
    static constexpr uint64_t observedBit = 4;
    static constexpr uint64_t revisionStep = 8;

    void watch(SettingPhase phase) noexcept
    {
        const auto revision = (observation.load(std::memory_order_relaxed) & ~(revisionStep - 1)) + revisionStep;
        observation.store(revision | static_cast<uint64_t>(phase), std::memory_order_release);
    }

    bool observed() const noexcept
    {
        return (observation.load(std::memory_order_acquire) & observedBit) != 0;
    }

    std::unique_ptr<const void, decltype(&CFRelease)> uid{nullptr, CFRelease};
    T previous{};
    T wanted{};
    std::atomic<uint64_t> observation{0};
};

template<class T>
struct SettingChange {
    bool idle() const noexcept { return phase == SettingPhase::Idle; }

    void clear() noexcept
    {
        if (evidence)
        {
            evidence->watch(SettingPhase::Idle);
            evidence.reset();
        }
        phase = SettingPhase::Idle;
        superseded = false;
    }

    void observe(AudioDeviceID device, AudioObjectPropertyAddress property, SettingListener& listener) noexcept
    {
        if (!evidence)
            return;
        const auto state = evidence;
        listener.add(device, property, ^(UInt32 count, const AudioObjectPropertyAddress* changed) {
            auto observation = state->observation.load(std::memory_order_acquire);
            const auto stage = static_cast<SettingPhase>(observation & SettingEvidence<T>::phaseMask);
            if (stage == SettingPhase::Idle || (observation & SettingEvidence<T>::observedBit))
                return;
            for (UInt32 i = 0; i < count; ++i)
            {
                if (changed[i].mSelector != property.mSelector || changed[i].mScope != property.mScope ||
                    changed[i].mElement != property.mElement)
                    continue;

                // A property notice carries no request ID or value. A read
                // of the requested value is evidence even between polls.
                const std::unique_ptr<const void, decltype(&CFRelease)> activeUID(
                    value<CFStringRef>(device, address(kAudioDevicePropertyDeviceUID)), CFRelease);
                if (!activeUID || !CFEqual(activeUID.get(), state->uid.get()))
                    return;
                T current{};
                const bool rollingBack = stage == SettingPhase::RollbackPending;
                if (read(device, property, current) && current == (rollingBack ? state->previous : state->wanted))
                    state->observation.compare_exchange_strong(observation, observation | SettingEvidence<T>::observedBit);
                return;
            }
        });
    }

    bool settleBeforeOpen(AudioDeviceID device, const AudioObjectPropertyAddress& property) noexcept
    {
        SettingListener listener;
        observe(device, property, listener);
        return settle(device, property);
    }

    bool settle(AudioDeviceID device, const AudioObjectPropertyAddress& property) noexcept
    {
        if (idle())
            return true;

        const std::unique_ptr<const void, decltype(&CFRelease)> activeUID(
            value<CFStringRef>(device, address(kAudioDevicePropertyDeviceUID)), CFRelease);
        if (!activeUID)
            return false;
        if (!CFEqual(activeUID.get(), evidence->uid.get()))
        {
            clear();
            return true;
        }

        T current{};
        if (!read(device, property, current))
            return false;
        if (phase == SettingPhase::WritePending)
        {
            if (current != evidence->wanted && !evidence->observed())
            {
                superseded |= current != evidence->previous;
                return false;
            }
            phase = SettingPhase::Applied;
        }

        if (phase == SettingPhase::RollbackPending)
        {
            if (current != evidence->previous && !evidence->observed())
                return false;
        }
        else if (!superseded && evidence->previous > 0 && current == evidence->wanted)
        {
            evidence->watch(SettingPhase::RollbackPending);
            if (!write(device, property, evidence->previous))
            {
                evidence->watch(SettingPhase::Idle);
                return false;
            }
            phase = SettingPhase::RollbackPending;
            if ((!read(device, property, current) || current != evidence->previous) &&
                !evidence->observed())
                return false;
        }
        clear();
        return true;
    }

    std::shared_ptr<SettingEvidence<T>> evidence;
    SettingPhase phase = SettingPhase::Idle;
    bool superseded = false;
};

struct DeviceSettings {
    explicit DeviceSettings(AudioDeviceID id) : device(id) {}

    const AudioDeviceID device;
    std::mutex mutex;
    SettingChange<Float64> rate;
    SettingChange<UInt32> size;
};

std::shared_ptr<DeviceSettings> settingsFor(AudioDeviceID device)
{
    static std::mutex mutex;
    static std::vector<std::shared_ptr<DeviceSettings>> settings;
    const std::lock_guard<std::mutex> lock(mutex);
    settings.erase(std::remove_if(settings.begin(), settings.end(), [device](const std::shared_ptr<DeviceSettings>& entry) {
        if (entry->device == device || entry.use_count() != 1)
            return false;
        const std::lock_guard<std::mutex> entryLock(entry->mutex);
        return entry->rate.idle() && entry->size.idle();
    }), settings.end());
    for (const auto& entry : settings)
        if (entry->device == device)
            return entry;
    const auto added = std::make_shared<DeviceSettings>(device);
    settings.push_back(added);
    return added;
}

template<class T>
class DeviceSetting {
public:
    DeviceSetting(AudioDeviceID device, AudioObjectPropertyAddress property, T wanted, SettingChange<T>& change) noexcept
        : fDevice(device), fProperty(property), fWanted(wanted), fChange(change) {}

    ~DeviceSetting()
    {
        // HAL cannot cancel an accepted write. If cleanup times out, leave
        // the record for the next serialized open of this device.
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!fChange.superseded)
        {
            const auto phase = fChange.phase;
            if (fChange.settle(fDevice, fProperty))
                return;
            if (phase != SettingPhase::RollbackPending && fChange.phase == SettingPhase::RollbackPending)
                deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
            if (fChange.phase == SettingPhase::Applied || std::chrono::steady_clock::now() >= deadline)
                return;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }

    bool apply()
    {
        if (fWanted == 0)
            return true;
        std::unique_ptr<const void, decltype(&CFRelease)> uid(
            value<CFStringRef>(fDevice, address(kAudioDevicePropertyDeviceUID)), CFRelease);
        T previous{};
        if (!read(fDevice, fProperty, previous))
            return false;
        if (previous == fWanted)
            return true;
        if (!uid)
            return false;
        fChange.evidence = std::make_shared<SettingEvidence<T>>();
        fChange.evidence->uid = std::move(uid);
        fChange.observe(fDevice, fProperty, fListener);
        // Listener registration is a HAL call. Take the rollback baseline
        // again immediately before submitting the change.
        if (!read(fDevice, fProperty, previous))
        {
            fChange.clear();
            return false;
        }
        if (previous == fWanted)
        {
            fChange.clear();
            return true;
        }
        fChange.evidence->previous = previous;
        fChange.evidence->wanted = fWanted;
        fChange.evidence->watch(SettingPhase::WritePending);
        if (!write(fDevice, fProperty, fWanted))
        {
            fChange.clear();
            return false;
        }
        const auto result = waitForSetting(fDevice, fProperty, previous, fWanted);
        fChange.phase = result == SettingResult::Applied ? SettingPhase::Applied : SettingPhase::WritePending;
        fChange.superseded = result == SettingResult::Superseded;
        return result == SettingResult::Applied;
    }

    void keep() noexcept { fChange.clear(); }

private:
    AudioDeviceID fDevice;
    AudioObjectPropertyAddress fProperty;
    T fWanted;
    SettingChange<T>& fChange;
    SettingListener fListener;
};

std::string stringValue(AudioObjectID object, const AudioObjectPropertyAddress& property)
{
    const CFStringRef string = value<CFStringRef>(object, property);
    if (string == nullptr)
        return {};
    std::unique_ptr<const void, decltype(&CFRelease)> owner(string, CFRelease);
    const CFIndex maxBytes = CFStringGetMaximumSizeForEncoding(CFStringGetLength(string), kCFStringEncodingUTF8);
    if (maxBytes < 0 || maxBytes == std::numeric_limits<CFIndex>::max())
        return {};
    std::vector<char> bytes(static_cast<size_t>(maxBytes) + 1);
    if (!CFStringGetCString(string, bytes.data(), maxBytes + 1, kCFStringEncodingUTF8))
        return {};
    return bytes.data();
}

AudioDeviceID defaultDevice(AudioObjectPropertyScope scope) noexcept
{
    const auto selector = scope == inputScope ? kAudioHardwarePropertyDefaultInputDevice
                                              : kAudioHardwarePropertyDefaultOutputDevice;
    return value<AudioDeviceID>(systemObject, address(selector), kAudioObjectUnknown);
}

AudioDeviceID findDevice(const std::string& uid, AudioObjectPropertyScope scope)
{
    if (uid.empty())
        return defaultDevice(scope);
    const CFStringRef string = CFStringCreateWithBytes(kCFAllocatorDefault,
        reinterpret_cast<const UInt8*>(uid.data()), static_cast<CFIndex>(uid.size()), kCFStringEncodingUTF8, false);
    if (string == nullptr)
        return kAudioObjectUnknown;
    const auto property = address(kAudioHardwarePropertyTranslateUIDToDevice);
    AudioDeviceID device = kAudioObjectUnknown;
    UInt32 bytes = sizeof(device);
    const OSStatus status = AudioObjectGetPropertyData(systemObject, &property, sizeof(string), &string, &bytes, &device);
    CFRelease(string);
    return status == noErr && bytes == sizeof(device) ? device : kAudioObjectUnknown;
}

std::vector<UInt32> streamChannels(AudioDeviceID device, AudioObjectPropertyScope scope)
{
    const auto property = address(kAudioDevicePropertyStreamConfiguration, scope);
    UInt32 bytes = 0;
    constexpr auto headerSize = offsetof(AudioBufferList, mBuffers);
    if (AudioObjectGetPropertyDataSize(device, &property, 0, nullptr, &bytes) != noErr || bytes < headerSize)
        return {};
    std::unique_ptr<void, decltype(&std::free)> storage(std::malloc(bytes), std::free);
    if (!storage || !read(device, property, bytes, storage.get()) || bytes < headerSize)
        return {};
    const auto* const buffers = static_cast<const AudioBufferList*>(storage.get());
    if (buffers->mNumberBuffers > (bytes - headerSize) / sizeof(AudioBuffer))
        return {};
    std::vector<UInt32> channels;
    channels.reserve(buffers->mNumberBuffers);
    for (UInt32 i = 0; i < buffers->mNumberBuffers; ++i)
        channels.push_back(buffers->mBuffers[i].mNumberChannels);
    return channels;
}

UInt32 channelCount(const std::vector<UInt32>& streams) noexcept
{
    UInt32 count = 0;
    for (const UInt32 channels : streams)
        count += channels;
    return count;
}

std::vector<std::string> channelNames(AudioDeviceID device, AudioObjectPropertyScope scope)
{
    const UInt32 count = channelCount(streamChannels(device, scope));
    std::vector<std::string> names;
    names.reserve(count);
    for (UInt32 i = 0; i < count; ++i)
    {
        std::string name = stringValue(device, address(kAudioObjectPropertyElementName, scope, i + 1));
        if (name.empty())
            name = (scope == inputScope ? "Input " : "Output ") + std::to_string(i + 1);
        names.push_back(std::move(name));
    }
    return names;
}

template<class T>
void sortUnique(std::vector<T>& values)
{
    std::sort(values.begin(), values.end());
    values.erase(std::unique(values.begin(), values.end()), values.end());
}

std::vector<double> sampleRates(AudioDeviceID device, double current)
{
    std::vector<AudioValueRange> ranges;
    readArray(device, address(kAudioDevicePropertyAvailableNominalSampleRates), ranges);
    const double standardRates[] = {8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000,
                                    64000, 88200, 96000, 128000, 176400, 192000, 352800, 384000};
    std::vector<double> rates;
    for (const auto& range : ranges)
    {
        if (!(range.mMinimum > 0 && range.mMaximum >= range.mMinimum && std::isfinite(range.mMaximum)))
            continue;
        rates.push_back(range.mMinimum);
        for (const double rate : standardRates)
            if (rate > range.mMinimum && rate < range.mMaximum)
                rates.push_back(rate);
        rates.push_back(range.mMaximum);
    }
    if (current > 0 && std::isfinite(current))
        rates.push_back(current);
    sortUnique(rates);
    return rates;
}

UInt32 bufferSizeValue(double value, UInt32 fallback) noexcept
{
    return value >= 1 && value <= std::numeric_limits<UInt32>::max() ? static_cast<UInt32>(value) : fallback;
}

DeviceInfo describe(AudioDeviceID device, AudioDeviceID inputDefault, AudioDeviceID outputDefault)
{
    DeviceInfo info;
    info.id = stringValue(device, address(kAudioDevicePropertyDeviceUID));
    if (info.id.empty())
        return info;
    info.name = stringValue(device, address(kAudioObjectPropertyName));
    if (info.name.empty())
        info.name = info.id;
    info.inputChannels = channelNames(device, inputScope);
    info.outputChannels = channelNames(device, outputScope);
    info.defaultInput = device == inputDefault;
    info.defaultOutput = device == outputDefault;
    info.defaultSampleRate = value<Float64>(device, address(kAudioDevicePropertyNominalSampleRate));
    info.sampleRates = sampleRates(device, info.defaultSampleRate);
    info.preferredBufferSize = value<UInt32>(device, address(kAudioDevicePropertyBufferFrameSize));
    const auto range = value<AudioValueRange>(device, address(kAudioDevicePropertyBufferFrameSizeRange));
    info.minBufferSize = bufferSizeValue(range.mMinimum, info.preferredBufferSize);
    info.maxBufferSize = bufferSizeValue(range.mMaximum, info.preferredBufferSize);
    if (info.minBufferSize)
        info.bufferSizes.push_back(info.minBufferSize);
    for (UInt32 size = 1; size <= info.maxBufferSize && size != 0; size <<= 1)
        if (size >= info.minBufferSize)
            info.bufferSizes.push_back(size);
    if (info.maxBufferSize)
        info.bufferSizes.push_back(info.maxBufferSize);
    if (info.preferredBufferSize)
        info.bufferSizes.push_back(info.preferredBufferSize);
    sortUnique(info.bufferSizes);
    return info;
}

struct DeviceNotices {
    std::atomic<uint64_t> revision{0};
    std::atomic<bool> requestingInput{false};
};

bool hasMicrophonePermission(const std::shared_ptr<DeviceNotices>& notices, std::string& error)
{
    @autoreleasepool
    {
        if (@available(macOS 10.14, *))
        {
            switch ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio])
            {
            case AVAuthorizationStatusAuthorized:
                return true;
            case AVAuthorizationStatusNotDetermined:
            {
                id purpose = [[NSBundle mainBundle] objectForInfoDictionaryKey:@"NSMicrophoneUsageDescription"];
                if (![purpose isKindOfClass:[NSString class]] || [(NSString*)purpose length] == 0)
                {
                    error = "Core Audio input needs NSMicrophoneUsageDescription in the app's Info.plist";
                    return false;
                }
                if (!notices->requestingInput.exchange(true, std::memory_order_relaxed))
                {
                    const auto pending = notices;
                    [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL) {
                        pending->requestingInput.store(false, std::memory_order_relaxed);
                        pending->revision.fetch_add(1, std::memory_order_relaxed);
                    }];
                }
                error = "Core Audio microphone access is pending. Retry after responding to the system prompt";
                return false;
            }
            default:
                error = "Core Audio microphone access is unavailable. Check macOS microphone privacy settings";
                return false;
            }
        }
        return true;
    }
}

class PropertyListeners {
public:
    explicit PropertyListeners(AudioObjectPropertyListenerBlock listener)
        : fListener(Block_copy(listener)) {}

    ~PropertyListeners()
    {
        clear();
        Block_release(fListener);
    }

    PropertyListeners(const PropertyListeners&) = delete;
    PropertyListeners& operator=(const PropertyListeners&) = delete;

    bool add(AudioObjectID object, const AudioObjectPropertyAddress& property)
    {
        fRegistered.push_back({object, property});
        if (AudioObjectAddPropertyListenerBlock(object, &property, nullptr, fListener) == noErr)
            return true;
        fRegistered.pop_back();
        return false;
    }

    bool ensure(AudioObjectID object, const AudioObjectPropertyAddress& property)
    {
        for (const auto& registered : fRegistered)
            if (registered.object == object && registered.property.mSelector == property.mSelector
                && registered.property.mScope == property.mScope && registered.property.mElement == property.mElement)
                return true;
        return !AudioObjectHasProperty(object, &property) || add(object, property);
    }

    void removeAbsent(const std::vector<AudioDeviceID>& devices) noexcept
    {
        const auto absent = [&](const Registration& registration) {
            if (std::find(devices.begin(), devices.end(), registration.object) != devices.end())
                return false;
            AudioObjectRemovePropertyListenerBlock(registration.object, &registration.property, nullptr, fListener);
            return true;
        };
        fRegistered.erase(std::remove_if(fRegistered.begin(), fRegistered.end(), absent), fRegistered.end());
    }

    void clear() noexcept
    {
        for (const auto& registration : fRegistered)
            AudioObjectRemovePropertyListenerBlock(registration.object, &registration.property, nullptr, fListener);
        fRegistered.clear();
    }

private:
    struct Registration {
        AudioObjectID object;
        AudioObjectPropertyAddress property;
    };

    AudioObjectPropertyListenerBlock fListener;
    std::vector<Registration> fRegistered;
};

AudioDeviceID createAggregate(AudioDeviceID input, AudioDeviceID output)
{
    const std::string inputUID = stringValue(input, address(kAudioDevicePropertyDeviceUID));
    const std::string outputUID = stringValue(output, address(kAudioDevicePropertyDeviceUID));
    if (inputUID.empty() || outputUID.empty())
        return kAudioObjectUnknown;

    @autoreleasepool
    {
        NSString* const inputID = [NSString stringWithUTF8String:inputUID.c_str()];
        NSString* const outputID = [NSString stringWithUTF8String:outputUID.c_str()];
        NSString* const aggregateID = [@"org.duskaudio.daf." stringByAppendingString:[[NSUUID UUID] UUIDString]];
        const NSDictionary* const description = @{
            @kAudioAggregateDeviceNameKey: @"DAF audio",
            @kAudioAggregateDeviceUIDKey: aggregateID,
            @kAudioAggregateDeviceIsPrivateKey: @1,
            @kAudioAggregateDeviceMainSubDeviceKey: outputID,
            @kAudioAggregateDeviceSubDeviceListKey: @[
                @{@kAudioSubDeviceUIDKey: outputID, @kAudioSubDeviceDriftCompensationKey: @0},
                @{@kAudioSubDeviceUIDKey: inputID, @kAudioSubDeviceDriftCompensationKey: @1}
            ]
        };
        AudioDeviceID device = kAudioObjectUnknown;
        return AudioHardwareCreateAggregateDevice((CFDictionaryRef)description, &device) == noErr
            ? device : kAudioObjectUnknown;
    }
}

bool waitForSubdevices(AudioDeviceID aggregate, AudioDeviceID input, AudioDeviceID output)
{
    const auto property = address(kAudioAggregateDevicePropertyActiveSubDeviceList);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    std::vector<AudioDeviceID> active;
    do
    {
        if (readArray(aggregate, property, active)
            && std::find(active.begin(), active.end(), input) != active.end()
            && std::find(active.begin(), active.end(), output) != active.end())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
}

struct StreamSlice {
    AudioStreamID stream;
    UInt32 buffer;
    UInt32 stride;
    UInt32 firstChannel;
    UInt32 channels;
};

bool selectChannels(AudioDeviceID device, AudioObjectPropertyScope scope, const std::vector<UInt32>& buffers,
                    UInt32 offset, UInt32 channels, std::vector<StreamSlice>& slices)
{
    if (channels == 0)
        return true;
    std::vector<AudioStreamID> streams;
    if (!readArray(device, address(kAudioDevicePropertyStreams, scope), streams) || streams.size() != buffers.size())
        return false;
    for (UInt32 index = 0; index < buffers.size() && channels != 0; ++index)
    {
        const UInt32 stride = buffers[index];
        if (offset >= stride)
        {
            offset -= stride;
            continue;
        }
        const AudioStreamID stream = streams[index];
        const auto format = value<AudioStreamBasicDescription>(stream, address(kAudioStreamPropertyVirtualFormat));
        if (format.mFormatID != kAudioFormatLinearPCM || format.mBitsPerChannel != 32 ||
            !(format.mFormatFlags & kAudioFormatFlagIsFloat) ||
            (format.mFormatFlags & kAudioFormatFlagIsBigEndian) != kAudioFormatFlagsNativeEndian ||
            format.mBytesPerFrame != static_cast<size_t>(stride) * sizeof(float))
            return false;
        const UInt32 count = std::min(channels, stride - offset);
        slices.push_back({stream, index, stride, offset, count});
        channels -= count;
        offset = 0;
    }
    return channels == 0;
}

bool setStreamUsage(AudioDeviceID device, AudioDeviceIOProcID proc, AudioObjectPropertyScope scope,
                    size_t streamCount, const std::vector<StreamSlice>& slices)
{
    if (streamCount == slices.size())
        return true;

    const auto property = address(kAudioDevicePropertyIOProcStreamUsage, scope);
    const size_t bytes = offsetof(AudioHardwareIOProcStreamUsage, mStreamIsOn) + streamCount * sizeof(UInt32);
    std::unique_ptr<void, decltype(&std::free)> storage(std::calloc(1, bytes), std::free);
    if (!storage)
        return false;
    auto* const usage = static_cast<AudioHardwareIOProcStreamUsage*>(storage.get());
    usage->mIOProc = reinterpret_cast<void*>(proc);
    usage->mNumberStreams = static_cast<UInt32>(streamCount);
    for (const StreamSlice& slice : slices)
        usage->mStreamIsOn[slice.buffer] = 1;
    return AudioObjectSetPropertyData(device, &property, 0, nullptr, static_cast<UInt32>(bytes), usage) == noErr;
}

double latency(AudioDeviceID device, AudioObjectPropertyScope scope, const std::vector<StreamSlice>& slices,
               double rate, UInt32 bufferSize) noexcept
{
    if (slices.empty())
        return 0;
    UInt32 streamFrames = 0;
    for (const auto& slice : slices)
        streamFrames = std::max(streamFrames, value<UInt32>(slice.stream, address(kAudioStreamPropertyLatency)));
    const double deviceFrames = value<UInt32>(device, address(kAudioDevicePropertyLatency, scope));
    const double safetyFrames = value<UInt32>(device, address(kAudioDevicePropertySafetyOffset, scope));
    return (deviceFrames + safetyFrames + streamFrames + bufferSize) / rate;
}

bool blockFrames(const AudioBufferList* buffers, const std::vector<StreamSlice>& slices, UInt32& frames) noexcept
{
    for (const auto& slice : slices)
    {
        if (buffers == nullptr || slice.buffer >= buffers->mNumberBuffers)
            return false;
        const AudioBuffer& buffer = buffers->mBuffers[slice.buffer];
        if (buffer.mData == nullptr || buffer.mNumberChannels != slice.stride)
            return false;
        const size_t frameBytes = static_cast<size_t>(slice.stride) * sizeof(float);
        if (buffer.mDataByteSize % frameBytes != 0)
            return false;
        const auto count = static_cast<UInt32>(buffer.mDataByteSize / frameBytes);
        if (count == 0 || (frames != 0 && count != frames))
            return false;
        frames = count;
    }
    return true;
}

struct StreamNotices {
    std::atomic<uint64_t> xruns{0};
    std::atomic<bool> stoppedAbnormally{false};
};

class CoreAudioStream final : public Stream {
public:
    explicit CoreAudioStream(Callback callback)
        : fCallback(callback) {}

    ~CoreAudioStream() override
    {
        stop();
        fListeners.reset();
        if (fProc != nullptr)
            AudioDeviceDestroyIOProcID(fDevice, fProc);
        if (fAggregate && fDevice != kAudioObjectUnknown)
            AudioHardwareDestroyAggregateDevice(fDevice);
    }

    bool open(AudioDeviceID input, AudioDeviceID output, const StreamConfig& config,
              const std::shared_ptr<DeviceNotices>& notices, std::string& error)
    {
        fDefaultInput = config.inputDevice.empty() ? input : kAudioObjectUnknown;
        fDefaultOutput = config.outputDevice.empty() ? output : kAudioObjectUnknown;
        fAggregate = input != kAudioObjectUnknown && output != kAudioObjectUnknown && input != output;
        if (fAggregate)
        {
            fDevice = createAggregate(input, output);
            if (fDevice == kAudioObjectUnknown || !waitForSubdevices(fDevice, input, output))
            {
                error = "Core Audio could not combine the selected devices";
                return false;
            }
        }
        else
        {
            fDevice = output != kAudioObjectUnknown ? output : input;
        }

        const auto settings = settingsFor(fDevice);
        const std::lock_guard<std::mutex> lock(settings->mutex);
        const auto rateProperty = address(kAudioDevicePropertyNominalSampleRate);
        const auto sizeProperty = address(kAudioDevicePropertyBufferFrameSize);
        const bool rateReady = settings->rate.settleBeforeOpen(fDevice, rateProperty);
        const bool sizeReady = settings->size.settleBeforeOpen(fDevice, sizeProperty);
        if (!rateReady || !sizeReady)
        {
            error = "Core Audio device settings are still changing. Retry opening the stream";
            return false;
        }
        DeviceSetting<Float64> rate(fDevice, rateProperty, config.sampleRate, settings->rate);
        DeviceSetting<UInt32> size(fDevice, sizeProperty, config.bufferSize, settings->size);
        if (!rate.apply())
        {
            error = "Core Audio could not set the requested sample rate";
            return false;
        }
        if (!size.apply())
        {
            error = "Core Audio could not set the requested buffer size";
            return false;
        }
        fInitialInfo.sampleRate = value<Float64>(fDevice, rateProperty);
        fInitialInfo.bufferSize = value<UInt32>(fDevice, sizeProperty);
        if (!(fInitialInfo.sampleRate > 0 && std::isfinite(fInitialInfo.sampleRate)) || fInitialInfo.bufferSize == 0)
        {
            error = "Core Audio could not read the device's sample rate or buffer size";
            return false;
        }
        fInitialInfo.inputChannels = config.inputChannels;
        fInitialInfo.outputChannels = config.outputChannels;

        const auto inputs = streamChannels(fDevice, inputScope);
        const auto outputs = streamChannels(fDevice, outputScope);
        // The output device is first in the aggregate; skip any input channels it also owns.
        const UInt32 inputOffset = fAggregate ? channelCount(streamChannels(output, inputScope)) : 0;
        if (!selectChannels(fDevice, inputScope, inputs, inputOffset, config.inputChannels, fInputSlices)
            || !selectChannels(fDevice, outputScope, outputs, 0, config.outputChannels, fOutputSlices))
        {
            error = "Core Audio device streams do not supply the requested float PCM channels";
            return false;
        }

        const auto frameRange = value<AudioValueRange>(fDevice, address(kAudioDevicePropertyBufferFrameSizeRange));
        const auto maxVariableFrames = value<UInt32>(fDevice, address(kAudioDevicePropertyUsesVariableBufferFrameSizes));
        fFrameCapacity = std::max({fInitialInfo.bufferSize, bufferSizeValue(frameRange.mMaximum, 0), maxVariableFrames});
        fInput.resize(static_cast<size_t>(config.inputChannels) * fFrameCapacity);
        fOutput.resize(static_cast<size_t>(config.outputChannels) * fFrameCapacity);
        for (UInt32 channel = 0; channel < config.inputChannels; ++channel)
            fInputPointers.push_back(fInput.data() + static_cast<size_t>(channel) * fFrameCapacity);
        for (UInt32 channel = 0; channel < config.outputChannels; ++channel)
            fOutputPointers.push_back(fOutput.data() + static_cast<size_t>(channel) * fFrameCapacity);

        const OSStatus status = AudioDeviceCreateIOProcID(fDevice, process, this, &fProc);
        if (status != noErr)
        {
            error = "Core Audio could not create the device callback (" + std::to_string(status) + ")";
            return false;
        }
        if (!setStreamUsage(fDevice, fProc, inputScope, inputs.size(), fInputSlices)
            || !setStreamUsage(fDevice, fProc, outputScope, outputs.size(), fOutputSlices))
        {
            error = "Core Audio could not select the device's input and output streams";
            return false;
        }

        const auto stream = fNotices;
        const auto changed = notices;
        fListeners.reset(new PropertyListeners(^(UInt32 count, const AudioObjectPropertyAddress* properties) {
            for (UInt32 i = 0; i < count; ++i)
            {
                const auto selector = properties[i].mSelector;
                if (selector == kAudioDeviceProcessorOverload)
                {
                    stream->xruns.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }
                if (selector == kAudioDevicePropertyIOStoppedAbnormally)
                    stream->stoppedAbnormally.store(true, std::memory_order_relaxed);
                changed->revision.fetch_add(1, std::memory_order_relaxed);
            }
        }));
        fListeners->add(fDevice, address(kAudioDeviceProcessorOverload));
        fListeners->add(fDevice, address(kAudioDevicePropertyIOStoppedAbnormally));
        if (fAggregate)
        {
            fListeners->add(fDevice, rateProperty);
            fListeners->add(fDevice, sizeProperty);
            fListeners->add(fDevice, address(kAudioAggregateDevicePropertyActiveSubDeviceList));
        }
        rate.keep();
        size.keep();
        error.clear();
        return true;
    }

    bool start(std::string& error) override
    {
        if (!fStarted && !fNotices->stoppedAbnormally.load(std::memory_order_relaxed))
        {
            fNextSample = 0;
            fHaveSampleTime = false;
            fAccepting.store(true);
            const OSStatus status = AudioDeviceStart(fDevice, fProc);
            if (status != noErr)
            {
                quiesce();
                error = "Core Audio could not start the device (" + std::to_string(status) + ")";
                return false;
            }
            fStarted = true;
        }
        if (fNotices->stoppedAbnormally.load(std::memory_order_relaxed))
        {
            stop();
            error = "Core Audio stopped the device unexpectedly. Close and reopen the stream";
            return false;
        }
        error.clear();
        return true;
    }

    void stop() noexcept override
    {
        if (!fStarted)
            return;
        fAccepting.store(false);
        AudioDeviceStop(fDevice, fProc);
        quiesce();
        fStarted = false;
    }

    StreamInfo info() const noexcept override
    {
        StreamInfo result = fInitialInfo;
        const auto rate = value<Float64>(fDevice, address(kAudioDevicePropertyNominalSampleRate));
        if (rate > 0 && std::isfinite(rate))
            result.sampleRate = rate;
        const auto frames = value<UInt32>(fDevice, address(kAudioDevicePropertyBufferFrameSize));
        if (frames != 0)
            result.bufferSize = frames;
        result.inputLatency = latency(fDevice, inputScope, fInputSlices, result.sampleRate, result.bufferSize);
        result.outputLatency = latency(fDevice, outputScope, fOutputSlices, result.sampleRate, result.bufferSize);
        return result;
    }

    uint64_t xruns() const noexcept override
    {
        return fNotices->xruns.load(std::memory_order_relaxed);
    }

    bool needsRestart() const noexcept override
    {
        return fNotices->stoppedAbnormally.load(std::memory_order_relaxed) ||
               (fDefaultInput != kAudioObjectUnknown && defaultDevice(inputScope) != fDefaultInput) ||
               (fDefaultOutput != kAudioObjectUnknown && defaultDevice(outputScope) != fDefaultOutput);
    }

private:
    void quiesce() noexcept
    {
        fAccepting.store(false);
        while (fCallbacks.load() != 0)
            std::this_thread::yield();
    }

    CallbackTime blockTime(const AudioTimeStamp* now, const AudioTimeStamp* time, UInt32 frames) noexcept
    {
        const UInt64 host = time != nullptr && (time->mFlags & kAudioTimeStampHostTimeValid) ? time->mHostTime
            : now != nullptr && (now->mFlags & kAudioTimeStampHostTimeValid) ? now->mHostTime : AudioGetCurrentHostTime();
        uint64_t position = fNextSample;
        if (time != nullptr && (time->mFlags & kAudioTimeStampSampleTimeValid) && std::isfinite(time->mSampleTime))
        {
            const double elapsed = time->mSampleTime - fSampleOrigin;
            if (!fHaveSampleTime || elapsed + 0.5 < static_cast<double>(position))
                fSampleOrigin = time->mSampleTime - static_cast<double>(position);
            else if (elapsed + 0.5 < static_cast<double>(std::numeric_limits<uint64_t>::max() - frames))
                position = static_cast<uint64_t>(elapsed + 0.5);
            fHaveSampleTime = true;
        }
        fNextSample = position + frames;
        return {AudioConvertHostTimeToNanos(host), position};
    }

    static OSStatus process(AudioDeviceID, const AudioTimeStamp* now, const AudioBufferList* input,
                            const AudioTimeStamp* inputTime, AudioBufferList* output,
                            const AudioTimeStamp* outputTime, void* opaque) noexcept
    {
        auto& self = *static_cast<CoreAudioStream*>(opaque);
        self.fCallbacks.fetch_add(1);
        if (self.fAccepting.load() && !self.fNotices->stoppedAbnormally.load(std::memory_order_relaxed))
            self.render(now, input, inputTime, output, outputTime);
        self.fCallbacks.fetch_sub(1);
        return noErr;
    }

    void render(const AudioTimeStamp* now, const AudioBufferList* input, const AudioTimeStamp* inputTime,
                AudioBufferList* output, const AudioTimeStamp* outputTime) noexcept
    {
        UInt32 frames = 0;
        if (!blockFrames(input, fInputSlices, frames) || !blockFrames(output, fOutputSlices, frames)
            || frames == 0 || frames > fFrameCapacity)
        {
            // HAL has already cleared the output buffers.
            fNotices->xruns.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        UInt32 channel = 0;
        for (const auto& slice : fInputSlices)
        {
            const auto* samples = static_cast<const float*>(input->mBuffers[slice.buffer].mData);
            for (UInt32 in = 0; in < slice.channels; ++in, ++channel)
            {
                float* const planar = fInput.data() + static_cast<size_t>(channel) * fFrameCapacity;
                for (UInt32 frame = 0; frame < frames; ++frame)
                    planar[frame] = samples[static_cast<size_t>(frame) * slice.stride + slice.firstChannel + in];
            }
        }

        const CallbackTime time = blockTime(now, fOutputSlices.empty() ? inputTime : outputTime, frames);
        fCallback.process(fCallback.userData, fInputPointers.empty() ? nullptr : fInputPointers.data(),
                           fOutputPointers.empty() ? nullptr : fOutputPointers.data(), frames, time);

        channel = 0;
        for (const auto& slice : fOutputSlices)
        {
            auto* samples = static_cast<float*>(output->mBuffers[slice.buffer].mData);
            for (UInt32 out = 0; out < slice.channels; ++out, ++channel)
            {
                const float* const planar = fOutputPointers[channel];
                for (UInt32 frame = 0; frame < frames; ++frame)
                    samples[static_cast<size_t>(frame) * slice.stride + slice.firstChannel + out] = planar[frame];
            }
        }
    }

    Callback fCallback;
    StreamInfo fInitialInfo;
    AudioDeviceID fDevice = kAudioObjectUnknown;
    AudioDeviceID fDefaultInput = kAudioObjectUnknown;
    AudioDeviceID fDefaultOutput = kAudioObjectUnknown;
    AudioDeviceIOProcID fProc = nullptr;
    bool fAggregate = false;
    bool fStarted = false;
    std::shared_ptr<StreamNotices> fNotices = std::make_shared<StreamNotices>();
    std::unique_ptr<PropertyListeners> fListeners;
    std::vector<StreamSlice> fInputSlices;
    std::vector<StreamSlice> fOutputSlices;
    std::vector<float> fInput;
    std::vector<float> fOutput;
    std::vector<const float*> fInputPointers;
    std::vector<float*> fOutputPointers;
    UInt32 fFrameCapacity = 0;
    std::atomic<bool> fAccepting{false};
    std::atomic<UInt32> fCallbacks{0};
    uint64_t fNextSample = 0;
    double fSampleOrigin = 0.0;
    bool fHaveSampleTime = false;
};

std::unique_ptr<PropertyListeners> makeNoticeListeners(const std::shared_ptr<DeviceNotices>& notices)
{
    const auto state = notices;
    return std::unique_ptr<PropertyListeners>(new PropertyListeners(^(UInt32, const AudioObjectPropertyAddress*) {
        state->revision.fetch_add(1, std::memory_order_relaxed);
    }));
}

class CoreAudioDevices final : public DeviceType {
public:
    bool initialize(std::string& error)
    {
        if (!fSystem->add(systemObject, address(kAudioHardwarePropertyDevices))
            || !fSystem->add(systemObject, address(kAudioHardwarePropertyDefaultInputDevice))
            || !fSystem->add(systemObject, address(kAudioHardwarePropertyDefaultOutputDevice))
            || !refreshListeners(error))
        {
            if (error.empty())
                error = "Core Audio could not observe the system's audio devices";
            return false;
        }
        return true;
    }

    std::vector<DeviceInfo> devices(Mode mode, std::string& error) override
    {
        if (mode == Mode::Exclusive)
        {
            error = "Core Audio does not support exclusive mode through DAF";
            return {};
        }
        if (!refreshListeners(error))
            return {};
        const AudioDeviceID input = defaultDevice(inputScope);
        const AudioDeviceID output = defaultDevice(outputScope);
        std::vector<DeviceInfo> result;
        for (const AudioDeviceID device : fDevices)
        {
            DeviceInfo info = describe(device, input, output);
            if (!info.id.empty() && (!info.inputChannels.empty() || !info.outputChannels.empty()))
                result.push_back(std::move(info));
        }
        return result;
    }

    bool pollDeviceChanges(std::string& error) override
    {
        error.clear();
        const auto revision = fNotices->revision.load(std::memory_order_relaxed);
        const bool changed = revision != fSeen;
        if ((!changed && !fRetryProperties) || !refreshListeners(error))
            return false;
        fSeen = revision;
        return changed;
    }

protected:
    std::unique_ptr<Stream> openStream(const StreamConfig& config, Callback callback, std::string& error) override
    {
        if (config.mode == Mode::Exclusive)
        {
            error = "Core Audio does not support exclusive mode through DAF";
            return nullptr;
        }
        const AudioDeviceID input = config.inputChannels ? findDevice(config.inputDevice, inputScope) : kAudioObjectUnknown;
        const AudioDeviceID output = config.outputChannels ? findDevice(config.outputDevice, outputScope) : kAudioObjectUnknown;
        if (config.inputChannels != 0
            && (input == kAudioObjectUnknown || channelCount(streamChannels(input, inputScope)) < config.inputChannels))
        {
            error = "Core Audio input device does not supply the requested channels";
            return nullptr;
        }
        if (config.outputChannels != 0
            && (output == kAudioObjectUnknown || channelCount(streamChannels(output, outputScope)) < config.outputChannels))
        {
            error = "Core Audio output device does not supply the requested channels";
            return nullptr;
        }
        if (config.inputChannels && !hasMicrophonePermission(fNotices, error))
            return nullptr;
        std::unique_ptr<CoreAudioStream> stream(new CoreAudioStream(callback));
        if (!stream->open(input, output, config, fNotices, error))
            return nullptr;
        return stream;
    }

private:
    bool refreshListeners(std::string& error)
    {
        std::vector<AudioDeviceID> devices;
        if (!readArray(systemObject, address(kAudioHardwarePropertyDevices), devices))
        {
            error = "Core Audio could not enumerate audio devices";
            return false;
        }
        error.clear();
        if (devices != fDevices)
            fProperties->removeAbsent(devices);
        fRetryProperties = false;
        constexpr AudioObjectPropertySelector selectors[] = {
            kAudioObjectPropertyName, kAudioDevicePropertyDeviceIsAlive, kAudioDevicePropertyDeviceHasChanged,
            kAudioDevicePropertyNominalSampleRate, kAudioDevicePropertyAvailableNominalSampleRates,
            kAudioDevicePropertyBufferFrameSize, kAudioDevicePropertyBufferFrameSizeRange
        };
        for (const AudioDeviceID device : devices)
        {
            for (const auto selector : selectors)
                fRetryProperties |= !fProperties->ensure(device, address(selector));
            fRetryProperties |= !fProperties->ensure(device, address(kAudioDevicePropertyStreamConfiguration, inputScope));
            fRetryProperties |= !fProperties->ensure(device, address(kAudioDevicePropertyStreamConfiguration, outputScope));
        }
        fDevices = std::move(devices);
        return true;
    }

    std::shared_ptr<DeviceNotices> fNotices = std::make_shared<DeviceNotices>();
    std::unique_ptr<PropertyListeners> fSystem = makeNoticeListeners(fNotices);
    std::unique_ptr<PropertyListeners> fProperties = makeNoticeListeners(fNotices);
    std::vector<AudioDeviceID> fDevices;
    bool fRetryProperties = false;
    uint64_t fSeen = 0;
};

} // namespace

std::unique_ptr<DeviceType> createCoreAudio(std::string& error)
{
    std::unique_ptr<CoreAudioDevices> devices(new CoreAudioDevices);
    if (!devices->initialize(error))
        return nullptr;
    return devices;
}

} // namespace detail
} // namespace Audio
END_NAMESPACE_DAF
