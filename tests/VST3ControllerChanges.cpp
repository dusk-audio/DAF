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

/* Changes that a host tells the edit controller of, through the VST3 wrapper compiled into this test, with main() as the
 * host, on the plugin with programs of the *MissingParameters tests (see plugin-programs/).
 *
 * A host hands one change to the component's process() and to the edit controller, which here are one object around one
 * plugin, and it may do so in either order.
 *
 * Program changes: automation of other parameters that came with the change or after it must survive the controller's
 * call, and a program that only the controller is told of must load each time, whatever process() had before.
 *
 * Parameter changes: with no audio running, process() has them late or not at all before the state is saved, so the
 * plugin must take the controller's. While blocks run, whatever the transport does, the controller is only shown what
 * process() has already had, late, and that must not reach the plugin again. */

#define DAF_PLUGIN_TARGET_VST3
#define DAF_TEST_NO_DGL

#include "tests.hpp"
#include "plugin-programs/ProgramsTestPlugin.hpp"
#include "daf/DafPluginMain.cpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// --------------------------------------------------------------------------------------------------------------------
// host-side parameter changes, with one point each

struct ParamQueue {
    v3_param_value_queue_cpp* vtable;
    v3_param_id id;
    double value;
};

struct ParamChanges {
    v3_param_changes_cpp* vtable;
    std::vector<ParamQueue> queues;
};

static v3_param_value_queue_cpp gQueueVTable;
static v3_param_changes_cpp gChangesVTable;

static v3_result V3_API no_interface(void*, const v3_tuid, void** const obj) { *obj = nullptr; return V3_NO_INTERFACE; }
static uint32_t V3_API static_ref(void*) { return 1; }

static v3_param_id V3_API queue_get_param_id(void* const self) { return static_cast<ParamQueue*>(self)->id; }
static int32_t V3_API queue_get_point_count(void*) { return 1; }
static v3_result V3_API queue_get_point(void* const self, const int32_t idx, int32_t* const offset, double* const value)
{
    if (idx != 0)
        return V3_INVALID_ARG;
    *offset = 0;
    *value = static_cast<ParamQueue*>(self)->value;
    return V3_OK;
}
static v3_result V3_API queue_add_point(void*, int32_t, double, int32_t*) { return V3_NOT_IMPLEMENTED; }

static int32_t V3_API changes_get_param_count(void* const self)
{
    return static_cast<int32_t>(static_cast<ParamChanges*>(self)->queues.size());
}
static v3_param_value_queue** V3_API changes_get_param_data(void* const self, const int32_t idx)
{
    return reinterpret_cast<v3_param_value_queue**>(&static_cast<ParamChanges*>(self)->queues[idx]);
}
static v3_param_value_queue** V3_API changes_add_param_data(void*, const v3_param_id*, int32_t*) { return nullptr; }

// restart_component calls that ask the host to read the parameter values again
static int gParamValueRestarts = 0;

static v3_component_handler_cpp gHandler;
static v3_component_handler_cpp* gHandlerPtr = &gHandler;

static v3_result V3_API handler_edit(void*, v3_param_id) { return V3_OK; }
static v3_result V3_API handler_perform_edit(void*, v3_param_id, double) { return V3_OK; }
static v3_result V3_API handler_restart(void*, const int32_t flags)
{
    if ((flags & V3_RESTART_PARAM_VALUES_CHANGED) != 0)
        ++gParamValueRestarts;
    return V3_OK;
}

static std::string gSavedState;
static std::size_t gSavedStateOffset = 0;

static v3_bstream_cpp gStream;
static v3_bstream_cpp* gStreamPtr = &gStream;

