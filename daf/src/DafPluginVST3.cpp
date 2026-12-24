/*
 * DISTRHO Plugin Framework (DPF)
 * Copyright (C) 2012-2024 Filipe Coelho <falktx@falktx.com>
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

/* TODO items:
 * == parameters
 * - test parameter triggers
 * - have parameter outputs host-provided UI working in at least 1 host
 * - parameter groups via unit ids
 * - test parameter changes from DSP (aka requestParameterValueChange)
 * - implement getParameterNormalized/setParameterNormalized for MIDI CC params ?
 * - verify that latency changes works (with and without DAF_VST3_USES_SEPARATE_CONTROLLER)
 * == MIDI
 * - MIDI CC changes (need to store value to give to the host?)
 * - MIDI program changes
 * - MIDI sysex
 * == BUSES
 * - routing info, do we care?
 * == CV
 * - cv scaling to -1/+1
 * - test in at least 1 host
 * == INFO
 * - set factory email (needs new DAF API, useful for LV2 as well)
 * - do something with set_io_mode?
 */

#include "DafPluginInternal.hpp"
#include "DafPluginStateParser.hpp"
#include "DafPluginStateUpdates.hpp"
#include "../DafPluginUtils.hpp"
#include "../extra/Mutex.hpp"
#include "../extra/ScopedPointer.hpp"

#define DAF_VST3_MAX_BUFFER_SIZE 32768
#define DAF_VST3_MAX_SAMPLE_RATE 384000
#define DAF_VST3_MAX_LATENCY     (DAF_VST3_MAX_SAMPLE_RATE * 10)

#if DAF_PLUGIN_HAS_UI
# include "../extra/RingBuffer.hpp"
#endif

#include "travesty/audio_processor.h"
#include "travesty/component.h"
#include "travesty/edit_controller.h"
#include "travesty/factory.h"
#include "travesty/host.h"
#include "travesty/plugin_compatibility.h"

#include <map>
#include <atomic>
#include <chrono>
#include <memory>
#include <new>
#include <string>
#include <vector>

#if DAF_PLUGIN_WANT_STATE && DAF_VST3_USES_SEPARATE_CONTROLLER
# include <ctime>
# include <memory>
# include <mutex>
# include <random>
#endif

START_NAMESPACE_DAF

// Optional block-control policy for ports preserving JUCE-style automation.
// The default retains the existing frame-zero/next-block behavior.
#ifndef DAF_PLUGIN_VST3_LAST_PARAMETER_POINT
# define DAF_PLUGIN_VST3_LAST_PARAMETER_POINT 0
#endif

#ifndef DAF_PLUGIN_VST3_RESET_ON_OFFLINE_START
# define DAF_PLUGIN_VST3_RESET_ON_OFFLINE_START 0
#elif DAF_PLUGIN_VST3_RESET_ON_OFFLINE_START && !DAF_PLUGIN_WANT_RESET
# error DAF_PLUGIN_VST3_RESET_ON_OFFLINE_START requires DAF_PLUGIN_WANT_RESET
#endif

#if defined(DAF_PLUGIN_EXTRA_IO) && DAF_PLUGIN_NUM_INPUTS > 0 && DAF_PLUGIN_NUM_OUTPUTS > 0
struct Vst3ChannelConfig { uint32_t inputs, outputs; };
static constexpr Vst3ChannelConfig kVst3ChannelConfigs[] = {
    { DAF_PLUGIN_NUM_INPUTS, DAF_PLUGIN_NUM_OUTPUTS }, DAF_PLUGIN_EXTRA_IO
};
#endif

// --------------------------------------------------------------------------------------------------------------------

#if ! DAF_PLUGIN_WANT_MIDI_OUTPUT
static constexpr const writeMidiFunc writeMidiCallback = nullptr;
#endif
#if ! DAF_PLUGIN_WANT_PARAMETER_VALUE_CHANGE_REQUEST
static constexpr const requestParameterValueChangeFunc requestParameterValueChangeCallback = nullptr;
#endif
#if ! DAF_PLUGIN_WANT_STATE
static constexpr const updateStateValueFunc updateStateValueCallback = nullptr;
#endif

typedef std::map<const String, String> StringMap;

#if DAF_PLUGIN_WANT_STATE && DAF_VST3_USES_SEPARATE_CONTROLLER
// --------------------------------------------------------------------------------------------------------------------
// "state updates pending" flags of the components in this process

/* With a separate edit controller, Plugin::updateStateValue() values are queued on the component, which only gets
 * to the main thread when the controller forwards it the view's idle. A component and its controller only talk
 * through host messages and may even live in different processes, so the controller cannot simply look.
 * Each component registers a flag here and sends its ID to the controller once, from the main thread. A controller
 * in the same process finds the flag and forwards the idle only while it is set; one that cannot find it (another
 * process) keeps forwarding every idle. Setting the flag is a lock-free atomic store, safe from any thread.
 */
class Vst3StateUpdateFlags
{
public:
    typedef std::shared_ptr<std::atomic<bool>> Flag;

    static int64_t add(const Flag& flag)
    {
        Registry& reg(registry());
        const std::lock_guard<std::mutex> cml(reg.mutex);
        // unique in this process, and random enough not to name a flag here when sent from another one
        const int64_t id = static_cast<int64_t>(reg.salt + ++reg.counter);
        reg.flags[id] = flag;
        return id;
    }

    static void remove(const int64_t id)
    {
        Registry& reg(registry());
        const std::lock_guard<std::mutex> cml(reg.mutex);
        reg.flags.erase(id);
    }

    static Flag find(const int64_t id)
    {
        Registry& reg(registry());
        const std::lock_guard<std::mutex> cml(reg.mutex);
        const std::map<int64_t, Flag>::const_iterator it = reg.flags.find(id);
        return it != reg.flags.end() ? it->second : Flag();
    }

private:
    struct Registry {
        std::mutex mutex;
        std::map<int64_t, Flag> flags;
        uint64_t salt;
        uint64_t counter;

        Registry()
            : salt(0),
              counter(0)
        {
            std::random_device rd;
            salt = (static_cast<uint64_t>(rd()) << 32) ^ rd() ^ static_cast<uint64_t>(std::time(nullptr));
        }
    };

    static Registry& registry()
    {
        static Registry reg;
        return reg;
    }
};
#endif

// --------------------------------------------------------------------------------------------------------------------
// custom v3_tuid compatible type

typedef uint32_t daf_tuid[4];
#ifdef DAF_PROPER_CPP11_SUPPORT
static_assert(sizeof(v3_tuid) == sizeof(daf_tuid), "uid size mismatch");
#endif

// --------------------------------------------------------------------------------------------------------------------
// custom, constant uids related to DAF

// DO NOT CHANGE THESE FOUR CHARACTERS TO 'D','A','F',' '.
// They are hashed into every VST3 class UID this framework emits. The DPF -> DAF
// rename (2026-08-22) deliberately left them alone: changing them rewrites the
// UID of every already-shipped VST3, and every saved session that references one
// stops finding its plugin. This is the one place where the old name is load-
// bearing rather than cosmetic.
static constexpr const uint32_t daf_id_entry = d_cconst('D', 'P', 'F', ' ');
static constexpr const uint32_t daf_id_clas  = d_cconst('c', 'l', 'a', 's');
static constexpr const uint32_t daf_id_comp  = d_cconst('c', 'o', 'm', 'p');
static constexpr const uint32_t daf_id_ctrl  = d_cconst('c', 't', 'r', 'l');
static constexpr const uint32_t daf_id_proc  = d_cconst('p', 'r', 'o', 'c');
static constexpr const uint32_t daf_id_view  = d_cconst('v', 'i', 'e', 'w');
#ifdef DAF_VST3_COMPATIBLE_OTHER_UID_LAYOUT
static constexpr const uint32_t daf_id_cmpt  = d_cconst('c', 'm', 'p', 't');
#endif

// --------------------------------------------------------------------------------------------------------------------
// plugin specific uids (values are filled in during plugin init)

#if defined(DAF_PLUGIN_BRAND_ID) && !defined(DAF_VST3_DONT_USE_BRAND_ID)
static constexpr const uint32_t daf_id_brand = d_cconst(STRINGIFY(DAF_PLUGIN_BRAND_ID));
#else
static constexpr const uint32_t daf_id_brand = 0;
#endif

// The uids are stored as four native (little-endian) words, so their bytes are the same everywhere.
// The VST3 SDK reads the first 8 bytes of a uid as a COM GUID on Windows (a 32-bit and two 16-bit
// little-endian fields), so by default the same plugin shows a different class id string on Windows
// than elsewhere. DAF_VST3_CROSS_PLATFORM_UID swaps those fields on Windows so the string matches the
// one on Linux and macOS. Off by default: it changes the Windows ids of already-shipped plugins.
//
// The two layouts are each other's swap, on every platform: a class id saved under one of them reads
// as the swapped bytes under the other. DAF_VST3_COMPATIBLE_OTHER_UID_LAYOUT keeps a plugin that has
// been released on Windows with both settings loading from sessions saved with either, and from
// sessions moved between Windows and the other platforms: see daf_tuid_class_other.
#define DAF_TUID_NATIVE(kind) { daf_id_entry, kind, 0, daf_id_brand }

#if (defined(DAF_VST3_CROSS_PLATFORM_UID) && V3_COM_COMPAT) || defined(DAF_VST3_COMPATIBLE_OTHER_UID_LAYOUT)
static inline constexpr
uint32_t daf_tuid_guid_data1(const uint32_t v) noexcept
{
    return ((v & 0x000000ffU) << 24) | ((v & 0x0000ff00U) << 8) | ((v & 0x00ff0000U) >> 8) | ((v & 0xff000000U) >> 24);
}

static inline constexpr
uint32_t daf_tuid_guid_data23(const uint32_t v) noexcept
{
    return ((v & 0x00ff00ffU) << 8) | ((v & 0xff00ff00U) >> 8);
}

# define DAF_TUID_SWAPPED(kind) { daf_tuid_guid_data1(daf_id_entry), daf_tuid_guid_data23(kind), 0, daf_id_brand }
#endif

#if defined(DAF_VST3_CROSS_PLATFORM_UID) && V3_COM_COMPAT
# define DAF_TUID(kind) DAF_TUID_SWAPPED(kind)
# define DAF_TUID_OTHER_LAYOUT(kind) DAF_TUID_NATIVE(kind)
#else
# define DAF_TUID(kind) DAF_TUID_NATIVE(kind)
# define DAF_TUID_OTHER_LAYOUT(kind) DAF_TUID_SWAPPED(kind)
#endif

static daf_tuid daf_tuid_class = DAF_TUID(daf_id_clas);
static daf_tuid daf_tuid_component = DAF_TUID(daf_id_comp);
static daf_tuid daf_tuid_controller = DAF_TUID(daf_id_ctrl);
static daf_tuid daf_tuid_processor = DAF_TUID(daf_id_proc);
static daf_tuid daf_tuid_view = DAF_TUID(daf_id_view);

#ifdef DAF_VST3_COMPATIBLE_OTHER_UID_LAYOUT
// The audio module class under the other layout: the id sessions hold that were saved by a build with
// the other setting of DAF_VST3_CROSS_PLATFORM_UID, or on a platform where the SDK reads the bytes the
// other way. The factory declares it an older id of daf_tuid_class (IPluginCompatibility) and creates
// the same component for it.
static daf_tuid daf_tuid_class_other = DAF_TUID_OTHER_LAYOUT(daf_id_clas);
// the class that makes the declaration
static daf_tuid daf_tuid_compatibility = DAF_TUID(daf_id_cmpt);
#endif

#undef DAF_TUID
#undef DAF_TUID_NATIVE
#undef DAF_TUID_SWAPPED
#undef DAF_TUID_OTHER_LAYOUT

// --------------------------------------------------------------------------------------------------------------------
// Utility functions

const char* tuid2str(const v3_tuid iid)
{
    static constexpr const struct {
        v3_tuid iid;
        const char* name;
    } extra_known_iids[] = {
        { V3_ID(0x00000000,0x00000000,0x00000000,0x00000000), "(nil)" },
        // edit-controller
        { V3_ID(0xF040B4B3,0xA36045EC,0xABCDC045,0xB4D5A2CC), "{v3_component_handler2|NOT}" },
        { V3_ID(0x7F4EFE59,0xF3204967,0xAC27A3AE,0xAFB63038), "{v3_edit_controller2|NOT}" },
        { V3_ID(0x067D02C1,0x5B4E274D,0xA92D90FD,0x6EAF7240), "{v3_component_handler_bus_activation|NOT}" },
        { V3_ID(0xC1271208,0x70594098,0xB9DD34B3,0x6BB0195E), "{v3_edit_controller_host_editing|NOT}" },
        { V3_ID(0xB7F8F859,0x41234872,0x91169581,0x4F3721A3), "{v3_edit_controller_note_expression_controller|NOT}" },
        // units
        { V3_ID(0x8683B01F,0x7B354F70,0xA2651DEC,0x353AF4FF), "{v3_program_list_data|NOT}" },
        { V3_ID(0x6C389611,0xD391455D,0xB870B833,0x94A0EFDD), "{v3_unit_data|NOT}" },
        { V3_ID(0x4B5147F8,0x4654486B,0x8DAB30BA,0x163A3C56), "{v3_unit_handler|NOT}" },
        { V3_ID(0xF89F8CDF,0x699E4BA5,0x96AAC9A4,0x81452B01), "{v3_unit_handler2|NOT}" },
        { V3_ID(0x3D4BD6B5,0x913A4FD2,0xA886E768,0xA5EB92C1), "{v3_unit_info|NOT}" },
        // misc
        { V3_ID(0x309ECE78,0xEB7D4FAE,0x8B2225D9,0x09FD08B6), "{v3_audio_presentation_latency|NOT}" },
        { V3_ID(0xB4E8287F,0x1BB346AA,0x83A46667,0x68937BAB), "{v3_automation_state|NOT}" },
        { V3_ID(0x0F194781,0x8D984ADA,0xBBA0C1EF,0xC011D8D0), "{v3_info_listener|NOT}" },
        { V3_ID(0x6D21E1DC,0x91199D4B,0xA2A02FEF,0x6C1AE55C), "{v3_parameter_function_name|NOT}" },
        { V3_ID(0x8AE54FDA,0xE93046B9,0xA28555BC,0xDC98E21E), "{v3_prefetchable_support|NOT}" },
        { V3_ID(0xA81A0471,0x48C34DC4,0xAC30C9E1,0x3C8393D5), "{v3_xml_representation_stream|NOT}" },
        /*
        // seen in the wild but unknown, related to component
        { V3_ID(0x6548D671,0x997A4EA5,0x9B336A6F,0xB3E93B50), "{v3_|NOT}" },
        { V3_ID(0xC2B7896B,0x069844D5,0x8F06E937,0x33A35FF7), "{v3_|NOT}" },
        { V3_ID(0xE123DE93,0xE0F642A4,0xAE53867E,0x53F059EE), "{v3_|NOT}" },
        { V3_ID(0x83850D7B,0xC12011D8,0xA143000A,0x959B31C6), "{v3_|NOT}" },
        { V3_ID(0x9598D418,0xA00448AC,0x9C6D8248,0x065B2E5C), "{v3_|NOT}" },
        { V3_ID(0xBD386132,0x45174BAD,0xA324390B,0xFD297506), "{v3_|NOT}" },
        { V3_ID(0xD7296A84,0x23B1419C,0xAAD0FAA3,0x53BB16B7), "{v3_|NOT}" },
        { V3_ID(0x181A0AF6,0xA10947BA,0x8A6F7C7C,0x3FF37129), "{v3_|NOT}" },
        { V3_ID(0xC2B7896B,0x69A844D5,0x8F06E937,0x33A35FF7), "{v3_|NOT}" },
        // seen in the wild but unknown, related to edit controller
        { V3_ID(0x1F2F76D3,0xBFFB4B96,0xB99527A5,0x5EBCCEF4), "{v3_|NOT}" },
        { V3_ID(0x6B2449CC,0x419740B5,0xAB3C79DA,0xC5FE5C86), "{v3_|NOT}" },
        { V3_ID(0x67800560,0x5E784D90,0xB97BAB4C,0x8DC5BAA3), "{v3_|NOT}" },
        { V3_ID(0xDB51DA00,0x8FD5416D,0xB84894D8,0x7FDE73E4), "{v3_|NOT}" },
        { V3_ID(0xE90FC54F,0x76F24235,0x8AF8BD15,0x68C663D6), "{v3_|NOT}" },
        { V3_ID(0x07938E89,0xBA0D4CA8,0x8C7286AB,0xA9DDA95B), "{v3_|NOT}" },
        { V3_ID(0x42879094,0xA2F145ED,0xAC90E82A,0x99458870), "{v3_|NOT}" },
        { V3_ID(0xC3B17BC0,0x2C174494,0x80293402,0xFBC4BBF8), "{v3_|NOT}" },
        { V3_ID(0x31E29A7A,0xE55043AD,0x8B95B9B8,0xDA1FBE1E), "{v3_|NOT}" },
        { V3_ID(0x8E3C292C,0x95924F9D,0xB2590B1E,0x100E4198), "{v3_|NOT}" },
        { V3_ID(0x50553FD9,0x1D2C4C24,0xB410F484,0xC5FB9F3F), "{v3_|NOT}" },
        { V3_ID(0xF185556C,0x5EE24FC7,0x92F28754,0xB7759EA8), "{v3_|NOT}" },
        { V3_ID(0xD2CE9317,0xF24942C9,0x9742E82D,0xB10CCC52), "{v3_|NOT}" },
        { V3_ID(0xDA57E6D1,0x1F3242D1,0xAD9C1A82,0xFDB95695), "{v3_|NOT}" },
        { V3_ID(0x3ABDFC3E,0x4B964A66,0xFCD86F10,0x0D554023), "{v3_|NOT}" },
        // seen in the wild but unknown, related to view
        { V3_ID(0xAA3E50FF,0xB78840EE,0xADCD48E8,0x094CEDB7), "{v3_|NOT}" },
        { V3_ID(0x2CAE14DB,0x4DE04C6E,0x8BD2E611,0x1B31A9C2), "{v3_|NOT}" },
        { V3_ID(0xD868D61D,0x20F445F4,0x947D069E,0xC811D1E4), "{v3_|NOT}" },
        { V3_ID(0xEE49E3CA,0x6FCB44FB,0xAEBEE6C3,0x48625122), "{v3_|NOT}" },
        */
    };

    if (v3_tuid_match(iid, v3_audio_processor_iid))
        return "{v3_audio_processor}";
    if (v3_tuid_match(iid, v3_attribute_list_iid))
        return "{v3_attribute_list_iid}";
    if (v3_tuid_match(iid, v3_bstream_iid))
        return "{v3_bstream}";
    if (v3_tuid_match(iid, v3_component_iid))
        return "{v3_component}";
    if (v3_tuid_match(iid, v3_component_handler_iid))
        return "{v3_component_handler}";
    if (v3_tuid_match(iid, v3_connection_point_iid))
        return "{v3_connection_point_iid}";
    if (v3_tuid_match(iid, v3_edit_controller_iid))
        return "{v3_edit_controller}";
    if (v3_tuid_match(iid, v3_event_handler_iid))
        return "{v3_event_handler_iid}";
    if (v3_tuid_match(iid, v3_event_list_iid))
        return "{v3_event_list}";
    if (v3_tuid_match(iid, v3_funknown_iid))
        return "{v3_funknown}";
    if (v3_tuid_match(iid, v3_host_application_iid))
        return "{v3_host_application_iid}";
    if (v3_tuid_match(iid, v3_message_iid))
        return "{v3_message_iid}";
    if (v3_tuid_match(iid, v3_midi_mapping_iid))
        return "{v3_midi_mapping_iid}";
    if (v3_tuid_match(iid, v3_param_value_queue_iid))
        return "{v3_param_value_queue}";
    if (v3_tuid_match(iid, v3_param_changes_iid))
        return "{v3_param_changes}";
    if (v3_tuid_match(iid, v3_plugin_base_iid))
        return "{v3_plugin_base}";
    if (v3_tuid_match(iid, v3_plugin_factory_iid))
        return "{v3_plugin_factory}";
    if (v3_tuid_match(iid, v3_plugin_factory_2_iid))
        return "{v3_plugin_factory_2}";
    if (v3_tuid_match(iid, v3_plugin_factory_3_iid))
        return "{v3_plugin_factory_3}";
    if (v3_tuid_match(iid, v3_plugin_frame_iid))
        return "{v3_plugin_frame}";
    if (v3_tuid_match(iid, v3_plugin_view_iid))
        return "{v3_plugin_view}";
    if (v3_tuid_match(iid, v3_plugin_view_content_scale_iid))
        return "{v3_plugin_view_content_scale_iid}";
    if (v3_tuid_match(iid, v3_plugin_view_parameter_finder_iid))
        return "{v3_plugin_view_parameter_finder}";
    if (v3_tuid_match(iid, v3_process_context_requirements_iid))
        return "{v3_process_context_requirements}";
    if (v3_tuid_match(iid, v3_run_loop_iid))
        return "{v3_run_loop_iid}";
    if (v3_tuid_match(iid, v3_timer_handler_iid))
        return "{v3_timer_handler_iid}";

    if (std::memcmp(iid, daf_tuid_class, sizeof(daf_tuid)) == 0)
        return "{daf_tuid_class}";
    if (std::memcmp(iid, daf_tuid_component, sizeof(daf_tuid)) == 0)
        return "{daf_tuid_component}";
    if (std::memcmp(iid, daf_tuid_controller, sizeof(daf_tuid)) == 0)
        return "{daf_tuid_controller}";
    if (std::memcmp(iid, daf_tuid_processor, sizeof(daf_tuid)) == 0)
        return "{daf_tuid_processor}";
    if (std::memcmp(iid, daf_tuid_view, sizeof(daf_tuid)) == 0)
        return "{daf_tuid_view}";
   #ifdef DAF_VST3_COMPATIBLE_OTHER_UID_LAYOUT
    if (v3_tuid_match(iid, v3_plugin_compatibility_iid))
        return "{v3_plugin_compatibility}";
    if (std::memcmp(iid, daf_tuid_class_other, sizeof(daf_tuid)) == 0)
        return "{daf_tuid_class_other}";
    if (std::memcmp(iid, daf_tuid_compatibility, sizeof(daf_tuid)) == 0)
        return "{daf_tuid_compatibility}";
   #endif

    for (size_t i=0; i<ARRAY_SIZE(extra_known_iids); ++i)
    {
        if (v3_tuid_match(iid, extra_known_iids[i].iid))
            return extra_known_iids[i].name;
    }

    static char buf[46];
    std::snprintf(buf, sizeof(buf), "{0x%08X,0x%08X,0x%08X,0x%08X}",
                  (uint32_t)d_cconst(iid[ 0], iid[ 1], iid[ 2], iid[ 3]),
                  (uint32_t)d_cconst(iid[ 4], iid[ 5], iid[ 6], iid[ 7]),
                  (uint32_t)d_cconst(iid[ 8], iid[ 9], iid[10], iid[11]),
                  (uint32_t)d_cconst(iid[12], iid[13], iid[14], iid[15]));
    return buf;
}

// --------------------------------------------------------------------------------------------------------------------
// daf_plugin_view_create (implemented on UI side)

v3_plugin_view** daf_plugin_view_create(v3_funknown** controller, v3_host_application** host,
                                       void* instancePointer, double sampleRate);

// --------------------------------------------------------------------------------------------------------------------

/**
 * VST3 DSP class.
 *
 * All the dynamic things from VST3 get implemented here, free of complex low-level VST3 pointer things.
 * This class is created during the "initialize" component event, and destroyed during "terminate".
 *
 * The low-level VST3 stuff comes after.
 */
class PluginVst3
{
    /* Buses: count possible buses we can provide to the host, in case they are not yet defined by the developer.
     * These values are only used if port groups aren't set.
     *
     * When port groups are not in use:
     * - 1 bus is provided for the main audio (if there is any)
     * - 1 for sidechain
     * - 1 for each cv port
     * So basically:
     * Main audio is used as first bus, if available.
     * Then sidechain, also if available.
     * And finally each CV port individually.
     *
     * MIDI will have a single bus, nothing special there.
     */
    struct BusInfo {
        uint8_t audio;     // either 0 or 1
        uint8_t sidechain; // either 0 or 1
        uint32_t groups;
        uint32_t audioPorts;
        uint32_t sidechainPorts;
        uint32_t groupPorts;
        uint32_t cvPorts;

        BusInfo()
          : audio(0),
            sidechain(0),
            groups(0),
            audioPorts(0),
            sidechainPorts(0),
            groupPorts(0),
            cvPorts(0) {}
    } inputBuses, outputBuses;

   #if DAF_PLUGIN_NUM_INPUTS+DAF_PLUGIN_NUM_OUTPUTS > 0
    bool fVariableAudioIO = false;
    uint32_t fActiveInputCount = DAF_PLUGIN_NUM_INPUTS;
    uint32_t fActiveOutputCount = DAF_PLUGIN_NUM_OUTPUTS;
   #endif

   #if defined(DAF_PLUGIN_EXTRA_IO) && DAF_PLUGIN_NUM_INPUTS > 0 && DAF_PLUGIN_NUM_OUTPUTS > 0
    bool canUseVariableAudioIO() const noexcept
    {
        // Alternate main-bus layouts are additive. Preserve the established
        // grouping/sidechain/CV behavior of complex plugins.
        if (inputBuses.audio + inputBuses.groups != 1 || outputBuses.audio + outputBuses.groups != 1
            || inputBuses.sidechain || outputBuses.sidechain || inputBuses.cvPorts || outputBuses.cvPorts)
            return false;
        for (uint32_t i=0; i<DAF_PLUGIN_NUM_INPUTS; ++i)
            if (fPlugin.getAudioPort(true, i).busId != 0) return false;
        for (uint32_t i=0; i<DAF_PLUGIN_NUM_OUTPUTS; ++i)
            if (fPlugin.getAudioPort(false, i).busId != 0) return false;
        for (const Vst3ChannelConfig& config : kVst3ChannelConfigs)
            if (config.inputs == 0 || config.outputs == 0 || config.inputs > DAF_PLUGIN_NUM_INPUTS
                || config.outputs > DAF_PLUGIN_NUM_OUTPUTS || config.inputs > UINT16_MAX || config.outputs > UINT16_MAX)
                return false;
        return true;
    }
   #endif

   #if DAF_PLUGIN_WANT_MIDI_INPUT
    /* Handy class for storing and sorting VST3 events and MIDI CC parameters.
     * It will only store events for which a MIDI conversion is possible.
     */
    struct InputEventList {
        enum Type {
            NoteOn,
            NoteOff,
            SysexData,
            PolyPressure,
            CC_Normal,
            CC_ChannelPressure,
            CC_Pitchbend,
            UI_MIDI // event from UI
        };
        struct InputEventStorage {
            Type type;
            union {
                v3_event_note_on noteOn;
                v3_event_note_off noteOff;
                v3_event_data sysexData;
                v3_event_poly_pressure polyPressure;
                uint8_t midi[3];
            };
        } eventListStorage[kMaxMidiEvents];

        struct InputEvent {
            int32_t sampleOffset;
            const InputEventStorage* storage;
            InputEvent* next;
        } eventList[kMaxMidiEvents];

        uint16_t numUsed;
        int32_t firstSampleOffset;
        int32_t lastSampleOffset;
        InputEvent* firstEvent;
        InputEvent* lastEvent;

        void init()
        {
            numUsed = 0;
            firstSampleOffset = lastSampleOffset = 0;
            firstEvent = nullptr;
        }

        uint32_t convert(MidiEvent midiEvents[kMaxMidiEvents]) const noexcept
        {
            uint32_t count = 0;

            for (const InputEvent* event = firstEvent; event != nullptr; event = event->next)
            {
                MidiEvent& midiEvent(midiEvents[count++]);
                midiEvent.frame = event->sampleOffset;

                const InputEventStorage& eventStorage(*event->storage);

                switch (eventStorage.type)
                {
                case NoteOn:
                    midiEvent.size = 3;
                    midiEvent.data[0] = 0x90 | (eventStorage.noteOn.channel & 0xf);
                    midiEvent.data[1] = eventStorage.noteOn.pitch;
                    midiEvent.data[2] = std::max(0, std::min(127, d_roundToIntPositive(eventStorage.noteOn.velocity * 127)));
                    midiEvent.data[3] = 0;
                    break;
                case NoteOff:
                    midiEvent.size = 3;
                    midiEvent.data[0] = 0x80 | (eventStorage.noteOff.channel & 0xf);
                    midiEvent.data[1] = eventStorage.noteOff.pitch;
                    midiEvent.data[2] = std::max(0, std::min(127, d_roundToIntPositive(eventStorage.noteOff.velocity * 127)));
                    midiEvent.data[3] = 0;
                    break;
                /* TODO
                case SysexData:
                    break;
                */
                case PolyPressure:
                    midiEvent.size = 3;
                    midiEvent.data[0] = 0xA0 | (eventStorage.polyPressure.channel & 0xf);
                    midiEvent.data[1] = eventStorage.polyPressure.pitch;
                    midiEvent.data[2] = std::max(0, std::min(127, d_roundToIntPositive(eventStorage.polyPressure.pressure * 127)));
                    midiEvent.data[3] = 0;
                    break;
                case CC_Normal:
                    midiEvent.size = 3;
                    midiEvent.data[0] = 0xB0 | (eventStorage.midi[0] & 0xf);
                    midiEvent.data[1] = eventStorage.midi[1];
                    midiEvent.data[2] = eventStorage.midi[2];
                    break;
                case CC_ChannelPressure:
                    midiEvent.size = 2;
                    midiEvent.data[0] = 0xD0 | (eventStorage.midi[0] & 0xf);
                    midiEvent.data[1] = eventStorage.midi[1];
                    midiEvent.data[2] = 0;
                    break;
                case CC_Pitchbend:
                    midiEvent.size = 3;
                    midiEvent.data[0] = 0xE0 | (eventStorage.midi[0] & 0xf);
                    midiEvent.data[1] = eventStorage.midi[1];
                    midiEvent.data[2] = eventStorage.midi[2];
                    break;
                case UI_MIDI:
                    midiEvent.size = 3;
                    midiEvent.data[0] = eventStorage.midi[0];
                    midiEvent.data[1] = eventStorage.midi[1];
                    midiEvent.data[2] = eventStorage.midi[2];
                    break;
                default:
                    midiEvent.size = 0;
                    break;
                }
            }

            return count;
        }

