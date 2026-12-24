/*
 * DISTRHO Plugin Framework (DPF)
 * Copyright (C) 2012-2024 Filipe Coelho <falktx@falktx.com>
 *
 * Permission to use, copy, modify, and/or distribute this software for any purpose with
 * or without fee is hereby granted, provided that the above copyright notice and this
 * permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES WITH REGARD
 * TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS. IN
 * NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL
 * DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER
 * IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN
 * CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#ifndef DAF_PLUGIN_INTERNAL_HPP_INCLUDED
#define DAF_PLUGIN_INTERNAL_HPP_INCLUDED

#include "../DafPlugin.hpp"

#ifdef DAF_PLUGIN_TARGET_VST3
# include "DafPluginVST.hpp"
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>

#if DAF_PLUGIN_WANT_REMOTE_CONTROLS
# include <vector>
#endif

START_NAMESPACE_DAF

// -----------------------------------------------------------------------
// Maximum values

static const uint32_t kMaxMidiEvents = 512;

// -----------------------------------------------------------------------
// Static data, see DafPlugin.cpp

extern uint32_t    d_nextBufferSize;
extern double      d_nextSampleRate;
extern const char* d_nextBundlePath;
extern bool        d_nextPluginIsDummy;
extern bool        d_nextPluginIsSelfTest;
extern bool        d_nextCanRequestParameterValueChanges;

// -----------------------------------------------------------------------
// DSP callbacks

typedef bool (*writeMidiFunc) (void* ptr, const MidiEvent& midiEvent);
typedef bool (*requestParameterValueChangeFunc) (void* ptr, uint32_t index, float value);
typedef bool (*updateStateValueFunc) (void* ptr, const char* key, const char* value);

// -----------------------------------------------------------------------
// Helpers

struct AudioPortWithBusId : AudioPort {
    uint32_t busId;

    AudioPortWithBusId()
        : AudioPort(),
          busId(0) {}
};

struct PortGroupWithId : PortGroup {
    uint32_t groupId;

    PortGroupWithId()
        : PortGroup(),
          groupId(kPortGroupNone) {}
};

static inline
void fillInPredefinedPortGroupData(const uint32_t groupId, PortGroup& portGroup)
{
    switch (groupId)
    {
    case kPortGroupNone:
        portGroup.name.clear();
        portGroup.symbol.clear();
        break;
    case kPortGroupMono:
        portGroup.name = "Mono";
        portGroup.symbol = "daf_mono";
        break;
    case kPortGroupStereo:
        portGroup.name = "Stereo";
        portGroup.symbol = "daf_stereo";
        break;
    }
}

static inline
void d_strncpy(char* const dst, const char* const src, const size_t length)
{
    DAF_SAFE_ASSERT_RETURN(length > 0,);

    if (const size_t len = std::min(std::strlen(src), length-1U))
    {
        std::memcpy(dst, src, len);
        dst[len] = '\0';
    }
    else
    {
        dst[0] = '\0';
    }
}

template<typename T>
static inline
void snprintf_t(char* const dst, const T value, const char* const format, const size_t size)
{
    DAF_SAFE_ASSERT_RETURN(size > 0,);
    std::snprintf(dst, size-1, format, value);
    dst[size-1] = '\0';
}

static inline
void snprintf_f32(char* const dst, const float value, const size_t size)
{
    return snprintf_t<float>(dst, value, "%f", size);
}

static inline
void snprintf_f32(char* const dst, const double value, const size_t size)
{
    return snprintf_t<double>(dst, value, "%f", size);
}

// Value text for a parameter without enum labels or custom text, which hosts show
// in automation lanes and generic editors. "%f" printed float noise there
// ("100.000000", "0.000001" for a default of 0): keep three decimals below 10,
// two below 100 and one above, then drop trailing zeros, the bare point and the
// sign of a zero. The decimals also resolve a ten-thousandth of the parameter's
// range, so a small range (0..0.001) never shows a real value as 0, nor does a
// host type it back that way.
static inline
void snprintf_param_value(char* const dst, const double value, const double rangeMin, const double rangeMax,
                          const size_t size)
{
    DAF_SAFE_ASSERT_RETURN(size > 0,);
    if (! d_isFinite(value))
        return snprintf_t<double>(dst, value, "%g", size);
    const double magnitude = std::fabs(value);
    int decimals = magnitude >= 100.0 ? 1 : magnitude >= 10.0 ? 2 : 3;
    const double span = std::fabs(rangeMax - rangeMin);
    if (span > 0.0 && d_isFinite(span))
        decimals = std::max(decimals, std::min(9, static_cast<int>(std::ceil(-std::log10(span * 1.0e-4) - 1.0e-9))));
    std::snprintf(dst, size, "%.*f", decimals, value);
    char* const point = dst + std::strspn(dst, "-0123456789");
    if (*point != '\0')
    {
        // printf follows LC_NUMERIC, which a host may set to its user's language: the separator is then a comma, or one
        // of more than one byte. The text has a point in its place.
        const char* const fraction = point + std::strcspn(point, "0123456789");
        *point = '.';
        std::memmove(point + 1, fraction, std::strlen(fraction) + 1);
        char* end = point + std::strlen(point) - 1;
        while (end > point && *end == '0')
            *end-- = '\0';
        if (end == point)
            *end = '\0';
    }
    if (std::strcmp(dst, "-0") == 0)
        std::strcpy(dst, "0");
}

// Puts the unit of a parameter behind the number in `text`, if there is room for both.
static inline
void append_param_unit(char* const text, const String& unit, const size_t size) noexcept
{
    const size_t used = std::strlen(text);
    if (unit.isEmpty() || used + 1 + unit.length() >= size)
        return;
    text[used] = ' ';
    std::memcpy(text + used + 1, unit.buffer(), unit.length() + 1);
}

// The number a text starts with, behind any spaces, and the text that follows it. False when it starts with none.
// Not strtod(), which follows LC_NUMERIC as printf does: the decimals are behind a point, a comma or the Arabic
// separator, whichever of them the process has. As exact as strtod() for up to 15 digits.
static inline
bool parse_leading_number(const char* text, double& number, const char*& rest) noexcept
{
    const auto isDigit = [](const char c) noexcept { return c >= '0' && c <= '9'; };

    while (*text == ' ' || *text == '\t')
        ++text;

    const bool negative = *text == '-';
    if (*text == '-' || *text == '+')
        ++text;

    uint64_t digits = 0;
    int exponent = 0;
    bool any = false;
    const auto readDigits = [&](const int step) noexcept {
        for (; isDigit(*text); ++text)
        {
            any = true;
            // past 18 digits a further one is too small to matter
            if (digits < 100000000000000000ull)
            {
                digits = digits * 10 + static_cast<uint64_t>(*text - '0');
                exponent -= step;
            }
            else
            {
                exponent += 1 - step;
            }
        }
    };

    readDigits(0);
    const size_t separator = *text == '.' || *text == ',' ? 1 : std::strncmp(text, "\xD9\xAB", 2) == 0 ? 2 : 0;
    if (separator != 0 && (any || isDigit(text[separator])))
    {
        text += separator;
        readDigits(1);
    }
    if (! any)
        return false;

    if (*text == 'e' || *text == 'E')
    {
        const char* power = text + 1;
        const bool down = *power == '-';
        if (*power == '-' || *power == '+')
            ++power;
        if (isDigit(*power))
        {
            int value = 0;
            for (; isDigit(*power); ++power)
                value = std::min(value * 10 + (*power - '0'), 9999);
            exponent += down ? -value : value;
            text = power;
        }
    }

    // a power of ten up to 10^22 is exact, and so is the quotient or the product but for its one rounding
    double scale = 1.0;
    for (int i = std::min(std::abs(exponent), 400); i > 0; --i)
        scale *= 10.0;
    number = static_cast<double>(digits);
    if (digits != 0)
        number = exponent < 0 ? number / scale : number * scale;
    if (negative)
        number = -number;
    rest = text;
    return d_isFinite(number);
}

// Whether a text is how a label starts, or with `whole` all of it, without regard to spaces and to the case of ASCII.
static inline
bool matches_param_label(const char* text, const char* label, const bool whole) noexcept
{
    const auto lower = [](const char c) noexcept { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 'a' - 'A') : c; };

    for (;; ++text, ++label)
    {
        while (*text == ' ' || *text == '\t')
            ++text;
        while (*label == ' ' || *label == '\t')
            ++label;
        if (*text == '\0')
            return ! whole || *label == '\0';
        if (lower(*text) != lower(*label))
            return false;
    }
}

// The value a text typed into a host names, for a parameter without text of its own. That is the value of one of its
// labels: to the letter, then as matches_param_label() reads it, then by the number both start with ("4" for "4:1";
// for "10 ms" also "10" and "10 m" but not "10 s"). Failing that it is the number itself, or the end of the range it is
// past. If the parameter takes its labelled values only, a number is a value only within the range, and only where no
// label starts with the number of another value than its own. False when the text names no value: the host keeps the
// one it has.
static inline
bool parse_param_value(const char* const text, const ParameterEnumerationValues& enumValues,
                       const ParameterRanges& ranges, const bool isInteger, double& value) noexcept
{
    for (uint32_t i = 0; i < enumValues.count; ++i)
    {
        if (enumValues.values[i].label != text)
            continue;
        value = enumValues.values[i].value;
        return true;
    }
    for (uint32_t i = 0; i < enumValues.count; ++i)
    {
        if (! matches_param_label(text, enumValues.values[i].label, true))
            continue;
        value = enumValues.values[i].value;
        return true;
    }

    double number;
    const char* unit;
    if (! parse_leading_number(text, number, unit))
        return false;

    bool numbered = false;
    for (uint32_t i = 0; i < enumValues.count; ++i)
    {
        double labelNumber;
        const char* labelUnit;
        if (! parse_leading_number(enumValues.values[i].label, labelNumber, labelUnit))
            continue;
        numbered = numbered || d_isNotEqual(static_cast<float>(labelNumber), enumValues.values[i].value);
        if (d_isNotEqual(number, labelNumber) || ! matches_param_label(unit, labelUnit, false))
            continue;
        value = enumValues.values[i].value;
        return true;
    }
    // compared as floats, which the parameter's own values are: 0.7 is past a range that ends at 0.7f otherwise
    const float plain = static_cast<float>(number);
    if (enumValues.count != 0 && enumValues.restrictedMode && (numbered || plain < ranges.min || plain > ranges.max))
        return false;

    const double min = ranges.min, max = ranges.max;
    value = std::max(min, std::min(max, isInteger ? std::round(number) : number));
    return true;
}

static inline
void snprintf_i32(char* const dst, const int32_t value, const size_t size)
{
    return snprintf_t<int32_t>(dst, value, "%d", size);
}

static inline
void snprintf_u32(char* const dst, const uint32_t value, const size_t size)
{
    return snprintf_t<uint32_t>(dst, value, "%u", size);
}

// -----------------------------------------------------------------------
// Bar, beat and tick from a host position in quarter notes and a time signature, the form VST2 and VST3
// report it in. A beat is the time signature's denominator, so a 7/8 bar is 3.5 quarter notes long and has
// seven beats. Before the song start the bar is 0 or less, counted back from bar 1 in whole bars, so a
// pre-roll reads as the bars before the first one. bbt.ticksPerBeat must be set; barStartTick is left to
// the caller. Returns false and leaves bbt alone for a position that is not finite, a time signature that is
// not positive, or a bar outside int32_t.

static inline
bool fillBarBeatTickFromQuarters(TimePosition::BarBeatTick& bbt, const double quarters,
                                 const int32_t numerator, const int32_t denominator) noexcept
{
    if (numerator <= 0 || denominator <= 0 || ! d_isFinite(quarters))
        return false;

    const double quartersPerBar = numerator * 4.0 / denominator;

    // std::fmod is exact, so the position in the bar and the bar it is in always agree; flooring the
    // quotient instead could round up across a bar line and put the last tick of a bar in the next one.
    double inBar = std::fmod(quarters, quartersPerBar);
    double bar = std::round((quarters - inBar) / quartersPerBar);
    if (inBar < 0.0)
    {
        inBar += quartersPerBar;
        bar -= 1.0;
    }

    double beats = inBar * denominator / 4.0;
    if (! (beats < numerator)) // a remainder within rounding of a whole bar is the next bar's start
    {
        beats = 0.0;
        bar += 1.0;
    }
    if (! (std::abs(bar) < 2147483646.0))
        return false;

    const double beat = std::floor(beats);
    bbt.valid       = true;
    bbt.bar         = static_cast<int32_t>(bar) + 1;
    bbt.beat        = static_cast<int32_t>(beat) + 1;
    bbt.tick        = (beats - beat) * bbt.ticksPerBeat;
    bbt.beatsPerBar = static_cast<float>(numerator);
    bbt.beatType    = static_cast<float>(denominator);
    return true;
}

// -----------------------------------------------------------------------
// Plugin private data

struct Plugin::PrivateData {
    const bool canRequestParameterValueChanges;
    const bool isDummy;
    const bool isSelfTest;
    bool isProcessing;

#if DAF_PLUGIN_NUM_INPUTS+DAF_PLUGIN_NUM_OUTPUTS > 0
    AudioPortWithBusId* audioPorts;
#endif

    uint32_t   parameterCount;
    uint32_t   parameterOffset;
    Parameter* parameters;

    uint32_t         portGroupCount;
    PortGroupWithId* portGroups;

#if DAF_PLUGIN_WANT_PROGRAMS
    uint32_t programCount;
    String*  programNames;
#endif

#if DAF_PLUGIN_WANT_STATE
    uint32_t stateCount;
    State*   states;
#endif

#if DAF_PLUGIN_WANT_REMOTE_CONTROLS
    // Filled once by the exporter from Plugin::initRemoteControlPage() and only read after that.
    uint32_t           remoteControlPageCount;
    RemoteControlPage* remoteControlPages;
#endif

#if DAF_PLUGIN_WANT_LATENCY
    // Written by setLatency() from wherever the plugin calls it (run() included) and read by wrappers on the main
    // thread (the AU wrapper's latency watch, a host reading the latency it was told of) as well as the audio
    // thread: relaxed atomics, as for tail below.
    std::atomic<uint32_t> latency;
#endif

#if DAF_PLUGIN_WANT_TAIL
    // Written by setTail() from wherever the plugin calls it (run() included) and
    // read by wrappers on the main thread as well as the audio thread
    // (clap_plugin_tail::get is [main-thread, audio-thread]); relaxed atomics keep
    // that a defined, tear-free exchange of one value.
    std::atomic<uint32_t> tail;
#endif

#if DAF_PLUGIN_WANT_TIMEPOS
    TimePosition timePosition;
#endif

    // Callbacks
    void*         callbacksPtr;
    writeMidiFunc writeMidiCallbackFunc;
    requestParameterValueChangeFunc requestParameterValueChangeCallbackFunc;
    updateStateValueFunc updateStateValueCallbackFunc;

    uint32_t bufferSize;
    double   sampleRate;
    char*    bundlePath;

    PrivateData() noexcept
        : canRequestParameterValueChanges(d_nextCanRequestParameterValueChanges),
          isDummy(d_nextPluginIsDummy),
          isSelfTest(d_nextPluginIsSelfTest),
          isProcessing(false),
#if DAF_PLUGIN_NUM_INPUTS+DAF_PLUGIN_NUM_OUTPUTS > 0
          audioPorts(nullptr),
#endif
          parameterCount(0),
          parameterOffset(0),
          parameters(nullptr),
          portGroupCount(0),
          portGroups(nullptr),
#if DAF_PLUGIN_WANT_PROGRAMS
          programCount(0),
          programNames(nullptr),
#endif
#if DAF_PLUGIN_WANT_STATE
          stateCount(0),
          states(nullptr),
#endif
#if DAF_PLUGIN_WANT_REMOTE_CONTROLS
          remoteControlPageCount(0),
          remoteControlPages(nullptr),
#endif
#if DAF_PLUGIN_WANT_LATENCY
          latency(0),
#endif
#if DAF_PLUGIN_WANT_TAIL
          tail(0),
#endif
          callbacksPtr(nullptr),
          writeMidiCallbackFunc(nullptr),
          requestParameterValueChangeCallbackFunc(nullptr),
          updateStateValueCallbackFunc(nullptr),
          bufferSize(d_nextBufferSize),
          sampleRate(d_nextSampleRate),
          bundlePath(d_nextBundlePath != nullptr ? strdup(d_nextBundlePath) : nullptr)
    {
        DAF_SAFE_ASSERT(bufferSize != 0);
        DAF_SAFE_ASSERT(d_isNotZero(sampleRate));

#if defined(DAF_PLUGIN_TARGET_DSSI) || defined(DAF_PLUGIN_TARGET_LV2)
        parameterOffset += DAF_PLUGIN_NUM_INPUTS + DAF_PLUGIN_NUM_OUTPUTS;
# if DAF_PLUGIN_WANT_LATENCY
        parameterOffset += 1;
# endif
#endif

#ifdef DAF_PLUGIN_TARGET_LV2
# if (DAF_PLUGIN_WANT_MIDI_INPUT || DAF_PLUGIN_WANT_STATE || DAF_PLUGIN_WANT_TIMEPOS)
        parameterOffset += 1;
# endif
# if (DAF_PLUGIN_WANT_MIDI_OUTPUT || DAF_PLUGIN_WANT_STATE)
        parameterOffset += 1;
# endif
#endif

#ifdef DAF_PLUGIN_TARGET_VST3
        parameterOffset += kVst3InternalParameterCount;
#endif
    }

    ~PrivateData() noexcept
    {
#if DAF_PLUGIN_NUM_INPUTS+DAF_PLUGIN_NUM_OUTPUTS > 0
        if (audioPorts != nullptr)
        {
            delete[] audioPorts;
            audioPorts = nullptr;
        }
#endif

        if (parameters != nullptr)
        {
            delete[] parameters;
            parameters = nullptr;
        }

        if (portGroups != nullptr)
        {
            delete[] portGroups;
            portGroups = nullptr;
        }

#if DAF_PLUGIN_WANT_PROGRAMS
        if (programNames != nullptr)
        {
            delete[] programNames;
            programNames = nullptr;
        }
#endif

#if DAF_PLUGIN_WANT_STATE
        if (states != nullptr)
        {
            delete[] states;
            states = nullptr;
        }
#endif

#if DAF_PLUGIN_WANT_REMOTE_CONTROLS
        if (remoteControlPages != nullptr)
        {
            delete[] remoteControlPages;
            remoteControlPages = nullptr;
        }
#endif

        if (bundlePath != nullptr)
        {
            std::free(bundlePath);
            bundlePath = nullptr;
        }
    }

#if DAF_PLUGIN_WANT_MIDI_OUTPUT
    bool writeMidiCallback(const MidiEvent& midiEvent)
    {
        if (writeMidiCallbackFunc != nullptr)
            return writeMidiCallbackFunc(callbacksPtr, midiEvent);

        return false;
    }
#endif

#if DAF_PLUGIN_WANT_PARAMETER_VALUE_CHANGE_REQUEST
    bool requestParameterValueChangeCallback(const uint32_t index, const float value)
    {
        if (requestParameterValueChangeCallbackFunc != nullptr)
            return requestParameterValueChangeCallbackFunc(callbacksPtr, index, value);

        return false;
    }
#endif

#if DAF_PLUGIN_WANT_STATE
    bool updateStateValueCallback(const char* const key, const char* const value)
    {
        DAF_SAFE_ASSERT_RETURN(key != nullptr && key[0] != '\0', false);
        DAF_SAFE_ASSERT_RETURN(value != nullptr, false);

        if (updateStateValueCallbackFunc != nullptr)
            return updateStateValueCallbackFunc(callbacksPtr, key, value);

        return false;
    }
#endif
};

// -----------------------------------------------------------------------
// Plugin exporter class

class PluginExporter
{
public:
    PluginExporter(void* const callbacksPtr,
                   const writeMidiFunc writeMidiCall,
                   const requestParameterValueChangeFunc requestParameterValueChangeCall,
                   const updateStateValueFunc updateStateValueCall)
        : fPlugin(createPlugin()),
          fData((fPlugin != nullptr) ? fPlugin->pData : nullptr),
          fIsActive(false)
    {
        DAF_SAFE_ASSERT_RETURN(fPlugin != nullptr,);
        DAF_SAFE_ASSERT_RETURN(fData != nullptr,);

#if DAF_PLUGIN_NUM_INPUTS+DAF_PLUGIN_NUM_OUTPUTS > 0
        {
            uint32_t j=0;
# if DAF_PLUGIN_NUM_INPUTS > 0
            for (uint32_t i=0; i < DAF_PLUGIN_NUM_INPUTS; ++i, ++j)
                fPlugin->initAudioPort(true, i, fData->audioPorts[j]);
# endif
# if DAF_PLUGIN_NUM_OUTPUTS > 0
            for (uint32_t i=0; i < DAF_PLUGIN_NUM_OUTPUTS; ++i, ++j)
                fPlugin->initAudioPort(false, i, fData->audioPorts[j]);
# endif
        }
#endif // DAF_PLUGIN_NUM_INPUTS+DAF_PLUGIN_NUM_OUTPUTS > 0

        for (uint32_t i=0, count=fData->parameterCount; i < count; ++i)
            fPlugin->initParameter(i, fData->parameters[i]);

        {
            std::set<uint32_t> portGroupIndices;

#if DAF_PLUGIN_NUM_INPUTS+DAF_PLUGIN_NUM_OUTPUTS > 0
            for (uint32_t i=0; i < DAF_PLUGIN_NUM_INPUTS+DAF_PLUGIN_NUM_OUTPUTS; ++i)
                portGroupIndices.insert(fData->audioPorts[i].groupId);
#endif
            for (uint32_t i=0, count=fData->parameterCount; i < count; ++i)
                portGroupIndices.insert(fData->parameters[i].groupId);

            portGroupIndices.erase(kPortGroupNone);

            if (const uint32_t portGroupSize = static_cast<uint32_t>(portGroupIndices.size()))
            {
                fData->portGroups = new PortGroupWithId[portGroupSize];
                fData->portGroupCount = portGroupSize;

                uint32_t index = 0;
                for (std::set<uint32_t>::iterator it = portGroupIndices.begin(); it != portGroupIndices.end(); ++it, ++index)
                {
                    PortGroupWithId& portGroup(fData->portGroups[index]);
                    portGroup.groupId = *it;

                    if (portGroup.groupId < portGroupSize)
                        fPlugin->initPortGroup(portGroup.groupId, portGroup);
                    else
                        fillInPredefinedPortGroupData(portGroup.groupId, portGroup);
                }
            }
        }

#if DAF_PLUGIN_WANT_PROGRAMS
        for (uint32_t i=0; i < fData->programCount; ++i)
            fPlugin->initProgramName(i, fData->programNames[i]);
#endif

#if DAF_PLUGIN_WANT_STATE
        for (uint32_t i=0; i < fData->stateCount; ++i)
            fPlugin->initState(i, fData->states[i]);
#endif

#if DAF_PLUGIN_WANT_REMOTE_CONTROLS
        initRemoteControlPages();
#endif

#if defined(DAF_RUNTIME_TESTING) && defined(__GNUC__) && !defined(__clang__)
        /* Run-time testing build.
         * Verify that virtual functions are overridden if parameters, programs or states are in use.
         * This does not work on all compilers, but we use it purely as informational check anyway. */
        if (fData->parameterCount != 0)
        {
            if ((void*)(fPlugin->*(&Plugin::initParameter)) == (void*)&Plugin::initParameter)
            {
                d_stderr2("DAF warning: Plugins with parameters must implement `initParameter`");
                abort();
            }
            if ((void*)(fPlugin->*(&Plugin::getParameterValue)) == (void*)&Plugin::getParameterValue)
            {
                d_stderr2("DAF warning: Plugins with parameters must implement `getParameterValue`");
                abort();
            }
            if ((void*)(fPlugin->*(&Plugin::setParameterValue)) == (void*)&Plugin::setParameterValue)
            {
                d_stderr2("DAF warning: Plugins with parameters must implement `setParameterValue`");
                abort();
            }
        }