static v3_result V3_API stream_read(void*, void* const buffer, const int32_t requested, int32_t* const read)
{
    const std::size_t count = std::min<std::size_t>(requested, gSavedState.size() - gSavedStateOffset);
    std::memcpy(buffer, gSavedState.data() + gSavedStateOffset, count);
    gSavedStateOffset += count;
    if (read != nullptr) *read = static_cast<int32_t>(count);
    return V3_OK;
}
static v3_result V3_API stream_write(void*, void* const buffer, const int32_t size, int32_t* const written)
{
    gSavedState.append(static_cast<const char*>(buffer), static_cast<std::size_t>(size));
    if (written != nullptr) *written = size;
    return V3_OK;
}
static v3_result V3_API stream_seek(void*, int64_t, int32_t, int64_t*) { return V3_NOT_IMPLEMENTED; }
static v3_result V3_API stream_tell(void*, int64_t*) { return V3_NOT_IMPLEMENTED; }

static void initTestObjects()
{
    gQueueVTable.query_interface = no_interface;
    gQueueVTable.ref = gQueueVTable.unref = static_ref;
    gQueueVTable.queue.get_param_id = queue_get_param_id;
    gQueueVTable.queue.get_point_count = queue_get_point_count;
    gQueueVTable.queue.get_point = queue_get_point;
    gQueueVTable.queue.add_point = queue_add_point;

    gChangesVTable.query_interface = no_interface;
    gChangesVTable.ref = gChangesVTable.unref = static_ref;
    gChangesVTable.changes.get_param_count = changes_get_param_count;
    gChangesVTable.changes.get_param_data = changes_get_param_data;
    gChangesVTable.changes.add_param_data = changes_add_param_data;

    gHandler.query_interface = no_interface;
    gHandler.ref = gHandler.unref = static_ref;
    gHandler.comp.begin_edit = gHandler.comp.end_edit = handler_edit;
    gHandler.comp.perform_edit = handler_perform_edit;
    gHandler.comp.restart_component = handler_restart;

    gStream.query_interface = no_interface;
    gStream.ref = gStream.unref = static_ref;
    gStream.stream.read = stream_read;
    gStream.stream.write = stream_write;
    gStream.stream.seek = stream_seek;
    gStream.stream.tell = stream_tell;
}

// --------------------------------------------------------------------------------------------------------------------

struct Host {
    v3_component_cpp** component = nullptr;
    v3_audio_processor_cpp** processor = nullptr;
    v3_edit_controller_cpp** controller = nullptr;

    static constexpr const v3_param_id kProgram = kVst3InternalParameterProgram;
    static constexpr const v3_param_id kOld = kVst3InternalParameterCount + kParamOld;

    bool create(v3_plugin_factory_cpp** const factory, const v3_tuid classId)
    {
        if ((*factory)->v1.create_instance(factory, classId, v3_component_iid, (void**)&component) != V3_OK
            || v3_cpp_obj_initialize(component, nullptr) != V3_OK
            || v3_cpp_obj_query_interface(component, v3_audio_processor_iid, &processor) != V3_OK
            || v3_cpp_obj_query_interface(component, v3_edit_controller_iid, &controller) != V3_OK
            || (*controller)->ctrl.set_component_handler(controller, (v3_component_handler**)&gHandlerPtr) != V3_OK)
            return false;
        v3_process_setup setup = { V3_REALTIME, V3_SAMPLE_32, 16, 48000.0 };
        return (*processor)->proc.setup_processing(processor, &setup) == V3_OK
            && (*component)->comp.set_active(component, true) == V3_OK
            && (*processor)->proc.set_processing(processor, true) == V3_OK;
    }

    void destroy()
    {
        (*processor)->proc.set_processing(processor, false);
        (*component)->comp.set_active(component, false);
        (*controller)->ctrl.set_component_handler(controller, nullptr);
        v3_cpp_obj_unref(controller);
        v3_cpp_obj_unref(processor);
        v3_cpp_obj_terminate(component);
        v3_cpp_obj_unref(component);
    }

    double normalized(const v3_param_id id, const double plain)
    {
        return (*controller)->ctrl.plain_parameter_to_normalised(controller, id, plain);
    }

    void tellController(const v3_param_id id, const double plain)
    {
        (*controller)->ctrl.set_parameter_normalised(controller, id, normalized(id, plain));
    }

