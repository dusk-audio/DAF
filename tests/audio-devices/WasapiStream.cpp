// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC
#include "../../audio/src/WasapiAudio.cpp"

#include <iostream>

namespace {

using namespace DAF_NAMESPACE::Audio;
using namespace DAF_NAMESPACE::Audio::detail;

struct Fixture {
    Event stopped;
    Event processed;
    HRESULT result = S_OK;
    unsigned starts = 0, stops = 0, calls = 0;
};

Fixture* fixture = nullptr;

// Drive the real command and event loop without opening any hardware.
struct TestEndpoint {
    explicit TestEndpoint(bool) {}
    struct Port { Event ready; } output, input;
    const bool render = true, capture = false;
    StreamInfo info;

    HRESULT open(const StreamConfig&, const char*&) { return S_OK; }
    HRESULT start()
    {
        ++fixture->starts;
        SetEvent(output.ready.handle);
        return S_OK;
    }
    HRESULT processReadyBuffers(bool, bool, Callback, std::atomic<uint64_t>&)
    {
        if (++fixture->calls == 1 && FAILED(fixture->result))
        {
            // Another ready event must be serviced only for a recoverable error.
            SetEvent(output.ready.handle);
            return fixture->result;
        }
        SetEvent(fixture->processed.handle);
        return S_OK;
    }
    bool stop()
    {
        ++fixture->stops;
        SetEvent(fixture->stopped.handle);
        return false; // The endpoints themselves never report invalidation on stop.
    }
};

bool check(Fixture& state, const HRESULT result)
{
    fixture = &state;
    state.result = result;
    WasapiStream<TestEndpoint> stream({}, {});
    std::string error;
    if (!stream.open(error) || !stream.start(error))
        return false;
    const bool terminal = FAILED(result) && result != AUDCLNT_E_BUFFER_ERROR;
    if (WaitForSingleObject(terminal ? state.stopped.handle : state.processed.handle, 3000) != WAIT_OBJECT_0 ||
        stream.needsRestart() != terminal)
        return false;
    stream.stop();
    if (stream.needsRestart() != terminal || state.stops != 1 || stream.xruns() != (FAILED(result) ? 1u : 0u))
        return false;
    if (terminal)
        return !stream.start(error) && error == errorMessage("could not start the stream", result) &&
               state.starts == 1 && state.calls == 1 && stream.needsRestart();
    if (!stream.start(error) || WaitForSingleObject(state.processed.handle, 3000) != WAIT_OBJECT_0)
        return false;
    stream.stop();
    return state.starts == 2 && state.stops == 2 && state.calls == (FAILED(result) ? 3u : 2u) &&
           !stream.needsRestart();
}

// The failure is injected only on the first call. Reopening the same endpoint
// should resume processing with a clean restart flag and xrun counter.
bool reopen(Fixture& state)
{
    WasapiStream<TestEndpoint> stream({}, {});
    std::string error;
    if (!stream.open(error) || !stream.start(error) ||
        WaitForSingleObject(state.processed.handle, 3000) != WAIT_OBJECT_0)
        return false;
    stream.stop();
    return !stream.needsRestart() && !stream.xruns() &&
           state.starts == 2 && state.calls == 2 && state.stops == 2;
}

} // namespace

int main()
{
    for (const HRESULT result : {E_FAIL, AUDCLNT_E_SERVICE_NOT_RUNNING, AUDCLNT_E_DEVICE_INVALIDATED,
                                 AUDCLNT_E_BUFFER_ERROR, S_OK})
    {
        Fixture state;
        if (!check(state, result) || (FAILED(result) && result != AUDCLNT_E_BUFFER_ERROR && !reopen(state)))
        {
            std::cerr << "Unexpected WASAPI recovery state for HRESULT " << result << '\n';
            return 1;
        }
    }
    return 0;
}
