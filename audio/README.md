# Application audio devices

The `daf-audio` library gives an application access to audio devices independently of DGL and the
plug-in wrappers. An application selects a `DeviceType`, lists its `DeviceInfo` entries, and opens a
`Stream` with a `StreamConfig` and a callback. Device IDs are backend-specific and are suitable for
saving settings in the application. The same physical device may appear under several backends.

Use an empty device ID to resolve the current system default when opening. `pollDeviceChanges()`
reports device and default changes on the control thread. Reopen a stream with an empty ID to follow
a new default after a notice. CoreAudio also reports a changed selected default through
`needsRestart()`. A zero channel count disables that direction. Zero sample rate or
buffer size lets the backend choose. Read `Stream::info()` for the negotiated values and latency.
The supported choices in a device listing can depend on the selected direction and stream mode.

Call `open()`, `start()`, `stop()` and the destructor from the same control thread. Stop and destruction wait for
the callback to finish. The callback receives planar float buffers, a frame count and the block's
host time and sample position. Fill all output channels inside the callback. Allocate application
working buffers before starting and handle changes to the block size within their capacity. A
driver reset reported by `needsRestart()` can be handled by closing and reopening on the control
thread. `xruns()` reports the backend's detected stream overruns and underruns.

## Build and example

Link the CMake target `daf-audio`. It is enabled by default in a top-level DAF build. Set
`DAF_AUDIO=ON` when adding DAF as a subdirectory, or build and link the library with Make.

```sh
make audio
./build/audio/daf-audio-devices
./build/audio/daf-audio-devices --tone dummy
```

The example lists devices or produces a short 440 Hz tone on one chosen backend and optional device
ID. The CMake target is `daf-audio-devices` when `DAF_EXAMPLES` is enabled.

- Linux builds ALSA and PipeWire when their `pkg-config` development packages are present. PipeWire
  needs a running server and supports shared streams. ALSA exclusive mode uses a hardware PCM.
- CoreAudio uses the HAL. For microphone input, the application needs `NSMicrophoneUsageDescription`
  in its Info.plist, along with an audio-input entitlement if its signing configuration requires one.
  The first input open may return while macOS asks for permission. Retry after the permission decision.
  Separate input and output devices use a private aggregate device with the output clock.
- WASAPI supports shared and exclusive event-driven audio. The available formats and buffer periods
  depend on the endpoint and mode. Exclusive buffer hints are estimates, with actual alignment
  available in `Stream::info()` after opening the endpoint.
- To build the optional ASIO backend, provide a local Steinberg SDK with
  `-DDAF_ASIO_SDK=/path/to/asiosdk` in CMake or `DAF_ASIO_SDK=/path/to/asiosdk` in Make. The SDK
  stays in its local directory. `showControlPanel()` opens the selected driver's panel on the
  control thread. Pass its native parent window when one is available. ASIO uses one driver per
  stream. An empty ID selects the first driver in the native Windows registry view. Restart after
  a resync request. Close and reopen after a full driver reset or a format change.

## Validation

The standalone test project runs the dummy backend on every platform. On macOS and Windows it
also opens the default render endpoint, when available, and starts, stops and restarts with silence.
Supplying an ASIO SDK to the Windows test build adds the same smoke test for its default driver.
Without an SDK, the Windows test build compiles the ASIO backend against a test-only driver and
exercises its callback and restart handling.

```sh
cmake -S tests/audio-devices -B build/audio-tests
cmake --build build/audio-tests
ctest --test-dir build/audio-tests --output-on-failure
```

Run `audio-device-tests --native wasapi --exclusive` for a separate exclusive-mode smoke test.
On a machine set up for recording, `audio-device-tests --native BACKEND --duplex` opens the
default input and output together and sends silence to the output.

For hardware sign-off, exercise capture and playback together, change the default device, and
change the sample rate and buffer size while a stream is open. Unplug the selected interface and
check the change notice and recovery. Record xruns and reported latency under load. On macOS, test
microphone permission and separate input and output devices. On Windows, test WASAPI shared and
exclusive modes and an ASIO driver reset, resync and control panel.