    // a block with these changes, with the transport stopped or running; some hosts give no context at all
    void process(const std::vector<std::pair<v3_param_id, double>>& changes, const bool playing = false,
                 const bool withContext = true)
    {
        ParamChanges input = { &gChangesVTable, {} };
        for (const auto& change : changes)
            input.queues.push_back({ &gQueueVTable, change.first, normalized(change.first, change.second) });

        float in[16] = {}, out[16] = {};
        float* inChannels[1] = { in };
        float* outChannels[1] = { out };
        v3_audio_bus_buffers inputs = {}, outputs = {};
        inputs.num_channels = outputs.num_channels = 1;
        inputs.channel_buffers_32 = inChannels;
        outputs.channel_buffers_32 = outChannels;

        v3_process_data data = {};
        data.process_mode = V3_REALTIME;
        data.symbolic_sample_size = V3_SAMPLE_32;
        data.nframes = 16;
        data.num_input_buses = data.num_output_buses = 1;
        data.inputs = &inputs;
        data.outputs = &outputs;
        data.input_params = reinterpret_cast<v3_param_changes**>(&input);
        v3_process_context context = {};
        context.state = playing ? V3_PROCESS_CTX_PLAYING : 0;
        data.ctx = withContext ? &context : nullptr;
        (*processor)->proc.process(processor, &data);
    }

    bool save()
    {
        gSavedState.clear();
        gSavedStateOffset = 0;
        return (*component)->comp.get_state(component, (v3_bstream**)&gStreamPtr) == V3_OK;
    }

    bool load()
    {
        gSavedStateOffset = 0;
        return (*component)->comp.set_state(component, (v3_bstream**)&gStreamPtr) == V3_OK;
    }

    // whether both the plugin and what the host reads from the controller hold this value
    bool holds(const double old)
    {
        const double read = (*controller)->ctrl.normalised_parameter_to_plain(controller, kOld,
            (*controller)->ctrl.get_parameter_normalised(controller, kOld));
        if (std::abs(gPluginValues[kParamOld] - old) < 1e-4 && std::abs(read - old) < 1e-4)
            return true;
        d_stderr2("expected %g, the plugin holds %g and the host reads %g", old, gPluginValues[kParamOld], read);
        return false;
    }
};

// the host whose audio starts within the next value that the plugin is given
static Host* gStartingHost = nullptr;
static void processFirstBlock()
{
    const v3_param_id old = Host::kOld;
    gStartingHost->process({ { old, 2.0 } });
}
static void processEmptyBlock() { gStartingHost->process({}); }

// the host whose controller changes "old" there
static void changeOld() { gStartingHost->tellController(Host::kOld, 8.5); }

// the host whose last block and the end of processing come there
static void processLastBlock()
{
    processFirstBlock();
    (*gStartingHost->processor)->proc.set_processing(gStartingHost->processor, false);
}
// whose processing starts again there, and also ends again
static void processAgain()
{
    (*gStartingHost->processor)->proc.set_processing(gStartingHost->processor, true);
    const v3_param_id old = Host::kOld;
    gStartingHost->process({ { old, 3.0 } });
}
static void processAgainAndEnd()
{
    processAgain();
    (*gStartingHost->processor)->proc.set_processing(gStartingHost->processor, false);
}
// whose last block comes there, and the first one when the plugin is given "old" once more
static void processLastBlockThenFirst()
{
    processLastBlock();
    gOnNextParameterValue = processAgain;
}
static void processLastBlockThenLast()
{
    processLastBlock();
    gOnNextParameterValue = processAgainAndEnd;
}
// and whose processing starts and ends again when "old" is read once more
static void processLastBlockTwice()
{
    processLastBlock();
    gOnNextOldRead = []
    {
        (*gStartingHost->processor)->proc.set_processing(gStartingHost->processor, true);
        const v3_param_id old = Host::kOld;
        gStartingHost->process({ { old, 4.0 } });
        (*gStartingHost->processor)->proc.set_processing(gStartingHost->processor, false);
    };
}

