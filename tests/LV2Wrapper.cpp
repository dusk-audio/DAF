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

/* The LV2 wrapper compiled into this test, with main() as the host. Covers the wrapper's own time
 * extrapolation between time:Position updates, and the patch:Set it echoes after the host sets a
 * state through the worker. */

#define DAF_PLUGIN_TARGET_LV2
#define DAF_WRAPPER_TEST_PLAIN_STATE
#define DAF_TEST_NO_DGL

#include "tests.hpp"
#include "plugin-wrappers/WrapperTestPlugin.hpp"
#include "daf/DafPluginMain.cpp"

#include <string>
#include <vector>

#ifndef DAF_OS_WINDOWS
# include <unistd.h>
#endif

// --------------------------------------------------------------------------------------------------------------------

// How much `function` prints to the standard output, which the audio thread may not (0 on Windows, not measured).
template <class Function>
static long bytesPrintedBy(const Function& function)
{
   #ifdef DAF_OS_WINDOWS
    function();
    return 0;
   #else
    std::FILE* const capture = std::tmpfile();
    if (capture == nullptr)
        return -1;
    std::fflush(stdout);
    const int console = dup(STDOUT_FILENO);
    dup2(fileno(capture), STDOUT_FILENO);
    function();
    std::fflush(stdout);
    dup2(console, STDOUT_FILENO);
    close(console);
    std::fseek(capture, 0, SEEK_END);
    const long bytes = std::ftell(capture);
    std::fclose(capture);
    return bytes;
   #endif
}

static std::vector<std::string> gUris;

static LV2_URID uridMap(LV2_URID_Map_Handle, const char* const uri)
{
    for (size_t i = 0; i < gUris.size(); ++i)
        if (gUris[i] == uri)
            return static_cast<LV2_URID>(i + 1);

    gUris.push_back(uri);
    return static_cast<LV2_URID>(gUris.size());
}

static LV2_URID_Map gMap = { nullptr, uridMap };

// the worker runs scheduled work when the test says so, as a worker thread would between two runs
static std::vector<uint8_t> gScheduledWork;

static LV2_Worker_Status scheduleWork(LV2_Worker_Schedule_Handle, const uint32_t size, const void* const data)
{
    const uint8_t* const bytes = static_cast<const uint8_t*>(data);
    gScheduledWork.assign(bytes, bytes + size);
    return LV2_WORKER_SUCCESS;
}

static LV2_Worker_Status workRespond(LV2_Worker_Respond_Handle, uint32_t, const void*)
{
    return LV2_WORKER_SUCCESS;
}

static constexpr const double kSampleRate = 48000.0;
static constexpr const uint32_t kFrames = 12000; // half a beat at 120 bpm
static constexpr const uint32_t kAtomCapacity = 8192;

// --------------------------------------------------------------------------------------------------------------------

struct Host {
    const LV2_Descriptor* desc;
    LV2_Handle handle;
    LV2_Atom_Forge forge;

    float audioIn[kFrames];
    float audioOut[kFrames];
    float controls[kParamCount];
    alignas(8) uint8_t eventsIn[kAtomCapacity];
    alignas(8) uint8_t eventsOut[kAtomCapacity];

    LV2_Atom_Sequence* eventsInSeq() { return reinterpret_cast<LV2_Atom_Sequence*>(eventsIn); }
    LV2_Atom_Sequence* eventsOutSeq() { return reinterpret_cast<LV2_Atom_Sequence*>(eventsOut); }

    void beginEvents(LV2_Atom_Forge_Frame& frame)
    {
        lv2_atom_forge_set_buffer(&forge, eventsIn, sizeof(eventsIn));
        lv2_atom_forge_sequence_head(&forge, &frame, 0);
    }

    void run(const uint32_t outCapacity = kAtomCapacity)
    {
        LV2_Atom_Sequence* const out = eventsOutSeq();
        out->atom.type = uridMap(nullptr, LV2_ATOM__Chunk);
        out->atom.size = outCapacity - sizeof(LV2_Atom);

        desc->run(handle, kFrames);

        // nothing more to send unless the next step forges something
        LV2_Atom_Forge_Frame frame;
        beginEvents(frame);
        lv2_atom_forge_pop(&forge, &frame);
    }
};

// --------------------------------------------------------------------------------------------------------------------

