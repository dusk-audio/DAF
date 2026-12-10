// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#include "AudioBackends.hpp"

#include <pipewire/filter.h>
#include <pipewire/link.h>
#include <pipewire/pipewire.h>
#include <pipewire/extensions/metadata.h>
#include <spa/utils/json.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

// The flag did not yet have a name in the headers for PipeWire 0.3.48.
#ifndef SPA_IO_CLOCK_FLAG_XRUN_RECOVER
# define SPA_IO_CLOCK_FLAG_XRUN_RECOVER (1U << 1)
#endif

START_NAMESPACE_DAF
namespace Audio {
namespace detail {
namespace {

constexpr uint32_t quantumLimit = 8192;
constexpr uint32_t channelLimit = 256;
constexpr int64_t timeoutNs = 2 * 1000 * 1000 * 1000LL;
constexpr uint32_t invalidId = SPA_ID_INVALID;
static_assert(quantumLimit * 2 <= UINT16_MAX, "PipeWire cycle frame counts must fit in the format snapshot");

struct CycleFormat {
    explicit CycleFormat(uint64_t packed) noexcept
        : rate(static_cast<uint32_t>(packed >> 32)),
          frames(static_cast<uint16_t>(packed >> 16)),
          delay(static_cast<int32_t>(static_cast<uint16_t>(packed)) - static_cast<int32_t>(quantumLimit)) {}

    static uint64_t pack(uint32_t rate, uint32_t frames, int32_t delay) noexcept
    {
        return (static_cast<uint64_t>(rate) << 32) | (static_cast<uint64_t>(frames) << 16) |
               static_cast<uint32_t>(delay + static_cast<int32_t>(quantumLimit));
    }

    uint32_t rate;
    uint32_t frames;
    int32_t delay;
};

const char* property(const spa_dict* const props, const char* const key)
{
    const char* const value = props ? spa_dict_lookup(props, key) : nullptr;
    return value ? value : "";
}

uint32_t number(const char* const value, const uint32_t fallback)
{
    char* end = nullptr;
    const unsigned long parsed = std::strtoul(value, &end, 10);
    return end != value && !*end && parsed < invalidId ? static_cast<uint32_t>(parsed) : fallback;
}

struct Port {
    uint32_t node;
    uint32_t id;
    uint32_t order;
    bool output;
    std::string name;
    uint64_t registration;
};

struct Node {
    uint32_t id;
    std::string name;
    std::string label;
    bool input;
    bool output;
};

class LoopLock {
public:
    explicit LoopLock(pw_thread_loop* const loop) : fLoop(loop) { pw_thread_loop_lock(fLoop); }
    ~LoopLock() { pw_thread_loop_unlock(fLoop); }

private:
    pw_thread_loop* const fLoop;
};

class Graph {
public:
    ~Graph()
    {
        if (fStarted)
            pw_thread_loop_stop(loop);
        for (Metadata* const metadata : {&fDefaults, &fSettings})
            if (metadata->proxy)
            {
                spa_hook_remove(&metadata->hook);
                pw_proxy_destroy(reinterpret_cast<pw_proxy*>(metadata->proxy));
            }
        if (fRegistry)
        {
            spa_hook_remove(&fRegistryHook);
            pw_proxy_destroy(reinterpret_cast<pw_proxy*>(fRegistry));
        }
        if (core)
        {
            spa_hook_remove(&fCoreHook);
            pw_core_disconnect(core);
        }
        if (fContext)
            pw_context_destroy(fContext);
        if (loop)
            pw_thread_loop_destroy(loop);
    }

    bool connect(std::string& error)
    {
        static std::once_flag initialized;
        std::call_once(initialized, [] { pw_init(nullptr, nullptr); });
        loop = pw_thread_loop_new("daf-audio", nullptr);
        if (!loop)
            return fail(error, "cannot allocate the main loop");
        fContext = pw_context_new(pw_thread_loop_get_loop(loop), nullptr, 0);
        if (!fContext)
            return fail(error, "cannot create a context");
        core = pw_context_connect(fContext, nullptr, 0);
        if (!core)
            return fail(error, "cannot connect to the server");
        static const pw_core_events coreEvents = [] {
            pw_core_events events{};
            events.version = PW_VERSION_CORE_EVENTS;
            events.done = coreDone;
            events.error = coreError;
            return events;
        }();
        pw_core_add_listener(core, &fCoreHook, &coreEvents, this);
        fRegistry = pw_core_get_registry(core, PW_VERSION_REGISTRY, 0);
        if (!fRegistry)
            return fail(error, "cannot get the registry");
        static const pw_registry_events registryEvents = [] {
            pw_registry_events events{};
            events.version = PW_VERSION_REGISTRY_EVENTS;
            events.global = registryAdd;
            events.global_remove = registryRemove;
            return events;
        }();
        pw_registry_add_listener(fRegistry, &fRegistryHook, &registryEvents, this);
        if (pw_thread_loop_start(loop) < 0)
            return fail(error, "cannot start the main loop");
        fStarted = true;
        return true;
    }

