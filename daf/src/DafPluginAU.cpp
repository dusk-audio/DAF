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

// TODO
// - g_nextBundlePath vs d_nextBundlePath cleanup

#include "DafPluginInternal.hpp"
#include "../DafPluginUtils.hpp"

#if DAF_PLUGIN_WANT_MIDI_INPUT
# include "../extra/RingBuffer.hpp"
#endif

#include <AudioUnit/AudioUnit.h>
#include <AudioToolbox/AudioUnitUtilities.h>
#include <pthread.h>
#include <sched.h>

#include "DafPluginAUBufferList.hpp"
#if DAF_PLUGIN_WANT_MIDI_INPUT
# include "DafPluginAUMidiInput.hpp"
# include <mach/mach.h>
# include <mach/thread_policy.h>
#endif
#if DAF_PLUGIN_WANT_MIDI_OUTPUT
# include "DafPluginAUMidiOutput.hpp"
#endif
#if DAF_PLUGIN_HAS_UI
# include "DafPluginAUUILink.hpp"
#endif

#include <algorithm>
#include <condition_variable>
#include <map>
#include <mutex>
#include <vector>

#ifndef DAF_PLUGIN_BRAND_ID
# error DAF_PLUGIN_BRAND_ID undefined!
#endif

#ifndef DAF_PLUGIN_UNIQUE_ID
# error DAF_PLUGIN_UNIQUE_ID undefined!
#endif

START_NAMESPACE_DAF

// --------------------------------------------------------------------------------------------------------------------

#ifndef __MAC_12_3
enum {
    kAudioUnitProperty_MIDIOutputBufferSizeHint = 66,
};
#endif

// --------------------------------------------------------------------------------------------------------------------

static const char* AudioUnitPropertyID2Str(const AudioUnitPropertyID prop) noexcept
{
    switch (prop)
    {
    #define PROP(s) case s: return #s;
    PROP(kAudioUnitProperty_ClassInfo)
    PROP(kAudioUnitProperty_MakeConnection)
    PROP(kAudioUnitProperty_SampleRate)
    PROP(kAudioUnitProperty_ParameterList)
    PROP(kAudioUnitProperty_ParameterInfo)
   #if !TARGET_OS_IPHONE
    PROP(kAudioUnitProperty_FastDispatch)
   #endif
    PROP(kAudioUnitProperty_CPULoad)
    PROP(kAudioUnitProperty_StreamFormat)
    PROP(kAudioUnitProperty_ElementCount)
    PROP(kAudioUnitProperty_Latency)
    PROP(kAudioUnitProperty_SupportedNumChannels)
    PROP(kAudioUnitProperty_MaximumFramesPerSlice)
    PROP(kAudioUnitProperty_ParameterValueStrings)
    PROP(kAudioUnitProperty_AudioChannelLayout)
    PROP(kAudioUnitProperty_TailTime)
    PROP(kAudioUnitProperty_BypassEffect)
    PROP(kAudioUnitProperty_LastRenderError)
    PROP(kAudioUnitProperty_SetRenderCallback)
    PROP(kAudioUnitProperty_FactoryPresets)
    PROP(kAudioUnitProperty_RenderQuality)
    PROP(kAudioUnitProperty_HostCallbacks)
    PROP(kAudioUnitProperty_InPlaceProcessing)
    PROP(kAudioUnitProperty_ElementName)
    PROP(kAudioUnitProperty_SupportedChannelLayoutTags)
    PROP(kAudioUnitProperty_PresentPreset)
    PROP(kAudioUnitProperty_DependentParameters)
    PROP(kAudioUnitProperty_InputSamplesInOutput)
    PROP(kAudioUnitProperty_ShouldAllocateBuffer)
    PROP(kAudioUnitProperty_FrequencyResponse)
    PROP(kAudioUnitProperty_ParameterHistoryInfo)
    PROP(kAudioUnitProperty_NickName)
    PROP(kAudioUnitProperty_OfflineRender)
    PROP(kAudioUnitProperty_ParameterIDName)
    PROP(kAudioUnitProperty_ParameterStringFromValue)
    PROP(kAudioUnitProperty_ParameterClumpName)
    PROP(kAudioUnitProperty_ParameterValueFromString)
    PROP(kAudioUnitProperty_PresentationLatency)
    PROP(kAudioUnitProperty_ClassInfoFromDocument)
    PROP(kAudioUnitProperty_RequestViewController)
    PROP(kAudioUnitProperty_ParametersForOverview)
    PROP(kAudioUnitProperty_SupportsMPE)
    PROP(kAudioUnitProperty_RenderContextObserver)
    PROP(kAudioUnitProperty_LastRenderSampleTime)
    PROP(kAudioUnitProperty_LoadedOutOfProcess)
   #if !TARGET_OS_IPHONE
    PROP(kAudioUnitProperty_SetExternalBuffer)
    PROP(kAudioUnitProperty_GetUIComponentList)
    PROP(kAudioUnitProperty_CocoaUI)
    PROP(kAudioUnitProperty_IconLocation)
    PROP(kAudioUnitProperty_AUHostIdentifier)
   #endif
    PROP(kAudioUnitProperty_MIDIOutputCallbackInfo)
    PROP(kAudioUnitProperty_MIDIOutputCallback)
    PROP(kAudioUnitProperty_MIDIOutputEventListCallback)
    PROP(kAudioUnitProperty_AudioUnitMIDIProtocol)
    PROP(kAudioUnitProperty_HostMIDIProtocol)
    PROP(kAudioUnitProperty_MIDIOutputBufferSizeHint)
    PROP(kMusicDeviceProperty_DualSchedulingMode)
    #undef PROP
    // DAF specific properties
    #define PROPX(s) (s[0] << 24) | (s[1] << 16) | (s[2] << 8) | (s[3] << 0)
    #define PROP(s) case PROPX(#s): return #s;
    PROP(DPFi)
    PROP(DPFe)
    PROP(DPFp)
    PROP(DPFn)
    PROP(DPFo)
    PROP(DPFl)
    PROP(DPFs)
    PROP(DPFa)
    PROP(DPFu)
    #undef PROP
    #undef PROPX
    }
    return "[unknown]";
}

static const char* AudioUnitScope2Str(const AudioUnitScope scope) noexcept
{
    switch (scope)
    {
    #define SCOPE(s) case s: return #s;
    SCOPE(kAudioUnitScope_Global)
    SCOPE(kAudioUnitScope_Input)
    SCOPE(kAudioUnitScope_Output)
    SCOPE(kAudioUnitScope_Group)
    SCOPE(kAudioUnitScope_Part)
    SCOPE(kAudioUnitScope_Note)
    SCOPE(kAudioUnitScope_Layer)
    SCOPE(kAudioUnitScope_LayerItem)
    #undef SCOPE
    }
    return "[unknown]";
}

static const char* AudioUnitSelector2Str(const SInt16 selector) noexcept
{
    switch (selector)
    {
    #define SEL(s) case s: return #s;
    SEL(kAudioUnitInitializeSelect)
    SEL(kAudioUnitUninitializeSelect)
    SEL(kAudioUnitGetPropertyInfoSelect)
    SEL(kAudioUnitGetPropertySelect)
    SEL(kAudioUnitSetPropertySelect)
    SEL(kAudioUnitAddPropertyListenerSelect)
    SEL(kAudioUnitRemovePropertyListenerSelect)
    SEL(kAudioUnitRemovePropertyListenerWithUserDataSelect)
    SEL(kAudioUnitAddRenderNotifySelect)
    SEL(kAudioUnitRemoveRenderNotifySelect)
    SEL(kAudioUnitGetParameterSelect)
    SEL(kAudioUnitSetParameterSelect)
    SEL(kAudioUnitScheduleParametersSelect)
    SEL(kAudioUnitRenderSelect)
    SEL(kAudioUnitResetSelect)
    SEL(kAudioUnitComplexRenderSelect)
    SEL(kAudioUnitProcessSelect)
    SEL(kAudioUnitProcessMultipleSelect)
    SEL(kMusicDeviceMIDIEventSelect)
    SEL(kMusicDeviceSysExSelect)
    SEL(kMusicDevicePrepareInstrumentSelect)
    SEL(kMusicDeviceReleaseInstrumentSelect)
    SEL(kMusicDeviceStartNoteSelect)
    SEL(kMusicDeviceStopNoteSelect)
    SEL(kMusicDeviceMIDIEventListSelect)
    SEL(kAudioOutputUnitStartSelect)
    SEL(kAudioOutputUnitStopSelect)
    #undef SEL
    }
    return "[unknown]";
}

#if 0
static OSStatus FastDispatchGetParameter(void*, AudioUnitParameterID, AudioUnitScope, AudioUnitElement, Float32*);
static OSStatus FastDispatchSetParameter(void*, AudioUnitParameterID, AudioUnitScope, AudioUnitElement, Float32, UInt32);
static OSStatus FastDispatchRender(void*, AudioUnitRenderActionFlags*, const AudioTimeStamp*, UInt32, UInt32, AudioBufferList*);
#endif

// --------------------------------------------------------------------------------------------------------------------

static constexpr const uint32_t kType = d_cconst(STRINGIFY(DAF_PLUGIN_AU_TYPE));
static constexpr const uint32_t kSubType = d_cconst(STRINGIFY(DAF_PLUGIN_UNIQUE_ID));
static constexpr const uint32_t kManufacturer = d_cconst(STRINGIFY(DAF_PLUGIN_BRAND_ID));

static constexpr const uint32_t kWantedAudioFormat = 0
                                                   | kAudioFormatFlagsNativeFloatPacked
                                                   | kAudioFormatFlagIsNonInterleaved;

// A plugin without audio (an aumi) still gets an output element: a host sets the unit's sample rate on an element,
// and renders the unit through it (Apple's AUv3 bridge renders one either way, with no buffers when it has no
// element). The element plays silence at whatever channel count the host sets (2 until it does); the plugin is given
// no audio, as before.
#define DAF_AU_SILENT_OUTPUT (DAF_PLUGIN_NUM_INPUTS + DAF_PLUGIN_NUM_OUTPUTS == 0)
#define DAF_AU_OUTPUT_ELEMENT (DAF_PLUGIN_NUM_OUTPUTS != 0 || DAF_AU_SILENT_OUTPUT)

#if DAF_AU_SILENT_OUTPUT
static constexpr const uint16_t kSilentOutputDefaultChannels = 2;
static constexpr const uint16_t kSilentOutputMaxChannels = 64;
#endif

static constexpr const AUChannelInfo kChannelInfo[] = {
   #if DAF_AU_SILENT_OUTPUT
    // any number of output channels, as kAudioUnitProperty_SupportedNumChannels writes it
    { 0, -1 },
   #else
    { DAF_PLUGIN_NUM_INPUTS, DAF_PLUGIN_NUM_OUTPUTS },
   #endif
   #ifdef DAF_PLUGIN_EXTRA_IO
    DAF_PLUGIN_EXTRA_IO
   #endif
};

#if DAF_PLUGIN_NUM_OUTPUTS != 0
// The widest output layout the wrapper accepts: DAF_PLUGIN_EXTRA_IO may name more outputs than DAF_PLUGIN_NUM_OUTPUTS.
static constexpr uint32_t widestOutputLayout(const uint32_t index = 0, const uint32_t widest = 0) noexcept
{
    return index == ARRAY_SIZE(kChannelInfo)
        ? widest
        : widestOutputLayout(index + 1, kChannelInfo[index].outChannels > static_cast<int>(widest)
                                            ? static_cast<uint32_t>(kChannelInfo[index].outChannels) : widest);
}

static constexpr const uint32_t kMaxOutputChannels = widestOutputLayout();
#endif

#ifdef DAF_PLUGIN_EXTRA_IO
#if DAF_PLUGIN_NUM_INPUTS + DAF_PLUGIN_NUM_OUTPUTS == 0
#error DAF_PLUGIN_EXTRA_IO defined but no IO available
#endif

static inline
bool isOutputNumChannelsValid(const uint16_t numChannels)
{
    for (uint16_t i = 0; i < ARRAY_SIZE(kChannelInfo); ++i)
    {
        if (kChannelInfo[i].outChannels == numChannels)
            return true;
    }
    return false;
}

static inline
bool isNumChannelsComboValid(const uint16_t numInputs, const uint16_t numOutputs)
{
    for (uint16_t i = 0; i < ARRAY_SIZE(kChannelInfo); ++i)
    {
        if (kChannelInfo[i].inChannels == numInputs && kChannelInfo[i].outChannels == numOutputs)
            return true;
    }
    return false;
}
#endif

// --------------------------------------------------------------------------------------------------------------------

struct PropertyListener {
    AudioUnitPropertyID prop;
    AudioUnitPropertyListenerProc proc;
    void* userData;
};

struct RenderListener {
    AURenderCallback proc;
    void* userData;
};

#if DAF_PLUGIN_NUM_INPUTS != 0
struct AUInputBus {
    uint32_t groupId;
    uint16_t declaredChannels;
    uint16_t channels;
    bool grouped;
    bool sidechain;
    AudioUnitConnection connection;
    AURenderCallbackStruct renderCallback;
    Float64 sampleRate;
    AUBufferList bufferList;

    AUInputBus() noexcept
        : groupId(kPortGroupNone),
          declaredChannels(0),
          channels(0),
          grouped(false),
          sidechain(false),
          connection(),
          renderCallback(),
          sampleRate(0.0),
          bufferList()
    {
        std::memset(&connection, 0, sizeof(connection));
        std::memset(&renderCallback, 0, sizeof(renderCallback));
    }

    bool hasSource() const noexcept
    {
        return connection.sourceAudioUnit != nullptr || renderCallback.inputProc != nullptr;
    }
};
#endif

typedef std::vector<PropertyListener> PropertyListeners;
typedef std::vector<RenderListener> RenderListeners;

#if DAF_PLUGIN_WANT_MIDI_INPUT || DAF_PLUGIN_WANT_MIDI_OUTPUT
// What MIDI one render takes in is kMaxMidiEvents messages, and this many bytes for the sysex among them longer than
// MidiEvent::kDataSize; the output list has room for all of it (kMidiOutputListSize).
static constexpr const uint32_t kMidiInputSysExBytes = 16384;
#endif

#if DAF_PLUGIN_WANT_MIDI_INPUT
// The threads MIDI calls come on (see AUMidiInputQueue). A real-time one is a time-constraint thread, as CoreAudio and
// hosts render on. A thread asks the kernel, a Mach call of about half a microsecond, when one of its MIDI calls finds
// the queue's guard taken. Only a thread found real-time keeps the answer, in a thread-specific slot (on macOS part of
// the thread, so keeping it allocates nothing): a render thread asks once, and still counts as real-time when later
// used as an ordinary thread (an offline render reusing the host's audio thread, say), so its MIDI calls that find the
// guard taken give up after realTimeWaitMicros(). A thread found ordinary keeps nothing and asks again at its next such
// call, as it may have been made time-constraint since and must not then wait without bound, as an ordinary thread
// does. Asking again costs it nothing that matters: it asks while it waits for the guard, not while it holds it.
class AUMidiCallThreads
{
public:
    // On the main thread, when a unit is made, before any of its MIDI calls: the slot.
    static void prepare() noexcept
    {
        static pthread_once_t once = PTHREAD_ONCE_INIT;
        pthread_once(&once, createSlot);
    }

    // When the plugin is unloaded: the slot back, so that loading it again does not take another.
    static void release() noexcept
    {
        if (sSlotReady.exchange(false, std::memory_order_acq_rel))
            pthread_key_delete(sSlot);
    }

    static bool isRealTime() noexcept
    {
        if (! sSlotReady.load(std::memory_order_acquire))
            return askKernel();
        if (reinterpret_cast<uintptr_t>(pthread_getspecific(sSlot)) == kRealTime)
            return true;
        const bool realTime = askKernel();
        if (realTime)
            pthread_setspecific(sSlot, reinterpret_cast<void*>(kRealTime));
        return realTime;
    }

    // Many times what one append holds the guard for (a 16384-byte sysex is copied in about a microsecond), and a
    // small part of what a render may take. The MIDI calls of one render cycle together wait no longer.
    static uint32_t realTimeWaitMicros() noexcept
    {
        return 50;
    }

private:
    enum : uintptr_t { kRealTime = 1 }; // a slot never set reads 0
    static pthread_key_t sSlot;
    static std::atomic<bool> sSlotReady;

    static void createSlot()
    {
        sSlotReady.store(pthread_key_create(&sSlot, nullptr) == 0, std::memory_order_release);
    }

    static bool askKernel() noexcept
    {
        thread_time_constraint_policy_data_t policy;
        mach_msg_type_number_t count = THREAD_TIME_CONSTRAINT_POLICY_COUNT;
        boolean_t isDefault = false;
        return thread_policy_get(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY,
                                 reinterpret_cast<thread_policy_t>(&policy), &count, &isDefault) == KERN_SUCCESS
            && ! isDefault;
    }
};
pthread_key_t AUMidiCallThreads::sSlot;
std::atomic<bool> AUMidiCallThreads::sSlotReady(false);
static struct AUMidiCallThreadsUnload
{
    ~AUMidiCallThreadsUnload() noexcept { AUMidiCallThreads::release(); }
} sAUMidiCallThreadsUnload;

// A message with no room is dropped whole and the MIDI call returns an error (see AUMidiInputQueue, auMIDIEvent and
// auSysEx); a sysex longer than kMidiInputSysExBytes never fits.
typedef AUMidiInputQueue<kMaxMidiEvents, kMidiInputSysExBytes, AUMidiCallThreads> MidiInputQueue;
#endif

#if DAF_PLUGIN_WANT_MIDI_OUTPUT
// Each output packet goes where MIDIPacketNext, the rule hosts read the list with, finds it (see AUMidiPacketList).
struct CoreMIDIPacketNext
{
    static MIDIPacket* next(const MIDIPacket* const packet) noexcept
    {
        return MIDIPacketNext(packet);
    }
};
typedef AUMidiPacketList<CoreMIDIPacketNext> MidiOutputList;

// Room to send on everything one render takes in, on every architecture: kMaxMidiEvents messages of up to
// MidiEvent::kDataSize bytes, at ARM's stride (the wider), and kMidiInputSysExBytes more for the sysex among them, as a
// long message takes no more than its bytes and the room of a short one. 24580 bytes, so the longest sysex one run
// can send is 24566 bytes (less the list's 4-byte header and a packet's 10), as its first message. writeMidiEvent()
// returns false for a message that does not fit and sends nothing of it.
static constexpr const uint32_t kMidiOutputListSize = MidiOutputList::sizeFor(kMaxMidiEvents, MidiEvent::kDataSize)
                                                    + kMidiInputSysExBytes;
static_assert(kMidiOutputListSize <= 65536, "CoreMIDI's largest packet list is 65536 bytes");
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
#if DAF_PLUGIN_WANT_TIMEPOS
static constexpr const double kDefaultTicksPerBeat = 1920.0;
#endif

typedef std::map<const String, String> StringMap;

// --------------------------------------------------------------------------------------------------------------------

class PluginAU
{
public:
    PluginAU(const AudioUnit component)
        : fPlugin(this, writeMidiCallback, requestParameterValueChangeCallback, updateStateValueCallback),
          fComponent(component),
        #if DAF_PLUGIN_HAS_UI
          fUILink(new AUUILink()),
        #endif
          fLastRenderError(noErr),
          fPropertyListeners(),
          fRenderListeners(),
        #if DAF_PLUGIN_NUM_INPUTS != 0
          fInputBusCount(0),
         #ifdef DAF_PLUGIN_EXTRA_IO
          fNumInputs(DAF_PLUGIN_NUM_INPUTS),
         #endif
        #endif
        #if DAF_AU_OUTPUT_ELEMENT
          fSampleRateForOutput(d_nextSampleRate),
         #ifdef DAF_PLUGIN_EXTRA_IO
          fNumOutputs(DAF_PLUGIN_NUM_OUTPUTS),
         #endif
         #if DAF_AU_SILENT_OUTPUT
          fSilentOutputChannels(kSilentOutputDefaultChannels),
         #endif
        #endif
          fAudioBufferList(),
          fChannelInfoCount(0),
          fUsingRenderListeners(false),
          fInitialized(false),
          fPendingParameters(nullptr),
          fHasPendingParameters(false),
          fHasPendingRenderError(false),
          fWatchId(nextWatchId()),
        #if DAF_PLUGIN_WANT_LATENCY
          fRenderedLatency(0),
          fNotifiedLatency(0),
        #endif
          fRenderGuard(0),
          fNotificationQueueOwner(0),
          fQueuedNotificationCount(0),
          fParameterCount(fPlugin.getParameterCount()),
          fLastParameterValues(nullptr),
          fBypassParameterIndex(UINT32_MAX),
          fResetParameterIndex(UINT32_MAX)
       #if DAF_PLUGIN_WANT_MIDI_OUTPUT
        , fMidiOutputList(kMidiOutputListSize)
       #endif
       #if DAF_PLUGIN_WANT_PROGRAMS
        , fLastFactoryProgram(0)
        , fProgramCount(fPlugin.getProgramCount())
        , fFactoryPresetsData(nullptr)
       #endif
       #if DAF_PLUGIN_WANT_STATE
        , fStateCount(fPlugin.getStateCount())
       #endif
    {
        if (fParameterCount != 0)
        {
            fLastParameterValues = new std::atomic<float>[fParameterCount];
            fPendingParameters = new std::atomic<bool>[fParameterCount];

            for (uint32_t i=0; i<fParameterCount; ++i)
            {
                fLastParameterValues[i] = fPlugin.getParameterValue(i);
                fPendingParameters[i] = false;
                if (fPlugin.isParameterOutputOrTrigger(i))
                    fOutputOrTriggerIndices.push_back(i);

                switch (fPlugin.getParameterDesignation(i))
                {
                case kParameterDesignationNull:
                    break;
                case kParameterDesignationBypass:
                    fBypassParameterIndex = i;
                    break;
                case kParameterDesignationReset:
                    fResetParameterIndex = i;
                    break;
                }
            }
        }

       #if DAF_PLUGIN_NUM_INPUTS != 0
        configureInputBuses();
       #else
        configureChannelInfo();
       #endif

       #if DAF_PLUGIN_WANT_MIDI_INPUT
        AUMidiCallThreads::prepare();
       #endif

       #if DAF_PLUGIN_WANT_MIDI_OUTPUT
        std::memset(&fMidiOutput, 0, sizeof(fMidiOutput));
       #endif

       #if DAF_PLUGIN_WANT_PROGRAMS
        if (fProgramCount != 0)
        {
            fFactoryPresetsData = new AUPreset[fProgramCount];
            std::memset(fFactoryPresetsData, 0, sizeof(AUPreset) * fProgramCount);

            for (uint32_t i=0; i<fProgramCount; ++i)
            {
                fFactoryPresetsData[i].presetNumber = i;

                if (const CFStringRef nameRef = CFStringCreateWithCString(nullptr,
                                                                          fPlugin.getProgramName(i),
                                                                          kCFStringEncodingUTF8))
                    fFactoryPresetsData[i].presetName = nameRef;
                else
                    fFactoryPresetsData[i].presetName = CFSTR("");
            }
        }
        else
        {
            fFactoryPresetsData = new AUPreset[1];
            std::memset(fFactoryPresetsData, 0, sizeof(AUPreset));

            fFactoryPresetsData->presetNumber = 0;
            fFactoryPresetsData->presetName = CFSTR("Default");
        }
       #endif

        fPresentPreset.presetNumber = -1;
        fPresentPreset.presetName = CFSTR("");

       #if DAF_PLUGIN_WANT_STATE
        for (uint32_t i=0; i<fStateCount; ++i)
        {
            const String& dkey(fPlugin.getStateKey(i));
            fStateMap[dkey] = fPlugin.getStateDefaultValue(i);
        }
       #endif

       #if DAF_PLUGIN_WANT_TIMEPOS
        std::memset(&fHostCallbackInfo, 0, sizeof(fHostCallbackInfo));
        fTimePosition.bbt.ticksPerBeat = kDefaultTicksPerBeat;
       #endif
    }

