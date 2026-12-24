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


// What the AU wrapper tells the listeners of its properties, and on which thread, with main() as the host and as the
// editor ('DPFp' is the property an editor listens to for its parameters).
//
// - A parameter that render moves, or that the host sets off the main thread, reaches the listeners on the main
//   thread only. They were called from the render thread: an editor's listener reads an object that its closing
//   window frees on the main thread.
// - A listener that is removed is not running when the removal returns, and is not called again, while another thread
//   renders and automates (run under AddressSanitizer as well, in CI: what the listener reads is freed at once).
// - A listener that another listener of the same property takes off is not called any more, whether the property is told
//   at once or by the watch.
// - A unit that a listener puts in the place of its own is not told what the old one still had to tell, also when it
//   gets the old one's address.
// - A parameter set on the main thread is told at once; an editor asks for what is left for it with 'DPFt', which is a
//   call into the unit: what is left for the host's own listeners is not told there.
// - Bypass set as a parameter is told to the listeners of the host's own bypass property, and the other way round.
// - An uninitialized unit is told as well, and so is a render error.
// - A factory preset picked again after an edit loads again. A parameter snapshot restored over a preset leaves the
//   unit with the preset the snapshot is, or with the user's own that the state names. It kept showing the old one, and
//   picking that one did nothing. An edited factory preset comes back as the user's, without the factory's name.
// - Number and name of the present preset are one: a factory preset leaves no name of the user's behind that a snapshot
//   from the editor brings back, and a state without a program leaves no factory preset. The preset can be read while
//   another thread restores states (under AddressSanitizer as well: the name read could be one just freed).
#define DAF_PLUGIN_TARGET_AU
#define DAF_TEST_NO_DGL
#include "tests.hpp"
#include "daf/DafPlugin.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <pthread.h>
#include <thread>
#include <vector>

START_NAMESPACE_DAF

enum { kGain, kBypass, kMeter, kParameterCount };

class NotificationsPlugin : public Plugin
{
public:
    NotificationsPlugin() : Plugin(kParameterCount, 2, 1) {}

protected:
    const char* getLabel() const override { return "NotificationsTest"; }
    const char* getMaker() const override { return "DAF"; }
    const char* getLicense() const override { return "ISC"; }
    uint32_t getVersion() const override { return d_version(1, 0, 0); }

    void initParameter(const uint32_t index, Parameter& parameter) override
    {
        if (index == kBypass)
        {
            parameter.initDesignation(kParameterDesignationBypass);
            return;
        }
        parameter.hints = index == kMeter ? kParameterIsOutput : kParameterIsAutomatable;
        parameter.name = index == kMeter ? "Meter" : "Gain";
        parameter.symbol = index == kMeter ? "meter" : "gain";
        parameter.ranges.min = 0.0f;
        parameter.ranges.max = 1.0f;
        parameter.ranges.def = 0.0f;
    }

    void initProgramName(const uint32_t index, String& name) override { name = index == 0 ? "Quiet" : "Loud"; }
    void loadProgram(const uint32_t index) override { fValues[kGain] = programGain(index); }

    int32_t getCurrentProgram() const override
    {
        for (int32_t program = 0; program < 2; ++program)
            if (d_isEqual(fValues[kGain].load(), programGain(static_cast<uint32_t>(program))))
                return program;
        return -1;
    }

    // the parameter snapshot: the gain, as text
    void initState(const uint32_t, State& state) override
    {
        state.key = "snapshot";
        state.label = "Snapshot";
        state.defaultValue = "0";
        state.hints = kStateIsHostReadable | kStateIsParameterSnapshot;
    }

    String getState(const char*) const override
    {
        char text[32];
        std::snprintf(text, sizeof(text), "%.9g", static_cast<double>(fValues[kGain].load()));
        return String(text);
    }

    void setState(const char*, const char* const value) override
    {
        fValues[kGain] = static_cast<float>(std::atof(value));
    }

    float getParameterValue(const uint32_t index) const override { return fValues[index].load(); }
    void setParameterValue(const uint32_t index, const float value) override { fValues[index].store(value); }

