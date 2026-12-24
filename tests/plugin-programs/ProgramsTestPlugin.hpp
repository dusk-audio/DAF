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

/* A plugin with programs, for testing how the format wrappers restore a host state in-process. A *MissingParameters
 * test defines DAF_PLUGIN_TARGET_<format>, includes this file and then daf/DafPluginMain.cpp, as the *Wrapper tests
 * do with WrapperTestPlugin.hpp, and main() acts as the host.
 *
 * "added" stands for a parameter that a later build added: the states the tests restore as an older build's do not
 * name it. Its default is neither 0 nor either program's value, so a restore that leaves it anywhere but at its
 * default shows. Both programs set it. The bypass designation is there for states that name it by its symbol from
 * before the framework was renamed. The trigger and the output count the values a wrapper gives them, which no
 * restore may do.
 *
 * Its one state, "snapshot", is a parameter snapshot (kStateIsParameterSnapshot), as some plugins keep: a restored
 * state that carries it sets the parameters from it alone, and the wrappers skip the program and the parameter list.
 */

#pragma once

#include "daf/DafPlugin.hpp"

#include <cstdio>
#include <cstring>

START_NAMESPACE_DAF

// --------------------------------------------------------------------------------------------------------------------

enum ProgramsTestParameters {
    kParamOld,      // 0..10, default 1
    kParamAdded,    // 0..1, default 0.25
    kParamInteger,  // integer 0..4, default 2
    kParamBypass,   // the bypass designation, default 0
    kParamTrigger,  // trigger, default 0
    kParamOutput,   // output
    kParamCount
};

// the symbols the tests' states use; the bypass designation's is the framework's own
static constexpr const char* const kProgramsTestSymbols[kParamCount] = {
    "old", "added", "integer", nullptr, "trigger", "output"
};

static constexpr const float kProgramsTestDefaults[kParamCount] = { 1.0f, 0.25f, 2.0f, 0.0f, 0.0f, 0.0f };

struct ProgramsTestProgram {
    const char* name;
    float old, added, integer;
};

static constexpr const ProgramsTestProgram kProgramsTestPrograms[] = {
    { "First",  5.0f, 0.5f,  0.0f },
    { "Second", 7.0f, 0.75f, 3.0f },
};

static constexpr const uint32_t kProgramsTestProgramCount =
    sizeof(kProgramsTestPrograms) / sizeof(kProgramsTestPrograms[0]);

// the parameter snapshot: "old added integer bypass"
static constexpr const char* const kProgramsTestSnapshotKey = "snapshot";

static bool decodeProgramsTestSnapshot(const char* const text, float values[4])
{
    return text != nullptr && std::sscanf(text, "%f %f %f %f", &values[0], &values[1], &values[2], &values[3]) == 4;
}

static uint32_t gTriggerWrites = 0;
static uint32_t gOutputWrites = 0;

// Called once, before the plugin takes the next value: for a test to stand in for a thread that comes in between.
static void (*gOnNextParameterValue)() = nullptr;
// The same, between the next time "old" is read and what the reader does with the value.
static void (*gOnNextOldRead)() = nullptr;

// what the plugin holds, which a test compares with what the format reports to the host; one instance at a time
static float gPluginValues[kParamCount] = {};

class ProgramsTestPlugin : public Plugin
{
public:
    ProgramsTestPlugin()
        : Plugin(kParamCount, kProgramsTestProgramCount, 1)
    {
        for (uint32_t i = 0; i < kParamCount; ++i)
            set(i, kProgramsTestDefaults[i]);
    }

protected:
    const char* getLabel() const override { return "ProgramsTest"; }
    const char* getMaker() const override { return "DAF"; }
    const char* getLicense() const override { return "ISC"; }
    uint32_t getVersion() const override { return d_version(1, 0, 0); }