    ~PluginAU()
    {
       #if DAF_PLUGIN_HAS_UI
        // First, while the plugin is whole: a UI can outlive the instance, see DafPluginAUUILink.hpp.
        fUILink->unitDisposed();
        fUILink->release();
       #endif
        leaveListenerWatch();
        delete[] fLastParameterValues;
        delete[] fPendingParameters;
        CFRelease(fPresentPreset.presetName);

        reallocAudioBufferList(false);

       #if DAF_PLUGIN_WANT_PROGRAMS
        for (uint32_t i=0; i<fProgramCount; ++i)
            CFRelease(fFactoryPresetsData[i].presetName);
        delete[] fFactoryPresetsData;
       #endif
    }

    OSStatus auInitialize()
    {
       #ifdef DAF_PLUGIN_EXTRA_IO
        if (! updatePluginAudioPortIO())
            return kAudioUnitErr_FormatNotSupported;
       #endif

        if (! reallocAudioBufferList(true))
            return kAudio_ParamError;

       #if DAF_PLUGIN_WANT_MIDI_INPUT
        fMidiInput.clear();
       #endif
       #if DAF_PLUGIN_WANT_MIDI_OUTPUT
        fMidiOutputList.clear();
       #endif
       #if DAF_PLUGIN_WANT_TIMEPOS
        fTimePosition.clear();
        fTimePosition.bbt.ticksPerBeat = kDefaultTicksPerBeat;
       #endif

        fPlugin.activate();
       #if DAF_PLUGIN_WANT_LATENCY
        // activate() may have moved the latency (a new sample rate or buffer size). The watch tells the listeners
        // on the main thread, whichever thread initializes the unit, and from then on whenever render sees it move.
        fRenderedLatency.store(fPlugin.getLatency(), std::memory_order_relaxed);
       #endif
        setInitialized(true);
        return noErr;
    }

    OSStatus auUninitialize()
    {
        setInitialized(false);
        fPlugin.deactivateIfNeeded();

        reallocAudioBufferList(false);
        return noErr;
    }

    OSStatus auGetPropertyInfo(const AudioUnitPropertyID inProp,
                               const AudioUnitScope inScope,
                               const AudioUnitElement inElement,
                               UInt32& outDataSize,
                               Boolean& outWritable)
    {
        switch (inProp)
        {
        case kAudioUnitProperty_ClassInfo:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            outDataSize = sizeof(CFPropertyListRef);
            outWritable = true;
            return noErr;

        case kAudioUnitProperty_MakeConnection:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Input, inScope, kAudioUnitErr_InvalidScope);
           #if DAF_PLUGIN_NUM_INPUTS != 0
            DAF_SAFE_ASSERT_UINT_RETURN(inElement < fInputBusCount, inElement, kAudioUnitErr_InvalidElement);
            outDataSize = sizeof(AudioUnitConnection);
            outWritable = true;
            return noErr;
           #else
            return kAudioUnitErr_InvalidProperty;
           #endif

        case kAudioUnitProperty_SampleRate:
           #if DAF_PLUGIN_NUM_INPUTS != 0
            if (inScope == kAudioUnitScope_Input)
            {
                DAF_SAFE_ASSERT_UINT_RETURN(inElement < fInputBusCount, inElement, kAudioUnitErr_InvalidElement);
                outDataSize = sizeof(Float64);
                outWritable = true;
                return noErr;
            }
           #endif
           #if DAF_AU_OUTPUT_ELEMENT
            if (inScope == kAudioUnitScope_Output)
            {
                DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
                outDataSize = sizeof(Float64);
                outWritable = true;
                return noErr;
            }
           #endif
            return kAudioUnitErr_InvalidScope;

        case kAudioUnitProperty_ParameterList:
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            outDataSize = inScope == kAudioUnitScope_Global ? sizeof(AudioUnitParameterID) * fParameterCount : 0;
            outWritable = false;
            return noErr;

        case kAudioUnitProperty_ParameterInfo:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement < fParameterCount, inElement, kAudioUnitErr_InvalidElement);
            outDataSize = sizeof(AudioUnitParameterInfo);
            outWritable = false;
            return noErr;

        case kAudioUnitProperty_ParameterValueStrings:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement < fParameterCount, inElement, kAudioUnitErr_InvalidElement);
            if (! hasParameterValueStrings(inElement))
                return kAudioUnitErr_InvalidProperty;
            outDataSize = sizeof(CFArrayRef);
            outWritable = false;
            return noErr;

        case kAudioUnitProperty_ParameterStringFromValue:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            outDataSize = sizeof(AudioUnitParameterStringFromValue);
            outWritable = false;
            return noErr;

        case kAudioUnitProperty_ParameterValueFromString:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            outDataSize = sizeof(AudioUnitParameterValueFromString);
            outWritable = false;
            return noErr;

       #if 0
        case kAudioUnitProperty_FastDispatch:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            outDataSize = sizeof(void*);
            outWritable = false;
            return noErr;
       #endif

        case kAudioUnitProperty_StreamFormat:
           #if DAF_PLUGIN_NUM_INPUTS != 0
            if (inScope == kAudioUnitScope_Input)
            {
                DAF_SAFE_ASSERT_UINT_RETURN(inElement < fInputBusCount, inElement, kAudioUnitErr_InvalidElement);
                outDataSize = sizeof(AudioStreamBasicDescription);
                outWritable = true;
                return noErr;
            }
           #endif
           #if DAF_AU_OUTPUT_ELEMENT
            if (inScope == kAudioUnitScope_Output)
            {
                DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
                outDataSize = sizeof(AudioStreamBasicDescription);
                outWritable = true;
                return noErr;
            }
           #endif
            return kAudioUnitErr_InvalidScope;

        case kAudioUnitProperty_ElementCount:
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            outDataSize = sizeof(UInt32);
            outWritable = false;
            return noErr;

        case kAudioUnitProperty_Latency:
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            /* Every unit answers, as the AU SDK's AUBase does; without DAF_PLUGIN_WANT_LATENCY the latency is
             * none. A unit that failed the query played dry in REAPER: it kept rendering the unit and mixed the
             * track without its output. */
            if (inScope == kAudioUnitScope_Global)
            {
                outDataSize = sizeof(Float64);
                outWritable = false;
                return noErr;
            }
            return kAudioUnitErr_InvalidProperty;

        case kAudioUnitProperty_TailTime:
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
           #if DAF_PLUGIN_WANT_TAIL
            if (inScope == kAudioUnitScope_Global)
            {
                outDataSize = sizeof(Float64);
                outWritable = false;
                return noErr;
            }
           #endif
            return kAudioUnitErr_InvalidProperty;

        case kAudioUnitProperty_SupportedNumChannels:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            outDataSize = sizeof(AUChannelInfo) * fChannelInfoCount;
            outWritable = false;
            return noErr;

        case kAudioUnitProperty_MaximumFramesPerSlice:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            outDataSize = sizeof(UInt32);
            outWritable = true;
            return noErr;

        case kAudioUnitProperty_BypassEffect:
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            if (inScope == kAudioUnitScope_Global && fBypassParameterIndex != UINT32_MAX)
            {
                outDataSize = sizeof(UInt32);
                outWritable = true;
                return noErr;
            }
            return kAudioUnitErr_InvalidProperty;

        case kAudioUnitProperty_LastRenderError:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            outDataSize = sizeof(OSStatus);
            outWritable = false;
            return noErr;

        case kAudioUnitProperty_SetRenderCallback:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Input, inScope, kAudioUnitErr_InvalidScope);
           #if DAF_PLUGIN_NUM_INPUTS != 0
            DAF_SAFE_ASSERT_UINT_RETURN(inElement < fInputBusCount, inElement, kAudioUnitErr_InvalidElement);
            outDataSize = sizeof(AURenderCallbackStruct);
            outWritable = true;
            return noErr;
           #else
            return kAudioUnitErr_InvalidProperty;
           #endif

        case kAudioUnitProperty_FactoryPresets:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
           #if DAF_PLUGIN_WANT_PROGRAMS
            outDataSize = sizeof(CFArrayRef);
            outWritable = false;
            return noErr;
           #else
            return kAudioUnitErr_InvalidProperty;
           #endif

        case kAudioUnitProperty_HostCallbacks:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
           #if DAF_PLUGIN_WANT_TIMEPOS
            outDataSize = sizeof(HostCallbackInfo);
            outWritable = true;
            return noErr;
           #else
            return kAudioUnitErr_InvalidProperty;
           #endif

        case kAudioUnitProperty_InPlaceProcessing:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
           #if DAF_PLUGIN_NUM_INPUTS != 0 && DAF_PLUGIN_NUM_OUTPUTS != 0
            // constant for this unit, which never processes in place; see the getter
            outDataSize = sizeof(UInt32);
            outWritable = false;
            return noErr;
           #else
            return kAudioUnitErr_InvalidProperty;
           #endif

        case kAudioUnitProperty_PresentPreset:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            outDataSize = sizeof(AUPreset);
            outWritable = true;
            return noErr;

        case kAudioUnitProperty_SupportsMPE:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
           #if DAF_PLUGIN_WANT_MIDI_AS_MPE
            outDataSize = sizeof(UInt32);
            outWritable = false;
            return noErr;
           #else
            return kAudioUnitErr_InvalidProperty;
           #endif

        case kAudioUnitProperty_CocoaUI:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
           #if DAF_PLUGIN_HAS_UI
            outDataSize = sizeof(AudioUnitCocoaViewInfo);
            outWritable = false;
            return noErr;
           #else
            return kAudioUnitErr_InvalidProperty;
           #endif

        case kAudioUnitProperty_MIDIOutputCallbackInfo:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
           #if DAF_PLUGIN_WANT_MIDI_OUTPUT
            outDataSize = sizeof(CFArrayRef);
            outWritable = false;
            return noErr;
           #else
            return kAudioUnitErr_InvalidProperty;
           #endif

        case kAudioUnitProperty_MIDIOutputCallback:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
           #if DAF_PLUGIN_WANT_MIDI_OUTPUT
            outDataSize = sizeof(AUMIDIOutputCallbackStruct);
            outWritable = true;
            return noErr;
           #else
            return kAudioUnitErr_InvalidProperty;
           #endif

        case kAudioUnitProperty_AudioUnitMIDIProtocol:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            // FIXME implement the event list stuff
           #if 0 && (DAF_PLUGIN_WANT_MIDI_INPUT || DAF_PLUGIN_WANT_MIDI_OUTPUT)
            outDataSize = sizeof(SInt32);
            outWritable = false;
            return noErr;
           #else
            return kAudioUnitErr_InvalidProperty;
           #endif

        case 'DPFi':
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            outDataSize = sizeof(uint16_t);
            outWritable = true;
            return noErr;

        case 'DPFt':
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            outDataSize = sizeof(uint16_t);
            outWritable = true;
            return noErr;

        case 'DPFe':
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement < fParameterCount, inElement, kAudioUnitErr_InvalidElement);
            outDataSize = sizeof(uint8_t);
            outWritable = true;
            return noErr;

        case 'DPFp':
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement < fParameterCount, inElement, kAudioUnitErr_InvalidElement);
            outDataSize = sizeof(float);
            outWritable = true;
            return noErr;

       #if DAF_PLUGIN_WANT_MIDI_INPUT
        case 'DPFn':
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            outDataSize = sizeof(uint8_t) * 3;
            outWritable = true;
            return noErr;
       #endif

       #if DAF_PLUGIN_WANT_PROGRAMS
        case 'DPFo':
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            outDataSize = sizeof(uint32_t);
            outWritable = true;
            return noErr;
       #endif

       #if DAF_PLUGIN_WANT_STATE
        case 'DPFl':
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            outDataSize = sizeof(CFArrayRef);
            outWritable = true;
            return noErr;

        case 'DPFs':
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement < fStateCount, inElement, kAudioUnitErr_InvalidElement);
            outDataSize = sizeof(CFStringRef);
            outWritable = true;
            return noErr;
       #endif

       #if DAF_PLUGIN_HAS_UI && DAF_PLUGIN_WANT_DIRECT_ACCESS
        case 'DPFa':
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            outDataSize = sizeof(void*);
            outWritable = true;
            return noErr;
       #endif

       #if DAF_PLUGIN_HAS_UI
        case 'DPFu':
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            outDataSize = sizeof(AUUILink*);
            outWritable = false;
            return noErr;
       #endif

        // unwanted properties
        case kAudioUnitProperty_CPULoad:
        case kAudioUnitProperty_RenderContextObserver:
        case kAudioUnitProperty_AudioChannelLayout:
        case kAudioUnitProperty_SupportedChannelLayoutTags:
        case kMusicDeviceProperty_DualSchedulingMode:
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            return kAudioUnitErr_InvalidProperty;
        }

        d_stdout("TODO GetPropertyInfo(%d:%x:%s, %d:%s, %d, ...)",
                 inProp, inProp, AudioUnitPropertyID2Str(inProp), inScope, AudioUnitScope2Str(inScope), inElement);
        return kAudioUnitErr_InvalidProperty;
    }

    OSStatus auGetProperty(const AudioUnitPropertyID inProp,
                           const AudioUnitScope inScope,
                           const AudioUnitElement inElement,
                           void* const outData)
    {
        switch (inProp)
        {
        case kAudioUnitProperty_ClassInfo:
            *static_cast<CFPropertyListRef*>(outData) = retrieveClassInfo();
            return noErr;

        case kAudioUnitProperty_SampleRate:
           #if DAF_PLUGIN_NUM_INPUTS != 0
            if (inScope == kAudioUnitScope_Input)
            {
                if (inElement >= fInputBusCount)
                    return kAudioUnitErr_InvalidElement;
                *static_cast<Float64*>(outData) = fInputBuses[inElement].sampleRate;
            }
            else
           #endif
           #if DAF_AU_OUTPUT_ELEMENT
            if (inScope == kAudioUnitScope_Output)
            {
                *static_cast<Float64*>(outData) = fSampleRateForOutput;
            }
            else
           #endif
            {
                return kAudioUnitErr_InvalidScope;
            }
            return noErr;

        case kAudioUnitProperty_ParameterList:
            {
                AudioUnitParameterID* const paramList = static_cast<AudioUnitParameterID*>(outData);

                for (uint32_t i=0; i<fParameterCount; ++i)
                    paramList[i] = i;
            }
            return noErr;

        case kAudioUnitProperty_ParameterInfo:
            {
                AudioUnitParameterInfo* const info = static_cast<AudioUnitParameterInfo*>(outData);
                std::memset(info, 0, sizeof(*info));

                const ParameterRanges& ranges(fPlugin.getParameterRanges(inElement));
                // hosts show the unit after a text too: one that the text has in it is not reported
                const bool valuesHaveStrings = fPlugin.hasCustomParameterText(inElement)
                                            || fPlugin.getParameterEnumValues(inElement).count != 0;

                info->flags = kAudioUnitParameterFlag_IsHighResolution
                            | kAudioUnitParameterFlag_IsReadable
                            | kAudioUnitParameterFlag_HasCFNameString;

                if (fPlugin.getParameterDesignation(inElement) == kParameterDesignationBypass)
                {
                    info->flags |= kAudioUnitParameterFlag_IsWritable;
                    info->unit = kAudioUnitParameterUnit_Boolean;

                    d_strncpy(info->name, "Bypass", sizeof(info->name));
                    info->cfNameString = CFSTR("Bypass");
                }
                else
                {
                    const uint32_t hints = fPlugin.getParameterHints(inElement);

                    info->flags |= kAudioUnitParameterFlag_CFNameRelease;

                    if (hints & kParameterIsOutput)
                    {
                        info->flags |= kAudioUnitParameterFlag_MeterReadOnly;
                    }
                    else
                    {
                        info->flags |= kAudioUnitParameterFlag_IsWritable;

                        if ((hints & kParameterIsAutomatable) == 0x0)
                            info->flags |= kAudioUnitParameterFlag_NonRealTime;
                    }

                    if (hints & kParameterIsBoolean)
                        info->unit = kAudioUnitParameterUnit_Boolean;
                    else if (hints & kParameterIsInteger)
                        info->unit = kAudioUnitParameterUnit_Indexed;
                    else if (valuesHaveStrings)
                        info->unit = kAudioUnitParameterUnit_Generic;
                    else
                        setParameterUnit(*info, fPlugin.getParameterUnit(inElement));

                    const String& name(fPlugin.getParameterName(inElement));
                    d_strncpy(info->name, name, sizeof(info->name));
                    info->cfNameString = CFStringCreateWithCString(nullptr, name, kCFStringEncodingUTF8);
                }

                if (valuesHaveStrings)
                    info->flags |= kAudioUnitParameterFlag_ValuesHaveStrings;

                info->minValue = ranges.min;
                info->maxValue = ranges.max;
                info->defaultValue = ranges.def;
            }
            return noErr;

        case kAudioUnitProperty_ParameterValueStrings:
            *static_cast<CFArrayRef*>(outData) = createParameterValueStrings(inElement);
            if (*static_cast<CFArrayRef*>(outData) == nullptr)
                return kAudio_ParamError;
            return noErr;

        case kAudioUnitProperty_ParameterStringFromValue:
            {
                AudioUnitParameterStringFromValue* const request = static_cast<AudioUnitParameterStringFromValue*>(outData);
                if (request == nullptr || request->inParamID >= fParameterCount)
                    return kAudio_ParamError;

                char text[256];
                const float value = request->inValue != nullptr
                                  ? *request->inValue : fPlugin.getParameterValue(request->inParamID);
                if (!getParameterStringForValue(request->inParamID, value, text, sizeof(text)))
                    return kAudioUnitErr_InvalidPropertyValue;
                request->outString = CFStringCreateWithCString(nullptr, text, kCFStringEncodingUTF8);
                if (request->outString == nullptr)
                    return kAudio_ParamError;
                return noErr;
            }

        case kAudioUnitProperty_ParameterValueFromString:
            {
                AudioUnitParameterValueFromString* const request = static_cast<AudioUnitParameterValueFromString*>(outData);
                if (request == nullptr || request->inParamID >= fParameterCount || request->inString == nullptr)
                    return kAudio_ParamError;

                char text[256];
                if (!CFStringGetCString(request->inString, text, sizeof(text), kCFStringEncodingUTF8))
                    return kAudioUnitErr_InvalidPropertyValue;
                if (fPlugin.hasCustomParameterText(request->inParamID))
                {
                    float value;
                    if (!fPlugin.getParameterValueFromText(request->inParamID, text, value))
                        return kAudioUnitErr_InvalidPropertyValue;
                    request->outValue = value;
                    return noErr;
                }
                if (fPlugin.getParameterEnumValues(request->inParamID).count == 0)
                    return kAudioUnitErr_InvalidPropertyValue; // the host reads a number itself, as it shows one
                double value;
                if (!parse_param_value(text, fPlugin.getParameterEnumValues(request->inParamID),
                                       fPlugin.getParameterRanges(request->inParamID),
                                       fPlugin.isParameterInteger(request->inParamID), value))
                    return kAudioUnitErr_InvalidPropertyValue;
                request->outValue = static_cast<AudioUnitParameterValue>(value);
                return noErr;
            }

       #if 0
        case kAudioUnitProperty_FastDispatch:
            switch (inElement)
            {
            case kAudioUnitGetParameterSelect:
                *static_cast<AudioUnitGetParameterProc*>(outData) = FastDispatchGetParameter;
                return noErr;
            case kAudioUnitSetParameterSelect:
                *static_cast<AudioUnitSetParameterProc*>(outData) = FastDispatchSetParameter;
                return noErr;
            case kAudioUnitRenderSelect:
                *static_cast<AudioUnitRenderProc*>(outData) = FastDispatchRender;
                return noErr;
            }
            d_stdout("WIP FastDispatch(%d:%x:%s)", inElement, inElement, AudioUnitPropertyID2Str(inElement));
            return kAudioUnitErr_InvalidElement;
       #endif

        case kAudioUnitProperty_StreamFormat:
            {
                AudioStreamBasicDescription* const desc = static_cast<AudioStreamBasicDescription*>(outData);
                std::memset(desc, 0, sizeof(*desc));

               #if DAF_PLUGIN_NUM_INPUTS != 0
                if (inScope == kAudioUnitScope_Input)
                {
                    if (inElement >= fInputBusCount)
                        return kAudioUnitErr_InvalidElement;
                    desc->mChannelsPerFrame = fInputBuses[inElement].channels;
                    desc->mSampleRate = fInputBuses[inElement].sampleRate;
                }
                else
               #endif
               #if DAF_AU_OUTPUT_ELEMENT
                if (inScope == kAudioUnitScope_Output)
                {
                    if (inElement != 0)
                        return kAudioUnitErr_InvalidElement;
                   #if DAF_AU_SILENT_OUTPUT
                    desc->mChannelsPerFrame = fSilentOutputChannels;
                   #elif defined(DAF_PLUGIN_EXTRA_IO)
                    desc->mChannelsPerFrame = fNumOutputs;
                   #else
                    desc->mChannelsPerFrame = DAF_PLUGIN_NUM_OUTPUTS;
                   #endif
                    desc->mSampleRate = fSampleRateForOutput;
                }
                else
               #endif
                {
                    return kAudioUnitErr_InvalidScope;
                }

                desc->mFormatID         = kAudioFormatLinearPCM;
                desc->mFormatFlags      = kWantedAudioFormat;
                desc->mBitsPerChannel   = 32;
                desc->mBytesPerFrame    = sizeof(float);
                desc->mBytesPerPacket   = sizeof(float);
                desc->mFramesPerPacket  = 1;
            }
            return noErr;

        case kAudioUnitProperty_ElementCount:
            switch (inScope)
            {
            case kAudioUnitScope_Global:
                *static_cast<UInt32*>(outData) = 1;
                break;
            case kAudioUnitScope_Input:
               #if DAF_PLUGIN_NUM_INPUTS != 0
                *static_cast<UInt32*>(outData) = fInputBusCount;
               #else
                *static_cast<UInt32*>(outData) = 0;
               #endif
                break;
            case kAudioUnitScope_Output:
                *static_cast<UInt32*>(outData) = DAF_AU_OUTPUT_ELEMENT ? 1 : 0;
                break;
            default:
                *static_cast<UInt32*>(outData) = 0;
                break;
            }
            return noErr;

        case kAudioUnitProperty_Latency:
           #if DAF_PLUGIN_WANT_LATENCY
            *static_cast<Float64*>(outData) = static_cast<double>(fPlugin.getLatency()) / fPlugin.getSampleRate();
           #else
            *static_cast<Float64*>(outData) = 0.0;
           #endif
            return noErr;

       #if DAF_PLUGIN_WANT_TAIL
        case kAudioUnitProperty_TailTime:
        {
            // Seconds. AU has no "infinite" sentinel, so an endless tail is reported
            // as one hour: long enough that no bounce stops early, finite enough
            // that a host doing arithmetic on it stays sane.
            const uint32_t tail = fPlugin.getTail();
            *static_cast<Float64*>(outData) = tail == Plugin::kTailInfinite
                                            ? 3600.0
                                            : static_cast<double>(tail) / fPlugin.getSampleRate();
            return noErr;
        }
       #endif

        case kAudioUnitProperty_SupportedNumChannels:
            std::memcpy(outData, fChannelInfo, sizeof(AUChannelInfo) * fChannelInfoCount);
            return noErr;

        case kAudioUnitProperty_MaximumFramesPerSlice:
            *static_cast<UInt32*>(outData) = fPlugin.getBufferSize();
            return noErr;

        case kAudioUnitProperty_LastRenderError:
            *static_cast<OSStatus*>(outData) = fLastRenderError.exchange(noErr, std::memory_order_relaxed);
            return noErr;

        case kAudioUnitProperty_BypassEffect:
            *static_cast<OSStatus*>(outData) = fPlugin.getParameterValue(fBypassParameterIndex) > 0.5f ? 1 : 0;
            return noErr;

       #if DAF_PLUGIN_NUM_INPUTS != 0
        case kAudioUnitProperty_SetRenderCallback:
            if (inElement >= fInputBusCount)
                return kAudioUnitErr_InvalidElement;
            std::memcpy(outData, &fInputBuses[inElement].renderCallback, sizeof(AURenderCallbackStruct));
            return noErr;
       #endif

       #if DAF_PLUGIN_WANT_PROGRAMS
        case kAudioUnitProperty_FactoryPresets:
            if (const CFMutableArrayRef presetsRef = CFArrayCreateMutable(nullptr, fProgramCount, nullptr))
            {
                for (uint32_t i=0; i<fProgramCount; ++i)
                    CFArrayAppendValue(presetsRef, &fFactoryPresetsData[i]);

                *static_cast<CFArrayRef*>(outData) = presetsRef;
                return noErr;
            }
            return kAudio_ParamError;
       #endif

       #if DAF_PLUGIN_WANT_TIMEPOS
        case kAudioUnitProperty_HostCallbacks:
            std::memcpy(outData, &fHostCallbackInfo, sizeof(HostCallbackInfo));
            return noErr;
       #endif

       #if DAF_PLUGIN_NUM_INPUTS != 0 && DAF_PLUGIN_NUM_OUTPUTS != 0
        case kAudioUnitProperty_InPlaceProcessing:
            /* This unit does not process in place. Every input bus, the main one included, is
             * pulled into a buffer list of its own in auRender, so the buffers the plugin reads
             * are not the buffers the host handed us to write into. Claiming otherwise was what
             * had auval reporting that the unit says it processes in place while its input and
             * output buffers differ.
             *
             * Reporting 0 costs the host one buffer copy it could otherwise have skipped and is
             * always safe; matching the claim instead would mean pulling the main bus straight
             * into ioData, which changes what run() is handed and is not a property change. */
            *static_cast<UInt32*>(outData) = 0;
            return noErr;
       #endif

        case kAudioUnitProperty_PresentPreset:
            *static_cast<AUPreset*>(outData) = copyPresentPreset();
            return noErr;

       #if DAF_PLUGIN_WANT_MIDI_AS_MPE
        case kAudioUnitProperty_SupportsMPE:
            *static_cast<UInt32*>(outData) = 1;
            return noErr;
       #endif

       #if DAF_PLUGIN_HAS_UI
        case kAudioUnitProperty_CocoaUI:
            {
                AudioUnitCocoaViewInfo* const info = static_cast<AudioUnitCocoaViewInfo*>(outData);
                std::memset(info, 0, sizeof(*info));

                NSString* const bundlePathString = [[NSString alloc]
                    initWithBytes:d_nextBundlePath
                           length:strlen(d_nextBundlePath)
                         encoding:NSUTF8StringEncoding];

                info->mCocoaAUViewBundleLocation = static_cast<CFURLRef>([[NSURL fileURLWithPath: bundlePathString] retain]);

                #define MACRO_STR3(a, b, c) a "_" b "_" c
                #define MACRO_STR2(a, b, c) MACRO_STR3(#a, #b, #c)
                #define MACRO_STR(a, b, c) MACRO_STR2(a, b, c)

                info->mCocoaAUViewClass[0] = CFSTR("CocoaAUView_" MACRO_STR(DAF_PLUGIN_AU_TYPE,
                                                                            DAF_PLUGIN_UNIQUE_ID,
                                                                            DAF_PLUGIN_BRAND_ID));

                #undef MACRO_STR
                #undef MACRO_STR2
                #undef MACRO_STR3

                [bundlePathString release];
            }
            return noErr;
       #endif

       #if DAF_PLUGIN_WANT_MIDI_OUTPUT
        case kAudioUnitProperty_MIDIOutputCallbackInfo:
            {
                CFStringRef refs[1] = { CFSTR("MIDI Output") };
                *static_cast<CFArrayRef*>(outData) = CFArrayCreate(nullptr,
                                                                   reinterpret_cast<const void**>(refs),
                                                                   1,
                                                                   &kCFTypeArrayCallBacks);
            }
            return noErr;
       #endif

       #if DAF_PLUGIN_WANT_MIDI_INPUT || DAF_PLUGIN_WANT_MIDI_OUTPUT
        /* FIXME implement the event list stuff
        case kAudioUnitProperty_AudioUnitMIDIProtocol:
            *static_cast<SInt32*>(outData) = kMIDIProtocol_1_0;
            return noErr;
        */
       #endif

        case 'DPFp':
            *static_cast<float*>(outData) = fPlugin.getParameterValue(inElement);
            return noErr;

       #if DAF_PLUGIN_WANT_PROGRAMS
        case 'DPFo':
            *static_cast<uint32_t*>(outData) = fLastFactoryProgram;
            return noErr;
       #endif

       #if DAF_PLUGIN_WANT_STATE
        case 'DPFl':
            if (const CFMutableArrayRef keysRef = CFArrayCreateMutable(nullptr,
                                                                       fStateCount,
                                                                       &kCFTypeArrayCallBacks))
            {
                for (uint32_t i=0; i<fStateCount; ++i)
                {
                    const CFStringRef keyRef = CFStringCreateWithCString(nullptr,
                                                                         fPlugin.getStateKey(i),
                                                                         kCFStringEncodingASCII);
                    DAF_SAFE_ASSERT_CONTINUE(keyRef != nullptr);

                    CFArrayAppendValue(keysRef, keyRef);
                    CFRelease(keyRef);
                }

                *static_cast<CFArrayRef*>(outData) = keysRef;
                return noErr;
            }
            return kAudio_ParamError;

        case 'DPFs':
            {
                const String& key(fPlugin.getStateKey(inElement));
               #if DAF_PLUGIN_WANT_FULL_STATE
                fStateMap[key] = fPlugin.getStateValue(key);
               #endif

                *static_cast<CFStringRef*>(outData) = CFStringCreateWithCString(nullptr,
                                                                                fStateMap[key],
                                                                                kCFStringEncodingUTF8);
            }
            return noErr;
       #endif

       #if DAF_PLUGIN_HAS_UI && DAF_PLUGIN_WANT_DIRECT_ACCESS
        case 'DPFa':
            *static_cast<void**>(outData) = fPlugin.getInstancePointer();
            return noErr;
       #endif

       #if DAF_PLUGIN_HAS_UI
        case 'DPFu':
            // Every get hands out a reference of the caller's own, which it gives back with AUUILink::release(): a
            // view asks once, before it makes its UI, and the UI releases it when it goes (~DAF_UI_AU), or at once
            // when it finds the instance gone. The property is private, so nothing else asks; anything that did
            // would keep the link alive past both.
            fUILink->retain();
            *static_cast<AUUILink**>(outData) = fUILink;
            return noErr;
       #endif
        }

        d_stdout("TODO GetProperty(%d:%x:%s, %d:%s, %d, ...)",
                 inProp, inProp, AudioUnitPropertyID2Str(inProp), inScope, AudioUnitScope2Str(inScope), inElement);
        return kAudioUnitErr_InvalidProperty;
    }

    OSStatus auSetProperty(const AudioUnitPropertyID inProp,
                           const AudioUnitScope inScope,
                           const AudioUnitElement inElement,
                           const void* const inData,
                           const UInt32 inDataSize)
    {
        // The properties that reconfigure what render runs (fRenderGuard): an element's format, sample rate,
        // connection or render callback, which may deactivate and activate the plugin and, with
        // DAF_PLUGIN_EXTRA_IO, change its I/O (updatePluginAudioPortIO()). The host's listeners hear of the change
        // once the reconfiguration is over (QueuedNotification), never inside it: a listener may reconfigure this
        // unit or another, initialize one, or wait for a thread that does.
        if (inProp == kAudioUnitProperty_StreamFormat
            || inProp == kAudioUnitProperty_SampleRate
            || inProp == kAudioUnitProperty_MakeConnection
            || inProp == kAudioUnitProperty_SetRenderCallback)
        {
            const bool queueing = fNotificationQueueOwner.load(std::memory_order_relaxed) != currentThreadId();
            QueuedNotification told[kMaxQueuedNotifications];
            uint32_t toldCount = 0;
            OSStatus status;
            {
                const ScopedReconfiguration reconfiguration(fRenderGuard);
                if (queueing)
                {
                    fQueuedNotificationCount = 0;
                    fNotificationQueueOwner.store(currentThreadId(), std::memory_order_relaxed);
                }
                status = applyProperty(inProp, inScope, inElement, inData, inDataSize);
                if (queueing)
                {
                    fNotificationQueueOwner.store(0, std::memory_order_relaxed);
                    toldCount = fQueuedNotificationCount;
                    std::copy(fQueuedNotifications, fQueuedNotifications + toldCount, told);
                }
            }
            for (uint32_t i = 0; i < toldCount; ++i)
                if (! notifyPropertyListeners(told[i].prop, told[i].scope, told[i].element))
                    break;
            return status;
        }
        return applyProperty(inProp, inScope, inElement, inData, inDataSize);
    }