    bool sync(std::string& error)
    {
        const int sequence = pw_core_sync(core, PW_ID_CORE, 0);
        if (sequence < 0)
            return fail(error, "cannot synchronize the graph");
        return wait([&] { return sequence == fLastDone; }, "graph synchronization timed out", error);
    }

    template<class Ready>
    bool wait(Ready ready, const char* const timeout, std::string& error)
    {
        timespec deadline{};
        if (pw_thread_loop_get_time(loop, &deadline, timeoutNs) < 0)
            return fail(error, "cannot read the main loop clock");
        while (fError.empty() && !ready())
            if (pw_thread_loop_timed_wait_full(loop, &deadline) < 0)
                return fail(error, timeout);
        return fError.empty() || fail(error, fError.c_str());
    }

    std::vector<Port> ports(const uint32_t node, const bool output) const
    {
        std::vector<Port> result;
        for (const Port& port : fPorts)
            if (port.node == node && port.output == output)
                result.push_back(port);
        std::sort(result.begin(), result.end(), [](const Port& a, const Port& b) {
            return a.order == b.order ? a.id < b.id : a.order < b.order;
        });
        return result;
    }

    bool hasPort(const Port& saved) const
    {
        // PipeWire can reuse a global ID after removing its port.
        return std::any_of(fPorts.begin(), fPorts.end(), [&](const Port& port) {
            return port.registration == saved.registration;
        });
    }

    uint32_t findNode(const std::string& requested, const bool input) const
    {
        const std::string& systemDefault = input ? fDefaultSource : fDefaultSink;
        uint32_t fallback = invalidId;
        std::string fallbackName;
        for (const Node& node : fNodes)
        {
            if (!(input ? node.input : node.output) || ports(node.id, input).empty())
                continue;
            if (node.name == (requested.empty() ? systemDefault : requested))
                return node.id;
            if (requested.empty() && (fallback == invalidId || node.name < fallbackName))
            {
                fallback = node.id;
                fallbackName = node.name;
            }
        }
        return fallback;
    }

    std::vector<DeviceInfo> devices() const
    {
        const uint32_t defaultInput = findNode({}, true);
        const uint32_t defaultOutput = findNode({}, false);
        std::vector<DeviceInfo> result;
        for (const Node& node : fNodes)
        {
            DeviceInfo info;
            info.id = node.name;
            info.name = node.label;
            if (node.input)
                for (const Port& port : ports(node.id, true))
                    info.inputChannels.push_back(port.name);
            if (node.output)
                for (const Port& port : ports(node.id, false))
                    info.outputChannels.push_back(port.name);
            if (info.inputChannels.empty() && info.outputChannels.empty())
                continue;
            info.sampleRates = fRates;
            info.defaultSampleRate = fRate;
            if (std::find(info.sampleRates.begin(), info.sampleRates.end(), fRate) == info.sampleRates.end())
                info.sampleRates.push_back(fRate);
            std::sort(info.sampleRates.begin(), info.sampleRates.end());
            info.minBufferSize = fMinQuantum;
            info.maxBufferSize = fMaxQuantum;
            info.preferredBufferSize = std::min(fMaxQuantum, std::max(fMinQuantum, fQuantum));
            for (uint32_t frames = 1; frames <= fMaxQuantum; frames *= 2)
                if (frames >= fMinQuantum)
                    info.bufferSizes.push_back(frames);
            if (std::find(info.bufferSizes.begin(), info.bufferSizes.end(), info.preferredBufferSize) ==
                info.bufferSizes.end())
            {
                info.bufferSizes.push_back(info.preferredBufferSize);
                std::sort(info.bufferSizes.begin(), info.bufferSizes.end());
            }
            info.defaultInput = node.id == defaultInput;
            info.defaultOutput = node.id == defaultOutput;
            result.push_back(std::move(info));
        }
        std::sort(result.begin(), result.end(), [](const DeviceInfo& a, const DeviceInfo& b) {
            return a.id < b.id;
        });
        return result;
    }

    static bool fail(std::string& error, const char* const message)
    {
        error = std::string("PipeWire: ") + message;
        return false;
    }

