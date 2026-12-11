// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC
#pragma once

#include "../daf/src/DafDefines.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

START_NAMESPACE_DAF
namespace Midi {

enum class Backend { ALSA, CoreMIDI, WinMM };
enum class Direction { Input, Output };

const char* backendName(Backend backend) noexcept;
uint64_t hostTimeNs() noexcept;

constexpr std::size_t maxMessageSize = 65536;

struct DeviceInfo {
    std::string id;
    std::string name;
    Direction direction;
};

struct Message {
    uint64_t hostTimeNs = 0;
    std::vector<uint8_t> bytes;
};

class Input {
public:
    virtual ~Input() = default;
    // Call from one consumer thread. Returns false when no complete message is ready.
    virtual bool read(Message& message) = 0;
    virtual uint64_t droppedPackets() const noexcept = 0;
    // Query on the control thread. Some backends check the device here.
    virtual bool needsReconnect() const noexcept = 0;
};

class Output {
public:
    virtual ~Output() = default;
    // Queue one complete MIDI 1.0 message. Zero time means send as soon as possible.
    // A closed port discards any unsent messages.
    virtual bool send(const Message& message, std::string& error) = 0;
    // Query on the control thread.
    virtual bool needsReconnect() const noexcept = 0;
};

// Enumerate, open and close on the control thread. Open endpoints can outlive
// the DeviceType that created them. An ID is interpreted in its own direction.
class DeviceType {
public:
    virtual ~DeviceType() = default;

    static std::vector<Backend> availableBackends();
    static std::unique_ptr<DeviceType> create(Backend backend, std::string& error);

    std::vector<DeviceInfo> devices(std::string& error);
    // The first successful scan establishes the baseline for change polling.
    bool pollDeviceChanges(std::string& error);
    virtual std::unique_ptr<Input> openInput(const std::string& id, std::string& error) = 0;
    virtual std::unique_ptr<Output> openOutput(const std::string& id, std::string& error) = 0;

protected:
    virtual bool scan(std::vector<DeviceInfo>& devices, std::string& error) = 0;

private:
    std::vector<DeviceInfo> fDevices;
    bool fHasBaseline = false;
};

} // namespace Midi
END_NAMESPACE_DAF
