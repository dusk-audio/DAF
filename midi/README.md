# Standalone MIDI devices

`daf-midi` provides MIDI 1.0 input and output without a DGL dependency. Enable `DAF_MIDI` when
adding DAF as a CMake subproject, then link `daf-midi`. The Make build also provides
`make -C midi` and writes the static library under `build/midi/`.

Include `midi/MidiDevice.hpp`. Use `Midi::DeviceType::availableBackends()` to find the backends in
the build and `DeviceType::create()` to select one. `devices()` returns a name, ID and direction for
each endpoint. Pass the ID to `openInput()` or `openOutput()` for its direction. Store IDs for
reconnects and use the current list for display names. CoreMIDI uses its endpoint unique ID. ALSA
uses device and port identity from the sequencer. WinMM prefers the device interface identity and
can use unique capability information. Identical fallback identities require distinct device names
or driver-provided identifiers to open them reliably.

Call `pollDeviceChanges()` on the control thread to compare the current list with the last successful
scan. Check the error string to distinguish a failed scan from an unchanged list. Re-enumerate and
reopen a disconnected port. An endpoint can outlive the `DeviceType` that opened it.

`Input::read()` drains complete messages on a single consumer thread. Native input copies into a
bounded queue. The reader does the decoding and can allocate, so run it on a consumer thread outside
the audio callback. `Message::hostTimeNs` uses the monotonic clock returned by `Midi::hostTimeNs()`.
CoreMIDI and WinMM use native input timestamps when available. ALSA timestamps at sequencer receipt.
`droppedPackets()` reports packet loss. A loss discards partial decoding state before the next packet.
The decoder expands running status and supplies the end byte for an implicitly terminated SysEx.

`Output::send()` queues one complete wire message with a status byte. Supply a host time in
nanoseconds to schedule it, or zero to send it as soon as possible. Output uses a worker and is
scheduled with the host's thread and timer precision. A native send failure sets `needsReconnect()`
and is reported on the next `send()`. An output close discards queued messages. Both directions
support SysEx messages up to 65,536 bytes including the start and end bytes.

## Tests

```sh
cmake -S tests/midi-devices -B build/midi-tests
cmake --build build/midi-tests
ctest --test-dir build/midi-tests --output-on-failure
```

The shared tests cover decoding, queue loss, scheduling and error propagation. Linux and macOS
also exercise virtual endpoints. The Linux test requires access to `/dev/snd/seq` and skips when
the ALSA sequencer is unavailable. The Windows test injects a WinMM driver.

For Windows loopback sign-off, connect a virtual output to an input, verify a note and a fragmented
SysEx message, then remove and recreate the endpoint and reopen by saved ID. For hardware sign-off,
repeat with a physical MIDI connection and unplug the device during input and output. Record those
results separately from the injected driver tests.
