// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC
#ifndef NOMINMAX
# define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <iasiodrv.h>

#include <chrono>
#include <future>
#include <iostream>
#include <thread>

namespace {

struct DriverState {
    float buffers[2][128] = {};
    ASIOCallbacks* callbacks = nullptr;
    double rate = 48000.0;
    long preferred = 64;
    unsigned starts = 0;
    unsigned stops = 0;
    unsigned releases = 0;
    bool resetOnStart = false;
    bool loseClockOnRateQuery = false;
    std::promise<void>* positionQueryEntered = nullptr;
    std::future<void>* resumePositionQuery = nullptr;

    void block(unsigned long long position, unsigned long flags, double reportedRate = 48000.0,
               bool havePosition = true)
    {
        ASIOTime timing{};
        timing.timeInfo.samplePosition = position;
        timing.timeInfo.sampleRate = reportedRate;
        timing.timeInfo.flags = havePosition ? flags | kSamplePositionValid : flags;
        callbacks->bufferSwitchTimeInfo(&timing, 0, ASIOFalse);
    }
};

DriverState* fixture = nullptr;

class TestDriver final : public IASIO {
public:
    unsigned long Release() override { ++fixture->releases; delete this; return 0; }
    ASIOBool init(void*) override { return ASIOTrue; }
    void getErrorMessage(char* text) override { *text = '\0'; }
    ASIOError start() override
    {
        ++fixture->starts;
        if (fixture->resetOnStart)
            fixture->callbacks->asioMessage(kAsioResetRequest, 0, nullptr, nullptr);
        return ASE_OK;
    }
    ASIOError stop() override { ++fixture->stops; return ASE_OK; }
    ASIOError getChannels(long* inputs, long* outputs) override { *inputs = 0; *outputs = 1; return ASE_OK; }
    ASIOError getLatencies(long* input, long* output) override { *input = 0; *output = 64; return ASE_OK; }
    ASIOError getBufferSize(long* min, long* max, long* preferred, long* step) override
    {
        *min = 32;
        *max = 128;
        *preferred = fixture->preferred;
        *step = 32;
        return ASE_OK;
    }
    ASIOError getSampleRate(ASIOSampleRate* rate) override
    {
        *rate = fixture->rate;
        if (fixture->loseClockOnRateQuery)
        {
            fixture->loseClockOnRateQuery = false;
            fixture->rate = 0.0;
            fixture->callbacks->sampleRateDidChange(0.0);
        }
        return ASE_OK;
    }
    ASIOError canSampleRate(ASIOSampleRate) override { return ASE_OK; }
    ASIOError setSampleRate(ASIOSampleRate rate) override { fixture->rate = rate; return ASE_OK; }
    ASIOError getSamplePosition(unsigned long long* position, unsigned long long* time) override
    {
        if (!fixture->positionQueryEntered)
            return ASE_InvalidMode;
        fixture->positionQueryEntered->set_value();
        if (fixture->resumePositionQuery->wait_for(std::chrono::seconds(5)) != std::future_status::ready)
            return ASE_InvalidMode;
        *position = 64;
        *time = static_cast<unsigned long long>(GetTickCount()) * 1000000;
        return ASE_OK;
    }
    ASIOError getChannelInfo(ASIOChannelInfo* info) override { info->type = ASIOSTFloat32LSB; return ASE_OK; }
    ASIOError createBuffers(ASIOBufferInfo* buffer, long count, long frames, ASIOCallbacks* callbacks) override
    {
        if (count != 1 || frames > 128)
            return ASE_InvalidMode;
        buffer->buffers[0] = fixture->buffers[0];
        buffer->buffers[1] = fixture->buffers[1];
        fixture->callbacks = callbacks;
        return ASE_OK;
    }
    ASIOError disposeBuffers() override { return ASE_OK; }
    ASIOError controlPanel() override { return ASE_OK; }
    ASIOError outputReady() override { return ASE_OK; }
};

HRESULT createTestDriver(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID* object)
{
    *object = static_cast<IASIO*>(new TestDriver);
    return S_OK;
}

} // namespace

// Compile the complete backend with the test interface and bypass COM discovery.
#define CoCreateInstance createTestDriver
#include "../../audio/src/AsioAudio.cpp"
#undef CoCreateInstance

START_NAMESPACE_DAF
namespace Audio {
namespace detail {
namespace {

struct TestStream {
    DriverState native;
    unsigned callbacks = 0;
    uint64_t position = 0;
    bool loseClockDuringDelivery = false;
    std::string error;
    std::unique_ptr<AsioStream> stream;

    bool open()
    {
        fixture = &native;
        DriverRegistration registration{};
        const auto driver = std::make_shared<Driver>();
        if (!driver->load(registration, nullptr, error))
            return false;
        StreamConfig config;
        config.outputChannels = 1;
        stream.reset(new AsioStream(driver, registration, config, {render, this}));
        return stream->prepare(error);
    }