private:
    OSStatus applyProperty(const AudioUnitPropertyID inProp,
                           const AudioUnitScope inScope,
                           const AudioUnitElement inElement,
                           const void* const inData,
                           const UInt32 inDataSize)
    {
        switch (inProp)
        {
        case kAudioUnitProperty_ClassInfo:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            DAF_SAFE_ASSERT_UINT_RETURN(inDataSize == sizeof(CFPropertyListRef), inDataSize, kAudioUnitErr_InvalidPropertyValue);
            {
                const CFPropertyListRef propList = *static_cast<const CFPropertyListRef*>(inData);
                DAF_SAFE_ASSERT_RETURN(CFGetTypeID(propList) == CFDictionaryGetTypeID(), kAudioUnitErr_InvalidPropertyValue);

                return restoreClassInfo(static_cast<CFDictionaryRef>(propList))
                     ? OSStatus(noErr) : OSStatus(kAudioUnitErr_InvalidPropertyValue);
            }

        case kAudioUnitProperty_MakeConnection:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Input, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inDataSize == sizeof(AudioUnitConnection), inDataSize, kAudioUnitErr_InvalidPropertyValue);
           #if DAF_PLUGIN_NUM_INPUTS != 0
            DAF_SAFE_ASSERT_UINT_RETURN(inElement < fInputBusCount, inElement, kAudioUnitErr_InvalidElement);
            {
                const AudioUnitConnection conn = *static_cast<const AudioUnitConnection*>(inData);
                AUInputBus& bus(fInputBuses[inElement]);
               #ifdef DAF_PLUGIN_EXTRA_IO
                const AudioUnitConnection previous = bus.connection;
               #endif

                if (conn.sourceAudioUnit == nullptr)
                {
                    std::memset(&bus.connection, 0, sizeof(bus.connection));
                   #ifdef DAF_PLUGIN_EXTRA_IO
                    if (! updatePluginAudioPortIO())
                    {
                        bus.connection = previous;
                        return kAudioUnitErr_FormatNotSupported;
                    }
                   #endif
                    return noErr;
                }

                AudioStreamBasicDescription desc;
                std::memset(&desc, 0, sizeof(desc));
                UInt32 dataSize = sizeof(AudioStreamBasicDescription);
                if (AudioUnitGetProperty(conn.sourceAudioUnit,
                                         kAudioUnitProperty_StreamFormat,
                                         kAudioUnitScope_Output,
                                         conn.sourceOutputNumber, &desc, &dataSize) != noErr)
                    return kAudioUnitErr_InvalidPropertyValue;

                DAF_SAFE_ASSERT_INT_RETURN(desc.mFormatID == kAudioFormatLinearPCM,
                                               desc.mFormatID, kAudioUnitErr_FormatNotSupported);
                DAF_SAFE_ASSERT_INT_RETURN(desc.mBitsPerChannel == 32,
                                               desc.mBitsPerChannel, kAudioUnitErr_FormatNotSupported);
                DAF_SAFE_ASSERT_INT_RETURN(desc.mBytesPerFrame == sizeof(float),
                                               desc.mBytesPerFrame, kAudioUnitErr_FormatNotSupported);
                DAF_SAFE_ASSERT_INT_RETURN(desc.mBytesPerPacket == sizeof(float),
                                               desc.mBytesPerPacket, kAudioUnitErr_FormatNotSupported);
                DAF_SAFE_ASSERT_INT_RETURN(desc.mFramesPerPacket == 1,
                                               desc.mFramesPerPacket, kAudioUnitErr_FormatNotSupported);
                DAF_SAFE_ASSERT_INT_RETURN(desc.mFormatFlags == kWantedAudioFormat,
                                               desc.mFormatFlags, kAudioUnitErr_FormatNotSupported);
                DAF_SAFE_ASSERT_UINT_RETURN(desc.mChannelsPerFrame == bus.channels,
                                            desc.mChannelsPerFrame, kAudioUnitErr_FormatNotSupported);

                bus.connection = conn;
               #ifdef DAF_PLUGIN_EXTRA_IO
                if (! updatePluginAudioPortIO())
                {
                    bus.connection = previous;
                    return kAudioUnitErr_FormatNotSupported;
                }
               #endif
            }
            return noErr;
           #else
            return kAudioUnitErr_PropertyNotInUse;
           #endif

        case kAudioUnitProperty_SampleRate:
           #if DAF_PLUGIN_NUM_INPUTS != 0 && DAF_PLUGIN_NUM_OUTPUTS != 0
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Input || inScope == kAudioUnitScope_Output, inScope, kAudioUnitErr_InvalidScope);
           #elif DAF_AU_OUTPUT_ELEMENT
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Output, inScope, kAudioUnitErr_InvalidScope);
           #else
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Input, inScope, kAudioUnitErr_InvalidScope);
           #endif
            DAF_SAFE_ASSERT_UINT_RETURN(inDataSize == sizeof(Float64), inDataSize, kAudioUnitErr_InvalidPropertyValue);
            {
                const Float64 sampleRate = *static_cast<const Float64*>(inData);

               #if DAF_PLUGIN_NUM_INPUTS != 0
                if (inScope == kAudioUnitScope_Input)
                {
                    DAF_SAFE_ASSERT_UINT_RETURN(inElement < fInputBusCount, inElement, kAudioUnitErr_InvalidElement);
                    AUInputBus& bus(fInputBuses[inElement]);
                    if (d_isNotEqual(bus.sampleRate, sampleRate))
                    {
                        bus.sampleRate = sampleRate;
                        if (inElement == 0)
                            d_nextSampleRate = sampleRate;

                       #if DAF_PLUGIN_NUM_OUTPUTS != 0
                        if (inElement == 0 && d_isEqual(fSampleRateForOutput, sampleRate))
                       #endif
                        {
                            fPlugin.setSampleRate(sampleRate, true);
                        }

                        notifyPropertyListeners(inProp, inScope, inElement);
                    }
                    return noErr;
                }
               #endif

               #if DAF_AU_OUTPUT_ELEMENT
                if (inScope == kAudioUnitScope_Output)
                {
                    DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
                    if (d_isNotEqual(fSampleRateForOutput, sampleRate))
                    {
                        fSampleRateForOutput = sampleRate;
                        d_nextSampleRate = sampleRate;

                       #if DAF_PLUGIN_NUM_INPUTS != 0
                        if (d_isEqual(fInputBuses[0].sampleRate, sampleRate))
                       #endif
                        {
                            fPlugin.setSampleRate(sampleRate, true);
                        }

                        notifyPropertyListeners(inProp, inScope, inElement);
                    }
                    return noErr;
                }
               #endif
            }
            return kAudioUnitErr_PropertyNotInUse;

        case kAudioUnitProperty_StreamFormat:
           #if DAF_PLUGIN_NUM_INPUTS != 0 && DAF_PLUGIN_NUM_OUTPUTS != 0
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Input || inScope == kAudioUnitScope_Output, inScope, kAudioUnitErr_InvalidScope);
           #elif DAF_AU_OUTPUT_ELEMENT
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Output, inScope, kAudioUnitErr_InvalidScope);
           #else
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Input, inScope, kAudioUnitErr_InvalidScope);
           #endif
            DAF_SAFE_ASSERT_UINT_RETURN(inDataSize == sizeof(AudioStreamBasicDescription), inDataSize, kAudioUnitErr_InvalidPropertyValue);
            {
                const AudioStreamBasicDescription* const desc = static_cast<const AudioStreamBasicDescription*>(inData);

                if (desc->mFormatID != kAudioFormatLinearPCM)
                    return kAudioUnitErr_FormatNotSupported;
                if (desc->mBitsPerChannel != 32)
                    return kAudioUnitErr_FormatNotSupported;
                if (desc->mBytesPerFrame != sizeof(float))
                    return kAudioUnitErr_FormatNotSupported;
                if (desc->mBytesPerPacket != sizeof(float))
                    return kAudioUnitErr_FormatNotSupported;
                if (desc->mFramesPerPacket != 1)
                    return kAudioUnitErr_FormatNotSupported;
                if (desc->mFormatFlags != kWantedAudioFormat)
                    return kAudioUnitErr_FormatNotSupported;

               #if DAF_AU_SILENT_OUTPUT
                if (desc->mChannelsPerFrame == 0 || desc->mChannelsPerFrame > kSilentOutputMaxChannels)
                    return kAudioUnitErr_FormatNotSupported;
               #elif ! defined(DAF_PLUGIN_EXTRA_IO)
                if (desc->mChannelsPerFrame != (inScope == kAudioUnitScope_Input ? DAF_PLUGIN_NUM_INPUTS
                                                                                 : DAF_PLUGIN_NUM_OUTPUTS))
                    return kAudioUnitErr_FormatNotSupported;
               #endif

               #if DAF_PLUGIN_NUM_INPUTS != 0
                if (inScope == kAudioUnitScope_Input)
                {
                    DAF_SAFE_ASSERT_UINT_RETURN(inElement < fInputBusCount, inElement, kAudioUnitErr_InvalidElement);
                    AUInputBus& bus(fInputBuses[inElement]);
                    bool changed = false;

                    if (! isInputBusChannelCountValid(inElement, desc->mChannelsPerFrame))
                        return kAudioUnitErr_FormatNotSupported;

                    if (bus.channels != desc->mChannelsPerFrame)
                    {
                        changed = true;
                        bus.channels = desc->mChannelsPerFrame;

                       #ifdef DAF_PLUGIN_EXTRA_IO
                        updatePluginAudioPortIO();
                       #endif
                    }

                    if (d_isNotEqual(bus.sampleRate, desc->mSampleRate))
                    {
                        changed = true;
                        bus.sampleRate = desc->mSampleRate;

                       #if DAF_PLUGIN_NUM_OUTPUTS != 0
                        if (inElement == 0 && d_isEqual(fSampleRateForOutput, desc->mSampleRate))
                       #endif
                        {
                            fPlugin.setSampleRate(desc->mSampleRate, true);
                        }

                        notifyPropertyListeners(kAudioUnitProperty_SampleRate, inScope, inElement);
                    }

                    if (changed)
                        notifyPropertyListeners(inProp, inScope, inElement);

                    return noErr;
                }
               #endif

               #if DAF_AU_OUTPUT_ELEMENT
                if (inScope == kAudioUnitScope_Output)
                {
                    DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
                    bool changed = false;

                   #if DAF_AU_SILENT_OUTPUT
                    if (fSilentOutputChannels != desc->mChannelsPerFrame)
                    {
                        // The unit's own buffers, for a host that leaves them to the unit, are sized at Initialize.
                        if (fPlugin.isActive())
                            return kAudioUnitErr_Initialized;

                        changed = true;
                        fSilentOutputChannels = static_cast<uint16_t>(desc->mChannelsPerFrame);
                    }
                   #endif

                   #ifdef DAF_PLUGIN_EXTRA_IO
                    if (! isOutputNumChannelsValid(desc->mChannelsPerFrame))
                        return kAudioUnitErr_FormatNotSupported;

                    if (fNumOutputs != desc->mChannelsPerFrame)
                    {
                        /* The shared buffer list is sized from the output count in auInitialize
                         * and is not resized again while the unit is initialized, so a wider
                         * output element would have auRender index past it. Uninitialize first,
                         * as the API requires for a channel-count change. */
                        if (fPlugin.isActive())
                            return kAudioUnitErr_Initialized;

                        changed = true;
                        fNumOutputs = desc->mChannelsPerFrame;
                        updatePluginAudioPortIO();
                    }
                   #endif

                    if (d_isNotEqual(fSampleRateForOutput, desc->mSampleRate))
                    {
                        changed = true;
                        fSampleRateForOutput = desc->mSampleRate;

                       #if DAF_PLUGIN_NUM_INPUTS != 0
                        if (d_isEqual(fInputBuses[0].sampleRate, desc->mSampleRate))
                       #endif
                        {
                            fPlugin.setSampleRate(desc->mSampleRate, true);
                        }

                        notifyPropertyListeners(kAudioUnitProperty_SampleRate, inScope, inElement);
                    }

                    if (changed)
                        notifyPropertyListeners(inProp, inScope, inElement);

                    return noErr;
                }
               #endif
            }
            return kAudioUnitErr_PropertyNotInUse;

        case kAudioUnitProperty_MaximumFramesPerSlice:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            DAF_SAFE_ASSERT_UINT_RETURN(inDataSize == sizeof(UInt32), inDataSize, kAudioUnitErr_InvalidPropertyValue);
            {
                const UInt32 bufferSize = *static_cast<const UInt32*>(inData);

                /* The buffer lists are sized from this in auInitialize and are not resized again
                 * while the unit is initialized, so accepting a bigger value here would leave the
                 * render path writing past them. Uninitialize first, as the API requires. */
                if (fPlugin.isActive() && bufferSize != fPlugin.getBufferSize())
                    return kAudioUnitErr_Initialized;

                if (fPlugin.setBufferSize(bufferSize, true))
                    notifyPropertyListeners(inProp, inScope, inElement);
            }
            return noErr;

        case kAudioUnitProperty_BypassEffect:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            DAF_SAFE_ASSERT_UINT_RETURN(inDataSize == sizeof(UInt32), inDataSize, kAudioUnitErr_InvalidPropertyValue);
            DAF_SAFE_ASSERT_RETURN(fBypassParameterIndex != UINT32_MAX, kAudioUnitErr_PropertyNotInUse);
            {
                const bool bypass = *static_cast<const UInt32*>(inData) != 0;

                if ((fLastParameterValues[fBypassParameterIndex] > 0.5f) != bypass)
                {
                    const float value = bypass ? 1.f : 0.f;
                    fLastParameterValues[fBypassParameterIndex] = value;
                    fPlugin.setParameterValue(fBypassParameterIndex, value);
                    sendParameterEvent(kAudioUnitEvent_ParameterValueChange, fBypassParameterIndex);
                    notifyParameterListeners(fBypassParameterIndex);
                }
            }
            return noErr;

        case kAudioUnitProperty_SetRenderCallback:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Input, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inDataSize == sizeof(AURenderCallbackStruct), inDataSize, kAudioUnitErr_InvalidPropertyValue);
           #if DAF_PLUGIN_NUM_INPUTS != 0
            DAF_SAFE_ASSERT_UINT_RETURN(inElement < fInputBusCount, inElement, kAudioUnitErr_InvalidElement);
            {
                AUInputBus& bus(fInputBuses[inElement]);
               #ifdef DAF_PLUGIN_EXTRA_IO
                const AURenderCallbackStruct previous = bus.renderCallback;
               #endif
                std::memcpy(&bus.renderCallback, inData, sizeof(AURenderCallbackStruct));
               #ifdef DAF_PLUGIN_EXTRA_IO
                if (! updatePluginAudioPortIO())
                {
                    bus.renderCallback = previous;
                    return kAudioUnitErr_FormatNotSupported;
                }
               #endif
            }
            return noErr;
           #else
            return kAudioUnitErr_PropertyNotInUse;
           #endif

        case kAudioUnitProperty_HostCallbacks:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
           #if DAF_PLUGIN_WANT_TIMEPOS
            {
                const UInt32 usableDataSize = std::min(inDataSize, static_cast<UInt32>(sizeof(HostCallbackInfo)));

                // the host is allowed to supply less than the full struct, everything past it is unset;
                // compare the whole thing so that shrinking the size also counts as a change
                HostCallbackInfo hostCallbackInfo;
                std::memset(&hostCallbackInfo, 0, sizeof(hostCallbackInfo));
                std::memcpy(&hostCallbackInfo, inData, usableDataSize);

                if (std::memcmp(&fHostCallbackInfo, &hostCallbackInfo, sizeof(HostCallbackInfo)) != 0)
                {
                    std::memcpy(&fHostCallbackInfo, &hostCallbackInfo, sizeof(HostCallbackInfo));
                    notifyPropertyListeners(inProp, inScope, inElement);
                }
            }
            return noErr;
           #else
            return kAudioUnitErr_PropertyNotInUse;
           #endif

        case kAudioUnitProperty_InPlaceProcessing:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            DAF_SAFE_ASSERT_UINT_RETURN(inDataSize == sizeof(UInt32), inDataSize, kAudioUnitErr_InvalidPropertyValue);
            /* Accepted and ignored: the unit never processes in place, so whichever way the host
             * sets this it still gets its output buffers written and nothing else touched. */
            return noErr;

        case kAudioUnitProperty_PresentPreset:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            DAF_SAFE_ASSERT_UINT_RETURN(inDataSize == sizeof(AUPreset), inDataSize, kAudioUnitErr_InvalidPropertyValue);
            {
                const int32_t presetNumber = static_cast<const AUPreset*>(inData)->presetNumber;

               #if DAF_PLUGIN_WANT_PROGRAMS
                // a negative number is a user preset, a positive one must match an advertised factory preset;
                // reject anything else before touching state, the number indexes fFactoryPresetsData
                DAF_SAFE_ASSERT_INT_RETURN(presetNumber < static_cast<int32_t>(fProgramCount),
                                               presetNumber, kAudioUnitErr_InvalidPropertyValue);

                if (presetNumber >= 0)
                {
                    // Every pick loads, the current one's too: that is the way back to a preset after an edit.
                    setPresentPreset(presetNumber, fFactoryPresetsData[presetNumber].presetName);
                    fLastFactoryProgram = presetNumber;
                    fPlugin.loadProgram(fLastFactoryProgram);
                    for (uint32_t i=0; i<fParameterCount; ++i)
                        fLastParameterValues[i] = fPlugin.getParameterValue(i);
                    notifyPropertyListeners('DPFo', kAudioUnitScope_Global, 0);
                }
                else
                {
                    setPresentPreset(presetNumber, static_cast<const AUPreset*>(inData)->presetName);
                }
               #else
                DAF_SAFE_ASSERT_INT_RETURN(presetNumber < 0, presetNumber, kAudioUnitErr_InvalidPropertyValue);
                setPresentPreset(presetNumber, static_cast<const AUPreset*>(inData)->presetName);
               #endif
            }
            return noErr;

        case kAudioUnitProperty_MIDIOutputCallback:
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            DAF_SAFE_ASSERT_UINT_RETURN(inDataSize == sizeof(AUMIDIOutputCallbackStruct), inDataSize, kAudioUnitErr_InvalidPropertyValue);
           #if DAF_PLUGIN_WANT_MIDI_OUTPUT
            std::memcpy(&fMidiOutput, inData, sizeof(AUMIDIOutputCallbackStruct));
            return noErr;
           #else
            return kAudioUnitErr_PropertyNotInUse;
           #endif

        case 'DPFi':
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            DAF_SAFE_ASSERT_UINT_RETURN(inDataSize == sizeof(uint16_t), inDataSize, kAudioUnitErr_InvalidPropertyValue);
            {
                const uint16_t magic = *static_cast<const uint16_t*>(inData);

                if (magic != 1337)
                    return noErr;

               #if DAF_PLUGIN_WANT_PROGRAMS
                notifyPropertyListeners('DPFo', kAudioUnitScope_Global, 0);
               #endif

               #if DAF_PLUGIN_WANT_STATE
                for (uint32_t i=0; i<fStateCount; ++i)
                    notifyPropertyListeners('DPFs', kAudioUnitScope_Global, i);
               #endif

                for (uint32_t i=0; i<fParameterCount; ++i)
                    notifyPropertyListeners('DPFp', kAudioUnitScope_Global, i);
            }
            return noErr;

        case 'DPFt':
            // An open editor, on its idle: the editors hear now of the parameters that wait for them (ListenerWatch),
            // so that its meters move at the pace it draws and not at the watch's.
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            DAF_SAFE_ASSERT_UINT_RETURN(inDataSize == sizeof(uint16_t), inDataSize, kAudioUnitErr_InvalidPropertyValue);
            if (pthread_main_np() != 0)
                tellPendingListeners(listenerWatch(), this, true);
            return noErr;

        case 'DPFe':
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement < fParameterCount, inElement, kAudioUnitErr_InvalidElement);
            DAF_SAFE_ASSERT_UINT_RETURN(inDataSize == sizeof(uint8_t), inDataSize, kAudioUnitErr_InvalidPropertyValue);
            {
                const uint8_t flag = *static_cast<const uint8_t*>(inData);

                if (flag != 1 && flag != 2)
                    return noErr;

                sendParameterEvent(flag == 1 ? kAudioUnitEvent_BeginParameterChangeGesture
                                             : kAudioUnitEvent_EndParameterChangeGesture, inElement);
            }
            return noErr;

        case 'DPFp':
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement < fParameterCount, inElement, kAudioUnitErr_InvalidElement);
            DAF_SAFE_ASSERT_UINT_RETURN(inDataSize == sizeof(float), inDataSize, kAudioUnitErr_InvalidPropertyValue);
            {
                const float value = *static_cast<const float*>(inData);
                DAF_SAFE_ASSERT_RETURN(d_isFinite(value), kAudioUnitErr_InvalidParameterValue);

                if (d_isEqual(fLastParameterValues[inElement].load(std::memory_order_relaxed), value))
                    return noErr;

                fLastParameterValues[inElement] = value;
                fPlugin.setParameterValue(inElement, value);
                sendParameterEvent(kAudioUnitEvent_ParameterValueChange, inElement);

                if (fBypassParameterIndex == inElement)
                    notifyPropertyListeners(kAudioUnitProperty_BypassEffect, kAudioUnitScope_Global, 0);
            }
            return noErr;

        case 'DPFn':
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            DAF_SAFE_ASSERT_UINT_RETURN(inDataSize == sizeof(uint8_t) * 3, inDataSize, kAudioUnitErr_InvalidPropertyValue);
           #if DAF_PLUGIN_WANT_MIDI_INPUT
            {
                const uint8_t* const midiData = static_cast<const uint8_t*>(inData);

                if (midiData[0] == 0)
                    return noErr;

                fNotesRingBuffer.writeCustomData(midiData, 3);
                fNotesRingBuffer.commitWrite();
            }
            return noErr;
           #else
            return kAudioUnitErr_PropertyNotInUse;
           #endif

        case 'DPFs':
            DAF_SAFE_ASSERT_UINT_RETURN(inScope == kAudioUnitScope_Global, inScope, kAudioUnitErr_InvalidScope);
            DAF_SAFE_ASSERT_UINT_RETURN(inDataSize == sizeof(CFDictionaryRef), inDataSize, kAudioUnitErr_InvalidPropertyValue);
           #if DAF_PLUGIN_WANT_STATE
            DAF_SAFE_ASSERT_UINT_RETURN(inElement == 0, inElement, kAudioUnitErr_InvalidElement);
            {
                const CFDictionaryRef dictRef = *static_cast<const CFDictionaryRef*>(inData);
                DAF_SAFE_ASSERT_RETURN(CFGetTypeID(dictRef) == CFDictionaryGetTypeID(),
                                           kAudioUnitErr_InvalidPropertyValue);
                DAF_SAFE_ASSERT_RETURN(CFDictionaryGetCount(dictRef) == 1, kAudioUnitErr_InvalidPropertyValue);

                CFStringRef keyRef = nullptr;
                CFStringRef valueRef = nullptr;
                CFDictionaryGetKeysAndValues(dictRef,
                                             reinterpret_cast<const void**>(&keyRef),
                                             reinterpret_cast<const void**>(&valueRef));
                DAF_SAFE_ASSERT_RETURN(keyRef != nullptr && CFGetTypeID(keyRef) == CFStringGetTypeID(),
                                           kAudioUnitErr_InvalidPropertyValue);
                DAF_SAFE_ASSERT_RETURN(valueRef != nullptr && CFGetTypeID(valueRef) == CFStringGetTypeID(),
                                           kAudioUnitErr_InvalidPropertyValue);

                const CFIndex keyRefLen = CFStringGetLength(keyRef);
                char* key = static_cast<char*>(std::malloc(keyRefLen + 1));
                DAF_SAFE_ASSERT_RETURN(CFStringGetCString(keyRef, key, keyRefLen + 1, kCFStringEncodingASCII),
                                           kAudioUnitErr_InvalidPropertyValue);

                const CFIndex valueRefLen = CFStringGetLength(valueRef);
                char* value = static_cast<char*>(std::malloc(valueRefLen + 1));
                DAF_SAFE_ASSERT_RETURN(CFStringGetCString(valueRef, value, valueRefLen + 1, kCFStringEncodingUTF8),
                                           kAudioUnitErr_InvalidPropertyValue);

                if (!fPlugin.validateStateValue(key, value))
                {
                    std::free(key);
                    std::free(value);
                    return kAudioUnitErr_InvalidPropertyValue;
                }
                const String dkey(key);

                // save this key as needed
                if (fPlugin.wantStateKey(dkey))
                    fStateMap[dkey] = value;

                fPlugin.setState(dkey, value);
                if (fPlugin.isParameterSnapshotState(dkey))
                    syncParameterSnapshot();

                std::free(key);
                std::free(value);
            }
            return noErr;
           #else
            return kAudioUnitErr_PropertyNotInUse;
           #endif

        // unwanted properties
        case kMusicDeviceProperty_DualSchedulingMode:
            return kAudioUnitErr_PropertyNotInUse;
        }

        d_stdout("TODO SetProperty(%d:%x:%s, %d:%s, %d, %p, %u)",
                 inProp, inProp, AudioUnitPropertyID2Str(inProp), inScope, AudioUnitScope2Str(inScope), inElement, inData, inDataSize);
        return kAudioUnitErr_InvalidProperty;
    }