    // the meter moves on every block
    void run(const float** const inputs, float** const outputs, const uint32_t frames) override
    {
        std::memcpy(outputs[0], inputs[0], sizeof(float) * frames);
        fBlock = (fBlock + 1) % 64;
        fValues[kMeter].store(static_cast<float>(fBlock) / 64.0f);
    }

private:
    std::atomic<float> fValues[kParameterCount] = {};
    uint32_t fBlock = 0;

    static float programGain(const uint32_t index) { return index == 0 ? 0.25f : 0.75f; }
};

Plugin* createPlugin()
{
    return new NotificationsPlugin();
}

END_NAMESPACE_DAF

#include "daf/DafPluginMain.cpp"
USE_NAMESPACE_DAF

// DAF_ASSERT_EQUAL returns from main(); the scenarios below are functions of their own.
#define REQUIRE_EQUAL(v1, v2, msg) \
    do { if ((v1) != (v2)) { d_stderr2("Test condition failed: %s; file:%s line:%i", msg, __FILE__, __LINE__); \
                             std::exit(1); } } while (false)

namespace
{
typedef std::chrono::steady_clock Clock;

AudioComponent gComponent = nullptr;

OSStatus feed(void*, AudioUnitRenderActionFlags*, const AudioTimeStamp*, UInt32, const UInt32 frames,
              AudioBufferList* const data)
{
    for (UInt32 ch = 0; ch < data->mNumberBuffers; ++ch)
        std::memset(data->mBuffers[ch].mData, 0, sizeof(float) * frames);
    return noErr;
}

// what the listeners of one property heard; `alive` until the host takes the listener away
struct Heard {
    std::atomic<int> calls{0}, offMain{0}, element{-1};
    std::atomic<bool> alive{true};
};

void hear(void* const user, AudioUnit, AudioUnitPropertyID, const AudioUnitScope scope, const AudioUnitElement element)
{
    Heard& heard(*static_cast<Heard*>(user));
    REQUIRE_EQUAL(heard.alive.load(), true, "a removed listener must not be called");
    REQUIRE_EQUAL(scope, static_cast<AudioUnitScope>(kAudioUnitScope_Global), "a listener must hear the global scope");
    if (pthread_main_np() == 0)
        heard.offMain.fetch_add(1);
    heard.element.store(static_cast<int>(element));
    heard.calls.fetch_add(1);
}

struct Host {
    AudioUnit unit = nullptr;

    Host()
    {
        REQUIRE_EQUAL(AudioComponentInstanceNew(gComponent, &unit), noErr, "test AU must instantiate");
        const AURenderCallbackStruct callback = {feed, nullptr};
        REQUIRE_EQUAL(AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0,
                                           &callback, sizeof(callback)), noErr, "the input must connect");
    }

    ~Host()
    {
        AudioUnitUninitialize(unit);
        AudioComponentInstanceDispose(unit);
    }

    void initialize() { REQUIRE_EQUAL(AudioUnitInitialize(unit), noErr, "the unit must initialize"); }

    void listen(const AudioUnitPropertyID property, Heard& heard)
    {
        REQUIRE_EQUAL(AudioUnitAddPropertyListener(unit, property, hear, &heard), noErr, "a listener must register");
    }

    void stopListening(const AudioUnitPropertyID property, Heard& heard)
    {
        REQUIRE_EQUAL(AudioUnitRemovePropertyListenerWithUserData(unit, property, hear, &heard), noErr,
                      "a listener must come off");
    }

    void set(const uint32_t index, const float value)
    {
        REQUIRE_EQUAL(AudioUnitSetParameter(unit, index, kAudioUnitScope_Global, 0, value, 0), noErr,
                      "a parameter must set");
    }

    float get(const uint32_t index)
    {
        AudioUnitParameterValue value = -1.0f;
        REQUIRE_EQUAL(AudioUnitGetParameter(unit, index, kAudioUnitScope_Global, 0, &value), noErr,
                      "a parameter must read");
        return value;
    }