        bool appendEvent(const v3_event& event) noexcept
        {
            // only save events that can be converted directly into MIDI
            switch (event.type)
            {
            case V3_EVENT_NOTE_ON:
            case V3_EVENT_NOTE_OFF:
            // case V3_EVENT_DATA:
            case V3_EVENT_POLY_PRESSURE:
                break;
            default:
                return false;
            }

            InputEventStorage& eventStorage(eventListStorage[numUsed]);

            switch (event.type)
            {
            case V3_EVENT_NOTE_ON:
                eventStorage.type = NoteOn;
                eventStorage.noteOn = event.note_on;
                break;
            case V3_EVENT_NOTE_OFF:
                eventStorage.type = NoteOff;
                eventStorage.noteOff = event.note_off;
                break;
            case V3_EVENT_DATA:
                eventStorage.type = SysexData;
                eventStorage.sysexData = event.data;
                break;
            case V3_EVENT_POLY_PRESSURE:
                eventStorage.type = PolyPressure;
                eventStorage.polyPressure = event.poly_pressure;
                break;
            default:
                return false;
            }

            eventList[numUsed].sampleOffset = event.sample_offset;
            eventList[numUsed].storage = &eventStorage;

            return placeSorted(event.sample_offset);
        }

        bool appendCC(const int32_t sampleOffset, v3_param_id paramId, const double normalized) noexcept
        {
            InputEventStorage& eventStorage(eventListStorage[numUsed]);

            paramId -= kVst3InternalParameterMidiCC_start;

            const uint8_t cc = paramId % 130;

            switch (cc)
            {
            case 128:
                eventStorage.type = CC_ChannelPressure;
                eventStorage.midi[1] = std::max(0, std::min(127, d_roundToIntPositive(normalized * 127)));
                eventStorage.midi[2] = 0;
                break;
            case 129:
                eventStorage.type = CC_Pitchbend;
                eventStorage.midi[1] = std::max(0, std::min(16384, (int)(normalized * 16384))) & 0x7f;
                eventStorage.midi[2] = std::max(0, std::min(16384, (int)(normalized * 16384))) >> 7;
                break;
            default:
                eventStorage.type = CC_Normal;
                eventStorage.midi[1] = cc;
                eventStorage.midi[2] = std::max(0, std::min(127, d_roundToIntPositive(normalized * 127)));
                break;
            }

            eventStorage.midi[0] = paramId / 130;

            eventList[numUsed].sampleOffset = sampleOffset;
            eventList[numUsed].storage = &eventStorage;

            return placeSorted(sampleOffset);
        }

       #if DAF_PLUGIN_HAS_UI
        // NOTE always runs first
        bool appendFromUI(const uint8_t midiData[3])
        {
            InputEventStorage& eventStorage(eventListStorage[numUsed]);

            eventStorage.type = UI_MIDI;
            std::memcpy(eventStorage.midi, midiData, sizeof(uint8_t)*3);

            InputEvent* const event = &eventList[numUsed];

            event->sampleOffset = 0;
            event->storage = &eventStorage;
            event->next = nullptr;

            if (numUsed == 0)
            {
                firstEvent = lastEvent = event;
            }
            else
            {
                lastEvent->next = event;
                lastEvent = event;
            }

            return ++numUsed == kMaxMidiEvents;
        }
       #endif

    private:
        bool placeSorted(const int32_t sampleOffset) noexcept
        {
            InputEvent* const event = &eventList[numUsed];

            // initialize
            if (numUsed == 0)
            {
                firstSampleOffset = lastSampleOffset = sampleOffset;
                firstEvent = lastEvent = event;
                event->next = nullptr;
            }
            // push to the back
            else if (sampleOffset >= lastSampleOffset)
            {
                lastSampleOffset = sampleOffset;
                lastEvent->next = event;
                lastEvent = event;
                event->next = nullptr;
            }
            // push to the front
            else if (sampleOffset < firstSampleOffset)
            {
                firstSampleOffset = sampleOffset;
                event->next = firstEvent;
                firstEvent = event;
            }
            // find place in between events
            else
            {
                // keep reference out of the loop so we can check validity afterwards
                InputEvent* event2 = firstEvent;

                // iterate all events
                for (; event2 != nullptr; event2 = event2->next)
                {
                    // if offset is higher than iterated event, stop and insert in-between
                    if (sampleOffset > event2->sampleOffset)
                        break;

                    // if offset matches, find the last event with the same offset so we can push after it
                    if (sampleOffset == event2->sampleOffset)
                    {
                        event2 = event2->next;
                        for (; event2 != nullptr && sampleOffset == event2->sampleOffset; event2 = event2->next) {}
                        break;
                    }
                }

                DAF_SAFE_ASSERT_RETURN(event2 != nullptr, true);

                event->next = event2->next;
                event2->next = event;
            }

            return ++numUsed == kMaxMidiEvents;
        }
    } inputEventList;
   #endif // DAF_PLUGIN_WANT_MIDI_INPUT

public:
    PluginVst3(v3_host_application** const host, const bool isComponent)
        : fPlugin(this, writeMidiCallback, requestParameterValueChangeCallback, updateStateValueCallback),
          fComponentHandler(nullptr),
        #if DAF_PLUGIN_HAS_UI
         #if DAF_VST3_USES_SEPARATE_CONTROLLER
          fConnectionFromCompToCtrl(nullptr),
         #endif
          fConnectionFromCtrlToView(nullptr),
          fHostApplication(host),
        #endif
          fParameterCount(fPlugin.getParameterCount()),
          fVst3ParameterCount(fParameterCount + kVst3InternalParameterCount),
          fCachedParameterValues(nullptr),
          fDummyAudioBuffer(nullptr),
          fDummyOutputBuffer(nullptr),
          fParameterValuesChangedDuringProcessing(nullptr)
       #if DAF_VST3_USES_SEPARATE_CONTROLLER
        , fIsComponent(isComponent)
       #else
        , fBlocksRunning(false)
        , fLastBlockTime(0)
        , fUnsettledParameter(kNoUnsettledParameter)
        , fUnsettledValues(false)
        , fBlockCount(0)
       #endif
       #if DAF_PLUGIN_HAS_UI
        , fParameterValueChangesForUI(nullptr)
        , fConnectedToUI(false)
       #endif
       #if DAF_PLUGIN_WANT_LATENCY
        , fLastKnownLatency(fPlugin.getLatency())
       #endif
       #if DAF_PLUGIN_WANT_MIDI_OUTPUT
        , fHostEventOutputHandle(nullptr)
       #endif
       #if DAF_PLUGIN_WANT_PROGRAMS
        , fCurrentProgram(0)
        , fProgramCountMinusOne(fPlugin.getProgramCount()-1)
        , fProgramChangeNote(0)
        , fProgramChangeNoteTime(0)
       #endif
    {
       #if !DAF_VST3_USES_SEPARATE_CONTROLLER
        DAF_SAFE_ASSERT(isComponent);
       #endif

       #if DAF_PLUGIN_NUM_INPUTS > 0
        std::memset(fEnabledInputs, 0, sizeof(fEnabledInputs));
        fillInBusInfoDetails<true>();
       #endif
       #if DAF_PLUGIN_NUM_OUTPUTS > 0
        std::memset(fEnabledOutputs, 0, sizeof(fEnabledOutputs));
        fillInBusInfoDetails<false>();
       #endif

       #if defined(DAF_PLUGIN_EXTRA_IO) && DAF_PLUGIN_NUM_INPUTS > 0 && DAF_PLUGIN_NUM_OUTPUTS > 0
        fVariableAudioIO = canUseVariableAudioIO();
       #endif

        if (const uint32_t extraParameterCount = fParameterCount + kVst3InternalParameterBaseCount)
        {
            fCachedParameterValues = new std::atomic<float>[extraParameterCount];

           #if DAF_VST3_USES_SEPARATE_CONTROLLER
            fCachedParameterValues[kVst3InternalParameterBufferSize] = fPlugin.getBufferSize();
            fCachedParameterValues[kVst3InternalParameterSampleRate] = fPlugin.getSampleRate();
           #endif
           #if DAF_PLUGIN_WANT_LATENCY
            fCachedParameterValues[kVst3InternalParameterLatency]    = fLastKnownLatency;
           #endif
           #if DAF_PLUGIN_WANT_PROGRAMS
            fCachedParameterValues[kVst3InternalParameterProgram]    = 0.0f;
           #endif

            for (uint32_t i=0; i < fParameterCount; ++i)
                fCachedParameterValues[kVst3InternalParameterBaseCount + i] = fPlugin.getParameterDefault(i);

            fParameterValuesChangedDuringProcessing = new std::atomic<bool>[extraParameterCount];
            for (uint32_t i=0; i<extraParameterCount; ++i) fParameterValuesChangedDuringProcessing[i] = false;

           #if DAF_PLUGIN_HAS_UI
            fParameterValueChangesForUI = new std::atomic<bool>[extraParameterCount];
            for (uint32_t i=0; i<extraParameterCount; ++i) fParameterValueChangesForUI[i] = false;
           #endif
        }

       #if DAF_PLUGIN_WANT_STATE
        for (uint32_t i=0, count=fPlugin.getStateCount(); i<count; ++i)
        {
            const String& dkey(fPlugin.getStateKey(i));
            fStateMap[dkey] = fPlugin.getStateDefaultValue(i);
        }

       #if DAF_VST3_USES_SEPARATE_CONTROLLER
        fStateUpdatesPendingId = 0;
        fStateUpdatesPendingIdSent = false;

        if (isComponent)
        {
            fStateUpdatesPending = std::make_shared<std::atomic<bool>>(false);
            fStateUpdatesPendingId = Vst3StateUpdateFlags::add(fStateUpdatesPending);
        }
       #endif
       #endif

       #if !DAF_PLUGIN_HAS_UI
        // unused
        return; (void)host;
       #endif
    }

    ~PluginVst3()
    {
       #if DAF_PLUGIN_WANT_STATE && DAF_VST3_USES_SEPARATE_CONTROLLER
        if (fStateUpdatesPendingId != 0)
            Vst3StateUpdateFlags::remove(fStateUpdatesPendingId);
       #endif

        if (fCachedParameterValues != nullptr)
        {
            delete[] fCachedParameterValues;
            fCachedParameterValues = nullptr;
        }

        if (fDummyAudioBuffer != nullptr)
        {
            delete[] fDummyAudioBuffer;
            fDummyAudioBuffer = nullptr;
        }
        delete[] fDummyOutputBuffer;

        if (fParameterValuesChangedDuringProcessing != nullptr)
        {
            delete[] fParameterValuesChangedDuringProcessing;
            fParameterValuesChangedDuringProcessing = nullptr;
        }

       #if DAF_PLUGIN_HAS_UI
        if (fParameterValueChangesForUI != nullptr)
        {
            delete[] fParameterValueChangesForUI;
            fParameterValueChangesForUI = nullptr;
        }
       #endif
    }

    // ----------------------------------------------------------------------------------------------------------------
    // utilities and common code

    double _getNormalizedParameterValue(const uint32_t index, const double plain)
    {
        const ParameterRanges& ranges(fPlugin.getParameterRanges(index));
        return ranges.getFixedAndNormalizedValue(plain);
    }

    void _setNormalizedPluginParameterValue(const uint32_t index, const double normalized)
    {
        const ParameterRanges& ranges(fPlugin.getParameterRanges(index));
        const uint32_t hints = fPlugin.getParameterHints(index);
        float value = ranges.getUnnormalizedValue(normalized);

        // convert as needed as check for changes
        if (hints & kParameterIsBoolean)
        {
            const float midRange = ranges.min + (ranges.max - ranges.min) / 2.f;
            const bool isHigh = value > midRange;

            if (isHigh == (fCachedParameterValues[kVst3InternalParameterBaseCount + index] > midRange))
                return;

            value = isHigh ? ranges.max : ranges.min;
        }
        else if (hints & kParameterIsInteger)
        {
            const int ivalue = d_roundToInt(value);

            if (d_roundToInt(fCachedParameterValues[kVst3InternalParameterBaseCount + index]) == ivalue)
                return;

            value = ivalue;
        }
        else
        {
            // deal with low resolution of some hosts, which convert double to float internally and lose precision
            if (std::abs(ranges.getNormalizedValue(static_cast<double>(fCachedParameterValues[kVst3InternalParameterBaseCount + index])) - normalized) < 0.0000001)
                return;
        }

        fCachedParameterValues[kVst3InternalParameterBaseCount + index] = value;

      #if DAF_PLUGIN_HAS_UI
       #if DAF_VST3_USES_SEPARATE_CONTROLLER
        if (!fIsComponent)
       #endif
        {
            fParameterValueChangesForUI[kVst3InternalParameterBaseCount + index] = true;
        }
      #endif

        // A trigger is an input like any other: the press has to reach the plugin, and
        // updateParametersFromProcessing() puts it back to its default after the block.
        // Holding it back left the plugin never seeing the press and the cache stuck high.
        if (!fPlugin.isParameterOutput(index))
            fPlugin.setParameterValue(index, value);
    }

    // ----------------------------------------------------------------------------------------------------------------
    // stuff called for UI creation

    void* getInstancePointer() const noexcept
    {
        return fPlugin.getInstancePointer();
    }

    double getSampleRate() const noexcept
    {
        return fPlugin.getSampleRate();
    }

    // ----------------------------------------------------------------------------------------------------------------
    // v3_component interface calls

    int32_t getBusCount(const int32_t mediaType, const int32_t busDirection) const noexcept
    {
        switch (mediaType)
        {
        case V3_AUDIO:
            if (busDirection == V3_INPUT)
                return inputBuses.audio + inputBuses.sidechain + inputBuses.groups + inputBuses.cvPorts;
            if (busDirection == V3_OUTPUT)
                return outputBuses.audio + outputBuses.sidechain + outputBuses.groups + outputBuses.cvPorts;
            break;
        case V3_EVENT:
           #if DAF_PLUGIN_WANT_MIDI_INPUT
            if (busDirection == V3_INPUT)
                return 1;
           #endif
           #if DAF_PLUGIN_WANT_MIDI_OUTPUT
            if (busDirection == V3_OUTPUT)
                return 1;
           #endif
            break;
        }

        return 0;
    }

    v3_result getBusInfo(const int32_t mediaType,
                         const int32_t busDirection,
                         const int32_t busIndex,
                         v3_bus_info* const info) const
    {
        DAF_SAFE_ASSERT_INT_RETURN(mediaType == V3_AUDIO || mediaType == V3_EVENT, mediaType, V3_INVALID_ARG);
        DAF_SAFE_ASSERT_INT_RETURN(busDirection == V3_INPUT || busDirection == V3_OUTPUT, busDirection, V3_INVALID_ARG);
        DAF_SAFE_ASSERT_INT_RETURN(busIndex >= 0, busIndex, V3_INVALID_ARG);

       #if DAF_PLUGIN_NUM_INPUTS+DAF_PLUGIN_NUM_OUTPUTS > 0 || DAF_PLUGIN_WANT_MIDI_INPUT || DAF_PLUGIN_WANT_MIDI_OUTPUT
        const uint32_t busId = static_cast<uint32_t>(busIndex);
       #endif

        if (mediaType == V3_AUDIO)
        {
           #if DAF_PLUGIN_NUM_INPUTS+DAF_PLUGIN_NUM_OUTPUTS > 0
            if (busDirection == V3_INPUT)
            {
               #if DAF_PLUGIN_NUM_INPUTS > 0
                return getAudioBusInfo<true>(busId, info);
               #else
                d_stderr("invalid input bus %d", busId);
                return V3_INVALID_ARG;
               #endif // DAF_PLUGIN_NUM_INPUTS
            }
            else
            {
               #if DAF_PLUGIN_NUM_OUTPUTS > 0
                return getAudioBusInfo<false>(busId, info);
               #else
                d_stderr("invalid output bus %d", busId);
                return V3_INVALID_ARG;
               #endif // DAF_PLUGIN_NUM_OUTPUTS
            }
           #else
            d_stderr("invalid bus, line %d", __LINE__);
            return V3_INVALID_ARG;
           #endif // DAF_PLUGIN_NUM_INPUTS+DAF_PLUGIN_NUM_OUTPUTS
        }
        else
        {
            if (busDirection == V3_INPUT)
            {
               #if DAF_PLUGIN_WANT_MIDI_INPUT
                if (busId != 0)
                    return V3_INVALID_ARG;
               #else
                d_stderr("invalid bus, line %d", __LINE__);
                return V3_INVALID_ARG;
               #endif
            }
            else
            {
               #if DAF_PLUGIN_WANT_MIDI_OUTPUT
                if (busId != 0)
                    return V3_INVALID_ARG;
               #else
                d_stderr("invalid bus, line %d", __LINE__);
                return V3_INVALID_ARG;
               #endif
            }
            info->media_type = V3_EVENT;
            info->direction = busDirection;
            info->channel_count = 1;
            strncpy_utf16(info->bus_name, busDirection == V3_INPUT ? "Event/MIDI Input"
                                                                   : "Event/MIDI Output", 128);
            info->bus_type = V3_MAIN;
            info->flags = V3_DEFAULT_ACTIVE;
            return V3_OK;
        }
    }

    v3_result getRoutingInfo(v3_routing_info*, v3_routing_info*)
    {
        /*
        output->media_type = V3_AUDIO;
        output->bus_idx = 0;
        output->channel = -1;
        d_stdout("getRoutingInfo %s %d %d",
                 v3_media_type_str(input->media_type), input->bus_idx, input->channel);
        */
        return V3_NOT_IMPLEMENTED;
    }

    v3_result activateBus(const int32_t mediaType,
                          const int32_t busDirection,
                          const int32_t busIndex,
                          const bool state) noexcept
    {
        DAF_SAFE_ASSERT_INT_RETURN(busDirection == V3_INPUT || busDirection == V3_OUTPUT, busDirection, V3_INVALID_ARG);
        DAF_SAFE_ASSERT_INT_RETURN(busIndex >= 0, busIndex, V3_INVALID_ARG);

        if (mediaType == V3_AUDIO)
        {
           #if DAF_PLUGIN_NUM_INPUTS+DAF_PLUGIN_NUM_OUTPUTS > 0
            const uint32_t busId = static_cast<uint32_t>(busIndex);

            if (busDirection == V3_INPUT)
            {
               #if DAF_PLUGIN_NUM_INPUTS > 0
                for (uint32_t i=0; i<DAF_PLUGIN_NUM_INPUTS; ++i)
                {
                    const AudioPortWithBusId& port(fPlugin.getAudioPort(true, i));

                    if (port.busId == busId)
                        fEnabledInputs[i] = state;
                }
               #endif
            }
            else
            {
               #if DAF_PLUGIN_NUM_OUTPUTS > 0
                for (uint32_t i=0; i<DAF_PLUGIN_NUM_OUTPUTS; ++i)
                {
                    const AudioPortWithBusId& port(fPlugin.getAudioPort(false, i));

                    if (port.busId == busId)
                        fEnabledOutputs[i] = state;
                }
               #endif
            }
           #endif
        }

        return V3_OK;

       #if DAF_PLUGIN_NUM_INPUTS+DAF_PLUGIN_NUM_OUTPUTS == 0
        // unused
        (void)state;
       #endif
    }

    v3_result setActive(const bool active)
    {
       #if DAF_PLUGIN_VST3_RESET_ON_OFFLINE_START
        fFirstAudioBlock = false;
       #endif
        if (active)
        {
            fPlugin.activate();
        }
        else
        {
           #if !DAF_VST3_USES_SEPARATE_CONTROLLER
            fBlocksRunning = false;
           #endif
            fPlugin.deactivateIfNeeded();
        }

       #if DAF_PLUGIN_WANT_STATE && ! DAF_PLUGIN_HAS_UI
        // activate() is a common place for Plugin::updateStateValue(). With a UI, its idle takes the updates
        // to the view and the host; without one this is the only main-thread call there is (the spec puts
        // setActive on the UI thread), and with no view to message, only the "modified" flag is left to set.
        applyStateUpdates();
       #endif

        return V3_OK;
    }

    /* state: we pack pairs of key-value strings each separated by a null/zero byte.
     * current-program comes first, then dpf key/value states and then parameters.
     * parameters are simply converted to/from strings and floats.
     * the parameter symbol is used as the "key", so it is possible to reorder them or even remove and add safely.
     * there are markers for begin and end of state and parameters, so they never conflict.
     */
    v3_result setState(v3_bstream** const stream)
    {
       #if DAF_PLUGIN_WANT_STATE
        // settle earlier updates first, so they cannot overwrite the state being loaded
        mergeStateUpdates();
       #endif

       #if DAF_PLUGIN_HAS_UI
        const bool connectedToUI = fConnectionFromCtrlToView != nullptr && fConnectedToUI;
       #endif
        bool componentValuesChanged = false;
        PluginStateParser parser;

        // 64 KiB per host call, on the heap; tokens spanning reads are joined by the parser
        std::vector<char> buffer(65536);
        v3_result res;

        for (bool terminated = false; ! terminated;)
        {
            int32_t read = -1;
            res = v3_cpp_obj(stream)->read(stream, buffer.data(), static_cast<int32_t>(buffer.size()), &read);
            DAF_SAFE_ASSERT_INT_RETURN(res == V3_OK, res, res);
            DAF_SAFE_ASSERT_INT_RETURN(read >= 0 && read <= static_cast<int32_t>(buffer.size()), read, V3_INTERNAL_ERR);

            if (read == 0)
            {
                // getState() has a fast path for plugins with no parameters and no states:
                // it writes a single null byte and never emits the '\xfe' terminator.
                // Accept exactly that stream here; an empty or genuinely truncated state still fails.
                if (parser.isLoneEmptyKey())
                    break;

                return V3_INVALID_ARG;
            }

            std::size_t consumed = 0;
            switch (parser.parse(buffer.data(), static_cast<std::size_t>(read), consumed))
            {
            case PluginStateParser::kStatusNeedMoreData:
                break;
            case PluginStateParser::kStatusTerminated:
                terminated = true;
                break;
            case PluginStateParser::kStatusInvalidTerminator:
                return V3_INVALID_ARG;
            case PluginStateParser::kStatusInvalidSection:
                return V3_INTERNAL_ERR;
            }
        }

        bool parameterSnapshot = false;
       #if DAF_PLUGIN_WANT_STATE
        if (!fPlugin.hasRequiredStates([&](const char* key) {
            uint32_t count = 0;
            for (const PluginStateParser::Entry& item : parser.entries)
                if (item.type == 's' && item.key == key) ++count;
            return count;
        })) return V3_INVALID_ARG;
        for (const PluginStateParser::Entry& item : parser.entries)
        {
            if (item.type != 's' || !fPlugin.wantStateKey(item.key.c_str())) continue;
            if (!fPlugin.validateStateValue(item.key.c_str(), item.value.c_str())) return V3_INVALID_ARG;
            parameterSnapshot = parameterSnapshot || fPlugin.isParameterSnapshotState(item.key.c_str());
        }
       #endif

        // a value the state gives a parameter, or the default of one it does not set (see below): to the plugin and
        // the host's cache, and from there to the controller and the UI
        const auto restoreParameter = [&](const uint32_t index, const float value)
        {
            fCachedParameterValues[kVst3InternalParameterBaseCount + index] = value;

           #if DAF_VST3_USES_SEPARATE_CONTROLLER
            // If this is the component make sure the controller also knows about the state change
            if (fIsComponent)
            {
                componentValuesChanged = true;
                fParameterValuesChangedDuringProcessing[kVst3InternalParameterBaseCount + index] = true;
            }
           #else
            componentValuesChanged = true;
           #endif

           #if DAF_PLUGIN_HAS_UI
            if (connectedToUI)
            {
                // UI parameter updates are handled outside the read loop (after host param restart)
                fParameterValueChangesForUI[kVst3InternalParameterBaseCount + index] = true;
            }
           #endif
            fPlugin.setParameterValue(index, value);
        };
       #if DAF_PLUGIN_DEFAULT_MISSING_PARAMETERS_ON_RESTORE
        std::vector<bool> restoredParameters(fParameterCount, false);
       #endif

        for (const PluginStateParser::Entry& item : parser.entries)
        {
            const char* const key = item.key.c_str();
            const char* const value = item.value.c_str();
            const char queryingType = item.type;
            const bool isProgram = item.key == "__daf_program__";
            if (parameterSnapshot && (queryingType == 'p' || isProgram)) continue;
                    if (isProgram)
                    {
                        d_debug("found program '%s'", value);

                      #if DAF_PLUGIN_WANT_PROGRAMS
                        const int program = std::atoi(value);
                        DAF_SAFE_ASSERT_CONTINUE(program >= 0);

                        fProgramChangeNote = 0;
                        fCurrentProgram = static_cast<uint32_t>(program);
                        fPlugin.loadProgram(static_cast<uint32_t>(program));

                       #if DAF_PLUGIN_HAS_UI
                        if (connectedToUI)
                        {
                            fParameterValueChangesForUI[kVst3InternalParameterProgram] = false;
                            sendParameterSetToUI(kVst3InternalParameterProgram, program);
                        }
                       #endif
                      #endif
                    }
                    else if (queryingType == 's')
                    {
                        d_debug("found state '%s' '%s'", key, value);

                       #if DAF_PLUGIN_WANT_STATE
                        if (fPlugin.wantStateKey(key))
                        {
                            fStateMap[String(key)] = value;
                            fPlugin.setState(key, value);
                            fStateUpdates.supersede(key);

                           #if DAF_PLUGIN_HAS_UI
                            if (connectedToUI)
                                sendStateSetToUI(key, value);
                           #endif
                        }
                       #endif
                    }
                    else if (queryingType == 'p')
                    {
                        d_debug("found parameter '%s' '%s'", key, value);
                        float fvalue;

                        // find parameter with this symbol, and set its value
                        for (uint32_t j=0; j < fParameterCount; ++j)
                        {
                            if (fPlugin.isParameterOutputOrTrigger(j))
                                continue;
                            if (! fPlugin.isSavedParameterSymbol(j, key))
                                continue;

                            // a saved value the plugin may not be given ("nan", "1e300") is skipped
                            if (! fPlugin.parseSavedParameterValue(j, value, fvalue))
                                break;

                           #if DAF_PLUGIN_DEFAULT_MISSING_PARAMETERS_ON_RESTORE
                            restoredParameters[j] = true;
                           #endif
                            restoreParameter(j, fvalue);
                            break;
                        }
                    }

        }
       #if DAF_PLUGIN_DEFAULT_MISSING_PARAMETERS_ON_RESTORE
        // A parameter the state did not set takes its default rather than what the saved program set (DafInfo.hpp),
        // so one added after the state was saved plays as the build that saved it did. Only for a state with a
        // parameter list: one without names no parameter, and a parameter snapshot is the plugin's own.
        if (! parameterSnapshot && parser.getSection() == 'x')
        {
            for (uint32_t j = 0; j < fParameterCount; ++j)
                if (! restoredParameters[j] && ! fPlugin.isParameterOutputOrTrigger(j))
                    restoreParameter(j, fPlugin.getParameterDefault(j));
        }
       #endif
        if (parameterSnapshot)
        {
            for (uint32_t i = 0; i < fParameterCount; ++i)
            {
                if (fPlugin.isParameterOutputOrTrigger(i)) continue;
                fCachedParameterValues[kVst3InternalParameterBaseCount + i] = fPlugin.getParameterValue(i);
               #if DAF_VST3_USES_SEPARATE_CONTROLLER
                if (fIsComponent)
                fParameterValuesChangedDuringProcessing[kVst3InternalParameterBaseCount + i] = true;
               #endif
            }
           #if DAF_PLUGIN_WANT_PROGRAMS
            syncCurrentProgram();
           #endif
            componentValuesChanged = true;
        }

        noteValuesTaken();

        if (fComponentHandler != nullptr && componentValuesChanged)
            v3_cpp_obj(fComponentHandler)->restart_component(fComponentHandler, V3_RESTART_PARAM_VALUES_CHANGED);

       #if DAF_PLUGIN_HAS_UI
        if (connectedToUI)
        {
            for (uint32_t i=0; i<fParameterCount; ++i)
            {
                if (fPlugin.isParameterOutputOrTrigger(i))
                    continue;
                fParameterValueChangesForUI[kVst3InternalParameterBaseCount + i] = true;
            }
        }
       #endif

        return V3_OK;
    }