    pw_thread_loop* loop = nullptr;
    pw_core* core = nullptr;
    std::atomic<bool> failed{false};

private:
    struct Metadata {
        pw_metadata* proxy = nullptr;
        spa_hook hook{};
    };

    static std::string defaultName(const char* const json)
    {
        spa_json input, object;
        spa_json_init(&input, json, std::strlen(json));
        if (spa_json_enter_object(&input, &object) <= 0)
            return {};
        char key[64];
        std::vector<char> value(std::strlen(json) + 1);
        while (spa_json_get_string(&object, key, sizeof(key)) > 0 &&
               spa_json_get_string(&object, value.data(), static_cast<int>(value.size())) > 0)
            if (std::strcmp(key, "name") == 0)
                return value.data();
        return {};
    }

    static int metadataProperty(void* const data, uint32_t subject, const char* key, const char*, const char* value)
    {
        if (subject != PW_ID_CORE || !key)
            return 0;
        Graph& graph = *static_cast<Graph*>(data);
        if (std::strcmp(key, "default.audio.sink") == 0)
            graph.fDefaultSink = value ? defaultName(value) : std::string{};
        else if (std::strcmp(key, "default.audio.source") == 0)
            graph.fDefaultSource = value ? defaultName(value) : std::string{};
        else if (value && std::strcmp(key, "clock.rate") == 0)
            graph.fRate = std::max(1U, number(value, graph.fRate));
        else if (value && std::strcmp(key, "clock.quantum") == 0)
            graph.fQuantum = std::max(1U, number(value, graph.fQuantum));
        else if (value && std::strcmp(key, "clock.min-quantum") == 0)
            graph.fMinQuantum = std::min(quantumLimit, std::max(1U, number(value, graph.fMinQuantum)));
        else if (value && std::strcmp(key, "clock.max-quantum") == 0)
            graph.fMaxQuantum = std::min(quantumLimit, std::max(1U, number(value, graph.fMaxQuantum)));
        else if (value && std::strcmp(key, "clock.allowed-rates") == 0)
        {
            spa_json input, array;
            spa_json_init(&input, value, std::strlen(value));
            if (spa_json_enter_array(&input, &array) > 0)
            {
                graph.fRates.clear();
                int rate;
                while (spa_json_get_int(&array, &rate) > 0)
                    if (rate > 0)
                        graph.fRates.push_back(rate);
            }
        }
        return 0;
    }

    void addMetadata(uint32_t id, uint32_t version, Metadata& metadata)
    {
        if (metadata.proxy)
            return;
        metadata.proxy = static_cast<pw_metadata*>(pw_registry_bind(fRegistry, id, PW_TYPE_INTERFACE_Metadata,
                                                                      std::min<uint32_t>(version, PW_VERSION_METADATA), 0));
        if (!metadata.proxy)
            return;
        static const pw_metadata_events events = [] {
            pw_metadata_events result{};
            result.version = PW_VERSION_METADATA_EVENTS;
            result.property = metadataProperty;
            return result;
        }();
        pw_metadata_add_listener(metadata.proxy, &metadata.hook, &events, this);
    }

    static void registryAdd(void* const data, uint32_t id, uint32_t, const char* type,
                            uint32_t version, const spa_dict* props)
    {
        Graph& graph = *static_cast<Graph*>(data);
        if (std::strcmp(type, PW_TYPE_INTERFACE_Node) == 0)
        {
            const char* const media = property(props, PW_KEY_MEDIA_CLASS);
            const bool duplex = std::strcmp(media, "Audio/Duplex") == 0;
            const bool in = duplex || std::strcmp(media, "Audio/Source") == 0 ||
                            std::strcmp(media, "Audio/Source/Virtual") == 0;
            const bool out = duplex || std::strcmp(media, "Audio/Sink") == 0;
            const char* const name = property(props, PW_KEY_NODE_NAME);
            const char* const label = property(props, PW_KEY_NODE_DESCRIPTION);
            if (*name && (in || out))
                graph.fNodes.push_back({id, name, *label ? label : name, in, out});
        }
        else if (std::strcmp(type, PW_TYPE_INTERFACE_Port) == 0)
        {
            const char* const direction = property(props, PW_KEY_PORT_DIRECTION);
            const uint32_t node = number(property(props, PW_KEY_NODE_ID), invalidId);
            const char* const format = property(props, PW_KEY_FORMAT_DSP);
            const char* const channel = property(props, PW_KEY_AUDIO_CHANNEL);
            const bool output = std::strcmp(direction, "out") == 0;
            if (node != invalidId && (output || std::strcmp(direction, "in") == 0) &&
                (*channel || std::strcmp(format, "32 bit float mono audio") == 0))
            {
                const char* const name = property(props, PW_KEY_PORT_NAME);
                const uint32_t order = number(property(props, PW_KEY_PORT_ID), id);
                graph.fPorts.push_back({node, id, order, output, *name ? name : channel, ++graph.fPortRegistration});
            }
        }
        else if (std::strcmp(type, PW_TYPE_INTERFACE_Metadata) == 0)
        {
            const char* const name = property(props, PW_KEY_METADATA_NAME);
            if (std::strcmp(name, "default") == 0)
                graph.addMetadata(id, version, graph.fDefaults);
            else if (std::strcmp(name, "settings") == 0)
                graph.addMetadata(id, version, graph.fSettings);
        }
    }