    OSStatus render(const UInt32 frames = 16)
    {
        std::vector<float> samples(frames);
        AudioBufferList output = {1, {{1, static_cast<UInt32>(sizeof(float)) * frames, samples.data()}}};
        AudioTimeStamp timestamp = {};
        timestamp.mFlags = kAudioTimeStampSampleTimeValid;
        AudioUnitRenderActionFlags flags = 0;
        return AudioUnitRender(unit, &flags, &timestamp, 0, frames, &output);
    }
};

template <class Function>
void onAnotherThread(const Function& function)
{
    std::thread(function).join();
}

// Runs the main run loop until `heard` has had a call or `seconds` have gone by.
bool spinUntilHeard(const Heard& heard, const double seconds)
{
    const Clock::time_point start = Clock::now();
    while (heard.calls.load() == 0 && std::chrono::duration<double>(Clock::now() - start).count() < seconds)
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, false);
    return heard.calls.load() != 0;
}

// -------------------------------------------------------------------------------------------------------------------

void parameterSetOffTheMainThread(const bool initialized)
{
    Host host;
    if (initialized)
        host.initialize();
    Heard heard, bypass;
    host.listen('DPFp', heard);
    host.listen(kAudioUnitProperty_BypassEffect, bypass);

    onAnotherThread([&host] { host.set(kGain, 0.5f); host.set(kGain, 0.6f); });
    REQUIRE_EQUAL(heard.offMain.load(), 0, "a parameter set off the main thread must not call a listener there");
    REQUIRE_EQUAL(host.get(kGain), 0.6f, "a parameter set off the main thread must reach the plugin at once");
    REQUIRE_EQUAL(spinUntilHeard(heard, 5.0), true,
                  initialized ? "a parameter set off the main thread must be told on it"
                              : "a parameter of an uninitialized unit set off the main thread must be told on it");
    REQUIRE_EQUAL(heard.calls.load(), 1, "a parameter set twice between two ticks must be told once");
    REQUIRE_EQUAL(heard.element.load(), static_cast<int>(kGain), "the listener must hear which parameter it is");
    REQUIRE_EQUAL(bypass.calls.load(), 0, "another parameter must not be told as bypass");

    onAnotherThread([&host] { host.set(kBypass, 1.0f); });
    REQUIRE_EQUAL(spinUntilHeard(bypass, 5.0), true, "bypass set as a parameter must reach the bypass property's listeners");
    REQUIRE_EQUAL(heard.element.load(), static_cast<int>(kBypass), "bypass set as a parameter must reach an editor");
    REQUIRE_EQUAL(heard.offMain.load() + bypass.offMain.load(), 0, "no listener may be called off the main thread");
}

void parameterSetOnTheMainThread()
{
    Host host;
    host.initialize();
    Heard heard, bypass;
    host.listen('DPFp', heard);
    host.listen(kAudioUnitProperty_BypassEffect, bypass);

    host.set(kGain, 0.5f);
    REQUIRE_EQUAL(heard.calls.load(), 1, "a parameter set on the main thread must be told at once");
    host.set(kGain, 0.5f);
    REQUIRE_EQUAL(heard.calls.load(), 1, "a parameter set to the value it has must not be told");
    host.set(kBypass, 1.0f);
    REQUIRE_EQUAL(heard.element.load(), static_cast<int>(kBypass), "bypass set as a parameter must reach an editor");
    REQUIRE_EQUAL(bypass.calls.load(), 1, "bypass set as a parameter must reach the bypass property's listeners");

    const UInt32 off = 0;
    REQUIRE_EQUAL(AudioUnitSetProperty(host.unit, kAudioUnitProperty_BypassEffect, kAudioUnitScope_Global, 0, &off,
                                       sizeof(off)), noErr, "the bypass property must set");
    REQUIRE_EQUAL(host.get(kBypass), 0.0f, "the bypass property must set the parameter");
    REQUIRE_EQUAL(bypass.calls.load(), 2, "bypass set as a property must reach the property's listeners");
    REQUIRE_EQUAL(heard.calls.load(), 3, "bypass set as a property must reach an editor");
    REQUIRE_EQUAL(heard.element.load(), static_cast<int>(kBypass), "an editor must hear that it is the bypass");
}

