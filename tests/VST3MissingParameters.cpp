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

/* How the VST3 wrapper compiled into this test restores a host state that does not name every parameter, with main()
 * as the host: the same states and expectations as CLAPMissingParameters (see there and plugin-programs/), read both
 * from the plugin and as the edit controller reports them to the host. The VST3 controller keeps a cache of the
 * values, which a restore has to keep in step with the plugin.
 *
 * Built with DAF_PLUGIN_DEFAULT_MISSING_PARAMETERS_ON_RESTORE (VST3MissingParameters), a parameter the state does not
 * set takes its default, in the plugin and in what the host reads. Built without it
 * (VST3MissingParametersLegacy), the plugin keeps the saved program's value, as before the macro existed. */

#define DAF_PLUGIN_TARGET_VST3
#define DAF_TEST_NO_DGL

#include "tests.hpp"
#include "plugin-programs/ProgramsTestPlugin.hpp"
#include "daf/DafPluginMain.cpp"

#include <algorithm>
#include <cstring>
#include <cmath>
#include <initializer_list>
#include <string>
#include <utility>

// --------------------------------------------------------------------------------------------------------------------

static std::string gStreamReadData;
static std::size_t gStreamReadOffset = 0;

static v3_bstream_cpp gStream;
static v3_bstream_cpp* gStreamPtr = &gStream;

static v3_result V3_API no_interface(void*, const v3_tuid, void** const obj) { *obj = nullptr; return V3_NO_INTERFACE; }
static uint32_t V3_API static_ref(void*) { return 1; }

static v3_result V3_API stream_read(void*, void* const buffer, int32_t requested, int32_t* const read)
{
    const std::size_t count = std::min<std::size_t>(requested, gStreamReadData.size() - gStreamReadOffset);
    std::memcpy(buffer, gStreamReadData.data() + gStreamReadOffset, count);
    gStreamReadOffset += count;
    if (read != nullptr) *read = static_cast<int32_t>(count);
    return V3_OK;
}

static v3_result V3_API stream_write(void*, void*, const int32_t size, int32_t* const written)
{
    if (written != nullptr) *written = size;
    return V3_OK;
}

static v3_result V3_API stream_seek(void*, int64_t, int32_t, int64_t*) { return V3_NOT_IMPLEMENTED; }
static v3_result V3_API stream_tell(void*, int64_t*) { return V3_NOT_IMPLEMENTED; }

// what the host reads goes through a normalized double; a value it rounds that way is still the same value
static bool near(const double a, const double b)
{
    return std::abs(a - b) < 1e-6;
}

// A state as the wrappers write it: the program (none when negative), then the parameter list unless there is none,
// each entry a symbol and its value.
static std::string makeState(const int program, const bool parameterList,
                             const std::initializer_list<std::pair<const char*, const char*>> parameters)
{
    std::string state;
    const auto token = [&state](const std::string& value) { state += value; state += '\0'; };
    if (program >= 0)
    {
        token("__daf_program__");
        token(std::to_string(program));
    }
    if (parameterList)
    {
        token("__daf_parameters_begin__");
        for (const auto& parameter : parameters)
        {
            token(parameter.first);
            token(parameter.second);
        }
        token("__daf_parameters_end__");
    }
    state += '\xfe';
    state += '\0';
    return state;
}

struct Instance {
    v3_component_cpp** component = nullptr;
    v3_edit_controller_cpp** controller = nullptr;

    ~Instance()
    {
        if (controller != nullptr)
            v3_cpp_obj_unref(controller);
        if (component != nullptr)
        {
            v3_cpp_obj_terminate(component);
            v3_cpp_obj_unref(component);
        }
    }

    bool create(v3_plugin_factory_cpp** const factory, const v3_tuid classId)
    {
        if ((*factory)->v1.create_instance(factory, classId, v3_component_iid, (void**)&component) != V3_OK
            || component == nullptr)
            return false;
        if (v3_cpp_obj_initialize(component, nullptr) != V3_OK)
            return false;
        return v3_cpp_obj_query_interface(component, v3_edit_controller_iid, &controller) == V3_OK
            && controller != nullptr;
    }

    bool load(const std::string& saved)
    {
        gStreamReadData = saved;
        gStreamReadOffset = 0;
        return (*component)->comp.set_state(component, (v3_bstream**)&gStreamPtr) == V3_OK;
    }

    // the plain value the edit controller reports to the host
    double hostValue(const uint32_t index)
    {
        const v3_param_id id = static_cast<v3_param_id>(kVst3InternalParameterCount + index);
        const double normalized = (*controller)->ctrl.get_parameter_normalised(controller, id);
        return (*controller)->ctrl.normalised_parameter_to_plain(controller, id, normalized);
    }
};