    static void registryRemove(void* const data, const uint32_t id)
    {
        Graph& graph = *static_cast<Graph*>(data);
        auto& nodes = graph.fNodes;
        auto& ports = graph.fPorts;
        nodes.erase(std::remove_if(nodes.begin(), nodes.end(), [&](const Node& node) {
            return node.id == id;
        }), nodes.end());
        ports.erase(std::remove_if(ports.begin(), ports.end(), [&](const Port& port) {
            return port.id == id || port.node == id;
        }), ports.end());
    }

    static void coreDone(void* const data, const uint32_t id, const int sequence)
    {
        Graph& graph = *static_cast<Graph*>(data);
        if (id == PW_ID_CORE)
        {
            graph.fLastDone = sequence;
            pw_thread_loop_signal(graph.loop, false);
        }
    }

    static void coreError(void* const data, uint32_t, int, int, const char* message)
    {
        Graph& graph = *static_cast<Graph*>(data);
        graph.fError = message ? message : "graph error";
        graph.failed.store(true, std::memory_order_release);
        pw_thread_loop_signal(graph.loop, false);
    }

    bool fStarted = false;
    int fLastDone = -1;
    std::string fError;
    pw_context* fContext = nullptr;
    pw_registry* fRegistry = nullptr;
    spa_hook fCoreHook{}, fRegistryHook{};
    Metadata fDefaults, fSettings;
    std::string fDefaultSource, fDefaultSink;
    std::vector<Port> fPorts;
    uint64_t fPortRegistration = 0;
    std::vector<Node> fNodes;
    std::vector<double> fRates;
    uint32_t fRate = 48000;
    uint32_t fQuantum = 1024;
    uint32_t fMinQuantum = 32;
    uint32_t fMaxQuantum = quantumLimit;
};

class PipeWireStream final : public Stream {
public:
    explicit PipeWireStream(const Callback callback) : fCallback(callback) {}

    ~PipeWireStream() override
    {
        stop();
        fRunning.fetch_or(closing, std::memory_order_acq_rel);
        waitForCycle();
        if (fFilter)
        {
            const LoopLock lock(fGraph.loop);
            spa_hook_remove(&fFilterHook);
            pw_filter_destroy(fFilter);
        }
    }

    bool initialize(const StreamConfig& config, std::string& error)
    {
        if (config.mode != Mode::Shared)
            return Graph::fail(error, "exclusive streams are unavailable");
        if (config.inputChannels > channelLimit || config.outputChannels > channelLimit ||
            config.bufferSize > quantumLimit || config.sampleRate > 768000 ||
            config.sampleRate != std::floor(config.sampleRate))
            return Graph::fail(error, "stream configuration is out of range");
        if (!fGraph.connect(error))
            return false;

        fInputCount = config.inputChannels;
        fOutputCount = config.outputChannels;
        fRequestedRate = static_cast<uint32_t>(config.sampleRate);
        fRequestedFrames = config.bufferSize;
        fInput.resize(fInputCount);
        fOutput.resize(fOutputCount);
        fInputBuffers.resize(fInputCount);
        fOutputBuffers.resize(fOutputCount);
        fSilence.resize(quantumLimit);
        fDiscard.resize(static_cast<std::size_t>(quantumLimit) * fOutputCount);
        {
            const LoopLock lock(fGraph.loop);
            if (!fGraph.sync(error) || !fGraph.sync(error))
                return false;

            const uint32_t source = fInputCount ? fGraph.findNode(config.inputDevice, true) : invalidId;
            const uint32_t sink = fOutputCount ? fGraph.findNode(config.outputDevice, false) : invalidId;
            const auto capture = fGraph.ports(source, true);
            const auto playback = fGraph.ports(sink, false);
            if (capture.size() < fInputCount || playback.size() < fOutputCount)
                return Graph::fail(error, "selected device lacks the requested channels");
            if (!createFilter(error) || !fGraph.sync(error))
                return false;

            const uint32_t node = pw_filter_get_node_id(fFilter);
            const auto filterIn = fGraph.ports(node, false);
            const auto filterOut = fGraph.ports(node, true);
            if (filterIn.size() != fInputCount || filterOut.size() != fOutputCount)
                return Graph::fail(error, "filter ports were not registered");
            for (std::size_t i = 0; i < filterOut.size(); ++i)
                fRoutes.emplace_back(filterOut[i], playback[i]);
            for (std::size_t i = 0; i < filterIn.size(); ++i)
                fRoutes.emplace_back(capture[i], filterIn[i]);
            if (!activate(error))
                return false;
        }
        if (!waitForFormat(0, error))
            return false;
        stop();
        if (needsRestart())
            return Graph::fail(error, "cannot deactivate the filter after negotiation");
        error.clear();
        return true;
    }