static int testBarExtrapolation(Host& host)
{
    // 4/4 at 120 bpm, a host that sends the position once and then only on change:
    // bar 1 (0-based 0), half way through its 4th beat
    LV2_Atom_Forge& forge(host.forge);
    LV2_Atom_Forge_Frame seqFrame, objFrame;
    host.beginEvents(seqFrame);
    lv2_atom_forge_frame_time(&forge, 0);
    lv2_atom_forge_object(&forge, &objFrame, 0, uridMap(nullptr, LV2_TIME__Position));
    lv2_atom_forge_key(&forge, uridMap(nullptr, LV2_TIME__speed));
    lv2_atom_forge_float(&forge, 1.0f);
    lv2_atom_forge_key(&forge, uridMap(nullptr, LV2_TIME__bar));
    lv2_atom_forge_long(&forge, 0);
    lv2_atom_forge_key(&forge, uridMap(nullptr, LV2_TIME__barBeat));
    lv2_atom_forge_float(&forge, 3.5f);
    lv2_atom_forge_key(&forge, uridMap(nullptr, LV2_TIME__beatUnit));
    lv2_atom_forge_int(&forge, 4);
    lv2_atom_forge_key(&forge, uridMap(nullptr, LV2_TIME__beatsPerBar));
    lv2_atom_forge_float(&forge, 4.0f);
    lv2_atom_forge_key(&forge, uridMap(nullptr, LV2_TIME__beatsPerMinute));
    lv2_atom_forge_float(&forge, 120.0f);
    lv2_atom_forge_key(&forge, uridMap(nullptr, LV2_TIME__frame));
    lv2_atom_forge_long(&forge, 0);
    lv2_atom_forge_pop(&forge, &objFrame);
    lv2_atom_forge_pop(&forge, &seqFrame);

    // the bar must change on the same block as the beat wraps, never before it
    static const struct { float bar, beat; } expected[] = {
        { 1, 4 }, { 2, 1 }, { 2, 1 }, { 2, 2 }, { 2, 2 }, { 2, 3 }, { 2, 3 }, { 2, 4 },
        { 2, 4 }, { 3, 1 }, { 3, 1 }, { 3, 2 },
    };

    for (size_t i = 0; i < sizeof(expected)/sizeof(expected[0]); ++i)
    {
        host.run();

        if (d_isNotEqual(host.controls[kParamOutBar], expected[i].bar) ||
            d_isNotEqual(host.controls[kParamOutBeat], expected[i].beat))
        {
            d_stderr2("block %u: got bar %g beat %g, expected bar %g beat %g", static_cast<unsigned>(i),
                      host.controls[kParamOutBar], host.controls[kParamOutBeat], expected[i].bar, expected[i].beat);
            DAF_ASSERT_EQUAL(true, false, "bar and beat must advance together");
        }

        // 1920 ticks per beat by default, 4 beats per bar
        DAF_ASSERT_SAFE_EQUAL(host.controls[kParamOutBarStartTick], (expected[i].bar - 1) * 4 * 1920,
                              "barStartTick must match the bar");
    }

    return 0;
}