# if DAF_PLUGIN_WANT_PROGRAMS
        if (fData->programCount != 0)
        {
            if ((void*)(fPlugin->*(&Plugin::initProgramName)) == (void*)&Plugin::initProgramName)
            {
                d_stderr2("DAF warning: Plugins with programs must implement `initProgramName`");
                abort();
            }
            if ((void*)(fPlugin->*(&Plugin::loadProgram)) == (void*)&Plugin::loadProgram)
            {
                d_stderr2("DAF warning: Plugins with programs must implement `loadProgram`");
                abort();
            }
        }
# endif

# if DAF_PLUGIN_WANT_STATE
        if (fData->stateCount != 0)
        {
            bool hasNonUiState = false;
            for (uint32_t i=0; i < fData->stateCount; ++i)
            {
                if ((fData->states[i].hints & kStateIsOnlyForUI) == 0)
                {
                    hasNonUiState = true;
                    break;
                }
            }

            if (hasNonUiState)
            {
                if ((void*)(fPlugin->*(static_cast<void(Plugin::*)(uint32_t,State&)>(&Plugin::initState))) ==
                    (void*)static_cast<void(Plugin::*)(uint32_t,State&)>(&Plugin::initState))
                {
                    d_stderr2("DAF warning: Plugins with state must implement `initState`");
                    abort();
                }

                if ((void*)(fPlugin->*(&Plugin::setState)) == (void*)&Plugin::setState)
                {
                    d_stderr2("DAF warning: Plugins with state must implement `setState`");
                    abort();
                }
            }
        }