public:
    OSStatus auAddPropertyListener(const AudioUnitPropertyID prop,
                                   const AudioUnitPropertyListenerProc proc,
                                   void* const userData)
    {
        const PropertyListener pl = {
            prop, proc, userData
        };

        // Whoever tells the listeners copies them out under the same lock.
        ListenerWatch& watch(listenerWatch());
        const std::lock_guard<std::mutex> guard(watch.lock);
        fPropertyListeners.push_back(pl);
        updateListenerWatch(watch);
        return noErr;
    }

    OSStatus auRemovePropertyListener(const AudioUnitPropertyID prop, const AudioUnitPropertyListenerProc proc)
    {
        removePropertyListeners([prop, proc](const PropertyListener& pl) {
            return pl.prop == prop && pl.proc == proc;
        });
        return noErr;
    }

    OSStatus auRemovePropertyListenerWithUserData(const AudioUnitPropertyID prop,
                                                  const AudioUnitPropertyListenerProc proc,
                                                  void* const userData)
    {
        removePropertyListeners([prop, proc, userData](const PropertyListener& pl) {
            return pl.prop == prop && pl.proc == proc && pl.userData == userData;
        });
        return noErr;
    }

    OSStatus auAddRenderNotify(const AURenderCallback proc, void* const userData)
    {
        fUsingRenderListeners = true;

        const RenderListener rl = {
            proc, userData
        };

        fRenderListeners.push_back(rl);
        return noErr;
    }

    OSStatus auRemoveRenderNotify(const AURenderCallback proc, void* const userData)
    {
        for (RenderListeners::iterator it = fRenderListeners.begin(); it != fRenderListeners.end(); ++it)
        {
            const RenderListener& rl(*it);

            if (rl.proc == proc && rl.userData == userData)
            {
                fRenderListeners.erase(it);
                return auRemoveRenderNotify(proc, userData);
            }
        }

        if (fRenderListeners.empty())
            fUsingRenderListeners = false;

        return noErr;
    }

    OSStatus auGetParameter(const AudioUnitParameterID param,
                            const AudioUnitScope scope,
                            const AudioUnitElement elem,
                            AudioUnitParameterValue* const value)
    {
        DAF_SAFE_ASSERT_UINT_RETURN(scope == kAudioUnitScope_Global, scope, kAudioUnitErr_InvalidScope);
        DAF_SAFE_ASSERT_UINT_RETURN(param < fParameterCount, param, kAudioUnitErr_InvalidElement);
        DAF_SAFE_ASSERT_UINT_RETURN(elem == 0, elem, kAudioUnitErr_InvalidElement);
        DAF_SAFE_ASSERT_RETURN(value != nullptr, kAudio_ParamError);

        *value = fPlugin.getParameterValue(param);
        return noErr;
    }

    OSStatus auSetParameter(const AudioUnitParameterID param,
                            const AudioUnitScope scope,
                            const AudioUnitElement elem,
                            const AudioUnitParameterValue value,
                            UInt32 /* bufferOffset */)
    {
        DAF_SAFE_ASSERT_UINT_RETURN(scope == kAudioUnitScope_Global, scope, kAudioUnitErr_InvalidScope);
        DAF_SAFE_ASSERT_UINT_RETURN(param < fParameterCount, param, kAudioUnitErr_InvalidElement);
        DAF_SAFE_ASSERT_UINT_RETURN(elem == 0, elem, kAudioUnitErr_InvalidElement);
        DAF_SAFE_ASSERT_RETURN(d_isFinite(value), kAudioUnitErr_InvalidParameterValue);

        if (d_isNotEqual(fLastParameterValues[param].load(std::memory_order_relaxed), value))
        {
            fLastParameterValues[param] = value;
            fPlugin.setParameterValue(param, value);
            notifyParameterListeners(param);
        }

        return noErr;
    }

    OSStatus auScheduleParameters(const AudioUnitParameterEvent* const events, const UInt32 numEvents)
    {
        for (UInt32 i=0; i<numEvents; ++i)
        {
            const AudioUnitParameterEvent& event(events[i]);

            if (event.eventType == kParameterEvent_Immediate)
            {
                auSetParameter(event.parameter,
                               event.scope,
                               event.element,
                               event.eventValues.immediate.value,
                               event.eventValues.immediate.bufferOffset);
            }
            else
            {
                // TODO?
                d_stdout("WIP ScheduleParameters(%p, %u)", events, numEvents);
            }
        }
        return noErr;
    }

    OSStatus auReset(const AudioUnitScope scope, const AudioUnitElement elem)
    {
        DAF_SAFE_ASSERT_UINT_RETURN(scope == kAudioUnitScope_Global || scope == kAudioUnitScope_Input || scope == kAudioUnitScope_Output, scope, kAudioUnitErr_InvalidScope);
       #if DAF_PLUGIN_NUM_INPUTS != 0
        if (scope == kAudioUnitScope_Input)
        {
            DAF_SAFE_ASSERT_UINT_RETURN(elem < fInputBusCount, elem, kAudioUnitErr_InvalidElement);
        }
        else
       #endif
        {
            DAF_SAFE_ASSERT_UINT_RETURN(elem == 0, elem, kAudioUnitErr_InvalidElement);
        }

        // A reset clears the plugin's processing state and render's MIDI and time state: a reconfiguration
        // (fRenderGuard), which a host may make while the unit renders. A plugin with DAF_PLUGIN_WANT_RESET clears
        // its own, and a reset designation is left alone (see Plugin::reset()). Without it a reset designation is
        // pressed, or else the plugin is deactivated and activated.
        const ScopedReconfiguration reconfiguration(fRenderGuard);

       #if DAF_PLUGIN_WANT_RESET
        fPlugin.reset();
       #else
        if (fResetParameterIndex != UINT32_MAX)
        {
            fPlugin.setParameterValue(fResetParameterIndex, 1.f);
            fPlugin.setParameterValue(fResetParameterIndex, 0.f);
        }
        else if (fPlugin.isActive())
        {
            fPlugin.deactivate();
            fPlugin.activate();
        }
       #endif

       #if DAF_PLUGIN_WANT_MIDI_INPUT
        // The events queued before the reset are dropped by whoever touches the queue next (MidiInputQueue).
        fMidiInput.requestReset();
       #endif
       #if DAF_PLUGIN_WANT_MIDI_OUTPUT
        fMidiOutputList.clear();
       #endif
       #if DAF_PLUGIN_WANT_TIMEPOS
        fTimePosition.clear();
        fTimePosition.bbt.ticksPerBeat = kDefaultTicksPerBeat;
       #endif
        return noErr;
    }

    // Silence in every buffer the host gave, and in the unit's own for a buffer it left for the unit to provide
    // (allocated at Initialize; a reconfiguration leaves them alone). Too many frames for those is an error whatever
    // the render flags say.
    OSStatus fillSilence(const UInt32 frames, AudioBufferList* const ioData)
    {
        if (frames > fPlugin.getBufferSize())
            return kAudioUnitErr_TooManyFramesToProcess;
        for (UInt32 i = 0; i < ioData->mNumberBuffers; ++i)
        {
            AudioBuffer& buffer(ioData->mBuffers[i]);
            if (buffer.mData != nullptr)
            {
                std::memset(buffer.mData, 0, std::min<size_t>(buffer.mDataByteSize, sizeof(float) * frames));
                continue;
            }
            if (i < static_cast<UInt32>(fAudioBufferList.getNumBuffers()))
                buffer.mData = fAudioBufferList.getChannelBuffer(i);
            if (buffer.mData == nullptr)
                return kAudio_ParamError;
            std::memset(buffer.mData, 0, sizeof(float) * frames);
        }
        return noErr;
    }

    // The block render plays while a reconfiguration holds fRenderGuard: silence (fillSilence()). The host's render
    // listeners hear of the block as of any other. Its MIDI events wait for the next block that runs.
    OSStatus renderSilence(const AudioUnitRenderActionFlags actionFlags,
                           const AudioTimeStamp* const inTimeStamp,
                           const UInt32 inBusNumber,
                           const UInt32 frames,
                           AudioBufferList* const ioData)
    {
       #if DAF_AU_SILENT_OUTPUT
        // A unit without audio has nothing for buffers to carry, and a host may render it with no buffer list at all:
        // Render() lets a null one through under DoNotCheckRenderArgs, and the block that runs then fills nothing (see
        // auRender()). Nor does this one. A unit with audio must be given its buffers, on either path.
        if (ioData != nullptr)
       #endif
        {
            const OSStatus status = fillSilence(frames, ioData);
            if (status != noErr)
                return status;
        }
        if (fUsingRenderListeners)
        {
            AudioUnitRenderActionFlags flags = actionFlags | kAudioUnitRenderAction_PreRender;
            notifyRenderListeners(&flags, inTimeStamp, inBusNumber, frames, ioData);
        }
       #if DAF_PLUGIN_WANT_MIDI_INPUT
        // Where a block that runs takes the queue, between its render notifications: the events this block would
        // have run open the next block that runs, in their order (dropped, a note-off would hang its note), since
        // their frames counted from this block's start. Events sent from the post-render notification are already the
        // next block's, and keep their frames.
        fMidiInput.openNextBlock();
       #endif
        if (fUsingRenderListeners)
        {
            AudioUnitRenderActionFlags flags = actionFlags | kAudioUnitRenderAction_PostRender
                | kAudioUnitRenderAction_OutputIsSilence;
            notifyRenderListeners(&flags, inTimeStamp, inBusNumber, frames, ioData);
        }
        return noErr;
    }

    OSStatus auRender(const AudioUnitRenderActionFlags actionFlags,
                      const AudioTimeStamp* const inTimeStamp,
                      const UInt32 inBusNumber,
                      const UInt32 inFramesToProcess,
                      AudioBufferList* const ioData)
    {
        // A reconfiguration holds fRenderGuard: this block plays silence rather than run against a plugin in
        // mid-change. Render holds it in turn while it runs, so a reconfiguration waits out the block in flight.
        uintptr_t idle = 0;
        if (! fRenderGuard.compare_exchange_strong(idle, currentThreadId(), std::memory_order_acquire,
                                                   std::memory_order_relaxed))
            return renderSilence(actionFlags, inTimeStamp, inBusNumber, inFramesToProcess, ioData);
        struct RenderGuardRelease
        {
            std::atomic<uintptr_t>& guard;
            ~RenderGuardRelease() noexcept { guard.store(0, std::memory_order_release); }
        } const renderGuardRelease = { fRenderGuard };
       #if defined(DAF_PLUGIN_EXTRA_IO) && DAF_PLUGIN_NUM_INPUTS != 0 && DAF_PLUGIN_NUM_OUTPUTS != 0
        // Do not use a safe-assert macro here: this can persist and must not log from the audio thread.
        if (! isReportedPortIOValid(static_cast<uint16_t>(fNumInputs), static_cast<uint16_t>(fNumOutputs)))
            return kAudio_ParamError;
       #endif

        if ((actionFlags & kAudioUnitRenderAction_DoNotCheckRenderArgs) == 0x0)
        {
            DAF_SAFE_ASSERT_RETURN(fPlugin.isActive(), kAudio_ParamError);
            DAF_SAFE_ASSERT_UINT_RETURN(inBusNumber == 0, inBusNumber, kAudioUnitErr_InvalidElement);
           #if DAF_PLUGIN_NUM_OUTPUTS != 0
            // The host renders the output element, so the buffer list it hands
            // us is sized for the outputs. For plugins with more inputs than
            // outputs (e.g. a sidechain pair on a stereo effect) this is
            // smaller than fAudioBufferList, which is sized max(in, out).
           #ifdef DAF_PLUGIN_EXTRA_IO
            DAF_SAFE_ASSERT_UINT_RETURN(ioData->mNumberBuffers == fNumOutputs,
                                            ioData->mNumberBuffers, kAudio_ParamError);
           #else
            DAF_SAFE_ASSERT_UINT_RETURN(ioData->mNumberBuffers == DAF_PLUGIN_NUM_OUTPUTS,
                                            ioData->mNumberBuffers, kAudio_ParamError);
           #endif
           #elif DAF_PLUGIN_NUM_INPUTS != 0
            DAF_SAFE_ASSERT_UINT_RETURN(ioData->mNumberBuffers
                                            == static_cast<UInt32>(fAudioBufferList.getNumBuffers()),
                                            ioData->mNumberBuffers, kAudio_ParamError);
           #endif
            // A unit without audio takes any buffer list, or none (see below).

            if (inFramesToProcess > fPlugin.getBufferSize())
            {
                setLastRenderError(kAudioUnitErr_TooManyFramesToProcess);
                return kAudioUnitErr_TooManyFramesToProcess;
            }

           #if ! DAF_AU_SILENT_OUTPUT
            for (uint16_t i = 0; i < ioData->mNumberBuffers; ++i)
            {
                if (ioData->mBuffers[i].mDataByteSize != sizeof(float) * inFramesToProcess)
                {
                    setLastRenderError(kAudio_ParamError);
                    return kAudio_ParamError;
                }
            }
           #endif
        }

       #if DAF_AU_SILENT_OUTPUT
        // The plugin has no audio: the output element plays silence in whatever buffers the host renders it with.
        // Apple's AUv3 bridge renders a unit with its output element's buffers, and with none when it has no element.
        if (ioData != nullptr)
        {
            const OSStatus status = fillSilence(inFramesToProcess, ioData);
            if (status != noErr)
            {
                setLastRenderError(status);
                return status;
            }
        }
       #endif

      #if DAF_PLUGIN_NUM_INPUTS != 0
        const float* inputs[DAF_PLUGIN_NUM_INPUTS] = {};
      #else
        constexpr const float** inputs = nullptr;
      #endif

      #if DAF_PLUGIN_NUM_OUTPUTS != 0
       #ifdef DAF_PLUGIN_EXTRA_IO
        const uint32_t numOutputs = fNumOutputs;
       #else
        constexpr const uint32_t numOutputs = DAF_PLUGIN_NUM_OUTPUTS;
       #endif
        // Sized for the widest declared layout; a narrower one leaves the rest null.
        float* outputs[kMaxOutputChannels] = {};
      #else
        constexpr float** outputs = nullptr;
      #endif

       #if DAF_PLUGIN_NUM_OUTPUTS != 0
        for (uint16_t i = 0; i < numOutputs; ++i)
        {
            if (ioData->mBuffers[i].mData == nullptr)
            {
                ioData->mBuffers[i].mData = fAudioBufferList.getChannelBuffer(i);

                if (ioData->mBuffers[i].mData == nullptr)
                {
                    setLastRenderError(kAudio_ParamError);
                    return kAudio_ParamError;
                }

                std::memset(ioData->mBuffers[i].mData, 0, sizeof(float) * inFramesToProcess);
            }
            outputs[i] = static_cast<float*>(ioData->mBuffers[i].mData);
        }
       #endif

       #if DAF_PLUGIN_NUM_INPUTS != 0
        for (uint16_t busIndex = 0; busIndex < fInputBusCount; ++busIndex)
        {
            AUInputBus& bus(fInputBuses[busIndex]);

            /* Point the list back at our own buffers before every pull. The unit or callback we
             * pulled from last time is allowed to have swapped in buffers of its own, and those are
             * neither ours to write into nor guaranteed to still exist. */
            AudioBufferList* const busData = bus.bufferList.prepare(bus.channels, inFramesToProcess);

            if (busData == nullptr)
            {
                setLastRenderError(kAudio_ParamError);
                return kAudio_ParamError;
            }

            OSStatus err = noErr;
            if (bus.channels != 0 && bus.connection.sourceAudioUnit != nullptr)
            {
                AudioUnitRenderActionFlags ioActionFlags = 0;
                err = AudioUnitRender(bus.connection.sourceAudioUnit,
                                      &ioActionFlags,
                                      inTimeStamp,
                                      bus.connection.sourceOutputNumber,
                                      inFramesToProcess,
                                      busData);
            }
            else if (bus.channels != 0 && bus.renderCallback.inputProc != nullptr)
            {
                AudioUnitRenderActionFlags ioActionFlags = 0;
                err = bus.renderCallback.inputProc(bus.renderCallback.inputProcRefCon,
                                                   &ioActionFlags,
                                                   inTimeStamp,
                                                   busIndex,
                                                   inFramesToProcess,
                                                   busData);
            }

            if (err != noErr)
            {
                setLastRenderError(err);
                return err;
            }

            if (bus.hasSource())
            {
                if (busData->mNumberBuffers != bus.channels)
                {
                    setLastRenderError(kAudio_ParamError);
                    return kAudio_ParamError;
                }
                for (uint16_t channel = 0; channel < bus.channels; ++channel)
                {
                    if (busData->mBuffers[channel].mData == nullptr)
                    {
                        setLastRenderError(kAudio_ParamError);
                        return kAudio_ParamError;
                    }
                }
            }

            for (uint16_t portIndex = 0; portIndex < DAF_PLUGIN_NUM_INPUTS; ++portIndex)
            {
                if (fInputPortBuses[portIndex] != busIndex)
                    continue;

                const uint16_t channel = fInputPortChannels[portIndex];
                if (! bus.hasSource() && busIndex == 0 && channel < ioData->mNumberBuffers)
                {
                    inputs[portIndex] = static_cast<const float*>(ioData->mBuffers[channel].mData);
                    continue;
                }

                if (! bus.hasSource() || channel >= bus.channels)
                    std::memset(busData->mBuffers[channel].mData, 0,
                                sizeof(float) * inFramesToProcess);
                inputs[portIndex] = static_cast<const float*>(busData->mBuffers[channel].mData);
            }
        }
       #endif

        if (fUsingRenderListeners)
        {
            AudioUnitRenderActionFlags ioActionFlags = actionFlags | kAudioUnitRenderAction_PreRender;
            notifyRenderListeners(&ioActionFlags, inTimeStamp, inBusNumber, inFramesToProcess, ioData);
        }

        run(inputs, outputs, inFramesToProcess, inTimeStamp);

        if (fUsingRenderListeners)
        {
            AudioUnitRenderActionFlags ioActionFlags = actionFlags | kAudioUnitRenderAction_PostRender;
            notifyRenderListeners(&ioActionFlags, inTimeStamp, inBusNumber, inFramesToProcess, ioData);
        }

        return noErr;
    }

   #if DAF_PLUGIN_WANT_MIDI_INPUT
    // An event waits for the next render, which runs it at inOffsetSampleFrame: the offset into the unit's next render
    // that MusicDeviceMIDIEvent defines. A plugin without audio is no exception. The host renders it like any other
    // unit (Apple's AUv3 bridge renders one every cycle, after handing it that cycle's events), and only render can
    // give its MIDI output to the host: kAudioUnitProperty_MIDIOutputCallback takes the output with the AudioTimeStamp
    // of the render in progress, and its packets' sample offsets count from it.
    OSStatus auMIDIEvent(const UInt32 inStatus,
                         const UInt32 inData1,
                         const UInt32 inData2,
                         const UInt32 inOffsetSampleFrame)
    {
        uint32_t size = 0;

        switch (inStatus & 0xF0)
        {
        case 0x80:
        case 0x90:
        case 0xA0:
        case 0xB0:
        case 0xE0:
            size = 3;
            break;
        case 0xC0:
        case 0xD0:
            size = 2;
            break;
        case 0xF0:
            switch (inStatus & 0x0F)
            {
            case 0x0: // sysex, which MusicDeviceSysEx carries
            case 0x4: // undefined
            case 0x5: // undefined
            case 0x7: // the end of a sysex, alone
                // unsupported
                return kAudioUnitErr_InvalidPropertyValue;
            case 0x2: // song position pointer
                size = 3;
                break;
            case 0x1: // MIDI time code quarter frame
            case 0x3: // song select
                size = 2;
                break;
            default: // tune request (F6), and real time (F8 to FF)
                size = 1;
                break;
            }
            break;
        default:
            // invalid
            d_debug("auMIDIEvent received invalid event %u %u %u %u", inStatus, inData1, inData2, inOffsetSampleFrame);
            return kAudioUnitErr_InvalidPropertyValue;
        }

        // An event the queue cannot take now is dropped (MidiInputQueue): it is full, or the call is on a real-time
        // thread and another thread's call held the queue past what such a call waits. The host is told with
        // kAudioUnitErr_CannotDoInCurrentContext, which Apple returns "when an audio unit is in a state where it can't
        // perform the requested action now - but it could later".
        const uint8_t data[3] = {
            static_cast<uint8_t>(inStatus), static_cast<uint8_t>(inData1), static_cast<uint8_t>(inData2)
        };
        if (! fMidiInput.add(inOffsetSampleFrame, data, size))
            return kAudioUnitErr_CannotDoInCurrentContext;
        return noErr;
    }

    // The sysex is copied into the queue: the host's buffer is its own again once this returns. One that finds no room
    // is dropped whole, and the host told: kAudio_ParamError for one longer than all the storage a render has for
    // sysex, a length the unit never takes, as for no bytes at all; kAudioUnitErr_CannotDoInCurrentContext, as for an
    // event, for one the queue cannot take now (this render's storage or event slots are used up, or, as auMIDIEvent
    // says, a call on another thread held the queue too long).
    OSStatus auSysEx(const UInt8* const inData, const UInt32 inLength)
    {
        if (inData == nullptr || inLength == 0 || inLength > kMidiInputSysExBytes)
            return kAudio_ParamError;

        if (! fMidiInput.addSysEx(inData, inLength))
            return kAudioUnitErr_CannotDoInCurrentContext;
        return noErr;
    }
   #endif

    // ----------------------------------------------------------------------------------------------------------------

