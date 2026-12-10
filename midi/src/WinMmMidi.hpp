// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC
#pragma once

#include "MidiBackends.hpp"

#ifndef NOMINMAX
# define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>

START_NAMESPACE_DAF
namespace Midi {
namespace detail {

// WinMM entry points used by the transport. Tests can replace them without a MIDI driver.
struct WinMmApi {
    decltype(&midiInGetNumDevs) inputCount = midiInGetNumDevs;
    decltype(&midiOutGetNumDevs) outputCount = midiOutGetNumDevs;
    decltype(&midiInGetDevCapsW) inputCaps = midiInGetDevCapsW;
    decltype(&midiOutGetDevCapsW) outputCaps = midiOutGetDevCapsW;
    decltype(&midiInMessage) inputMessage = midiInMessage;
    decltype(&midiOutMessage) outputMessage = midiOutMessage;
    decltype(&midiInOpen) inputOpen = midiInOpen;
    decltype(&midiInPrepareHeader) inputPrepare = midiInPrepareHeader;
    decltype(&midiInAddBuffer) inputAdd = midiInAddBuffer;
    decltype(&midiInStart) inputStart = midiInStart;
    decltype(&midiInReset) inputReset = midiInReset;
    decltype(&midiInUnprepareHeader) inputUnprepare = midiInUnprepareHeader;
    decltype(&midiInClose) inputClose = midiInClose;
    decltype(&midiOutOpen) outputOpen = midiOutOpen;
    decltype(&midiOutPrepareHeader) outputPrepare = midiOutPrepareHeader;
    decltype(&midiOutShortMsg) outputShort = midiOutShortMsg;
    decltype(&midiOutLongMsg) outputLong = midiOutLongMsg;
    decltype(&midiOutReset) outputReset = midiOutReset;
    decltype(&midiOutUnprepareHeader) outputUnprepare = midiOutUnprepareHeader;
    decltype(&midiOutClose) outputClose = midiOutClose;
};

std::unique_ptr<DeviceType> makeWinMmMidi(const WinMmApi& api);

} // namespace detail
} // namespace Midi
END_NAMESPACE_DAF