    bool start(std::string& error) override
    {
        const uint64_t before = fCycles.load(std::memory_order_acquire);
        {
            const LoopLock lock(fGraph.loop);
            if (terminal())
                return Graph::fail(error, "audio filter is unavailable and must be reopened");
            if (fRunning.load(std::memory_order_acquire) & enabled)
            {
                if (!checkRoutes(error))
                    return false;
                error.clear();
                return true;
            }
            if (!activate(error))
            {
                deactivate();
                return false;
            }
        }
        if (!waitForFormat(before, error))
        {
            stop();
            return false;
        }
        fPosition = 0;
        fRunning.fetch_or(enabled, std::memory_order_release);
        error.clear();
        return true;
    }

    void stop() noexcept override
    {
        fRunning.fetch_and(~enabled, std::memory_order_acq_rel);
        if (fFilter)
        {
            const LoopLock lock(fGraph.loop);
            deactivate();
        }
        waitForCycle();
    }

    StreamInfo info() const noexcept override
    {
        StreamInfo result;
        result.inputChannels = fInputCount;
        result.outputChannels = fOutputCount;
        const CycleFormat format(fFormat.load(std::memory_order_acquire));
        result.sampleRate = format.rate;
        result.bufferSize = format.frames;
        if (format.rate != 0)
        {
            // The two latency counts share the same signed graph delay.
            result.inputLatency = fInputCount
                ? (format.frames + std::max(0, format.delay)) / result.sampleRate : 0.0;
            result.outputLatency = fOutputCount
                ? (format.frames + std::max(0, -format.delay)) / result.sampleRate : 0.0;
        }
        return result;
    }

    uint64_t xruns() const noexcept override { return fXruns.load(std::memory_order_relaxed); }
    bool needsRestart() const noexcept override
    {
        return fNeedsRestart.load(std::memory_order_acquire) || fGraph.failed.load(std::memory_order_acquire);
    }

private:
    static constexpr unsigned enabled = 1;
    static constexpr unsigned processing = 2;
    static constexpr unsigned closing = 4;

    void waitForCycle() const noexcept
    {
        while (fRunning.load(std::memory_order_acquire) & processing)
            std::this_thread::yield();
    }

    bool terminal() const noexcept
    {
        return needsRestart() || fState == PW_FILTER_STATE_ERROR || fState == PW_FILTER_STATE_UNCONNECTED;
    }

    bool setActiveProperties(const bool active)
    {
        const std::string rate = std::to_string(active ? fRequestedRate : 0);
        const std::string frames = std::to_string(active ? fRequestedFrames : 0);
        const spa_dict_item items[] = {{PW_KEY_NODE_WANT_DRIVER, active ? "true" : "false"},
                                       {PW_KEY_NODE_FORCE_RATE, rate.c_str()},
                                       {PW_KEY_NODE_FORCE_QUANTUM, frames.c_str()}};
        const spa_dict properties = SPA_DICT_INIT(items, fRequestedRate || fRequestedFrames ? 3U : 1U);
        return pw_filter_update_properties(fFilter, nullptr, &properties) >= 0;
    }

    bool checkRoutes(std::string& error)
    {
        for (const auto& route : fRoutes)
            if (!fGraph.hasPort(route.first) || !fGraph.hasPort(route.second))
            {
                fNeedsRestart.store(true, std::memory_order_release);
                return Graph::fail(error, "selected audio ports changed and the stream must be reopened");
            }
        return true;
    }