private:
    PluginExporter fPlugin;

    // AU component
    const AudioUnit fComponent;
   #if DAF_PLUGIN_HAS_UI
    // the UIs made for this instance, detached before the plugin goes away
    AUUILink* const fUILink;
   #endif

    // AUv2 related fields
    std::atomic<OSStatus> fLastRenderError;
    PropertyListeners fPropertyListeners; // guarded by the listener watch's lock
    RenderListeners fRenderListeners;
  #if DAF_PLUGIN_NUM_INPUTS != 0
    AUInputBus fInputBuses[DAF_PLUGIN_NUM_INPUTS];
    uint16_t fInputPortBuses[DAF_PLUGIN_NUM_INPUTS];
    uint16_t fInputPortChannels[DAF_PLUGIN_NUM_INPUTS];
    uint16_t fInputBusCount;
   #ifdef DAF_PLUGIN_EXTRA_IO
    uint32_t fNumInputs;
   #endif
  #endif
  #if DAF_AU_OUTPUT_ELEMENT
    Float64 fSampleRateForOutput;
   #ifdef DAF_PLUGIN_EXTRA_IO
    uint32_t fNumOutputs;
   #endif
   #if DAF_AU_SILENT_OUTPUT
    uint16_t fSilentOutputChannels;
   #endif
  #endif
    AUBufferList fAudioBufferList;
    AUChannelInfo fChannelInfo[ARRAY_SIZE(kChannelInfo)];
    uint16_t fChannelInfoCount;
    bool fUsingRenderListeners;

    // What render, or a host setting a parameter off the main thread, leaves for this unit's property listeners. One
    // of them may lock, allocate or draw, and an editor's reads an object that goes when its window closes, on the
    // main thread: called from another thread, it could be running, or about to, when that object is freed. So the
    // thread making the change only leaves word here, and the process's listener watch (ListenerWatch) tells the
    // listeners on the main thread.
    bool fInitialized; // between Initialize and Uninitialize, guarded by the watch's lock
    std::atomic<bool>* fPendingParameters;
    std::atomic<bool> fHasPendingParameters;
    std::atomic<bool> fHasPendingRenderError;
    const uint64_t fWatchId; // tells this unit from a later one at the same address
   #if DAF_PLUGIN_WANT_LATENCY
    // the plugin's latency after the last run, and what the listeners last heard
    std::atomic<uint32_t> fRenderedLatency;
    uint32_t fNotifiedLatency;
   #endif

    // A host may reconfigure an initialized unit while it renders: connect, disconnect or reformat an input (choosing
    // a sidechain source during playback), change the sample rate, or reset it. The plugin is then deactivated and
    // activated again on the host's thread (a reset calls Plugin::reset() instead, with DAF_PLUGIN_WANT_RESET, and
    // without it presses a reset-designated parameter if the plugin has one), and with DAF_PLUGIN_EXTRA_IO the layout
    // render reads changes as well.
    // The two exclude each other through the thread that holds fRenderGuard (0: none): render try-locks it and plays
    // silence for a block that would otherwise run against a plugin in mid-change, and a reconfiguration waits out
    // the block in flight. The holder may re-enter: a property listener that sets a format from inside the
    // notification of another, on the thread making the change, must not wait for itself.
    std::atomic<uintptr_t> fRenderGuard;

    static uintptr_t currentThreadId() noexcept
    {
        return reinterpret_cast<uintptr_t>(pthread_self());
    }

    class ScopedReconfiguration
    {
    public:
        explicit ScopedReconfiguration(std::atomic<uintptr_t>& guard) noexcept
            : fGuard(guard),
              fNested(guard.load(std::memory_order_relaxed) == currentThreadId())
        {
            if (fNested)
                return;
            uintptr_t idle = 0;
            while (! fGuard.compare_exchange_weak(idle, currentThreadId(), std::memory_order_acquire,
                                                   std::memory_order_relaxed))
            {
                idle = 0;
                sched_yield();
            }
        }

        ~ScopedReconfiguration() noexcept
        {
            if (! fNested)
                fGuard.store(0, std::memory_order_release);
        }

    private:
        std::atomic<uintptr_t>& fGuard;
        const bool fNested;

        DAF_DECLARE_NON_COPYABLE(ScopedReconfiguration)
    };

    // The notifications a guarded property set makes (notifyPropertyListeners), told to the host's listeners once
    // its reconfiguration is over (auSetProperty). Only the thread in fNotificationQueueOwner (0: none) queues, and
    // only while it holds fRenderGuard. A set makes a handful at most.
    struct QueuedNotification
    {
        AudioUnitPropertyID prop;
        AudioUnitScope scope;
        AudioUnitElement element;
    };
    static constexpr uint32_t kMaxQueuedNotifications = 16;
    std::atomic<uintptr_t> fNotificationQueueOwner;
    QueuedNotification fQueuedNotifications[kMaxQueuedNotifications];
    uint32_t fQueuedNotificationCount;

    // Caching
    const uint32_t fParameterCount;
    std::atomic<float>* fLastParameterValues;
    std::vector<uint32_t> fOutputOrTriggerIndices;
    uint32_t fBypassParameterIndex;
    uint32_t fResetParameterIndex;

   #if DAF_PLUGIN_WANT_MIDI_INPUT
    // What the host's MIDI calls queue for the next render, from any thread (MidiInputQueue), and the notes the UI
    // sends, which a render that runs adds to what it takes.
    MidiInputQueue fMidiInput;
    SmallStackRingBuffer fNotesRingBuffer;
   #endif

   #if DAF_PLUGIN_WANT_MIDI_OUTPUT
    MidiOutputList fMidiOutputList;
    AUMIDIOutputCallbackStruct fMidiOutput;
   #endif

   #if DAF_PLUGIN_WANT_PROGRAMS
    uint32_t fLastFactoryProgram;
    uint32_t fProgramCount;
    AUPreset* fFactoryPresetsData;
   #endif
    AUPreset fPresentPreset; // see setPresentPreset()
    mutable std::mutex fPresentPresetLock;

   #if DAF_PLUGIN_WANT_STATE
    const uint32_t fStateCount;
    StringMap fStateMap;
   #endif

   #if DAF_PLUGIN_WANT_TIMEPOS
    HostCallbackInfo fHostCallbackInfo;
    TimePosition fTimePosition;
   #endif

    // ----------------------------------------------------------------------------------------------------------------

#if DAF_PLUGIN_NUM_INPUTS != 0
    void configureInputBuses()
    {
        for (uint16_t portIndex = 0; portIndex < DAF_PLUGIN_NUM_INPUTS; ++portIndex)
        {
            const AudioPortWithBusId& port(fPlugin.getAudioPort(true, portIndex));
            const bool grouped = port.groupId != kPortGroupNone;
            const bool sidechain = (port.hints & kAudioPortIsSidechain) != 0x0;
            uint16_t busIndex = fInputBusCount;

            for (uint16_t i = 0; i < fInputBusCount; ++i)
            {
                const AUInputBus& bus(fInputBuses[i]);
                if (grouped ? (bus.grouped && bus.groupId == port.groupId)
                            : (! bus.grouped && bus.sidechain == sidechain))
                {
                    busIndex = i;
                    break;
                }
            }

            if (busIndex == fInputBusCount)
            {
                AUInputBus& bus(fInputBuses[fInputBusCount++]);
                bus.groupId = port.groupId;
                bus.grouped = grouped;
                bus.sidechain = sidechain;
                bus.sampleRate = d_nextSampleRate;
            }

            AUInputBus& bus(fInputBuses[busIndex]);
            DAF_SAFE_ASSERT(bus.sidechain == sidechain);
            fInputPortBuses[portIndex] = busIndex;
            fInputPortChannels[portIndex] = bus.declaredChannels++;
            bus.channels = bus.declaredChannels;
        }

        configureChannelInfo();
    }

    uint16_t getInputBusChannelsForTotal(const uint16_t busIndex, const int16_t total) const noexcept
    {
        if (total <= 0)
            return 0;

        uint16_t channels = 0;
        const uint16_t portCount = std::min<uint16_t>(static_cast<uint16_t>(total),
                                                       DAF_PLUGIN_NUM_INPUTS);
        for (uint16_t portIndex = 0; portIndex < portCount; ++portIndex)
            if (fInputPortBuses[portIndex] == busIndex)
                ++channels;
        return channels;
    }

    bool isInputBusChannelCountValid(const uint16_t busIndex, const uint16_t channels) const noexcept
    {
        for (uint16_t i = 0; i < ARRAY_SIZE(kChannelInfo); ++i)
            if (getInputBusChannelsForTotal(busIndex, kChannelInfo[i].inChannels) == channels)
                return true;
       #if DAF_PLUGIN_SIDECHAIN_ON_EXTRA_IO
        // A sidechain bus may also run narrower than declared: Logic sets every input element of a mono track to
        // one channel, and abandons the unit when one refuses. The channels it does not carry read silence.
        if (busIndex != 0 && fInputBuses[busIndex].sidechain && getDeclaredSidechainChannels() != 0
            && channels <= fInputBuses[busIndex].declaredChannels)
            return true;
       #endif
        return false;
    }

    uint16_t getActiveInputCount() const noexcept
    {
        uint16_t channels = fInputBuses[0].channels;
        for (uint16_t busIndex = 1; busIndex < fInputBusCount; ++busIndex)
            if (fInputBuses[busIndex].hasSource())
                channels += fInputBuses[busIndex].channels;
        return channels;
    }

   #if DAF_PLUGIN_SIDECHAIN_ON_EXTRA_IO
    /* DAF_PLUGIN_SIDECHAIN_ON_EXTRA_IO: a main bus the plugin declares on its own, with every connected sidechain bus
     * at its declared width or narrower on top. On a mono track Logic sets every input element to one channel,
     * initializes, and then connects both elements, so the summed count (1 + 1) is no declared combination although
     * the plugin can run it; a host may also connect a stereo sidechain to a mono main (1 + 2). The sidechain keeps
     * its declared ports, and the channels a connected bus does not carry read silence. */

    // The plugin's main-bus layout for numOutputs: the input count of the declared combination with numOutputs whose
    // ports are all on the main bus. 0 when there is none, or when the combinations declared for numOutputs put
    // different widths on the main bus: the summed count ioChanged() reports could not be split into main and
    // sidechain then.
    uint16_t getDeclaredMainLayout(const uint16_t numOutputs) const noexcept
    {
        int mainWidth = -1;
        bool mainOnly = false;
        for (uint16_t i = 0; i < ARRAY_SIZE(kChannelInfo); ++i)
        {
            if (kChannelInfo[i].outChannels != numOutputs)
                continue;
            const int width = getInputBusChannelsForTotal(0, kChannelInfo[i].inChannels);
            if (mainWidth >= 0 && width != mainWidth)
                return 0;
            mainWidth = width;
            mainOnly = mainOnly || width == kChannelInfo[i].inChannels;
        }
        return mainOnly && mainWidth > 0 ? static_cast<uint16_t>(mainWidth) : 0;
    }

    // The declared width of the plugin's sidechain bus: 0 without one, or with more than one (the reported count
    // could not tell which of them runs narrow).
    uint16_t getDeclaredSidechainChannels() const noexcept
    {
        uint16_t channels = 0;
        for (uint16_t busIndex = 1; busIndex < fInputBusCount; ++busIndex)
        {
            if (! fInputBuses[busIndex].sidechain)
                continue;
            if (channels != 0)
                return 0;
            channels = fInputBuses[busIndex].declaredChannels;
        }
        return channels;
    }

    // Whether the active buses carry a declared combination's ports bus by bus. Its total alone no longer tells once
    // a sidechain may run narrow: a mono main with a mono sidechain sums to the 2 of a stereo main without one.
    bool isDeclaredLayoutBusByBus(const uint16_t numOutputs) const noexcept
    {
        for (uint16_t i = 0; i < ARRAY_SIZE(kChannelInfo); ++i)
        {
            if (kChannelInfo[i].outChannels != numOutputs)
                continue;

            bool matches = true;
            for (uint16_t busIndex = 0; busIndex < fInputBusCount && matches; ++busIndex)
            {
                const AUInputBus& bus(fInputBuses[busIndex]);
                const uint16_t active = busIndex == 0 || bus.hasSource() ? bus.channels : 0;
                matches = active == getInputBusChannelsForTotal(busIndex, kChannelInfo[i].inChannels);
            }
            if (matches)
                return true;
        }
        return false;
    }

    // Whether the active buses are the declared main layout for numOutputs with the connected sidechain on top.
    bool isSidechainOnDeclaredMainLayout(const uint16_t numOutputs) const noexcept
    {
        const uint16_t mainWidth = getDeclaredMainLayout(numOutputs);
        if (mainWidth == 0 || getDeclaredSidechainChannels() == 0 || fInputBuses[0].channels != mainWidth)
            return false;

        bool connected = false;
        for (uint16_t busIndex = 1; busIndex < fInputBusCount; ++busIndex)
        {
            const AUInputBus& bus(fInputBuses[busIndex]);
            if (! bus.hasSource() || bus.channels == 0)
                continue;
            if (! bus.sidechain || bus.channels > bus.declaredChannels)
                return false;
            connected = true;
        }
        return connected;
    }
   #endif
