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

/* The LV2 wrapper's event output, with main() as the host. The size that the host gives the port counts the body of the
 * sequence in front of the events, which the wrapper took for free room: a block that filled the port wrote past the
 * end of the host's buffer. Here a plugin writes MIDI until the wrapper refuses it, into ports of many sizes. */

#define DAF_PLUGIN_TARGET_LV2
#define DAF_TEST_NO_DGL

#include "tests.hpp"
#include "daf/DafPlugin.hpp"

#include <cstring>
#include <string>
#include <vector>

static constexpr const uint32_t kFrames = 64;
static uint32_t gAccepted = 0;

START_NAMESPACE_DAF

class MidiOutputPlugin : public Plugin
{
public:
    MidiOutputPlugin() : Plugin(0, 0, 0) {}

protected:
    const char* getLabel() const override { return "MidiOutputTest"; }
    const char* getMaker() const override { return "DAF"; }
    const char* getLicense() const override { return "ISC"; }
    uint32_t getVersion() const override { return d_version(1, 0, 0); }

    void run(const float**, float**, uint32_t, const MidiEvent*, uint32_t) override
    {
        MidiEvent event = {};
        event.size = 3;
        event.data[0] = 0x90;
        event.data[1] = 0x40;
        event.data[2] = 0x7F;
        for (gAccepted = 0; writeMidiEvent(event);)
            ++gAccepted;
    }

private:
    DAF_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MidiOutputPlugin)
};

Plugin* createPlugin()
{
    return new MidiOutputPlugin();
}

END_NAMESPACE_DAF

#include "daf/DafPluginMain.cpp"

// --------------------------------------------------------------------------------------------------------------------

static std::vector<std::string> gUris;

static LV2_URID uridMap(LV2_URID_Map_Handle, const char* const uri)
{
    for (size_t i = 0; i < gUris.size(); ++i)
        if (gUris[i] == uri)
            return static_cast<LV2_URID>(i + 1);

    gUris.push_back(uri);
    return static_cast<LV2_URID>(gUris.size());
}

int main()
{
    USE_NAMESPACE_DAF;

    static constexpr const uint8_t kUntouched = 0xEE;
    static constexpr const uint32_t kEventSize = 24; // 3 bytes of MIDI behind the event's own 16, padded to 8

    alignas(8) static uint8_t eventsIn[64];
    alignas(8) static uint8_t eventsOut[4096];
    static float audioIn[kFrames], audioOut[kFrames];

    LV2_URID_Map map = { nullptr, uridMap };
    const int32_t blockLength = kFrames;
    const LV2_Options_Option options[] = {
        { LV2_OPTIONS_INSTANCE, 0, uridMap(nullptr, LV2_BUF_SIZE__maxBlockLength),
          sizeof(int32_t), uridMap(nullptr, LV2_ATOM__Int), &blockLength },
        { LV2_OPTIONS_INSTANCE, 0, 0, 0, 0, nullptr },
    };
    const LV2_Feature mapFeature = { LV2_URID__map, &map };
    const LV2_Feature optionsFeature = { LV2_OPTIONS__options, const_cast<LV2_Options_Option*>(options) };
    const LV2_Feature* const features[] = { &mapFeature, &optionsFeature, nullptr };

    const LV2_Descriptor* const desc = lv2_descriptor(0);
    DAF_ASSERT_NOT_EQUAL(desc, nullptr, "lv2_descriptor must return the plugin");
    const LV2_Handle handle = desc->instantiate(desc, 48000.0, "", features);
    DAF_ASSERT_NOT_EQUAL(handle, nullptr, "instantiate must succeed");

    LV2_Atom_Sequence* const in = reinterpret_cast<LV2_Atom_Sequence*>(eventsIn);
    LV2_Atom_Sequence* const out = reinterpret_cast<LV2_Atom_Sequence*>(eventsOut);
    in->atom.type = uridMap(nullptr, LV2_ATOM__Sequence);
    in->atom.size = sizeof(LV2_Atom_Sequence_Body);

    desc->connect_port(handle, 0, audioIn);
    desc->connect_port(handle, 1, audioOut);
    desc->connect_port(handle, 2, in);
    desc->connect_port(handle, 3, out);

    // the size of the host's whole buffer, down to one that has room for the sequence's header and no event
    for (uint32_t size = 2048; size >= sizeof(LV2_Atom_Sequence); --size)
    {
        std::memset(eventsOut, kUntouched, sizeof(eventsOut));
        out->atom.type = uridMap(nullptr, LV2_ATOM__Chunk);
        out->atom.size = size - sizeof(LV2_Atom);

        desc->run(handle, kFrames);

        for (uint32_t i = size; i < sizeof(eventsOut); ++i)
            DAF_ASSERT_EQUAL(eventsOut[i], kUntouched, "nothing must be written past the host's buffer");

        const uint32_t room = (size - sizeof(LV2_Atom_Sequence)) / kEventSize;
        DAF_ASSERT_EQUAL(gAccepted, room, "the port must take the events it has room for");
        DAF_ASSERT_EQUAL(out->atom.size, static_cast<uint32_t>(sizeof(LV2_Atom_Sequence_Body)) + room * kEventSize,
                         "the port's size must be that of the events in it");
    }

    desc->cleanup(handle);

    d_stdout("LV2 MIDI output test passed");
    return 0;
}
