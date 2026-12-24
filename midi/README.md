# Standalone MIDI devices

`daf-midi` provides MIDI 1.0 input and output without a DGL dependency. Enable `DAF_MIDI` when
adding DAF as a CMake subproject, then link `daf-midi`. The Make build also provides
`make -C midi` and writes the static library under `build/midi/`.

On Linux, install `pkg-config` and the ALSA development package (`libasound2-dev`
on Debian and Ubuntu, `alsa-lib-devel` on Fedora). Run `pkg-config --modversion alsa`
before configuring or building. Without these prerequisites, both build systems
omit the ALSA backend. A build with ALSA lists `Backend::ALSA` in
`Midi::DeviceType::availableBackends()`.

Include `midi/MidiDevice.hpp`. Use `Midi::DeviceType::availableBackends()` to find the backends in
the build and `DeviceType::create()` to select one. `devices()` returns a name, ID and direction for
each endpoint. Pass the ID to `openInput()` or `openOutput()` for its direction. Store IDs for
reconnects and use the current list for display names. CoreMIDI uses its endpoint unique ID. ALSA
uses device and port identity from the sequencer. WinMM prefers the device interface identity and
can use unique capability information. WinMM omits endpoints that share the same fallback identity
from `devices()`. These endpoints need distinct device names or driver-provided identifiers to be
enumerated and opened reliably.

Call `pollDeviceChanges()` on the control thread to compare the current list with the last successful
scan. Check the error string to distinguish a failed scan from an unchanged list. Re-enumerate and
reopen a disconnected port. An endpoint can outlive the `DeviceType` that opened it.

On macOS, CoreMIDI updates the device list of a process on the thread that made its first CoreMIDI client,
and calls the notification functions of all its clients there. If the main thread of an AppKit application
uses `DeviceType` first, after it made its `NSApplication`, that is the main thread. Otherwise DAF starts a
thread for it, so the application needs no run loop. CoreMIDI then calls the notification functions of the
application and of other libraries on that thread as well. If those need the main thread, make the first scan
there after creating the `NSApplication`, or create their CoreMIDI client there before DAF's. When another
library made the first client, the list only stays current while that library's thread runs its run loop. A
plug-in that has used `daf-midi` stays loaded until its host ends, as CoreMIDI can still call it after it
closed everything.

`needsReconnect()` of a WinMM input asks the driver, at most twice a second, because Windows MIDI
Services does not close the input of a device that is gone.

`Input::read()` drains complete messages on a single consumer thread. Native input copies into a
bounded queue. The reader does the decoding and can allocate, so run it on a consumer thread outside
the audio callback. `Message::hostTimeNs` uses the monotonic clock returned by `Midi::hostTimeNs()`.
CoreMIDI and WinMM use native input timestamps when available. ALSA timestamps at sequencer receipt.
`droppedPackets()` reports packet loss. A loss discards partial decoding state before the next packet.
WinMM can discard SysEx bytes without reporting an error when it runs out of capture buffers.
The loss count includes observed drops only.
The decoder expands running status and supplies the end byte for an implicitly terminated SysEx.

`Output::send()` queues one complete wire message with a status byte. Supply a host time in
nanoseconds to schedule it, or zero to send it as soon as possible. A worker sends each message, usually
within a millisecond or two of its time. Ordinary threads often wake up 10 ms late on Windows and macOS,
so the worker has a high-resolution timer on Windows and a real-time policy on macOS. Windows has such
timers since Windows 10 version 1803, and older versions remain up to 16 ms late. A native send failure
sets `needsReconnect()` and is reported on the next `send()`. An output close discards queued messages.
WinMM reports a driver's `MOM_CLOSE` through `needsReconnect()` even on an idle port. Subsequent
sends fail until the port is reopened. Waiting for a free SysEx buffer and retrying a busy driver
share one deadline of two seconds plus the MIDI wire time of outstanding SysEx buffers. If progress
stops, the port requires reconnection. If a driver is sending synchronously, the library retains the
port in the background until that call returns.

Both directions support SysEx messages up to 65,536 bytes including the start and end bytes.
For ALSA input this limit applies to the reassembled message. Individual variable-length events
must fit in the kernel sequencer's receive pool. Send large SysEx messages as several smaller
events, for example in 1,024-byte fragments.

## Sending whole blocks

Use `output->sendBatch(stream, messages, error)` for a block of `Midi::Message` objects. Each
open output has `Midi::outputQueueCapacity` (256) slots shared by all streams and single sends.
Each message takes one slot, including SysEx. The worker frees a slot when it takes the message.
Both send calls can allocate and lock. Use a pump or control thread outside the audio callback.

- `BatchResult::Queued` means the entire batch was copied into the queue. An empty batch on a
  healthy port succeeds. A later device failure or close can still interrupt delivery.
- `BatchResult::QueueFull` means nothing was queued. Retain the whole block and retry when space
  becomes available, before sending another block from the same stream. Bound retries on the
  pump thread so that disconnects and shutdown can still be handled.
- `BatchResult::Rejected` means nothing was queued and waiting for space will not help. Check
  `error` for an invalid message, a batch larger than 256 messages or a port error.
  Close and reopen the output if `needsReconnect()` is true.

DAF sorts each batch by timestamp, using one submission time for all zero timestamps. It then
raises any deadline earlier than that stream's last queued deadline to match it. For example,
sustain down at 51 ms followed by a new block with sustain up at 50 ms delivers both at 51 ms,
down first. Different streams and individual `send()` calls share the queue in timestamp order.
Equal deadlines keep submission order, including the order within a batch after sorting. Only
pending messages can be reordered.

The Studio adapter should pass a stable integer per producer on each destination, convert the
block time and sample offsets to host nanoseconds, and submit blocks in producer order. Keep
the audio callback's whole-block handoff to the pump. The adapter owns backpressure, the retry
budget, and recovery of note and controller state after a failed delivery or reopen.

## Tests

```sh
cmake -S tests/midi-devices -B build/midi-tests -DCMAKE_BUILD_TYPE=Release
cmake --build build/midi-tests --config Release
ctest --test-dir build/midi-tests -C Release --output-on-failure
```

The shared tests cover decoding, queue loss, scheduling and error propagation. Linux and macOS also
exercise virtual endpoints. On macOS, `midi-coremidi-changes` has another process add and remove a
device, for applications with and without a run loop and after a host has closed a plug-in. On Linux,
`ctest --test-dir build/midi-tests -C Release -N` should list `midi-alsa-virtual` when the ALSA
development dependency was found. That test requires access to `/dev/snd/seq` and skips when the ALSA
sequencer is unavailable. On Windows, `midi-winmm-injected` replaces the WinMM driver.
`midi-winmm-loopback` has Windows MIDI Services make a pair of loopback endpoints, sends notes, a
scheduled note and SysEx messages of up to 65,536 bytes through them, removes and recreates them, and
reopens them by saved ID. It skips on a version of Windows without that service.

For hardware sign-off, connect the MIDI output of a device to its input with a cable and run `midi-cable`,
which the commands above build. `ctest` does not run it. Without arguments it lists the ports, and a part
of the device's name is enough to select it:

```sh
build/midi-tests/midi-cable                       # list the ports
build/midi-tests/midi-cable UMC1820               # messages, large SysEx, scheduled notes, reopening
build/midi-tests/midi-cable UMC1820 unplug        # unplug the device and plug it in again when asked
build/midi-tests/midi-cable UMC1820 unplug sysex  # the same in the middle of a large SysEx message
```

With Visual Studio the program is in `build/midi-tests/Release`. Close other programs that use the
device. Record the result separately from the automated tests.
