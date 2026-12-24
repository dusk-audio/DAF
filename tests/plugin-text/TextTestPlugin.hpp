/*
 * Dusk Audio Framework (DAF)
 * Copyright (C) 2026 Dusk Audio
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

/* A plugin with every kind of parameter a host shows as text, for testing the format wrappers in-process. A *HostText
 * test defines DAF_PLUGIN_TARGET_<format>, includes this file and then daf/DafPluginMain.cpp, as the *Wrapper tests do
 * with WrapperTestPlugin.hpp, and main() acts as the host.
 *
 * kTypedTexts is what a user types into a host's own field, and what it has to set, the same in every format.
 */

#pragma once

#include "daf/DafPlugin.hpp"

#include <cstring>

START_NAMESPACE_DAF

// --------------------------------------------------------------------------------------------------------------------

enum TextTestParameters {
    kParamRatio,     // a list whose labels start with numbers
    kParamAttack,    // another, whose numbers have units
    kParamMode,      // a list of names
    kParamSwitch,    // a switch with labels
    kParamThreshold, // -60..20 dB
    kParamTime,      // 100..4000, a unit of its own
    kParamVoices,    // an integer without labels, 1..16
    kParamRelease,   // 0..1000 ms, whose 0 has a label
    kParamFactor,    // a list whose labels start with the values, and which skips some
    kParamDrive,     // a list of decimal values, one of them with its number in the label
    kParamCount
};

struct TextTestList {
    uint32_t parameter;
    uint8_t count;
    const char* labels[6];
};

static constexpr const TextTestList kTextTestLists[] = {
    { kParamRatio,  5, { "2:1", "4:1", "10:1", "4:1+10:1", "All" } },
    { kParamAttack, 6, { "0.1 ms", "0.3 ms", "1 ms", "10 ms", "1 s", "Auto" } },
    { kParamMode,   3, { "Opto", "FET Black", "Bus" } },
    { kParamSwitch, 2, { "Off", "On" } },
};

static constexpr const uint8_t kFactors[] = { 1, 2, 4, 8 };

struct TypedText {
    uint32_t parameter;
    const char* text;
    bool named;   // whether it names a value: a host keeps the value it has when not
    double value;
};

static constexpr const TypedText kTypedTexts[] = {
    // a label, to the letter or not
    { kParamRatio,     "4:1",       true,  1.0 },
    { kParamRatio,     "4:1+10:1",  true,  3.0 },
    { kParamRatio,     "all",       true,  4.0 },
    { kParamAttack,    "0.3ms",     true,  1.0 },
    { kParamAttack,    " AUTO ",    true,  5.0 },
    { kParamMode,      "fetblack",  true,  1.0 },
    { kParamSwitch,    "on",        true,  1.0 },
    // the number a label starts with, never the place in the list
    { kParamRatio,     "4",         true,  1.0 },
    { kParamRatio,     "10",        true,  2.0 },
    { kParamRatio,     "2.0",       true,  0.0 },
    { kParamRatio,     "3",         false, 0.0 },
    { kParamAttack,    "10",        true,  3.0 },
    { kParamAttack,    ".1",        true,  0.0 },
    { kParamAttack,    "0,3 ms",    true,  1.0 },
    { kParamAttack,    "1 s",       true,  4.0 },
    { kParamAttack,    "10 s",      false, 0.0 },
    // a list of names has nothing but the place, within the list
    { kParamMode,      "2",         true,  2.0 },
    { kParamMode,      "3",         false, 0.0 },
    // text that names nothing
    { kParamRatio,     "loud",      false, 0.0 },
    { kParamMode,      "",          false, 0.0 },
    { kParamThreshold, "abc",       false, 0.0 },
    { kParamThreshold, "-",         false, 0.0 },
    { kParamThreshold, "inf",       false, 0.0 },
    // numbers, with any decimal separator and whatever follows
    { kParamThreshold, "-12.5",     true,  -12.5 },
    { kParamThreshold, "-12,5 dB",  true,  -12.5 },
    { kParamThreshold, "-12\xD9\xAB" "5", true, -12.5 },
    { kParamThreshold, " +3 dB",    true,  3.0 },
    { kParamThreshold, "1.5e1",     true,  15.0 },
    { kParamTime,      "250 units", true,  250.0 },
    { kParamVoices,    "7",         true,  7.0 },
    { kParamVoices,    "6.8",       true,  7.0 },
    // or the end of the range they are past
    { kParamThreshold, "1000",      true,  20.0 },
    { kParamThreshold, "-1000",     true,  -60.0 },
    { kParamVoices,    "0",         true,  1.0 },
    // a range with a label for one value has numbers too
    { kParamRelease,   "auto",      true,  0.0 },
    { kParamRelease,   "250 ms",    true,  250.0 },
    { kParamRelease,   "2000",      true,  1000.0 },
    // where the labels start with the values, a number is one
    { kParamFactor,    "4X",        true,  4.0 },
    { kParamFactor,    "4",         true,  4.0 },
    { kParamFactor,    "3",         true,  3.0 },
    { kParamFactor,    "9",         false, 0.0 },
    // also where they are no whole numbers, up to both ends of the range
    { kParamDrive,     "0.1",       true,  0.1f },
    { kParamDrive,     "0.3",       true,  0.3f },
    { kParamDrive,     "0.5",       true,  0.5 },
    { kParamDrive,     "0.7",       true,  0.7f },
    { kParamDrive,     "0.8",       false, 0.0 },
};