# endif

# if DAF_PLUGIN_WANT_FULL_STATE
        if (fData->stateCount != 0)
        {
            if ((void*)(fPlugin->*(&Plugin::getState)) == (void*)&Plugin::getState)
            {
                d_stderr2("DAF warning: Plugins with full state must implement `getState`");
                abort();
            }
        }
        else
        {
            d_stderr2("DAF warning: Plugins with full state must have at least 1 state");
            abort();
        }
# endif
#endif

        fData->callbacksPtr = callbacksPtr;
        fData->writeMidiCallbackFunc = writeMidiCall;
        fData->requestParameterValueChangeCallbackFunc = requestParameterValueChangeCall;
        fData->updateStateValueCallbackFunc = updateStateValueCall;
    }

    ~PluginExporter()
    {
        delete fPlugin;
    }

    // -------------------------------------------------------------------

    const char* getName() const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fPlugin != nullptr, "");

        return fPlugin->getName();
    }

    const char* getLabel() const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fPlugin != nullptr, "");

        return fPlugin->getLabel();
    }

    const char* getDescription() const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fPlugin != nullptr, "");

        return fPlugin->getDescription();
    }

    const char* getMaker() const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fPlugin != nullptr, "");

        return fPlugin->getMaker();
    }

    const char* getHomePage() const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fPlugin != nullptr, "");

        return fPlugin->getHomePage();
    }

    const char* getLicense() const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fPlugin != nullptr, "");

        return fPlugin->getLicense();
    }

    uint32_t getVersion() const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fPlugin != nullptr, 0);

        return fPlugin->getVersion();
    }

    long getUniqueId() const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fPlugin != nullptr, 0);

        return fPlugin->getUniqueId();
    }

    void* getInstancePointer() const noexcept
    {
        return fPlugin;
    }

    // -------------------------------------------------------------------