    v3_result getState(v3_bstream** const stream)
    {
       #if DAF_PLUGIN_WANT_STATE
        // save what the plugin has, even if the main thread did not get to the update yet
        mergeStateUpdates();
       #endif

       #if !DAF_VST3_USES_SEPARATE_CONTROLLER
        settleParameterForSaving();
       #endif

        const uint32_t paramCount = fPlugin.getParameterCount();
       #if DAF_PLUGIN_WANT_STATE
        const uint32_t stateCount = fPlugin.getStateCount();
       #else
        constexpr const uint32_t stateCount = 0;
       #endif

        if (stateCount == 0 && paramCount == 0)
        {
            char buffer = '\0';
            int32_t ignored;
            return v3_cpp_obj(stream)->write(stream, &buffer, 1, &ignored);
        }

       #if DAF_PLUGIN_WANT_FULL_STATE
        // Update current state
        for (StringMap::const_iterator cit=fStateMap.begin(), cite=fStateMap.end(); cit != cite; ++cit)
        {
            const String& key(cit->first);
            fStateMap[key] = fPlugin.getStateValue(key);
        }
       #endif

        String state;

       #if DAF_PLUGIN_WANT_PROGRAMS
        {
            String tmpStr("__daf_program__\xff");
            tmpStr += String(fCurrentProgram);
            tmpStr += "\xff";

            state += tmpStr;
        }
       #endif

       #if DAF_PLUGIN_WANT_STATE
        if (stateCount != 0)
        {
            state += "__daf_state_begin__\xff";

            for (StringMap::const_iterator cit=fStateMap.begin(), cite=fStateMap.end(); cit != cite; ++cit)
            {
                const String& key(cit->first);
                const String& value(cit->second);

                // join key and value
                String tmpStr;
                tmpStr  = key;
                tmpStr += "\xff";
                tmpStr += value;
                tmpStr += "\xff";

                state += tmpStr;
            }

            state += "__daf_state_end__\xff";
        }
       #endif

        if (paramCount != 0)
        {
            state += "__daf_parameters_begin__\xff";

            for (uint32_t i=0; i<paramCount; ++i)
            {
                if (fPlugin.isParameterOutputOrTrigger(i))
                    continue;

                // join key and value
                String tmpStr;
                tmpStr  = fPlugin.getParameterSymbol(i);
                tmpStr += "\xff";
                if (fPlugin.getParameterHints(i) & kParameterIsInteger)
                    tmpStr += String(d_roundToInt(fPlugin.getParameterValue(i)));
                else
                    tmpStr += String(fPlugin.getParameterValue(i));
                tmpStr += "\xff";

                state += tmpStr;
            }

            state += "__daf_parameters_end__\xff";
        }

        // terminator
        state += "\xfe";

        state.replace('\xff', '\0');

        // now saving state, carefully until host written bytes matches full state size
        const char* buffer = state.buffer();
        const int32_t size = static_cast<int32_t>(state.length())+1;
        v3_result res;

        for (int32_t wrtntotal = 0, wrtn; wrtntotal < size; wrtntotal += wrtn)
        {
            wrtn = 0;
            res = v3_cpp_obj(stream)->write(stream, const_cast<char*>(buffer) + wrtntotal, size - wrtntotal, &wrtn);

            DAF_SAFE_ASSERT_INT_RETURN(res == V3_OK, res, res);
            DAF_SAFE_ASSERT_INT_RETURN(wrtn > 0, wrtn, V3_INTERNAL_ERR);
        }

        return V3_OK;
    }

    // ----------------------------------------------------------------------------------------------------------------
    // v3_audio_processor interface calls

    v3_result setBusArrangements(v3_speaker_arrangement* const inputs, const int32_t numInputs,
                                 v3_speaker_arrangement* const outputs, const int32_t numOutputs)
    {
       #if defined(DAF_PLUGIN_EXTRA_IO) && DAF_PLUGIN_NUM_INPUTS > 0 && DAF_PLUGIN_NUM_OUTPUTS > 0
        if (fVariableAudioIO)
        {
            if (numInputs != 1 || numOutputs != 1 || inputs == nullptr || outputs == nullptr)
                return V3_INVALID_ARG;
            for (const Vst3ChannelConfig& config : kVst3ChannelConfigs)
            {
                if (inputs[0] != portCountToSpeaker(config.inputs) || outputs[0] != portCountToSpeaker(config.outputs))
                    continue;
                if (config.inputs != fActiveInputCount || config.outputs != fActiveOutputCount)
                {
                    if (fPlugin.isActive()) return V3_FALSE;
                    fPlugin.setAudioPortIO(static_cast<uint16_t>(config.inputs), static_cast<uint16_t>(config.outputs));
                    fActiveInputCount = config.inputs;
                    fActiveOutputCount = config.outputs;
                }
                for (uint32_t i=0; i<DAF_PLUGIN_NUM_INPUTS; ++i) fEnabledInputs[i] = i < config.inputs;
                for (uint32_t i=0; i<DAF_PLUGIN_NUM_OUTPUTS; ++i) fEnabledOutputs[i] = i < config.outputs;
                return V3_OK;
            }
            return V3_FALSE;
        }
       #endif
       #if DAF_PLUGIN_NUM_INPUTS > 0
        DAF_SAFE_ASSERT_RETURN(numInputs >= 0, V3_INVALID_ARG);
        if (!setAudioBusArrangement<true>(inputs, static_cast<uint32_t>(numInputs)))
            return V3_INTERNAL_ERR;
       #else
        DAF_SAFE_ASSERT_RETURN(numInputs == 0, V3_INVALID_ARG);
        // unused
        (void)inputs;
       #endif

       #if DAF_PLUGIN_NUM_OUTPUTS > 0
        DAF_SAFE_ASSERT_RETURN(numOutputs >= 0, V3_INVALID_ARG);
        if (!setAudioBusArrangement<false>(outputs, static_cast<uint32_t>(numOutputs)))
            return V3_INTERNAL_ERR;
       #else
        DAF_SAFE_ASSERT_RETURN(numOutputs == 0, V3_INVALID_ARG);
        // unused
        (void)outputs;
       #endif

        return V3_OK;
    }

    v3_result getBusArrangement(const int32_t busDirection, const int32_t busIndex, v3_speaker_arrangement* const speaker) const noexcept
    {
        DAF_SAFE_ASSERT_INT_RETURN(busDirection == V3_INPUT || busDirection == V3_OUTPUT, busDirection, V3_INVALID_ARG);
        DAF_SAFE_ASSERT_INT_RETURN(busIndex >= 0, busIndex, V3_INVALID_ARG);
        DAF_SAFE_ASSERT_RETURN(speaker != nullptr, V3_INVALID_ARG);

       #if DAF_PLUGIN_NUM_INPUTS > 0 || DAF_PLUGIN_NUM_OUTPUTS > 0
        const uint32_t busId = static_cast<uint32_t>(busIndex);
       #endif

        if (busDirection == V3_INPUT)
        {
           #if DAF_PLUGIN_NUM_INPUTS > 0
            if (getAudioBusArrangement<true>(busId, speaker))
                return V3_OK;
           #endif
            d_stderr("invalid input bus arrangement %d, line %d", busIndex, __LINE__);
            return V3_INVALID_ARG;
        }
        else
        {
           #if DAF_PLUGIN_NUM_OUTPUTS > 0
            if (getAudioBusArrangement<false>(busId, speaker))
                return V3_OK;
           #endif
            d_stderr("invalid output bus arrangement %d, line %d", busIndex, __LINE__);
            return V3_INVALID_ARG;
        }
    }

    uint32_t getLatencySamples() const noexcept
    {
       #if DAF_PLUGIN_WANT_LATENCY
        return fPlugin.isActive() ? fPlugin.getLatency() : fPlugin.getLatencyForActivation();
       #else
        return 0;
       #endif
    }

    v3_result setupProcessing(v3_process_setup* const setup)
    {
        DAF_SAFE_ASSERT_RETURN(setup != nullptr && setup->max_block_size > 0, V3_INVALID_ARG);
        DAF_SAFE_ASSERT_RETURN(setup->symbolic_sample_size == V3_SAMPLE_32, V3_INVALID_ARG);

        // Stage both buffers before changing the running configuration. Failed
        // allocation must leave the old buffers owned and usable.
        std::unique_ptr<float[]> inputBuffer(new (std::nothrow) float[setup->max_block_size]);
        std::unique_ptr<float[]> outputBuffer(new (std::nothrow) float[setup->max_block_size]);
        if (!inputBuffer || !outputBuffer)
            return V3_NOMEM;

        const bool active = fPlugin.isActive();
        fPlugin.deactivateIfNeeded();

        // TODO process_mode can be V3_REALTIME, V3_PREFETCH, V3_OFFLINE

        fPlugin.setSampleRate(setup->sample_rate, true);
        fPlugin.setBufferSize(setup->max_block_size, true);

      #if DAF_VST3_USES_SEPARATE_CONTROLLER
        fCachedParameterValues[kVst3InternalParameterBufferSize] = setup->max_block_size;
        fParameterValuesChangedDuringProcessing[kVst3InternalParameterBufferSize] = true;

        fCachedParameterValues[kVst3InternalParameterSampleRate] = setup->sample_rate;
        fParameterValuesChangedDuringProcessing[kVst3InternalParameterSampleRate] = true;
       #if DAF_PLUGIN_HAS_UI
        fParameterValueChangesForUI[kVst3InternalParameterSampleRate] = true;
       #endif
      #endif

        if (active)
            fPlugin.activate();

        delete[] fDummyAudioBuffer;
        fDummyAudioBuffer = inputBuffer.release();
        delete[] fDummyOutputBuffer;
        fDummyOutputBuffer = outputBuffer.release();

        return V3_OK;
    }

    // IAudioProcessor::setProcessing marks a pause, not a release: the host stops
    // calling process() and expects the plugin's state to survive until it calls
    // setProcessing(true) again, which is how a reverb or delay tail resumes after
    // a transport stop. Releasing is setActive(false). JUCE's wrapper maps
    // setProcessing(false) to AudioProcessor::reset() and nothing else; mapping it
    // to deactivate() here had every Dusk plugin drop its tail on a REAPER stop and
    // re-run prepare on the next play, a discontinuity the JUCE builds never had.
    // deactivate() still runs from setActive(false), setupProcessing() and the
    // destructor, so nothing leaks.
    v3_result setProcessing(const bool processing)
    {
        if (processing && ! fPlugin.isActive())
            fPlugin.activate();

       #if !DAF_VST3_USES_SEPARATE_CONTROLLER
        if (! processing)
            fBlocksRunning = false;
       #endif

       #if DAF_PLUGIN_VST3_RESET_ON_OFFLINE_START
        fFirstAudioBlock = processing;
       #endif
        return V3_OK;
    }

    v3_result process(v3_process_data* const data)
    {
        DAF_SAFE_ASSERT_RETURN(data->symbolic_sample_size == V3_SAMPLE_32, V3_INVALID_ARG);
        // d_debug("process %i", data->symbolic_sample_size);

        // activate plugin if not done yet
        if (! fPlugin.isActive())
            fPlugin.activate();

       #if !DAF_VST3_USES_SEPARATE_CONTROLLER
        beginBlock();
       #endif

       #if DAF_PLUGIN_WANT_TIMEPOS
        fTimePosition.bpmValid = false;
        if (v3_process_context* const ctx = data->ctx)
        {
            fTimePosition.playing = ctx->state & V3_PROCESS_CTX_PLAYING;

            // ticksPerBeat is not possible with VST3
            fTimePosition.bbt.ticksPerBeat = 1920.0;

            if (ctx->state & V3_PROCESS_CTX_PROJECT_TIME_VALID)
                fTimePosition.frame = ctx->project_time_in_samples;
            else if (ctx->state & V3_PROCESS_CTX_CONT_TIME_VALID)
                fTimePosition.frame = ctx->continuous_time_in_samples;

            if (ctx->state & V3_PROCESS_CTX_TEMPO_VALID)
            {
                fTimePosition.bbt.beatsPerMinute = ctx->bpm;
                fTimePosition.bpmValid = ctx->bpm > 0.0;
            }
            else
                fTimePosition.bbt.beatsPerMinute = 120.0;

            static constexpr const uint32_t kBarBeatTickFlags = V3_PROCESS_CTX_PROJECT_TIME_VALID|V3_PROCESS_CTX_TIME_SIG_VALID;

            if ((ctx->state & kBarBeatTickFlags) != kBarBeatTickFlags
                || ! fillBarBeatTickFromQuarters(fTimePosition.bbt, ctx->project_time_quarters,
                                                 ctx->time_sig_numerator, ctx->time_sig_denom))
            {
                fTimePosition.bbt.valid       = false;
                fTimePosition.bbt.bar         = 1;
                fTimePosition.bbt.beat        = 1;
                fTimePosition.bbt.tick        = 0.0;
                fTimePosition.bbt.beatsPerBar = 4.0f;
                fTimePosition.bbt.beatType    = 4.0f;
            }

            fTimePosition.bbt.barStartTick = fTimePosition.bbt.ticksPerBeat*
                                             fTimePosition.bbt.beatsPerBar*
                                             (fTimePosition.bbt.bar-1);

            fPlugin.setTimePosition(fTimePosition);
        }
       #endif

       #if DAF_PLUGIN_WANT_PROGRAMS
        // Program selection precedes ordinary parameter edits for this block.
        // loadProgram is a realtime-capable plugin API; controller callbacks
        // and host restart notifications must not run from this path.
        // A program that the controller has loaded already is loaded here all
        // the same: the blocks since then may have set parameters that it
        // comes after.
        if (v3_param_changes** const changes = data->input_params)
        {
            for (int32_t i=0, count=v3_cpp_obj(changes)->get_param_count(changes); i<count; ++i)
            {
                v3_param_value_queue** const queue = v3_cpp_obj(changes)->get_param_data(changes, i);
                if (queue == nullptr || v3_cpp_obj(queue)->get_param_id(queue) != kVst3InternalParameterProgram)
                    continue;
                const int32_t points = v3_cpp_obj(queue)->get_point_count(queue);
                int32_t offset;
                double normalized;
                if (points <= 0 || v3_cpp_obj(queue)->get_point(queue, points - 1, &offset, &normalized) != V3_OK
                    || !d_isFinite(normalized) || normalized < 0.0 || normalized > 1.0)
                    continue;
                const uint32_t program = d_roundToIntPositive(normalized * fProgramCountMinusOne);
                fPlugin.loadProgram(program);
                noteProgramChange(static_cast<int32_t>(program + 1));
                fCurrentProgram.store(program, std::memory_order_relaxed);
                fCachedParameterValues[kVst3InternalParameterProgram] = static_cast<float>(program);
               #if DAF_PLUGIN_HAS_UI
                fParameterValueChangesForUI[kVst3InternalParameterProgram] = true;
               #endif
                for (uint32_t p=0; p<fParameterCount; ++p)
                {
                    if (fPlugin.isParameterOutputOrTrigger(p)) continue;
                    fCachedParameterValues[kVst3InternalParameterBaseCount + p] = fPlugin.getParameterValue(p);
                   #if DAF_PLUGIN_HAS_UI
                    fParameterValueChangesForUI[kVst3InternalParameterBaseCount + p] = true;
                   #endif
                }
            }
        }
       #endif

        if (data->nframes <= 0)
        {
            // A zero-frame call may flush parameter changes without audio
            // buffers. Consume each queue's final value before returning.
            if (v3_param_changes** const changes = data->input_params)
            {
                for (int32_t i=0, count=v3_cpp_obj(changes)->get_param_count(changes); i<count; ++i)
                {
                    v3_param_value_queue** const queue = v3_cpp_obj(changes)->get_param_data(changes, i);
                    if (queue == nullptr) continue;
                    const v3_param_id id = v3_cpp_obj(queue)->get_param_id(queue);
                   #if DAF_VST3_HAS_INTERNAL_PARAMETERS
                    if (id < kVst3InternalParameterCount) continue;
                   #endif
                    if (id >= fVst3ParameterCount) continue;
                    const int32_t points = v3_cpp_obj(queue)->get_point_count(queue);
                    int32_t offset;
                    double normalized;
                    if (points <= 0 || v3_cpp_obj(queue)->get_point(queue, points - 1, &offset, &normalized) != V3_OK)
                        continue;
                    if (!d_isFinite(normalized) || normalized < 0.0 || normalized > 1.0) continue;
                    _setNormalizedPluginParameterValue(id - kVst3InternalParameterCount, normalized);
                }
            }
            updateParametersFromProcessing(data->output_params, 0);
            return V3_OK;
        }

        const float* inputs[DAF_PLUGIN_NUM_INPUTS != 0 ? DAF_PLUGIN_NUM_INPUTS : 1];
        /* */ float* outputs[DAF_PLUGIN_NUM_OUTPUTS != 0 ? DAF_PLUGIN_NUM_OUTPUTS : 1];

        std::memset(fDummyAudioBuffer, 0, sizeof(float)*data->nframes);
        std::memset(fDummyOutputBuffer, 0, sizeof(float)*data->nframes);

        {
            int32_t i = 0;
           #if DAF_PLUGIN_NUM_INPUTS > 0
            if (data->inputs != nullptr)
            {
                for (int32_t b = 0; b < data->num_input_buses; ++b) {
                    for (int32_t j = 0; j < data->inputs[b].num_channels; ++j)
                    {
                        DAF_SAFE_ASSERT_INT_BREAK(i < DAF_PLUGIN_NUM_INPUTS, i);
                        if (!fEnabledInputs[i] && i < DAF_PLUGIN_NUM_INPUTS) {
                            inputs[i++] = fDummyAudioBuffer;
                            continue;
                        }

                        inputs[i++] = data->inputs[b].channel_buffers_32[j];
                    }
                }
            }
           #endif
            for (; i < std::max(1, DAF_PLUGIN_NUM_INPUTS); ++i)
                inputs[i] = fDummyAudioBuffer;
        }

        {
            int32_t i = 0;
           #if DAF_PLUGIN_NUM_OUTPUTS > 0
            if (data->outputs != nullptr)
            {
                for (int32_t b = 0; b < data->num_output_buses; ++b) {
                    for (int32_t j = 0; j < data->outputs[b].num_channels; ++j)
                    {
                        DAF_SAFE_ASSERT_INT_BREAK(i < DAF_PLUGIN_NUM_OUTPUTS, i);
                        if (!fEnabledOutputs[i] && i < DAF_PLUGIN_NUM_OUTPUTS) {
                            outputs[i++] = fDummyOutputBuffer;
                            continue;
                        }

                        outputs[i++] = data->outputs[b].channel_buffers_32[j];
                    }
                }
            }
           #endif
            for (; i < std::max(1, DAF_PLUGIN_NUM_OUTPUTS); ++i)
                outputs[i] = fDummyOutputBuffer;
        }

       #if DAF_PLUGIN_WANT_MIDI_OUTPUT
        fHostEventOutputHandle = data->output_events;
       #endif

      #if DAF_PLUGIN_WANT_MIDI_INPUT
        bool canAppendMoreEvents = true;
        inputEventList.init();

       #if DAF_PLUGIN_HAS_UI
        while (fNotesRingBuffer.isDataAvailableForReading())
        {
            uint8_t midiData[3];
            if (! fNotesRingBuffer.readCustomData(midiData, 3))
                break;

            if (inputEventList.appendFromUI(midiData))
            {
                canAppendMoreEvents = false;
                break;
            }
        }
       #endif

        if (canAppendMoreEvents)
        {
            if (v3_event_list** const eventptr = data->input_events)
            {
                v3_event event;
                for (uint32_t i = 0, count = v3_cpp_obj(eventptr)->get_event_count(eventptr); i < count; ++i)
                {
                    if (v3_cpp_obj(eventptr)->get_event(eventptr, i, &event) != V3_OK)
                        break;

                    if (inputEventList.appendEvent(event))
                    {
                        canAppendMoreEvents = false;
                        break;
                    }
                }
            }
        }
      #endif

        if (v3_param_changes** const inparamsptr = data->input_params)
        {
            int32_t offset;
            double normalized;

            for (int32_t i = 0, count = v3_cpp_obj(inparamsptr)->get_param_count(inparamsptr); i < count; ++i)
            {
                v3_param_value_queue** const queue = v3_cpp_obj(inparamsptr)->get_param_data(inparamsptr, i);
                if (queue == nullptr)
                    continue;

                // an unknown ID (the validator sends kNoParamId) only skips its own queue, not the rest
                const v3_param_id rindex = v3_cpp_obj(queue)->get_param_id(queue);
                if (rindex >= fVst3ParameterCount)
                    continue;

               #if DAF_VST3_HAS_INTERNAL_PARAMETERS
                if (rindex < kVst3InternalParameterCount)
                {
                   #if DAF_PLUGIN_WANT_MIDI_INPUT
                    // if there are any MIDI CC events as parameter changes, handle them here
                    if (canAppendMoreEvents && rindex >= kVst3InternalParameterMidiCC_start && rindex < kVst3InternalParameterCount)
                    {
                        for (int32_t j = 0, pcount = v3_cpp_obj(queue)->get_point_count(queue); j < pcount; ++j)
                        {
                            if (v3_cpp_obj(queue)->get_point(queue, j, &offset, &normalized) != V3_OK)
                                break;

                            // appendCC converts the value to an integer before clamping it, so it must be in range
                            if (! d_isFinite(normalized) || normalized < 0.0 || normalized > 1.0)
                                continue;

                            if (inputEventList.appendCC(offset, rindex, normalized))
                            {
                                canAppendMoreEvents = false;
                                break;
                            }
                        }
                    }
                   #endif
                    continue;
                }
               #endif

                if (v3_cpp_obj(queue)->get_point_count(queue) <= 0)
                    continue;

                // Some ports require the final block value before processing,
                // independent of the queue's sample offset (JUCE semantics).
                const int32_t point = DAF_PLUGIN_VST3_LAST_PARAMETER_POINT
                                    ? v3_cpp_obj(queue)->get_point_count(queue) - 1 : 0;
                // a queue whose point cannot be read only skips itself, as an unknown ID does
                if (v3_cpp_obj(queue)->get_point(queue, point, &offset, &normalized) != V3_OK)
                    continue;

                if (!DAF_PLUGIN_VST3_LAST_PARAMETER_POINT && offset != 0)
                    continue;

                // a value that is not finite never reaches the plugin; finite ones out of range are clamped
                if (! d_isFinite(normalized))
                    continue;

                const uint32_t index = rindex - kVst3InternalParameterCount;
                _setNormalizedPluginParameterValue(index, normalized);
            }
        }

       #if DAF_PLUGIN_VST3_RESET_ON_OFFLINE_START
        // A host may start a new bounce without cycling setActive. Wait for
        // audio so a parameter flush cannot consume the reset. Realtime and
        // prefetch resumes keep their tails.
        if (fFirstAudioBlock)
        {
            fFirstAudioBlock = false;
            if (data->process_mode == V3_OFFLINE)
                fPlugin.reset();
        }
       #endif

       #if DAF_PLUGIN_WANT_MIDI_INPUT
        const uint32_t midiEventCount = inputEventList.convert(fMidiEvents);
        fPlugin.run(inputs, outputs, data->nframes, fMidiEvents, midiEventCount);
       #else
        fPlugin.run(inputs, outputs, data->nframes);
       #endif

       #if DAF_PLUGIN_WANT_MIDI_OUTPUT
        fHostEventOutputHandle = nullptr;
       #endif

       #if !DAF_PLUGIN_VST3_LAST_PARAMETER_POINT
        // if there are any parameter changes after frame 0, set them here
        if (v3_param_changes** const inparamsptr = data->input_params)
        {
            int32_t offset;
            double normalized;

            for (int32_t i = 0, count = v3_cpp_obj(inparamsptr)->get_param_count(inparamsptr); i < count; ++i)
            {
                v3_param_value_queue** const queue = v3_cpp_obj(inparamsptr)->get_param_data(inparamsptr, i);
                if (queue == nullptr)
                    continue;

                // an unknown ID (the validator sends kNoParamId) only skips its own queue, not the rest
                const v3_param_id rindex = v3_cpp_obj(queue)->get_param_id(queue);
                if (rindex >= fVst3ParameterCount)
                    continue;

               #if DAF_VST3_HAS_INTERNAL_PARAMETERS
                if (rindex < kVst3InternalParameterCount)
                    continue;
               #endif

                const int32_t pcount = v3_cpp_obj(queue)->get_point_count(queue);

                if (pcount <= 0)
                    continue;

                if (v3_cpp_obj(queue)->get_point(queue, pcount - 1, &offset, &normalized) != V3_OK)
                    continue;

                if (offset == 0 || ! d_isFinite(normalized))
                    continue;

                const uint32_t index = rindex - kVst3InternalParameterCount;
                _setNormalizedPluginParameterValue(index, normalized);
            }
        }

       #endif
        updateParametersFromProcessing(data->output_params, data->nframes - 1);
        return V3_OK;
    }

    // v3_audio_processor::get_tail_samples: 0 is "no tail", UINT32_MAX (kInfiniteTail in
    // the VST3 SDK) is "never ends", which is exactly Plugin::kTailInfinite.
    uint32_t getTailSamples() const noexcept
    {
       #if DAF_PLUGIN_WANT_TAIL
        return fPlugin.getTail();
       #else
        return 0;
       #endif
    }

    // ----------------------------------------------------------------------------------------------------------------
    // v3_edit_controller interface calls

    int32_t getParameterCount() const noexcept
    {
        return fVst3ParameterCount;
    }

    v3_result getParameterInfo(const int32_t rindex, v3_param_info* const info) const noexcept
    {
        std::memset(info, 0, sizeof(v3_param_info));
        DAF_SAFE_ASSERT_RETURN(rindex >= 0, V3_INVALID_ARG);

        // TODO hash the parameter symbol
        info->param_id = rindex;

      #if DAF_VST3_USES_SEPARATE_CONTROLLER || DAF_PLUGIN_WANT_LATENCY || DAF_PLUGIN_WANT_PROGRAMS
        switch (rindex)
        {
       #if DAF_VST3_USES_SEPARATE_CONTROLLER
        case kVst3InternalParameterBufferSize:
            info->flags = V3_PARAM_READ_ONLY | V3_PARAM_IS_HIDDEN;
            info->step_count = DAF_VST3_MAX_BUFFER_SIZE - 1;
            strncpy_utf16(info->title, "Buffer Size", 128);
            strncpy_utf16(info->short_title, "Buffer Size", 128);
            strncpy_utf16(info->units, "frames", 128);
            return V3_OK;
        case kVst3InternalParameterSampleRate:
            info->flags = V3_PARAM_READ_ONLY | V3_PARAM_IS_HIDDEN;
            strncpy_utf16(info->title, "Sample Rate", 128);
            strncpy_utf16(info->short_title, "Sample Rate", 128);
            strncpy_utf16(info->units, "frames", 128);
            return V3_OK;
       #endif
       #if DAF_PLUGIN_WANT_LATENCY
        case kVst3InternalParameterLatency:
            info->flags = V3_PARAM_READ_ONLY | V3_PARAM_IS_HIDDEN;
            strncpy_utf16(info->title, "Latency", 128);
            strncpy_utf16(info->short_title, "Latency", 128);
            strncpy_utf16(info->units, "frames", 128);
            return V3_OK;
       #endif
       #if DAF_PLUGIN_WANT_PROGRAMS
        case kVst3InternalParameterProgram:
            info->flags = V3_PARAM_CAN_AUTOMATE | V3_PARAM_IS_LIST | V3_PARAM_PROGRAM_CHANGE | V3_PARAM_IS_HIDDEN;
            info->step_count = fProgramCountMinusOne;
            strncpy_utf16(info->title, "Current Program", 128);
            strncpy_utf16(info->short_title, "Program", 128);
            return V3_OK;
       #endif
        }
      #endif

       #if DAF_PLUGIN_WANT_MIDI_INPUT
        if (rindex < kVst3InternalParameterCount)
        {
            const uint32_t index = static_cast<uint32_t>(rindex - kVst3InternalParameterMidiCC_start);
            info->flags = V3_PARAM_CAN_AUTOMATE | V3_PARAM_IS_HIDDEN;
            info->step_count = 127;
            char ccstr[24];
            snprintf(ccstr, sizeof(ccstr), "MIDI Ch. %d CC %d", static_cast<uint8_t>(index / 130) + 1, index % 130);
            strncpy_utf16(info->title, ccstr, 128);
            snprintf(ccstr, sizeof(ccstr), "Ch.%d CC%d", index / 130 + 1, index % 130);
            strncpy_utf16(info->short_title, ccstr+5, 128);
            return V3_OK;
        }
       #endif

        const uint32_t index = static_cast<uint32_t>(rindex - kVst3InternalParameterCount);
        DAF_SAFE_ASSERT_UINT_RETURN(index < fParameterCount, index, V3_INVALID_ARG);

        // set up flags
        int32_t flags = 0;

        const ParameterEnumerationValues& enumValues(fPlugin.getParameterEnumValues(index));
        const ParameterRanges& ranges(fPlugin.getParameterRanges(index));
        const uint32_t hints = fPlugin.getParameterHints(index);

        switch (fPlugin.getParameterDesignation(index))
        {
        case kParameterDesignationNull:
            break;
        case kParameterDesignationBypass:
            flags |= V3_PARAM_IS_BYPASS;
            break;
        case kParameterDesignationReset:
            info->flags = V3_PARAM_READ_ONLY | V3_PARAM_IS_HIDDEN;
            info->step_count = 1;
            strncpy_utf16(info->title, "Reset", 128);
            strncpy_utf16(info->short_title, "Reset", 128);
            return V3_OK;
        }

        if (hints & kParameterIsOutput)
            flags |= V3_PARAM_READ_ONLY;
        else if (hints & kParameterIsAutomatable)
            flags |= V3_PARAM_CAN_AUTOMATE;

        if (hints & kParameterIsHidden)
            flags |= V3_PARAM_IS_HIDDEN;

        // set up step_count
        int32_t step_count = 0;

        if (hints & kParameterIsBoolean)
            step_count = 1;
        else if (hints & kParameterIsInteger)
            step_count = ranges.max - ranges.min;

        if (enumValues.count >= 2 && enumValues.restrictedMode)
        {
            flags |= V3_PARAM_IS_LIST;
            step_count = enumValues.count - 1;
        }

        info->flags = flags;
        info->step_count = step_count;
        info->default_normalised_value = ranges.getNormalizedValue(ranges.def);
        // int32_t unit_id;
        strncpy_utf16(info->title,       fPlugin.getParameterName(index), 128);
        strncpy_utf16(info->short_title, fPlugin.getParameterShortName(index), 128);
        // Hosts append `units` to the value text. Custom text carries its own
        // unit ("689 ms"), so report none for it rather than show "689 ms ms".
        strncpy_utf16(info->units, fPlugin.hasCustomParameterText(index) ? "" : fPlugin.getParameterUnit(index).buffer(), 128);
        return V3_OK;
    }

