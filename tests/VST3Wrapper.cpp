/*
 * DISTRHO Plugin Framework (DPF)
 * Copyright (C) 2012-2025 Filipe Coelho <falktx@falktx.com>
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

/* The VST3 wrapper compiled into this test, with main() as the host. Built with
 * DAF_VST3_CROSS_PLATFORM_UID: the class ID string must be the one Linux and macOS have always shown,
 * on every platform, and the factory and component must accept and return those same IDs.
 *
 * Built with DAF_VST3_COMPATIBLE_OTHER_UID_LAYOUT too: the factory must list a compatibility class that
 * names the class ID of the other layout (the string Windows shows without the cross-platform layout) as
 * an older ID of the component class, must create the component for that ID, and must hand back a null
 * pointer for an ID it does not know.
 *
 * Plugin::updateStateValue() from activate() must be in the state the component saves, and, as this plugin
 * has no UI, mark the project modified through IComponentHandler2 from setActive.
 *
 * process() must reset a pressed trigger when the host passes no output parameter changes (the spec allows
 * it and the Steinberg validator does it), and a queue with an unknown parameter ID must skip only itself,
 * not the queues after it. */

#define DAF_PLUGIN_TARGET_VST3
#define DAF_PLUGIN_WANT_LATENCY 1
#define DAF_PLUGIN_WANT_RESET 1
#define DAF_PLUGIN_VST3_RESET_ON_OFFLINE_START 1
#define DAF_WRAPPER_TEST_BYPASS
#define DAF_WRAPPER_TEST_PARAM_TEXT
#define DAF_TEST_NO_DGL

#include "tests.hpp"

#include <algorithm>
#include <vector>
#include "plugin-wrappers/WrapperTestPlugin.hpp"
#include "daf/DafPluginMain.cpp"

#include <string>

// --------------------------------------------------------------------------------------------------------------------

// the class ID string as the VST3 SDK's FUID::toString prints it on this platform
static std::string sdkClassIdString(const v3_tuid tuid)
{
    char buf[40];
    std::string str;
    const uint8_t* const bytes = reinterpret_cast<const uint8_t*>(tuid);

   #if V3_COM_COMPAT
    // COM GUID: a 32-bit and two 16-bit native (little-endian) fields, then 8 bytes as they are
    uint32_t data1;
    uint16_t data2, data3;
    std::memcpy(&data1, bytes, 4);
    std::memcpy(&data2, bytes + 4, 2);
    std::memcpy(&data3, bytes + 6, 2);
    std::snprintf(buf, sizeof(buf), "%08X%04X%04X", data1, data2, data3);
    str = buf;
    for (int i = 8; i < 16; ++i)
   #else
    for (int i = 0; i < 16; ++i)
   #endif
    {
        std::snprintf(buf, sizeof(buf), "%02X", bytes[i]);
        str += buf;
    }

    return str;
}

// the string Linux and macOS show: each of the four words written out as little-endian bytes
static std::string expectedClassIdString(const uint32_t kind)
{
    const uint32_t words[4] = {
        d_cconst('D', 'P', 'F', ' '), kind, d_cconst(STRINGIFY(DAF_PLUGIN_UNIQUE_ID)), d_cconst(STRINGIFY(DAF_PLUGIN_BRAND_ID))
    };

    char buf[4];
    std::string str;
    for (int w = 0; w < 4; ++w)
        for (int b = 0; b < 4; ++b)
        {
            std::snprintf(buf, sizeof(buf), "%02X", static_cast<unsigned>((words[w] >> (8 * b)) & 0xff));
            str += buf;
        }

    return str;
}

// the string Windows shows for the component class without DAF_VST3_CROSS_PLATFORM_UID: the first two
// words read as the fields of a COM GUID, the other two as little-endian bytes
static std::string windowsNativeClassIdString(const uint32_t kind)
{
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%08X%04X%04X", static_cast<unsigned>(d_cconst('D', 'P', 'F', ' ')),
                  static_cast<unsigned>(kind & 0xffff), static_cast<unsigned>(kind >> 16));
    return buf + expectedClassIdString(kind).substr(16);
}

// --------------------------------------------------------------------------------------------------------------------
// a component handler that counts IComponentHandler2::setDirty calls, and a stream that collects what is written

static int gSetDirtyCalls = 0;
static std::string gStreamData;
static std::string gStreamReadData;
static std::size_t gStreamReadOffset = 0;

static v3_component_handler_cpp gHandler;
static v3_component_handler2_cpp gHandler2;
static v3_component_handler_cpp* gHandlerPtr = &gHandler;
static v3_component_handler2_cpp* gHandler2Ptr = &gHandler2;
static v3_bstream_cpp gStream;
static v3_bstream_cpp* gStreamPtr = &gStream;

static v3_result V3_API handler_query_interface(void*, const v3_tuid iid, void** const obj)
{
    if (v3_tuid_match(iid, v3_component_handler2_iid))
    {
        *obj = &gHandler2Ptr;
        return V3_OK;
    }
    if (v3_tuid_match(iid, v3_funknown_iid) || v3_tuid_match(iid, v3_component_handler_iid))
    {
        *obj = &gHandlerPtr;
        return V3_OK;
    }
    *obj = nullptr;
    return V3_NO_INTERFACE;
}

static v3_result V3_API no_interface(void*, const v3_tuid, void** const obj) { *obj = nullptr; return V3_NO_INTERFACE; }
static uint32_t V3_API static_ref(void*) { return 1; }

// A counted factory context lets us observe destruction without inspecting the wrapper.
static uint32_t hostRefs = 1;
static uint32_t V3_API retainHost(void*) { return ++hostRefs; }
static uint32_t V3_API releaseHost(void*) { return --hostRefs; }
static v3_result V3_API queryHost(void* self, const v3_tuid iid, void** obj)
{
    if (!v3_tuid_match(iid, v3_host_application_iid) && !v3_tuid_match(iid, v3_funknown_iid))
        return no_interface(self, iid, obj);
    *obj = self;
    retainHost(self);
    return V3_OK;
}