#if DAF_PLUGIN_WANT_LATENCY
    uint32_t getLatency() const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr, 0);

        return fData->latency.load(std::memory_order_relaxed);
    }

    uint32_t getLatencyForActivation() const noexcept
    {
        return fPlugin->getLatencyForActivation(getLatency());
    }

    bool needsLatencyRestartAfterStateLoad(const uint32_t activeLatency) const noexcept
    {
        return fPlugin->needsLatencyRestartAfterStateLoad(activeLatency);
    }
#endif

#if DAF_PLUGIN_WANT_TAIL
    uint32_t getTail() const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr, 0);

        return fData->tail.load(std::memory_order_relaxed);
    }
#endif

#if DAF_PLUGIN_NUM_INPUTS+DAF_PLUGIN_NUM_OUTPUTS > 0
    AudioPortWithBusId& getAudioPort(const bool input, const uint32_t index) const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr, sFallbackAudioPort);

        if (input)
        {
# if DAF_PLUGIN_NUM_INPUTS > 0
            DAF_SAFE_ASSERT_RETURN(index < DAF_PLUGIN_NUM_INPUTS,  sFallbackAudioPort);
# endif
        }
        else
        {
# if DAF_PLUGIN_NUM_OUTPUTS > 0
            DAF_SAFE_ASSERT_RETURN(index < DAF_PLUGIN_NUM_OUTPUTS, sFallbackAudioPort);
# endif
        }

        return fData->audioPorts[index + (input ? 0 : DAF_PLUGIN_NUM_INPUTS)];
    }

    uint32_t getAudioPortHints(const bool input, const uint32_t index) const noexcept
    {
        return getAudioPort(input, index).hints;
    }
    
    uint32_t getAudioPortCountWithGroupId(const bool input, const uint32_t groupId) const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr, 0);

        uint32_t numPorts = 0;

        if (input)
        {
           #if DAF_PLUGIN_NUM_INPUTS > 0
            for (uint32_t i=0; i<DAF_PLUGIN_NUM_INPUTS; ++i)
            {
                if (fData->audioPorts[i].groupId == groupId)
                    ++numPorts;
            }
           #endif
        }
        else
        {
           #if DAF_PLUGIN_NUM_OUTPUTS > 0
            for (uint32_t i=0; i<DAF_PLUGIN_NUM_OUTPUTS; ++i)
            {
                if (fData->audioPorts[i + DAF_PLUGIN_NUM_INPUTS].groupId == groupId)
                    ++numPorts;
            }
           #endif
        }

        return numPorts;
    }