    v3_result getParameterStringForValue(const v3_param_id rindex, const double normalized, v3_str_128 output)
    {
        DAF_SAFE_ASSERT_RETURN(normalized >= 0.0 && normalized <= 1.0, V3_INVALID_ARG);

      #if DAF_VST3_USES_SEPARATE_CONTROLLER || DAF_PLUGIN_WANT_LATENCY || DAF_PLUGIN_WANT_PROGRAMS
        switch (rindex)
        {
       #if DAF_VST3_USES_SEPARATE_CONTROLLER
        case kVst3InternalParameterBufferSize:
            snprintf_i32_utf16(output, d_roundToIntPositive(normalized * DAF_VST3_MAX_BUFFER_SIZE), 128);
            return V3_OK;
        case kVst3InternalParameterSampleRate:
            snprintf_i32_utf16(output, d_roundToIntPositive(normalized * DAF_VST3_MAX_SAMPLE_RATE), 128);
            return V3_OK;
       #endif
       #if DAF_PLUGIN_WANT_LATENCY
        case kVst3InternalParameterLatency:
            snprintf_i32_utf16(output, d_roundToIntPositive(normalized * DAF_VST3_MAX_LATENCY), 128);
            return V3_OK;
       #endif
       #if DAF_PLUGIN_WANT_PROGRAMS
        case kVst3InternalParameterProgram:
            const uint32_t program = d_roundToIntPositive(normalized * fProgramCountMinusOne);
            strncpy_utf16(output, fPlugin.getProgramName(program), 128);
            return V3_OK;
       #endif
        }
      #endif

       #if DAF_PLUGIN_WANT_MIDI_INPUT
        if (rindex < kVst3InternalParameterCount)
        {
            snprintf_i32_utf16(output, d_roundToIntPositive(normalized * 127), 128);
            return V3_OK;
        }
       #endif

        const uint32_t index = static_cast<uint32_t>(rindex - kVst3InternalParameterCount);
        DAF_SAFE_ASSERT_UINT_RETURN(index < fParameterCount, index, V3_INVALID_ARG);

        const ParameterEnumerationValues& enumValues(fPlugin.getParameterEnumValues(index));
        const ParameterRanges& ranges(fPlugin.getParameterRanges(index));
        const uint32_t hints = fPlugin.getParameterHints(index);
        float value = ranges.getUnnormalizedValue(normalized);

        if (fPlugin.hasCustomParameterText(index))
        {
            char text[128];
            if (!fPlugin.getParameterValueText(index, value, text, sizeof(text)))
                return V3_INVALID_ARG;
            strncpy_utf16(output, text, 128);
            return V3_OK;
        }

        if (hints & kParameterIsBoolean)
        {
            const float midRange = ranges.min + (ranges.max - ranges.min) * 0.5f;
            value = value > midRange ? ranges.max : ranges.min;
        }
        else if (hints & kParameterIsInteger)
        {
            value = std::round(value);
        }

        for (uint32_t i=0; i < enumValues.count; ++i)
        {
            if (d_isEqual(enumValues.values[i].value, value))
            {
                strncpy_utf16(output, enumValues.values[i].label, 128);
                return V3_OK;
            }
        }

        if (hints & kParameterIsInteger)
        {
            snprintf_i32_utf16(output, value, 128);
        }
        else
        {
            char text[128];
            snprintf_param_value(text, value, ranges.min, ranges.max, sizeof(text));
            strncpy_utf16(output, text, 128);
        }

        return V3_OK;
    }

    v3_result getParameterValueForString(const v3_param_id rindex, int16_t* const input, double* const output)
    {
      #if DAF_VST3_USES_SEPARATE_CONTROLLER || DAF_PLUGIN_WANT_LATENCY || DAF_PLUGIN_WANT_PROGRAMS
        switch (rindex)
        {
       #if DAF_VST3_USES_SEPARATE_CONTROLLER
        case kVst3InternalParameterBufferSize:
            *output = static_cast<double>(std::atoi(ScopedUTF8String(input))) / DAF_VST3_MAX_BUFFER_SIZE;
            return V3_OK;
        case kVst3InternalParameterSampleRate:
            *output = std::atof(ScopedUTF8String(input)) / DAF_VST3_MAX_SAMPLE_RATE;
            return V3_OK;
       #endif
       #if DAF_PLUGIN_WANT_LATENCY
        case kVst3InternalParameterLatency:
            *output = std::atof(ScopedUTF8String(input)) / DAF_VST3_MAX_LATENCY;
            return V3_OK;
       #endif
       #if DAF_PLUGIN_WANT_PROGRAMS
        case kVst3InternalParameterProgram:
            for (uint32_t i=0, count=fPlugin.getProgramCount(); i < count; ++i)
            {
                if (strcmp_utf16(input, fPlugin.getProgramName(i)))
                {
                    *output = static_cast<double>(i) / static_cast<double>(fProgramCountMinusOne);
                    return V3_OK;
                }
            }
            return V3_INVALID_ARG;
       #endif
        }
      #endif

       #if DAF_PLUGIN_WANT_MIDI_INPUT
        if (rindex < kVst3InternalParameterCount)
        {
            // TODO find CC/channel based on name
            return V3_NOT_IMPLEMENTED;
        }
       #endif

        const uint32_t index = static_cast<uint32_t>(rindex - kVst3InternalParameterCount);
        DAF_SAFE_ASSERT_UINT_RETURN(index < fParameterCount, index, V3_INVALID_ARG);

        const ParameterEnumerationValues& enumValues(fPlugin.getParameterEnumValues(index));
        const ParameterRanges& ranges(fPlugin.getParameterRanges(index));

        const ScopedUTF8String input8(input);
        if (fPlugin.hasCustomParameterText(index))
        {
            float value;
            if (!fPlugin.getParameterValueFromText(index, input8, value))
                return V3_INVALID_ARG;
            *output = ranges.getNormalizedValue(static_cast<double>(value));
            return V3_OK;
        }

        // Parse and normalise in double. Doing it in float rounds twice (the
        // parsed value, then the division by the range) and can land one ulp
        // away from the plain value the text names once the host hands the
        // normalised value back: "1.13125" s typed into DuskVerb 2 reached the
        // DSP one ulp high, -76 dB against the same text in the JUCE build,
        // while the same value set as a normalised number was bit-identical.
        double value;
        if (! parse_param_value(input8, enumValues, ranges, fPlugin.isParameterInteger(index), value))
            return V3_INVALID_ARG;

        *output = ranges.getNormalizedValue(value);
        return V3_OK;
    }

    double normalizedParameterToPlain(const v3_param_id rindex, const double normalized)
    {
        DAF_SAFE_ASSERT_RETURN(normalized >= 0.0 && normalized <= 1.0, 0.0);

      #if DAF_VST3_USES_SEPARATE_CONTROLLER || DAF_PLUGIN_WANT_LATENCY || DAF_PLUGIN_WANT_PROGRAMS
        switch (rindex)
        {
       #if DAF_VST3_USES_SEPARATE_CONTROLLER
        case kVst3InternalParameterBufferSize:
            return std::round(normalized * DAF_VST3_MAX_BUFFER_SIZE);
        case kVst3InternalParameterSampleRate:
            return normalized * DAF_VST3_MAX_SAMPLE_RATE;
       #endif
       #if DAF_PLUGIN_WANT_LATENCY
        case kVst3InternalParameterLatency:
            return normalized * DAF_VST3_MAX_LATENCY;
       #endif
       #if DAF_PLUGIN_WANT_PROGRAMS
        case kVst3InternalParameterProgram:
            return std::round(normalized * fProgramCountMinusOne);
       #endif
        }
      #endif

       #if DAF_PLUGIN_WANT_MIDI_INPUT
        if (rindex < kVst3InternalParameterCount)
            return std::round(normalized * 127);
       #endif

        const uint32_t index = static_cast<uint32_t>(rindex - kVst3InternalParameterCount);
        DAF_SAFE_ASSERT_UINT2_RETURN(index < fParameterCount, index, fParameterCount, 0.0);

        const ParameterRanges& ranges(fPlugin.getParameterRanges(index));
        const uint32_t hints = fPlugin.getParameterHints(index);
        float value = ranges.getUnnormalizedValue(normalized);

        if (hints & kParameterIsBoolean)
        {
            const float midRange = ranges.min + (ranges.max - ranges.min) / 2.0f;
            value = value > midRange ? ranges.max : ranges.min;
        }
        else if (hints & kParameterIsInteger)
        {
            value = std::round(value);
        }

        return value;
    }

    double plainParameterToNormalized(const v3_param_id rindex, const double plain)
    {
      #if DAF_VST3_USES_SEPARATE_CONTROLLER || DAF_PLUGIN_WANT_LATENCY || DAF_PLUGIN_WANT_PROGRAMS
        switch (rindex)
        {
       #if DAF_VST3_USES_SEPARATE_CONTROLLER
        case kVst3InternalParameterBufferSize:
            return std::max<double>(0.0, std::min<double>(1.0, plain / DAF_VST3_MAX_BUFFER_SIZE));
        case kVst3InternalParameterSampleRate:
            return std::max<double>(0.0, std::min<double>(1.0, plain / DAF_VST3_MAX_SAMPLE_RATE));
       #endif
       #if DAF_PLUGIN_WANT_LATENCY
        case kVst3InternalParameterLatency:
            return std::max<double>(0.0, std::min<double>(1.0, plain / DAF_VST3_MAX_LATENCY));
       #endif
       #if DAF_PLUGIN_WANT_PROGRAMS
        case kVst3InternalParameterProgram:
            return std::max<double>(0.0, std::min<double>(1.0, plain / fProgramCountMinusOne));
       #endif
        }
      #endif

       #if DAF_PLUGIN_WANT_MIDI_INPUT
        if (rindex < kVst3InternalParameterCount)
            return std::max<double>(0.0, std::min<double>(1.0, plain / 127));
       #endif

        const uint32_t index = static_cast<uint32_t>(rindex - kVst3InternalParameterCount);
        DAF_SAFE_ASSERT_UINT2_RETURN(index < fParameterCount, index, fParameterCount, 0.0);

        return _getNormalizedParameterValue(index, plain);
    }

    double getParameterNormalized(const v3_param_id rindex)
    {
       #if DAF_PLUGIN_WANT_MIDI_INPUT
        // TODO something to do here?
        if (
           #if !DAF_VST3_PURE_MIDI_INTERNAL_PARAMETERS
            rindex >= kVst3InternalParameterMidiCC_start &&
           #endif
            rindex < kVst3InternalParameterCount)
            return 0.0;
       #endif

      #if DAF_VST3_USES_SEPARATE_CONTROLLER || DAF_PLUGIN_WANT_LATENCY || DAF_PLUGIN_WANT_PROGRAMS
        switch (rindex)
        {
       #if DAF_VST3_USES_SEPARATE_CONTROLLER
        case kVst3InternalParameterBufferSize:
        case kVst3InternalParameterSampleRate:
       #endif
       #if DAF_PLUGIN_WANT_LATENCY
        case kVst3InternalParameterLatency:
       #endif
       #if DAF_PLUGIN_WANT_PROGRAMS
        case kVst3InternalParameterProgram:
       #endif
            return plainParameterToNormalized(rindex, fCachedParameterValues[rindex]);
        }
      #endif

        const uint32_t index = static_cast<uint32_t>(rindex - kVst3InternalParameterCount);
        DAF_SAFE_ASSERT_UINT2_RETURN(index < fParameterCount, index, fParameterCount, 0.0);

       #if !DAF_VST3_USES_SEPARATE_CONTROLLER
        settleValuesBetweenBlocks();
       #endif
        return _getNormalizedParameterValue(index, fCachedParameterValues[kVst3InternalParameterBaseCount + index]);
    }

    v3_result setParameterNormalized(const v3_param_id rindex, const double normalized)
    {
        // d_isFinite first: under -ffast-math the range check alone cannot be relied on to refuse a NaN
        DAF_SAFE_ASSERT_RETURN(d_isFinite(normalized) && normalized >= 0.0 && normalized <= 1.0, V3_INVALID_ARG);

       #if DAF_PLUGIN_WANT_MIDI_INPUT
        // TODO something to do here?
        if (
           #if !DAF_VST3_PURE_MIDI_INTERNAL_PARAMETERS
            rindex >= kVst3InternalParameterMidiCC_start &&
           #endif
            rindex < kVst3InternalParameterCount)
            return V3_INVALID_ARG;
       #endif

       #if DAF_VST3_USES_SEPARATE_CONTROLLER || DAF_PLUGIN_WANT_LATENCY || DAF_PLUGIN_WANT_PROGRAMS
        if (rindex < kVst3InternalParameterBaseCount)
        {
            fCachedParameterValues[rindex] = normalizedParameterToPlain(rindex, normalized);
            int flags = 0;

            switch (rindex)
            {
           #if DAF_VST3_USES_SEPARATE_CONTROLLER
            case kVst3InternalParameterBufferSize:
                fPlugin.setBufferSize(fCachedParameterValues[rindex], true);
                break;
            case kVst3InternalParameterSampleRate:
                fPlugin.setSampleRate(fCachedParameterValues[rindex], true);
                break;
           #endif
           #if DAF_PLUGIN_WANT_LATENCY
            case kVst3InternalParameterLatency:
                flags = V3_RESTART_LATENCY_CHANGED;
                break;
           #endif
           #if DAF_PLUGIN_WANT_PROGRAMS
            case kVst3InternalParameterProgram:
            {
                flags = V3_RESTART_PARAM_VALUES_CHANGED;
                const uint32_t program = d_roundToIntPositive(normalized * fProgramCountMinusOne);

                // a program that process() has loaded for this same change stays as it is by now: loading it again
                // would undo the automation that came with it or since
                if (noteProgramChange(-static_cast<int32_t>(program + 1)))
                {
                    fCurrentProgram = program;
                    fPlugin.loadProgram(program);
                }

                for (uint32_t i=0; i<fParameterCount; ++i)
                {
                    if (fPlugin.isParameterOutputOrTrigger(i))
                        continue;
                    fCachedParameterValues[kVst3InternalParameterBaseCount + i] = fPlugin.getParameterValue(i);
                }

                noteValuesTaken();

               #if DAF_PLUGIN_HAS_UI
                fParameterValueChangesForUI[kVst3InternalParameterProgram] = true;
               #endif
                break;
            }
           #endif
            }

            if (fComponentHandler != nullptr && flags != 0)
                v3_cpp_obj(fComponentHandler)->restart_component(fComponentHandler, flags);

            return V3_OK;
        }
       #endif

        DAF_SAFE_ASSERT_UINT2_RETURN(rindex >= kVst3InternalParameterCount, rindex, kVst3InternalParameterCount, V3_INVALID_ARG);

        const uint32_t index = static_cast<uint32_t>(rindex - kVst3InternalParameterCount);
        DAF_SAFE_ASSERT_UINT2_RETURN(index < fParameterCount, index, fParameterCount, V3_INVALID_ARG);

       #if DAF_VST3_USES_SEPARATE_CONTROLLER
        if (fIsComponent) {
            DAF_SAFE_ASSERT_RETURN(!fPlugin.isParameterOutputOrTrigger(index), V3_INVALID_ARG);
        }

        _setNormalizedPluginParameterValue(index, normalized);
       #else
        // Values that wait to be taken again are taken first: the first block would do it in the middle of this change.
        settleValuesBetweenBlocks();
        const uint32_t blocksBefore = fBlockCount;

        // The host gives the same change to process() too, but with no audio running that can be long after it reads
        // the value back, saves the state or closes the project, so the plugin takes it here.
        // Otherwise these calls only show what process() has had or will have with the next block, and an earlier value
        // among them must not come back, so they stay out.
        if (! isControllerBehindProcess() && ! fPlugin.isParameterOutputOrTrigger(index))
        {
            _setNormalizedPluginParameterValue(index, normalized);

            // The first block may have begun meanwhile and set this parameter too, and the last one be over again. The
            // plugin and the cache can then have ended up with one value each, for good, so the next block brings them
            // together. With no blocks running any more, that is done now, and if they stop before the next one, when the
            // host or the editor asks for the values.
            std::atomic_thread_fence(std::memory_order_seq_cst);
            if (fBlockCount != blocksBefore)
            {
                leaveParameterUnsettled(index);
                settleValuesBetweenBlocks();
            }
        }
       #endif

        return V3_OK;
    }

    v3_result setComponentHandler(v3_component_handler** const handler) noexcept
    {
        fComponentHandler = handler;
        return V3_OK;
    }

    static uint32_t timeInMs() noexcept
    {
        return static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    }

    // Whether what was noted at this time is less than a second old. Another thread can be noting it anew right now, so
    // the clock is read last: read first, it could be behind the note, which would then look very old.
    static bool isRecent(const std::atomic<uint32_t>& timeNoted) noexcept
    {
        const uint32_t then = timeNoted;
        return timeInMs() - then < 1000;
    }

    // To be called when the plugin's values were taken into the cache outside of process(). A block may have set one of
    // them between its reading and its writing, and the cache would then keep the older one, so they are all taken
    // again: by the next block, right away with no blocks running, or if they stop before the next one, when the host or
    // the editor asks for them.
    void noteValuesTaken()
    {
       #if !DAF_VST3_USES_SEPARATE_CONTROLLER
        fUnsettledValues = true;
        std::atomic_thread_fence(std::memory_order_seq_cst);
        settleValuesBetweenBlocks();
       #endif
    }

   #if !DAF_VST3_USES_SEPARATE_CONTROLLER
    static constexpr const uint32_t kNoUnsettledParameter = UINT32_MAX;

    // First of all in process().
    void beginBlock()
    {
        fLastBlockTime = timeInMs();
        fBlocksRunning = true;
        ++fBlockCount;
        std::atomic_thread_fence(std::memory_order_seq_cst);

        settleValues();
    }

    // Gives the plugin the cache's value of a parameter left unsettled by setParameterNormalized(), then takes the
    // plugin's values into the cache once more after noteValuesTaken(). Not in the middle of a change that the
    // controller makes, which is in the cache before the plugin has it: only in a block, which keeps the controller's
    // changes out, or from the controller's own calls. The end of processing is neither.
    void settleValues()
    {
        const uint32_t index = fUnsettledParameter.exchange(kNoUnsettledParameter);
        if (index != kNoUnsettledParameter)
            fPlugin.setParameterValue(index, fCachedParameterValues[kVst3InternalParameterBaseCount + index]);

        if (! fUnsettledValues.exchange(false))
            return;

        for (uint32_t i=0; i<fParameterCount; ++i)
        {
            if (fPlugin.isParameterOutputOrTrigger(i))
                continue;

            const float value = fPlugin.getParameterValue(i);
            if (d_isEqual(static_cast<float>(fCachedParameterValues[kVst3InternalParameterBaseCount + i]), value))
                continue;

            fCachedParameterValues[kVst3InternalParameterBaseCount + i] = value;
           #if DAF_PLUGIN_HAS_UI
            fParameterValueChangesForUI[kVst3InternalParameterBaseCount + i] = true;
           #endif
        }
    }

    // Notes a parameter for settleValues(). One that still waits gives way: the cache takes the plugin's value for it.
    void leaveParameterUnsettled(const uint32_t index)
    {
        const uint32_t waiting = fUnsettledParameter.exchange(index);
        if (waiting != kNoUnsettledParameter && waiting != index)
            fUnsettledValues = true;
    }

    // For getState(), which saves the plugin's values and which some hosts call off their main thread. Only the waiting
    // parameter is settled there: taking all values into the cache could undo a change that the controller makes
    // meanwhile. A block or a change that comes in between has the cache first, so its value is given to the plugin too:
    // the older one must not be saved over it.
    // Not left to the next block even if there was one just now: the audio may have stopped without a word. Beside a
    // block the parameter also waits again.
    // Known limit: a program is in the plugin before it is in the cache. If a block loads one at the very moment that a
    // parameter is settled here, that parameter can keep its value from before the program.
    void settleParameterForSaving()
    {
        const uint32_t blocksBefore = fBlockCount;
        const bool besideBlocks = areBlocksRunning();
        const uint32_t index = fUnsettledParameter.exchange(kNoUnsettledParameter);
        if (index == kNoUnsettledParameter)
            return;

        const std::atomic<float>& cached(fCachedParameterValues[kVst3InternalParameterBaseCount + index]);
        float value;
        do {
            value = cached;
            fPlugin.setParameterValue(index, value);
            std::atomic_thread_fence(std::memory_order_seq_cst);
        } while (d_isNotEqual(static_cast<float>(cached), value));

        if (besideBlocks || fBlockCount != blocksBefore)
            leaveParameterUnsettled(index);
    }

    // The same from the controller's calls, with no blocks running: ahead of a change, and before the host or the editor
    // gets to see the values. The first block may begin meanwhile and set a parameter too, and then the next one does it
    // all again.
    void settleValuesBetweenBlocks()
    {
        const uint32_t blocksBefore = fBlockCount;
        if (areBlocksRunning())
            return;

        const uint32_t index = fUnsettledParameter;
        const bool values = fUnsettledValues;
        settleValues();

        std::atomic_thread_fence(std::memory_order_seq_cst);
        if (fBlockCount == blocksBefore)
            return;
        if (index != kNoUnsettledParameter)
            fUnsettledParameter = index;
        if (values)
            fUnsettledValues = true;
    }

    // Whether the host is calling process(), whatever the transport does. The audio may stop without a word to the
    // plugin, so only a recent block counts.
    bool areBlocksRunning() const noexcept
    {
        return fBlocksRunning && isRecent(fLastBlockTime);
    }

    // Whether the values that the edit controller is told now can be older than what process() has had.
    bool isControllerBehindProcess() const noexcept
    {
       #if DAF_PLUGIN_WANT_PROGRAMS
        // the last block may have had a program that the controller has not been told of yet: what it is told before
        // that is from before the program
        if (fProgramChangeNote > 0 && isRecent(fProgramChangeNoteTime))
            return true;
       #endif
        return areBlocksRunning();
    }
   #endif

   #if DAF_PLUGIN_WANT_PROGRAMS
    // Hosts hand a program change both to process() and to the edit controller, in either order. The side that has it
    // first leaves a note (the program's number from 1, negative from the controller), and the other takes it away.
    // Returns whether the change is new. The two sides hear of it together: a note left alone, by automation that the
    // host never showed the controller for one, is no longer good when the user picks that program later.
    // Known limit: a pick within a second of such automation looks the same as the host showing it, and to load the
    // program then would undo edits made since. The controller leaves it, and it loads when process() has it.
    bool noteProgramChange(const int32_t note) noexcept
    {
        if (fProgramChangeNote.exchange(0) == -note && isRecent(fProgramChangeNoteTime))
            return false;
        fProgramChangeNoteTime = timeInMs();
        fProgramChangeNote = note;
        return true;
    }

    void syncCurrentProgram()
    {
        fProgramChangeNote = 0;
        const int32_t program = fPlugin.getCurrentProgram();
        if (program < 0 || static_cast<uint32_t>(program) >= fPlugin.getProgramCount()) return;
        fCurrentProgram = static_cast<uint32_t>(program);
        fCachedParameterValues[kVst3InternalParameterProgram] = static_cast<float>(program);
       #if DAF_PLUGIN_HAS_UI
        fParameterValueChangesForUI[kVst3InternalParameterProgram] = true;
       #endif
    }
   #endif

#if DAF_PLUGIN_HAS_UI
    // ----------------------------------------------------------------------------------------------------------------
    // v3_connection_point interface calls

   #if DAF_VST3_USES_SEPARATE_CONTROLLER
    void comp2ctrl_connect(v3_connection_point** const other)
    {
        fConnectionFromCompToCtrl = other;

       #if DAF_PLUGIN_WANT_STATE
        fStateUpdatesPendingIdSent = false;
        fComponentStateUpdatesPending.reset();
       #endif
    }

    void comp2ctrl_disconnect()
    {
        fConnectionFromCompToCtrl = nullptr;

       #if DAF_PLUGIN_WANT_STATE
        fStateUpdatesPendingIdSent = false;
        fComponentStateUpdatesPending.reset();
       #endif
    }

    v3_result comp2ctrl_notify(v3_message** const message)
    {
        const char* const msgid = v3_cpp_obj(message)->get_message_id(message);
        DAF_SAFE_ASSERT_RETURN(msgid != nullptr, V3_INVALID_ARG);

        v3_attribute_list** const attrs = v3_cpp_obj(message)->get_attributes(message);
        DAF_SAFE_ASSERT_RETURN(attrs != nullptr, V3_INVALID_ARG);

       #if DAF_PLUGIN_WANT_MIDI_INPUT
        if (std::strcmp(msgid, "midi") == 0)
            return notify_midi(attrs);
       #endif

       #if DAF_PLUGIN_WANT_STATE
        if (std::strcmp(msgid, "state-set") == 0)
            return notify_state(attrs, ! fIsComponent);

        // component side: a main-thread tick forwarded by the edit controller, see ctrl2view_notify
        if (std::strcmp(msgid, "idle") == 0)
        {
            // from now on, a controller in this process only forwards the idle when there is something to do
            if (! fStateUpdatesPendingIdSent && fConnectionFromCompToCtrl != nullptr)
            {
                fStateUpdatesPendingIdSent = true;
                sendStateUpdatesPendingIdToController();
            }

            applyStateUpdates();
            return V3_OK;
        }

        // edit controller side: the ID of the component's flag, see Vst3StateUpdateFlags
        if (std::strcmp(msgid, "state-pending-id") == 0)
        {
            int64_t id = 0;
            const v3_result res = v3_cpp_obj(attrs)->get_int(attrs, "id", &id);
            DAF_SAFE_ASSERT_INT_RETURN(res == V3_OK, res, res);

            // stays empty for a component in another process, which then gets every idle
            fComponentStateUpdatesPending = Vst3StateUpdateFlags::find(id);
            return V3_OK;
        }

        // edit controller side: the component applied state updates from the plugin
        if (std::strcmp(msgid, "state-dirty") == 0)
        {
            markHostStateDirty();
            return V3_OK;
        }
       #endif

        d_stderr("comp2ctrl_notify received unknown msg '%s'", msgid);

        return V3_NOT_IMPLEMENTED;
    }
   #endif // DAF_VST3_USES_SEPARATE_CONTROLLER

    // ----------------------------------------------------------------------------------------------------------------

    void ctrl2view_connect(v3_connection_point** const other)
    {
        DAF_SAFE_ASSERT(fConnectedToUI == false);

        fConnectionFromCtrlToView = other;
        fConnectedToUI = false;
    }

    void ctrl2view_disconnect()
    {
        fConnectedToUI = false;
        fConnectionFromCtrlToView = nullptr;
    }