static bool checkReleaseOrders(v3_plugin_factory_cpp** factory, const v3_tuid cid)
{
    static v3_host_application_cpp host = {};
    static v3_funknown* context = &host;
    host.query_interface = queryHost;
    host.ref = retainHost;
    host.unref = releaseHost;
    (*factory)->v3.set_host_context(factory, &context);
    bool ok = hostRefs == 2;
    int order[] = { 0, 1, 2 };
    do {
        v3_funknown** obj[3] = {};
        if ((*factory)->v1.create_instance(factory, cid, v3_component_iid, (void**)&obj[0]) != V3_OK
            || v3_cpp_obj_query_interface(obj[0], v3_audio_processor_iid, &obj[1]) != V3_OK
            || v3_cpp_obj_query_interface(obj[0], v3_edit_controller_iid, &obj[2]) != V3_OK)
            return false;
        // Leave an alias of the last interface alive, even after releasing all original handles.
        v3_funknown** alias = nullptr;
        if (v3_cpp_obj_query_interface(obj[order[2]], v3_funknown_iid, &alias) != V3_OK)
            return false;
        for (const int i : order)
            v3_cpp_obj_unref(obj[i]);
        const uint32_t held = hostRefs;
        v3_cpp_obj_unref(alias);
        if (held <= 2 || hostRefs != 2)
        {
            d_stderr2("release %d%d%d: held %u, after last release %u (expected 2)",
                      order[0], order[1], order[2], held, hostRefs);
            ok = false;
        }
    } while (std::next_permutation(order, order + 3));
    (*factory)->v3.set_host_context(factory, nullptr);
    return ok && hostRefs == 1;
}
static v3_result V3_API handler_edit(void*, v3_param_id) { return V3_OK; }
static v3_result V3_API handler_perform_edit(void*, v3_param_id, double) { return V3_OK; }
static v3_result V3_API handler_restart(void*, int32_t) { return V3_OK; }
static v3_result V3_API handler2_set_dirty(void*, const v3_bool state) { if (state) ++gSetDirtyCalls; return V3_OK; }
static v3_result V3_API handler2_open_editor(void*, const char*) { return V3_OK; }
static v3_result V3_API handler2_group_edit(void*) { return V3_OK; }

static v3_result V3_API stream_read(void*, void* const buffer, int32_t requested, int32_t* const read)
{
    const std::size_t count = std::min<std::size_t>(requested, gStreamReadData.size() - gStreamReadOffset);
    std::memcpy(buffer, gStreamReadData.data() + gStreamReadOffset, count);
    gStreamReadOffset += count;
    if (read != nullptr) *read = static_cast<int32_t>(count);
    return V3_OK;
}

static v3_result V3_API stream_write(void*, void* const buffer, const int32_t size, int32_t* const written)
{
    gStreamData.append(static_cast<const char*>(buffer), static_cast<std::size_t>(size));
    if (written != nullptr) *written = size;
    return V3_OK;
}

static v3_result V3_API stream_seek(void*, int64_t, int32_t, int64_t*) { return V3_NOT_IMPLEMENTED; }
static v3_result V3_API stream_tell(void*, int64_t*) { return V3_NOT_IMPLEMENTED; }

static void initTestObjects()
{
    gHandler.query_interface = handler_query_interface;
    gHandler.ref = gHandler.unref = static_ref;
    gHandler.comp.begin_edit = gHandler.comp.end_edit = handler_edit;
    gHandler.comp.perform_edit = handler_perform_edit;
    gHandler.comp.restart_component = handler_restart;

    gHandler2.query_interface = handler_query_interface;
    gHandler2.ref = gHandler2.unref = static_ref;
    gHandler2.comp2.set_dirty = handler2_set_dirty;
    gHandler2.comp2.request_open_editor = handler2_open_editor;
    gHandler2.comp2.start_group_edit = gHandler2.comp2.finish_group_edit = handler2_group_edit;

    gStream.query_interface = no_interface;
    gStream.ref = gStream.unref = static_ref;
    gStream.stream.read = stream_read;
    gStream.stream.write = stream_write;
    gStream.stream.seek = stream_seek;
    gStream.stream.tell = stream_tell;
}

// whether the state the component saves has the status state at this value
static bool savedStateHasStatus(v3_component_cpp** const component, const char* const value)
{
    gStreamData.clear();
    if ((*component)->comp.get_state(component, (v3_bstream**)&gStreamPtr) != V3_OK)
        return false;
    return gStreamData.find(std::string(kWrapperTestStatusKey) + '\0' + value + '\0') != std::string::npos;
}

// --------------------------------------------------------------------------------------------------------------------
// host-side parameter changes for process(): input queues with one point each, and output changes that accept
// whatever the component reports

struct TestParamQueue {
    v3_param_value_queue_cpp* vtable;
    v3_param_id id;
    double value;
    bool failGetPoint; // get_point fails, as a broken host queue would
};

struct TestParamChanges {
    v3_param_changes_cpp* vtable;
    TestParamQueue* queues;
    int32_t count;
};

static v3_param_value_queue_cpp gQueueVTable;
static v3_param_changes_cpp gChangesVTable;
static TestParamQueue gOutputQueue = { &gQueueVTable, 0, 0.0 };

static v3_param_id V3_API queue_get_param_id(void* const self)
{
    return static_cast<TestParamQueue*>(self)->id;
}

static int32_t V3_API queue_get_point_count(void*) { return 1; }