#endif

    uint32_t getParameterCount() const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr, 0);

        return fData->parameterCount;
    }

    uint32_t getParameterOffset() const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr, 0);

        return fData->parameterOffset;
    }

    uint32_t getParameterHints(const uint32_t index) const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && index < fData->parameterCount, 0x0);

        return fData->parameters[index].hints;
    }

    bool hasCustomParameterText(const uint32_t index) const
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && index < fData->parameterCount, false);
        return fPlugin->hasCustomParameterText(index);
    }

    bool getParameterValueText(const uint32_t index, const float value, char* const text, const uint32_t capacity) const
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && index < fData->parameterCount && text != nullptr && capacity > 0, false);
        return fPlugin->getParameterValueText(index, value, text, capacity);
    }

    bool getParameterValueFromText(const uint32_t index, const char* const text, float& value) const
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && index < fData->parameterCount && text != nullptr, false);
        return fPlugin->getParameterValueFromText(index, text, value);
    }

    ParameterDesignation getParameterDesignation(const uint32_t index) const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && index < fData->parameterCount, kParameterDesignationNull);

        return fData->parameters[index].designation;
    }

    bool isParameterInput(const uint32_t index) const noexcept
    {
        return (getParameterHints(index) & kParameterIsOutput) == 0x0;
    }

    bool isParameterOutput(const uint32_t index) const noexcept
    {
        return (getParameterHints(index) & kParameterIsOutput) != 0x0;
    }

    bool isParameterInteger(const uint32_t index) const noexcept
    {
        return (getParameterHints(index) & kParameterIsInteger) != 0x0;
    }

    bool isParameterTrigger(const uint32_t index) const noexcept
    {
        return (getParameterHints(index) & kParameterIsTrigger) == kParameterIsTrigger;
    }

    bool isParameterOutputOrTrigger(const uint32_t index) const noexcept
    {
        const uint32_t hints = getParameterHints(index);

        if (hints & kParameterIsOutput)
            return true;
        if ((hints & kParameterIsTrigger) == kParameterIsTrigger)
            return true;

        return false;
    }

    const String& getParameterName(const uint32_t index) const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && index < fData->parameterCount, sFallbackString);

        return fData->parameters[index].name;
    }

    const String& getParameterShortName(const uint32_t index) const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && index < fData->parameterCount, sFallbackString);

        return fData->parameters[index].shortName;
    }

    const String& getParameterSymbol(const uint32_t index) const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && index < fData->parameterCount, sFallbackString);

        return fData->parameters[index].symbol;
    }

    // Whether a parameter symbol read back from saved state names this parameter. Before the framework was renamed
    // from DPF on 2026-08-22 the bypass designation's symbol was "dpf_bypass", and sessions saved then use it.
    bool isSavedParameterSymbol(const uint32_t index, const char* const savedSymbol) const noexcept
    {
        const String& symbol(getParameterSymbol(index));

        if (symbol == savedSymbol)
            return true;

        return symbol == ParameterDesignationSymbols::bypass && std::strcmp(savedSymbol, "dpf_bypass") == 0;
    }

    // Parse a parameter value read back from saved state: an integer for an integer parameter, otherwise a number in
    // the C locale. False for text that is not a value the plugin may be given, one that is not finite or is too large
    // for a float; the range is checked before converting, since converting a larger double is undefined behaviour.
    bool parseSavedParameterValue(const uint32_t index, const char* const text, float& value) const noexcept
    {
        double parsed;

        if (getParameterHints(index) & kParameterIsInteger)
        {
            parsed = std::atoi(text);
        }
        else
        {
            const ScopedSafeLocale ssl;
            parsed = std::atof(text);
        }

        if (! d_isFinite(parsed) || std::abs(parsed) > static_cast<double>(std::numeric_limits<float>::max()))
            return false;

        value = static_cast<float>(parsed);
        return true;
    }

    const String& getParameterUnit(const uint32_t index) const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && index < fData->parameterCount, sFallbackString);

        return fData->parameters[index].unit;
    }

    const String& getParameterDescription(const uint32_t index) const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && index < fData->parameterCount, sFallbackString);

        return fData->parameters[index].description;
    }

    const ParameterEnumerationValues& getParameterEnumValues(const uint32_t index) const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && index < fData->parameterCount, sFallbackEnumValues);

        return fData->parameters[index].enumValues;
    }

    // The label of a value the parameter can have, or null when it has none.
    const char* getParameterValueLabel(const uint32_t index, const float value) const noexcept
    {
        const ParameterEnumerationValues& enumValues(getParameterEnumValues(index));

        for (uint32_t i = 0; i < enumValues.count; ++i)
            if (d_isEqual(enumValues.values[i].value, value))
                return enumValues.values[i].label;

        return nullptr;
    }

    const ParameterRanges& getParameterRanges(const uint32_t index) const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && index < fData->parameterCount, sFallbackRanges);

        return fData->parameters[index].ranges;
    }

    uint8_t getParameterMidiCC(const uint32_t index) const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && index < fData->parameterCount, 0);

        return fData->parameters[index].midiCC;
    }

    uint32_t getParameterGroupId(const uint32_t index) const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && index < fData->parameterCount, kPortGroupNone);

        return fData->parameters[index].groupId;
    }

    float getParameterDefault(const uint32_t index) const
    {
        DAF_SAFE_ASSERT_RETURN(fPlugin != nullptr, 0.0f);
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && index < fData->parameterCount, 0.0f);

        return fData->parameters[index].ranges.def;
    }

    float getParameterValue(const uint32_t index) const
    {
        DAF_SAFE_ASSERT_RETURN(fPlugin != nullptr, 0.0f);
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && index < fData->parameterCount, 0.0f);

        return fPlugin->getParameterValue(index);
    }

    void setParameterValue(const uint32_t index, const float value)
    {
        DAF_SAFE_ASSERT_RETURN(fPlugin != nullptr,);
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && index < fData->parameterCount,);

        // The backstop for every path into the plugin, whether or not its wrapper checked already: the wrappers
        // check too, where a value that is not finite would otherwise also reach their own caches or the host.
        if (! d_isFinite(value))
            return;

        fPlugin->setParameterValue(index, value);
    }

    /*
    bool getParameterIndexForSymbol(const char* const symbol, uint32_t& index)
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr, false);

        for (uint32_t i=0; i < fData->parameterCount; ++i)
        {
            if (fData->parameters[i].symbol == symbol)
            {
                index = i;
                return true;
            }
        }

        return false;
    }
    */

