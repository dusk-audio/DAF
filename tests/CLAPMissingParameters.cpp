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

/* How the CLAP wrapper compiled into this test restores a host state that does not name every parameter, with main()
 * as the host. The plugin (plugin-programs/) has programs and a parameter snapshot state; its "added" parameter stands
 * for one that a later build added, which the older states restored here do not name. Each restore goes to a new
 * instance, as when a host opens a session, except where it says otherwise.
 *
 * Built with DAF_PLUGIN_DEFAULT_MISSING_PARAMETERS_ON_RESTORE (CLAPMissingParameters):
 * - a state that does not name "added" restores it to its default, after the saved program has set it, whichever
 *   program the state names and when it names none, also into an instance that held another value, and also from a
 *   state saved before the framework was renamed, which names bypass by its old symbol;
 * - a value the state names but the wrapper refuses restores the default too;
 * - a state with an empty parameter list restores every parameter to its default;
 * - a parameter the state names keeps the saved value; a state with no parameter list, and a parameter snapshot,
 *   leave the values they set, as without the macro;
 * - the trigger and the output are given no value.
 *
 * Built without it (CLAPMissingParametersLegacy): the same states leave "added" at the saved program's value, or at
 * the value it had when the state names no program, as before the macro existed.
 *
 * A CLAP host reads values from the plugin itself (get_value); the wrapper's own copy of them only feeds a UI, which
 * this plugin does not have, so these tests cannot see it. VST3MissingParameters checks the VST3 wrapper's copy, which
 * hosts do read. */

#define DAF_PLUGIN_TARGET_CLAP
#define DAF_TEST_NO_DGL

#include "tests.hpp"
#include "plugin-programs/ProgramsTestPlugin.hpp"
#include "daf/DafPluginMain.cpp"

#include <algorithm>
#include <cstring>
#include <initializer_list>
#include <string>
#include <utility>

// --------------------------------------------------------------------------------------------------------------------

static const void* CLAP_ABI host_get_extension(const clap_host_t*, const char*) { return nullptr; }
static void CLAP_ABI host_request(const clap_host_t*) {}

struct ReadStream {
    std::string data;
    std::size_t offset;
    clap_istream_t stream;

    explicit ReadStream(const std::string& state)
        : data(state),
          offset(0)
    {
        stream.ctx = this;
        stream.read = read;
    }

    static int64_t CLAP_ABI read(const clap_istream_t* const stream, void* const buffer, const uint64_t size)
    {
        ReadStream* const self = static_cast<ReadStream*>(stream->ctx);
        const std::size_t count = std::min<std::size_t>(size, self->data.size() - self->offset);
        std::memcpy(buffer, self->data.data() + self->offset, count);
        self->offset += count;
        return static_cast<int64_t>(count);
    }
};

// A state as the wrappers write it, with the section markers of `markers` ("__daf_", or "__dpf_" as written before
// the framework was renamed): the program (none when negative), the parameter snapshot state if given, then the
// parameter list unless there is none, each entry a symbol and its value.
static std::string makeState(const char* const markers, const int program, const char* const snapshot,
                             const bool parameterList,
                             const std::initializer_list<std::pair<const char*, const char*>> parameters)
{
    std::string state;
    const auto token = [&state](const std::string& value) { state += value; state += '\0'; };
    const std::string prefix(markers);
    if (program >= 0)
    {
        token(prefix + "program__");
        token(std::to_string(program));
    }
    if (snapshot != nullptr)
    {
        token(prefix + "state_begin__");
        token(kProgramsTestSnapshotKey);
        token(snapshot);
        token(prefix + "state_end__");
    }
    if (parameterList)
    {
        token(prefix + "parameters_begin__");
        for (const auto& parameter : parameters)
        {
            token(parameter.first);
            token(parameter.second);
        }
        token(prefix + "parameters_end__");
    }
    state += '\xfe';
    state += '\0';
    return state;
}

static std::string makeState(const int program, const bool parameterList,
                             const std::initializer_list<std::pair<const char*, const char*>> parameters)
{
    return makeState("__daf_", program, nullptr, parameterList, parameters);
}

struct Instance {
    const clap_plugin_t* plugin = nullptr;
    const clap_plugin_params_t* params = nullptr;
    const clap_plugin_state_t* state = nullptr;

    ~Instance()
    {
        if (plugin != nullptr)
            plugin->destroy(plugin);
    }

