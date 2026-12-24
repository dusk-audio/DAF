// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC
#pragma once

#include "../MidiDevice.hpp"

#include <thread>

START_NAMESPACE_DAF
namespace Midi {
namespace detail {

class QueuedInput : public Input {
public:
    QueuedInput();
    ~QueuedInput() override;

    bool read(Message& message) override;
    uint64_t droppedPackets() const noexcept override;
    bool needsReconnect() const noexcept override;

protected:
    // Copies a native packet without allocating or waiting on a consumer.
    bool pushBytes(const uint8_t* bytes, std::size_t size, uint64_t time) noexcept;
    // Break the decoder stream when a native gap is possible but loss is unconfirmed.
    void breakInputStream() noexcept;
    void noteDroppedPacket() noexcept;
    void markDisconnected() noexcept;

private:
    struct Data;
    std::unique_ptr<Data> fData;
};

class OutputPort {
public:
    virtual ~OutputPort() = default;
    virtual bool transmit(const uint8_t* bytes, std::size_t size, std::string& error) = 0;
    // Queried while idle or concurrently with transmit(). Must not wait on the worker.
    virtual bool needsReconnect() const noexcept { return false; }
    // Called during close. May race with transmit() to interrupt a device wait.
    virtual void cancelPending() noexcept {}
    // A backend with a blocking native send can take ownership of joining the
    // scheduler worker. Its task retains this port until it exits.
    virtual bool deferWorkerJoin(std::thread&) noexcept { return false; }
};

std::unique_ptr<Output> makeScheduledOutput(std::unique_ptr<OutputPort> port, std::string& error);

std::unique_ptr<DeviceType> makeAlsaMidi();
std::unique_ptr<DeviceType> makeCoreMidi();
std::unique_ptr<DeviceType> makeWinMmMidi();

} // namespace detail
} // namespace Midi
END_NAMESPACE_DAF