// A listener that closes an editor: it takes that editor's listener off, whose object goes with the window.
struct Closer {
    AudioUnit unit;
    AudioUnitPropertyID property;
    Heard* editor;
};

void closeEditor(void* const user, AudioUnit, AudioUnitPropertyID, AudioUnitScope, AudioUnitElement)
{
    Closer& closer(*static_cast<Closer*>(user));
    REQUIRE_EQUAL(AudioUnitRemovePropertyListenerWithUserData(closer.unit, closer.property, hear, closer.editor), noErr,
                  "a listener must be able to take another one off");
    closer.editor->alive.store(false);
}

void listenerTakesAnotherOneOff(const bool atOnce)
{
    Host host;
    host.initialize();
    Heard editor, other;
    Closer closer = {host.unit, 'DPFp', &editor};
    REQUIRE_EQUAL(AudioUnitAddPropertyListener(host.unit, 'DPFp', closeEditor, &closer), noErr,
                  "a listener must register");
    host.listen('DPFp', editor);
    host.listen('DPFp', other);
    if (atOnce)
        host.set(kGain, 0.5f);
    else
        onAnotherThread([&host] { host.set(kGain, 0.5f); });
    REQUIRE_EQUAL(spinUntilHeard(other, 5.0), true, "the listeners after one taken off must still hear");
    REQUIRE_EQUAL(editor.calls.load(), 0, "a listener that another one took off must not be called");
}

// A host that disposes the unit in one of its listeners and makes another one.
struct Replacer {
    std::unique_ptr<Host> host;
    Heard editor, bypass;
    bool replaced = false;
};

void replaceUnit(void* const user, AudioUnit, AudioUnitPropertyID, AudioUnitScope, AudioUnitElement)
{
    Replacer& replacer(*static_cast<Replacer*>(user));
    replacer.host.reset();
    replacer.host.reset(new Host());
    replacer.host->listen('DPFp', replacer.editor);
    replacer.host->listen(kAudioUnitProperty_BypassEffect, replacer.bypass);
    replacer.replaced = true;
}

void listenerReplacesTheUnit()
{
    // the allocator mostly gives the new unit the old one's address, but does not have to
    for (int round = 0; round < 10; ++round)
    {
        Replacer replacer;
        replacer.host.reset(new Host());
        REQUIRE_EQUAL(AudioUnitAddPropertyListener(replacer.host->unit, 'DPFp', replaceUnit, &replacer), noErr,
                      "a listener must register");
        // the gain is told first, and the bypass still waits when the unit goes
        onAnotherThread([&replacer] { replacer.host->set(kGain, 0.5f); replacer.host->set(kBypass, 1.0f); });
        const Clock::time_point start = Clock::now();
        while (! replacer.replaced && std::chrono::duration<double>(Clock::now() - start).count() < 5.0)
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, false);
        REQUIRE_EQUAL(replacer.replaced, true, "a parameter set off the main thread must be told on it");
        REQUIRE_EQUAL(replacer.editor.calls.load() + replacer.bypass.calls.load(), 0,
                      "a new unit must not tell what waited in the one it replaces");
    }
}

// The host's own parameter listeners (AUEventListener) hear of bypass set as a property.
void parameterEvent(void* const user, void*, const AudioUnitEvent* const event, UInt64, AudioUnitParameterValue)
{
    Heard& heard(*static_cast<Heard*>(user));
    heard.element.store(static_cast<int>(event->mArgument.mParameter.mParameterID));
    heard.calls.fetch_add(1);
}