    v3_result ctrl2view_notify(v3_message** const message)
    {
        DAF_SAFE_ASSERT_RETURN(fConnectionFromCtrlToView != nullptr, V3_INTERNAL_ERR);

        const char* const msgid = v3_cpp_obj(message)->get_message_id(message);
        DAF_SAFE_ASSERT_RETURN(msgid != nullptr, V3_INVALID_ARG);

       #if !DAF_VST3_USES_SEPARATE_CONTROLLER
        settleValuesBetweenBlocks();
       #endif

        if (std::strcmp(msgid, "init") == 0)
        {
            fConnectedToUI = true;

           #if DAF_VST3_USES_SEPARATE_CONTROLLER
            fParameterValueChangesForUI[kVst3InternalParameterSampleRate] = false;
            sendParameterSetToUI(kVst3InternalParameterSampleRate,
                                 fCachedParameterValues[kVst3InternalParameterSampleRate]);
           #endif

           #if DAF_PLUGIN_WANT_PROGRAMS
            fParameterValueChangesForUI[kVst3InternalParameterProgram] = false;
            sendParameterSetToUI(kVst3InternalParameterProgram, fCurrentProgram);
           #endif

           #if DAF_PLUGIN_WANT_FULL_STATE
            // Update current state from plugin side
            for (StringMap::const_iterator cit=fStateMap.begin(), cite=fStateMap.end(); cit != cite; ++cit)
            {
                const String& key(cit->first);
                fStateMap[key] = fPlugin.getStateValue(key);
            }
           #endif

           #if DAF_PLUGIN_WANT_STATE
            // Set state
            for (StringMap::const_iterator cit=fStateMap.begin(), cite=fStateMap.end(); cit != cite; ++cit)
            {
                const String& key(cit->first);
                const String& value(cit->second);

                sendStateSetToUI(key, value);
            }
           #endif

            for (uint32_t i=0; i<fParameterCount; ++i)
            {
                fParameterValueChangesForUI[kVst3InternalParameterBaseCount + i] = false;
                sendParameterSetToUI(kVst3InternalParameterCount + i,
                                     fCachedParameterValues[kVst3InternalParameterBaseCount + i]);
            }

            sendReadyToUI();
            return V3_OK;
        }

        DAF_SAFE_ASSERT_RETURN(fConnectedToUI, V3_INTERNAL_ERR);

        v3_attribute_list** const attrs = v3_cpp_obj(message)->get_attributes(message);
        DAF_SAFE_ASSERT_RETURN(attrs != nullptr, V3_INVALID_ARG);

        if (std::strcmp(msgid, "idle") == 0)
        {
           #if DAF_PLUGIN_WANT_STATE
           #if DAF_VST3_USES_SEPARATE_CONTROLLER
            // state updates from the plugin are queued on the component, which has no main-thread tick of its own.
            // Pass it this one if it has updates pending, or if there is no telling (see Vst3StateUpdateFlags).
            if (fConnectionFromCompToCtrl != nullptr &&
                (fComponentStateUpdatesPending == nullptr || fComponentStateUpdatesPending->exchange(false)))
                v3_cpp_obj(fConnectionFromCompToCtrl)->notify(fConnectionFromCompToCtrl, message);
           #else
            applyStateUpdates();
           #endif
           #endif

           #if DAF_VST3_USES_SEPARATE_CONTROLLER
            if (fParameterValueChangesForUI[kVst3InternalParameterSampleRate].exchange(false))
            {
                sendParameterSetToUI(kVst3InternalParameterSampleRate,
                                     fCachedParameterValues[kVst3InternalParameterSampleRate]);
            }
           #endif

           #if DAF_PLUGIN_WANT_PROGRAMS
            if (fParameterValueChangesForUI[kVst3InternalParameterProgram].exchange(false))
            {
                sendParameterSetToUI(kVst3InternalParameterProgram, fCurrentProgram);
            }
           #endif

            for (uint32_t i=0; i<fParameterCount; ++i)
            {
                if (! fParameterValueChangesForUI[kVst3InternalParameterBaseCount + i].exchange(false))
                    continue;

                sendParameterSetToUI(kVst3InternalParameterCount + i,
                                     fCachedParameterValues[kVst3InternalParameterBaseCount + i]);
            }

            sendReadyToUI();
            return V3_OK;
        }

        if (std::strcmp(msgid, "close") == 0)
        {
            fConnectedToUI = false;
            return V3_OK;
        }

        if (std::strcmp(msgid, "parameter-edit") == 0)
        {
            DAF_SAFE_ASSERT_RETURN(fComponentHandler != nullptr, V3_INTERNAL_ERR);

            int64_t rindex;
            int64_t started;
            v3_result res;

            res = v3_cpp_obj(attrs)->get_int(attrs, "rindex", &rindex);
            DAF_SAFE_ASSERT_INT_RETURN(res == V3_OK, res, res);
            DAF_SAFE_ASSERT_INT2_RETURN(rindex >= kVst3InternalParameterCount,
                                            rindex, fParameterCount, V3_INTERNAL_ERR);
            DAF_SAFE_ASSERT_INT2_RETURN(rindex < kVst3InternalParameterCount + fParameterCount,
                                            rindex, fParameterCount, V3_INTERNAL_ERR);

            res = v3_cpp_obj(attrs)->get_int(attrs, "started", &started);
            DAF_SAFE_ASSERT_INT_RETURN(res == V3_OK, res, res);
            DAF_SAFE_ASSERT_INT_RETURN(started == 0 || started == 1, started, V3_INTERNAL_ERR);

            return started != 0 ? v3_cpp_obj(fComponentHandler)->begin_edit(fComponentHandler, rindex)
                                : v3_cpp_obj(fComponentHandler)->end_edit(fComponentHandler, rindex);
        }

        if (std::strcmp(msgid, "parameter-set") == 0)
        {
            DAF_SAFE_ASSERT_RETURN(fComponentHandler != nullptr, V3_INTERNAL_ERR);

            int64_t rindex;
            double value;
            v3_result res;

            res = v3_cpp_obj(attrs)->get_int(attrs, "rindex", &rindex);
            DAF_SAFE_ASSERT_INT_RETURN(res == V3_OK, res, res);
            DAF_SAFE_ASSERT_INT2_RETURN(rindex >= kVst3InternalParameterCount,
                                            rindex, fParameterCount, V3_INTERNAL_ERR);
            DAF_SAFE_ASSERT_INT2_RETURN(rindex < kVst3InternalParameterCount + fParameterCount,
                                            rindex, fParameterCount, V3_INTERNAL_ERR);

            res = v3_cpp_obj(attrs)->get_float(attrs, "value", &value);
            DAF_SAFE_ASSERT_INT_RETURN(res == V3_OK, res, res);

            const uint32_t index = rindex - kVst3InternalParameterCount;
            const double normalized = _getNormalizedParameterValue(index, value);

            fCachedParameterValues[kVst3InternalParameterBaseCount + index] = value;

            if (! fPlugin.isParameterOutputOrTrigger(index))
                fPlugin.setParameterValue(index, value);

            return v3_cpp_obj(fComponentHandler)->perform_edit(fComponentHandler, rindex, normalized);
        }

       #if DAF_PLUGIN_WANT_MIDI_INPUT
        if (std::strcmp(msgid, "midi") == 0)
        {
           #if DAF_VST3_USES_SEPARATE_CONTROLLER
            DAF_SAFE_ASSERT_RETURN(fConnectionFromCompToCtrl != nullptr, V3_INTERNAL_ERR);
            return v3_cpp_obj(fConnectionFromCompToCtrl)->notify(fConnectionFromCompToCtrl, message);
           #else
            return notify_midi(attrs);
           #endif
        }
       #endif

       #if DAF_PLUGIN_WANT_STATE
        if (std::strcmp(msgid, "state-set") == 0)
        {
            const v3_result res = notify_state(attrs);

           #if DAF_VST3_USES_SEPARATE_CONTROLLER
            if (res != V3_OK)
                return res;

            // notify component of the change
            DAF_SAFE_ASSERT_RETURN(fConnectionFromCompToCtrl != nullptr, V3_INTERNAL_ERR);
            return v3_cpp_obj(fConnectionFromCompToCtrl)->notify(fConnectionFromCompToCtrl, message);
           #else
            return res;
           #endif
        }
       #endif

        d_stderr("ctrl2view_notify received unknown msg '%s'", msgid);

        return V3_NOT_IMPLEMENTED;
    }

   #if DAF_PLUGIN_WANT_STATE
    void syncParameterSnapshot()
    {
       #if DAF_PLUGIN_WANT_PROGRAMS
        syncCurrentProgram();
       #endif
        bool changed = false;

        for (uint32_t i=0; i<fParameterCount; ++i)
        {
            if (fPlugin.isParameterOutputOrTrigger(i))
                continue;

            const float value = fPlugin.getParameterValue(i);
            fCachedParameterValues[kVst3InternalParameterBaseCount + i] = value;
           #if DAF_VST3_USES_SEPARATE_CONTROLLER
            if (fIsComponent)
            fParameterValuesChangedDuringProcessing[kVst3InternalParameterBaseCount + i] = true;
           #endif
            changed = true;

           #if DAF_PLUGIN_HAS_UI
            fParameterValueChangesForUI[kVst3InternalParameterBaseCount + i] = true;
           #endif
        }

        noteValuesTaken();

        if (changed && fComponentHandler != nullptr)
            v3_cpp_obj(fComponentHandler)->restart_component(fComponentHandler, V3_RESTART_PARAM_VALUES_CHANGED);
    }

    // fromComponent: on the edit controller, for a state update the plugin made, see applyStateUpdates
    v3_result notify_state(v3_attribute_list** const attrs, const bool fromComponent = false)
    {
        int64_t keyLength = -1;
        int64_t valueLength = -1;
        v3_result res;

        res = v3_cpp_obj(attrs)->get_int(attrs, "key:length", &keyLength);
        DAF_SAFE_ASSERT_INT_RETURN(res == V3_OK, res, res);
        DAF_SAFE_ASSERT_INT_RETURN(keyLength >= 0, keyLength, V3_INTERNAL_ERR);

        res = v3_cpp_obj(attrs)->get_int(attrs, "value:length", &valueLength);
        DAF_SAFE_ASSERT_INT_RETURN(res == V3_OK, res, res);
        DAF_SAFE_ASSERT_INT_RETURN(valueLength >= 0, valueLength, V3_INTERNAL_ERR);

        int16_t* const key16 = (int16_t*)std::malloc(sizeof(int16_t)*(keyLength + 1));
        DAF_SAFE_ASSERT_RETURN(key16 != nullptr, V3_NOMEM);

        int16_t* const value16 = (int16_t*)std::malloc(sizeof(int16_t)*(valueLength + 1));
        DAF_SAFE_ASSERT_RETURN(value16 != nullptr, V3_NOMEM);

        res = v3_cpp_obj(attrs)->get_string(attrs, "key", key16, sizeof(int16_t)*(keyLength+1));
        DAF_SAFE_ASSERT_INT2_RETURN(res == V3_OK, res, keyLength, res);

        if (valueLength != 0)
        {
            res = v3_cpp_obj(attrs)->get_string(attrs, "value", value16, sizeof(int16_t)*(valueLength+1));
            DAF_SAFE_ASSERT_INT2_RETURN(res == V3_OK, res, valueLength, res);
        }

        // do cheap inline conversion
        char* const key = (char*)key16;
        char* const value = (char*)value16;

        for (int64_t i=0; i<keyLength; ++i)
            key[i] = key16[i];
        for (int64_t i=0; i<valueLength; ++i)
            value[i] = value16[i];

        key[keyLength] = '\0';
        value[valueLength] = '\0';

        if (!fPlugin.validateStateValue(key, value))
        {
            std::free(key16);
            std::free(value16);
            return V3_INVALID_ARG;
        }
        fPlugin.setState(key, value);

        if (fPlugin.isParameterSnapshotState(key))
            syncParameterSnapshot();

        // save this key as needed
        if (fPlugin.wantStateKey(key))
        {
            const String dkey(key);
            fStateMap[dkey] = value;

            // an earlier Plugin::updateStateValue() must not put its value back later
            if (! fromComponent)
                fStateUpdates.supersede(key);
        }

        if (fromComponent && fConnectionFromCtrlToView != nullptr && fConnectedToUI)
            sendStateSetToUI(key, value);

        std::free(key16);
        std::free(value16);
        return V3_OK;
    }
   #endif // DAF_PLUGIN_WANT_STATE

   #if DAF_PLUGIN_WANT_MIDI_INPUT
    v3_result notify_midi(v3_attribute_list** const attrs)
    {
        uint8_t* data;
        uint32_t size;
        v3_result res;

        res = v3_cpp_obj(attrs)->get_binary(attrs, "data", (const void**)&data, &size);
        DAF_SAFE_ASSERT_INT_RETURN(res == V3_OK, res, res);

        // known maximum size
        DAF_SAFE_ASSERT_UINT_RETURN(size == 3, size, V3_INTERNAL_ERR);

        return fNotesRingBuffer.writeCustomData(data, size) && fNotesRingBuffer.commitWrite() ? V3_OK : V3_NOMEM;
    }
   #endif // DAF_PLUGIN_WANT_MIDI_INPUT
#endif

    // ----------------------------------------------------------------------------------------------------------------

private:
   #if DAF_PLUGIN_WANT_STATE
    // Plugin::updateStateValue() lands here: constructed before the plugin and destroyed after it,
    // so it exists whenever the plugin can call that
    PluginStateUpdates fStateUpdates;
   #if DAF_VST3_USES_SEPARATE_CONTROLLER
    // component: raised with every update, see Vst3StateUpdateFlags; created in the constructor body
    Vst3StateUpdateFlags::Flag fStateUpdatesPending;
   #endif
   #endif

    // Plugin
    PluginExporter fPlugin;

    // VST3 stuff
    v3_component_handler** fComponentHandler;
  #if DAF_PLUGIN_HAS_UI
   #if DAF_VST3_USES_SEPARATE_CONTROLLER
    v3_connection_point** fConnectionFromCompToCtrl;
   #endif
    v3_connection_point** fConnectionFromCtrlToView;
    v3_host_application** const fHostApplication;
  #endif

    // Temporary data
    const uint32_t fParameterCount;
    const uint32_t fVst3ParameterCount; // full offset + real
    std::atomic<float>* fCachedParameterValues; // basic offset + real
    float* fDummyAudioBuffer;
    float* fDummyOutputBuffer;
   #if DAF_PLUGIN_VST3_RESET_ON_OFFLINE_START
    bool fFirstAudioBlock = false;
   #endif
    std::atomic<bool>* fParameterValuesChangedDuringProcessing; // basic offset + real
   #if DAF_PLUGIN_NUM_INPUTS > 0
    bool fEnabledInputs[DAF_PLUGIN_NUM_INPUTS];
   #endif
   #if DAF_PLUGIN_NUM_OUTPUTS > 0
    bool fEnabledOutputs[DAF_PLUGIN_NUM_OUTPUTS];
   #endif
   #if DAF_VST3_USES_SEPARATE_CONTROLLER
    const bool fIsComponent;
   #else
    std::atomic<bool> fBlocksRunning; // see areBlocksRunning()
    std::atomic<uint32_t> fLastBlockTime; // in ms
    std::atomic<uint32_t> fUnsettledParameter; // for settleValues()
    std::atomic<bool> fUnsettledValues; // for settleValues()
    std::atomic<uint32_t> fBlockCount; // blocks begun so far, wraps around
   #endif
   #if DAF_PLUGIN_HAS_UI
    std::atomic<bool>* fParameterValueChangesForUI; // basic offset + real
    bool fConnectedToUI;
   #endif
   #if DAF_PLUGIN_WANT_LATENCY
    uint32_t fLastKnownLatency;
   #endif
  #if DAF_PLUGIN_WANT_MIDI_INPUT
    MidiEvent fMidiEvents[kMaxMidiEvents];
   #if DAF_PLUGIN_HAS_UI
    SmallStackRingBuffer fNotesRingBuffer;
   #endif
  #endif
   #if DAF_PLUGIN_WANT_MIDI_OUTPUT
    v3_event_list** fHostEventOutputHandle;
   #endif
   #if DAF_PLUGIN_WANT_PROGRAMS
    std::atomic<uint32_t> fCurrentProgram;
    const uint32_t fProgramCountMinusOne;
    std::atomic<int32_t> fProgramChangeNote; // see noteProgramChange()
    std::atomic<uint32_t> fProgramChangeNoteTime; // in ms
   #endif
   #if DAF_PLUGIN_WANT_STATE
    StringMap fStateMap;
   #if DAF_VST3_USES_SEPARATE_CONTROLLER
    int64_t fStateUpdatesPendingId;
    bool fStateUpdatesPendingIdSent;
    // edit controller: the component's flag, once it sent the ID and lives in this process
    Vst3StateUpdateFlags::Flag fComponentStateUpdatesPending;
   #endif
   #endif
   #if DAF_PLUGIN_WANT_TIMEPOS
    TimePosition fTimePosition;
   #endif

    // ----------------------------------------------------------------------------------------------------------------
    // helper functions for dealing with buses

   #if DAF_PLUGIN_NUM_INPUTS+DAF_PLUGIN_NUM_OUTPUTS > 0
    template<bool isInput>
    void fillInBusInfoDetails()
    {
        constexpr const uint32_t numPorts = isInput ? DAF_PLUGIN_NUM_INPUTS : DAF_PLUGIN_NUM_OUTPUTS;
        BusInfo& busInfo(isInput ? inputBuses : outputBuses);
        bool* const enabledPorts = isInput
                                #if DAF_PLUGIN_NUM_INPUTS > 0
                                 ? fEnabledInputs
                                #else
                                 ? nullptr
                                #endif
                                #if DAF_PLUGIN_NUM_OUTPUTS > 0
                                 : fEnabledOutputs;
                                #else
                                 : nullptr;
                                #endif

        std::vector<uint32_t> visitedPortGroups;
        for (uint32_t i=0; i<numPorts; ++i)
        {
            const AudioPortWithBusId& port(fPlugin.getAudioPort(isInput, i));

            if (port.groupId != kPortGroupNone)
            {
                const std::vector<uint32_t>::iterator end = visitedPortGroups.end();
                if (std::find(visitedPortGroups.begin(), end, port.groupId) == end)
                {
                    visitedPortGroups.push_back(port.groupId);
                    ++busInfo.groups;
                }
                ++busInfo.groupPorts;
                continue;
            }

            if (port.hints & kAudioPortIsCV)
                ++busInfo.cvPorts;
            else if (port.hints & kAudioPortIsSidechain)
                ++busInfo.sidechainPorts;
            else
                ++busInfo.audioPorts;
        }

        if (busInfo.audioPorts != 0)
            busInfo.audio = 1;
        if (busInfo.sidechainPorts != 0)
            busInfo.sidechain = 1;

        uint32_t busIdForCV = 0;
        const std::vector<uint32_t>::iterator vpgStart = visitedPortGroups.begin();
        const std::vector<uint32_t>::iterator vpgEnd = visitedPortGroups.end();

        for (uint32_t i=0; i<numPorts; ++i)
        {
            AudioPortWithBusId& port(fPlugin.getAudioPort(isInput, i));

            if (port.groupId != kPortGroupNone)
            {
                port.busId = std::find(vpgStart, vpgEnd, port.groupId) - vpgStart;

                if (busInfo.audio == 0 && (port.hints & kAudioPortIsSidechain) == 0x0)
                    enabledPorts[i] = true;
            }
            else
            {
                if (port.hints & kAudioPortIsCV)
                {
                    port.busId = busInfo.audio + busInfo.sidechain + busIdForCV++;
                }
                else if (port.hints & kAudioPortIsSidechain)
                {
                    port.busId = busInfo.audio;
                }
                else
                {
                    port.busId = 0;
                    enabledPorts[i] = true;
                }

                port.busId += busInfo.groups;
            }
        }
    }

    template<bool isInput>
    v3_result getAudioBusInfo(const uint32_t busId, v3_bus_info* const info) const
    {
        constexpr const uint32_t numPorts = isInput ? DAF_PLUGIN_NUM_INPUTS : DAF_PLUGIN_NUM_OUTPUTS;
        const BusInfo& busInfo(isInput ? inputBuses : outputBuses);

        int32_t numChannels;
        uint32_t flags;
        v3_bus_types busType;
        v3_str_128 busName = {};

        if (busId < busInfo.groups)
        {
            numChannels = 0;

            for (uint32_t i=0; i<numPorts; ++i)
            {
                const AudioPortWithBusId& port(fPlugin.getAudioPort(isInput, i));

                if (port.busId == busId)
                {
                    const PortGroupWithId& group(fPlugin.getPortGroupById(port.groupId));

                    switch (port.groupId)
                    {
                    case kPortGroupStereo:
                    case kPortGroupMono:
                        if (busId == 0)
                        {
                            strncpy_utf16(busName, isInput ? "Audio Input" : "Audio Output", 128);
                            break;
                        }
                    // fall-through
                    default:
                        if (group.name.isNotEmpty())
                            strncpy_utf16(busName, group.name, 128);
                        else
                            strncpy_utf16(busName, port.name, 128);
                        break;
                    }

                    numChannels = fPlugin.getAudioPortCountWithGroupId(isInput, port.groupId);

                    if (port.hints & kAudioPortIsCV)
                    {
                        busType = V3_MAIN;
                        flags = V3_IS_CONTROL_VOLTAGE;
                    }
                    else if (port.hints & kAudioPortIsSidechain)
                    {
                        busType = V3_AUX;
                        flags = 0;
                    }
                    else
                    {
                        busType = V3_MAIN;
                        flags = busInfo.audio == 0 ? V3_DEFAULT_ACTIVE : 0;
                    }
                    break;
                }
            }

            DAF_SAFE_ASSERT_RETURN(numChannels != 0, V3_INTERNAL_ERR);
        }
        else
        {
            switch (busId - busInfo.groups)
            {
            case 0:
                if (busInfo.audio)
                {
                    numChannels = busInfo.audioPorts;
                    busType = V3_MAIN;
                    flags = V3_DEFAULT_ACTIVE;
                    break;
                }
            // fall-through
            case 1:
                if (busInfo.sidechain)
                {
                    numChannels = busInfo.sidechainPorts;
                    busType = V3_AUX;
                    flags = 0;
                    break;
                }
            // fall-through
            default:
                numChannels = 1;
                busType = V3_MAIN;
                flags = V3_IS_CONTROL_VOLTAGE;
                break;
            }

            if (busType == V3_MAIN && flags != V3_IS_CONTROL_VOLTAGE)
            {
                strncpy_utf16(busName, isInput ? "Audio Input" : "Audio Output", 128);
            }
            else
            {
                for (uint32_t i=0; i<numPorts; ++i)
                {
                    const AudioPortWithBusId& port(fPlugin.getAudioPort(isInput, i));

                    if (port.busId == busId)
                    {
                        String groupName;
                        if (busInfo.groups)
                            groupName = fPlugin.getPortGroupById(port.groupId).name;
                        if (groupName.isEmpty())
                            groupName = port.name;
                        strncpy_utf16(busName, groupName, 128);
                        break;
                    }
                }
            }
        }

        // d_debug("getAudioBusInfo %d %d %d", (int)isInput, busId, numChannels);
        std::memset(info, 0, sizeof(v3_bus_info));
        info->media_type = V3_AUDIO;
        info->direction = isInput ? V3_INPUT : V3_OUTPUT;
        info->channel_count = fVariableAudioIO ? (isInput ? fActiveInputCount : fActiveOutputCount) : numChannels;
        std::memcpy(info->bus_name, busName, sizeof(busName));
        info->bus_type = busType;
        info->flags = flags;
        return V3_OK;
    }

    // someone please tell me what is up with these..
    static inline v3_speaker_arrangement portCountToSpeaker(const uint32_t portCount)
    {
        DAF_SAFE_ASSERT_RETURN(portCount != 0, 0);

        switch (portCount)
        {
        // regular mono
        case 1: return V3_SPEAKER_M;
        // regular stereo
        case 2: return V3_SPEAKER_L | V3_SPEAKER_R;
        // stereo with center channel
        case 3: return V3_SPEAKER_L | V3_SPEAKER_R | V3_SPEAKER_C;
        // stereo with surround (quadro)
        case 4: return V3_SPEAKER_L | V3_SPEAKER_R | V3_SPEAKER_LS | V3_SPEAKER_RS;
        // regular 5.0
        case 5: return V3_SPEAKER_L | V3_SPEAKER_R | V3_SPEAKER_LS | V3_SPEAKER_RS | V3_SPEAKER_C;
        // regular 6.0
        case 6: return V3_SPEAKER_L | V3_SPEAKER_R | V3_SPEAKER_LS | V3_SPEAKER_RS | V3_SPEAKER_SL | V3_SPEAKER_SR;
        // regular 7.0
        case 7: return V3_SPEAKER_L | V3_SPEAKER_R | V3_SPEAKER_LS | V3_SPEAKER_RS | V3_SPEAKER_SL | V3_SPEAKER_SR | V3_SPEAKER_C;
        // regular 8.0
        case 8: return V3_SPEAKER_L | V3_SPEAKER_R | V3_SPEAKER_LS | V3_SPEAKER_RS | V3_SPEAKER_SL | V3_SPEAKER_SR | V3_SPEAKER_C | V3_SPEAKER_S;
        // regular 8.1
        case 9: return V3_SPEAKER_L | V3_SPEAKER_R | V3_SPEAKER_LS | V3_SPEAKER_RS | V3_SPEAKER_SL | V3_SPEAKER_SR | V3_SPEAKER_C | V3_SPEAKER_S | V3_SPEAKER_LFE;
        // cinema 10.0
        case 10: return (
            V3_SPEAKER_L | V3_SPEAKER_R |
            V3_SPEAKER_LS | V3_SPEAKER_RS |
            V3_SPEAKER_SL | V3_SPEAKER_SR |
            V3_SPEAKER_LC | V3_SPEAKER_RC |
            V3_SPEAKER_C | V3_SPEAKER_S);
        // cinema 10.1
        case 11: return (
            V3_SPEAKER_L | V3_SPEAKER_R |
            V3_SPEAKER_LS | V3_SPEAKER_RS |
            V3_SPEAKER_SL | V3_SPEAKER_SR |
            V3_SPEAKER_LC | V3_SPEAKER_RC |
            V3_SPEAKER_C | V3_SPEAKER_S | V3_SPEAKER_LFE);
        default:
            d_stderr("portCountToSpeaker error: got weirdly big number ports %u in a single bus", portCount);
            return 0;
        }
    }

    template<bool isInput>
    v3_speaker_arrangement getSpeakerArrangementForAudioPort(const BusInfo& busInfo, const uint32_t portGroupId, const uint32_t busId) const noexcept
    {
        switch (portGroupId)
        {
        case kPortGroupMono:
            return V3_SPEAKER_M;
        case kPortGroupStereo:
            return V3_SPEAKER_L | V3_SPEAKER_R;
        }

        if (busId < busInfo.groups)
            return portCountToSpeaker(fPlugin.getAudioPortCountWithGroupId(isInput, portGroupId));

        if (busInfo.audio != 0 && busId == busInfo.groups)
            return portCountToSpeaker(busInfo.audioPorts);

        if (busInfo.sidechain != 0 && busId == busInfo.groups + busInfo.audio)
            return portCountToSpeaker(busInfo.sidechainPorts);

        return V3_SPEAKER_M;
    }

    template<bool isInput>
    bool getAudioBusArrangement(uint32_t busId, v3_speaker_arrangement* const speaker) const
    {
        if (fVariableAudioIO)
        {
            if (busId != 0) return false;
            *speaker = portCountToSpeaker(isInput ? fActiveInputCount : fActiveOutputCount);
            return true;
        }
        constexpr const uint32_t numPorts = isInput ? DAF_PLUGIN_NUM_INPUTS : DAF_PLUGIN_NUM_OUTPUTS;
        const BusInfo& busInfo(isInput ? inputBuses : outputBuses);

        for (uint32_t i=0; i<numPorts; ++i)
        {
            const AudioPortWithBusId& port(fPlugin.getAudioPort(isInput, i));

            if (port.busId != busId)
            {
                // d_debug("port.busId != busId: %d %d", port.busId, busId);
                continue;
            }

            *speaker = getSpeakerArrangementForAudioPort<isInput>(busInfo, port.groupId, busId);
            // d_debug("getAudioBusArrangement %d enabled by value %lx", busId, *speaker);
            return true;
        }

        return false;
    }

    template<bool isInput>
    bool setAudioBusArrangement(v3_speaker_arrangement* const speakers, const uint32_t numBuses)
    {
        constexpr const uint32_t numPorts = isInput ? DAF_PLUGIN_NUM_INPUTS : DAF_PLUGIN_NUM_OUTPUTS;
        BusInfo& busInfo(isInput ? inputBuses : outputBuses);
        bool* const enabledPorts = isInput
                                #if DAF_PLUGIN_NUM_INPUTS > 0
                                 ? fEnabledInputs
                                #else
                                 ? nullptr
                                #endif
                                #if DAF_PLUGIN_NUM_OUTPUTS > 0
                                 : fEnabledOutputs;
                                #else
                                 : nullptr;
                                #endif

        bool ok = true;

        for (uint32_t busId=0; busId<numBuses; ++busId)
        {
            const v3_speaker_arrangement arr = speakers[busId];

            // d_debug("setAudioBusArrangement %d %d | %d %lx", (int)isInput, numBuses, busId, arr);

            for (uint32_t i=0; i<numPorts; ++i)
            {
                AudioPortWithBusId& port(fPlugin.getAudioPort(isInput, i));

                if (port.busId != busId)
                {
                    // d_debug("setAudioBusArrangement port.busId != busId: %d %d", port.busId, busId);
                    continue;
                }

                // get the only valid speaker arrangement for this bus, assuming enabled
                const v3_speaker_arrangement earr = getSpeakerArrangementForAudioPort<isInput>(busInfo, port.groupId, busId);

                // fail if host tries to map it to anything else
                // FIXME should we allow to map speaker to zero as a way to disable it?
                if (earr != arr /* && arr != 0 */)
                {
                    ok = false;
                    continue;
                }

                enabledPorts[i] = arr != 0;
            }
        }

        // disable any buses outside of the requested arrangement
        const uint32_t totalBuses = busInfo.audio + busInfo.sidechain + busInfo.groups + busInfo.cvPorts;

        for (uint32_t busId=numBuses; busId<totalBuses; ++busId)
        {
            for (uint32_t i=0; i<numPorts; ++i)
            {
                const AudioPortWithBusId& port(fPlugin.getAudioPort(isInput, i));

                if (port.busId == busId)
                {
                    enabledPorts[i] = false;
                    break;
                }
            }
        }

        return ok;
    }
   #endif

    // ----------------------------------------------------------------------------------------------------------------
    // helper functions called during process, cannot block