static v3_result V3_API queue_get_point(void* const self, const int32_t idx, int32_t* const offset, double* const value)
{
    if (idx != 0 || static_cast<TestParamQueue*>(self)->failGetPoint)
        return V3_INVALID_ARG;
    *offset = 0;
    *value = static_cast<TestParamQueue*>(self)->value;
    return V3_OK;
}

static double gLatencyPoint = -1.0;
static bool gRejectLatency = false;

static v3_result V3_API queue_add_point(void* const self, int32_t, double value, int32_t* const idx)
{
    if (static_cast<TestParamQueue*>(self)->id == kVst3InternalParameterLatency)
    {
        if (gRejectLatency) return V3_INVALID_ARG;
        gLatencyPoint = value;
    }
    if (idx != nullptr) *idx = 0;
    return V3_OK;
}

static int32_t V3_API changes_get_param_count(void* const self)
{
    return static_cast<TestParamChanges*>(self)->count;
}

static v3_param_value_queue** V3_API changes_get_param_data(void* const self, const int32_t idx)
{
    TestParamChanges* const changes = static_cast<TestParamChanges*>(self);
    if (idx < 0 || idx >= changes->count)
        return nullptr;
    return reinterpret_cast<v3_param_value_queue**>(&changes->queues[idx]);
}

// the IDs the component reported through output parameter changes, in order
static std::vector<v3_param_id> gReportedIds;

static v3_param_value_queue** V3_API changes_add_param_data(void*, const v3_param_id* const id, int32_t* const idx)
{
    gOutputQueue.id = *id;
    gReportedIds.push_back(*id);
    if (idx != nullptr) *idx = 0;
    return reinterpret_cast<v3_param_value_queue**>(&gOutputQueue);
}

static void initParamChangeObjects()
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
}

// one process() call of 16 frames through the single mono bus, with these parameter changes and, if given,
// this transport context
static v3_result processBlock(v3_audio_processor_cpp** const processor,
                              TestParamChanges* const inputParams, TestParamChanges* const outputParams,
                              v3_process_context* const context = nullptr, int32_t mode = V3_REALTIME,
                              int32_t frames = 16)
{
    float inBuf[16] = {}, outBuf[16] = {};
    float* inChannels[1] = { inBuf };
    float* outChannels[1] = { outBuf };

    v3_audio_bus_buffers inputs = {}, outputs = {};
    inputs.num_channels = outputs.num_channels = 1;
    inputs.channel_buffers_32 = inChannels;
    outputs.channel_buffers_32 = outChannels;

    v3_process_data data = {};
    data.process_mode = mode;
    data.symbolic_sample_size = V3_SAMPLE_32;
    data.nframes = frames;
    data.num_input_buses = data.num_output_buses = 1;
    data.inputs = &inputs;
    data.outputs = &outputs;
    data.input_params = reinterpret_cast<v3_param_changes**>(inputParams);
    data.output_params = reinterpret_cast<v3_param_changes**>(outputParams);
    data.ctx = context;

    return (*processor)->proc.process(processor, &data);
}

static bool enterModule()
{
   #if defined(DAF_OS_WINDOWS)
    return InitDll();
   #elif defined(DAF_OS_MAC)
    return bundleEntry(nullptr);
   #else
    return ModuleEntry(nullptr);
   #endif
}

static bool leaveModule()
{
   #if defined(DAF_OS_WINDOWS)
    return ExitDll();
   #elif defined(DAF_OS_MAC)
    return bundleExit();
   #else
    return ModuleExit();
   #endif
}

// --------------------------------------------------------------------------------------------------------------------