void bypassPropertyIsAParameterEvent()
{
    Host host;
    Heard heard;
    AUEventListenerRef listener = nullptr;
    REQUIRE_EQUAL(AUEventListenerCreate(parameterEvent, &heard, CFRunLoopGetMain(), kCFRunLoopDefaultMode, 0.01f, 0.01f,
                                        &listener), noErr, "a parameter event listener must create");
    AudioUnitEvent event = {};
    event.mEventType = kAudioUnitEvent_ParameterValueChange;
    event.mArgument.mParameter.mAudioUnit = host.unit;
    event.mArgument.mParameter.mParameterID = kBypass;
    event.mArgument.mParameter.mScope = kAudioUnitScope_Global;
    REQUIRE_EQUAL(AUEventListenerAddEventType(listener, &heard, &event), noErr, "a parameter event must register");
    const UInt32 on = 1;
    REQUIRE_EQUAL(AudioUnitSetProperty(host.unit, kAudioUnitProperty_BypassEffect, kAudioUnitScope_Global, 0, &on,
                                       sizeof(on)), noErr, "the bypass property must set");
    REQUIRE_EQUAL(spinUntilHeard(heard, 5.0), true, "bypass set as a property must be a parameter event for the host");
    REQUIRE_EQUAL(heard.element.load(), static_cast<int>(kBypass), "the event must name the bypass parameter");
    AUListenerDispose(listener);
}

void meterMovedByRender()
{
    Host host;
    host.initialize();
    Heard heard;
    host.listen('DPFp', heard);
    onAnotherThread([&host] { REQUIRE_EQUAL(host.render(), noErr, "the unit must render"); });
    REQUIRE_EQUAL(heard.calls.load(), 0, "render must not call a listener");
    const uint16_t magic = 1337;
    REQUIRE_EQUAL(AudioUnitSetProperty(host.unit, 'DPFt', kAudioUnitScope_Global, 0, &magic, sizeof(magic)), noErr,
                  "an editor must be able to ask for what render left");
    REQUIRE_EQUAL(heard.calls.load(), 1, "an editor that asks must hear at once of the meter render moved");
    REQUIRE_EQUAL(heard.element.load(), static_cast<int>(kMeter), "the listener must hear that it is the meter");

    heard.calls.store(0);
    onAnotherThread([&host] { REQUIRE_EQUAL(host.render(), noErr, "the unit must render"); });
    REQUIRE_EQUAL(spinUntilHeard(heard, 5.0), true, "a meter render moved must be told without an editor's asking too");
    REQUIRE_EQUAL(heard.offMain.load(), 0, "a meter render moved must be told on the main thread");
}

void editorAsksForItsOwnOnly()
{
    Host host;
    host.initialize();
    Heard editor, bypass, error;
    host.listen('DPFp', editor);
    host.listen(kAudioUnitProperty_BypassEffect, bypass);
    host.listen(kAudioUnitProperty_LastRenderError, error);
    onAnotherThread([&host] {
        host.set(kGain, 0.5f);
        host.set(kBypass, 1.0f);
        REQUIRE_EQUAL(host.render(100000) != noErr, true, "a render past the maximum frames must fail");
    });
    const uint16_t magic = 1337;
    REQUIRE_EQUAL(AudioUnitSetProperty(host.unit, 'DPFt', kAudioUnitScope_Global, 0, &magic, sizeof(magic)), noErr,
                  "an editor must be able to ask for what is left for it");
    REQUIRE_EQUAL(editor.element.load(), static_cast<int>(kGain), "an editor that asks must hear of its parameters");
    REQUIRE_EQUAL(bypass.calls.load() + error.calls.load(), 0, "a host's own listener must not be told when an editor asks");
    REQUIRE_EQUAL(spinUntilHeard(bypass, 5.0) && spinUntilHeard(error, 5.0), true, "it must be told right after");
    REQUIRE_EQUAL(editor.element.load(), static_cast<int>(kBypass), "and the editor of the bypass with it");
}

void renderErrorIsTold()
{
    Host host;
    host.initialize();
    Heard heard;
    host.listen(kAudioUnitProperty_LastRenderError, heard);
    onAnotherThread([&host] {
        REQUIRE_EQUAL(host.render(100000) != noErr, true, "a render past the maximum frames must fail");
    });
    REQUIRE_EQUAL(heard.offMain.load(), 0, "a render error must not call a listener from render");
    REQUIRE_EQUAL(spinUntilHeard(heard, 5.0), true, "a render error must be told");
    OSStatus error = noErr;
    UInt32 size = sizeof(error);
    REQUIRE_EQUAL(AudioUnitGetProperty(host.unit, kAudioUnitProperty_LastRenderError, kAudioUnitScope_Global, 0, &error,
                                       &size), noErr, "the render error must read");
    REQUIRE_EQUAL(error, static_cast<OSStatus>(kAudioUnitErr_TooManyFramesToProcess), "the error must be render's");
}