    bool activate(std::string& error)
    {
        if (!checkRoutes(error))
            return false;
        fActiveGraph = true;
        if (!setActiveProperties(true) || pw_filter_set_active(fFilter, true) < 0)
            return Graph::fail(error, "cannot activate the filter");
        for (const auto& route : fRoutes)
            if (!link(route.first, route.second))
                return Graph::fail(error, "cannot link the requested audio port");
        if (!fGraph.sync(error) ||
            !fGraph.wait([&] { return fState == PW_FILTER_STATE_STREAMING || terminal(); },
                         "filter did not start", error))
            return false;
        if (!checkRoutes(error))
            return false;
        return !terminal() || Graph::fail(error, "filter failed to start");
    }

    void deactivate()
    {
        if (!fActiveGraph)
            return;
        fActiveGraph = false;
        const bool propertiesCleared = setActiveProperties(false);
        // PipeWire 0.3.48's set_active() is a no-op. Removing the links
        // stops scheduling on that release and leaves the filter reusable.
        pw_filter_set_active(fFilter, false);
        for (pw_proxy* const proxy : fLinks)
            pw_proxy_destroy(proxy);
        fLinks.clear();
        std::string error;
        if (!fGraph.sync(error) ||
            !fGraph.wait([&] { return fState != PW_FILTER_STATE_STREAMING; },
                         "filter did not stop", error) || !propertiesCleared)
            fNeedsRestart.store(true, std::memory_order_release);
    }

    bool waitForFormat(const uint64_t before, std::string& error)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        do
        {
            if (needsRestart())
                return Graph::fail(error, "audio filter is unavailable and must be reopened");
            if (fCycles.load(std::memory_order_acquire) != before)
            {
                const CycleFormat format(fFormat.load(std::memory_order_acquire));
                if (format.rate && format.frames && (!fRequestedRate || format.rate == fRequestedRate) &&
                    (!fRequestedFrames || format.frames == fRequestedFrames))
                    return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        } while (std::chrono::steady_clock::now() < deadline);
        return Graph::fail(error, "graph did not adopt the requested rate and buffer size");
    }

    bool createFilter(std::string& error)
    {
        pw_properties* const props = pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio",
                                                        PW_KEY_MEDIA_ROLE, "Production",
                                                        PW_KEY_NODE_NAME, "DAF Audio",
                                                        PW_KEY_NODE_AUTOCONNECT, "false", nullptr);
        if (!props)
            return Graph::fail(error, "cannot allocate filter properties");
        fFilter = pw_filter_new(fGraph.core, "DAF Audio", props);
        if (!fFilter)
            return Graph::fail(error, "cannot create the audio filter");

        static const pw_filter_events events = [] {
            pw_filter_events result{};
            result.version = PW_VERSION_FILTER_EVENTS;
            result.state_changed = filterStateChanged;
            result.process = process;
            return result;
        }();
        pw_filter_add_listener(fFilter, &fFilterHook, &events, this);
        for (uint32_t i = 0; i < fInputCount; ++i)
            if (!addPort(fInputPorts, PW_DIRECTION_INPUT, "capture_", i))
                return Graph::fail(error, "cannot add capture port");
        for (uint32_t i = 0; i < fOutputCount; ++i)
            if (!addPort(fOutputPorts, PW_DIRECTION_OUTPUT, "playback_", i))
                return Graph::fail(error, "cannot add playback port");

        if (pw_filter_connect(fFilter, PW_FILTER_FLAG_RT_PROCESS, nullptr, 0) < 0)
            return Graph::fail(error, "cannot connect the audio filter");
        return fGraph.wait([&] { return fState == PW_FILTER_STATE_PAUSED || fState == PW_FILTER_STATE_STREAMING ||
                                       fState == PW_FILTER_STATE_ERROR; }, "filter registration timed out", error) &&
               (fState != PW_FILTER_STATE_ERROR || Graph::fail(error, "audio filter registration failed"));
    }

    bool addPort(std::vector<void*>& ports, pw_direction direction, const char* prefix, const uint32_t index)
    {
        const std::string name = prefix + std::to_string(index + 1);
        pw_properties* const props = pw_properties_new(PW_KEY_FORMAT_DSP, "32 bit float mono audio",
                                                        PW_KEY_PORT_NAME, name.c_str(), nullptr);
        if (!props)
            return false;
        void* const port = pw_filter_add_port(fFilter, direction, PW_FILTER_PORT_FLAG_MAP_BUFFERS,
                                             0, props, nullptr, 0);
        if (!port)
            return false;
        ports.push_back(port);
        return true;
    }