    static void render(void* data, const float* const*, float* const* output, uint32_t frames, const CallbackTime& time)
    {
        auto& test = *static_cast<TestStream*>(data);
        ++test.callbacks;
        test.position = time.samplePosition;
        std::fill_n(output[0], frames, 0.25f);
        if (test.loseClockDuringDelivery)
        {
            test.loseClockDuringDelivery = false;
            test.native.rate = 0.0;
            test.native.callbacks->sampleRateDidChange(0.0);
        }
    }
};

bool expect(bool condition, const char* message)
{
    if (!condition)
        std::cerr << message << '\n';
    return condition;
}

bool clockAndResync()
{
    TestStream test;
    if (!expect(test.open() && test.stream->start(test.error), "Could not start the fake ASIO stream"))
        return false;
    test.native.block(0, kSampleRateValid);
    test.native.rate = 0.0;
    test.native.callbacks->sampleRateDidChange(0.0);
    test.native.block(64, 0);
    if (!expect(test.callbacks == 1 && !test.stream->needsRestart() && test.native.buffers[0][0] == 0.0f,
                "Clock loss must silence audio without requesting a restart"))
        return false;
    test.native.rate = 48000.0;
    if (!expect(!test.stream->needsRestart(), "Polling a recovered clock must not force a restart"))
        return false;
    test.native.block(192, kSampleRateValid | kClockSourceChanged);
    if (!expect(test.callbacks == 2 && test.position == 192 && test.native.buffers[0][0] == 0.25f,
                "Clock recovery must resume audio and preserve the forward sample counter"))
        return false;
    test.native.block(0, kSampleRateValid | kClockSourceChanged);
    if (!expect(test.position == 256, "A backward sample counter must rebase to the next stream frame"))
        return false;
    test.native.rate = 0.0;
    test.native.block(64, kSampleRateChanged);
    test.native.rate = 48000.0;
    if (!expect(!test.stream->needsRestart(), "A known unchanged rate must clear a legacy clock loss"))
        return false;
    test.native.block(128, 0);
    if (!expect(test.callbacks == 4 && test.position == 384, "Legacy callbacks must resume after a rate query"))
        return false;

    test.native.callbacks->asioMessage(kAsioResyncRequest, 0, nullptr, nullptr);
    if (!expect(test.stream->start(test.error) && !test.stream->needsRestart() && test.native.releases == 0,
                "A compatible resync must restart without unloading the driver"))
        return false;
    test.native.preferred = 128;
    test.native.callbacks->asioMessage(kAsioResyncRequest, 0, nullptr, nullptr);
    return expect(!test.stream->start(test.error) && test.stream->needsRestart() &&
                  test.stream->info().bufferSize == 64 && test.native.releases == 0,
                  "A changed default period must require reopening with the new format");
}

bool staleRatePoll()
{
    for (const double polledRate : {48000.0, 44100.0})
    {
        TestStream test;
        if (!expect(test.open() && test.stream->start(test.error), "Could not start the fake ASIO stream"))
            return false;
        test.native.block(0, kSampleRateValid);
        test.native.callbacks->sampleRateDidChange(0.0);
        test.native.rate = polledRate;
        test.native.loseClockOnRateQuery = true;
        if (!expect(!test.stream->needsRestart(), "A poll superseded by a clock-loss notice must not request a reopen"))
            return false;
        test.native.block(64, 0);
        if (!expect(test.callbacks == 1 && test.native.buffers[0][0] == 0.0f,
                    "A stale poll must not unmute the stream after a newer clock-loss notice"))
            return false;
        test.native.rate = 48000.0;
        if (!expect(!test.stream->needsRestart(), "A fresh query must recover the unchanged clock"))
            return false;
        test.native.block(0, 0, 48000.0, false);
        if (!expect(test.callbacks == 2 && test.position == 128, "A fresh query must resume callbacks at the next frame"))
            return false;
        test.native.block(900000, kSampleRateValid | kClockSourceChanged);
        if (!expect(test.position == 192, "A recovered callback must consume the marker before a later source switch"))
            return false;
    }
    return true;
}

bool retryResyncWithoutClock()
{
    TestStream test;
    if (!expect(test.open() && test.stream->start(test.error), "Could not start the fake ASIO stream"))
        return false;
    test.native.callbacks->asioMessage(kAsioResyncRequest, 0, nullptr, nullptr);
    test.native.rate = 0.0;
    if (!expect(!test.stream->start(test.error) && !test.error.empty() && test.stream->needsRestart() &&
                test.native.starts == 1 && test.native.stops == 1 && test.native.releases == 0,
                "An unavailable rate must leave resync pending with the existing driver stopped"))
        return false;
    test.native.rate = 48000.0;
    return expect(test.stream->start(test.error) && !test.stream->needsRestart() &&
                  test.native.starts == 2 && test.native.releases == 0,
                  "Resync must retry with existing buffers once the original rate returns");
}

bool recoverDuringTimingQuery()
{
    TestStream test;
    if (!expect(test.open() && test.stream->start(test.error), "Could not start the fake ASIO stream"))
        return false;
    test.native.block(0, kSampleRateValid);
    test.native.rate = 0.0;
    test.native.callbacks->sampleRateDidChange(0.0);

    std::promise<void> positionQueryEntered, resumePositionQuery;
    auto entered = positionQueryEntered.get_future();
    auto resume = resumePositionQuery.get_future();
    test.native.positionQueryEntered = &positionQueryEntered;
    test.native.resumePositionQuery = &resume;
    std::thread callback([&] { test.native.callbacks->bufferSwitch(0, ASIOFalse); });
    const bool paused = entered.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    bool recovered = false;
    if (paused)
    {
        test.native.rate = 48000.0;
        recovered = !test.stream->needsRestart();
    }
    resumePositionQuery.set_value();
    callback.join();
    test.native.positionQueryEntered = nullptr;
    test.native.resumePositionQuery = nullptr;
    if (!expect(paused && recovered && test.callbacks == 2 && test.position == 64,
                "A rate poll during the timing query must recover that callback"))
        return false;

    test.native.block(900000, kSampleRateValid | kClockSourceChanged);
    if (test.position != 128)
        std::cerr << "The later clock switch reported frame " << test.position << '\n';
    if (!expect(test.callbacks == 3 && test.position == 128,
                "A callback admitted after polling must consume its recovery before a later source switch"))
        return false;

    test.native.callbacks->sampleRateDidChange(0.0);
    if (!expect(!test.stream->needsRestart(), "The first clock recovery must succeed"))
        return false;
    test.loseClockDuringDelivery = true;
    test.native.block(900064, kSampleRateValid);
    test.native.rate = 48000.0;
    if (!expect(!test.stream->needsRestart(), "The clock lost during delivery must recover separately"))
        return false;
    test.native.block(900256, kSampleRateValid | kClockSourceChanged);
    return expect(test.callbacks == 5 && test.position == 384,
                  "Finishing an older callback must preserve a newer clock loss and its elapsed frames");
}

bool sampleCounterOrigin()
{
    TestStream test;
    if (!expect(test.open() && test.stream->start(test.error), "Could not start the fake ASIO stream"))
        return false;
    test.native.block(1000, kSampleRateValid);
    test.native.block(1192, kSampleRateValid);
    if (!expect(test.position == 192, "A forward gap on the same clock must preserve elapsed frames"))
        return false;
    test.native.block(900000, kClockSourceChanged | kSampleRateValid);
    if (!expect(test.position == 256, "A known clock switch with a forward origin must rebase the stream counter"))
        return false;
    test.native.block(900192, kSampleRateValid);
    if (!expect(test.position == 448, "Later gaps must use the new clock origin"))
        return false;
    test.native.block(0, kSampleRateValid | kClockSourceChanged, 48000.0, false);
    test.native.block(1800000, kSampleRateValid);
    return expect(test.position == 576, "A source flag without a sample position must rebase at the next valid position");
}

bool resetAndRate()
{
    {
        TestStream test;
        if (!expect(test.open(), "Could not open the fake ASIO stream"))
            return false;
        test.native.resetOnStart = true;
        if (!expect(!test.stream->start(test.error) && test.stream->needsRestart() && test.native.stops == 1,
                    "A reset during native start must stop the driver and fail the start"))
            return false;
        test.native.block(0, kSampleRateValid);
        if (!expect(test.callbacks == 0 && !test.stream->start(test.error) && test.native.releases == 0,
                    "A full reset must keep callbacks disabled and leave unloading to close"))
            return false;
    }
    TestStream test;
    if (!expect(test.open() && test.stream->start(test.error), "Could not start the fake ASIO stream"))
        return false;
    test.native.callbacks->sampleRateDidChange(44100.0);
    test.native.block(0, kSampleRateValid, 48000.0);
    return expect(test.callbacks == 0 && test.stream->needsRestart(),
                  "A confirmed rate change remains pending even if the original rate returns");
}

} // namespace

int testAsio()
{
    const uint64_t anchor = 100 * tickNanoseconds;
    const uint64_t driverTick = tickNanoseconds;
    const uint64_t anchorTick = tickWrap - 2 * tickNanoseconds;
    const uint64_t firstFrame = anchor + 3 * tickNanoseconds;
    const bool timing = expect(asioHostTime(driverTick, anchor + 8 * tickNanoseconds, anchor, anchorTick) == firstFrame &&
                               asioHostTime(driverTick, anchor + 16 * tickNanoseconds, anchor, anchorTick) == firstFrame,
                               "Host time must preserve callback delay across a timer wrap");
    const bool recovery = clockAndResync();
    const bool stalePoll = staleRatePoll();
    const bool retry = retryResyncWithoutClock();
    const bool timingRecovery = recoverDuringTimingQuery();
    const bool origin = sampleCounterOrigin();
    const bool reset = resetAndRate();
    return timing && recovery && stalePoll && retry && timingRecovery && origin && reset ? 0 : 1;
}

} // namespace detail
} // namespace Audio
END_NAMESPACE_DAF

int main() { return DAF_NAMESPACE::Audio::detail::testAsio(); }