void pickPreset(Host& host, const SInt32 number)
{
    const AUPreset preset = {number, nullptr};
    REQUIRE_EQUAL(AudioUnitSetProperty(host.unit, kAudioUnitProperty_PresentPreset, kAudioUnitScope_Global, 0, &preset,
                                       sizeof(preset)), noErr, "a factory preset must load");
}

SInt32 presentPreset(Host& host, char (&name)[32])
{
    AUPreset preset = {-2, nullptr};
    UInt32 size = sizeof(preset);
    REQUIRE_EQUAL(AudioUnitGetProperty(host.unit, kAudioUnitProperty_PresentPreset, kAudioUnitScope_Global, 0, &preset,
                                       &size), noErr, "the present preset must read");
    REQUIRE_EQUAL(preset.presetName != nullptr
                  && CFStringGetCString(preset.presetName, name, sizeof(name), kCFStringEncodingUTF8), true,
                  "the present preset must have a name");
    CFRelease(preset.presetName);
    return preset.presetNumber;
}

// the host gives the unit a preset of its user's, whose values it has set or restored
void nameUserPreset(Host& host, const CFStringRef name)
{
    const AUPreset preset = {-1, name};
    REQUIRE_EQUAL(AudioUnitSetProperty(host.unit, kAudioUnitProperty_PresentPreset, kAudioUnitScope_Global, 0, &preset,
                                       sizeof(preset)), noErr, "a user's preset must set");
}

void presetPickedAgainLoadsAgain()
{
    Host host;
    Heard editor;
    host.listen('DPFo', editor);
    pickPreset(host, 1);
    REQUIRE_EQUAL(host.get(kGain), 0.75f, "a factory preset must set its values");
    host.set(kGain, 0.1f);
    pickPreset(host, 1);
    REQUIRE_EQUAL(host.get(kGain), 0.75f, "the current factory preset picked again after an edit must load again");
    REQUIRE_EQUAL(editor.calls.load(), 2, "an editor must hear of each preset the host loads");
    char name[32];
    REQUIRE_EQUAL(presentPreset(host, name), 1, "the unit must have the preset picked");
    REQUIRE_EQUAL(std::strcmp(name, "Loud"), 0, "the unit must name the preset picked");
}

CFDictionaryRef saveState(Host& host)
{
    CFPropertyListRef state = nullptr;
    UInt32 size = sizeof(state);
    REQUIRE_EQUAL(AudioUnitGetProperty(host.unit, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &state, &size),
                  noErr, "a state must save");
    return static_cast<CFDictionaryRef>(state);
}

void restoreState(Host& host, const CFPropertyListRef state)
{
    REQUIRE_EQUAL(AudioUnitSetProperty(host.unit, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &state,
                                       sizeof(state)), noErr, "a state must restore");
}

// A state saved from a unit with `gain`, as the user's preset "Kept" or as an edit of the first factory preset, restored
// into one that has the second preset, and had another of the user's before.
void stateRestoredOverAPreset(const bool named, const float gain, const SInt32 presetAfter, const char* const nameAfter)
{
    CFDictionaryRef state = nullptr;
    {
        Host saved;
        if (! named)
            pickPreset(saved, 0);
        saved.set(kGain, gain);
        if (named)
            nameUserPreset(saved, CFSTR("Kept"));
        state = saveState(saved);
    }
    Host host;
    Heard heard;
    nameUserPreset(host, CFSTR("Earlier"));
    pickPreset(host, 1);
    host.listen(kAudioUnitProperty_PresentPreset, heard);
    restoreState(host, state);
    CFRelease(state);
    REQUIRE_EQUAL(host.get(kGain), gain, "a restored state must set its values");
    char name[32];
    REQUIRE_EQUAL(presentPreset(host, name), presetAfter, "a restored state must leave the unit with the preset it is");
    REQUIRE_EQUAL(std::strcmp(name, nameAfter), 0, "a restored state must leave the unit with that preset's name");
    REQUIRE_EQUAL(heard.calls.load(), 1, "a restored state must tell the host which preset the unit has");
    pickPreset(host, 1);
    REQUIRE_EQUAL(host.get(kGain), 0.75f, "a factory preset picked after a restored state must load");
}