#endif

#if defined(DAF_PLUGIN_EXTRA_IO) && DAF_PLUGIN_NUM_INPUTS != 0 && DAF_PLUGIN_NUM_OUTPUTS != 0
    // Whether the plugin can run the active buses, numInputs channels in all: a declared combination, or (opt-in) a
    // declared combination bus by bus or the sidechain on the declared main-bus layout. With the opt-in the summed
    // count alone is ambiguous (a narrow sidechain), so the buses are checked one by one.
    bool isActivePortIOValid(const uint16_t numInputs, const uint16_t numOutputs) const noexcept
    {
       #if DAF_PLUGIN_SIDECHAIN_ON_EXTRA_IO
        (void)numInputs;
        return isDeclaredLayoutBusByBus(numOutputs) || isSidechainOnDeclaredMainLayout(numOutputs);
       #else
        return isNumChannelsComboValid(numInputs, numOutputs);
       #endif
    }

    // Whether the plugin can run the counts it was last told, judged from those counts alone: the render guard must
    // not depend on bus state that a property call may be changing meanwhile.
    bool isReportedPortIOValid(const uint16_t numInputs, const uint16_t numOutputs) const noexcept
    {
        if (isNumChannelsComboValid(numInputs, numOutputs))
            return true;
       #if DAF_PLUGIN_SIDECHAIN_ON_EXTRA_IO
        const uint16_t mainWidth = getDeclaredMainLayout(numOutputs);
        return mainWidth != 0 && numInputs > mainWidth && numInputs - mainWidth <= getDeclaredSidechainChannels();
       #else
        return false;
       #endif
    }
#endif

    void configureChannelInfo()
    {
        for (uint16_t i = 0; i < ARRAY_SIZE(kChannelInfo); ++i)
        {
            AUChannelInfo info = kChannelInfo[i];
           #if DAF_PLUGIN_NUM_INPUTS != 0
            info.inChannels = static_cast<SInt16>(getInputBusChannelsForTotal(0, info.inChannels));
           #endif

            bool duplicate = false;
            for (uint16_t j = 0; j < fChannelInfoCount; ++j)
            {
                if (fChannelInfo[j].inChannels == info.inChannels
                    && fChannelInfo[j].outChannels == info.outChannels)
                {
                    duplicate = true;
                    break;
                }
            }

            if (! duplicate)
                fChannelInfo[fChannelInfoCount++] = info;
        }
    }

#ifdef DAF_PLUGIN_EXTRA_IO
    bool updatePluginAudioPortIO()
    {
       #if DAF_PLUGIN_NUM_INPUTS != 0
        const uint16_t numInputs = getActiveInputCount();
       #else
        constexpr const uint16_t numInputs = 0;
       #endif
       #if DAF_PLUGIN_NUM_OUTPUTS != 0
        const uint16_t numOutputs = fNumOutputs;
       #else
        constexpr const uint16_t numOutputs = 0;
       #endif

       #if DAF_PLUGIN_NUM_INPUTS != 0 && DAF_PLUGIN_NUM_OUTPUTS != 0
        if (! isActivePortIOValid(numInputs, numOutputs))
            return false;
       #endif

       #if DAF_PLUGIN_NUM_INPUTS != 0
        fNumInputs = numInputs;
       #endif
        fPlugin.setAudioPortIO(numInputs, numOutputs);
        return true;
    }