    // A host may pass no output parameter changes (the spec allows it, and the validator does it on
    // purpose). Trigger resets and the cache and UI updates below still happen then; only reporting
    // to the host is skipped, and changes that are only ever reported are kept for a later block.
    void updateParametersFromProcessing(v3_param_changes** const outparamsptr, const int32_t offset)
    {
        float curValue, defValue;
        double normalized;

       #if DAF_VST3_USES_SEPARATE_CONTROLLER
        for (v3_param_id i=kVst3InternalParameterBufferSize; outparamsptr != nullptr && i<=kVst3InternalParameterSampleRate; ++i)
        {
            if (! fParameterValuesChangedDuringProcessing[i].exchange(false))
                continue;

            normalized = plainParameterToNormalized(i, fCachedParameterValues[i]);
            addParameterDataToHostOutputEvents(outparamsptr, i, normalized);
        }
       #endif

        for (uint32_t i=0; i<fParameterCount; ++i)
        {
            std::atomic<bool>& changed(fParameterValuesChangedDuringProcessing[kVst3InternalParameterBaseCount + i]);

            // the flag is only taken when the change can be reported; without output changes it stays
            // set, and below an unreported output or trigger change sets it, for the next block to report
            const bool reportPending = outparamsptr != nullptr ? changed.exchange(false) : changed.load();

            if (fPlugin.isParameterOutput(i))
            {
                // NOTE: no output parameter support in VST3, simulate it here
                curValue = fPlugin.getParameterValue(i);

                if (! reportPending && d_isEqual(curValue, fCachedParameterValues[kVst3InternalParameterBaseCount + i].load()))
                    continue;
            }
            else if (fPlugin.isParameterTrigger(i))
            {
                // NOTE: no trigger parameter support in VST3, simulate it here
                defValue = fPlugin.getParameterDefault(i);
                curValue = fPlugin.getParameterValue(i);

                if (! reportPending && d_isEqual(curValue, defValue))
                    continue;

                curValue = defValue;
                fPlugin.setParameterValue(i, curValue);
            }
            else if (reportPending)
            {
                curValue = fPlugin.getParameterValue(i);
            }
            else
            {
                continue;
            }

            fCachedParameterValues[kVst3InternalParameterBaseCount + i] = curValue;
           #if DAF_PLUGIN_HAS_UI
            fParameterValueChangesForUI[kVst3InternalParameterBaseCount + i] = true;
           #endif

           #if ! DAF_VST3_USES_SEPARATE_CONTROLLER
            // Output parameters are deliberately never reported to the host, the same
            // decision the CLAP wrapper reached in flushParameters (dusk-audio/DAF#18).
            // Everything above this line still runs for them: the cache is what
            // getParameterNormalized answers a polling host from, and the UI flag is
            // what feeds the embedded editor's meters through the "idle" message, so a
            // plugin's own meters and a host that asks are both unaffected.
            //
            // What stops is the push. A meter moves on nearly every block, so a plugin
            // with two of them handed the host two parameter edits per block for as long
            // as audio flowed: 375 a second each at 48kHz with 128-frame buffers. VST3
            // has a dedicated outputParameterChanges channel and DAF marks these
            // parameters V3_PARAM_READ_ONLY, but neither stops a host acting on the
            // values arriving. Bitwig turns each into an undoable plug-in change; the
            // undo history churns until Undo and Redo are no longer offered at all, and
            // the project is modified again the instant it is saved
            // (dusk-audio/plugins#233, and #231 for the CLAP half of the same bug).
            //
            // Only for the single-component build, and that restriction is not caution.
            // With DAF_VST3_USES_SEPARATE_CONTROLLER the component and the controller are
            // two objects with two caches, and the round trip through the host --
            // outputParameterChanges out, setParameterNormalized back in -- is the only
            // thing that carries an output parameter's value to the controller. The
            // component-to-controller connection point handles "midi" and "state-set"
            // and nothing else, and this function runs on the audio thread where
            // creating a message is not allowed, so there is no second channel to move
            // to. Suppressing the push there would freeze the plugin's own editor
            // meters, which is a worse bug than the one being fixed. Closing that half
            // needs a lock-free component-to-controller queue drained on the
            // controller's idle timer; until then a plugin that wants this fix wants
            // DAF_PLUGIN_WANT_DIRECT_ACCESS, which every Dusk Audio plugin already sets.
            //
            // The cost, the same one the CLAP change accepted: a low-rate informational
            // output parameter, as DAF's Info and FileHandling examples publish buffer
            // size and file sizes, now only reaches a host that polls
            // IEditController::getParamNormalized. A generic host editor that draws
            // parameters from the values it is sent will show such a parameter frozen at
            // whatever it read last.
            //
            // Trigger parameters keep reporting. Their reset back to default is a value
            // the host must see to stop re-firing them, and it happens once per press
            // rather than continuously. Same for the internal latency parameter below.
            if (fPlugin.isParameterOutput(i))
                continue;
           #endif

            if (outparamsptr == nullptr)
            {
                changed = true;
                continue;
            }

            normalized = _getNormalizedParameterValue(i, curValue);

            if (! addParameterDataToHostOutputEvents(outparamsptr, kVst3InternalParameterCount + i, normalized, offset))
                break;
        }

       #if DAF_PLUGIN_WANT_LATENCY
        const uint32_t latency = fPlugin.getLatency();

        if (fLastKnownLatency != latency && outparamsptr != nullptr)
        {
            normalized = plainParameterToNormalized(kVst3InternalParameterLatency, latency);
            if (addParameterDataToHostOutputEvents(outparamsptr, kVst3InternalParameterLatency, normalized))
                fLastKnownLatency = latency;
        }
       #endif
    }

    bool addParameterDataToHostOutputEvents(v3_param_changes** const outparamsptr,
                                            const v3_param_id paramId,
                                            const double normalized,
                                            const int32_t offset = 0)
    {
        if (outparamsptr == nullptr)
            return true;

        int32_t index = 0;
        v3_param_value_queue** const queue = v3_cpp_obj(outparamsptr)->add_param_data(outparamsptr,
                                                                                      &paramId, &index);
        // A full host queue can refuse a point. Return the failure without logging on the audio thread.
        if (queue == nullptr || v3_cpp_obj(queue)->add_point(queue, 0, normalized, &index) != V3_OK)
            return false;

        /* FLStudio gets confused with this one, skip it for now
        if (offset != 0)
            v3_cpp_obj(queue)->add_point(queue, offset, normalized, &index);
        */

        return true;

        // unused at the moment, buggy VST3 hosts :/
        (void)offset;
    }

   #if DAF_PLUGIN_HAS_UI
    // ----------------------------------------------------------------------------------------------------------------
    // helper functions called during message passing, can block

    v3_message** createMessage(const char* const id) const
    {
        DAF_SAFE_ASSERT_RETURN(fHostApplication != nullptr, nullptr);

        v3_tuid iid;
        memcpy(iid, v3_message_iid, sizeof(v3_tuid));
        v3_message** msg = nullptr;
        const v3_result res = v3_cpp_obj(fHostApplication)->create_instance(fHostApplication, iid, iid, (void**)&msg);
        DAF_SAFE_ASSERT_INT_RETURN(res == V3_TRUE, res, nullptr);
        DAF_SAFE_ASSERT_RETURN(msg != nullptr, nullptr);

        v3_cpp_obj(msg)->set_message_id(msg, id);
        return msg;
    }

    void sendParameterSetToUI(const v3_param_id rindex, const double value) const
    {
        v3_message** const message = createMessage("parameter-set");
        DAF_SAFE_ASSERT_RETURN(message != nullptr,);

        v3_attribute_list** const attrlist = v3_cpp_obj(message)->get_attributes(message);
        DAF_SAFE_ASSERT_RETURN(attrlist != nullptr,);

        v3_cpp_obj(attrlist)->set_int(attrlist, "__daf_msg_target__", 2);
        v3_cpp_obj(attrlist)->set_int(attrlist, "rindex", rindex);
        v3_cpp_obj(attrlist)->set_float(attrlist, "value", value);
        v3_cpp_obj(fConnectionFromCtrlToView)->notify(fConnectionFromCtrlToView, message);

        v3_cpp_obj_unref(message);
    }

    // target: 1 towards the edit controller (and on to the component), 2 towards the view
    void sendStateSet(v3_connection_point** const connection, const int64_t target,
                      const char* const key, const char* const value) const
    {
        v3_message** const message = createMessage("state-set");
        DAF_SAFE_ASSERT_RETURN(message != nullptr,);

        v3_attribute_list** const attrlist = v3_cpp_obj(message)->get_attributes(message);
        DAF_SAFE_ASSERT_RETURN(attrlist != nullptr,);

        v3_cpp_obj(attrlist)->set_int(attrlist, "__daf_msg_target__", target);
        v3_cpp_obj(attrlist)->set_int(attrlist, "key:length", std::strlen(key));
        v3_cpp_obj(attrlist)->set_int(attrlist, "value:length", std::strlen(value));
        v3_cpp_obj(attrlist)->set_string(attrlist, "key", ScopedUTF16String(key));
        v3_cpp_obj(attrlist)->set_string(attrlist, "value", ScopedUTF16String(value));
        v3_cpp_obj(connection)->notify(connection, message);

        v3_cpp_obj_unref(message);
    }

    void sendStateSetToUI(const char* const key, const char* const value) const
    {
        sendStateSet(fConnectionFromCtrlToView, 2, key, value);
    }

   #if DAF_VST3_USES_SEPARATE_CONTROLLER && DAF_PLUGIN_WANT_STATE
    void sendStateDirtyToController() const
    {
        v3_message** const message = createMessage("state-dirty");
        DAF_SAFE_ASSERT_RETURN(message != nullptr,);

        v3_attribute_list** const attrlist = v3_cpp_obj(message)->get_attributes(message);
        DAF_SAFE_ASSERT_RETURN(attrlist != nullptr,);

        v3_cpp_obj(attrlist)->set_int(attrlist, "__daf_msg_target__", 1);
        v3_cpp_obj(fConnectionFromCompToCtrl)->notify(fConnectionFromCompToCtrl, message);

        v3_cpp_obj_unref(message);
    }

    void sendStateUpdatesPendingIdToController() const
    {
        v3_message** const message = createMessage("state-pending-id");
        DAF_SAFE_ASSERT_RETURN(message != nullptr,);

        v3_attribute_list** const attrlist = v3_cpp_obj(message)->get_attributes(message);
        DAF_SAFE_ASSERT_RETURN(attrlist != nullptr,);

        v3_cpp_obj(attrlist)->set_int(attrlist, "__daf_msg_target__", 1);
        v3_cpp_obj(attrlist)->set_int(attrlist, "id", fStateUpdatesPendingId);
        v3_cpp_obj(fConnectionFromCompToCtrl)->notify(fConnectionFromCompToCtrl, message);

        v3_cpp_obj_unref(message);
    }
   #endif

    void sendReadyToUI() const
    {
        v3_message** const message = createMessage("ready");
        DAF_SAFE_ASSERT_RETURN(message != nullptr,);

        v3_attribute_list** const attrlist = v3_cpp_obj(message)->get_attributes(message);
        DAF_SAFE_ASSERT_RETURN(attrlist != nullptr,);

        v3_cpp_obj(attrlist)->set_int(attrlist, "__daf_msg_target__", 2);
        v3_cpp_obj(fConnectionFromCtrlToView)->notify(fConnectionFromCtrlToView, message);

        v3_cpp_obj_unref(message);
    }
   #endif

    // ----------------------------------------------------------------------------------------------------------------
    // DAF callbacks

   #if DAF_PLUGIN_WANT_STATE
    // any thread but the audio one; the rest happens in applyStateUpdates on the main thread
    bool updateState(const char* const key, const char* const value)
    {
        if (! fStateUpdates.update(fPlugin, key, value))
            return false;

       #if DAF_VST3_USES_SEPARATE_CONTROLLER
        // only an atomic store: no message from here, this thread may not be the main one
        if (fStateUpdatesPending != nullptr)
            fStateUpdatesPending->store(true);
       #endif

        return true;
    }

    static bool updateStateValueCallback(void* const ptr, const char* const key, const char* const value)
    {
        return static_cast<PluginVst3*>(ptr)->updateState(key, value);
    }

    // Main thread only: the UI idle, see ctrl2view_notify and comp2ctrl_notify.
    void applyStateUpdates()
    {
        PluginStateUpdates::Map updates;
        bool markDirty = false;
        if (! fStateUpdates.takeForMainThread(updates, markDirty))
            return;

        for (PluginStateUpdates::Map::const_iterator cit=updates.begin(), cite=updates.end(); cit != cite; ++cit)
        {
            const String& key(cit->first);
            const String& value(cit->second);

            fStateMap[key] = value;

           #if DAF_PLUGIN_HAS_UI
            if (! isStateForUI(fPlugin, key))
                continue;

           #if DAF_VST3_USES_SEPARATE_CONTROLLER
            // the view talks to the edit controller, which forwards the value from there
            if (fIsComponent)
            {
                if (fConnectionFromCompToCtrl != nullptr)
                    sendStateSet(fConnectionFromCompToCtrl, 1, key, value);
                continue;
            }
           #endif

            if (fConnectionFromCtrlToView != nullptr && fConnectedToUI)
                sendStateSetToUI(key, value);
           #endif
        }

        // not for updates a state save or load took first: the host has those, or loaded over them
        if (! markDirty)
            return;

       #if DAF_VST3_USES_SEPARATE_CONTROLLER
        // only the edit controller has the component handler
        if (fIsComponent)
        {
            if (fConnectionFromCompToCtrl != nullptr)
                sendStateDirtyToController();
            return;
        }
       #endif

        markHostStateDirty();
    }

    // getState() and setState(), which some hosts call off their main thread: only the state map takes the
    // updates there, the UI and the host's "modified" flag get them from applyStateUpdates() later.
    void mergeStateUpdates()
    {
        PluginStateUpdates::Map updates;
        if (! fStateUpdates.takeForStateMap(updates))
            return;

        for (PluginStateUpdates::Map::const_iterator cit=updates.begin(), cite=updates.end(); cit != cite; ++cit)
            fStateMap[cit->first] = cit->second;
    }

    void markHostStateDirty()
    {
        if (fComponentHandler == nullptr)
            return;

        v3_component_handler2** handler2 = nullptr;
        if (v3_cpp_obj_query_interface(fComponentHandler, v3_component_handler2_iid, &handler2) != V3_OK)
            return;
        if (handler2 == nullptr)
            return;

        v3_cpp_obj(handler2)->set_dirty(handler2, true);
        v3_cpp_obj_unref(handler2);
    }
   #endif

   #if DAF_PLUGIN_WANT_PARAMETER_VALUE_CHANGE_REQUEST
    bool requestParameterValueChange(const uint32_t index, float)
    {
        fParameterValuesChangedDuringProcessing[kVst3InternalParameterBaseCount + index] = true;
        return true;
    }

    static bool requestParameterValueChangeCallback(void* const ptr, const uint32_t index, const float value)
    {
        return static_cast<PluginVst3*>(ptr)->requestParameterValueChange(index, value);
    }
   #endif

   #if DAF_PLUGIN_WANT_MIDI_OUTPUT
    bool writeMidi(const MidiEvent& midiEvent)
    {
        DAF_CUSTOM_SAFE_ASSERT_ONCE_RETURN("MIDI output unsupported", fHostEventOutputHandle != nullptr, false);

        v3_event event;
        std::memset(&event, 0, sizeof(event));
        event.sample_offset = midiEvent.frame;

        const uint8_t* const data = midiEvent.size > MidiEvent::kDataSize ? midiEvent.dataExt : midiEvent.data;

        switch (data[0] & 0xf0)
        {
        case 0x80:
            event.type = V3_EVENT_NOTE_OFF;
            event.note_off.channel = data[0] & 0xf;
            event.note_off.pitch = data[1];
            event.note_off.velocity = (float)data[2] / 127.0f;
            // int32_t note_id;
            // float tuning;
            break;
        case 0x90:
            event.type = V3_EVENT_NOTE_ON;
            event.note_on.channel = data[0] & 0xf;
            event.note_on.pitch = data[1];
            // float tuning;
            event.note_on.velocity = (float)data[2] / 127.0f;
            // int32_t length;
            // int32_t note_id;
            break;
        case 0xA0:
            event.type = V3_EVENT_POLY_PRESSURE;
            event.poly_pressure.channel = data[0] & 0xf;
            event.poly_pressure.pitch = data[1];
            event.poly_pressure.pressure = (float)data[2] / 127.0f;
            // int32_t note_id;
            break;
        case 0xB0:
            event.type = V3_EVENT_LEGACY_MIDI_CC_OUT;
            event.midi_cc_out.channel = data[0] & 0xf;
            event.midi_cc_out.cc_number = data[1];
            event.midi_cc_out.value = data[2];
            if (midiEvent.size == 4)
                event.midi_cc_out.value2 = data[3];
            break;
        /* TODO how do we deal with program changes??
        case 0xC0:
            break;
        */
        case 0xD0:
            event.type = V3_EVENT_LEGACY_MIDI_CC_OUT;
            event.midi_cc_out.channel = data[0] & 0xf;
            event.midi_cc_out.cc_number = 128;
            event.midi_cc_out.value = data[1];
            break;
        case 0xE0:
            event.type = V3_EVENT_LEGACY_MIDI_CC_OUT;
            event.midi_cc_out.channel = data[0] & 0xf;
            event.midi_cc_out.cc_number = 129;
            event.midi_cc_out.value = data[1];
            event.midi_cc_out.value2 = data[2];
            break;
        default:
            return true;
        }

        return v3_cpp_obj(fHostEventOutputHandle)->add_event(fHostEventOutputHandle, &event) == V3_OK;
    }

    static bool writeMidiCallback(void* const ptr, const MidiEvent& midiEvent)
    {
        return static_cast<PluginVst3*>(ptr)->writeMidi(midiEvent);
    }
   #endif
};

// --------------------------------------------------------------------------------------------------------------------

/**
 * VST3 low-level pointer thingies follow, proceed with care.
 */

// --------------------------------------------------------------------------------------------------------------------
// v3_funknown for static instances

static uint32_t V3_API daf_static_ref(void*) { return 1; }
static uint32_t V3_API daf_static_unref(void*) { return 0; }

// --------------------------------------------------------------------------------------------------------------------
// Each queried interface keeps its owning component (or separate controller)
// alive. Its handle is a pointer into the owner, so the final unref must not
// touch the child again after forwarding the release.
template<class T>
static uint32_t V3_API daf_child_ref(void* const self)
{
    return v3_cpp_obj_ref((*static_cast<T**>(self))->owner);
}

template<class T>
static uint32_t V3_API daf_child_unref(void* const self)
{
    return v3_cpp_obj_unref((*static_cast<T**>(self))->owner);
}

#if DAF_VST3_USES_SEPARATE_CONTROLLER
// --------------------------------------------------------------------------------------------------------------------
// daf_comp2ctrl_connection_point

struct daf_comp2ctrl_connection_point : v3_connection_point_cpp {
    v3_funknown** const owner;
    ScopedPointer<PluginVst3>& vst3;
    v3_connection_point** other;

    daf_comp2ctrl_connection_point(void* const parent, ScopedPointer<PluginVst3>& v)
        : owner(static_cast<v3_funknown**>(parent)),
          vst3(v),
          other(nullptr)
    {
        // v3_funknown
        query_interface = query_interface_connection_point;
        ref = daf_child_ref<daf_comp2ctrl_connection_point>;
        unref = daf_child_unref<daf_comp2ctrl_connection_point>;

        // v3_connection_point
        point.connect = connect;
        point.disconnect = disconnect;
        point.notify = notify;
    }

    // ----------------------------------------------------------------------------------------------------------------
    // v3_funknown

    static v3_result V3_API query_interface_connection_point(void* const self, const v3_tuid iid, void** const iface)
    {
        daf_comp2ctrl_connection_point* const point = *static_cast<daf_comp2ctrl_connection_point**>(self);

        if (v3_tuid_match(iid, v3_funknown_iid) ||
            v3_tuid_match(iid, v3_connection_point_iid))
        {
            d_debug("daf_comp2ctrl_connection_point => %p %s %p | OK", self, tuid2str(iid), iface);
            point->ref(self);
            *iface = self;
            return V3_OK;
        }

        d_debug("daf_comp2ctrl_connection_point => %p %s %p | WARNING UNSUPPORTED", self, tuid2str(iid), iface);

        *iface = nullptr;
        return V3_NO_INTERFACE;
    }

    // ----------------------------------------------------------------------------------------------------------------
    // v3_connection_point

    static v3_result V3_API connect(void* const self, v3_connection_point** const other)
    {
        d_debug("daf_comp2ctrl_connection_point::connect => %p %p", self, other);
        daf_comp2ctrl_connection_point* const point = *static_cast<daf_comp2ctrl_connection_point**>(self);
        DAF_SAFE_ASSERT_RETURN(point->other == nullptr, V3_INVALID_ARG);
        DAF_SAFE_ASSERT_RETURN(point->other != other, V3_INVALID_ARG);

        point->other = other;

        if (PluginVst3* const vst3 = point->vst3)
            vst3->comp2ctrl_connect(other);

        return V3_OK;
    }

    static v3_result V3_API disconnect(void* const self, v3_connection_point** const other)
    {
        d_debug("daf_comp2ctrl_connection_point => %p %p", self, other);
        daf_comp2ctrl_connection_point* const point = *static_cast<daf_comp2ctrl_connection_point**>(self);
        DAF_SAFE_ASSERT_RETURN(point->other != nullptr, V3_INVALID_ARG);
        DAF_SAFE_ASSERT_RETURN(point->other == other, V3_INVALID_ARG);

        if (PluginVst3* const vst3 = point->vst3)
            vst3->comp2ctrl_disconnect();

        point->other = nullptr;

        return V3_OK;
    }

    static v3_result V3_API notify(void* const self, v3_message** const message)
    {
        daf_comp2ctrl_connection_point* const point = *static_cast<daf_comp2ctrl_connection_point**>(self);

        PluginVst3* const vst3 = point->vst3;
        DAF_SAFE_ASSERT_RETURN(vst3 != nullptr, V3_NOT_INITIALIZED);

        v3_connection_point** const other = point->other;
        DAF_SAFE_ASSERT_RETURN(other != nullptr, V3_NOT_INITIALIZED);

        v3_attribute_list** const attrlist = v3_cpp_obj(message)->get_attributes(message);
        DAF_SAFE_ASSERT_RETURN(attrlist != nullptr, V3_INVALID_ARG);

        int64_t target = 0;
        const v3_result res = v3_cpp_obj(attrlist)->get_int(attrlist, "__daf_msg_target__", &target);
        DAF_SAFE_ASSERT_RETURN(res == V3_OK, res);
        DAF_SAFE_ASSERT_INT_RETURN(target == 1, target, V3_INTERNAL_ERR);

        // view -> edit controller -> component
        return vst3->comp2ctrl_notify(message);
    }
};
#endif // DAF_VST3_USES_SEPARATE_CONTROLLER

#if DAF_PLUGIN_HAS_UI
// --------------------------------------------------------------------------------------------------------------------
// daf_ctrl2view_connection_point

struct daf_ctrl2view_connection_point : v3_connection_point_cpp {
    ScopedPointer<PluginVst3>& vst3;
    v3_connection_point** other;

    daf_ctrl2view_connection_point(ScopedPointer<PluginVst3>& v)
        : vst3(v),
          other(nullptr)
    {
        // v3_funknown, single instance, used internally
        query_interface = nullptr;
        ref = nullptr;
        unref = nullptr;

        // v3_connection_point
        point.connect = connect;
        point.disconnect = disconnect;
        point.notify = notify;
    }

    // ----------------------------------------------------------------------------------------------------------------
    // v3_connection_point

    static v3_result V3_API connect(void* const self, v3_connection_point** const other)
    {
        d_debug("daf_ctrl2view_connection_point::connect => %p %p", self, other);
        daf_ctrl2view_connection_point* const point = *static_cast<daf_ctrl2view_connection_point**>(self);
        DAF_SAFE_ASSERT_RETURN(point->other == nullptr, V3_INVALID_ARG);
        DAF_SAFE_ASSERT_RETURN(point->other != other, V3_INVALID_ARG);

        point->other = other;

        if (PluginVst3* const vst3 = point->vst3)
            vst3->ctrl2view_connect(other);

        return V3_OK;
    }

    static v3_result V3_API disconnect(void* const self, v3_connection_point** const other)
    {
        d_debug("daf_ctrl2view_connection_point::disconnect => %p %p", self, other);
        daf_ctrl2view_connection_point* const point = *static_cast<daf_ctrl2view_connection_point**>(self);
        DAF_SAFE_ASSERT_RETURN(point->other != nullptr, V3_INVALID_ARG);
        DAF_SAFE_ASSERT_RETURN(point->other == other, V3_INVALID_ARG);

        if (PluginVst3* const vst3 = point->vst3)
            vst3->ctrl2view_disconnect();

        v3_cpp_obj_unref(point->other);
        point->other = nullptr;

        return V3_OK;
    }

    static v3_result V3_API notify(void* const self, v3_message** const message)
    {
        daf_ctrl2view_connection_point* const point = *static_cast<daf_ctrl2view_connection_point**>(self);

        PluginVst3* const vst3 = point->vst3;
        DAF_SAFE_ASSERT_RETURN(vst3 != nullptr, V3_NOT_INITIALIZED);

        v3_connection_point** const other = point->other;
        DAF_SAFE_ASSERT_RETURN(other != nullptr, V3_NOT_INITIALIZED);

        v3_attribute_list** const attrlist = v3_cpp_obj(message)->get_attributes(message);
        DAF_SAFE_ASSERT_RETURN(attrlist != nullptr, V3_INVALID_ARG);

        int64_t target = 0;
        const v3_result res = v3_cpp_obj(attrlist)->get_int(attrlist, "__daf_msg_target__", &target);
        DAF_SAFE_ASSERT_RETURN(res == V3_OK, res);
        DAF_SAFE_ASSERT_INT_RETURN(target == 1 || target == 2, target, V3_INTERNAL_ERR);

        if (target == 1)
        {
            // view -> edit controller
            return vst3->ctrl2view_notify(message);
        }
        else
        {
            // edit controller -> view
            return v3_cpp_obj(other)->notify(other, message);
        }
    }
};
#endif // DAF_PLUGIN_HAS_UI

#if DAF_PLUGIN_WANT_MIDI_INPUT
// --------------------------------------------------------------------------------------------------------------------
// daf_midi_mapping

struct daf_midi_mapping : v3_midi_mapping_cpp {
    daf_midi_mapping()
    {
        // v3_funknown, static
        query_interface = query_interface_midi_mapping;
        ref = daf_static_ref;
        unref = daf_static_unref;

        // v3_midi_mapping
        map.get_midi_controller_assignment = get_midi_controller_assignment;
    }

    // ----------------------------------------------------------------------------------------------------------------
    // v3_funknown

    static v3_result V3_API query_interface_midi_mapping(void* const self, const v3_tuid iid, void** const iface)
    {
        if (v3_tuid_match(iid, v3_funknown_iid) ||
            v3_tuid_match(iid, v3_midi_mapping_iid))
        {
            d_debug("query_interface_midi_mapping => %p %s %p | OK", self, tuid2str(iid), iface);
            *iface = self;
            return V3_OK;
        }

        d_debug("query_interface_midi_mapping => %p %s %p | WARNING UNSUPPORTED", self, tuid2str(iid), iface);

        *iface = nullptr;
        return V3_NO_INTERFACE;
    }

    // ----------------------------------------------------------------------------------------------------------------
    // v3_midi_mapping

    static v3_result V3_API get_midi_controller_assignment(void*, const int32_t bus, const int16_t channel, const int16_t cc, v3_param_id* const id)
    {
        // hosts may ask about any bus, channel and controller (the validator goes past the end), so
        // anything outside what is mapped is a plain "no assignment", not an error
        if (bus != 0 || channel < 0 || channel >= 16 || cc < 0 || cc >= 130)
            return V3_FALSE;

        *id = kVst3InternalParameterMidiCC_start + channel * 130 + cc;
        return V3_TRUE;
    }

    DAF_PREVENT_HEAP_ALLOCATION
};
#endif // DAF_PLUGIN_WANT_MIDI_INPUT

// --------------------------------------------------------------------------------------------------------------------
// daf_edit_controller

struct daf_edit_controller : v3_edit_controller_cpp {
   #if DAF_VST3_USES_SEPARATE_CONTROLLER
    std::atomic_int refcounter;
   #else
    v3_funknown** const owner;
   #endif
   #if DAF_PLUGIN_HAS_UI
    ScopedPointer<daf_ctrl2view_connection_point> connectionCtrl2View;
   #endif
   #if DAF_VST3_USES_SEPARATE_CONTROLLER
    ScopedPointer<daf_comp2ctrl_connection_point> connectionComp2Ctrl;
    ScopedPointer<PluginVst3> vst3;
   #else
    ScopedPointer<PluginVst3>& vst3;
    bool initialized;
   #endif
    // cached values
    v3_component_handler** handler;
    v3_host_application** const hostApplicationFromFactory;
   #if !DAF_VST3_USES_SEPARATE_CONTROLLER
    v3_host_application** const hostApplicationFromComponent;
    v3_host_application** hostApplicationFromComponentInitialize;
   #endif
    v3_host_application** hostApplicationFromInitialize;