// The user's preset "Kept", saved without a program or a snapshot, as another build may have it, restored over a
// factory preset.
void stateWithoutAProgramRestoredOverAPreset()
{
    Host host;
    nameUserPreset(host, CFSTR("Kept"));
    host.set(kGain, 0.4f);
    const CFDictionaryRef saved = saveState(host);
    const CFMutableDictionaryRef data = CFDictionaryCreateMutableCopy(nullptr, 0,
        static_cast<CFDictionaryRef>(CFDictionaryGetValue(saved, CFSTR(kAUPresetDataKey))));
    CFDictionaryRemoveValue(data, CFSTR("program"));
    CFDictionaryRemoveValue(data, CFSTR("states"));
    const CFMutableDictionaryRef state = CFDictionaryCreateMutableCopy(nullptr, 0, saved);
    CFDictionarySetValue(state, CFSTR(kAUPresetDataKey), data);
    CFRelease(data);
    CFRelease(saved);

    pickPreset(host, 1);
    Heard heard;
    host.listen(kAudioUnitProperty_PresentPreset, heard);
    restoreState(host, state);
    CFRelease(state);
    REQUIRE_EQUAL(host.get(kGain), 0.4f, "a state without a program must set its values");
    char name[32];
    REQUIRE_EQUAL(presentPreset(host, name), -1, "a state without a program must not leave a factory preset");
    REQUIRE_EQUAL(std::strcmp(name, "Kept"), 0, "a state without a program must bring its name");
    REQUIRE_EQUAL(heard.calls.load(), 1, "a state without a program must tell the host which preset the unit has");
}