#endif

    // ----------------------------------------------------------------------------------------------------------------

    // Every unit in the process that is initialized or has property listeners shares one timer on the main run loop,
    // and leaves it in its destructor at the latest. The watch's lock guards the list of units and every unit's
    // property listeners, and is never held while a listener runs: a listener may wait for another thread that
    // initializes, uninitializes or disposes a unit, or adds a listener. Each tick makes one pass over the units
    // watched when it began. For a unit still watched that has something to tell, it copies the listeners out under
    // the lock and calls them without it. A unit disposed on another thread meanwhile waits for its own listeners to
    // return (`calls`); on the main thread, from inside one of them, it does not wait for itself, and the watch reads
    // nothing of it once its listeners have run.
    //
    // Known limit: a listener removed off the main thread is waited for as well, and that is a deadlock if the remover
    // holds a lock that the listener takes. The system's own event listeners are such a pair: a host that calls
    // AUEventListenerRemoveEventType() for a property on another thread, in the moment the main thread tells that
    // property, hangs. For the latency it has always been so, for the bypass since the watch tells of it too. The moment
    // is short: it takes constant automation and thousands of removals to hit it. Not to wait is no way out, and nor is
    // to give up after a while: the listener's object is freed when the removal returns. AUListenerDispose() is fine.
    struct ListenerWatch
    {
        struct Call {
            uint64_t unitId;
            PropertyListener listener;
        };

        std::mutex lock;
        std::condition_variable told;   // a call has returned
        std::vector<PluginAU*> units;
        std::vector<Call> calls;        // what the main thread is in: a listener that runs the main run loop, for a
                                        // dialog say, has an editor's idle, and the listeners told there, inside it
        CFRunLoopTimerRef timer;

        ListenerWatch() : lock(), told(), units(), calls(), timer(nullptr) {}

        bool isWatched(const PluginAU* const unit) const
        {
            return std::find(units.begin(), units.end(), unit) != units.end();
        }

        // The same for a unit that a listener may have disposed since `id` was read: a new one can have its address.
        bool isWatched(const PluginAU* const unit, const uint64_t id) const
        {
            return isWatched(unit) && unit->fWatchId == id;
        }

        // Whether the main thread is in a listener of the unit with this id that is one of `which`.
        template <class Which>
        bool isCalling(const uint64_t unitId, const Which& which) const
        {
            return std::any_of(calls.begin(), calls.end(), [unitId, &which](const Call& call) {
                return call.unitId == unitId && which(call.listener);
            });
        }
    };

    // Never destroyed: the main run loop can fire the timer while the process tears its statics down.
    static ListenerWatch& listenerWatch()
    {
        static ListenerWatch* const watch = new ListenerWatch();
        return *watch;
    }

    static uint64_t nextWatchId() noexcept
    {
        static std::atomic<uint64_t> lastId(0);
        return ++lastId;
    }

    // Under the watch's lock, whenever the unit is initialized or uninitialized, or gains or loses a listener.
    void updateListenerWatch(ListenerWatch& watch)
    {
        const bool wanted = fInitialized || ! fPropertyListeners.empty();
        if (wanted == watch.isWatched(this))
            return;

        if (! wanted)
        {
            removeFromListenerWatch(watch);
            return;
        }

        watch.units.push_back(this);
        if (watch.timer != nullptr)
            return;
        // 50 ms keeps a lookahead change's compensation close behind the change, and an open editor asks for what
        // concerns it more often than that ('DPFt'); the tolerance lets the system coalesce the wake-ups with others.
        constexpr CFTimeInterval kInterval = 0.05;
        watch.timer = CFRunLoopTimerCreate(kCFAllocatorDefault, CFAbsoluteTimeGetCurrent() + kInterval, kInterval,
                                           0, 0, listenerTimerCallback, nullptr);
        DAF_SAFE_ASSERT_RETURN(watch.timer != nullptr,);
        CFRunLoopTimerSetTolerance(watch.timer, 0.5 * kInterval);
        CFRunLoopAddTimer(CFRunLoopGetMain(), watch.timer, kCFRunLoopCommonModes);
    }

    // Under the watch's lock.
    void removeFromListenerWatch(ListenerWatch& watch)
    {
        watch.units.erase(std::remove(watch.units.begin(), watch.units.end(), this), watch.units.end());
        if (watch.units.empty() && watch.timer != nullptr)
        {
            CFRunLoopTimerInvalidate(watch.timer);
            CFRelease(watch.timer);
            watch.timer = nullptr;
        }
    }

    void setInitialized(const bool initialized)
    {
        ListenerWatch& watch(listenerWatch());
        const std::lock_guard<std::mutex> guard(watch.lock);
        fInitialized = initialized;
        updateListenerWatch(watch);
    }

    // The unit is going away: it waits for its listeners to return if the main thread is calling them, unless this is
    // the main thread.
    void leaveListenerWatch()
    {
        ListenerWatch& watch(listenerWatch());
        std::unique_lock<std::mutex> guard(watch.lock);
        removeFromListenerWatch(watch);
        if (pthread_main_np() == 0)
            watch.told.wait(guard, [&watch, this] {
                return ! watch.isCalling(fWatchId, [](const PropertyListener&) { return true; });
            });
    }

    // A listener removed off the main thread may be the one the main thread is calling right now, and the host may
    // free what it reads once the removal returns. Wait for that call to end (on the main thread it is the listener's
    // own call, removing itself). The watch calls no listener that is not registered.
    template <class Removed>
    void removePropertyListeners(const Removed& removed)
    {
        ListenerWatch& watch(listenerWatch());
        std::unique_lock<std::mutex> guard(watch.lock);
        fPropertyListeners.erase(std::remove_if(fPropertyListeners.begin(), fPropertyListeners.end(), removed),
                                 fPropertyListeners.end());
        updateListenerWatch(watch);
        if (pthread_main_np() == 0)
            watch.told.wait(guard, [&watch, &removed, this] { return ! watch.isCalling(fWatchId, removed); });
    }

    // Main thread: one pass over the units watched now, each told at most once of each thing, so a latency or a meter
    // that moves on every block cannot hold the main run loop.
    static void listenerTimerCallback(CFRunLoopTimerRef, void*)
    {
        ListenerWatch& watch(listenerWatch());
        std::vector<PluginAU*> pass;
        {
            const std::lock_guard<std::mutex> guard(watch.lock);
            pass = watch.units;
        }
        for (PluginAU* const unit : pass)
            tellPendingListeners(watch, unit, false);
    }

    // Main thread: tells `unit`'s listeners what waits for them, if it is still watched. `unit` is not read unless it
    // is (it may have been disposed since the pass began, or by one of the listeners told here).
    // With `editorsOnly` it is an editor that asks, inside a call into the unit. A host's own listener must not run
    // there: it may dispose the unit, which waits for that call, or close the editor that is still in its idle. What
    // is for the host stays for the watch, and the bypass parameter with it, which both have a property for.
    static void tellPendingListeners(ListenerWatch& watch, PluginAU* const unit, const bool editorsOnly)
    {
        uint64_t id;
        bool renderFailed;
        std::vector<uint32_t> parameters;
        uint32_t bypassParameterIndex;
       #if DAF_PLUGIN_WANT_LATENCY
        bool latencyMoved;
       #endif
        {
            const std::lock_guard<std::mutex> guard(watch.lock);
            if (! watch.isWatched(unit))
                return;
            id = unit->fWatchId;
           #if DAF_PLUGIN_WANT_LATENCY
            // told while the unit is initialized: a move still pending when it is uninitialized waits for the next
            // Initialize, which may move it again
            const uint32_t latency = unit->fRenderedLatency.load(std::memory_order_relaxed);
            latencyMoved = ! editorsOnly && unit->fInitialized && latency != unit->fNotifiedLatency;
            if (latencyMoved)
                unit->fNotifiedLatency = latency;
           #endif
            renderFailed = ! editorsOnly && unit->fHasPendingRenderError.exchange(false, std::memory_order_acquire);
            bypassParameterIndex = unit->fBypassParameterIndex;
            if (unit->fHasPendingParameters.exchange(false, std::memory_order_acquire))
                for (uint32_t i = 0; i < unit->fParameterCount; ++i)
                {
                    if (editorsOnly && i == bypassParameterIndex)
                    {
                        if (unit->fPendingParameters[i].load(std::memory_order_relaxed))
                            unit->fHasPendingParameters.store(true, std::memory_order_release);
                    }
                    else if (unit->fPendingParameters[i].exchange(false, std::memory_order_acquire))
                    {
                        parameters.push_back(i);
                    }
                }
        }

       #if DAF_PLUGIN_WANT_LATENCY
        if (latencyMoved && ! tellListeners(watch, unit, id, kAudioUnitProperty_Latency, 0))
            return;
       #endif
        if (renderFailed && ! tellListeners(watch, unit, id, kAudioUnitProperty_LastRenderError, 0))
            return;
        for (const uint32_t index : parameters)
        {
            if (! tellListeners(watch, unit, id, 'DPFp', index))
                return;
            if (index == bypassParameterIndex && ! tellListeners(watch, unit, id, kAudioUnitProperty_BypassEffect, 0))
                return;
        }
    }

    // Under the watch's lock.
    bool isRegistered(const PropertyListener& listener) const
    {
        return std::any_of(fPropertyListeners.begin(), fPropertyListeners.end(), [&listener](const PropertyListener& pl) {
            return pl.prop == listener.prop && pl.proc == listener.proc && pl.userData == listener.userData;
        });
    }

    // Main thread: tells the listeners of `unit`, which has this id, of `prop` (global scope). False once the unit is no
    // longer watched.
    static bool tellListeners(ListenerWatch& watch, PluginAU* const unit, const uint64_t id,
                              const AudioUnitPropertyID prop, const AudioUnitElement elem)
    {
        PropertyListeners listeners;
        {
            const std::lock_guard<std::mutex> guard(watch.lock);
            if (! watch.isWatched(unit, id))
                return false;
            for (const PropertyListener& listener : unit->fPropertyListeners)
                if (listener.prop == prop)
                    listeners.push_back(listener);
        }
        for (const PropertyListener& listener : listeners)
        {
            AudioUnit component;
            {
                // Each call checks again, under the lock, that the unit is watched and the listener registered: an
                // earlier listener may have disposed the unit or removed this one, and a host thread may have
                // removed it, and then freed what it reads, since the copy was taken.
                const std::lock_guard<std::mutex> guard(watch.lock);
                if (! watch.isWatched(unit, id))
                    return false;
                if (! unit->isRegistered(listener))
                    continue;
                component = unit->fComponent;
                const typename ListenerWatch::Call call = { id, listener };
                watch.calls.push_back(call);
            }
            listener.proc(listener.userData, component, prop, kAudioUnitScope_Global, elem);
            {
                const std::lock_guard<std::mutex> guard(watch.lock);
                watch.calls.pop_back();
            }
            watch.told.notify_all();
        }
        return true;
    }

    // A parameter has a new value: tells the editors ('DPFp') and, for the bypass parameter, the host's listeners of
    // that property. At once on the main thread; from any other, render's included, when the watch next runs.
    void notifyParameterListeners(const uint32_t index)
    {
        if (pthread_main_np() == 0)
        {
            leaveForParameterListeners(index);
            return;
        }
        if (notifyPropertyListeners('DPFp', kAudioUnitScope_Global, index) && fBypassParameterIndex == index)
            notifyPropertyListeners(kAudioUnitProperty_BypassEffect, kAudioUnitScope_Global, 0);
    }

    void leaveForParameterListeners(const uint32_t index) noexcept
    {
        fPendingParameters[index].store(true, std::memory_order_release);
        fHasPendingParameters.store(true, std::memory_order_release);
    }

    void sendParameterEvent(const AudioUnitEventType type, const uint32_t index)
    {
        AudioUnitEvent event;
        std::memset(&event, 0, sizeof(event));
        event.mEventType                        = type;
        event.mArgument.mParameter.mAudioUnit   = fComponent;
        event.mArgument.mParameter.mParameterID = index;
        event.mArgument.mParameter.mScope       = kAudioUnitScope_Global;
        AUEventListenerNotify(NULL, NULL, &event);
    }

    // Tells the listeners of `prop` at once, on the calling thread. False if the unit is not to be read any more: one of
    // the listeners may have disposed it. (The watch also counts an uninitialized unit without listeners as gone, and
    // then there is nobody left to tell.)
    bool notifyPropertyListeners(const AudioUnitPropertyID prop, const AudioUnitScope scope, const AudioUnitElement elem)
    {
        // Inside a guarded property set, on its thread: queued, and told once its reconfiguration is over.
        if (fNotificationQueueOwner.load(std::memory_order_relaxed) == currentThreadId())
        {
            for (uint32_t i = 0; i < fQueuedNotificationCount; ++i)
                if (fQueuedNotifications[i].prop == prop && fQueuedNotifications[i].scope == scope
                    && fQueuedNotifications[i].element == elem)
                    return true;
            DAF_SAFE_ASSERT_RETURN(fQueuedNotificationCount < kMaxQueuedNotifications, true);
            const QueuedNotification notification = { prop, scope, elem };
            fQueuedNotifications[fQueuedNotificationCount++] = notification;
            return true;
        }

        // The listeners to tell are copied out first: one may add or remove a listener, or dispose the unit. Each call
        // checks again that the unit is there and the listener registered, for the same reason. What the watch does
        // beyond that, making a removal on another thread wait for the call, is not done here: a host may set a
        // property while it holds a lock that the remover has to take (see ListenerWatch).
        ListenerWatch& watch(listenerWatch());
        PropertyListeners listeners;
        {
            const std::lock_guard<std::mutex> guard(watch.lock);
            for (const PropertyListener& listener : fPropertyListeners)
                if (listener.prop == prop)
                    listeners.push_back(listener);
        }
        const AudioUnit component = fComponent;
        const uint64_t id = fWatchId;
        for (const PropertyListener& listener : listeners)
        {
            {
                const std::lock_guard<std::mutex> guard(watch.lock);
                if (! watch.isWatched(this, id))
                    return false;
                if (! isRegistered(listener))
                    continue;
            }
            listener.proc(listener.userData, component, prop, scope, elem);
        }
        const std::lock_guard<std::mutex> guard(watch.lock);
        return watch.isWatched(this, id);
    }

    void notifyRenderListeners(AudioUnitRenderActionFlags* const ioActionFlags,
                               const AudioTimeStamp* const inTimeStamp,
                               const UInt32 inBusNumber,
                               const UInt32 inNumberFrames,
                               AudioBufferList* const ioData)
    {
        for (RenderListeners::iterator it = fRenderListeners.begin(); it != fRenderListeners.end(); ++it)
        {
            const RenderListener& rl(*it);

            rl.proc(rl.userData, ioActionFlags, inTimeStamp, inBusNumber, inNumberFrames, ioData);
        }
    }

    // ----------------------------------------------------------------------------------------------------------------

    void run(const float** inputs, float** outputs, const uint32_t frames, const AudioTimeStamp* const inTimeStamp)
    {
       #if DAF_PLUGIN_WANT_MIDI_INPUT
        // This run's events: the queue's (none when a MIDI call on another thread holds it at this moment; they then
        // wait for the next run), then the UI's notes. A run without frames leaves both for the next one: a plugin
        // returns early on no frames, and would drop them.
        MidiInputQueue::Set* const midi = frames != 0 ? fMidiInput.take() : nullptr;
        if (midi != nullptr && midi->count != kMaxMidiEvents && fNotesRingBuffer.isDataAvailableForReading())
        {
            uint8_t midiData[3];
            const uint32_t frame = midi->count != 0 ? midi->events[midi->count - 1].frame : 0;

            while (fNotesRingBuffer.isDataAvailableForReading())
            {
                if (! fNotesRingBuffer.readCustomData(midiData, 3))
                    break;

                MidiEvent& midiEvent(midi->events[midi->count++]);
                midiEvent.frame = frame;
                midiEvent.size  = 3;
                std::memcpy(midiEvent.data, midiData, 3);
                midiEvent.data[3] = 0;
                midiEvent.dataExt = nullptr;

                if (midi->count == kMaxMidiEvents)
                    break;
            }
        }
       #endif

       #if DAF_PLUGIN_WANT_MIDI_OUTPUT
        fMidiOutputList.clear();
       #endif

       #if DAF_PLUGIN_WANT_TIMEPOS
        fTimePosition.bpmValid = false;
        if (fHostCallbackInfo.beatAndTempoProc != nullptr ||
            fHostCallbackInfo.musicalTimeLocationProc != nullptr ||
            fHostCallbackInfo.transportStateProc != nullptr)
        {
            // reused values so we can check null and return value together
            Boolean b1 = false;
            Float32 f1 = 4.f; // initial value for beats per bar
            Float64 g1 = 0.0;
            Float64 g2 = 0.0;
            UInt32 u1 = 0;

            if (fHostCallbackInfo.musicalTimeLocationProc != nullptr
                && fHostCallbackInfo.musicalTimeLocationProc(fHostCallbackInfo.hostUserData,
                                                             nullptr, &f1, &u1, nullptr) == noErr)
            {
                fTimePosition.bbt.beatsPerBar = f1;
                fTimePosition.bbt.beatType    = u1;
            }
            else
            {
                fTimePosition.bbt.beatsPerBar = 4.f;
                fTimePosition.bbt.beatType    = 4.f;
            }

            if (fHostCallbackInfo.beatAndTempoProc != nullptr
                && fHostCallbackInfo.beatAndTempoProc(fHostCallbackInfo.hostUserData, &g1, &g2) == noErr)
            {
                const double beat = static_cast<int32_t>(g1);

                fTimePosition.bbt.valid = true;
                fTimePosition.bbt.bar   = static_cast<int32_t>(beat / f1) + 1;
                fTimePosition.bbt.beat  = static_cast<int32_t>(std::fmod(beat, f1)) + 1;
                fTimePosition.bbt.tick  = std::fmod(g1, 1.0) * 1920.0;
                fTimePosition.bbt.beatsPerMinute = g2;
                fTimePosition.bpmValid = g2 > 0.0;
            }
            else
            {
                fTimePosition.bbt.valid = false;
                fTimePosition.bpmValid = false;
                fTimePosition.bbt.bar   = 1;
                fTimePosition.bbt.beat  = 1;
                fTimePosition.bbt.tick  = 0.0;
                fTimePosition.bbt.beatsPerMinute = 120.0;
            }

            if (fHostCallbackInfo.transportStateProc != nullptr
                && fHostCallbackInfo.transportStateProc(fHostCallbackInfo.hostUserData,
                                                        &b1, nullptr, &g1, nullptr, nullptr, nullptr) == noErr)
            {
                fTimePosition.playing = b1;
                fTimePosition.frame = static_cast<int64_t>(g1);
            }
            else
            {
                fTimePosition.playing = false;
                fTimePosition.frame = 0;
            }

            fTimePosition.bbt.barStartTick = kDefaultTicksPerBeat *
                                             fTimePosition.bbt.beatsPerBar *
                                             (fTimePosition.bbt.bar - 1);

            fPlugin.setTimePosition(fTimePosition);
        }
       #endif

       #if DAF_PLUGIN_WANT_MIDI_INPUT
        if (midi != nullptr)
        {
            fPlugin.run(inputs, outputs, frames, midi->events, midi->count);
            fMidiInput.release(midi);
        }
        else
        {
            fPlugin.run(inputs, outputs, frames, nullptr, 0);
        }
       #else
        fPlugin.run(inputs, outputs, frames);
       #endif
       #if DAF_PLUGIN_WANT_LATENCY
        // Plugin::setLatency() may be called from run(); the listeners hear of it on the main thread.
        fRenderedLatency.store(fPlugin.getLatency(), std::memory_order_relaxed);
       #endif

       #if DAF_PLUGIN_WANT_MIDI_OUTPUT
        if (! fMidiOutputList.isEmpty() && fMidiOutput.midiOutputCallback != nullptr)
            fMidiOutput.midiOutputCallback(fMidiOutput.userData, inTimeStamp, 0, fMidiOutputList.list());
       #else
        // unused
        (void)inTimeStamp;
       #endif

        // Parameter hints are fixed at construction. Only poll the parameters
        // that can publish a value from the render callback.
        for (const uint32_t i : fOutputOrTriggerIndices)
        {
            const float value = fPlugin.getParameterValue(i);

            if (d_isEqual(fLastParameterValues[i].load(std::memory_order_relaxed), value))
                continue;

            fLastParameterValues[i] = value;
            sendParameterEvent(kAudioUnitEvent_ParameterValueChange, i);
            leaveForParameterListeners(i);
        }
    }

    // The first error since the host last read the property, from render.
    void setLastRenderError(const OSStatus err)
    {
        OSStatus none = noErr;
        if (fLastRenderError.compare_exchange_strong(none, err, std::memory_order_relaxed))
            fHasPendingRenderError.store(true, std::memory_order_release);
    }

    // ----------------------------------------------------------------------------------------------------------------

    /* Release, and optionally allocate again, every buffer list this unit owns.
     *
     * Each AUBufferList frees itself by the shape it was allocated with, so this stays correct
     * across a bus reconfiguration that happened while the lists existed, and across a render that
     * left a bus list pointing at buffers the connected unit owns.
     */
    bool reallocAudioBufferList(const bool alloc)
    {
        fAudioBufferList.deallocate();

       #if DAF_PLUGIN_NUM_INPUTS != 0
        for (uint16_t busIndex = 0; busIndex < fInputBusCount; ++busIndex)
            fInputBuses[busIndex].bufferList.deallocate();
       #endif

        if (! alloc)
            return true;

       #if DAF_AU_SILENT_OUTPUT
        const uint16_t numBuffers = fSilentOutputChannels;
       #elif DAF_PLUGIN_NUM_OUTPUTS != 0
        #ifdef DAF_PLUGIN_EXTRA_IO
        const uint16_t numBuffers = fNumOutputs;
        #else
        constexpr const uint16_t numBuffers = DAF_PLUGIN_NUM_OUTPUTS;
        #endif
       #else
        const uint16_t numBuffers = fInputBuses[0].declaredChannels;
       #endif
        const uint32_t bufferSize = fPlugin.getBufferSize();

        if (! fAudioBufferList.allocate(numBuffers, bufferSize))
            return false;

       #if DAF_PLUGIN_NUM_INPUTS != 0
        for (uint16_t busIndex = 0; busIndex < fInputBusCount; ++busIndex)
        {
            AUInputBus& bus(fInputBuses[busIndex]);
            if (! bus.bufferList.allocate(bus.declaredChannels, bufferSize))
            {
                reallocAudioBufferList(false);
                return false;
            }
        }
       #endif

        return true;
    }

    // ----------------------------------------------------------------------------------------------------------------

    // What a host shows behind the parameter's value: the standard unit its text names, else one of that name.
    static void setParameterUnit(AudioUnitParameterInfo& info, const String& unit)
    {
        static constexpr const struct { const char* text; AudioUnitParameterUnit unit; } kStandardUnits[] = {
            { "db",  kAudioUnitParameterUnit_Decibels },
            { "hz",  kAudioUnitParameterUnit_Hertz },
            { "ms",  kAudioUnitParameterUnit_Milliseconds },
            { "s",   kAudioUnitParameterUnit_Seconds },
            { "%",   kAudioUnitParameterUnit_Percent },
            { "bpm", kAudioUnitParameterUnit_BPM },
        };

        info.unit = kAudioUnitParameterUnit_Generic;

        if (unit.isEmpty())
            return;

        String lowerUnit(unit);
        lowerUnit.toLower();

        for (const auto& standard : kStandardUnits)
        {
            if (lowerUnit != standard.text)
                continue;
            info.unit = standard.unit;
            return;
        }

        // the host releases it as it does the parameter's name (kAudioUnitParameterFlag_CFNameRelease)
        info.unitName = CFStringCreateWithCString(nullptr, unit, kCFStringEncodingUTF8);
        if (info.unitName != nullptr)
            info.unit = kAudioUnitParameterUnit_CustomUnit;
    }

    // The text the plugin has for a value of a parameter whose values have strings
    // (kAudioUnitParameterFlag_ValuesHaveStrings): its own text, or the value's label. A value between the labels has
    // none, and is a number with the parameter's unit. False for any other parameter: the host shows its numbers.
    bool getParameterStringForValue(const uint32_t index, float value, char* const text, const uint32_t size) const
    {
        if (fPlugin.hasCustomParameterText(index))
            return fPlugin.getParameterValueText(index, value, text, size);
        if (fPlugin.getParameterEnumValues(index).count == 0)
            return false;

        const ParameterRanges& ranges(fPlugin.getParameterRanges(index));
        const uint32_t hints = fPlugin.getParameterHints(index);
        if (hints & kParameterIsBoolean)
            value = value > ranges.min + (ranges.max - ranges.min) * 0.5f ? ranges.max : ranges.min;
        else if (hints & kParameterIsInteger)
            value = std::round(value);

        if (const char* const label = fPlugin.getParameterValueLabel(index, value))
        {
            d_strncpy(text, label, size);
            return true;
        }
        snprintf_param_value(text, value, ranges.min, ranges.max, size);
        append_param_unit(text, fPlugin.getParameterUnit(index), size);
        return true;
    }

    // Whether every step of an integer parameter has a label: kAudioUnitProperty_ParameterValueStrings names them all.
    bool hasParameterValueStrings(const uint32_t index) const noexcept
    {
        if ((fPlugin.getParameterHints(index) & (kParameterIsInteger | kParameterIsBoolean)) != kParameterIsInteger)
            return false;

        const ParameterRanges& ranges(fPlugin.getParameterRanges(index));
        const uint32_t labels = fPlugin.getParameterEnumValues(index).count;
        if (labels == 0 || d_isNotEqual(ranges.max - ranges.min, static_cast<float>(labels - 1)))
            return false;

        for (uint32_t i = 0; i < labels; ++i)
            if (fPlugin.getParameterValueLabel(index, ranges.min + static_cast<float>(i)) == nullptr)
                return false;

        return true;
    }

    CFArrayRef createParameterValueStrings(const uint32_t index) const
    {
        const float min = fPlugin.getParameterRanges(index).min;
        const uint32_t labels = fPlugin.getParameterEnumValues(index).count;
        const CFMutableArrayRef strings = CFArrayCreateMutable(nullptr, labels, &kCFTypeArrayCallBacks);

        for (uint32_t i = 0; i < labels && strings != nullptr; ++i)
        {
            const char* const label = fPlugin.getParameterValueLabel(index, min + static_cast<float>(i));
            const CFStringRef string = CFStringCreateWithCString(nullptr, label, kCFStringEncodingUTF8);
            // a label that is not UTF-8 still takes its place, which stands for the value
            CFArrayAppendValue(strings, string != nullptr ? string : CFSTR("?"));
            if (string != nullptr)
                CFRelease(string);
        }

        return strings;
    }

    // The preset that the unit has: one of the factory's, or with a negative number one of the user's or none. `name` is
    // of any type, as the host or a restored state has it, or null for none.
    // Number and name go together, and under a lock: a host may restore a state on one thread and read the preset on
    // another, to show its name.
    void setPresentPreset(const SInt32 number, const CFTypeRef name)
    {
        AUPreset preset;
        preset.presetNumber = number;
        preset.presetName = name != nullptr && CFGetTypeID(name) == CFStringGetTypeID()
                          ? static_cast<CFStringRef>(CFRetain(name)) : CFSTR("");
        {
            const std::lock_guard<std::mutex> guard(fPresentPresetLock);
            std::swap(fPresentPreset, preset);
        }
        CFRelease(preset.presetName);
    }

    // The caller releases the name.
    AUPreset copyPresentPreset() const
    {
        const std::lock_guard<std::mutex> guard(fPresentPresetLock);
        CFRetain(fPresentPreset.presetName);
        return fPresentPreset;
    }

   #if DAF_PLUGIN_WANT_PROGRAMS
    bool hasFactoryPreset() const
    {
        const std::lock_guard<std::mutex> guard(fPresentPresetLock);
        return fPresentPreset.presetNumber >= 0;
    }

    // The factory preset that a state was saved with, negative for none. Restored data is not trusted input and the
    // number indexes fFactoryPresetsData, so one that this build does not have is none as well.
    SInt32 getStateProgram(const CFDictionaryRef data) const
    {
        const CFTypeRef programRef = CFDictionaryGetValue(data, CFSTR("program"));
        SInt32 program = -1;
        if (programRef != nullptr && CFGetTypeID(programRef) == CFNumberGetTypeID()
            && CFNumberGetValue(static_cast<CFNumberRef>(programRef), kCFNumberSInt32Type, &program)
            && program >= 0 && static_cast<uint32_t>(program) < fProgramCount)
            return program;
        return -1;
    }
   #endif

    // The name that a state has for a preset of the user's. One saved with a factory preset in the unit has that preset's
    // name, whatever was edited since: it is no name for what the user made of it, unless the host has put another there.
    CFTypeRef getUserPresetName(const CFDictionaryRef clsInfo, const CFDictionaryRef data) const
    {
        const CFTypeRef name = CFDictionaryGetValue(clsInfo, CFSTR(kAUPresetNameKey));

       #if DAF_PLUGIN_WANT_PROGRAMS
        const SInt32 program = getStateProgram(data);
        if (name != nullptr && program >= 0 && CFEqual(name, fFactoryPresetsData[program].presetName))
            return nullptr;
       #else
        // unused
        (void)data;
       #endif

        return name;
    }

    CFMutableDictionaryRef retrieveClassInfo()
    {
        CFMutableDictionaryRef clsInfo = CFDictionaryCreateMutable(nullptr,
                                                                   0,
                                                                   &kCFTypeDictionaryKeyCallBacks,
                                                                   &kCFTypeDictionaryValueCallBacks);
        SInt32 value;

        value = 0;
        if (const CFNumberRef num = CFNumberCreate(nullptr, kCFNumberSInt32Type, &value))
        {
            CFDictionarySetValue(clsInfo, CFSTR(kAUPresetVersionKey), num);
            CFRelease(num);
        }

        value = kType;
        if (const CFNumberRef num = CFNumberCreate(nullptr, kCFNumberSInt32Type, &value))
        {
            CFDictionarySetValue(clsInfo, CFSTR(kAUPresetTypeKey), num);
            CFRelease(num);
        }

        value = kSubType;
        if (const CFNumberRef num = CFNumberCreate(nullptr, kCFNumberSInt32Type, &value))
        {
            CFDictionarySetValue(clsInfo, CFSTR(kAUPresetSubtypeKey), num);
            CFRelease(num);
        }

        value = kManufacturer;
        if (const CFNumberRef num = CFNumberCreate(nullptr, kCFNumberSInt32Type, &value))
        {
            CFDictionarySetValue(clsInfo, CFSTR(kAUPresetManufacturerKey), num);
            CFRelease(num);
        }

        const AUPreset preset = copyPresentPreset();
        CFDictionarySetValue(clsInfo, CFSTR(kAUPresetNameKey), preset.presetName);
        CFRelease(preset.presetName);

        if (const CFMutableDictionaryRef data = CFDictionaryCreateMutable(nullptr,
                                                                          0,
                                                                          &kCFTypeDictionaryKeyCallBacks,
                                                                          &kCFTypeDictionaryValueCallBacks))
        {
           #if DAF_PLUGIN_WANT_PROGRAMS
            const SInt32 program = preset.presetNumber;
            if (const CFNumberRef programRef = CFNumberCreate(nullptr, kCFNumberSInt32Type, &program))
            {
               CFDictionarySetValue(data, CFSTR("program"), programRef);
               CFRelease(programRef);
            }
           #endif

           #if DAF_PLUGIN_WANT_FULL_STATE
            // Update current state
            for (StringMap::const_iterator cit=fStateMap.begin(), cite=fStateMap.end(); cit != cite; ++cit)
            {
                const String& key(cit->first);
                fStateMap[key] = fPlugin.getStateValue(key);
            }
           #endif

           #if DAF_PLUGIN_WANT_STATE
            if (const CFMutableArrayRef statesRef = CFArrayCreateMutable(nullptr,
                                                                         fStateCount,
                                                                         &kCFTypeArrayCallBacks))
            {
                for (StringMap::const_iterator cit=fStateMap.begin(), cite=fStateMap.end(); cit != cite; ++cit)
                {
                    const String& key(cit->first);
                    const String& value(cit->second);

                   #if DAF_PLUGIN_WANT_DIRECT_ACCESS && ! DAF_PLUGIN_HAS_UI
                    bool wantStateKey = true;

                    for (uint32_t i=0; i<fStateCount; ++i)
                    {
                        if (fPlugin.getStateKey(i) == key)
                        {
                            if (fPlugin.getStateHints(i) & kStateIsOnlyForUI)
                                wantStateKey = false;

                            break;
                        }
                    }

                    if (! wantStateKey)
                        continue;
                   #endif

                    CFStringRef keyRef = CFStringCreateWithCString(nullptr, key, kCFStringEncodingASCII);
                    CFStringRef valueRef = CFStringCreateWithCString(nullptr, value, kCFStringEncodingUTF8);

                    if (const CFDictionaryRef dictRef = CFDictionaryCreate(nullptr,
                                                                           reinterpret_cast<const void**>(&keyRef),
                                                                           reinterpret_cast<const void**>(&valueRef),
                                                                           1,
                                                                           &kCFTypeDictionaryKeyCallBacks,
                                                                           &kCFTypeDictionaryValueCallBacks))
                    {
                        CFArrayAppendValue(statesRef, dictRef);
                        CFRelease(dictRef);
                    }

                    CFRelease(keyRef);
                    CFRelease(valueRef);
                }

                CFDictionarySetValue(data, CFSTR("states"), statesRef);
                CFRelease(statesRef);
            }
           #endif

            if (const CFMutableArrayRef paramsRef = CFArrayCreateMutable(nullptr,
                                                                         fParameterCount,
                                                                         &kCFTypeArrayCallBacks))
            {
                for (uint32_t i=0; i<fParameterCount; ++i)
                {
                    if (fPlugin.isParameterOutputOrTrigger(i))
                        continue;

                    const float value = fPlugin.getParameterValue(i);

                    CFStringRef keyRef = CFStringCreateWithCString(nullptr,
                                                                   fPlugin.getParameterSymbol(i),
                                                                   kCFStringEncodingASCII);
                    CFNumberRef valueRef = CFNumberCreate(nullptr, kCFNumberFloat32Type, &value);

                    if (CFDictionaryRef dictRef = CFDictionaryCreate(nullptr,
                                                                     reinterpret_cast<const void**>(&keyRef),
                                                                     reinterpret_cast<const void**>(&valueRef),
                                                                     1,
                                                                     &kCFTypeDictionaryKeyCallBacks,
                                                                     &kCFTypeDictionaryValueCallBacks))
                    {
                        CFArrayAppendValue(paramsRef, dictRef);
                        CFRelease(dictRef);
                    }

                    CFRelease(keyRef);
                    CFRelease(valueRef);
                }

                CFDictionarySetValue(data, CFSTR("params"), paramsRef);
                CFRelease(paramsRef);
            }

            CFDictionarySetValue(clsInfo, CFSTR(kAUPresetDataKey), data);
            CFRelease(data);
        }

        return clsInfo;
    }

    bool restoreClassInfo(const CFDictionaryRef clsInfo)
    {
        CFDictionaryRef data = nullptr;
        DAF_SAFE_ASSERT_RETURN(CFDictionaryGetValueIfPresent(clsInfo,
                                                                 CFSTR(kAUPresetDataKey),
                                                                 reinterpret_cast<const void**>(&data)), false);
        DAF_SAFE_ASSERT_RETURN(CFGetTypeID(data) == CFDictionaryGetTypeID(), false);

        bool parameterSnapshot = false;
       #if DAF_PLUGIN_WANT_STATE
        StringMap pendingStates;
        CFArrayRef statesRef = nullptr;
        if (CFDictionaryGetValueIfPresent(data, CFSTR("states"), reinterpret_cast<const void**>(&statesRef)))
        {
            if (statesRef == nullptr || CFGetTypeID(statesRef) != CFArrayGetTypeID()) return false;
            const auto readString = [](CFStringRef ref, CFStringEncoding encoding, String& out) {
                if (ref == nullptr || CFGetTypeID(ref) != CFStringGetTypeID()) return false;
                const CFIndex length = CFStringGetLength(ref);
                const CFIndex capacity = CFStringGetMaximumSizeForEncoding(length, encoding);
                if (capacity < 0) return false;
                std::vector<char> bytes(static_cast<size_t>(capacity) + 1u);
                CFIndex used = 0;
                const CFIndex converted = CFStringGetBytes(ref, CFRangeMake(0, length), encoding, 0, false,
                                                         reinterpret_cast<UInt8*>(bytes.data()), capacity, &used);
                // DAF's state API uses C strings. An embedded NUL cannot be
                // represented: silently truncating it can turn a different key
                // or malformed value into a valid snapshot.
                if (converted != length || used < 0 || used > capacity
                    || std::memchr(bytes.data(), 0, static_cast<size_t>(used)) != nullptr) return false;
                bytes[static_cast<size_t>(used)] = '\0';
                out = bytes.data();
                return true;
            };
            for (CFIndex i = 0; i < CFArrayGetCount(statesRef); ++i)
            {
                const CFDictionaryRef state = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(statesRef, i));
                if (state == nullptr || CFGetTypeID(state) != CFDictionaryGetTypeID()
                    || CFDictionaryGetCount(state) != 1) return false;
                CFStringRef keyRef = nullptr, valueRef = nullptr;
                CFDictionaryGetKeysAndValues(state, reinterpret_cast<const void**>(&keyRef),
                                            reinterpret_cast<const void**>(&valueRef));
                String key, value;
                if (!readString(keyRef, kCFStringEncodingASCII, key)
                    || !readString(valueRef, kCFStringEncodingUTF8, value)) return false;
                if (!fPlugin.wantStateKey(key)) continue;
                if (pendingStates.find(key) != pendingStates.end()
                    || !fPlugin.validateStateValue(key, value)) return false;
                pendingStates[key] = value;
                parameterSnapshot = parameterSnapshot || fPlugin.isParameterSnapshotState(key);
            }
        }
        if (!fPlugin.hasRequiredStates([&](const char* key) {
            return pendingStates.count(String(key));
        })) return false;
       #endif

       #if DAF_PLUGIN_WANT_PROGRAMS
        const SInt32 program = parameterSnapshot ? -1 : getStateProgram(data);
        if (program >= 0)
        {
            setPresentPreset(program, fFactoryPresetsData[program].presetName);
            fLastFactoryProgram = program;
            fPlugin.loadProgram(fLastFactoryProgram);
            for (uint32_t i=0; i<fParameterCount; ++i)
                fLastParameterValues[i] = fPlugin.getParameterValue(i);
            notifyPropertyListeners('DPFo', kAudioUnitScope_Global, 0);
        }
        else
       #endif
        {
            // the user's, unless a parameter snapshot turns out to be one of the factory's
            setPresentPreset(-1, getUserPresetName(clsInfo, data));
        }

        // Also for a state without a program, which has a name all the same. With programs, syncParameterSnapshot()
        // below tells of the preset that a parameter snapshot is.
        if (! DAF_PLUGIN_WANT_PROGRAMS || ! parameterSnapshot)
            notifyPropertyListeners(kAudioUnitProperty_PresentPreset, kAudioUnitScope_Global, 0);

       #if DAF_PLUGIN_WANT_STATE
        for (const auto& item : pendingStates)
        {
            fStateMap[item.first] = item.second;
            fPlugin.setState(item.first, item.second);
            for (uint32_t j = 0; j < fStateCount; ++j)
                if (fPlugin.getStateKey(j) == item.first)
                {
                    if ((fPlugin.getStateHints(j) & kStateIsOnlyForDSP) == 0x0)
                        notifyPropertyListeners('DPFs', kAudioUnitScope_Global, j);
                    break;
                }
        }
        if (parameterSnapshot) syncParameterSnapshot();
       #endif

        CFArrayRef paramsRef = nullptr;
        if (!parameterSnapshot && CFDictionaryGetValueIfPresent(data, CFSTR("params"), reinterpret_cast<const void**>(&paramsRef))
            && CFGetTypeID(paramsRef) == CFArrayGetTypeID())
        {
            const CFIndex numParams = CFArrayGetCount(paramsRef);
            char* symbol = nullptr;
            CFIndex symbolLen = -1;

            // a value the state gives a parameter, or the default of one it does not set (see below)
            const auto restoreParameter = [this](const uint32_t index, const float value)
            {
                fLastParameterValues[index] = value;
                fPlugin.setParameterValue(index, value);
                notifyParameterListeners(index);
            };
           #if DAF_PLUGIN_DEFAULT_MISSING_PARAMETERS_ON_RESTORE
            std::vector<bool> restoredParameters(fParameterCount, false);
           #endif

            for (CFIndex i=0; i<numParams; ++i)
            {
                const CFDictionaryRef param = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(paramsRef, i));
                DAF_SAFE_ASSERT_BREAK(CFGetTypeID(param) == CFDictionaryGetTypeID());
                DAF_SAFE_ASSERT_BREAK(CFDictionaryGetCount(param) == 1);

                CFStringRef keyRef = nullptr;
                CFNumberRef valueRef = nullptr;
                CFDictionaryGetKeysAndValues(param,
                                             reinterpret_cast<const void**>(&keyRef),
                                             reinterpret_cast<const void**>(&valueRef));
                DAF_SAFE_ASSERT_BREAK(keyRef != nullptr && CFGetTypeID(keyRef) == CFStringGetTypeID());
                DAF_SAFE_ASSERT_BREAK(valueRef != nullptr && CFGetTypeID(valueRef) == CFNumberGetTypeID());

                float value = 0.f;
                DAF_SAFE_ASSERT_BREAK(CFNumberGetValue(valueRef, kCFNumberFloat32Type, &value));

                // a saved value that is not finite never reaches the plugin
                if (! d_isFinite(value))
                    continue;

                const CFIndex keyRefLen = CFStringGetLength(keyRef);
                if (symbolLen < keyRefLen)
                {
                    symbolLen = keyRefLen;
                    symbol = static_cast<char*>(std::realloc(symbol, symbolLen + 1));
                }
                DAF_SAFE_ASSERT_BREAK(CFStringGetCString(keyRef, symbol, symbolLen + 1, kCFStringEncodingASCII));

                for (uint32_t j=0; j<fParameterCount; ++j)
                {
                    if (fPlugin.isParameterOutputOrTrigger(j))
                        continue;
                    if (! fPlugin.isSavedParameterSymbol(j, symbol))
                        continue;

                   #if DAF_PLUGIN_DEFAULT_MISSING_PARAMETERS_ON_RESTORE
                    restoredParameters[j] = true;
                   #endif
                    restoreParameter(j, value);
                    break;
                }
            }

            std::free(symbol);

           #if DAF_PLUGIN_DEFAULT_MISSING_PARAMETERS_ON_RESTORE
            // A parameter the state did not set takes its default rather than what the saved program set
            // (DafInfo.hpp), so one added after the state was saved plays as the build that saved it did.
            for (uint32_t j = 0; j < fParameterCount; ++j)
                if (! restoredParameters[j] && ! fPlugin.isParameterOutputOrTrigger(j))
                    restoreParameter(j, fPlugin.getParameterDefault(j));
           #endif
        }
        return true;
    }

    // ----------------------------------------------------------------------------------------------------------------
    // DAF callbacks

   #if DAF_PLUGIN_WANT_MIDI_OUTPUT
    // One packet per message, at the sample offset in the block that run() sends the list with (MidiOutputList).
    bool writeMidi(const MidiEvent& midiEvent)
    {
        DAF_CUSTOM_SAFE_ASSERT_ONCE_RETURN("MIDI output unsupported", fMidiOutput.midiOutputCallback != nullptr, false);
        DAF_CUSTOM_SAFE_ASSERT_ONCE_RETURN("Out of memory", fMidiOutputList.list() != nullptr, false);

        return fMidiOutputList.add(midiEvent.frame,
                                   midiEvent.size > MidiEvent::kDataSize ? midiEvent.dataExt : midiEvent.data,
                                   midiEvent.size);
    }

    static bool writeMidiCallback(void* const ptr, const MidiEvent& midiEvent)
    {
        return static_cast<PluginAU*>(ptr)->writeMidi(midiEvent);
    }
   #endif

   #if DAF_PLUGIN_WANT_PARAMETER_VALUE_CHANGE_REQUEST
    bool requestParameterValueChange(const uint32_t index, const float value)
    {
        fLastParameterValues[index] = value;
        sendParameterEvent(kAudioUnitEvent_ParameterValueChange, index);
        notifyParameterListeners(index);
        return true;
    }

    static bool requestParameterValueChangeCallback(void* const ptr, const uint32_t index, const float value)
    {
        return static_cast<PluginAU*>(ptr)->requestParameterValueChange(index, value);
    }
   #endif

   #if DAF_PLUGIN_WANT_STATE
    void syncParameterSnapshot()
    {
       #if DAF_PLUGIN_WANT_PROGRAMS
        // The program these values are, or a preset of the user's own: the unit no longer has the factory's it had.
        const int32_t program = fPlugin.getCurrentProgram();
        if (program >= 0 && static_cast<uint32_t>(program) < fProgramCount)
            setPresentPreset(program, fFactoryPresetsData[program].presetName);
        else if (hasFactoryPreset())
            setPresentPreset(-1, nullptr);
        notifyPropertyListeners(kAudioUnitProperty_PresentPreset, kAudioUnitScope_Global, 0);
       #endif
        for (uint32_t i=0; i<fParameterCount; ++i)
        {
            if (fPlugin.isParameterOutputOrTrigger(i))
                continue;

            fLastParameterValues[i] = fPlugin.getParameterValue(i);
            sendParameterEvent(kAudioUnitEvent_ParameterValueChange, i);
            notifyParameterListeners(i);
        }
    }

    bool updateState(const char* const key, const char* const newValue)
    {
        fPlugin.setState(key, newValue);

        for (uint32_t i=0; i<fStateCount; ++i)
        {
            if (fPlugin.getStateKey(i) == key)
            {
                const String dkey(key);
                fStateMap[dkey] = newValue;

                if ((fPlugin.getStateHints(i) & kStateIsOnlyForDSP) == 0x0)
                    notifyPropertyListeners('DPFs', kAudioUnitScope_Global, i);

                return true;
            }
        }

        d_stderr("Failed to find plugin state with key \"%s\"", key);
        return false;
    }

    static bool updateStateValueCallback(void* const ptr, const char* const key, const char* const newValue)
    {
        return static_cast<PluginAU*>(ptr)->updateState(key, newValue);
    }
   #endif

    DAF_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PluginAU)
};