    bool link(const Port& from, const Port& to)
    {
        pw_properties* const props = pw_properties_new(nullptr, nullptr);
        if (!props)
            return false;
        pw_properties_setf(props, PW_KEY_LINK_OUTPUT_NODE, "%u", from.node);
        pw_properties_setf(props, PW_KEY_LINK_OUTPUT_PORT, "%u", from.id);
        pw_properties_setf(props, PW_KEY_LINK_INPUT_NODE, "%u", to.node);
        pw_properties_setf(props, PW_KEY_LINK_INPUT_PORT, "%u", to.id);
        pw_proxy* const proxy = static_cast<pw_proxy*>(pw_core_create_object(
            fGraph.core, "link-factory", PW_TYPE_INTERFACE_Link, PW_VERSION_LINK, &props->dict, 0));
        pw_properties_free(props);
        if (!proxy)
            return false;
        fLinks.push_back(proxy);
        return true;
    }

    static void filterStateChanged(void* const data, pw_filter_state, pw_filter_state state, const char*)
    {
        auto& stream = *static_cast<PipeWireStream*>(data);
        stream.fState = state;
        if (state == PW_FILTER_STATE_ERROR ||
            (state == PW_FILTER_STATE_UNCONNECTED && !stream.fRoutes.empty()))
            stream.fNeedsRestart.store(true, std::memory_order_release);
        pw_thread_loop_signal(stream.fGraph.loop, false);
    }

    static void process(void* const data, spa_io_position* const position)
    {
        if (position)
            static_cast<PipeWireStream*>(data)->cycle(position->clock);
    }

    static spa_data* bufferData(pw_buffer* const buffer) noexcept
    {
        return buffer && buffer->buffer && buffer->buffer->n_datas && buffer->buffer->datas
             ? &buffer->buffer->datas[0] : nullptr;
    }

    static float* outputBuffer(pw_buffer* const buffer, const uint32_t frames) noexcept
    {
        spa_data* const data = bufferData(buffer);
        if (!data || !data->chunk)
            return nullptr;
        const uint32_t count = data->data ? std::min<uint32_t>(frames, data->maxsize / sizeof(float)) : 0;
        data->chunk->offset = 0;
        data->chunk->size = count * sizeof(float);
        data->chunk->stride = sizeof(float);
        data->chunk->flags = 0;
        float* const samples = static_cast<float*>(data->data);
        if (count)
            std::fill_n(samples, count, 0.0f);
        return count == frames ? samples : nullptr;
    }

    static const float* inputBuffer(pw_buffer* const buffer, const uint32_t frames) noexcept
    {
        const spa_data* const data = bufferData(buffer);
        if (!data || !data->data || !data->chunk)
            return nullptr;
        const uint32_t offset = data->chunk->offset;
        if (offset > data->maxsize || frames > (data->maxsize - offset) / sizeof(float) ||
            frames > data->chunk->size / sizeof(float))
            return nullptr;
        return reinterpret_cast<const float*>(static_cast<const uint8_t*>(data->data) + offset);
    }

    void cycle(const spa_io_clock& clock) noexcept
    {
        if (!clock.duration)
            return;
        const unsigned state = fRunning.fetch_or(processing, std::memory_order_acq_rel);
        if (state & closing)
        {
            fRunning.fetch_and(~processing, std::memory_order_release);
            return;
        }
        const bool recovering = (clock.flags & SPA_IO_CLOCK_FLAG_XRUN_RECOVER) != 0;
        if (recovering && !fRecovering)
            fXruns.fetch_add(1, std::memory_order_relaxed);
        fRecovering = recovering;
        const uint32_t frames = static_cast<uint32_t>(std::min<uint64_t>(clock.duration, UINT32_MAX));
        const bool usable = clock.duration <= quantumLimit;
        if (!usable && (state & enabled))
            fNeedsRestart.store(true, std::memory_order_release);
        bool missingBuffers = false;

        for (std::size_t i = 0; i < fOutputPorts.size(); ++i)
        {
            fOutputBuffers[i] = pw_filter_dequeue_buffer(fOutputPorts[i]);
            float* const buffer = outputBuffer(fOutputBuffers[i], frames);
            missingBuffers |= !buffer;
            if (usable)
                fOutput[i] = buffer ? buffer : fDiscard.data() + i * quantumLimit;
        }
        for (std::size_t i = 0; i < fInputPorts.size(); ++i)
        {
            fInputBuffers[i] = pw_filter_dequeue_buffer(fInputPorts[i]);
            const float* const buffer = inputBuffer(fInputBuffers[i], frames);
            missingBuffers |= !buffer;
            fInput[i] = buffer ? buffer : fSilence.data();
        }

        if ((missingBuffers || !usable) && !recovering && (state & enabled))
            fXruns.fetch_add(1, std::memory_order_relaxed);
        if (usable)
        {
            const uint32_t rate = clock.rate.num ? clock.rate.denom / clock.rate.num : 0;
            const auto delay = std::max<int64_t>(-static_cast<int64_t>(quantumLimit),
                                                std::min<int64_t>(clock.delay, quantumLimit));
            fFormat.store(CycleFormat::pack(rate, frames, static_cast<int32_t>(delay)), std::memory_order_release);
            fCycles.fetch_add(1, std::memory_order_release);

            if ((state & enabled) && !fNeedsRestart.load(std::memory_order_relaxed))
            {
                const CallbackTime time{clock.nsec, fPosition};
                fCallback.process(fCallback.userData, fInput.empty() ? nullptr : fInput.data(),
                                  fOutput.empty() ? nullptr : fOutput.data(), frames, time);
                fPosition += frames;
            }
        }

        for (std::size_t i = 0; i < fInputBuffers.size(); ++i)
            if (fInputBuffers[i])
                pw_filter_queue_buffer(fInputPorts[i], fInputBuffers[i]);
        for (std::size_t i = 0; i < fOutputBuffers.size(); ++i)
            if (fOutputBuffers[i])
                pw_filter_queue_buffer(fOutputPorts[i], fOutputBuffers[i]);
        fRunning.fetch_and(~processing, std::memory_order_release);
    }

