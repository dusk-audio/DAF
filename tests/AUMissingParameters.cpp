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

/* How the AU wrapper compiled into this test restores a class info that does not name every parameter, with main() as
 * the host: the same states and expectations as CLAPMissingParameters (see there and plugin-programs/), read both from
 * the plugin and as the host reads them. The AU wrapper saves the program as -1 until the host picks a factory preset,
 * so its states name no program more often than the other formats'.
 *
 * Built with DAF_PLUGIN_DEFAULT_MISSING_PARAMETERS_ON_RESTORE (AUMissingParameters), a parameter the state does not set
 * takes its default; a factory preset the host picks afterwards still sets it. Built without it
 * (AUMissingParametersLegacy), the plugin keeps the saved program's value, as before the macro existed. */

#define DAF_PLUGIN_TARGET_AU
#define DAF_TEST_NO_DGL

#include "tests.hpp"
#include "plugin-programs/ProgramsTestPlugin.hpp"
#include "daf/DafPluginMain.cpp"

#include <cstring>
#include <initializer_list>
#include <utility>

USE_NAMESPACE_DAF

namespace
{
// A class info as the wrapper writes it: the program (none when the key is left out), then the parameter list unless
// there is none, each entry a symbol and its value.
CFDictionaryRef makeClassInfo(const bool hasProgram, const SInt32 program, const bool parameterList,
                              const std::initializer_list<std::pair<const char*, float>> parameters)
{
    CFMutableDictionaryRef data = CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks,
                                                            &kCFTypeDictionaryValueCallBacks);
    if (hasProgram)
    {
        CFNumberRef programRef = CFNumberCreate(nullptr, kCFNumberSInt32Type, &program);
        CFDictionarySetValue(data, CFSTR("program"), programRef);
        CFRelease(programRef);
    }
    if (parameterList)
    {
        CFMutableArrayRef paramsRef = CFArrayCreateMutable(nullptr, 0, &kCFTypeArrayCallBacks);
        for (const auto& parameter : parameters)
        {
            CFStringRef keyRef = CFStringCreateWithCString(nullptr, parameter.first, kCFStringEncodingASCII);
            CFNumberRef valueRef = CFNumberCreate(nullptr, kCFNumberFloat32Type, &parameter.second);
            CFDictionaryRef entry = CFDictionaryCreate(nullptr, reinterpret_cast<const void**>(&keyRef),
                                                       reinterpret_cast<const void**>(&valueRef), 1,
                                                       &kCFTypeDictionaryKeyCallBacks,
                                                       &kCFTypeDictionaryValueCallBacks);
            CFArrayAppendValue(paramsRef, entry);
            CFRelease(entry);
            CFRelease(keyRef);
            CFRelease(valueRef);
        }
        CFDictionarySetValue(data, CFSTR("params"), paramsRef);
        CFRelease(paramsRef);
    }

    CFMutableDictionaryRef classInfo = CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks,
                                                                 &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(classInfo, CFSTR(kAUPresetDataKey), data);
    CFRelease(data);
    return classInfo;
}

OSStatus load(AudioUnit unit, CFDictionaryRef classInfo)
{
    const OSStatus status = AudioUnitSetProperty(unit, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0,
                                                 &classInfo, sizeof(classInfo));
    CFRelease(classInfo);
    return status;
}

// what the host reads, or -1, which no parameter here can hold, if it cannot
float hostValue(AudioUnit unit, const uint32_t index)
{
    AudioUnitParameterValue value = 0.0f;
    return AudioUnitGetParameter(unit, index, kAudioUnitScope_Global, 0, &value) == noErr ? value : -1.0f;
}

// +infinity from its bits: the tests build with -ffast-math, under which an infinity the compiler can see is undefined
float infinity()
{
    const uint32_t bits = 0x7f800000U;
    float value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

OSStatus pickFactoryPreset(AudioUnit unit, const SInt32 number)
{
    AUPreset preset = { number, nullptr };
    return AudioUnitSetProperty(unit, kAudioUnitProperty_PresentPreset, kAudioUnitScope_Global, 0,
                                &preset, sizeof(preset));
}

struct Unit {
    AudioUnit unit = nullptr;

    explicit Unit(AudioComponent component)
    {
        if (AudioComponentInstanceNew(component, &unit) != noErr)
            unit = nullptr;
    }

    ~Unit()
    {
        if (unit != nullptr)
            AudioComponentInstanceDispose(unit);
    }
};
}