// 0 on success, as the assertion macros return
static int testProgramChanges(Host& host)
{
    const double first = kProgramsTestPrograms[0].old, second = kProgramsTestPrograms[1].old;
    const v3_param_id program = Host::kProgram, old = Host::kOld;

    // automation of the program and of a parameter in one block, which the host then shows on the controller
    host.process({ { program, 1 }, { old, 2.0 } });
    DAF_ASSERT_EQUAL(host.holds(2.0), true, "an edit must follow the program of its own block");
    gParamValueRestarts = 0;
    host.tellController(program, 1);
    host.tellController(old, 2.0);
    DAF_ASSERT_EQUAL(host.holds(2.0), true, "telling the controller must not undo an edit of the same block");
    DAF_ASSERT_EQUAL(gParamValueRestarts, 1, "the host must still be asked to read the program's values");

    // the edit comes in a later block, and still before the controller is told of the program
    host.process({ { program, 0 } });
    host.process({ { old, 3.0 } });
    host.tellController(program, 0);
    DAF_ASSERT_EQUAL(host.holds(3.0), true, "telling the controller must not undo a later edit");

    // the user picks that program again, on the controller alone
    host.tellController(program, 0);
    DAF_ASSERT_EQUAL(host.holds(first), true, "a program that only the controller is told of must load");
    host.process({ { old, 4.0 } });
    host.tellController(program, 0);
    DAF_ASSERT_EQUAL(host.holds(first), true, "and load again after an edit");

    // the controller first, then process(), as hosts do for their own controls; the pick after it counts
    host.tellController(program, 1);
    DAF_ASSERT_EQUAL(host.holds(second), true, "the controller's program must load at once");
    host.process({ { program, 1 }, { old, 6.0 } });
    DAF_ASSERT_EQUAL(host.holds(6.0), true, "the same change must leave the edit of its block");
    host.tellController(program, 1);
    DAF_ASSERT_EQUAL(host.holds(second), true, "a new pick after a change that both had must load");

    // the controller first, but a block with an earlier edit is still to come before process() has the program
    host.tellController(program, 0);
    host.process({ { old, 3.0 } });
    host.process({ { program, 0 } });
    DAF_ASSERT_EQUAL(host.holds(first), true, "a program must follow the edits of the blocks before its own");

    // a program that process() had and the controller was never told of, then another one, then a restored state
    host.process({ { program, 0 }, { old, 8.0 } });
    host.tellController(program, 1);
    DAF_ASSERT_EQUAL(host.holds(second), true, "another program must load");
    host.process({ { program, 0 } });
    DAF_ASSERT_EQUAL(host.save(), true, "get_state must succeed");
    host.process({ { program, 0 }, { old, 9.0 } });
    DAF_ASSERT_EQUAL(host.load(), true, "set_state must succeed");
    DAF_ASSERT_EQUAL(host.holds(first), true, "the state must restore");
    host.process({ { old, 9.0 } });
    host.tellController(program, 0);
    DAF_ASSERT_EQUAL(host.holds(first), true, "a pick after a restored state must load");

    // automation that the controller was never told of, and the user's pick of the same program right after it, which the
    // controller cannot tell from the host showing it that automation: it loads when process() has it
    host.process({ { program, 1 } });
    host.process({ { old, 4.0 } });
    host.tellController(program, 1);
    host.process({ { program, 1 } });
    DAF_ASSERT_EQUAL(host.holds(second), true, "a pick right after the same automation must load with its block");

    // the host shows it only after processing ended, which is no reason to take it for a pick
    host.process({ { program, 1 }, { old, 4.0 } });
    (*host.processor)->proc.set_processing(host.processor, false);
    host.tellController(program, 1);
    DAF_ASSERT_EQUAL(host.holds(4.0), true, "telling the controller after the end must not undo an edit either");
    (*host.processor)->proc.set_processing(host.processor, true);

    // the same automation, and the pick comes later
    host.process({ { program, 1 } });
    host.process({ { old, 4.0 } });
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    host.tellController(program, 1);
    DAF_ASSERT_EQUAL(host.holds(second), true, "a later pick of a program that only process() had must load");

    // a block sets a parameter while the controller, which has just loaded a program, is reading the plugin's values:
    // the next block must leave the plugin and the host with the same one
    gStartingHost = &host;
    gOnNextOldRead = processFirstBlock;
    host.tellController(program, 0);
    host.process({});
    DAF_ASSERT_EQUAL(host.holds(2.0), true, "the host must read the plugin's value once blocks run");

    // the same, and processing ends before there is another block
    host.process({ { old, 4.0 } });
    gOnNextOldRead = processFirstBlock;
    host.tellController(program, 1);
    (*host.processor)->proc.set_processing(host.processor, false);
    DAF_ASSERT_EQUAL(host.holds(2.0), true, "or once they have ended");

    // a program with no blocks running, and then a change that is on its way to the plugin when the first block comes
    host.tellController(program, 0);
    DAF_ASSERT_EQUAL(host.holds(first), true, "a program must load with no blocks running");
    (*host.processor)->proc.set_processing(host.processor, true);
    gOnNextParameterValue = processEmptyBlock;
    host.tellController(old, 8.5);
    host.process({});
    DAF_ASSERT_EQUAL(host.holds(8.5), true, "a change after a program must survive the first block");

    // a block sets a parameter while a restored state's values are read
    host.process({ { program, 0 } });
    DAF_ASSERT_EQUAL(host.save(), true, "get_state must succeed");
    gOnNextOldRead = processFirstBlock;
    DAF_ASSERT_EQUAL(host.load(), true, "set_state must succeed");
    host.process({});
    DAF_ASSERT_EQUAL(host.holds(2.0), true, "the host must read the plugin's value after a restored state too");

    // a block sets a parameter while a program's values are read, and the plugin is made inactive before another one
    host.process({ { old, 4.0 } });
    gOnNextOldRead = processFirstBlock;
    host.tellController(program, 1);
    (*host.component)->comp.set_active(host.component, false);
    DAF_ASSERT_EQUAL(host.holds(2.0), true, "or once the plugin is inactive");
    (*host.component)->comp.set_active(host.component, true);

    // the block and the end of processing both come while the values are read
    host.process({ { old, 6.0 } });
    gOnNextOldRead = processLastBlock;
    host.tellController(program, 1);
    DAF_ASSERT_EQUAL(host.holds(2.0), true, "the host must read the last block's value");
    (*host.processor)->proc.set_processing(host.processor, true);

    // and processing starts and ends again, with a value of its own, while they are read once more
    host.process({ { old, 6.0 } });
    gOnNextOldRead = processLastBlockTwice;
    host.tellController(program, 1);
    (*host.processor)->proc.set_processing(host.processor, true);
    host.process({});
    DAF_ASSERT_EQUAL(host.holds(4.0), true, "the host must read the value of the block that came last");

    // the audio stops without a word, a program within the second after it, and then a change that is on its way to the
    // plugin when the next block comes
    host.tellController(program, 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    gOnNextParameterValue = processEmptyBlock;
    host.tellController(old, 8.5);
    host.process({});
    DAF_ASSERT_EQUAL(host.holds(8.5), true, "a change long after a program must survive the first block");
    return 0;
}

static int testParameterChanges(Host& host)
{
    const v3_param_id program = Host::kProgram, old = Host::kOld;
    const v3_param_id trigger = kVst3InternalParameterCount + kParamTrigger;
    const v3_param_id output = kVst3InternalParameterCount + kParamOutput;

    // no block has run yet: the host reads its change back and saves the project with it
    host.tellController(old, 2.5);
    DAF_ASSERT_EQUAL(host.holds(2.5), true, "a change before the first block must reach the plugin");
    DAF_ASSERT_EQUAL(host.save(), true, "get_state must succeed");
    host.tellController(old, 9.0);
    DAF_ASSERT_EQUAL(host.load(), true, "set_state must succeed");
    DAF_ASSERT_EQUAL(host.holds(2.5), true, "a state saved before the first block must hold the change");

    // the same change comes to process() later
    host.process({ { old, 2.5 } });
    DAF_ASSERT_EQUAL(host.holds(2.5), true, "the same change must stay");

    // while blocks run the controller is shown, late, what they had: automation with the transport running, a value the
    // host moves with it stopped, and either from a host that gives no context
    for (int i = 0; i < 3; ++i)
    {
        host.process({ { old, 5.0 } }, i == 0, i != 2);
        host.process({ { old, 5.5 } }, i == 0, i != 2);
        host.tellController(old, 5.0);
        DAF_ASSERT_EQUAL(host.holds(5.5), true, "an earlier value of process() must not come back");
    }

    // the last value before a program, shown together with the program, while blocks run and just after them
    for (int i = 0; i < 2; ++i)
    {
        host.process({ { old, 3.0 } });
        host.process({ { program, 1 } });
        if (i == 1)
            (*host.processor)->proc.set_processing(host.processor, false);
        host.tellController(old, 3.0);
        host.tellController(program, 1);
        DAF_ASSERT_EQUAL(host.holds(kProgramsTestPrograms[1].old), true, "nor over a program that came after it");
        (*host.processor)->proc.set_processing(host.processor, true);
    }

    // the audio stops, without a word to the plugin and with one
    host.process({ { old, 5.5 } }, true);
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    host.tellController(old, 6.0);
    DAF_ASSERT_EQUAL(host.holds(6.0), true, "a change after the last block must reach the plugin");
    host.process({ { old, 6.5 } }, true);
    (*host.processor)->proc.set_processing(host.processor, false);
    host.tellController(old, 7.0);
    DAF_ASSERT_EQUAL(host.holds(7.0), true, "a change after processing ended must reach the plugin");
    (*host.processor)->proc.set_processing(host.processor, true);
    host.process({ { old, 7.5 } }, true);
    (*host.component)->comp.set_active(host.component, false);
    host.tellController(old, 8.0);
    DAF_ASSERT_EQUAL(host.holds(8.0), true, "a change to an inactive plugin must reach it");
    (*host.component)->comp.set_active(host.component, true);

    // the audio starts, with a value of its own, while the plugin is given the controller's: which of the two stays is
    // open, but the plugin and the host must come to have the same
    gStartingHost = &host;
    gOnNextParameterValue = processFirstBlock;
    host.tellController(old, 8.5);
    host.process({});
    DAF_ASSERT_EQUAL(host.holds(2.0), true, "the plugin must hold what the host reads once blocks run");

    // the same, and the audio ends again before the plugin has the controller's value
    (*host.processor)->proc.set_processing(host.processor, false);
    host.tellController(old, 4.0);
    gOnNextParameterValue = processLastBlock;
    host.tellController(old, 8.5);
    DAF_ASSERT_EQUAL(host.holds(2.0), true, "or at once if they have ended");
    (*host.processor)->proc.set_processing(host.processor, true);
    host.process({});
    DAF_ASSERT_EQUAL(host.holds(2.0), true, "and still once they run again");

    // the audio ends just after the change instead
    (*host.processor)->proc.set_processing(host.processor, false);
    host.tellController(old, 4.0);
    gOnNextParameterValue = processFirstBlock;
    host.tellController(old, 8.5);
    (*host.processor)->proc.set_processing(host.processor, false);
    DAF_ASSERT_EQUAL(host.holds(2.0), true, "or when they end");

    // or without a word, and then the host reads the value, or saves the state
    for (int i = 0; i < 2; ++i)
    {
        host.tellController(old, 4.0);
        gOnNextParameterValue = processFirstBlock;
        host.tellController(old, 8.5);
        std::this_thread::sleep_for(std::chrono::milliseconds(1200));
        if (i == 1)
        {
            DAF_ASSERT_EQUAL(host.save(), true, "get_state must succeed");
            host.tellController(old, 4.0);
            DAF_ASSERT_EQUAL(host.load(), true, "set_state must succeed");
        }
        DAF_ASSERT_EQUAL(host.holds(2.0), true, "or when the host looks after they have stopped");
    }

    // a change beside a host that saves the state off its main thread, with a program's values still to be read again
    host.process({ { old, 3.0 } });
    host.tellController(program, 1);
    (*host.processor)->proc.set_processing(host.processor, false);
    gOnNextOldRead = changeOld;
    DAF_ASSERT_EQUAL(host.save(), true, "get_state must succeed");
    DAF_ASSERT_EQUAL(host.holds(8.5), true, "saving must not undo a change made meanwhile");

    // the audio ends before the plugin has the controller's value, and starts again, with a value of its own, while the
    // two are brought together
    host.tellController(old, 4.0);
    gOnNextParameterValue = processLastBlockThenFirst;
    host.tellController(old, 8.5);
    host.process({});
    DAF_ASSERT_EQUAL(host.holds(3.0), true, "or with the next block if they have started again");

    // the same, and the audio stops again, with a word to the plugin or without one, and the host saves the state before
    // there is another block or look at the values
    for (void (*const meanwhile)() : { processLastBlockThenLast, processLastBlockThenFirst })
    {
        (*host.processor)->proc.set_processing(host.processor, false);
        host.tellController(old, 4.0);
        gOnNextParameterValue = meanwhile;
        host.tellController(old, 8.5);
        DAF_ASSERT_EQUAL(host.save(), true, "get_state must succeed");
        (*host.processor)->proc.set_processing(host.processor, false);
        host.tellController(old, 4.0);
        DAF_ASSERT_EQUAL(host.load(), true, "set_state must succeed");
        DAF_ASSERT_EQUAL(host.holds(3.0), true, "a state saved right then must have the value the host reads");
    }
    (*host.processor)->proc.set_processing(host.processor, true);

    // processing starts, with a value of its own, while the save gives the plugin the one that waits, and may end again
    for (void (*const meanwhile)() : { processAgain, processAgainAndEnd })
    {
        (*host.processor)->proc.set_processing(host.processor, false);
        host.tellController(old, 4.0);
        gOnNextParameterValue = processFirstBlock;
        host.tellController(old, 8.5);
        (*host.processor)->proc.set_processing(host.processor, false);
        gOnNextParameterValue = meanwhile;
        DAF_ASSERT_EQUAL(host.save(), true, "get_state must succeed");
        DAF_ASSERT_EQUAL(gOnNextParameterValue == nullptr, true, "the save must have had a value to settle");
        (*host.processor)->proc.set_processing(host.processor, false);
        host.tellController(old, 4.0);
        DAF_ASSERT_EQUAL(host.load(), true, "set_state must succeed");
        DAF_ASSERT_EQUAL(host.holds(3.0), true, "a save must not have an older value than the block beside it");
    }
    (*host.processor)->proc.set_processing(host.processor, true);

    // a press has its place in a block, and an output is the plugin's own
    host.process({});
    const uint32_t triggerWrites = gTriggerWrites, outputWrites = gOutputWrites;
    (*host.processor)->proc.set_processing(host.processor, false); // while blocks run nothing gets through anyway
    host.tellController(old, 3.5);
    DAF_ASSERT_EQUAL(host.holds(3.5), true, "a change with no blocks running must reach the plugin");
    host.tellController(trigger, 1.0);
    host.tellController(output, 1.0);
    DAF_ASSERT_EQUAL(gTriggerWrites, triggerWrites, "the controller must not press a trigger");
    DAF_ASSERT_EQUAL(gOutputWrites, outputWrites, "the controller must not set an output");
    return 0;
}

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

    initTestObjects();

    v3_plugin_factory_cpp** const factory = (v3_plugin_factory_cpp**)GetPluginFactory();
    DAF_ASSERT_NOT_EQUAL(factory, nullptr, "GetPluginFactory must return the factory");
    v3_class_info info = {};
    DAF_ASSERT_EQUAL((*factory)->v1.get_class_info(factory, 0, &info), V3_OK, "get_class_info must succeed");

    for (int (*const test)(Host&) : { testProgramChanges, testParameterChanges })
    {
        Host host;
        DAF_ASSERT_EQUAL(host.create(factory, info.class_id), true, "the plugin must instantiate and activate");
        if (const int result = test(host))
            return result;
        host.destroy();
    }

    (*factory)->unref(factory);

   #if defined(DAF_OS_WINDOWS)
    ExitDll();
   #elif defined(DAF_OS_MAC)
    bundleExit();
   #else
    ModuleExit();
   #endif

    d_stdout("VST3 controller change tests passed");
    return 0;
}