#if DAF_PLUGIN_WANT_REMOTE_CONTROLS
    uint32_t getRemoteControlPageCount() const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr, 0);

        return fData->remoteControlPageCount;
    }

    const RemoteControlPage& getRemoteControlPage(const uint32_t index) const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && index < fData->remoteControlPageCount, sFallbackRemoteControlPage);

        return fData->remoteControlPages[index];
    }
#endif

    uint32_t getPortGroupCount() const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr, 0);

        return fData->portGroupCount;
    }

    const PortGroupWithId& getPortGroupById(const uint32_t groupId) const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && fData->portGroupCount != 0, sFallbackPortGroup);

        for (uint32_t i=0; i < fData->portGroupCount; ++i)
        {
            const PortGroupWithId& portGroup(fData->portGroups[i]);

            if (portGroup.groupId == groupId)
                return portGroup;
        }

        return sFallbackPortGroup;
    }

    const PortGroupWithId& getPortGroupByIndex(const uint32_t index) const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && index < fData->portGroupCount, sFallbackPortGroup);

        return fData->portGroups[index];
    }

    const String& getPortGroupSymbolForId(const uint32_t groupId) const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr, sFallbackString);

        return getPortGroupById(groupId).symbol;
    }

#if DAF_PLUGIN_WANT_PROGRAMS
    uint32_t getProgramCount() const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr, 0);

        return fData->programCount;
    }

    int32_t getCurrentProgram() const noexcept
    {
        return fPlugin->getCurrentProgram();
    }

    const String& getProgramName(const uint32_t index) const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && index < fData->programCount, sFallbackString);

        return fData->programNames[index];
    }

    void loadProgram(const uint32_t index)
    {
        DAF_SAFE_ASSERT_RETURN(fPlugin != nullptr,);
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && index < fData->programCount,);

        fPlugin->loadProgram(index);
    }