int main()
{
    USE_NAMESPACE_DAF;

    DAF_ASSERT_EQUAL(enterModule(), true, "the module entry must succeed");

    // Another loader in this process that comes and goes leaves the module as the first one needs it: the class info
    // read next is made from what the entry set up.
    DAF_ASSERT_EQUAL(enterModule(), true, "a second module entry must succeed");
    DAF_ASSERT_EQUAL(leaveModule(), true, "its exit must succeed");
    DAF_ASSERT_NOT_EQUAL(sPlugin.get(), nullptr, "only the last module exit may undo the first entry");

    v3_plugin_factory_cpp** const factory = (v3_plugin_factory_cpp**)GetPluginFactory();
    DAF_ASSERT_NOT_EQUAL(factory, nullptr, "GetPluginFactory must return the factory");

    const int32_t numClasses = (*factory)->v1.num_classes(factory);
    DAF_ASSERT_NOT_EQUAL(numClasses, 0, "the factory must list the plugin");

    v3_class_info info = {};
    DAF_ASSERT_EQUAL((*factory)->v1.get_class_info(factory, 0, &info), V3_OK, "get_class_info must succeed");
    DAF_ASSERT_EQUAL(sdkClassIdString(info.class_id), expectedClassIdString(d_cconst('c', 'l', 'a', 's')),
                     "the component class ID string must match Linux and macOS");

    DAF_ASSERT_EQUAL(checkReleaseOrders(factory, info.class_id), true,
                     "the final interface release must reclaim the instance while the factory remains alive");

    // Required-state rejection must happen before live parameters are changed.
    {
        gRequireWrapperTestState = true;
        v3_component_cpp** required = nullptr;
        DAF_ASSERT_EQUAL((*factory)->v1.create_instance(factory, info.class_id, v3_component_iid, (void**)&required), V3_OK,
                         "required-state component must instantiate");
        DAF_ASSERT_EQUAL(v3_cpp_obj_initialize(required, nullptr), V3_OK, "required-state component must initialize");
        gRequireWrapperTestState = false;
        initTestObjects();
        const auto save = [&] {
            gStreamData.clear();
            (*required)->comp.get_state(required, (v3_bstream**)&gStreamPtr);
            return gStreamData;
        };
        const auto load = [&](unsigned copies) {
            gStreamReadData.clear(); gStreamReadOffset = 0;
            const auto token = [&](const char* value) { gStreamReadData += value; gStreamReadData += '\0'; };
            token("__daf_state_begin__");
            for (unsigned i = 0; i < copies; ++i) { token("file"); token(""); }
            token("__daf_state_end__");
            token("__daf_parameters_begin__"); token("linearlow"); token("9");
            token("__daf_parameters_end__"); gStreamReadData += '\xfe'; gStreamReadData += '\0';
            return (*required)->comp.set_state(required, (v3_bstream**)&gStreamPtr);
        };
        const std::string initial = save();
        DAF_ASSERT_EQUAL(load(0), V3_INVALID_ARG, "missing required state must reject");
        DAF_ASSERT_EQUAL(save() == initial, true, "rejection must leave the complete state unchanged");
        DAF_ASSERT_EQUAL(load(1), V3_OK, "one required state must accept");
        const std::string accepted = save();
        DAF_ASSERT_EQUAL(accepted != initial, true, "a valid required-state restore must apply its parameter edit");
        DAF_ASSERT_EQUAL(load(2), V3_INVALID_ARG, "duplicate required state must reject");
        DAF_ASSERT_EQUAL(save() == accepted, true, "duplicate rejection must preserve the accepted state");
        gStreamReadData.clear(); gStreamReadOffset = 0;
        v3_cpp_obj_terminate(required); v3_cpp_obj_unref(required);
    }

    // State saved before the framework was renamed from DPF on 2026-08-22, with "__dpf_" markers and the bypass
    // parameter under its old symbol, loads as the current form does. The state is required, so the load only
    // succeeds if its section was really read.
    {
        gRequireWrapperTestState = true;
        v3_component_cpp** legacy = nullptr;
        DAF_ASSERT_EQUAL((*factory)->v1.create_instance(factory, info.class_id, v3_component_iid, (void**)&legacy), V3_OK,
                         "legacy-state component must instantiate");
        DAF_ASSERT_EQUAL(v3_cpp_obj_initialize(legacy, nullptr), V3_OK, "legacy-state component must initialize");
        gRequireWrapperTestState = false;
        initTestObjects();
        gStreamReadData.clear(); gStreamReadOffset = 0;
        const auto token = [&](const char* value) { gStreamReadData += value; gStreamReadData += '\0'; };
        token("__dpf_state_begin__"); token("file"); token("");
        token("__dpf_state_end__");
        token("__dpf_parameters_begin__"); token("linearlow"); token("7"); token("dpf_bypass"); token("1");
        token("__dpf_parameters_end__"); gStreamReadData += '\xfe'; gStreamReadData += '\0';
        DAF_ASSERT_EQUAL((*legacy)->comp.set_state(legacy, (v3_bstream**)&gStreamPtr), V3_OK,
                         "state saved before the rename must load");
        gStreamData.clear();
        DAF_ASSERT_EQUAL((*legacy)->comp.get_state(legacy, (v3_bstream**)&gStreamPtr), V3_OK, "get_state must succeed");
        DAF_ASSERT_EQUAL(gStreamData.find(std::string("linearlow") + '\0' + "7" + '\0') != std::string::npos, true,
                         "its parameters must apply");
        DAF_ASSERT_EQUAL(gStreamData.find(std::string(ParameterDesignationSymbols::bypass) + '\0' + "1" + '\0')
                         != std::string::npos, true, "the bypass parameter must be found under its old symbol");

        // a saved value that is not finite is skipped, and the rest of the state still loads
        gStreamReadData.clear(); gStreamReadOffset = 0;
        token("__daf_state_begin__"); token("file"); token("");
        token("__daf_state_end__");
        token("__daf_parameters_begin__"); token("linearlow"); token("nan"); token("loghigh"); token("100");
        token("logmiddle"); token("1e300"); // finite, but too large for a float
        token("__daf_parameters_end__"); gStreamReadData += '\xfe'; gStreamReadData += '\0';
        DAF_ASSERT_EQUAL((*legacy)->comp.set_state(legacy, (v3_bstream**)&gStreamPtr), V3_OK,
                         "a state with a value that is not finite must load");
        DAF_ASSERT_EQUAL(gNonFiniteParameterWrites, 0u, "a saved value that is not finite must not reach the plugin");
        gStreamData.clear();
        DAF_ASSERT_EQUAL((*legacy)->comp.get_state(legacy, (v3_bstream**)&gStreamPtr), V3_OK, "get_state must succeed");
        DAF_ASSERT_EQUAL(gStreamData.find(std::string("linearlow") + '\0' + "7" + '\0') != std::string::npos, true,
                         "a skipped value must leave its parameter as it was");
        DAF_ASSERT_EQUAL(gStreamData.find(std::string("loghigh") + '\0' + "100" + '\0') != std::string::npos, true,
                         "the other parameters must still apply");
        DAF_ASSERT_EQUAL(gStreamData.find(std::string("logmiddle") + '\0' + "632" + '\0') != std::string::npos, true,
                         "a value too large for a float must be skipped");
        gStreamReadData.clear(); gStreamReadOffset = 0;
        v3_cpp_obj_terminate(legacy); v3_cpp_obj_unref(legacy);
    }

    // the ID the factory lists is the one it must create from
    v3_component_cpp** component = nullptr;
    DAF_ASSERT_EQUAL((*factory)->v1.create_instance(factory, info.class_id, v3_component_iid, (void**)&component),
                     V3_OK, "create_instance must accept the listed class ID");
    DAF_ASSERT_NOT_EQUAL(component, nullptr, "create_instance must return the component");

    // DAF_VST3_COMPATIBLE_OTHER_UID_LAYOUT: the last class the factory lists declares the other layout's ID an
    // older ID of the component class, in the strings a host holds for the two
    {
        // the component class ID under the other layout: its GUID fields byte-swapped
        v3_tuid other;
        std::memcpy(other, info.class_id, sizeof(v3_tuid));
        std::swap(other[0], other[3]);
        std::swap(other[1], other[2]);
        std::swap(other[4], other[5]);
        std::swap(other[6], other[7]);
        DAF_ASSERT_EQUAL(sdkClassIdString(other), windowsNativeClassIdString(d_cconst('c', 'l', 'a', 's')),
                         "the other layout's class ID string must be the one Windows shows by default");

        v3_class_info compatInfo = {};
        DAF_ASSERT_EQUAL((*factory)->v1.get_class_info(factory, numClasses - 1, &compatInfo), V3_OK,
                         "get_class_info must succeed for the last class");
        DAF_ASSERT_EQUAL(std::string(compatInfo.category), std::string(V3_PLUGIN_COMPATIBILITY_CLASS),
                         "the last class must be the compatibility class");
        DAF_ASSERT_NOT_EQUAL(std::memcmp(compatInfo.class_id, info.class_id, sizeof(v3_tuid)), 0,
                             "the compatibility class must have an ID of its own");

        v3_class_info_2 compatInfo2 = {};
        DAF_ASSERT_EQUAL((*factory)->v2.get_class_info_2(factory, numClasses - 1, &compatInfo2), V3_OK,
                         "get_class_info_2 must succeed for the last class");
        DAF_ASSERT_EQUAL(std::memcmp(compatInfo2.class_id, compatInfo.class_id, sizeof(v3_tuid)), 0,
                         "get_class_info_2 must list the same compatibility class");

        v3_class_info pastEnd = {};
        DAF_ASSERT_EQUAL((*factory)->v1.get_class_info(factory, numClasses, &pastEnd), V3_INVALID_ARG,
                         "get_class_info must refuse an index past the listed classes");

        v3_plugin_compatibility_cpp** compatibility = nullptr;
        DAF_ASSERT_EQUAL((*factory)->v1.create_instance(factory, compatInfo.class_id, v3_plugin_compatibility_iid,
                                                        (void**)&compatibility),
                         V3_OK, "create_instance must create the compatibility class");
        DAF_ASSERT_NOT_EQUAL(compatibility, nullptr, "create_instance must return the compatibility object");

        initTestObjects();
        gStreamData.clear();
        DAF_ASSERT_EQUAL((*compatibility)->compat.get_compatibility_json(compatibility, (v3_bstream**)&gStreamPtr), V3_OK,
                         "get_compatibility_json must succeed");
        DAF_ASSERT_EQUAL(gStreamData, "[{\"New\":\"" + sdkClassIdString(info.class_id) + "\",\"Old\":[\""
                                          + windowsNativeClassIdString(d_cconst('c', 'l', 'a', 's')) + "\"]}]",
                         "the compatibility JSON must name the other layout's ID as an old ID of the component class");
        gStreamData.clear();
        DAF_ASSERT_EQUAL((*compatibility)->unref(compatibility), 0u, "the compatibility object must go with its last reference");

        void* wrongInterface = &info;
        DAF_ASSERT_EQUAL((*factory)->v1.create_instance(factory, compatInfo.class_id, v3_component_iid, &wrongInterface),
                         V3_NO_INTERFACE, "the compatibility class must not be created as a component");
        DAF_ASSERT_EQUAL(wrongInterface, static_cast<void*>(nullptr), "and the instance pointer must be cleared");

        // a host that asks by the old ID gets the same component
        v3_component_cpp** aliased = nullptr;
        DAF_ASSERT_EQUAL((*factory)->v1.create_instance(factory, other, v3_component_iid, (void**)&aliased), V3_OK,
                         "create_instance must accept the other layout's class ID");
        DAF_ASSERT_NOT_EQUAL(aliased, nullptr, "and return the component for it");
        DAF_ASSERT_EQUAL(v3_cpp_obj_initialize(aliased, nullptr), V3_OK, "the component created by the old ID must initialize");
        v3_cpp_obj_terminate(aliased);
        v3_cpp_obj_unref(aliased);

        // an ID the factory does not know leaves nothing in the host's pointer
        const v3_tuid unknown = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
        void* instance = &info;
        DAF_ASSERT_EQUAL((*factory)->v1.create_instance(factory, unknown, v3_component_iid, &instance), V3_NO_INTERFACE,
                         "create_instance must refuse an unknown class ID");
        DAF_ASSERT_EQUAL(instance, static_cast<void*>(nullptr), "and must clear the instance pointer");
    }

    // and the controller ID the component names is the one the factory lists
    v3_tuid controllerId = {};
    DAF_ASSERT_EQUAL((*component)->comp.get_controller_class_id(component, controllerId), V3_OK,
                     "get_controller_class_id must succeed");
    DAF_ASSERT_EQUAL(sdkClassIdString(controllerId), expectedClassIdString(d_cconst('c', 't', 'r', 'l')),
                     "the controller class ID string must match Linux and macOS");

    // a controller that is a class of its own is listed second; the compatibility class is not one
    v3_class_info ctrlInfo = {};
    if (numClasses > 1 && (*factory)->v1.get_class_info(factory, 1, &ctrlInfo) == V3_OK
        && std::string(ctrlInfo.category) == "Component Controller Class")
    {
        DAF_ASSERT_EQUAL(std::memcmp(ctrlInfo.class_id, controllerId, sizeof(v3_tuid)), 0,
                         "the factory must list the controller ID the component names");
    }

    // Plugin::updateStateValue() from activate()
    initTestObjects();
    DAF_ASSERT_EQUAL(v3_cpp_obj_initialize(component, nullptr), V3_OK, "component initialize must succeed");

    v3_edit_controller_cpp** controller = nullptr;
    DAF_ASSERT_EQUAL(v3_cpp_obj_query_interface(component, v3_edit_controller_iid, &controller), V3_OK,
                     "the component must also be the edit controller");
    DAF_ASSERT_EQUAL((*controller)->ctrl.set_component_handler(controller, (v3_component_handler**)&gHandlerPtr),
                     V3_OK, "set_component_handler must succeed");

    // value text, units and hidden parameters, as a host's generic editor shows them
    {
        const auto ascii = [](const int16_t* utf16) {
            std::string out;
            for (; *utf16 != 0; ++utf16) out.push_back(static_cast<char>(*utf16));
            return out;
        };
        // A failed call reads as an empty info/text, which no check below accepts.
        const auto infoOf = [&](uint32_t index) {
            v3_param_info info = {};
            if ((*controller)->ctrl.get_parameter_info(controller,
                    static_cast<int32_t>(kVst3InternalParameterCount + index), &info) != V3_OK)
                info = {};
            return info;
        };
        const auto textOf = [&](uint32_t index, double normalised) {
            v3_str_128 text = {};
            if ((*controller)->ctrl.get_parameter_string_for_value(controller,
                    kVst3InternalParameterCount + index, normalised, text) != V3_OK)
                return std::string();
            return ascii(text);
        };
        DAF_ASSERT_EQUAL((infoOf(kParamLogMiddle).flags & V3_PARAM_IS_HIDDEN) != 0, true,
                         "a hidden parameter must be flagged hidden");
        DAF_ASSERT_EQUAL((infoOf(kParamLinearLow).flags & V3_PARAM_IS_HIDDEN) != 0, false,
                         "other parameters must not be hidden");
        DAF_ASSERT_EQUAL(ascii(infoOf(kParamLinearLow).units) == "dB", true,
                         "the unit is reported for the host to append");
        DAF_ASSERT_EQUAL(ascii(infoOf(kParamLogHigh).title) == "loghigh", true, "get_parameter_info must succeed");
        DAF_ASSERT_EQUAL(ascii(infoOf(kParamLogHigh).units).empty(), true,
                         "custom text carries its own unit, so none is reported");
        DAF_ASSERT_EQUAL(textOf(kParamLinearLow, 0.3) == "3", true, "default text has no float noise");
        DAF_ASSERT_EQUAL(textOf(kParamLinearLow, 0.25) == "2.5", true, "trailing zeros are dropped");
        DAF_ASSERT_EQUAL(textOf(kParamLinearLow, 0.0) == "0", true, "zero reads 0");
    }

    DAF_ASSERT_EQUAL(gUpdateStateFromConstructor, false, "updateStateValue must fail from the plugin constructor");
    DAF_ASSERT_EQUAL(gUpdateStateFromInitState, false, "updateStateValue must fail from initState");

    DAF_ASSERT_EQUAL((*component)->comp.set_active(component, true), V3_OK, "set_active must succeed");
    DAF_ASSERT_EQUAL(gUpdateStateFromActivate, true, "updateStateValue must succeed from activate");
    DAF_ASSERT_EQUAL(gUpdateStateUnknownKey, false, "updateStateValue must fail for an unknown key");
    DAF_ASSERT_EQUAL(gSetDirtyCalls, 1, "an update must mark the project modified");
    DAF_ASSERT_EQUAL(savedStateHasStatus(component, "active-1"), true, "a saved state must have the update");

    DAF_ASSERT_EQUAL((*component)->comp.set_active(component, false), V3_OK, "set_active must succeed");
    DAF_ASSERT_EQUAL(gSetDirtyCalls, 1, "nothing new must not mark the project modified");
    DAF_ASSERT_EQUAL((*component)->comp.set_active(component, true), V3_OK, "set_active must succeed");
    DAF_ASSERT_EQUAL(gSetDirtyCalls, 2, "an update must mark the project modified");
    DAF_ASSERT_EQUAL(savedStateHasStatus(component, "active-2"), true, "a saved state must have the update");
    DAF_ASSERT_EQUAL((*component)->comp.set_active(component, false), V3_OK, "set_active must succeed");

    // process() with parameter changes
    {
        initParamChangeObjects();

        v3_audio_processor_cpp** processor = nullptr;
        DAF_ASSERT_EQUAL(v3_cpp_obj_query_interface(component, v3_audio_processor_iid, &processor), V3_OK,
                         "the component must also be the audio processor");

        v3_process_setup setup = {};
        setup.process_mode = V3_REALTIME;
        setup.symbolic_sample_size = V3_SAMPLE_32;
        setup.max_block_size = 16;
        setup.sample_rate = 48000.0;
        DAF_ASSERT_EQUAL((*processor)->proc.setup_processing(processor, &setup), V3_OK, "setup_processing must succeed");
        DAF_ASSERT_EQUAL((*component)->comp.set_active(component, true), V3_OK, "set_active must succeed");
        DAF_ASSERT_EQUAL((*processor)->proc.set_processing(processor, true), V3_OK, "set_processing must succeed");

        const v3_param_id triggerId = kVst3InternalParameterCount + kParamTrigger;
        const v3_param_id linearId = kVst3InternalParameterCount + kParamLinearLow;

        // a pressed trigger, and no output parameter changes from the host
        TestParamQueue pressQueue[1] = { { &gQueueVTable, triggerId, 1.0 } };
        TestParamChanges press = { &gChangesVTable, pressQueue, 1 };
        DAF_ASSERT_EQUAL(processBlock(processor, &press, nullptr), V3_OK, "process must succeed without output changes");
        DAF_ASSERT_SAFE_EQUAL((*controller)->ctrl.get_parameter_normalised(controller, triggerId), 0.0,
                         "a trigger must reset to its default without output parameter changes");

        // the reset could not be reported then, so the next block that has output changes reports it
        {
            TestParamChanges noInput = { &gChangesVTable, nullptr, 0 };
            TestParamChanges output = { &gChangesVTable, nullptr, 0 };
            // The fixture publishes three samples on activation. The first block had no output queue.
            const v3_param_id latencyId = kVst3InternalParameterLatency;
            const auto samples = [controller](double value) {
                return (*controller)->ctrl.normalised_parameter_to_plain(controller, latencyId, value);
            };
            const double normalised = (*controller)->ctrl.plain_parameter_to_normalised(controller, latencyId, 1033.0);
            DAF_ASSERT_SAFE_EQUAL(samples(normalised), 1033.0, "the latency parameter must round-trip in samples");
            gRejectLatency = true;
            gReportedIds.clear();
            DAF_ASSERT_EQUAL(processBlock(processor, &noInput, &output), V3_OK, "process must succeed");
            DAF_ASSERT_EQUAL(std::find(gReportedIds.begin(), gReportedIds.end(), triggerId) != gReportedIds.end(), true,
                             "a trigger reset made without output changes must be reported in the next block");

            DAF_ASSERT_EQUAL(std::find(gReportedIds.begin(), gReportedIds.end(), latencyId) != gReportedIds.end(), true,
                             "offer latency to the first available output queue");
            gRejectLatency = false;
            gReportedIds.clear();
            DAF_ASSERT_EQUAL(processBlock(processor, &noInput, &output), V3_OK, "process must succeed");
            DAF_ASSERT_EQUAL(std::find(gReportedIds.begin(), gReportedIds.end(), triggerId) == gReportedIds.end(), true,
                             "a reported trigger reset must not be reported again");
            DAF_ASSERT_EQUAL(gLatencyPoint >= 0.0, true, "retry latency after a rejected point");
            DAF_ASSERT_SAFE_EQUAL(samples(gLatencyPoint), 3.0, "report the current activation latency");
            gLatencyPoint = -1.0;
            DAF_ASSERT_EQUAL(processBlock(processor, &noInput, &output) == V3_OK && gLatencyPoint < 0.0, true,
                             "do not repeat an accepted latency point");
        }

        // an unknown parameter ID (kNoParamId) first, then a valid one
        TestParamQueue mixedQueues[2] = { { &gQueueVTable, 0xFFFFFFFFu, 1.0 }, { &gQueueVTable, linearId, 0.8 } };
        TestParamChanges mixed = { &gChangesVTable, mixedQueues, 2 };
        TestParamChanges output = { &gChangesVTable, nullptr, 0 };
        DAF_ASSERT_EQUAL(processBlock(processor, &mixed, &output), V3_OK, "process must succeed");
        DAF_ASSERT_EQUAL(std::abs((*controller)->ctrl.get_parameter_normalised(controller, linearId) - 0.8) < 1e-6, true,
                         "a queue after one with an unknown parameter ID must still be applied");

        // A value that is not a number, or not finite, never reaches the plugin. The tests build with -ffast-math,
        // as plugins do, which is exactly where a std::isfinite guard is compiled away; strtod keeps the
        // compiler from seeing the values, and d_isFinite checks the result the same way the wrapper must.
        {
            const double notFinite[] = { std::strtod("nan", nullptr), std::strtod("inf", nullptr), std::strtod("-inf", nullptr) };
            for (const double value : notFinite)
            {
                TestParamQueue badQueue[1] = { { &gQueueVTable, linearId, value } };
                TestParamChanges bad = { &gChangesVTable, badQueue, 1 };
                DAF_ASSERT_EQUAL(processBlock(processor, &bad, &output), V3_OK, "process must succeed");
                const double normalised = (*controller)->ctrl.get_parameter_normalised(controller, linearId);
                DAF_ASSERT_EQUAL(d_isFinite(normalised) && std::abs(normalised - 0.8) < 1e-6, true,
                                 "a non-finite parameter value from the host must be ignored");

                // and the edit controller refuses one outright
                DAF_ASSERT_EQUAL((*controller)->ctrl.set_parameter_normalised(controller, linearId, value), V3_INVALID_ARG,
                                 "the controller must refuse a parameter value that is not finite");
            }
            DAF_ASSERT_EQUAL(gNonFiniteParameterWrites, 0u, "a parameter value that is not finite must not reach the plugin");
        }

        // a queue whose point cannot be read only skips itself, as an unknown ID does
        {
            const v3_param_id logHighId = kVst3InternalParameterCount + kParamLogHigh;
            TestParamQueue queues[2] = { { &gQueueVTable, logHighId, 0.5, true }, { &gQueueVTable, linearId, 0.3, false } };
            TestParamChanges changes = { &gChangesVTable, queues, 2 };
            DAF_ASSERT_EQUAL(processBlock(processor, &changes, &output), V3_OK, "process must succeed");
            DAF_ASSERT_EQUAL(std::abs((*controller)->ctrl.get_parameter_normalised(controller, linearId) - 0.3) < 1e-6, true,
                             "a queue after one whose point cannot be read must still be applied");
        }

        // Bar, beat and tick from the host's position in quarter notes. A beat is the time signature's
        // denominator, so a 7/8 bar is 3.5 quarter notes and a 3/16 bar 0.75; the bar length used to be
        // truncated to whole quarter notes, which made 7/8 bars 3 long and 3/16 bars 0 (a division by zero).
        // Before the song start the bars count back from bar 1.
        {
            struct Case { int32_t numerator, denominator; double quarters; int32_t bar, beat; double tick; const char* what; };
            static const Case cases[] = {
                { 4,  4,  5.5,  2, 2, 960.0, "4/4 at 5.5 quarter notes is bar 2, half way through beat 2" },
                { 7,  8,  7.0,  3, 1,   0.0, "7/8 at 7 quarter notes is the start of bar 3" },
                { 7,  8,  5.25, 2, 4, 960.0, "7/8 at 5.25 quarter notes is bar 2, half way through beat 4" },
                { 3, 16,  1.75, 3, 2,   0.0, "3/16 at 1.75 quarter notes is bar 3, beat 2" },
                { 4,  4, -1.0,  0, 4,   0.0, "a quarter note before the start is bar 0, beat 4" },
                { 4,  4, -4.0,  0, 1,   0.0, "a bar before the start is bar 0, beat 1" },
                { 4,  4, -5.0, -1, 4,   0.0, "five quarter notes before the start is bar -1, beat 4" },
            };
            TestParamChanges noInput = { &gChangesVTable, nullptr, 0 };
            for (const Case& c : cases)
            {
                v3_process_context context = {};
                context.state = V3_PROCESS_CTX_PROJECT_TIME_VALID | V3_PROCESS_CTX_TIME_SIG_VALID;
                context.sample_rate = 48000.0;
                context.project_time_quarters = c.quarters;
                context.time_sig_numerator = c.numerator;
                context.time_sig_denom = c.denominator;
                DAF_ASSERT_EQUAL(processBlock(processor, &noInput, &output, &context), V3_OK, "process must succeed");

                const TimePosition::BarBeatTick& bbt(gLastTimePosition.bbt);
                const bool ok = bbt.valid && bbt.bar == c.bar && bbt.beat == c.beat && std::abs(bbt.tick - c.tick) < 1e-6
                             && d_isEqual(bbt.beatsPerBar, static_cast<float>(c.numerator))
                             && d_isEqual(bbt.beatType, static_cast<float>(c.denominator))
                             && std::abs(bbt.barStartTick - 1920.0 * c.numerator * (c.bar - 1)) < 1e-6;
                if (! ok)
                    d_stderr2("got bar %d, beat %d, tick %g, bar start tick %g",
                              bbt.bar, bbt.beat, bbt.tick, bbt.barStartTick);
                DAF_ASSERT_EQUAL(ok, true, c.what);
            }

            // a time signature that is not positive describes no bar: no position, rather than a division by zero
            static const int32_t badSignatures[][2] = { { 0, 4 }, { 4, 0 }, { -3, 4 } };
            for (const auto& sig : badSignatures)
            {
                v3_process_context context = {};
                context.state = V3_PROCESS_CTX_PROJECT_TIME_VALID | V3_PROCESS_CTX_TIME_SIG_VALID;
                context.sample_rate = 48000.0;
                context.project_time_quarters = 5.0;
                context.time_sig_numerator = sig[0];
                context.time_sig_denom = sig[1];
                DAF_ASSERT_EQUAL(processBlock(processor, &noInput, &output, &context), V3_OK, "process must succeed");
                DAF_ASSERT_EQUAL(gLastTimePosition.bbt.valid, false, "a time signature that is not positive gives no bar");
                DAF_ASSERT_EQUAL(gLastTimePosition.bbt.bar, 1, "and the position falls back to bar 1");
            }
        }

        // A host can stop and resume processing without deactivating the instance.
        // Parameter flushes must neither reset it nor consume the first audio block.
        const auto resume = [&](int32_t mode, uint32_t expected) {
            const uint32_t before = gResets;
            return (*processor)->proc.set_processing(processor, false) == V3_OK
                && (*processor)->proc.set_processing(processor, true) == V3_OK
                && processBlock(processor, nullptr, nullptr, nullptr, mode, 0) == V3_OK && gResets == before
                && processBlock(processor, nullptr, nullptr, nullptr, mode) == V3_OK && gResets == expected
                && processBlock(processor, nullptr, nullptr, nullptr, mode) == V3_OK && gResets == expected;
        };
        DAF_ASSERT_EQUAL(resume(V3_REALTIME, 0) && resume(V3_PREFETCH, 0)
                      && resume(V3_OFFLINE, 1) && resume(V3_OFFLINE, 2), true,
                         "only the first audio block of each offline run resets an opted-in plugin");
        // After deactivation the same control describes the next activation instead.
        DAF_ASSERT_EQUAL(processBlock(processor, &mixed, &output) == V3_OK
                         && (*processor)->proc.get_latency_samples(processor) == 3u, true,
                         "active latency must follow the running plugin despite the new control value");
        DAF_ASSERT_EQUAL((*processor)->proc.set_processing(processor, false), V3_OK, "set_processing must succeed");
        DAF_ASSERT_EQUAL((*component)->comp.set_active(component, false), V3_OK, "set_active must succeed");
        DAF_ASSERT_EQUAL((*processor)->proc.get_latency_samples(processor), 8u,
                         "inactive latency must reflect the upcoming activation");
        v3_cpp_obj_unref(processor);
    }

    (*controller)->ctrl.set_component_handler(controller, nullptr);
    v3_cpp_obj_unref(controller);
    (*component)->base.terminate(component);

    (*component)->unref(component);
    (*factory)->unref(factory);

    DAF_ASSERT_EQUAL(leaveModule(), true, "the last module exit must succeed");
    DAF_ASSERT_EQUAL(sPlugin.get(), nullptr, "the last module exit must undo the first entry");

    // one exit too many fails without doing anything, and the module can be used again
    DAF_ASSERT_EQUAL(leaveModule(), false, "an exit without an entry must fail");
    DAF_ASSERT_EQUAL(enterModule(), true, "the module entry must succeed again");
    DAF_ASSERT_NOT_EQUAL(sPlugin.get(), nullptr, "an entry after the last exit must set the module up again");
    DAF_ASSERT_EQUAL(leaveModule(), true, "its exit must succeed");
    DAF_ASSERT_EQUAL(sPlugin.get(), nullptr, "and undo it");

    d_stdout("VST3 wrapper tests passed");
    return 0;
}