class TextTestPlugin : public Plugin
{
public:
    TextTestPlugin()
        : Plugin(kParamCount, 0, 0)
    {
        std::memset(fValues, 0, sizeof(fValues));
    }

protected:
    const char* getLabel() const override { return "TextTest"; }
    const char* getMaker() const override { return "DAF"; }
    const char* getLicense() const override { return "ISC"; }
    uint32_t getVersion() const override { return d_version(1, 0, 0); }

    void initParameter(const uint32_t index, Parameter& parameter) override
    {
        static constexpr const char* const kNames[kParamCount] = {
            "ratio", "attack", "mode", "switch", "threshold", "time", "voices", "release", "factor",
            "drive"
        };
        parameter.name = parameter.symbol = kNames[index];
        parameter.hints = kParameterIsAutomatable;

        for (const TextTestList& list : kTextTestLists)
        {
            if (list.parameter != index)
                continue;

            parameter.hints |= index == kParamSwitch ? kParameterIsBoolean : kParameterIsInteger;
            parameter.ranges.max = static_cast<float>(list.count - 1);
            parameter.enumValues.count = list.count;
            parameter.enumValues.restrictedMode = true;
            parameter.enumValues.values = new ParameterEnumerationValue[list.count];
            for (uint8_t i = 0; i < list.count; ++i)
                parameter.enumValues.values[i] = ParameterEnumerationValue(static_cast<float>(i), list.labels[i]);
            return;
        }

        switch (index)
        {
        case kParamThreshold:
            parameter.unit = "dB";
            parameter.ranges.min = -60.0f;
            parameter.ranges.max = 20.0f;
            break;
        case kParamTime:
            parameter.unit = "units";
            parameter.ranges.min = parameter.ranges.def = 100.0f;
            parameter.ranges.max = 4000.0f;
            break;
        case kParamVoices:
            parameter.hints |= kParameterIsInteger;
            parameter.ranges.min = parameter.ranges.def = 1.0f;
            parameter.ranges.max = 16.0f;
            break;
        case kParamRelease:
            parameter.unit = "ms";
            parameter.ranges.max = 1000.0f;
            parameter.enumValues.count = 1;
            parameter.enumValues.values = new ParameterEnumerationValue[1];
            parameter.enumValues.values[0] = ParameterEnumerationValue(0.0f, "Auto");
            break;
        case kParamFactor:
            parameter.hints |= kParameterIsInteger;
            parameter.ranges.min = parameter.ranges.def = 1.0f;
            parameter.ranges.max = 8.0f;
            parameter.enumValues.count = ARRAY_SIZE(kFactors);
            parameter.enumValues.restrictedMode = true;
            parameter.enumValues.values = new ParameterEnumerationValue[ARRAY_SIZE(kFactors)];
            for (uint8_t i = 0; i < ARRAY_SIZE(kFactors); ++i)
                parameter.enumValues.values[i] = ParameterEnumerationValue(static_cast<float>(kFactors[i]),
                                                                           String(static_cast<int>(kFactors[i])) + "x");
            break;
        case kParamDrive:
            parameter.ranges.min = parameter.ranges.def = 0.1f;
            parameter.ranges.max = 0.7f;
            parameter.enumValues.count = 3;
            parameter.enumValues.restrictedMode = true;
            parameter.enumValues.values = new ParameterEnumerationValue[3];
            parameter.enumValues.values[0] = ParameterEnumerationValue(0.1f, "Low");
            parameter.enumValues.values[1] = ParameterEnumerationValue(0.3f, "0.3x");
            parameter.enumValues.values[2] = ParameterEnumerationValue(0.7f, "High");
            break;
        }
    }

    float getParameterValue(const uint32_t index) const override { return fValues[index]; }
    void setParameterValue(const uint32_t index, const float value) override { fValues[index] = value; }

    void run(const float** const inputs, float** const outputs, const uint32_t frames) override
    {
        if (outputs[0] != inputs[0])
            std::memcpy(outputs[0], inputs[0], sizeof(float) * frames);
    }

private:
    float fValues[kParamCount];

    DAF_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TextTestPlugin)
};

Plugin* createPlugin()
{
    return new TextTestPlugin();
}

// --------------------------------------------------------------------------------------------------------------------

END_NAMESPACE_DAF