#endif

#if DAF_PLUGIN_WANT_STATE
    uint32_t getStateCount() const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr, 0);

        return fData->stateCount;
    }

    uint32_t getStateHints(const uint32_t index) const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && index < fData->stateCount, 0x0);

        return fData->states[index].hints;
    }

    bool getStateHints(const char* const key, uint32_t& hints) const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && key != nullptr, false);

        for (uint32_t i=0; i<fData->stateCount; ++i)
        {
            if (fData->states[i].key == key)
            {
                hints = fData->states[i].hints;
                return true;
            }
        }

        return false;
    }

    // Count all occurrences before any state/program/parameter is applied.
    // The callback works for both token streams and native dictionary formats.
    template<class Count>
    bool hasRequiredStates(const Count& count) const
    {
        for (uint32_t i = 0; i < getStateCount(); ++i)
            if ((getStateHints(i) & kStateIsRequired) != 0 && count(getStateKey(i).buffer()) != 1)
                return false;
        return true;
    }

    bool isParameterSnapshotState(const char* const key) const noexcept
    {
        uint32_t hints;
        return getStateHints(key, hints) && (hints & kStateIsParameterSnapshot) != 0;
    }

    const String& getStateKey(const uint32_t index) const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && index < fData->stateCount, sFallbackString);

        return fData->states[index].key;
    }

    const String& getStateDefaultValue(const uint32_t index) const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && index < fData->stateCount, sFallbackString);

        return fData->states[index].defaultValue;
    }

    const String& getStateLabel(const uint32_t index) const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && index < fData->stateCount, sFallbackString);

        return fData->states[index].label;
    }

    const String& getStateDescription(const uint32_t index) const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && index < fData->stateCount, sFallbackString);

        return fData->states[index].description;
    }

   #ifdef __MOD_DEVICES__
    const String& getStateFileTypes(const uint32_t index) const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr && index < fData->stateCount, sFallbackString);

        return fData->states[index].fileTypes;
    }
   #endif

   #if DAF_PLUGIN_WANT_FULL_STATE
    String getStateValue(const char* const key) const
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr, sFallbackString);
        DAF_SAFE_ASSERT_RETURN(key != nullptr && key[0] != '\0', sFallbackString);

        return fPlugin->getState(key);
    }
   #endif

    bool validateStateValue(const char* const key, const char* const value) const
    {
        DAF_SAFE_ASSERT_RETURN(key != nullptr && value != nullptr, false);
        return fPlugin->validateStateValue(key, value);
    }

    void setState(const char* const key, const char* const value)
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr,);
        DAF_SAFE_ASSERT_RETURN(key != nullptr && key[0] != '\0',);
        DAF_SAFE_ASSERT_RETURN(value != nullptr,);

        fPlugin->setState(key, value);
    }

    bool wantStateKey(const char* const key) const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr, false);
        DAF_SAFE_ASSERT_RETURN(key != nullptr && key[0] != '\0', false);

        for (uint32_t i=0; i < fData->stateCount; ++i)
        {
            if (fData->states[i].key == key)
                return true;
        }

        return false;
    }
#endif

#if DAF_PLUGIN_WANT_TIMEPOS
    void setTimePosition(const TimePosition& timePosition) noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr,);

        std::memcpy(&fData->timePosition, &timePosition, sizeof(TimePosition));
    }