static int testStateEchoedAfterPatchSet(Host& host, const LV2_Worker_Interface* const worker)
{
    static constexpr const char* const kPath = "/tmp/daf-wrapper-test.wav";

    // the host applies a file chosen through ui:requestValue as a patch:Set to the DSP
    LV2_Atom_Forge& forge(host.forge);
    LV2_Atom_Forge_Frame seqFrame, objFrame;
    host.beginEvents(seqFrame);
    lv2_atom_forge_frame_time(&forge, 0);
    lv2_atom_forge_object(&forge, &objFrame, 0, uridMap(nullptr, LV2_PATCH__Set));
    lv2_atom_forge_key(&forge, uridMap(nullptr, LV2_PATCH__property));
    lv2_atom_forge_urid(&forge, uridMap(nullptr, DAF_PLUGIN_URI "#file"));
    lv2_atom_forge_key(&forge, uridMap(nullptr, LV2_PATCH__value));
    lv2_atom_forge_path(&forge, kPath, static_cast<uint32_t>(std::strlen(kPath) + 1));
    lv2_atom_forge_pop(&forge, &objFrame);
    lv2_atom_forge_pop(&forge, &seqFrame);

    gScheduledWork.clear();
    host.run();
    DAF_ASSERT_EQUAL(gScheduledWork.empty(), false, "the patch:Set must be scheduled on the worker");

    DAF_ASSERT_EQUAL(worker->work(host.handle, workRespond, nullptr,
                                  static_cast<uint32_t>(gScheduledWork.size()), gScheduledWork.data()),
                     LV2_WORKER_SUCCESS, "the worker must apply the state");

    // while the host's buffer has no room for the message it waits, and the audio thread prints nothing about it
    const long printed = bytesPrintedBy([&host] { host.run(64); host.run(64); });
    DAF_ASSERT_EQUAL(printed, 0L, "run must not print");
    DAF_ASSERT_EQUAL(host.eventsOutSeq()->atom.size, static_cast<uint32_t>(sizeof(LV2_Atom_Sequence_Body)),
                     "a message without room must not be written");

    // the next run with room must tell the other side (the UI, through the host) what the state now is
    host.run();

    const LV2_URID patchSet = uridMap(nullptr, LV2_PATCH__Set);
    const LV2_URID patchProperty = uridMap(nullptr, LV2_PATCH__property);
    const LV2_URID patchValue = uridMap(nullptr, LV2_PATCH__value);
    const LV2_URID stateUrid = uridMap(nullptr, DAF_PLUGIN_URI "#file");
    bool echoed = false;

    LV2_ATOM_SEQUENCE_FOREACH(host.eventsOutSeq(), event)
    {
        if (event->body.type != uridMap(nullptr, LV2_ATOM__Object))
            continue;

        const LV2_Atom_Object* const obj = reinterpret_cast<const LV2_Atom_Object*>(&event->body);
        if (obj->body.otype != patchSet)
            continue;

        const LV2_Atom* property = nullptr;
        const LV2_Atom* value = nullptr;
        lv2_atom_object_get(obj, patchProperty, &property, patchValue, &value, 0);

        if (property == nullptr || value == nullptr)
            continue;
        if (reinterpret_cast<const LV2_Atom_URID*>(property)->body != stateUrid)
            continue;

        DAF_ASSERT_EQUAL(std::strcmp(reinterpret_cast<const char*>(LV2_ATOM_BODY_CONST(value)), kPath), 0,
                         "the echoed patch:Set must carry the new value");
        echoed = true;
    }

    DAF_ASSERT_EQUAL(echoed, true, "a state set by the host must be sent back out after the worker applies it");

    // and only once
    host.run();
    DAF_ASSERT_EQUAL(host.eventsOutSeq()->atom.size, static_cast<uint32_t>(sizeof(LV2_Atom_Sequence_Body)),
                     "the state must not be sent again");

    return 0;
}

// A control port value that is not finite never reaches the plugin. The tests build with -ffast-math, as plugins
// do; strtof keeps the compiler from seeing the values, and the plugin counts what it is given with d_isFinite.
static int testNonFiniteControls(Host& host)
{
    const float notFinite[] = { std::strtof("nan", nullptr), std::strtof("inf", nullptr), std::strtof("-inf", nullptr) };
    for (const float value : notFinite)
    {
        host.controls[kParamLinearLow] = value;
        host.run();
    }

    host.controls[kParamLinearLow] = 3.0f;
    host.run();

    DAF_ASSERT_EQUAL(gNonFiniteParameterWrites, 0u, "a control port value that is not finite must not reach the plugin");
    return 0;
}