int main()
{
    AudioComponentDescription description = {kType, kSubType, kManufacturer, 0, 0};
    const auto factory = [](const AudioComponentDescription* desc) -> AudioComponentPlugInInterface* {
        return static_cast<AudioComponentPlugInInterface*>(PluginAUFactory(desc));
    };
    AudioComponent component = AudioComponentRegister(&description, CFSTR("DAF AU Missing Parameters Test"), 0x10000,
                                                      factory);
    DAF_ASSERT_NOT_EQUAL(component, nullptr, "test AU must register");

   #if DAF_PLUGIN_DEFAULT_MISSING_PARAMETERS_ON_RESTORE
    const bool optIn = true;
   #else
    const bool optIn = false;
   #endif
    const float addedDefault = kProgramsTestDefaults[kParamAdded];

    // a state that does not name "added", after each program; then a factory preset the host picks still sets it
    for (uint32_t program = 0; program < kProgramsTestProgramCount; ++program)
    {
        Unit instance(component);
        DAF_ASSERT_NOT_EQUAL(instance.unit, nullptr, "test AU must instantiate");
        DAF_ASSERT_EQUAL(load(instance.unit, makeClassInfo(true, static_cast<SInt32>(program), true,
                                                          { { "old", 2.0f }, { "integer", 4.0f } })),
                         noErr, "a state that does not name a parameter must load");
        DAF_ASSERT_EQUAL(gPluginValues[kParamOld], 2.0f, "a parameter the state names must take the saved value");
        DAF_ASSERT_EQUAL(hostValue(instance.unit, kParamOld), 2.0f, "the host must read the saved value");
        DAF_ASSERT_EQUAL(gPluginValues[kParamInteger], 4.0f, "an integer parameter the state names must take the saved value");
        DAF_ASSERT_EQUAL(gPluginValues[kParamAdded], optIn ? addedDefault : kProgramsTestPrograms[program].added,
                         optIn ? "a parameter the state does not name must take its default"
                               : "without the macro, a parameter the state does not name must keep the program's value");
        DAF_ASSERT_EQUAL(hostValue(instance.unit, kParamAdded), gPluginValues[kParamAdded],
                         "the host must read what the plugin holds");

        const SInt32 other = program == 0 ? 1 : 0;
        DAF_ASSERT_EQUAL(pickFactoryPreset(instance.unit, other), noErr, "a factory preset must load");
        DAF_ASSERT_EQUAL(gPluginValues[kParamAdded], kProgramsTestPrograms[other].added,
                         "a factory preset the host picks after a restore must set every parameter it has");
    }

    // a state that names "added" keeps its value
    {
        Unit instance(component);
        DAF_ASSERT_NOT_EQUAL(instance.unit, nullptr, "test AU must instantiate");
        DAF_ASSERT_EQUAL(load(instance.unit, makeClassInfo(true, 1, true,
                                                          { { "old", 2.0f }, { "added", 0.375f }, { "integer", 4.0f } })),
                         noErr, "a state naming every parameter must load");
        DAF_ASSERT_EQUAL(gPluginValues[kParamAdded], 0.375f, "a parameter the state names must take the saved value");
    }

    // a value that cannot be used: not finite (a NaN does not even read back from its CFNumber, and the wrapper stops
    // reading the list at an entry it cannot read)
    {
        Unit instance(component);
        DAF_ASSERT_NOT_EQUAL(instance.unit, nullptr, "test AU must instantiate");
        DAF_ASSERT_EQUAL(load(instance.unit, makeClassInfo(true, 1, true,
                                                          { { "old", 2.0f },
                                                            { "added", infinity() },
                                                            { "integer", 4.0f } })),
                         noErr, "a state with a value that is not finite must load");
        DAF_ASSERT_EQUAL(gPluginValues[kParamOld], 2.0f, "the other parameters must take their saved values");
        DAF_ASSERT_EQUAL(gPluginValues[kParamInteger], 4.0f, "the parameters after it must take their saved values");
        DAF_ASSERT_EQUAL(gPluginValues[kParamAdded], optIn ? addedDefault : kProgramsTestPrograms[1].added,
                         optIn ? "a parameter whose saved value cannot be used must take its default"
                               : "without the macro, a value that cannot be used must leave the program's value");
    }

    // a state with no parameter list leaves the program's values
    {
        Unit instance(component);
        DAF_ASSERT_NOT_EQUAL(instance.unit, nullptr, "test AU must instantiate");
        DAF_ASSERT_EQUAL(load(instance.unit, makeClassInfo(true, 1, false, {})), noErr,
                         "a state with only a program must load");
        DAF_ASSERT_EQUAL(gPluginValues[kParamOld], kProgramsTestPrograms[1].old,
                         "a state with no parameter list must leave the program's values");
        DAF_ASSERT_EQUAL(gPluginValues[kParamAdded], kProgramsTestPrograms[1].added,
                         "a state with no parameter list must not restore defaults");
    }

    // no program (the wrapper saves -1 until the host picks a factory preset), into an instance holding another value
    {
        Unit instance(component);
        DAF_ASSERT_NOT_EQUAL(instance.unit, nullptr, "test AU must instantiate");
        DAF_ASSERT_EQUAL(load(instance.unit, makeClassInfo(true, -1, true,
                                                          { { "old", 3.0f }, { "added", 0.875f }, { "integer", 1.0f } })),
                         noErr, "a state without a program must load");
        DAF_ASSERT_EQUAL(gPluginValues[kParamAdded], 0.875f, "a state without a program must apply its values");
        DAF_ASSERT_EQUAL(load(instance.unit, makeClassInfo(true, -1, true, { { "old", 2.0f }, { "integer", 4.0f } })),
                         noErr, "a state without a program that does not name a parameter must load");
        DAF_ASSERT_EQUAL(gPluginValues[kParamAdded], optIn ? addedDefault : 0.875f,
                         optIn ? "a parameter the state does not name must take its default, also without a program"
                               : "without the macro or a program, a parameter the state does not name must keep its value");
        DAF_ASSERT_EQUAL(hostValue(instance.unit, kParamAdded), gPluginValues[kParamAdded],
                         "the host must read what the plugin holds");
    }

    DAF_ASSERT_EQUAL(gTriggerWrites, 0u, "no restore may press the trigger");
    DAF_ASSERT_EQUAL(gOutputWrites, 0u, "no restore may set the output");

    d_stdout(optIn ? "AU missing parameter tests passed" : "AU missing parameter tests passed (legacy restore)");
    return 0;
}
