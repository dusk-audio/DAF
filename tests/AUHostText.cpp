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

/* What an AU tells its host about showing a parameter (parameter info, value names, value text) and what it reads from
 * the host's user, with main() as the host: on the texts CLAPHostText and VST3HostText check too
 * (plugin-text/TextTestPlugin.hpp). A list control had neither names nor text for its values, so a host showed the
 * place in the list, and a control with a unit did not report it. */

#define DAF_PLUGIN_TARGET_AU
#define DAF_TEST_NO_DGL

#include "tests.hpp"
#include "plugin-text/TextTestPlugin.hpp"
#include "daf/DafPluginMain.cpp"

#include "plugin-text/DecimalSeparator.hpp"

#include <string>

USE_NAMESPACE_DAF

static std::string toString(const CFStringRef string)
{
    char text[128] = {};
    return string != nullptr && CFStringGetCString(string, text, sizeof(text), kCFStringEncodingUTF8) ? std::string(text)
                                                                                                    : std::string();
}

struct Info {
    AudioUnitParameterInfo info = {};

    Info(AudioUnit unit, const uint32_t index)
    {
        UInt32 size = sizeof(info);
        if (AudioUnitGetProperty(unit, kAudioUnitProperty_ParameterInfo, kAudioUnitScope_Global, index, &info, &size)
            != noErr)
            std::memset(&info, 0, sizeof(info));
    }

    // as a host does: CFNameRelease covers the unit's name as well
    ~Info()
    {
        if ((info.flags & kAudioUnitParameterFlag_CFNameRelease) == 0)
            return;
        if (info.cfNameString != nullptr)
            CFRelease(info.cfNameString);
        if (info.unit == kAudioUnitParameterUnit_CustomUnit && info.unitName != nullptr)
            CFRelease(info.unitName);
    }

    bool valuesHaveStrings() const { return (info.flags & kAudioUnitParameterFlag_ValuesHaveStrings) != 0; }
};

static OSStatus getValueStrings(AudioUnit unit, const uint32_t index, CFArrayRef& strings)
{
    UInt32 size = sizeof(strings);
    strings = nullptr;
    return AudioUnitGetProperty(unit, kAudioUnitProperty_ParameterValueStrings, kAudioUnitScope_Global, index, &strings,
                                &size);
}

static std::string textOf(AudioUnit unit, const uint32_t index, const float value)
{
    AudioUnitParameterStringFromValue request = { index, &value, nullptr };
    UInt32 size = sizeof(request);
    if (AudioUnitGetProperty(unit, kAudioUnitProperty_ParameterStringFromValue, kAudioUnitScope_Global, 0, &request, &size)
        != noErr)
        return "(none)";
    const std::string text(toString(request.outString));
    CFRelease(request.outString);
    return text;
}

static int checkTexts(AudioUnit unit)
{
    // between the labels the unit has to show numbers itself, with their unit: the parameter's values have strings
    DAF_ASSERT_EQUAL(textOf(unit, kParamRelease, 0.0f) == "Auto", true, "a value with a label must be shown by it");
    DAF_ASSERT_EQUAL(textOf(unit, kParamRelease, 2.5f) == "2.5 ms", true, "a value without one must be shown as a number");
    DAF_ASSERT_EQUAL(textOf(unit, kParamFactor, 4.0f) == "4x", true, "a value must be shown by its label");
    DAF_ASSERT_EQUAL(textOf(unit, kParamFactor, 3.0f) == "3", true, "a value the list skips must be shown as a number");
    DAF_ASSERT_EQUAL(textOf(unit, kParamSwitch, 0.4f) == "Off", true, "a switch must be shown at the end it is nearer to");
    DAF_ASSERT_EQUAL(textOf(unit, kParamSwitch, 0.6f) == "On", true, "a switch must be shown at the end it is nearer to");

    for (const TypedText& typed : kTypedTexts)
    {
        // the host shows and reads the numbers of a parameter whose values have no strings
        const bool named = typed.named && Info(unit, typed.parameter).valuesHaveStrings();
        AudioUnitParameterValueFromString request = { typed.parameter, nullptr, -1000.0f };
        request.inString = CFStringCreateWithCString(nullptr, typed.text, kCFStringEncodingUTF8);
        UInt32 size = sizeof(request);
        const OSStatus status = AudioUnitGetProperty(unit, kAudioUnitProperty_ParameterValueFromString,
                                                     kAudioUnitScope_Global, 0, &request, &size);
        CFRelease(request.inString);
        DAF_ASSERT_EQUAL(status == noErr, named, typed.text);
        if (named)
            DAF_ASSERT_EQUAL(request.outValue, static_cast<float>(typed.value), typed.text);
    }
    return 0;
}

