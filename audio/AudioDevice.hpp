// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC
#pragma once

#include "../daf/src/DafDefines.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

START_NAMESPACE_DAF
namespace Audio {

enum class Backend { Dummy, ALSA, PipeWire, CoreAudio, WASAPI, ASIO };
enum class Mode { Shared, Exclusive };

const char* backendName(Backend backend) noexcept;

struct DeviceInfo {
    std::string id;
    std::string name;
    std::vector<std::string> inputChannels;
    std::vector<std::string> outputChannels;
    std::vector<double> sampleRates;
    std::vector<uint32_t> bufferSizes;
    double defaultSampleRate = 0.0;
    uint32_t preferredBufferSize = 0;
    uint32_t minBufferSize = 0;
    uint32_t maxBufferSize = 0;
    bool defaultInput = false;
    bool defaultOutput = false;
    // True when the preferred and range values are estimates rather than verified sizes.
    bool bufferSizeHintsAreEstimates = false;
};

struct StreamConfig {
    // Empty IDs select the system defaults. A zero channel count disables that direction.
    std::string inputDevice;
    std::string outputDevice;
    uint32_t inputChannels = 0;
    uint32_t outputChannels = 2;
    double sampleRate = 0.0; // zero selects the device's rate
    uint32_t bufferSize = 0; // zero selects the device's preference
    Mode mode = Mode::Shared;
};

struct StreamInfo {
    uint32_t inputChannels = 0;
    uint32_t outputChannels = 0;
    double sampleRate = 0.0;
    uint32_t bufferSize = 0;
    double inputLatency = 0.0;  // seconds
    double outputLatency = 0.0; // seconds
};

struct CallbackTime {
    uint64_t hostTimeNs;    // monotonic host clock for the start of the block
    uint64_t samplePosition; // frames since this start of the stream
};

// The real-time callback must not block, allocate, throw or call a device API.
// Buffers are planar and only valid during the call. An unused direction is null.
// Each output channel has room for `frames` samples, which the callback must fill.
using ProcessCallback = void (*)(void* userData, const float* const* input, float* const* output,
                                 uint32_t frames, const CallbackTime& time);

struct Callback {
    ProcessCallback process;
    void* userData;

    Callback(ProcessCallback fn = nullptr, void* data = nullptr) noexcept : process(fn), userData(data) {}
};

class Stream {
public:
    virtual ~Stream() = default; // stops the callback and releases the device
    virtual bool start(std::string& error) = 0;
    virtual void stop() noexcept = 0; // callbacks are quiescent when this returns
    virtual StreamInfo info() const noexcept = 0;
    virtual uint64_t xruns() const noexcept = 0;
    // Query on the control thread. Driver reconfiguration can require reopening the stream.
    // WASAPI also sets this after a terminal processing error. Close and reopen to recover.
    virtual bool needsRestart() const noexcept { return false; }
};

// Call lifecycle and enumeration methods from the same control thread. A stream may
// outlive the DeviceType that opened it. Destroying a Stream closes it.
class DeviceType {
public:
    virtual ~DeviceType() = default;

    static std::vector<Backend> availableBackends();
    static std::unique_ptr<DeviceType> create(Backend backend, std::string& error);

    virtual std::vector<DeviceInfo> devices(Mode mode, std::string& error) = 0;
    // Reports changes since the preceding poll, including changes to defaults.
    virtual bool pollDeviceChanges(std::string& error) = 0;
    std::unique_ptr<Stream> open(const StreamConfig& config, Callback callback, std::string& error);
    // For drivers that provide a control panel. nativeWindow can be null.
    virtual bool showControlPanel(const std::string& deviceId, void* nativeWindow, std::string& error);

protected:
    virtual std::unique_ptr<Stream> openStream(const StreamConfig&, Callback, std::string& error) = 0;
};

} // namespace Audio
END_NAMESPACE_DAF