    void initParameter(const uint32_t index, Parameter& parameter) override
    {
        if (index == kParamBypass)
        {
            parameter.initDesignation(kParameterDesignationBypass);
            return;
        }

        parameter.name = parameter.symbol = kProgramsTestSymbols[index];
        parameter.ranges.def = kProgramsTestDefaults[index];
        parameter.ranges.min = 0.0f;

        switch (index)
        {
        case kParamOld:
            parameter.hints = kParameterIsAutomatable;
            parameter.ranges.max = 10.0f;
            break;
        case kParamAdded:
            parameter.hints = kParameterIsAutomatable;
            parameter.ranges.max = 1.0f;
            break;
        case kParamInteger:
            parameter.hints = kParameterIsAutomatable | kParameterIsInteger;
            parameter.ranges.max = 4.0f;
            break;
        case kParamTrigger:
            parameter.hints = kParameterIsAutomatable | kParameterIsTrigger;
            parameter.ranges.max = 1.0f;
            break;
        case kParamOutput:
            parameter.hints = kParameterIsOutput;
            parameter.ranges.max = 1.0f;
            break;
        }
    }

    void initProgramName(const uint32_t index, String& programName) override
    {
        programName = kProgramsTestPrograms[index].name;
    }

    void initState(const uint32_t, State& state) override
    {
        state.key = kProgramsTestSnapshotKey;
        state.label = "Snapshot";
        state.defaultValue = "";
        state.hints = kStateIsHostReadable | kStateIsParameterSnapshot;
    }

    bool validateStateValue(const char* const key, const char* const value) const override
    {
        float values[4];
        return std::strcmp(key, kProgramsTestSnapshotKey) == 0 && decodeProgramsTestSnapshot(value, values);
    }

    String getState(const char* const key) const override
    {
        if (std::strcmp(key, kProgramsTestSnapshotKey) != 0)
            return String();
        char text[96];
        std::snprintf(text, sizeof(text), "%.9g %.9g %.9g %.9g", static_cast<double>(fValues[kParamOld]),
                      static_cast<double>(fValues[kParamAdded]), static_cast<double>(fValues[kParamInteger]),
                      static_cast<double>(fValues[kParamBypass]));
        return String(text);
    }

    void setState(const char* const key, const char* const value) override
    {
        float values[4];
        if (std::strcmp(key, kProgramsTestSnapshotKey) != 0 || ! decodeProgramsTestSnapshot(value, values))
            return;
        set(kParamOld, values[0]);
        set(kParamAdded, values[1]);
        set(kParamInteger, values[2]);
        set(kParamBypass, values[3]);
    }

    float getParameterValue(const uint32_t index) const override
    {
        const float value = fValues[index];
        if (void (*const callback)() = index == kParamOld ? gOnNextOldRead : nullptr)
        {
            gOnNextOldRead = nullptr;
            callback();
        }
        return value;
    }

    void setParameterValue(const uint32_t index, const float value) override
    {
        if (index == kParamTrigger)
            ++gTriggerWrites;
        else if (index == kParamOutput)
            ++gOutputWrites;
        if (void (*const callback)() = gOnNextParameterValue)
        {
            gOnNextParameterValue = nullptr;
            callback();
        }
        set(index, value);
    }

    void loadProgram(const uint32_t index) override
    {
        const ProgramsTestProgram& program(kProgramsTestPrograms[index]);
        set(kParamOld, program.old);
        set(kParamAdded, program.added);
        set(kParamInteger, program.integer);
    }

    void run(const float** const inputs, float** const outputs, const uint32_t frames) override
    {
        if (outputs[0] != inputs[0])
            std::memcpy(outputs[0], inputs[0], sizeof(float) * frames);
    }

private:
    float fValues[kParamCount];

    void set(const uint32_t index, const float value)
    {
        fValues[index] = gPluginValues[index] = value;
    }

    DAF_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ProgramsTestPlugin)
};

Plugin* createPlugin()
{
    return new ProgramsTestPlugin();
}

// --------------------------------------------------------------------------------------------------------------------

END_NAMESPACE_DAF