// --------------------------------------------------------------------------------------------------------------------

struct AudioComponentPlugInInstance {
    AudioComponentPlugInInterface acpi;
    PluginAU* plugin;

    AudioComponentPlugInInstance() noexcept
        : acpi(),
          plugin(nullptr)
    {
        std::memset(&acpi, 0, sizeof(acpi));
        acpi.Open = Open;
        acpi.Close = Close;
        acpi.Lookup = Lookup;
        acpi.reserved = nullptr;
    }

    ~AudioComponentPlugInInstance()
    {
        delete plugin;
    }

    static OSStatus Open(void* const self, const AudioUnit component)
    {
        d_debug("AudioComponentPlugInInstance::Open(%p)", self);

        static_cast<AudioComponentPlugInInstance*>(self)->plugin = new PluginAU(component);
        return noErr;
    }

    static OSStatus Close(void* const self)
    {
        d_debug("AudioComponentPlugInInstance::Close(%p)", self);

        delete static_cast<AudioComponentPlugInInstance*>(self);
        return noErr;
    }

    static AudioComponentMethod Lookup(const SInt16 selector)
    {
        d_debug("AudioComponentPlugInInstance::Lookup(%3d:%s)", selector, AudioUnitSelector2Str(selector));

        switch (selector)
        {
        case kAudioUnitInitializeSelect:
            return reinterpret_cast<AudioComponentMethod>(Initialize);
        case kAudioUnitUninitializeSelect:
            return reinterpret_cast<AudioComponentMethod>(Uninitialize);
        case kAudioUnitGetPropertyInfoSelect:
            return reinterpret_cast<AudioComponentMethod>(GetPropertyInfo);
        case kAudioUnitGetPropertySelect:
            return reinterpret_cast<AudioComponentMethod>(GetProperty);
        case kAudioUnitSetPropertySelect:
            return reinterpret_cast<AudioComponentMethod>(SetProperty);
        case kAudioUnitAddPropertyListenerSelect:
            return reinterpret_cast<AudioComponentMethod>(AddPropertyListener);
        case kAudioUnitRemovePropertyListenerSelect:
            return reinterpret_cast<AudioComponentMethod>(RemovePropertyListener);
        case kAudioUnitRemovePropertyListenerWithUserDataSelect:
            return reinterpret_cast<AudioComponentMethod>(RemovePropertyListenerWithUserData);
        case kAudioUnitAddRenderNotifySelect:
            return reinterpret_cast<AudioComponentMethod>(AddRenderNotify);
        case kAudioUnitRemoveRenderNotifySelect:
            return reinterpret_cast<AudioComponentMethod>(RemoveRenderNotify);
        case kAudioUnitGetParameterSelect:
            return reinterpret_cast<AudioComponentMethod>(GetParameter);
        case kAudioUnitSetParameterSelect:
            return reinterpret_cast<AudioComponentMethod>(SetParameter);
        case kAudioUnitScheduleParametersSelect:
            return reinterpret_cast<AudioComponentMethod>(ScheduleParameters);
        case kAudioUnitRenderSelect:
            return reinterpret_cast<AudioComponentMethod>(Render);
        /*
        case kAudioUnitComplexRenderSelect:
            return reinterpret_cast<AudioComponentMethod>(ComplexRender);
        */
        case kAudioUnitResetSelect:
            return reinterpret_cast<AudioComponentMethod>(Reset);
        /*
        case kAudioUnitProcessSelect:
            return reinterpret_cast<AudioComponentMethod>(Process);
        case kAudioUnitProcessMultipleSelect:
            return reinterpret_cast<AudioComponentMethod>(ProcessMultiple);
        */
       #if DAF_PLUGIN_WANT_MIDI_INPUT
        case kMusicDeviceMIDIEventSelect:
            return reinterpret_cast<AudioComponentMethod>(MIDIEvent);
        case kMusicDeviceSysExSelect:
            return reinterpret_cast<AudioComponentMethod>(SysEx);
       #else
        case kMusicDeviceMIDIEventSelect:
        case kMusicDeviceSysExSelect:
            return nullptr;
       #endif
        }

        d_stdout("TODO Lookup(%3d:%s)", selector, AudioUnitSelector2Str(selector));
        return nullptr;
    }

    static OSStatus Initialize(AudioComponentPlugInInstance* const self)
    {
        d_debug("AudioComponentPlugInInstance::Initialize(%p)", self);
        return self->plugin->auInitialize();
    }

    static OSStatus Uninitialize(AudioComponentPlugInInstance* const self)
    {
        d_debug("AudioComponentPlugInInstance::Uninitialize(%p)", self);
        return self->plugin->auUninitialize();
    }

    static OSStatus GetPropertyInfo(AudioComponentPlugInInstance* const self,
                                    const AudioUnitPropertyID inProp,
                                    const AudioUnitScope inScope,
                                    const AudioUnitElement inElement,
                                    UInt32* const outDataSize,
                                    Boolean* const outWritable)
    {
        d_debug("AudioComponentPlugInInstance::GetPropertyInfo(%p, %d:%x:%s, %d:%s, %d, ...)",
                self, inProp, inProp, AudioUnitPropertyID2Str(inProp), inScope, AudioUnitScope2Str(inScope), inElement);

        UInt32 dataSize = 0;
        Boolean writable = false;
        const OSStatus res = self->plugin->auGetPropertyInfo(inProp, inScope, inElement, dataSize, writable);

        if (outDataSize != nullptr)
            *outDataSize = dataSize;

        if (outWritable != nullptr)
            *outWritable = writable;

        return res;
    }

    static OSStatus GetProperty(AudioComponentPlugInInstance* const self,
                                const AudioUnitPropertyID inProp,
                                const AudioUnitScope inScope,
                                const AudioUnitElement inElement,
                                void* const outData,
                                UInt32* const ioDataSize)
    {
       #ifdef DEBUG
        switch (inProp) {
        case kAudioUnitProperty_PresentPreset:
            break;
        default:
            d_debug("AudioComponentPlugInInstance::GetProperty(%p, %d:%x:%s, %d:%s, %d, ...)",
                    self, inProp, inProp, AudioUnitPropertyID2Str(inProp), inScope, AudioUnitScope2Str(inScope), inElement);
            break;
        }
       #endif
        DAF_SAFE_ASSERT_RETURN(ioDataSize != nullptr, kAudio_ParamError);

        Boolean writable;
        UInt32 outDataSize = 0;
        OSStatus res;

        if (outData == nullptr)
        {
            res = self->plugin->auGetPropertyInfo(inProp, inScope, inElement, outDataSize, writable);
            *ioDataSize = outDataSize;
            return res;
        }

        const UInt32 inDataSize = *ioDataSize;
        if (inDataSize == 0)
            return kAudio_ParamError;

        res = self->plugin->auGetPropertyInfo(inProp, inScope, inElement, outDataSize, writable);

        if (res != noErr)
            return res;

        void* outBuffer;
        uint8_t* tmpBuffer;
        if (inDataSize < outDataSize)
        {
            tmpBuffer = new uint8_t[outDataSize];
            outBuffer = tmpBuffer;
        }
        else
        {
            tmpBuffer = nullptr;
            outBuffer = outData;
        }

        res = self->plugin->auGetProperty(inProp, inScope, inElement, outBuffer);

        if (res != noErr)
        {
            *ioDataSize = 0;
            return res;
        }

        if (tmpBuffer != nullptr)
        {
            memcpy(outData, tmpBuffer, inDataSize);
            delete[] tmpBuffer;
        }
        else
        {
            *ioDataSize = outDataSize;
        }

        return noErr;
    }

    static OSStatus SetProperty(AudioComponentPlugInInstance* const self,
                                const AudioUnitPropertyID inProp,
                                const AudioUnitScope inScope,
                                const AudioUnitElement inElement,
                                const void* const inData,
                                const UInt32 inDataSize)
    {
        d_debug("AudioComponentPlugInInstance::SetProperty(%p, %d:%x:%s, %d:%s, %d, %p, %u)",
                self, inProp, inProp, AudioUnitPropertyID2Str(inProp), inScope, AudioUnitScope2Str(inScope), inElement, inData, inDataSize);
        return self->plugin->auSetProperty(inProp, inScope, inElement, inData, inDataSize);
    }

    static OSStatus AddPropertyListener(AudioComponentPlugInInstance* const self,
                                        const AudioUnitPropertyID prop,
                                        const AudioUnitPropertyListenerProc proc,
                                        void* const userData)
    {
        d_debug("AudioComponentPlugInInstance::AddPropertyListener(%p, %d:%x:%s, %p, %p)",
                self, prop, prop, AudioUnitPropertyID2Str(prop), proc, userData);
        return self->plugin->auAddPropertyListener(prop, proc, userData);
    }

    static OSStatus RemovePropertyListener(AudioComponentPlugInInstance* const self,
                                           const AudioUnitPropertyID prop,
                                           const AudioUnitPropertyListenerProc proc)
    {
        d_debug("AudioComponentPlugInInstance::RemovePropertyListener(%p, %d:%x:%s, %p)",
                self, prop, prop, AudioUnitPropertyID2Str(prop), proc);
        return self->plugin->auRemovePropertyListener(prop, proc);
    }

    static OSStatus RemovePropertyListenerWithUserData(AudioComponentPlugInInstance* const self,
                                                       const AudioUnitPropertyID prop,
                                                       const AudioUnitPropertyListenerProc proc,
                                                       void* const userData)
    {
        d_debug("AudioComponentPlugInInstance::RemovePropertyListenerWithUserData(%p, %d:%x:%s, %p, %p)",
                self, prop, prop, AudioUnitPropertyID2Str(prop), proc, userData);
        return self->plugin->auRemovePropertyListenerWithUserData(prop, proc, userData);
    }

    static OSStatus AddRenderNotify(AudioComponentPlugInInstance* const self,
                                    const AURenderCallback proc,
                                    void* const userData)
    {
        d_debug("AudioComponentPlugInInstance::AddRenderNotify(%p, %p, %p)", self, proc, userData);
        return self->plugin->auAddRenderNotify(proc, userData);
    }

    static OSStatus RemoveRenderNotify(AudioComponentPlugInInstance* const self,
                                       const AURenderCallback proc,
                                       void* const userData)
    {
        d_debug("AudioComponentPlugInInstance::RemoveRenderNotify(%p, %p, %p)", self, proc, userData);
        return self->plugin->auRemoveRenderNotify(proc, userData);
    }

    static OSStatus GetParameter(AudioComponentPlugInInstance* const self,
                                 const AudioUnitParameterID param,
                                 const AudioUnitScope scope,
                                 const AudioUnitElement elem,
                                 AudioUnitParameterValue* const value)
    {
        d_debug("AudioComponentPlugInInstance::GetParameter(%p, %d, %d:%s, %d, %p)",
                self, param, scope, AudioUnitScope2Str(scope), elem, value);
        return self->plugin->auGetParameter(param, scope, elem, value);
    }

    static OSStatus SetParameter(AudioComponentPlugInInstance* const self,
                                 const AudioUnitParameterID param,
                                 const AudioUnitScope scope,
                                 const AudioUnitElement elem,
                                 const AudioUnitParameterValue value,
                                 const UInt32 bufferOffset)
    {
        d_debug("AudioComponentPlugInInstance::SetParameter(%p, %d %d:%s, %d, %f, %u)",
                self, param, scope, AudioUnitScope2Str(scope), elem, value, bufferOffset);
        return self->plugin->auSetParameter(param, scope, elem, value, bufferOffset);
    }

    static OSStatus ScheduleParameters(AudioComponentPlugInInstance* const self,
                                       const AudioUnitParameterEvent* const events,
                                       const UInt32 numEvents)
    {
        d_debug("AudioComponentPlugInInstance::ScheduleParameters(%p, %p, %u)", self, events, numEvents);
        return self->plugin->auScheduleParameters(events, numEvents);
    }

    static OSStatus Reset(AudioComponentPlugInInstance* const self,
                          const AudioUnitScope scope,
                          const AudioUnitElement elem)
    {
        d_debug("AudioComponentPlugInInstance::Reset(%p, %d:%s, %d)", self, scope, AudioUnitScope2Str(scope), elem);
        return self->plugin->auReset(scope, elem);
    }

    static OSStatus Render(AudioComponentPlugInInstance* const self,
                           AudioUnitRenderActionFlags* ioActionFlags,
                           const AudioTimeStamp* const inTimeStamp,
                           const UInt32 inOutputBusNumber,
                           const UInt32 inNumberFrames,
                           AudioBufferList* const ioData)
    {
        const AudioUnitRenderActionFlags actionFlags = ioActionFlags != nullptr ? *ioActionFlags : 0;

        if ((actionFlags & kAudioUnitRenderAction_DoNotCheckRenderArgs) == 0x0)
        {
            DAF_SAFE_ASSERT_RETURN(inTimeStamp != nullptr, kAudio_ParamError);
            DAF_SAFE_ASSERT_RETURN(ioData != nullptr, kAudio_ParamError);
        }

        return self->plugin->auRender(actionFlags, inTimeStamp, inOutputBusNumber, inNumberFrames, ioData);
    }

   #if DAF_PLUGIN_WANT_MIDI_INPUT
    static OSStatus MIDIEvent(AudioComponentPlugInInstance* const self,
                              const UInt32 inStatus,
                              const UInt32 inData1,
                              const UInt32 inData2,
                              const UInt32 inOffsetSampleFrame)
    {
        return self->plugin->auMIDIEvent(inStatus, inData1, inData2, inOffsetSampleFrame);
    }

    static OSStatus SysEx(AudioComponentPlugInInstance* const self, const UInt8* const inData, const UInt32 inLength)
    {
        return self->plugin->auSysEx(inData, inLength);
    }
   #endif

    DAF_DECLARE_NON_COPYABLE(AudioComponentPlugInInstance)
};

#if 0
static OSStatus FastDispatchGetParameter(void* const self,
                                         const AudioUnitParameterID param,
                                         const AudioUnitScope scope,
                                         const AudioUnitElement elem,
                                         Float32* const value)
{
    d_debug("FastDispatchGetParameter(%p, %d, %d:%s, %d, %p)",
            self, param, scope, AudioUnitScope2Str(scope), elem, value);
    return static_cast<AudioComponentPlugInInstance*>(self)->plugin->auGetParameter(param, scope, elem, value);
}

static OSStatus FastDispatchSetParameter(void* const self,
                                         const AudioUnitParameterID param,
                                         const AudioUnitScope scope,
                                         const AudioUnitElement elem,
                                         const Float32 value,
                                         const UInt32 bufferOffset)
{
    d_debug("FastDispatchSetParameter(%p, %d %d:%s, %d, %f, %u)",
            self, param, scope, AudioUnitScope2Str(scope), elem, value, bufferOffset);
    return static_cast<AudioComponentPlugInInstance*>(self)->plugin->auSetParameter(param, scope, elem, value, bufferOffset);
}

static OSStatus FastDispatchRender(void* const self,
                                   AudioUnitRenderActionFlags* const ioActionFlags,
                                   const AudioTimeStamp* const inTimeStamp,
                                   const UInt32 inBusNumber,
                                   const UInt32 inNumberFrames,
                                   AudioBufferList* const ioData)
{
    DAF_SAFE_ASSERT_RETURN(inTimeStamp != nullptr, kAudio_ParamError);
    DAF_SAFE_ASSERT_RETURN(ioData != nullptr, kAudio_ParamError);

    return static_cast<AudioComponentPlugInInstance*>(self)->plugin->auRender(ioActionFlags, inTimeStamp, inBusNumber, inNumberFrames, *ioData);
}
#endif

// --------------------------------------------------------------------------------------------------------------------

END_NAMESPACE_DAF

DAF_PLUGIN_EXPORT
void* PluginAUFactory(const AudioComponentDescription* const desc)
{
    USE_NAMESPACE_DAF

    DAF_SAFE_ASSERT_UINT2_RETURN(desc->componentType == kType, desc->componentType, kType, nullptr);
    DAF_SAFE_ASSERT_UINT2_RETURN(desc->componentSubType == kSubType, desc->componentSubType, kSubType, nullptr);
    DAF_SAFE_ASSERT_UINT2_RETURN(desc->componentManufacturer == kManufacturer, desc->componentManufacturer, kManufacturer, nullptr);

    if (d_nextBufferSize == 0)
        d_nextBufferSize = 1156;

    if (d_isZero(d_nextSampleRate))
        d_nextSampleRate = 44100.0;

    if (d_nextBundlePath == nullptr)
    {
        static String bundlePath;

        String tmpPath(getBinaryFilename());
        tmpPath.truncate(tmpPath.rfind(DAF_OS_SEP));
        tmpPath.truncate(tmpPath.rfind(DAF_OS_SEP));

        if (tmpPath.endsWith(DAF_OS_SEP_STR "Contents"))
        {
            tmpPath.truncate(tmpPath.rfind(DAF_OS_SEP));
            bundlePath = tmpPath;
        }
        else
        {
            bundlePath = "error";
        }

        d_nextBundlePath = bundlePath.buffer();
    }

    d_nextCanRequestParameterValueChanges = true;

    return new AudioComponentPlugInInstance();
}

// --------------------------------------------------------------------------------------------------------------------