    Graph fGraph;
    const Callback fCallback;
    pw_filter* fFilter = nullptr;
    pw_filter_state fState = PW_FILTER_STATE_UNCONNECTED;
    spa_hook fFilterHook{};
    std::vector<std::pair<Port, Port>> fRoutes;
    std::vector<pw_proxy*> fLinks;
    std::vector<void*> fInputPorts, fOutputPorts;
    std::vector<pw_buffer*> fInputBuffers, fOutputBuffers;
    std::vector<const float*> fInput;
    std::vector<float*> fOutput;
    std::vector<float> fSilence, fDiscard;
    uint32_t fInputCount = 0, fOutputCount = 0;
    uint32_t fRequestedRate = 0, fRequestedFrames = 0;
    std::atomic<unsigned> fRunning{0};
    std::atomic<uint64_t> fFormat{0};
    std::atomic<uint64_t> fXruns{0};
    std::atomic<uint64_t> fCycles{0};
    std::atomic<bool> fNeedsRestart{false};
    uint64_t fPosition = 0;
    bool fActiveGraph = false;
    bool fRecovering = false;
};

class PipeWireDeviceType final : public DeviceType {
public:
    std::vector<DeviceInfo> devices(Mode mode, std::string& error) override
    {
        if (mode == Mode::Exclusive)
        {
            Graph::fail(error, "exclusive streams are unavailable");
            return {};
        }
        Graph graph;
        if (!graph.connect(error))
            return {};
        const LoopLock lock(graph.loop);
        if (!graph.sync(error) || !graph.sync(error))
            return {};
        error.clear();
        return graph.devices();
    }

    bool pollDeviceChanges(std::string& error) override
    {
        auto current = devices(Mode::Shared, error);
        if (!error.empty())
            return false;
        const bool changed = fHaveSnapshot && (current.size() != fSnapshot.size() ||
            !std::equal(current.begin(), current.end(), fSnapshot.begin(), [](const DeviceInfo& a, const DeviceInfo& b) {
                return a.id == b.id && a.name == b.name && a.defaultInput == b.defaultInput &&
                       a.defaultOutput == b.defaultOutput && a.inputChannels == b.inputChannels &&
                       a.outputChannels == b.outputChannels;
            }));
        fSnapshot.swap(current);
        fHaveSnapshot = true;
        return changed;
    }

protected:
    std::unique_ptr<Stream> openStream(const StreamConfig& config, const Callback callback,
                                       std::string& error) override
    {
        std::unique_ptr<PipeWireStream> stream(new PipeWireStream(callback));
        if (!stream->initialize(config, error))
            return nullptr;
        return std::unique_ptr<Stream>(stream.release());
    }

private:
    bool fHaveSnapshot = false;
    std::vector<DeviceInfo> fSnapshot;
};

} // namespace

std::unique_ptr<DeviceType> createPipeWire(std::string& error)
{
    error.clear();
    return std::unique_ptr<DeviceType>(new PipeWireDeviceType);
}

} // namespace detail
} // namespace Audio
END_NAMESPACE_DAF