#endif

    // -------------------------------------------------------------------

    bool isActive() const noexcept
    {
        return fIsActive;
    }

    void activate()
    {
        DAF_SAFE_ASSERT_RETURN(fPlugin != nullptr,);
        DAF_SAFE_ASSERT_RETURN(! fIsActive,);

        fIsActive = true;
        fPlugin->activate();
    }

    void deactivate()
    {
        DAF_SAFE_ASSERT_RETURN(fPlugin != nullptr,);
        DAF_SAFE_ASSERT_RETURN(fIsActive,);

        fIsActive = false;
        fPlugin->deactivate();
    }

    void deactivateIfNeeded()
    {
        DAF_SAFE_ASSERT_RETURN(fPlugin != nullptr,);

        if (fIsActive)
        {
            fIsActive = false;
            fPlugin->deactivate();
        }
    }

   #if DAF_PLUGIN_WANT_RESET
    // Plugin::reset() is for an active plugin only. A host reset of an inactive one (an AU unit that is not
    // initialized, a CLAP host breaking the rule that it resets an active plugin) leaves it to its next activate(),
    // and says nothing: CLAP resets on the audio thread.
    void reset()
    {
        DAF_SAFE_ASSERT_RETURN(fPlugin != nullptr,);

        if (fIsActive)
            fPlugin->reset();
    }
   #endif

   #if DAF_PLUGIN_WANT_MIDI_INPUT
    void run(const float** const inputs, float** const outputs, const uint32_t frames,
             const MidiEvent* const midiEvents, const uint32_t midiEventCount)
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr,);
        DAF_SAFE_ASSERT_RETURN(fPlugin != nullptr,);

        if (! fIsActive)
        {
            fIsActive = true;
            fPlugin->activate();
        }

        fData->isProcessing = true;
        fPlugin->run(inputs, outputs, frames, midiEvents, midiEventCount);
        fData->isProcessing = false;
    }
   #else
    void run(const float** const inputs, float** const outputs, const uint32_t frames)
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr,);
        DAF_SAFE_ASSERT_RETURN(fPlugin != nullptr,);

        if (! fIsActive)
        {
            fIsActive = true;
            fPlugin->activate();
        }

        fData->isProcessing = true;
        fPlugin->run(inputs, outputs, frames);
        fData->isProcessing = false;
    }
   #endif

    // -------------------------------------------------------------------

   #if defined(DAF_PLUGIN_TARGET_AU) || defined(DAF_PLUGIN_TARGET_CLAP) || defined(DAF_PLUGIN_TARGET_VST3)
    void setAudioPortIO(const uint16_t numInputs, const uint16_t numOutputs)
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr,);
        DAF_SAFE_ASSERT_RETURN(fPlugin != nullptr,);

        if (fIsActive) fPlugin->deactivate();
        fPlugin->ioChanged(numInputs, numOutputs);
        if (fIsActive) fPlugin->activate();
    }
   #endif

    // -------------------------------------------------------------------

    uint32_t getBufferSize() const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr, 0);
        return fData->bufferSize;
    }

    double getSampleRate() const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr, 0.0);
        return fData->sampleRate;
    }

    bool setBufferSize(const uint32_t bufferSize, const bool doCallback = false)
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr, false);
        DAF_SAFE_ASSERT_RETURN(fPlugin != nullptr, false);
        DAF_SAFE_ASSERT_RETURN(bufferSize != 0, false);

        if (fData->bufferSize == bufferSize)
            return false;

        fData->bufferSize = bufferSize;

        if (doCallback)
        {
            if (fIsActive) fPlugin->deactivate();
            fPlugin->bufferSizeChanged(bufferSize);
            if (fIsActive) fPlugin->activate();
        }

        return true;
    }

    void setSampleRate(const double sampleRate, const bool doCallback = false)
    {
        DAF_SAFE_ASSERT_RETURN(fData != nullptr,);
        DAF_SAFE_ASSERT_RETURN(fPlugin != nullptr,);
        DAF_SAFE_ASSERT(sampleRate > 0.0);

        if (d_isEqual(fData->sampleRate, sampleRate))
            return;

        fData->sampleRate = sampleRate;

        if (doCallback)
        {
            if (fIsActive) fPlugin->deactivate();
            fPlugin->sampleRateChanged(sampleRate);
            if (fIsActive) fPlugin->activate();
        }
    }

private:
    // -------------------------------------------------------------------
    // Plugin and DafPlugin data

    Plugin* const fPlugin;
    Plugin::PrivateData* const fData;
    // A host latency query can overlap the audio thread's implicit activation.
    std::atomic<bool> fIsActive;

    // -------------------------------------------------------------------
    // Static fallback data, see DafPlugin.cpp

    static const String                     sFallbackString;
    static /* */ AudioPortWithBusId         sFallbackAudioPort;
    static const ParameterRanges            sFallbackRanges;
    static const ParameterEnumerationValues sFallbackEnumValues;
    static const PortGroupWithId            sFallbackPortGroup;
#if DAF_PLUGIN_WANT_REMOTE_CONTROLS
    static const RemoteControlPage          sFallbackRemoteControlPage;
#endif

#if DAF_PLUGIN_WANT_REMOTE_CONTROLS
    // Asks the plugin for page 0, 1, 2 and up, once each, until it says there is no such page, and keeps them. A
    // control that names an output parameter, or an index past the last parameter, is emptied: a host would offer a
    // knob that moves nothing, or one that refers to no parameter at all.
    void initRemoteControlPages()
    {
        // A bound on a plugin that never returns false; far past the pages anything could use.
        static constexpr const uint32_t kMaxPages = 1024;

        std::vector<RemoteControlPage> pages;

        for (uint32_t index = 0;; ++index)
        {
            if (index == kMaxPages)
            {
                d_stderr2("DAF warning: initRemoteControlPage returned true for %u pages, keeping the first %u",
                          kMaxPages, kMaxPages);
                break;
            }

            RemoteControlPage page;
            if (! fPlugin->initRemoteControlPage(index, page))
                break;

            for (uint32_t i = 0; i < kRemoteControlsPerPage; ++i)
            {
                const uint32_t param = page.parameters[i];
                if (param == kRemoteControlNone)
                    continue;
                if (param >= fData->parameterCount || (fData->parameters[param].hints & kParameterIsOutput) != 0)
                {
                    d_stderr2("DAF warning: remote control page %u control %u names parameter %u, which is %s; "
                              "it is left empty", index, i, param,
                              param >= fData->parameterCount ? "past the last one" : "an output");
                    page.parameters[i] = kRemoteControlNone;
                }
            }

            pages.push_back(page);
        }

        if (pages.empty())
            return;

        fData->remoteControlPages = new RemoteControlPage[pages.size()];
        fData->remoteControlPageCount = static_cast<uint32_t>(pages.size());

        for (uint32_t i = 0; i < fData->remoteControlPageCount; ++i)
            fData->remoteControlPages[i] = pages[i];
    }
#endif

    DAF_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PluginExporter)
};

// -----------------------------------------------------------------------

END_NAMESPACE_DAF

#endif // DAF_PLUGIN_INTERNAL_HPP_INCLUDED