int main()
{
    USE_NAMESPACE_DAF;

    static Host host;
    std::memset(&host, 0, sizeof(host));
    lv2_atom_forge_init(&host.forge, &gMap);

    host.desc = lv2_descriptor(0);
    DAF_ASSERT_NOT_EQUAL(host.desc, nullptr, "lv2_descriptor must return the plugin");

    const int32_t blockLength = kFrames;
    const LV2_Options_Option options[] = {
        { LV2_OPTIONS_INSTANCE, 0, uridMap(nullptr, LV2_BUF_SIZE__maxBlockLength),
          sizeof(int32_t), uridMap(nullptr, LV2_ATOM__Int), &blockLength },
        { LV2_OPTIONS_INSTANCE, 0, 0, 0, 0, nullptr },
    };
    LV2_Worker_Schedule schedule = { nullptr, scheduleWork };

    const LV2_Feature mapFeature = { LV2_URID__map, &gMap };
    const LV2_Feature optionsFeature = { LV2_OPTIONS__options, const_cast<LV2_Options_Option*>(options) };
    const LV2_Feature workerFeature = { LV2_WORKER__schedule, &schedule };
    const LV2_Feature* const features[] = { &mapFeature, &optionsFeature, &workerFeature, nullptr };

    gRequireWrapperTestState = true;
    host.handle = host.desc->instantiate(host.desc, kSampleRate, "", features);
    gRequireWrapperTestState = false;
    DAF_ASSERT_NOT_EQUAL(host.handle, nullptr, "instantiate must succeed");

    const LV2_Worker_Interface* const worker =
        static_cast<const LV2_Worker_Interface*>(host.desc->extension_data(LV2_WORKER__interface));
    DAF_ASSERT_NOT_EQUAL(worker, nullptr, "the worker interface must be available");

    {
        const LV2_State_Interface* const state = static_cast<const LV2_State_Interface*>(host.desc->extension_data(LV2_STATE__interface));
        DAF_ASSERT_NOT_EQUAL(state, nullptr, "state interface must exist");
        struct Restore { bool present; LV2_URID key, type; } restore = {
            false, uridMap(nullptr, DAF_PLUGIN_URI "#file"), uridMap(nullptr, LV2_ATOM__Path)
        };
        const auto retrieve = [](LV2_State_Handle data, uint32_t key, size_t* size, uint32_t* type, uint32_t* flags) -> const void* {
            const Restore& value = *static_cast<Restore*>(data);
            if (!value.present || key != value.key) return nullptr;
            *size = 1; *type = value.type; *flags = LV2_STATE_IS_POD | LV2_STATE_IS_PORTABLE;
            return "";
        };
        DAF_ASSERT_EQUAL(state->restore(host.handle, retrieve, &restore, 0, features), LV2_STATE_ERR_UNKNOWN,
                         "missing required LV2 state must reject");
        restore.present = true;
        DAF_ASSERT_EQUAL(state->restore(host.handle, retrieve, &restore, 0, features), LV2_STATE_SUCCESS,
                         "one required LV2 state must accept");
    }

    // Before the framework was renamed from DPF on 2026-08-22, a state the host does not read was stored under
    // "urn:distrho:<key>", where it now goes under "urn:daf:<key>". A session saved then must still restore it,
    // and where both are present the current key wins.
    {
        const LV2_Handle legacy = host.desc->instantiate(host.desc, kSampleRate, "", features);
        DAF_ASSERT_NOT_EQUAL(legacy, nullptr, "a second instance must instantiate");
        const LV2_State_Interface* const state = static_cast<const LV2_State_Interface*>(host.desc->extension_data(LV2_STATE__interface));
        struct Stored { const char* legacyValue; const char* currentValue; LV2_URID legacyKey, currentKey, type; } stored = {
            "saved by DPF", nullptr,
            uridMap(nullptr, "urn:distrho:plain"), uridMap(nullptr, "urn:daf:plain"), uridMap(nullptr, LV2_ATOM__String)
        };
        const auto retrieve = [](LV2_State_Handle data, uint32_t key, size_t* size, uint32_t* type, uint32_t* flags) -> const void* {
            const Stored& s = *static_cast<Stored*>(data);
            const char* const value = key == s.currentKey ? s.currentValue : key == s.legacyKey ? s.legacyValue : nullptr;
            if (value == nullptr) return nullptr;
            *size = std::strlen(value) + 1; *type = s.type; *flags = LV2_STATE_IS_POD | LV2_STATE_IS_PORTABLE;
            return value;
        };
        gPlainStateValue.clear();
        DAF_ASSERT_EQUAL(state->restore(legacy, retrieve, &stored, 0, features), LV2_STATE_SUCCESS,
                         "a restore with the old key must succeed");
        DAF_ASSERT_EQUAL(gPlainStateValue == "saved by DPF", true, "a state stored under the old prefix must restore");
        stored.currentValue = "saved by DAF";
        DAF_ASSERT_EQUAL(state->restore(legacy, retrieve, &stored, 0, features), LV2_STATE_SUCCESS,
                         "a restore with both keys must succeed");
        DAF_ASSERT_EQUAL(gPlainStateValue == "saved by DAF", true, "the current prefix must win over the old one");
        host.desc->cleanup(legacy);
    }

    // audio in, audio out, events in, events out, then one port per parameter
    uint32_t port = 0;
    host.desc->connect_port(host.handle, port++, host.audioIn);
    host.desc->connect_port(host.handle, port++, host.audioOut);
    host.desc->connect_port(host.handle, port++, host.eventsIn);
    host.desc->connect_port(host.handle, port++, host.eventsOut);
    for (uint32_t i = 0; i < kParamCount; ++i)
        host.desc->connect_port(host.handle, port++, &host.controls[i]);

    host.controls[kParamLogHigh] = 4096.0f;
    host.controls[kParamLogMiddle] = 632.0f;
    host.controls[kParamLinearLow] = 3.0f;

    host.desc->activate(host.handle);

    if (const int ret = testBarExtrapolation(host))
        return ret;
    if (const int ret = testStateEchoedAfterPatchSet(host, worker))
        return ret;
    if (const int ret = testNonFiniteControls(host))
        return ret;

    host.desc->deactivate(host.handle);
    host.desc->cleanup(host.handle);

    d_stdout("LV2 wrapper tests passed");
    return 0;
}