   #if DAF_VST3_USES_SEPARATE_CONTROLLER
    daf_edit_controller(v3_host_application** const hostApp)
        : refcounter(1),
          vst3(nullptr),
   #else
    daf_edit_controller(void* const parent, ScopedPointer<PluginVst3>& v,
                        v3_host_application** const hostApp, v3_host_application** const hostComp)
        : owner(static_cast<v3_funknown**>(parent)),
          vst3(v),
          initialized(false),
   #endif
          handler(nullptr),
          hostApplicationFromFactory(hostApp),
         #if !DAF_VST3_USES_SEPARATE_CONTROLLER
          hostApplicationFromComponent(hostComp),
          hostApplicationFromComponentInitialize(nullptr),
         #endif
          hostApplicationFromInitialize(nullptr)
    {
        d_debug("daf_edit_controller() with hostApplication %p", hostApplicationFromFactory);

        // A standalone controller takes ownership of the factory's query result.
        // An embedded controller borrows its component's host pointers.
       #if !DAF_VST3_USES_SEPARATE_CONTROLLER
        if (hostApplicationFromFactory != nullptr)
            v3_cpp_obj_ref(hostApplicationFromFactory);
        if (hostApplicationFromComponent != nullptr)
            v3_cpp_obj_ref(hostApplicationFromComponent);
       #endif

        // v3_funknown, everything custom
        query_interface = query_interface_edit_controller;
       #if DAF_VST3_USES_SEPARATE_CONTROLLER
        ref = ref_edit_controller;
        unref = unref_edit_controller;
       #else
        ref = daf_child_ref<daf_edit_controller>;
        unref = daf_child_unref<daf_edit_controller>;
       #endif

        // v3_plugin_base
        base.initialize = initialize;
        base.terminate = terminate;

        // v3_edit_controller
        ctrl.set_component_state = set_component_state;
        ctrl.set_state = set_state;
        ctrl.get_state = get_state;
        ctrl.get_parameter_count = get_parameter_count;
        ctrl.get_parameter_info = get_parameter_info;
        ctrl.get_parameter_string_for_value = get_parameter_string_for_value;
        ctrl.get_parameter_value_for_string = get_parameter_value_for_string;
        ctrl.normalised_parameter_to_plain = normalised_parameter_to_plain;
        ctrl.plain_parameter_to_normalised = plain_parameter_to_normalised;
        ctrl.get_parameter_normalised = get_parameter_normalised;
        ctrl.set_parameter_normalised = set_parameter_normalised;
        ctrl.set_component_handler = set_component_handler;
        ctrl.create_view = create_view;
    }

    ~daf_edit_controller()
    {
        d_debug("~daf_edit_controller()");
       #if DAF_PLUGIN_HAS_UI
        connectionCtrl2View = nullptr;
       #endif
       #if DAF_VST3_USES_SEPARATE_CONTROLLER
        connectionComp2Ctrl = nullptr;
        vst3 = nullptr;
       #endif

       #if !DAF_VST3_USES_SEPARATE_CONTROLLER
        if (hostApplicationFromComponent != nullptr)
            v3_cpp_obj_unref(hostApplicationFromComponent);
       #endif
        if (hostApplicationFromFactory != nullptr)
            v3_cpp_obj_unref(hostApplicationFromFactory);
    }

    // ----------------------------------------------------------------------------------------------------------------
    // v3_funknown

    static v3_result V3_API query_interface_edit_controller(void* const self, const v3_tuid iid, void** const iface)
    {
        daf_edit_controller* const controller = *static_cast<daf_edit_controller**>(self);

        if (v3_tuid_match(iid, v3_funknown_iid) ||
            v3_tuid_match(iid, v3_plugin_base_iid) ||
            v3_tuid_match(iid, v3_edit_controller_iid))
        {
            d_debug("query_interface_edit_controller => %p %s %p | OK", self, tuid2str(iid), iface);
            controller->ref(self);
            *iface = self;
            return V3_OK;
        }

        if (v3_tuid_match(iid, v3_midi_mapping_iid))
        {
           #if DAF_PLUGIN_WANT_MIDI_INPUT
            d_debug("query_interface_edit_controller => %p %s %p | OK convert static", self, tuid2str(iid), iface);
            static daf_midi_mapping midi_mapping;
            static daf_midi_mapping* midi_mapping_ptr = &midi_mapping;
            *iface = &midi_mapping_ptr;
            return V3_OK;
           #else
            d_debug("query_interface_edit_controller => %p %s %p | reject unused", self, tuid2str(iid), iface);
            *iface = nullptr;
            return V3_NO_INTERFACE;
           #endif
        }

        if (v3_tuid_match(iid, v3_connection_point_iid))
        {
           #if DAF_VST3_USES_SEPARATE_CONTROLLER
            d_debug("query_interface_edit_controller => %p %s %p | OK convert %p",
                    self, tuid2str(iid), iface, controller->connectionComp2Ctrl.get());

            if (controller->connectionComp2Ctrl == nullptr)
                controller->connectionComp2Ctrl = new daf_comp2ctrl_connection_point(self, controller->vst3);
            ++controller->refcounter;
            *iface = &controller->connectionComp2Ctrl;
            return V3_OK;
           #else
            d_debug("query_interface_edit_controller => %p %s %p | reject unwanted", self, tuid2str(iid), iface);
            *iface = nullptr;
            return V3_NO_INTERFACE;
           #endif
        }

        d_debug("query_interface_edit_controller => %p %s %p | WARNING UNSUPPORTED", self, tuid2str(iid), iface);
        *iface = nullptr;
        return V3_NO_INTERFACE;
    }

   #if DAF_VST3_USES_SEPARATE_CONTROLLER
    static uint32_t V3_API ref_edit_controller(void* const self)
    {
        daf_edit_controller* const controller = *static_cast<daf_edit_controller**>(self);
        const int refcount = ++controller->refcounter;
        d_debug("daf_edit_controller::ref => %p | refcount %i", self, refcount);
        return refcount;
    }

    static uint32_t V3_API unref_edit_controller(void* const self)
    {
        daf_edit_controller** const controllerptr = static_cast<daf_edit_controller**>(self);
        daf_edit_controller* const controller = *controllerptr;

        if (const int refcount = --controller->refcounter)
        {
            d_debug("daf_edit_controller::unref => %p | refcount %i", self, refcount);
            return refcount;
        }

        d_debug("daf_edit_controller::unref => %p | refcount is zero, deleting everything now!", self);

        delete controller;
        delete controllerptr;
        return 0;
    }
   #endif

    // ----------------------------------------------------------------------------------------------------------------
    // v3_plugin_base

    static v3_result V3_API initialize(void* const self, v3_funknown** const context)
    {
        daf_edit_controller* const controller = *static_cast<daf_edit_controller**>(self);

        // check if already initialized
       #if DAF_VST3_USES_SEPARATE_CONTROLLER
        DAF_SAFE_ASSERT_RETURN(controller->vst3 == nullptr, V3_INVALID_ARG);
       #else
        DAF_SAFE_ASSERT_RETURN(! controller->initialized, V3_INVALID_ARG);
       #endif

        // query for host application
        v3_host_application** hostApplication = nullptr;
        if (context != nullptr)
            v3_cpp_obj_query_interface(context, v3_host_application_iid, &hostApplication);

        d_debug("daf_edit_controller::initialize => %p %p | host %p", self, context, hostApplication);

        // save it for later so we can unref it
        controller->hostApplicationFromInitialize = hostApplication;

       #if DAF_VST3_USES_SEPARATE_CONTROLLER
        // provide the factory application to the plugin if this new one is missing
        if (hostApplication == nullptr)
            hostApplication = controller->hostApplicationFromFactory;

        // default early values
        if (d_nextBufferSize == 0)
            d_nextBufferSize = 1024;
        if (d_nextSampleRate <= 0.0)
            d_nextSampleRate = 44100.0;

        d_nextCanRequestParameterValueChanges = true;

        // create the actual plugin
        controller->vst3 = new PluginVst3(hostApplication, false);

        // set connection point if needed
        if (daf_comp2ctrl_connection_point* const point = controller->connectionComp2Ctrl)
        {
            if (point->other != nullptr)
                controller->vst3->comp2ctrl_connect(point->other);
        }
       #else
        // mark as initialized
        controller->initialized = true;
       #endif

        return V3_OK;
    }

    static v3_result V3_API terminate(void* self)
    {
        d_debug("daf_edit_controller::terminate => %p", self);
        daf_edit_controller* const controller = *static_cast<daf_edit_controller**>(self);

       #if DAF_VST3_USES_SEPARATE_CONTROLLER
        // check if already terminated
        DAF_SAFE_ASSERT_RETURN(controller->vst3 != nullptr, V3_INVALID_ARG);

        // delete actual plugin
        controller->vst3 = nullptr;
       #else
        // check if already terminated
        DAF_SAFE_ASSERT_RETURN(controller->initialized, V3_INVALID_ARG);

        // mark as uninitialized
        controller->initialized = false;
       #endif

        // unref host application received during initialize
        if (controller->hostApplicationFromInitialize != nullptr)
        {
            v3_cpp_obj_unref(controller->hostApplicationFromInitialize);
            controller->hostApplicationFromInitialize = nullptr;
        }

        return V3_OK;
    }

    // ----------------------------------------------------------------------------------------------------------------
    // v3_edit_controller

    static v3_result V3_API set_component_state(void* const self, v3_bstream** const stream)
    {
        d_debug("daf_edit_controller::set_component_state => %p %p", self, stream);

       #if DAF_VST3_USES_SEPARATE_CONTROLLER
        daf_edit_controller* const controller = *static_cast<daf_edit_controller**>(self);

        PluginVst3* const vst3 = controller->vst3;
        DAF_SAFE_ASSERT_RETURN(vst3 != nullptr, V3_NOT_INITIALIZED);

        return vst3->setState(stream);
       #else
        return V3_OK;

        // unused
        (void)self;
        (void)stream;
       #endif
    }

    static v3_result V3_API set_state(void* const self, v3_bstream** const stream)
    {
        d_debug("daf_edit_controller::set_state => %p %p", self, stream);

       #if DAF_VST3_USES_SEPARATE_CONTROLLER
        daf_edit_controller* const controller = *static_cast<daf_edit_controller**>(self);
        DAF_SAFE_ASSERT_RETURN(controller->vst3 != nullptr, V3_NOT_INITIALIZED);
       #endif

        return V3_NOT_IMPLEMENTED;

        // maybe unused
        (void)self;
        (void)stream;
    }

    static v3_result V3_API get_state(void* const self, v3_bstream** const stream)
    {
        d_debug("daf_edit_controller::get_state => %p %p", self, stream);

       #if DAF_VST3_USES_SEPARATE_CONTROLLER
        daf_edit_controller* const controller = *static_cast<daf_edit_controller**>(self);
        DAF_SAFE_ASSERT_RETURN(controller->vst3 != nullptr, V3_NOT_INITIALIZED);
       #endif

        return V3_NOT_IMPLEMENTED;

        // maybe unused
        (void)self;
        (void)stream;
    }

    static int32_t V3_API get_parameter_count(void* self)
    {
        // d_debug("daf_edit_controller::get_parameter_count => %p", self);
        daf_edit_controller* const controller = *static_cast<daf_edit_controller**>(self);

        PluginVst3* const vst3 = controller->vst3;
        DAF_SAFE_ASSERT_RETURN(vst3 != nullptr, V3_NOT_INITIALIZED);

        return vst3->getParameterCount();
    }

    static v3_result V3_API get_parameter_info(void* self, int32_t param_idx, v3_param_info* param_info)
    {
        // d_debug("daf_edit_controller::get_parameter_info => %p %i", self, param_idx);
        daf_edit_controller* const controller = *static_cast<daf_edit_controller**>(self);

        PluginVst3* const vst3 = controller->vst3;
        DAF_SAFE_ASSERT_RETURN(vst3 != nullptr, V3_NOT_INITIALIZED);

        return vst3->getParameterInfo(param_idx, param_info);
    }

    static v3_result V3_API get_parameter_string_for_value(void* self, v3_param_id index, double normalized, v3_str_128 output)
    {
        // NOTE very noisy, called many times
        // d_debug("daf_edit_controller::get_parameter_string_for_value => %p %u %f %p", self, index, normalized, output);
        daf_edit_controller* const controller = *static_cast<daf_edit_controller**>(self);

        PluginVst3* const vst3 = controller->vst3;
        DAF_SAFE_ASSERT_RETURN(vst3 != nullptr, V3_NOT_INITIALIZED);

        return vst3->getParameterStringForValue(index, normalized, output);
    }

    static v3_result V3_API get_parameter_value_for_string(void* self, v3_param_id index, int16_t* input, double* output)
    {
        d_debug("daf_edit_controller::get_parameter_value_for_string => %p %u %p %p", self, index, input, output);
        daf_edit_controller* const controller = *static_cast<daf_edit_controller**>(self);

        PluginVst3* const vst3 = controller->vst3;
        DAF_SAFE_ASSERT_RETURN(vst3 != nullptr, V3_NOT_INITIALIZED);

        return vst3->getParameterValueForString(index, input, output);
    }

    static double V3_API normalised_parameter_to_plain(void* self, v3_param_id index, double normalized)
    {
        d_debug("daf_edit_controller::normalised_parameter_to_plain => %p %u %f", self, index, normalized);
        daf_edit_controller* const controller = *static_cast<daf_edit_controller**>(self);

        PluginVst3* const vst3 = controller->vst3;
        DAF_SAFE_ASSERT_RETURN(vst3 != nullptr, V3_NOT_INITIALIZED);

        return vst3->normalizedParameterToPlain(index, normalized);
    }

    static double V3_API plain_parameter_to_normalised(void* self, v3_param_id index, double plain)
    {
        d_debug("daf_edit_controller::plain_parameter_to_normalised => %p %u %f", self, index, plain);
        daf_edit_controller* const controller = *static_cast<daf_edit_controller**>(self);

        PluginVst3* const vst3 = controller->vst3;
        DAF_SAFE_ASSERT_RETURN(vst3 != nullptr, V3_NOT_INITIALIZED);

        return vst3->plainParameterToNormalized(index, plain);
    }

    static double V3_API get_parameter_normalised(void* self, v3_param_id index)
    {
        daf_edit_controller* const controller = *static_cast<daf_edit_controller**>(self);

        PluginVst3* const vst3 = controller->vst3;
        DAF_SAFE_ASSERT_RETURN(vst3 != nullptr, 0.0);

        return vst3->getParameterNormalized(index);
    }

    static v3_result V3_API set_parameter_normalised(void* const self, const v3_param_id index, const double normalized)
    {
        // d_debug("daf_edit_controller::set_parameter_normalised => %p %u %f", self, index, normalized);
        daf_edit_controller* const controller = *static_cast<daf_edit_controller**>(self);

        PluginVst3* const vst3 = controller->vst3;
        DAF_SAFE_ASSERT_RETURN(vst3 != nullptr, V3_NOT_INITIALIZED);

        return vst3->setParameterNormalized(index, normalized);
    }

    static v3_result V3_API set_component_handler(void* self, v3_component_handler** handler)
    {
        d_debug("daf_edit_controller::set_component_handler => %p %p", self, handler);
        daf_edit_controller* const controller = *static_cast<daf_edit_controller**>(self);

        controller->handler = handler;

        if (PluginVst3* const vst3 = controller->vst3)
            return vst3->setComponentHandler(handler);

        return V3_NOT_INITIALIZED;
    }

    static v3_plugin_view** V3_API create_view(void* self, const char* name)
    {
        d_debug("daf_edit_controller::create_view => %p %s", self, name);

       #if DAF_PLUGIN_HAS_UI
        daf_edit_controller* const controller = *static_cast<daf_edit_controller**>(self);

        d_debug("create_view has contexts %p %p",
                controller->hostApplicationFromFactory, controller->hostApplicationFromInitialize);

        // plugin must be initialized
        PluginVst3* const vst3 = controller->vst3;
        DAF_SAFE_ASSERT_RETURN(vst3 != nullptr, nullptr);

        d_debug("daf_edit_controller::create_view => %p %s | edit-ctrl %p, factory %p",
                self, name,
                controller->hostApplicationFromInitialize,
                controller->hostApplicationFromFactory);

        // we require a host application for message creation
        v3_host_application** const host = controller->hostApplicationFromInitialize != nullptr
                                         ? controller->hostApplicationFromInitialize
                                        #if !DAF_VST3_USES_SEPARATE_CONTROLLER
                                         : controller->hostApplicationFromComponent != nullptr
                                         ? controller->hostApplicationFromComponent
                                         : controller->hostApplicationFromComponentInitialize != nullptr
                                         ? controller->hostApplicationFromComponentInitialize
                                        #endif
                                         : controller->hostApplicationFromFactory;
        DAF_SAFE_ASSERT_RETURN(host != nullptr, nullptr);

        v3_plugin_view** const view = daf_plugin_view_create(static_cast<v3_funknown**>(self),
                                                             host,
                                                             vst3->getInstancePointer(),
                                                             vst3->getSampleRate());
        DAF_SAFE_ASSERT_RETURN(view != nullptr, nullptr);

        v3_connection_point** uiconn = nullptr;
        if (v3_cpp_obj_query_interface(view, v3_connection_point_iid, &uiconn) == V3_OK)
        {
            d_debug("view connection query ok %p", uiconn);
            controller->connectionCtrl2View = new daf_ctrl2view_connection_point(controller->vst3);

            v3_connection_point** const ctrlconn = (v3_connection_point**)&controller->connectionCtrl2View;

            v3_cpp_obj(uiconn)->connect(uiconn, ctrlconn);
            v3_cpp_obj(ctrlconn)->connect(ctrlconn, uiconn);
        }
        else
        {
            controller->connectionCtrl2View = nullptr;
        }

        return view;
       #else
        return nullptr;
       #endif

        // maybe unused
        (void)self;
        (void)name;
    }
};

// --------------------------------------------------------------------------------------------------------------------
// daf_process_context_requirements

struct daf_process_context_requirements : v3_process_context_requirements_cpp {
    daf_process_context_requirements()
    {
        // v3_funknown, static
        query_interface = query_interface_process_context_requirements;
        ref = daf_static_ref;
        unref = daf_static_unref;

        // v3_process_context_requirements
        req.get_process_context_requirements = get_process_context_requirements;
    }

    // ----------------------------------------------------------------------------------------------------------------
    // v3_funknown

    static v3_result V3_API query_interface_process_context_requirements(void* const self, const v3_tuid iid, void** const iface)
    {
        if (v3_tuid_match(iid, v3_funknown_iid) ||
            v3_tuid_match(iid, v3_process_context_requirements_iid))
        {
            d_debug("query_interface_process_context_requirements => %p %s %p | OK", self, tuid2str(iid), iface);
            *iface = self;
            return V3_OK;
        }

        d_debug("query_interface_process_context_requirements => %p %s %p | WARNING UNSUPPORTED", self, tuid2str(iid), iface);

        *iface = nullptr;
        return V3_NO_INTERFACE;
    }

    // ----------------------------------------------------------------------------------------------------------------
    // v3_process_context_requirements

    static uint32_t V3_API get_process_context_requirements(void*)
    {
        return 0x0
           #if DAF_PLUGIN_WANT_TIMEPOS
            | V3_PROCESS_CTX_NEED_CONTINUOUS_TIME // V3_PROCESS_CTX_CONT_TIME_VALID
            | V3_PROCESS_CTX_NEED_PROJECT_TIME    // V3_PROCESS_CTX_PROJECT_TIME_VALID
            | V3_PROCESS_CTX_NEED_TEMPO           // V3_PROCESS_CTX_TEMPO_VALID
            | V3_PROCESS_CTX_NEED_TIME_SIG        // V3_PROCESS_CTX_TIME_SIG_VALID
            | V3_PROCESS_CTX_NEED_TRANSPORT_STATE // V3_PROCESS_CTX_PLAYING
           #endif
            ;
    }

    DAF_PREVENT_HEAP_ALLOCATION
};

// --------------------------------------------------------------------------------------------------------------------
// daf_audio_processor

struct daf_audio_processor : v3_audio_processor_cpp {
    v3_funknown** const owner;
    ScopedPointer<PluginVst3>& vst3;

    daf_audio_processor(void* const parent, ScopedPointer<PluginVst3>& v)
        : owner(static_cast<v3_funknown**>(parent)),
          vst3(v)
    {
        // v3_funknown
        query_interface = query_interface_audio_processor;
        ref = daf_child_ref<daf_audio_processor>;
        unref = daf_child_unref<daf_audio_processor>;

        // v3_audio_processor
        proc.set_bus_arrangements = set_bus_arrangements;
        proc.get_bus_arrangement = get_bus_arrangement;
        proc.can_process_sample_size = can_process_sample_size;
        proc.get_latency_samples = get_latency_samples;
        proc.setup_processing = setup_processing;
        proc.set_processing = set_processing;
        proc.process = process;
        proc.get_tail_samples = get_tail_samples;
    }

    // ----------------------------------------------------------------------------------------------------------------
    // v3_funknown

    static v3_result V3_API query_interface_audio_processor(void* const self, const v3_tuid iid, void** const iface)
    {
        daf_audio_processor* const processor = *static_cast<daf_audio_processor**>(self);

        if (v3_tuid_match(iid, v3_funknown_iid) ||
            v3_tuid_match(iid, v3_audio_processor_iid))
        {
            d_debug("query_interface_audio_processor => %p %s %p | OK", self, tuid2str(iid), iface);
            processor->ref(self);
            *iface = self;
            return V3_OK;
        }

        if (v3_tuid_match(iid, v3_process_context_requirements_iid))
        {
            d_debug("query_interface_audio_processor => %p %s %p | OK convert static", self, tuid2str(iid), iface);
            static daf_process_context_requirements context_req;
            static daf_process_context_requirements* context_req_ptr = &context_req;
            *iface = &context_req_ptr;
            return V3_OK;
        }

        d_debug("query_interface_audio_processor => %p %s %p | WARNING UNSUPPORTED", self, tuid2str(iid), iface);

        *iface = nullptr;
        return V3_NO_INTERFACE;
    }

    // ----------------------------------------------------------------------------------------------------------------
    // v3_audio_processor

    static v3_result V3_API set_bus_arrangements(void* const self,
                                                 v3_speaker_arrangement* const inputs, const int32_t num_inputs,
                                                 v3_speaker_arrangement* const outputs, const int32_t num_outputs)
    {
        // NOTE this is called a bunch of times in JUCE hosts
        d_debug("daf_audio_processor::set_bus_arrangements => %p %p %i %p %i",
                self, inputs, num_inputs, outputs, num_outputs);
        daf_audio_processor* const processor = *static_cast<daf_audio_processor**>(self);

        PluginVst3* const vst3 = processor->vst3;
        DAF_SAFE_ASSERT_RETURN(vst3 != nullptr, V3_NOT_INITIALIZED);

        return processor->vst3->setBusArrangements(inputs, num_inputs, outputs, num_outputs);
    }

    static v3_result V3_API get_bus_arrangement(void* const self, const int32_t bus_direction,
                                                const int32_t idx, v3_speaker_arrangement* const arr)
    {
        d_debug("daf_audio_processor::get_bus_arrangement => %p %s %i %p",
                self, v3_bus_direction_str(bus_direction), idx, arr);
        daf_audio_processor* const processor = *static_cast<daf_audio_processor**>(self);

        PluginVst3* const vst3 = processor->vst3;
        DAF_SAFE_ASSERT_RETURN(vst3 != nullptr, V3_NOT_INITIALIZED);

        return processor->vst3->getBusArrangement(bus_direction, idx, arr);
    }

    static v3_result V3_API can_process_sample_size(void*, const int32_t symbolic_sample_size)
    {
        // NOTE runs during RT
        // d_debug("daf_audio_processor::can_process_sample_size => %i", symbolic_sample_size);
        return symbolic_sample_size == V3_SAMPLE_32 ? V3_OK : V3_NOT_IMPLEMENTED;
    }

    static uint32_t V3_API get_latency_samples(void* const self)
    {
        d_debug("daf_audio_processor::get_latency_samples => %p", self);
        daf_audio_processor* const processor = *static_cast<daf_audio_processor**>(self);

        PluginVst3* const vst3 = processor->vst3;
        DAF_SAFE_ASSERT_RETURN(vst3 != nullptr, 0);

        return processor->vst3->getLatencySamples();
    }

    static v3_result V3_API setup_processing(void* const self, v3_process_setup* const setup)
    {
        d_debug("daf_audio_processor::setup_processing => %p %p", self, setup);
        daf_audio_processor* const processor = *static_cast<daf_audio_processor**>(self);

        PluginVst3* const vst3 = processor->vst3;
        DAF_SAFE_ASSERT_RETURN(vst3 != nullptr, V3_NOT_INITIALIZED);

        d_debug("daf_audio_processor::setup_processing => %p %p | %d %f", self, setup, setup->max_block_size, setup->sample_rate);

        d_nextBufferSize = setup->max_block_size;
        d_nextSampleRate = setup->sample_rate;
        return processor->vst3->setupProcessing(setup);
    }

    static v3_result V3_API set_processing(void* const self, const v3_bool state)
    {
        d_debug("daf_audio_processor::set_processing => %p %u", self, state);
        daf_audio_processor* const processor = *static_cast<daf_audio_processor**>(self);

        PluginVst3* const vst3 = processor->vst3;
        DAF_SAFE_ASSERT_RETURN(vst3 != nullptr, V3_NOT_INITIALIZED);

        return processor->vst3->setProcessing(state);
    }

    static v3_result V3_API process(void* const self, v3_process_data* const data)
    {
        // NOTE runs during RT
        // d_debug("daf_audio_processor::process => %p", self);
        daf_audio_processor* const processor = *static_cast<daf_audio_processor**>(self);

        PluginVst3* const vst3 = processor->vst3;
        DAF_SAFE_ASSERT_RETURN(vst3 != nullptr, V3_NOT_INITIALIZED);

        return processor->vst3->process(data);
    }

    static uint32_t V3_API get_tail_samples(void* const self)
    {
        d_debug("daf_audio_processor::get_tail_samples => %p", self);
        daf_audio_processor* const processor = *static_cast<daf_audio_processor**>(self);

        PluginVst3* const vst3 = processor->vst3;
        DAF_SAFE_ASSERT_RETURN(vst3 != nullptr, 0);

        return processor->vst3->getTailSamples();
    }
};

// --------------------------------------------------------------------------------------------------------------------
// daf_component

struct daf_component : v3_component_cpp {
    std::atomic_int refcounter;
    ScopedPointer<daf_audio_processor> processor;
   #if DAF_VST3_USES_SEPARATE_CONTROLLER
    ScopedPointer<daf_comp2ctrl_connection_point> connectionComp2Ctrl;
   #else
    ScopedPointer<daf_edit_controller> controller;
   #endif
    ScopedPointer<PluginVst3> vst3;
    v3_host_application** const hostApplicationFromFactory;
    v3_host_application** hostApplicationFromInitialize;

    daf_component(v3_host_application** const host)
        : refcounter(1),
          hostApplicationFromFactory(host),
          hostApplicationFromInitialize(nullptr)
    {
        d_debug("daf_component() with hostApplication %p", hostApplicationFromFactory);

        // The factory transfers the reference returned by query_interface.

        // v3_funknown, everything custom
        query_interface = query_interface_component;
        ref = ref_component;
        unref = unref_component;

        // v3_plugin_base
        base.initialize = initialize;
        base.terminate = terminate;

        // v3_component
        comp.get_controller_class_id = get_controller_class_id;
        comp.set_io_mode = set_io_mode;
        comp.get_bus_count = get_bus_count;
        comp.get_bus_info = get_bus_info;
        comp.get_routing_info = get_routing_info;
        comp.activate_bus = activate_bus;
        comp.set_active = set_active;
        comp.set_state = set_state;
        comp.get_state = get_state;
    }

    ~daf_component()
    {
        d_debug("~daf_component()");
        processor = nullptr;
       #if DAF_VST3_USES_SEPARATE_CONTROLLER
        connectionComp2Ctrl = nullptr;
       #else
        controller = nullptr;
       #endif
        vst3 = nullptr;

        if (hostApplicationFromFactory != nullptr)
            v3_cpp_obj_unref(hostApplicationFromFactory);
    }

    // ----------------------------------------------------------------------------------------------------------------
    // v3_funknown