    bool create(const clap_plugin_factory_t* const factory, const clap_host_t* const host)
    {
        plugin = factory->create_plugin(factory, host, DAF_PLUGIN_CLAP_ID);
        if (plugin == nullptr || ! plugin->init(plugin))
            return false;
        params = static_cast<const clap_plugin_params_t*>(plugin->get_extension(plugin, CLAP_EXT_PARAMS));
        state = static_cast<const clap_plugin_state_t*>(plugin->get_extension(plugin, CLAP_EXT_STATE));
        return params != nullptr && state != nullptr;
    }

    bool load(const std::string& saved)
    {
        ReadStream stream(saved);
        return state->load(plugin, &stream.stream);
    }

    // what the host reads, or -1, which no parameter here can hold, if it cannot
    double value(const uint32_t index)
    {
        double value = 0.0;
        return params->get_value(plugin, index, &value) ? value : -1.0;
    }
};

int main()
{
    USE_NAMESPACE_DAF;

    const clap_host_t host = {
        CLAP_VERSION, nullptr, "DAF tests", "DAF", "", "1.0",
        host_get_extension, host_request, host_request, host_request
    };

    DAF_ASSERT_EQUAL(clap_entry.init(""), true, "clap_entry.init must succeed");

    const clap_plugin_factory_t* const factory =
        static_cast<const clap_plugin_factory_t*>(clap_entry.get_factory(CLAP_PLUGIN_FACTORY_ID));
    DAF_ASSERT_NOT_EQUAL(factory, nullptr, "the plugin factory must be available");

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
    const double addedDefault = kProgramsTestDefaults[kParamAdded];

    // a state that does not name "added", after each program
    for (uint32_t program = 0; program < kProgramsTestProgramCount; ++program)
    {
        Instance instance;
        DAF_ASSERT_EQUAL(instance.create(factory, &host), true, "the plugin must instantiate");
        DAF_ASSERT_EQUAL(instance.load(makeState(static_cast<int>(program), true, { { "old", "2" }, { "integer", "4" } })),
                         true, "a state that does not name a parameter must load");
        DAF_ASSERT_EQUAL(instance.value(kParamOld), 2.0, "a parameter the state names must take the saved value");
        DAF_ASSERT_EQUAL(instance.value(kParamInteger), 4.0, "an integer parameter the state names must take the saved value");
        DAF_ASSERT_EQUAL(instance.value(kParamAdded), optIn ? addedDefault : double(kProgramsTestPrograms[program].added),
                         optIn ? "a parameter the state does not name must take its default"
                               : "without the macro, a parameter the state does not name must keep the program's value");
    }

    // a state that names "added" keeps its value
    {
        Instance instance;
        DAF_ASSERT_EQUAL(instance.create(factory, &host), true, "the plugin must instantiate");
        DAF_ASSERT_EQUAL(instance.load(makeState(1, true, { { "old", "2" }, { "added", "0.375" }, { "integer", "4" } })),
                         true, "a state naming every parameter must load");
        DAF_ASSERT_EQUAL(instance.value(kParamAdded), 0.375, "a parameter the state names must take the saved value");
    }

    // a value the wrapper refuses
    {
        Instance instance;
        DAF_ASSERT_EQUAL(instance.create(factory, &host), true, "the plugin must instantiate");
        DAF_ASSERT_EQUAL(instance.load(makeState(1, true, { { "old", "2" }, { "added", "nan" }, { "integer", "4" } })),
                         true, "a state with a value that is not a number must load");
        DAF_ASSERT_EQUAL(instance.value(kParamOld), 2.0, "the other parameters must take their saved values");
        DAF_ASSERT_EQUAL(instance.value(kParamInteger), 4.0, "the parameters after it must take their saved values");
        DAF_ASSERT_EQUAL(instance.value(kParamAdded), optIn ? addedDefault : double(kProgramsTestPrograms[1].added),
                         optIn ? "a parameter whose saved value is refused must take its default"
                               : "without the macro, a refused value must leave the program's value");
    }

    // a state with no parameter list leaves the program's values
    {
        Instance instance;
        DAF_ASSERT_EQUAL(instance.create(factory, &host), true, "the plugin must instantiate");
        DAF_ASSERT_EQUAL(instance.load(makeState(1, false, {})), true, "a state with only a program must load");
        DAF_ASSERT_EQUAL(instance.value(kParamOld), double(kProgramsTestPrograms[1].old),
                         "a state with no parameter list must leave the program's values");
        DAF_ASSERT_EQUAL(instance.value(kParamAdded), double(kProgramsTestPrograms[1].added),
                         "a state with no parameter list must not restore defaults");
    }

    // an empty parameter list names no parameter
    {
        Instance instance;
        DAF_ASSERT_EQUAL(instance.create(factory, &host), true, "the plugin must instantiate");
        DAF_ASSERT_EQUAL(instance.load(makeState(1, true, {})), true, "a state with an empty parameter list must load");
        DAF_ASSERT_EQUAL(instance.value(kParamOld), optIn ? double(kProgramsTestDefaults[kParamOld])
                                                          : double(kProgramsTestPrograms[1].old),
                         optIn ? "an empty parameter list must restore every parameter to its default"
                               : "without the macro, an empty parameter list must leave the program's values");
        DAF_ASSERT_EQUAL(instance.value(kParamAdded), optIn ? addedDefault : double(kProgramsTestPrograms[1].added),
                         optIn ? "an empty parameter list must restore every parameter to its default"
                               : "without the macro, an empty parameter list must leave the program's values");
    }

    // no program, into an instance that holds another value
    {
        Instance instance;
        DAF_ASSERT_EQUAL(instance.create(factory, &host), true, "the plugin must instantiate");
        DAF_ASSERT_EQUAL(instance.load(makeState(-1, true, { { "old", "3" }, { "added", "0.875" }, { "integer", "1" } })),
                         true, "a state without a program must load");
        DAF_ASSERT_EQUAL(instance.value(kParamAdded), 0.875, "a state without a program must apply its values");
        DAF_ASSERT_EQUAL(instance.load(makeState(-1, true, { { "old", "2" }, { "integer", "4" } })), true,
                         "a state without a program that does not name a parameter must load");
        DAF_ASSERT_EQUAL(instance.value(kParamAdded), optIn ? addedDefault : 0.875,
                         optIn ? "a parameter the state does not name must take its default, also without a program"
                               : "without the macro or a program, a parameter the state does not name must keep its value");
    }

    // a state saved before the framework was renamed: "__dpf_" markers, bypass under its old symbol
    {
        Instance instance;
        DAF_ASSERT_EQUAL(instance.create(factory, &host), true, "the plugin must instantiate");
        DAF_ASSERT_EQUAL(instance.load(makeState("__dpf_", 1, nullptr, true,
                                                 { { "old", "2" }, { "integer", "4" }, { "dpf_bypass", "1" } })),
                         true, "a state saved before the rename must load");
        DAF_ASSERT_EQUAL(instance.value(kParamBypass), 1.0, "bypass named by its old symbol must take the saved value");
        DAF_ASSERT_EQUAL(instance.value(kParamOld), 2.0, "the parameters it names must take their saved values");
        DAF_ASSERT_EQUAL(instance.value(kParamAdded), optIn ? addedDefault : double(kProgramsTestPrograms[1].added),
                         optIn ? "a parameter a state from before the rename does not name must take its default"
                               : "without the macro, a parameter it does not name must keep the program's value");
    }

    // a parameter snapshot: the plugin sets every parameter from it, and nothing is restored to a default
    {
        Instance instance;
        DAF_ASSERT_EQUAL(instance.create(factory, &host), true, "the plugin must instantiate");
        DAF_ASSERT_EQUAL(instance.load(makeState("__daf_", 1, "3 0.875 1 0", true, { { "old", "2" }, { "integer", "4" } })),
                         true, "a state with a parameter snapshot must load");
        DAF_ASSERT_EQUAL(instance.value(kParamOld), 3.0, "a parameter snapshot must set the parameters");
        DAF_ASSERT_EQUAL(instance.value(kParamAdded), 0.875, "a parameter snapshot must not be followed by defaults");
        DAF_ASSERT_EQUAL(instance.value(kParamInteger), 1.0, "a parameter snapshot must not be followed by defaults");
    }

    DAF_ASSERT_EQUAL(gTriggerWrites, 0u, "no restore may press the trigger");
    DAF_ASSERT_EQUAL(gOutputWrites, 0u, "no restore may set the output");

    clap_entry.deinit();

    d_stdout(optIn ? "CLAP missing parameter tests passed" : "CLAP missing parameter tests passed (legacy restore)");
    return 0;
}