int main()
{
    USE_NAMESPACE_DAF;

   #if defined(DAF_OS_WINDOWS)
    DAF_ASSERT_EQUAL(InitDll(), true, "InitDll must succeed");
   #elif defined(DAF_OS_MAC)
    DAF_ASSERT_EQUAL(bundleEntry(nullptr), true, "bundleEntry must succeed");
   #else
    DAF_ASSERT_EQUAL(ModuleEntry(nullptr), true, "ModuleEntry must succeed");
   #endif

    gStream.query_interface = no_interface;
    gStream.ref = gStream.unref = static_ref;
    gStream.stream.read = stream_read;
    gStream.stream.write = stream_write;
    gStream.stream.seek = stream_seek;
    gStream.stream.tell = stream_tell;

    v3_plugin_factory_cpp** const factory = (v3_plugin_factory_cpp**)GetPluginFactory();
    DAF_ASSERT_NOT_EQUAL(factory, nullptr, "GetPluginFactory must return the factory");
    v3_class_info info = {};
    DAF_ASSERT_EQUAL((*factory)->v1.get_class_info(factory, 0, &info), V3_OK, "get_class_info must succeed");

   #if DAF_PLUGIN_DEFAULT_MISSING_PARAMETERS_ON_RESTORE
    const bool optIn = true;
   #else
    const bool optIn = false;
   #endif
    const float addedDefault = kProgramsTestDefaults[kParamAdded];

    // a state that does not name "added", after each program
    for (uint32_t program = 0; program < kProgramsTestProgramCount; ++program)
    {
        Instance instance;
        DAF_ASSERT_EQUAL(instance.create(factory, info.class_id), true, "the component must instantiate");
        DAF_ASSERT_EQUAL(instance.load(makeState(static_cast<int>(program), true, { { "old", "2" }, { "integer", "4" } })),
                         true, "a state that does not name a parameter must load");
        DAF_ASSERT_EQUAL(gPluginValues[kParamOld], 2.0f, "a parameter the state names must take the saved value");
        DAF_ASSERT_EQUAL(gPluginValues[kParamInteger], 4.0f, "an integer parameter the state names must take the saved value");
        DAF_ASSERT_EQUAL(near(instance.hostValue(kParamOld), 2.0), true, "the host must read the saved value");
        DAF_ASSERT_EQUAL(gPluginValues[kParamAdded], optIn ? addedDefault : kProgramsTestPrograms[program].added,
                         optIn ? "a parameter the state does not name must take its default"
                               : "without the macro, a parameter the state does not name must keep the program's value");
        if (optIn)
            DAF_ASSERT_EQUAL(near(instance.hostValue(kParamAdded), addedDefault), true,
                             "the host must read the default the plugin holds");
    }

    // a state that names "added" keeps its value
    {
        Instance instance;
        DAF_ASSERT_EQUAL(instance.create(factory, info.class_id), true, "the component must instantiate");
        DAF_ASSERT_EQUAL(instance.load(makeState(1, true, { { "old", "2" }, { "added", "0.375" }, { "integer", "4" } })),
                         true, "a state naming every parameter must load");
        DAF_ASSERT_EQUAL(gPluginValues[kParamAdded], 0.375f, "a parameter the state names must take the saved value");
        DAF_ASSERT_EQUAL(near(instance.hostValue(kParamAdded), 0.375), true, "the host must read the saved value");
    }

    // a value that cannot be used
    {
        Instance instance;
        DAF_ASSERT_EQUAL(instance.create(factory, info.class_id), true, "the component must instantiate");
        DAF_ASSERT_EQUAL(instance.load(makeState(1, true, { { "old", "2" }, { "added", "nan" }, { "integer", "4" } })),
                         true, "a state with a value that is not a number must load");
        DAF_ASSERT_EQUAL(gPluginValues[kParamOld], 2.0f, "the other parameters must take their saved values");
        DAF_ASSERT_EQUAL(gPluginValues[kParamAdded], optIn ? addedDefault : kProgramsTestPrograms[1].added,
                         optIn ? "a parameter whose saved value cannot be used must take its default"
                               : "without the macro, a value that cannot be used must leave the program's value");
        if (optIn)
            DAF_ASSERT_EQUAL(near(instance.hostValue(kParamAdded), addedDefault), true,
                             "the host must read the default the plugin holds");
    }

    // a state with no parameter list leaves the program's values
    {
        Instance instance;
        DAF_ASSERT_EQUAL(instance.create(factory, info.class_id), true, "the component must instantiate");
        DAF_ASSERT_EQUAL(instance.load(makeState(1, false, {})), true, "a state with only a program must load");
        DAF_ASSERT_EQUAL(gPluginValues[kParamOld], kProgramsTestPrograms[1].old,
                         "a state with no parameter list must leave the program's values");
        DAF_ASSERT_EQUAL(gPluginValues[kParamAdded], kProgramsTestPrograms[1].added,
                         "a state with no parameter list must not restore defaults");
    }

    // no program, into an instance that holds another value
    {
        Instance instance;
        DAF_ASSERT_EQUAL(instance.create(factory, info.class_id), true, "the component must instantiate");
        DAF_ASSERT_EQUAL(instance.load(makeState(-1, true, { { "old", "3" }, { "added", "0.875" }, { "integer", "1" } })),
                         true, "a state without a program must load");
        DAF_ASSERT_EQUAL(gPluginValues[kParamAdded], 0.875f, "a state without a program must apply its values");
        DAF_ASSERT_EQUAL(instance.load(makeState(-1, true, { { "old", "2" }, { "integer", "4" } })), true,
                         "a state without a program that does not name a parameter must load");
        DAF_ASSERT_EQUAL(gPluginValues[kParamAdded], optIn ? addedDefault : 0.875f,
                         optIn ? "a parameter the state does not name must take its default, also without a program"
                               : "without the macro or a program, a parameter the state does not name must keep its value");
        DAF_ASSERT_EQUAL(near(instance.hostValue(kParamAdded), gPluginValues[kParamAdded]), true,
                         "the host must read what the plugin holds");
    }

    DAF_ASSERT_EQUAL(gTriggerWrites, 0u, "no restore may press the trigger");
    DAF_ASSERT_EQUAL(gOutputWrites, 0u, "no restore may set the output");

    (*factory)->unref(factory);

   #if defined(DAF_OS_WINDOWS)
    ExitDll();
   #elif defined(DAF_OS_MAC)
    bundleExit();
   #else
    ModuleExit();
   #endif

    d_stdout(optIn ? "VST3 missing parameter tests passed" : "VST3 missing parameter tests passed (legacy restore)");
    return 0;
}