    static v3_result V3_API query_interface_component(void* const self, const v3_tuid iid, void** const iface)
    {
        daf_component* const component = *static_cast<daf_component**>(self);

        if (v3_tuid_match(iid, v3_funknown_iid) ||
            v3_tuid_match(iid, v3_plugin_base_iid) ||
            v3_tuid_match(iid, v3_component_iid))
        {
            d_debug("query_interface_component => %p %s %p | OK", self, tuid2str(iid), iface);
            ++component->refcounter;
            *iface = self;
            return V3_OK;
        }

        if (v3_tuid_match(iid, v3_midi_mapping_iid))
        {
           #if DAF_PLUGIN_WANT_MIDI_INPUT
            d_debug("query_interface_component => %p %s %p | OK convert static", self, tuid2str(iid), iface);
            static daf_midi_mapping midi_mapping;
            static daf_midi_mapping* midi_mapping_ptr = &midi_mapping;
            *iface = &midi_mapping_ptr;
            return V3_OK;
           #else
            d_debug("query_interface_component => %p %s %p | reject unused", self, tuid2str(iid), iface);
            *iface = nullptr;
            return V3_NO_INTERFACE;
           #endif
        }

        if (v3_tuid_match(iid, v3_audio_processor_iid))
        {
            d_debug("query_interface_component => %p %s %p | OK convert %p",
                    self, tuid2str(iid), iface, component->processor.get());

            if (component->processor == nullptr)
                component->processor = new daf_audio_processor(self, component->vst3);
            ++component->refcounter;
            *iface = &component->processor;
            return V3_OK;
        }

        if (v3_tuid_match(iid, v3_connection_point_iid))
        {
           #if DAF_VST3_USES_SEPARATE_CONTROLLER
            d_debug("query_interface_component => %p %s %p | OK convert %p",
                    self, tuid2str(iid), iface, component->connectionComp2Ctrl.get());

            if (component->connectionComp2Ctrl == nullptr)
                component->connectionComp2Ctrl = new daf_comp2ctrl_connection_point(self, component->vst3);
            ++component->refcounter;
            *iface = &component->connectionComp2Ctrl;
            return V3_OK;
           #else
            d_debug("query_interface_component => %p %s %p | reject unwanted", self, tuid2str(iid), iface);
            *iface = nullptr;
            return V3_NO_INTERFACE;
           #endif
        }

        if (v3_tuid_match(iid, v3_edit_controller_iid))
        {
           #if !DAF_VST3_USES_SEPARATE_CONTROLLER
            d_debug("query_interface_component => %p %s %p | OK convert %p",
                    self, tuid2str(iid), iface, component->controller.get());

            if (component->controller == nullptr)
                component->controller = new daf_edit_controller(self, component->vst3,
                                                                component->hostApplicationFromFactory,
                                                                component->hostApplicationFromInitialize);
            ++component->refcounter;
            *iface = &component->controller;
            return V3_OK;
           #else
            d_debug("query_interface_component => %p %s %p | reject unwanted", self, tuid2str(iid), iface);
            *iface = nullptr;
            return V3_NO_INTERFACE;
           #endif
        }

        d_debug("query_interface_component => %p %s %p | WARNING UNSUPPORTED", self, tuid2str(iid), iface);
        *iface = nullptr;
        return V3_NO_INTERFACE;
    }

    static uint32_t V3_API ref_component(void* const self)
    {
        daf_component* const component = *static_cast<daf_component**>(self);
        const int refcount = ++component->refcounter;
        d_debug("daf_component::ref => %p | refcount %i", self, refcount);
        return refcount;
    }

    static uint32_t V3_API unref_component(void* const self)
    {
        daf_component** const componentptr = static_cast<daf_component**>(self);
        daf_component* const component = *componentptr;

        if (const int refcount = --component->refcounter)
        {
            d_debug("daf_component::unref => %p | refcount %i", self, refcount);
            return refcount;
        }

        d_debug("daf_component::unref => %p | refcount is zero, deleting everything now!", self);

        delete component;
        delete componentptr;
        return 0;
    }

    // ----------------------------------------------------------------------------------------------------------------
    // v3_plugin_base

    static v3_result V3_API initialize(void* const self, v3_funknown** const context)
    {
        daf_component* const component = *static_cast<daf_component**>(self);

        // check if already initialized
        DAF_SAFE_ASSERT_RETURN(component->vst3 == nullptr, V3_INVALID_ARG);

        // query for host application
        v3_host_application** hostApplication = nullptr;
        if (context != nullptr)
            v3_cpp_obj_query_interface(context, v3_host_application_iid, &hostApplication);

        d_debug("daf_component::initialize => %p %p | hostApplication %p", self, context, hostApplication);

        // save it for later so we can unref it
        component->hostApplicationFromInitialize = hostApplication;

       #if !DAF_VST3_USES_SEPARATE_CONTROLLER
        // save it in edit controller too, needed for some hosts
        if (component->controller != nullptr)
            component->controller->hostApplicationFromComponentInitialize = hostApplication;
       #endif

        // provide the factory application to the plugin if this new one is missing
        if (hostApplication == nullptr)
            hostApplication = component->hostApplicationFromFactory;

        // default early values
        if (d_nextBufferSize == 0)
            d_nextBufferSize = 1024;
        if (d_nextSampleRate <= 0.0)
            d_nextSampleRate = 44100.0;

        d_nextCanRequestParameterValueChanges = true;

        // create the actual plugin
        component->vst3 = new PluginVst3(hostApplication, true);

       #if DAF_VST3_USES_SEPARATE_CONTROLLER
        // set connection point if needed
        if (daf_comp2ctrl_connection_point* const point = component->connectionComp2Ctrl)
        {
            if (point->other != nullptr)
                component->vst3->comp2ctrl_connect(point->other);
        }
       #endif

        return V3_OK;
    }

    static v3_result V3_API terminate(void* const self)
    {
        d_debug("daf_component::terminate => %p", self);
        daf_component* const component = *static_cast<daf_component**>(self);

        // check if already terminated
        DAF_SAFE_ASSERT_RETURN(component->vst3 != nullptr, V3_INVALID_ARG);

        // delete actual plugin
        component->vst3 = nullptr;

       #if !DAF_VST3_USES_SEPARATE_CONTROLLER
        // remove previous host application saved during initialize
        if (component->controller != nullptr)
            component->controller->hostApplicationFromComponentInitialize = nullptr;
       #endif

        // unref host application received during initialize
        if (component->hostApplicationFromInitialize != nullptr)
        {
            v3_cpp_obj_unref(component->hostApplicationFromInitialize);
            component->hostApplicationFromInitialize = nullptr;
        }

        return V3_OK;
    }

    // ----------------------------------------------------------------------------------------------------------------
    // v3_component

    static v3_result V3_API get_controller_class_id(void*, v3_tuid class_id)
    {
        d_debug("daf_component::get_controller_class_id => %p", class_id);

        std::memcpy(class_id, daf_tuid_controller, sizeof(v3_tuid));
        return V3_OK;
    }

    static v3_result V3_API set_io_mode(void* const self, const int32_t io_mode)
    {
        d_debug("daf_component::set_io_mode => %p %i", self, io_mode);

        daf_component* const component = *static_cast<daf_component**>(self);

        PluginVst3* const vst3 = component->vst3;
        // It must be called *before* "initialize".
        DAF_SAFE_ASSERT_RETURN(vst3 == nullptr, V3_NOT_INITIALIZED);

        // TODO
        return V3_NOT_IMPLEMENTED;

        // unused
        (void)io_mode;
    }

    static int32_t V3_API get_bus_count(void* const self, const int32_t media_type, const int32_t bus_direction)
    {
        // NOTE runs during RT
        // d_debug("daf_component::get_bus_count => %p %s %s",
        //          self, v3_media_type_str(media_type), v3_bus_direction_str(bus_direction));
        daf_component* const component = *static_cast<daf_component**>(self);

        PluginVst3* const vst3 = component->vst3;
        DAF_SAFE_ASSERT_RETURN(vst3 != nullptr, V3_NOT_INITIALIZED);

        const int32_t ret = vst3->getBusCount(media_type, bus_direction);
        // d_debug("daf_component::get_bus_count returns %i", ret);
        return ret;
    }

    static v3_result V3_API get_bus_info(void* const self, const int32_t media_type, const int32_t bus_direction,
                                         const int32_t bus_idx, v3_bus_info* const info)
    {
        d_debug("daf_component::get_bus_info => %p %s %s %i %p",
                self, v3_media_type_str(media_type), v3_bus_direction_str(bus_direction), bus_idx, info);
        daf_component* const component = *static_cast<daf_component**>(self);

        PluginVst3* const vst3 = component->vst3;
        DAF_SAFE_ASSERT_RETURN(vst3 != nullptr, V3_NOT_INITIALIZED);

        return vst3->getBusInfo(media_type, bus_direction, bus_idx, info);
    }

    static v3_result V3_API get_routing_info(void* const self, v3_routing_info* const input, v3_routing_info* const output)
    {
        d_debug("daf_component::get_routing_info => %p %p %p", self, input, output);
        daf_component* const component = *static_cast<daf_component**>(self);

        PluginVst3* const vst3 = component->vst3;
        DAF_SAFE_ASSERT_RETURN(vst3 != nullptr, V3_NOT_INITIALIZED);

        return vst3->getRoutingInfo(input, output);
    }

    static v3_result V3_API activate_bus(void* const self, const int32_t media_type, const int32_t bus_direction,
                                         const int32_t bus_idx, const v3_bool state)
    {
        // NOTE this is called a bunch of times
        // d_debug("daf_component::activate_bus => %p %s %s %i %u",
        //         self, v3_media_type_str(media_type), v3_bus_direction_str(bus_direction), bus_idx, state);
        daf_component* const component = *static_cast<daf_component**>(self);

        PluginVst3* const vst3 = component->vst3;
        DAF_SAFE_ASSERT_RETURN(vst3 != nullptr, V3_NOT_INITIALIZED);

        return vst3->activateBus(media_type, bus_direction, bus_idx, state);
    }

    static v3_result V3_API set_active(void* const self, const v3_bool state)
    {
        d_debug("daf_component::set_active => %p %u", self, state);
        daf_component* const component = *static_cast<daf_component**>(self);

        PluginVst3* const vst3 = component->vst3;
        DAF_SAFE_ASSERT_RETURN(vst3 != nullptr, V3_NOT_INITIALIZED);

        return component->vst3->setActive(state);
    }

    static v3_result V3_API set_state(void* const self, v3_bstream** const stream)
    {
        d_debug("daf_component::set_state => %p", self);
        daf_component* const component = *static_cast<daf_component**>(self);

        PluginVst3* const vst3 = component->vst3;
        DAF_SAFE_ASSERT_RETURN(vst3 != nullptr, V3_NOT_INITIALIZED);

        return vst3->setState(stream);
    }

    static v3_result V3_API get_state(void* const self, v3_bstream** const stream)
    {
        d_debug("daf_component::get_state => %p %p", self, stream);
        daf_component* const component = *static_cast<daf_component**>(self);

        PluginVst3* const vst3 = component->vst3;
        DAF_SAFE_ASSERT_RETURN(vst3 != nullptr, V3_NOT_INITIALIZED);

        return vst3->getState(stream);
    }
};

// --------------------------------------------------------------------------------------------------------------------
// Dummy plugin to get data from

static ScopedPointer<PluginExporter> sPlugin;

static const char* getPluginCategories()
{
    static String categories;
    static bool firstInit = true;

    if (firstInit)
    {
       #ifdef DAF_PLUGIN_VST3_CATEGORIES
        categories = DAF_PLUGIN_VST3_CATEGORIES;
       #elif DAF_PLUGIN_IS_SYNTH
        categories = "Instrument";
       #else
        categories = "Fx";
       #endif
        firstInit = false;

        // An empty category is considered invalid in Cubase
        DAF_SAFE_ASSERT(categories.isNotEmpty());
    }

    return categories.buffer();
}

static const char* getPluginVersion()
{
    static String version;

    if (version.isEmpty())
    {
        const uint32_t versionNum = sPlugin->getVersion();

        char versionBuf[64];
        std::snprintf(versionBuf, sizeof(versionBuf)-1, "%d.%d.%d",
                      (versionNum >> 16) & 0xff,
                      (versionNum >>  8) & 0xff,
                      (versionNum >>  0) & 0xff);
        versionBuf[sizeof(versionBuf)-1] = '\0';
        version = versionBuf;
    }

    return version.buffer();
}

// --------------------------------------------------------------------------------------------------------------------
// daf_plugin_compatibility

#ifdef DAF_VST3_COMPATIBLE_OTHER_UID_LAYOUT
// A class id as the 32 hex digits the VST3 SDK prints for it on this platform (FUID::toString), which is
// how the compatibility JSON and a host's session name it: COM GUID fields on Windows, plain bytes elsewhere.
static void daf_tuid_sdk_string(const daf_tuid tuid, char str[33])
{
    const uint8_t* const bytes = reinterpret_cast<const uint8_t*>(tuid);

   #if V3_COM_COMPAT
    static constexpr const uint8_t order[16] = { 3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15 };
   #else
    static constexpr const uint8_t order[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
   #endif

    for (int i = 0; i < 16; ++i)
        std::snprintf(str + i * 2, 3, "%02X", bytes[order[i]]);
}

// Tells the host that the audio module class replaces its id under the other layout, so a session that
// holds that id loads this plugin. Hosts ask once, while they scan the module.
struct daf_plugin_compatibility : v3_plugin_compatibility_cpp {
    std::atomic_int refcounter;

    daf_plugin_compatibility()
        : refcounter(1)
    {
        query_interface = query_interface_compatibility;
        ref = ref_compatibility;
        unref = unref_compatibility;
        compat.get_compatibility_json = get_compatibility_json;
    }

    static v3_result V3_API query_interface_compatibility(void* const self, const v3_tuid iid, void** const iface)
    {
        daf_plugin_compatibility* const compatibility = *static_cast<daf_plugin_compatibility**>(self);

        if (v3_tuid_match(iid, v3_funknown_iid) || v3_tuid_match(iid, v3_plugin_compatibility_iid))
        {
            ++compatibility->refcounter;
            *iface = self;
            return V3_OK;
        }

        *iface = nullptr;
        return V3_NO_INTERFACE;
    }

    static uint32_t V3_API ref_compatibility(void* const self)
    {
        return ++(*static_cast<daf_plugin_compatibility**>(self))->refcounter;
    }

    static uint32_t V3_API unref_compatibility(void* const self)
    {
        daf_plugin_compatibility** const compatibilityptr = static_cast<daf_plugin_compatibility**>(self);
        daf_plugin_compatibility* const compatibility = *compatibilityptr;

        if (const int refcount = --compatibility->refcounter)
            return refcount;

        delete compatibility;
        delete compatibilityptr;
        return 0;
    }

    static v3_result V3_API get_compatibility_json(void*, v3_bstream** const stream)
    {
        d_debug("daf_plugin_compatibility::get_compatibility_json => %p", stream);
        DAF_SAFE_ASSERT_RETURN(stream != nullptr, V3_INVALID_ARG);

        char current[33], other[33];
        daf_tuid_sdk_string(daf_tuid_class, current);
        daf_tuid_sdk_string(daf_tuid_class_other, other);

        char json[128];
        const int size = std::snprintf(json, sizeof(json), "[{\"New\":\"%s\",\"Old\":[\"%s\"]}]", current, other);
        DAF_SAFE_ASSERT_RETURN(size > 0 && size < static_cast<int>(sizeof(json)), V3_INTERNAL_ERR);

        int32_t written = 0;
        const v3_result res = v3_cpp_obj(stream)->write(stream, json, size, &written);
        return res == V3_OK && written == size ? V3_OK : V3_INTERNAL_ERR;
    }
};
#endif // DAF_VST3_COMPATIBLE_OTHER_UID_LAYOUT

// --------------------------------------------------------------------------------------------------------------------
// daf_factory

struct daf_factory : v3_plugin_factory_cpp {
    std::atomic_int refcounter;

    // cached values
    v3_funknown** hostContext;

    daf_factory()
        : refcounter(1),
          hostContext(nullptr)
    {
        // v3_funknown, static
        query_interface = query_interface_factory;
        ref = ref_factory;
        unref = unref_factory;

        // v3_plugin_factory
        v1.get_factory_info = get_factory_info;
        v1.num_classes = num_classes;
        v1.get_class_info = get_class_info;
        v1.create_instance = create_instance;

        // v3_plugin_factory_2
        v2.get_class_info_2 = get_class_info_2;

        // v3_plugin_factory_3
        v3.get_class_info_utf16 = get_class_info_utf16;
        v3.set_host_context = set_host_context;
    }

    ~daf_factory()
    {
        // unref old context if there is one
        if (hostContext != nullptr)
            v3_cpp_obj_unref(hostContext);
    }

    // ----------------------------------------------------------------------------------------------------------------
    // v3_funknown

    static v3_result V3_API query_interface_factory(void* const self, const v3_tuid iid, void** const iface)
    {
        daf_factory* const factory = *static_cast<daf_factory**>(self);

        if (v3_tuid_match(iid, v3_funknown_iid) ||
            v3_tuid_match(iid, v3_plugin_factory_iid) ||
            v3_tuid_match(iid, v3_plugin_factory_2_iid) ||
            v3_tuid_match(iid, v3_plugin_factory_3_iid))
        {
            d_debug("query_interface_factory => %p %s %p | OK", self, tuid2str(iid), iface);
            ++factory->refcounter;
            *iface = self;
            return V3_OK;
        }

        d_debug("query_interface_factory => %p %s %p | WARNING UNSUPPORTED", self, tuid2str(iid), iface);

        *iface = nullptr;
        return V3_NO_INTERFACE;
    }

    static uint32_t V3_API ref_factory(void* const self)
    {
        daf_factory* const factory = *static_cast<daf_factory**>(self);
        const int refcount = ++factory->refcounter;
        d_debug("ref_factory::ref => %p | refcount %i", self, refcount);
        return refcount;
    }

    static uint32_t V3_API unref_factory(void* const self)
    {
        daf_factory** const factoryptr = static_cast<daf_factory**>(self);
        daf_factory* const factory = *factoryptr;

        if (const int refcount = --factory->refcounter)
        {
            d_debug("unref_factory::unref => %p | refcount %i", self, refcount);
            return refcount;
        }

        d_debug("unref_factory::unref => %p | refcount is zero, deleting factory", self);

        delete factory;
        delete factoryptr;
        return 0;
    }

    // ----------------------------------------------------------------------------------------------------------------
    // v3_plugin_factory

    static v3_result V3_API get_factory_info(void*, v3_factory_info* const info)
    {
        d_debug("daf_factory::get_factory_info => %p", info);
        std::memset(info, 0, sizeof(*info));

        info->flags = 0x10; // unicode
        d_strncpy(info->vendor, sPlugin->getMaker(), ARRAY_SIZE(info->vendor));
        d_strncpy(info->url, sPlugin->getHomePage(), ARRAY_SIZE(info->url));
        // d_strncpy(info->email, "", ARRAY_SIZE(info->email)); // TODO
        return V3_OK;
    }

    // The classes in the order the factory lists them: the component, the edit-controller when it is a
    // class of its own (otherwise it is cast from the component), then the compatibility declaration.
    enum {
        kClassComponent = 0,
       #if DAF_VST3_USES_SEPARATE_CONTROLLER
        kClassController,
       #endif
       #ifdef DAF_VST3_COMPATIBLE_OTHER_UID_LAYOUT
        kClassCompatibility,
       #endif
        kClassCount
    };

    // The id and category of a listed class. False for an index the factory does not list.
    static bool fillClassIdentity(const int32_t idx, v3_tuid class_id, char category[32])
    {
        const daf_tuid* tuid;
        const char* name;

        switch (idx)
        {
        case kClassComponent:
            tuid = &daf_tuid_class;
            name = "Audio Module Class";
            break;
       #if DAF_VST3_USES_SEPARATE_CONTROLLER
        case kClassController:
            tuid = &daf_tuid_controller;
            name = "Component Controller Class";
            break;
       #endif
       #ifdef DAF_VST3_COMPATIBLE_OTHER_UID_LAYOUT
        case kClassCompatibility:
            tuid = &daf_tuid_compatibility;
            name = V3_PLUGIN_COMPATIBILITY_CLASS;
            break;
       #endif
        default:
            return false;
        }

        std::memcpy(class_id, *tuid, sizeof(v3_tuid));
        d_strncpy(category, name, 32);
        return true;
    }

    static int32_t V3_API num_classes(void*)
    {
        d_debug("daf_factory::num_classes");
        return kClassCount;
    }

    static v3_result V3_API get_class_info(void*, const int32_t idx, v3_class_info* const info)
    {
        d_debug("daf_factory::get_class_info => %i %p", idx, info);
        std::memset(info, 0, sizeof(*info));
        DAF_SAFE_ASSERT_RETURN(fillClassIdentity(idx, info->class_id, info->category), V3_INVALID_ARG);

        info->cardinality = 0x7FFFFFFF;
        d_strncpy(info->name, sPlugin->getName(), ARRAY_SIZE(info->name));

        return V3_OK;
    }

    static v3_result V3_API create_instance(void* self, const v3_tuid class_id, const v3_tuid iid, void** const instance)
    {
        d_debug("daf_factory::create_instance => %p %s %s %p", self, tuid2str(class_id), tuid2str(iid), instance);
        DAF_SAFE_ASSERT_RETURN(instance != nullptr, V3_INVALID_ARG);
        daf_factory* const factory = *static_cast<daf_factory**>(self);

        // a host that tests the pointer and not the result must not find what it left there
        *instance = nullptr;

       #ifdef DAF_VST3_COMPATIBLE_OTHER_UID_LAYOUT
        // the compatibility declaration needs nothing from the host
        if (v3_tuid_match(class_id, *(const v3_tuid*)&daf_tuid_compatibility))
        {
            if (! v3_tuid_match(iid, v3_plugin_compatibility_iid) && ! v3_tuid_match(iid, v3_funknown_iid))
                return V3_NO_INTERFACE;

            daf_plugin_compatibility** const compatibilityptr = new daf_plugin_compatibility*;
            *compatibilityptr = new daf_plugin_compatibility();
            *instance = static_cast<void*>(compatibilityptr);
            return V3_OK;
        }
       #endif

        // query for host application
        v3_host_application** hostApplication = nullptr;
        if (factory->hostContext != nullptr)
            v3_cpp_obj_query_interface(factory->hostContext, v3_host_application_iid, &hostApplication);

        // create component, also for a host that asks by the id a session saved under the other layout
        const bool isComponentClass = v3_tuid_match(class_id, *(const v3_tuid*)&daf_tuid_class)
           #ifdef DAF_VST3_COMPATIBLE_OTHER_UID_LAYOUT
            || v3_tuid_match(class_id, *(const v3_tuid*)&daf_tuid_class_other)
           #endif
            ;

        if (isComponentClass && (v3_tuid_match(iid, v3_component_iid) || v3_tuid_match(iid, v3_funknown_iid)))
        {
            daf_component** const componentptr = new daf_component*;
            *componentptr = new daf_component(hostApplication);
            *instance = static_cast<void*>(componentptr);
            return V3_OK;
        }

       #if DAF_VST3_USES_SEPARATE_CONTROLLER
        // create edit controller
        if (v3_tuid_match(class_id, *(const v3_tuid*)&daf_tuid_controller) && (v3_tuid_match(iid, v3_edit_controller_iid) ||
                                                                               v3_tuid_match(iid, v3_funknown_iid)))
        {
            daf_edit_controller** const controllerptr = new daf_edit_controller*;
            *controllerptr = new daf_edit_controller(hostApplication);
            *instance = static_cast<void*>(controllerptr);
            return V3_OK;
        }
       #endif

        // unsupported, roll back host application
        if (hostApplication != nullptr)
            v3_cpp_obj_unref(hostApplication);

        return V3_NO_INTERFACE;
    }

    // ----------------------------------------------------------------------------------------------------------------
    // v3_plugin_factory_2

    static v3_result V3_API get_class_info_2(void*, const int32_t idx, v3_class_info_2* const info)
    {
        d_debug("daf_factory::get_class_info_2 => %i %p", idx, info);
        std::memset(info, 0, sizeof(*info));
        DAF_SAFE_ASSERT_RETURN(fillClassIdentity(idx, info->class_id, info->category), V3_INVALID_ARG);

        info->cardinality = 0x7FFFFFFF;
       #if DAF_VST3_USES_SEPARATE_CONTROLLER || !DAF_PLUGIN_HAS_UI
        info->class_flags = V3_DISTRIBUTABLE;
       #endif
        d_strncpy(info->sub_categories, getPluginCategories(), ARRAY_SIZE(info->sub_categories));
        d_strncpy(info->name, sPlugin->getName(), ARRAY_SIZE(info->name));
        d_strncpy(info->vendor, sPlugin->getMaker(), ARRAY_SIZE(info->vendor));
        d_strncpy(info->version, getPluginVersion(), ARRAY_SIZE(info->version));
        d_strncpy(info->sdk_version, "VST 3.7.4", ARRAY_SIZE(info->sdk_version));

        return V3_OK;
    }

    // ------------------------------------------------------------------------------------------------------------
    // v3_plugin_factory_3

    static v3_result V3_API get_class_info_utf16(void*, const int32_t idx, v3_class_info_3* const info)
    {
        d_debug("daf_factory::get_class_info_utf16 => %i %p", idx, info);
        std::memset(info, 0, sizeof(*info));
        DAF_SAFE_ASSERT_RETURN(fillClassIdentity(idx, info->class_id, info->category), V3_INVALID_ARG);

        info->cardinality = 0x7FFFFFFF;
       #if DAF_VST3_USES_SEPARATE_CONTROLLER || !DAF_PLUGIN_HAS_UI
        info->class_flags = V3_DISTRIBUTABLE;
       #endif
        d_strncpy(info->sub_categories, getPluginCategories(), ARRAY_SIZE(info->sub_categories));
        DAF_NAMESPACE::strncpy_utf16(info->name, sPlugin->getName(), ARRAY_SIZE(info->name));
        DAF_NAMESPACE::strncpy_utf16(info->vendor, sPlugin->getMaker(), ARRAY_SIZE(info->vendor));
        DAF_NAMESPACE::strncpy_utf16(info->version, getPluginVersion(), ARRAY_SIZE(info->version));
        DAF_NAMESPACE::strncpy_utf16(info->sdk_version, "VST 3.7.4", ARRAY_SIZE(info->sdk_version));

        return V3_OK;
    }

    static v3_result V3_API set_host_context(void* const self, v3_funknown** const context)
    {
        d_debug("daf_factory::set_host_context => %p %p", self, context);
        daf_factory* const factory = *static_cast<daf_factory**>(self);

        // unref old context if there is one
        if (factory->hostContext != nullptr)
            v3_cpp_obj_unref(factory->hostContext);

        // store new context
        factory->hostContext = context;

        // make sure the object keeps being valid for a while
        if (context != nullptr)
            v3_cpp_obj_ref(context);

        return V3_OK;
    }
};

END_NAMESPACE_DAF

// --------------------------------------------------------------------------------------------------------------------
// VST3 entry point

DAF_PLUGIN_EXPORT
const void* GetPluginFactory(void);

const void* GetPluginFactory(void)
{
    USE_NAMESPACE_DAF;
    daf_factory** const factoryptr = new daf_factory*;
    *factoryptr = new daf_factory;
    return static_cast<void*>(factoryptr);
}

// --------------------------------------------------------------------------------------------------------------------
// OS specific module load

#if defined(DAF_OS_MAC)
# define ENTRYFNNAME bundleEntry
# define ENTRYFNNAMEARGS void*
# define EXITFNNAME bundleExit
#elif defined(DAF_OS_WINDOWS)
# define ENTRYFNNAME InitDll
# define ENTRYFNNAMEARGS void
# define EXITFNNAME ExitDll
#else
# define ENTRYFNNAME ModuleEntry
# define ENTRYFNNAMEARGS void*
# define EXITFNNAME ModuleExit
#endif

// Several loaders in one process may enter the module, a host and a plugin that hosts plugins for example: what the
// first entry sets up stays until the last of them has left.
static DAF_NAMESPACE::Mutex sModuleMutex;
static uint32_t sModuleEntryCount = 0;

DAF_PLUGIN_EXPORT
bool ENTRYFNNAME(ENTRYFNNAMEARGS);

bool ENTRYFNNAME(ENTRYFNNAMEARGS)
{
    USE_NAMESPACE_DAF;

    const MutexLocker cml(sModuleMutex);

    if (sModuleEntryCount++ != 0)
        return true;

    // find plugin bundle
    static String bundlePath;
    if (bundlePath.isEmpty())
    {
        String tmpPath(getBinaryFilename());
        tmpPath.truncate(tmpPath.rfind(DAF_OS_SEP));
        tmpPath.truncate(tmpPath.rfind(DAF_OS_SEP));

        if (tmpPath.endsWith(DAF_OS_SEP_STR "Contents"))
        {
            tmpPath.truncate(tmpPath.rfind(DAF_OS_SEP));
            bundlePath = tmpPath;
            d_nextBundlePath = bundlePath.buffer();
        }
        else
        {
            bundlePath = "error";
        }
    }

    // init dummy plugin and set uniqueId
    if (sPlugin == nullptr)
    {
        // set valid but dummy values
        d_nextBufferSize = 512;
        d_nextSampleRate = 44100.0;
        d_nextPluginIsDummy = true;
        d_nextCanRequestParameterValueChanges = true;

        // Create dummy plugin to get data from
        sPlugin = new PluginExporter(nullptr, nullptr, nullptr, nullptr);

        // unset
        d_nextBufferSize = 0;
        d_nextSampleRate = 0.0;
        d_nextPluginIsDummy = false;
        d_nextCanRequestParameterValueChanges = false;

        // word 2 lies outside the GUID fields, so DAF_VST3_CROSS_PLATFORM_UID leaves it as is
        daf_tuid_class[2] = daf_tuid_component[2] = daf_tuid_controller[2]
            = daf_tuid_processor[2] = daf_tuid_view[2] = sPlugin->getUniqueId();
       #ifdef DAF_VST3_COMPATIBLE_OTHER_UID_LAYOUT
        daf_tuid_class_other[2] = daf_tuid_compatibility[2] = sPlugin->getUniqueId();
       #endif
    }

    return true;
}

DAF_PLUGIN_EXPORT
bool EXITFNNAME(void);

bool EXITFNNAME(void)
{
    USE_NAMESPACE_DAF;

    const MutexLocker cml(sModuleMutex);

    if (sModuleEntryCount == 0)
        return false;

    if (--sModuleEntryCount == 0)
        sPlugin = nullptr;

    return true;
}

#undef ENTRYFNNAME
#undef EXITFNNAME

// --------------------------------------------------------------------------------------------------------------------