void loadSnapshotInEditor(Host& host, const CFStringRef gain)
{
    const CFStringRef key = CFSTR("snapshot");
    const CFDictionaryRef state = CFDictionaryCreate(nullptr, reinterpret_cast<const void**>(const_cast<CFStringRef*>(&key)),
                                                     reinterpret_cast<const void**>(const_cast<CFStringRef*>(&gain)), 1,
                                                     &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    REQUIRE_EQUAL(AudioUnitSetProperty(host.unit, 'DPFs', kAudioUnitScope_Global, 0, &state, sizeof(state)), noErr,
                  "an editor's state must set");
    CFRelease(state);
}

// The user has a preset of their own, then loads a snapshot in the editor that is a factory preset, and one that is none.
void snapshotsFromTheEditor()
{
    Host host;
    char name[32];
    nameUserPreset(host, CFSTR("Earlier"));
    loadSnapshotInEditor(host, CFSTR("0.75"));
    REQUIRE_EQUAL(presentPreset(host, name), 1, "a snapshot that is a factory preset must be the unit's");
    REQUIRE_EQUAL(std::strcmp(name, "Loud"), 0, "a snapshot that is a factory preset must have its name");
    loadSnapshotInEditor(host, CFSTR("0.4"));
    REQUIRE_EQUAL(presentPreset(host, name), -1, "a snapshot that is none must not leave the factory preset");
    REQUIRE_EQUAL(std::strcmp(name, ""), 0, "a snapshot must not bring back a name from before the factory preset");
}

// A host that loads presets on another thread than the one that shows their names. The states are read from data, as
// from a file: their names are strings of their own, which go with the state.
void presetReadWhileStatesRestore()
{
    Host host;
    CFDataRef states[2];
    for (int i = 0; i < 2; ++i)
    {
        nameUserPreset(host, i == 0 ? CFSTR("A first preset of the user's") : CFSTR("A second one"));
        const CFDictionaryRef state = saveState(host);
        states[i] = CFPropertyListCreateData(nullptr, state, kCFPropertyListBinaryFormat_v1_0, 0, nullptr);
        CFRelease(state);
    }
    std::atomic<bool> stop(false);
    std::thread loader([&host, &states, &stop] {
        for (int i = 0; ! stop.load(); i ^= 1)
        {
            const CFPropertyListRef state = CFPropertyListCreateWithData(nullptr, states[i], kCFPropertyListImmutable,
                                                                         nullptr, nullptr);
            restoreState(host, state);
            CFRelease(state);
        }
    });
    char name[32];
    const Clock::time_point start = Clock::now();
    while (std::chrono::duration<double>(Clock::now() - start).count() < 1.0)
        REQUIRE_EQUAL(presentPreset(host, name), -1, "the preset must stay one of the user's");
    stop.store(true);
    loader.join();
    CFRelease(states[0]);
    CFRelease(states[1]);
}

// An editor opening and closing while the host renders and automates: each round's listener reads an object that is
// freed as soon as the listener is off.
void listenersComeAndGoWhileRendering()
{
    Host host;
    host.initialize();
    std::atomic<bool> stop(false);
    std::thread audio([&host, &stop] {
        float value = 0.0f;
        while (! stop.load())
        {
            value = value < 0.9f ? value + 0.01f : 0.0f;
            host.set(kGain, value);
            REQUIRE_EQUAL(host.render(), noErr, "the unit must render");
        }
    });
    int calls = 0;
    const Clock::time_point start = Clock::now();
    for (int round = 0; std::chrono::duration<double>(Clock::now() - start).count() < 1.0; ++round)
    {
        const std::unique_ptr<Heard> heard(new Heard());
        host.listen('DPFp', *heard);
        // most rounds close at once; some wait for the watch, or ask as an editor does
        if (round % 8 == 0)
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.005, false);
        else if (round % 8 == 4)
        {
            const uint16_t magic = 1337;
            AudioUnitSetProperty(host.unit, 'DPFt', kAudioUnitScope_Global, 0, &magic, sizeof(magic));
        }
        host.stopListening('DPFp', *heard);
        REQUIRE_EQUAL(heard->offMain.load(), 0, "no listener may be called off the main thread");
        calls += heard->calls.load();
        heard->alive.store(false);
    }
    stop.store(true);
    audio.join();
    REQUIRE_EQUAL(calls > 0, true, "the listeners must have heard of the automation");
}
}

int main()
{
    AudioComponentDescription description = {kType, kSubType, kManufacturer, 0, 0};
    const auto factory = [](const AudioComponentDescription* desc) -> AudioComponentPlugInInterface* {
        return static_cast<AudioComponentPlugInInterface*>(PluginAUFactory(desc));
    };
    gComponent = AudioComponentRegister(&description, CFSTR("DAF AU Notifications Test"), 0x10000, factory);
    DAF_ASSERT_NOT_EQUAL(gComponent, nullptr, "test AU must register");

    parameterSetOffTheMainThread(true);
    parameterSetOffTheMainThread(false);
    parameterSetOnTheMainThread();
    listenerTakesAnotherOneOff(true);
    listenerTakesAnotherOneOff(false);
    listenerReplacesTheUnit();
    bypassPropertyIsAParameterEvent();
    meterMovedByRender();
    editorAsksForItsOwnOnly();
    renderErrorIsTold();
    presetPickedAgainLoadsAgain();
    stateRestoredOverAPreset(true, 0.4f, -1, "Kept");
    stateRestoredOverAPreset(true, 0.25f, 0, "Quiet");
    stateRestoredOverAPreset(false, 0.4f, -1, "");
    stateRestoredOverAPreset(false, 0.25f, 0, "Quiet");
    stateWithoutAProgramRestoredOverAPreset();
    snapshotsFromTheEditor();
    presetReadWhileStatesRestore();
    listenersComeAndGoWhileRendering();
    return 0;
}