int main()
{
    AudioComponentDescription description = {kType, kSubType, kManufacturer, 0, 0};
    const auto factory = [](const AudioComponentDescription* desc) -> AudioComponentPlugInInterface* {
        return static_cast<AudioComponentPlugInInterface*>(PluginAUFactory(desc));
    };
    AudioComponent component = AudioComponentRegister(&description, CFSTR("DAF AU Host Text Test"), 0x10000, factory);
    DAF_ASSERT_NOT_EQUAL(component, nullptr, "test AU must register");
    AudioUnit unit = nullptr;
    DAF_ASSERT_EQUAL(AudioComponentInstanceNew(component, &unit), noErr, "test AU must instantiate");

    // a list: a name for every value, in the order of the values
    for (const TextTestList& list : kTextTestLists)
    {
        const Info info(unit, list.parameter);
        const bool isSwitch = list.parameter == kParamSwitch;
        DAF_ASSERT_EQUAL(info.info.unit, static_cast<AudioUnitParameterUnit>(isSwitch ? kAudioUnitParameterUnit_Boolean
                                                                                      : kAudioUnitParameterUnit_Indexed),
                         "a list must be indexed and a switch boolean");
        DAF_ASSERT_EQUAL(info.valuesHaveStrings(), true, "a parameter with labels must say that its values have names");
        for (uint8_t i = 0; i < list.count; ++i)
            DAF_ASSERT_EQUAL(textOf(unit, list.parameter, i) == list.labels[i], true, "a value must be shown by its label");

        CFArrayRef strings = nullptr;
        const OSStatus status = getValueStrings(unit, list.parameter, strings);
        if (isSwitch)
        {
            DAF_ASSERT_NOT_EQUAL(status, noErr, "only an indexed parameter has a list of names");
            continue;
        }
        DAF_ASSERT_EQUAL(status, noErr, "a list must give the names of its values");
        DAF_ASSERT_EQUAL(CFArrayGetCount(strings), static_cast<CFIndex>(list.count), "a list must name every value");
        for (uint8_t i = 0; i < list.count; ++i)
            DAF_ASSERT_EQUAL(toString(static_cast<CFStringRef>(CFArrayGetValueAtIndex(strings, i))) == list.labels[i], true,
                             "the names must be in the order of the values");
        CFRelease(strings);
    }

    // numbers: the unit, and no text of the plugin's for a value
    {
        const Info threshold(unit, kParamThreshold), time(unit, kParamTime), voices(unit, kParamVoices);
        const Info release(unit, kParamRelease), factor(unit, kParamFactor);
        DAF_ASSERT_EQUAL(threshold.info.unit, static_cast<AudioUnitParameterUnit>(kAudioUnitParameterUnit_Decibels),
                         "a unit the format has must be reported as that");
        DAF_ASSERT_EQUAL(time.info.unit, static_cast<AudioUnitParameterUnit>(kAudioUnitParameterUnit_CustomUnit),
                         "another unit must be reported as a custom one");
        DAF_ASSERT_EQUAL(toString(time.info.unitName) == "units", true, "a custom unit must have its name");
        DAF_ASSERT_EQUAL(voices.info.unit, static_cast<AudioUnitParameterUnit>(kAudioUnitParameterUnit_Indexed),
                         "an integer must stay indexed");
        DAF_ASSERT_EQUAL(threshold.valuesHaveStrings() || time.valuesHaveStrings() || voices.valuesHaveStrings(), false,
                         "a parameter without labels must not say that its values have names");
        DAF_ASSERT_EQUAL(threshold.info.minValue, -60.0f, "the range must be the parameter's");
        DAF_ASSERT_EQUAL(threshold.info.maxValue, 20.0f, "the range must be the parameter's");
        DAF_ASSERT_EQUAL(release.valuesHaveStrings() && factor.valuesHaveStrings(), true,
                         "a parameter with a label for some values must say that its values have names");
        DAF_ASSERT_EQUAL(release.info.unit, static_cast<AudioUnitParameterUnit>(kAudioUnitParameterUnit_Generic),
                         "a unit that the texts of the values have in them must not be reported again");
        CFArrayRef strings = nullptr;
        DAF_ASSERT_NOT_EQUAL(getValueStrings(unit, kParamVoices, strings), noErr,
                             "an integer without labels must have no list of names");
        DAF_ASSERT_NOT_EQUAL(getValueStrings(unit, kParamFactor, strings), noErr,
                             "nor must one that has labels for some of its steps");
        DAF_ASSERT_EQUAL(textOf(unit, kParamThreshold, -12.5f) == "(none)", true, "the host shows a number itself");
    }

    const int failed = checkWithDecimalSeparators([unit] { return checkTexts(unit); });
    AudioComponentInstanceDispose(unit);
    return failed;
}
