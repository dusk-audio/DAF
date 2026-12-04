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
 * the host: the same states and expectations as CLAPMissingParameters (see there and plugin-programs/). The AU wrapper
 * saves the program as -1 until the host picks a factory preset, so its states name no program more often than the
 * other formats'.
 *
 * Built with DAF_PLUGIN_DEFAULT_MISSING_PARAMETERS_ON_RESTORE (AUMissingParameters), a parameter the state does not set
 * takes its default; a factory preset the host picks afterwards still sets it. Built without it
 * (AUMissingParametersLegacy), the plugin keeps the saved program's value, as before the macro existed.
 *
 * The host reads values from the plugin itself (AudioUnitGetParameter), but the wrapper keeps the last value of each
 * parameter to drop a host write that changes nothing. A restore has to keep that copy in step with the plugin, or the
 * host's next write of the value the copy still holds is lost; after each restore below the host writes back the
 * value the saved program set, which must reach the plugin. */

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
// A class info as the wrapper writes it: the program (none when the key is left out), the parameter snapshot state if
// given, then the parameter list unless there is none, each entry a symbol and its value.
CFDictionaryRef makeClassInfo(const bool hasProgram, const SInt32 program, const char* const snapshot,
                              const bool parameterList,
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
    if (snapshot != nullptr)
    {
        CFStringRef keyRef = CFStringCreateWithCString(nullptr, kProgramsTestSnapshotKey, kCFStringEncodingASCII);
        CFStringRef valueRef = CFStringCreateWithCString(nullptr, snapshot, kCFStringEncodingUTF8);
        CFDictionaryRef entry = CFDictionaryCreate(nullptr, reinterpret_cast<const void**>(&keyRef),
                                                   reinterpret_cast<const void**>(&valueRef), 1,
                                                   &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CFMutableArrayRef statesRef = CFArrayCreateMutable(nullptr, 0, &kCFTypeArrayCallBacks);
        CFArrayAppendValue(statesRef, entry);
        CFDictionarySetValue(data, CFSTR("states"), statesRef);
        CFRelease(statesRef);
        CFRelease(entry);
        CFRelease(keyRef);
        CFRelease(valueRef);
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

CFDictionaryRef makeClassInfo(const SInt32 program, const bool parameterList,
                              const std::initializer_list<std::pair<const char*, float>> parameters)
{
    return makeClassInfo(true, program, nullptr, parameterList, parameters);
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

OSStatus hostWrite(AudioUnit unit, const uint32_t index, const float value)
{
    return AudioUnitSetParameter(unit, index, kAudioUnitScope_Global, 0, value, 0);
}

OSStatus pickFactoryPreset(AudioUnit unit, const SInt32 number)
{
    AUPreset preset = { number, nullptr };
    return AudioUnitSetProperty(unit, kAudioUnitProperty_PresentPreset, kAudioUnitScope_Global, 0,
                                &preset, sizeof(preset));
}

// +infinity from its bits: the tests build with -ffast-math, under which an infinity the compiler can see is undefined.
// It is not called infinity: under -ffast-math clang 17 (Xcode 16) warns about any call to a function of that name.
float nonFinite()
{
    const uint32_t bits = 0x7f800000U;
    float value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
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

    // which build this is comes from the test's own define, not from the macro: a *Legacy build whose macro were
    // turned on (by a changed framework default) would otherwise check the opt-in behaviour and pass
   #ifdef DAF_PROGRAMS_TEST_LEGACY_RESTORE
    static_assert(! DAF_PLUGIN_DEFAULT_MISSING_PARAMETERS_ON_RESTORE,
                  "the *Legacy build must restore without DAF_PLUGIN_DEFAULT_MISSING_PARAMETERS_ON_RESTORE");
    const bool optIn = false;
   #else
    static_assert(DAF_PLUGIN_DEFAULT_MISSING_PARAMETERS_ON_RESTORE,
                  "plugin-programs/DafPluginInfo.h must enable DAF_PLUGIN_DEFAULT_MISSING_PARAMETERS_ON_RESTORE");
    const bool optIn = true;
   #endif
    const float addedDefault = kProgramsTestDefaults[kParamAdded];

    // a state that does not name "added", after each program; the host then writes the program's value back, and
    // picks the other factory preset, which sets it
    for (uint32_t program = 0; program < kProgramsTestProgramCount; ++program)
    {
        Unit instance(component);
        DAF_ASSERT_NOT_EQUAL(instance.unit, nullptr, "test AU must instantiate");
        DAF_ASSERT_EQUAL(load(instance.unit, makeClassInfo(static_cast<SInt32>(program), true,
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

        DAF_ASSERT_EQUAL(hostWrite(instance.unit, kParamAdded, kProgramsTestPrograms[program].added), noErr,
                         "the host must be able to set a parameter after a restore");
        DAF_ASSERT_EQUAL(gPluginValues[kParamAdded], kProgramsTestPrograms[program].added,
                         "a host write after a restore must reach the plugin");

        const SInt32 other = program == 0 ? 1 : 0;
        DAF_ASSERT_EQUAL(pickFactoryPreset(instance.unit, other), noErr, "a factory preset must load");
        DAF_ASSERT_EQUAL(gPluginValues[kParamAdded], kProgramsTestPrograms[other].added,
                         "a factory preset the host picks after a restore must set every parameter it has");
    }

    // a state that names "added" keeps its value
    {
        Unit instance(component);
        DAF_ASSERT_NOT_EQUAL(instance.unit, nullptr, "test AU must instantiate");
        DAF_ASSERT_EQUAL(load(instance.unit, makeClassInfo(1, true,
                                                          { { "old", 2.0f }, { "added", 0.375f }, { "integer", 4.0f } })),
                         noErr, "a state naming every parameter must load");
        DAF_ASSERT_EQUAL(gPluginValues[kParamAdded], 0.375f, "a parameter the state names must take the saved value");
    }

    // a value the wrapper refuses: one that is not finite (a NaN does not even read back from its CFNumber, and the
    // wrapper stops reading the list at an entry it cannot read; DafInfo.hpp says so)
    {
        Unit instance(component);
        DAF_ASSERT_NOT_EQUAL(instance.unit, nullptr, "test AU must instantiate");
        DAF_ASSERT_EQUAL(load(instance.unit, makeClassInfo(1, true,
                                                          { { "old", 2.0f }, { "added", nonFinite() },
                                                            { "integer", 4.0f } })),
                         noErr, "a state with a value that is not finite must load");
        DAF_ASSERT_EQUAL(gPluginValues[kParamOld], 2.0f, "the other parameters must take their saved values");
        DAF_ASSERT_EQUAL(gPluginValues[kParamInteger], 4.0f, "the parameters after it must take their saved values");
        DAF_ASSERT_EQUAL(gPluginValues[kParamAdded], optIn ? addedDefault : kProgramsTestPrograms[1].added,
                         optIn ? "a parameter whose saved value is refused must take its default"
                               : "without the macro, a refused value must leave the program's value");
        DAF_ASSERT_EQUAL(hostWrite(instance.unit, kParamAdded, kProgramsTestPrograms[1].added), noErr,
                         "the host must be able to set a parameter after a restore");
        DAF_ASSERT_EQUAL(gPluginValues[kParamAdded], kProgramsTestPrograms[1].added,
                         "a host write after a restore must reach the plugin");
    }

    // a state with no parameter list leaves the program's values
    {
        Unit instance(component);
        DAF_ASSERT_NOT_EQUAL(instance.unit, nullptr, "test AU must instantiate");
        DAF_ASSERT_EQUAL(load(instance.unit, makeClassInfo(1, false, {})), noErr,
                         "a state with only a program must load");
        DAF_ASSERT_EQUAL(gPluginValues[kParamOld], kProgramsTestPrograms[1].old,
                         "a state with no parameter list must leave the program's values");
        DAF_ASSERT_EQUAL(gPluginValues[kParamAdded], kProgramsTestPrograms[1].added,
                         "a state with no parameter list must not restore defaults");
    }

    // an empty parameter list names no parameter
    {
        Unit instance(component);
        DAF_ASSERT_NOT_EQUAL(instance.unit, nullptr, "test AU must instantiate");
        DAF_ASSERT_EQUAL(load(instance.unit, makeClassInfo(1, true, {})), noErr,
                         "a state with an empty parameter list must load");
        DAF_ASSERT_EQUAL(gPluginValues[kParamOld], optIn ? kProgramsTestDefaults[kParamOld] : kProgramsTestPrograms[1].old,
                         optIn ? "an empty parameter list must restore every parameter to its default"
                               : "without the macro, an empty parameter list must leave the program's values");
        DAF_ASSERT_EQUAL(gPluginValues[kParamAdded], optIn ? addedDefault : kProgramsTestPrograms[1].added,
                         optIn ? "an empty parameter list must restore every parameter to its default"
                               : "without the macro, an empty parameter list must leave the program's values");
        DAF_ASSERT_EQUAL(hostWrite(instance.unit, kParamOld, kProgramsTestPrograms[1].old), noErr,
                         "the host must be able to set a parameter after a restore");
        DAF_ASSERT_EQUAL(gPluginValues[kParamOld], kProgramsTestPrograms[1].old,
                         "a host write after a restore must reach the plugin");
    }

    // no program (the wrapper saves -1 until the host picks a factory preset), into an instance holding another value
    {
        Unit instance(component);
        DAF_ASSERT_NOT_EQUAL(instance.unit, nullptr, "test AU must instantiate");
        DAF_ASSERT_EQUAL(load(instance.unit, makeClassInfo(-1, true,
                                                          { { "old", 3.0f }, { "added", 0.875f }, { "integer", 1.0f } })),
                         noErr, "a state without a program must load");
        DAF_ASSERT_EQUAL(gPluginValues[kParamAdded], 0.875f, "a state without a program must apply its values");
        DAF_ASSERT_EQUAL(load(instance.unit, makeClassInfo(-1, true, { { "old", 2.0f }, { "integer", 4.0f } })),
                         noErr, "a state without a program that does not name a parameter must load");
        DAF_ASSERT_EQUAL(gPluginValues[kParamAdded], optIn ? addedDefault : 0.875f,
                         optIn ? "a parameter the state does not name must take its default, also without a program"
                               : "without the macro or a program, a parameter the state does not name must keep its value");
        DAF_ASSERT_EQUAL(hostWrite(instance.unit, kParamAdded, 0.875f), noErr,
                         "the host must be able to set a parameter after a restore");
        DAF_ASSERT_EQUAL(gPluginValues[kParamAdded], 0.875f, "a host write after a restore must reach the plugin");
    }

    // a state saved before the framework was renamed, with bypass under its old symbol
    {
        Unit instance(component);
        DAF_ASSERT_NOT_EQUAL(instance.unit, nullptr, "test AU must instantiate");
        DAF_ASSERT_EQUAL(load(instance.unit, makeClassInfo(1, true,
                                                          { { "old", 2.0f }, { "integer", 4.0f }, { "dpf_bypass", 1.0f } })),
                         noErr, "a state saved before the rename must load");
        DAF_ASSERT_EQUAL(gPluginValues[kParamBypass], 1.0f, "bypass named by its old symbol must take the saved value");
        DAF_ASSERT_EQUAL(gPluginValues[kParamAdded], optIn ? addedDefault : kProgramsTestPrograms[1].added,
                         optIn ? "a parameter a state from before the rename does not name must take its default"
                               : "without the macro, a parameter it does not name must keep the program's value");
    }

    // a parameter snapshot: the plugin sets every parameter from it, and nothing is restored to a default
    {
        Unit instance(component);
        DAF_ASSERT_NOT_EQUAL(instance.unit, nullptr, "test AU must instantiate");
        DAF_ASSERT_EQUAL(load(instance.unit, makeClassInfo(true, 1, "3 0.875 1 0", true,
                                                          { { "old", 2.0f }, { "integer", 4.0f } })),
                         noErr, "a state with a parameter snapshot must load");
        DAF_ASSERT_EQUAL(gPluginValues[kParamOld], 3.0f, "a parameter snapshot must set the parameters");
        DAF_ASSERT_EQUAL(gPluginValues[kParamAdded], 0.875f, "a parameter snapshot must not be followed by defaults");
        DAF_ASSERT_EQUAL(gPluginValues[kParamInteger], 1.0f, "a parameter snapshot must not be followed by defaults");
    }

    DAF_ASSERT_EQUAL(gTriggerWrites, 0u, "no restore may press the trigger");
    DAF_ASSERT_EQUAL(gOutputWrites, 0u, "no restore may set the output");

    d_stdout(optIn ? "AU missing parameter tests passed" : "AU missing parameter tests passed (legacy restore)");
    return 0;
}
