// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

// The WinMM backend with ports that exist. Windows MIDI Services, a part of Windows 11, makes a pair of loopback
// endpoints for as long as this test runs, each of them an input and an output. What one is sent, the other receives.
// Without the service, the test is skipped.

#include "../midi/MidiDevice.hpp"

#include <windows.h>
#include <objbase.h>

#include <algorithm>
#include <chrono>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>

namespace {

using namespace DAF_NAMESPACE::Midi;

void require(const bool condition, const std::string& message)
{
    if (! condition)
        throw std::runtime_error(message);
}

template<class Predicate>
bool waitFor(Predicate ready, const int seconds = 10)
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    do
    {
        if (ready())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < until);
    return false;
}

// From WindowsMidiServices.idl in https://github.com/microsoft/MIDI
struct IMidiTransport : IUnknown
{
    virtual HRESULT STDMETHODCALLTYPE Activate(REFIID iid, void** object) = 0;
};

struct IMidiTransportConfigurationManager : IUnknown
{
    virtual HRESULT STDMETHODCALLTYPE Initialize(GUID transport, IUnknown* deviceManager, IUnknown* serviceManager) = 0;
    virtual HRESULT STDMETHODCALLTYPE UpdateConfiguration(LPCWSTR json, LPWSTR* response) = 0;
    virtual HRESULT STDMETHODCALLTYPE Shutdown() = 0;
};

const CLSID kMidiSrvTransport = { 0x2ba15e4e, 0x5417, 0x4a66, { 0x85, 0xb8, 0x2b, 0x22, 0x60, 0xef, 0xbc, 0x84 } };
const IID kIMidiTransport = { 0xea264200, 0x3328, 0x49e5, { 0x88, 0x15, 0x73, 0x64, 0x9a, 0x87, 0x48, 0xbe } };
const IID kIMidiTransportConfigurationManager =
    { 0xf19dd642, 0x1809, 0x4497, { 0x9e, 0xee, 0xf2, 0x30, 0xb1, 0x1b, 0xd6, 0xfb } };
const GUID kLoopbackTransport = { 0x942bf02d, 0x93c0, 0x4ea8, { 0xb0, 0x3e, 0xd5, 0x11, 0x56, 0xca, 0x75, 0xe1 } };

class LoopbackPair
{
public:
    LoopbackPair()
        : nameA("DAF Test A " + std::to_string(GetCurrentProcessId())),
          nameB("DAF Test B " + std::to_string(GetCurrentProcessId()))
    {
        wchar_t text[40] = {};
        GUID guid = {};
        require(SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(guid, text, 40) != 0, "No GUID for the endpoints");
        association = text;
    }

    ~LoopbackPair()
    {
        if (exists)
            request(L"\"remove\":[\"" + association + L"\"]");
        if (manager != nullptr)
        {
            manager->Shutdown();
            manager->Release();
        }
        if (transport != nullptr)
            transport->Release();
    }

    bool connect()
    {
        return SUCCEEDED(CoCreateInstance(kMidiSrvTransport, nullptr, CLSCTX_INPROC_SERVER, kIMidiTransport,
                                          reinterpret_cast<void**>(&transport)))
            && SUCCEEDED(transport->Activate(kIMidiTransportConfigurationManager, reinterpret_cast<void**>(&manager)))
            && SUCCEEDED(manager->Initialize(kLoopbackTransport, nullptr, nullptr));
    }

    void create()
    {
        exists = true;
        require(request(L"\"create\":{\"" + association + L"\":{\"endpointA\":" + endpoint(nameA, L"a") +
                        L",\"endpointB\":" + endpoint(nameB, L"b") + L"}}"), "Windows made no loopback endpoints");
    }

    void remove()
    {
        require(request(L"\"remove\":[\"" + association + L"\"]"), "Windows did not remove the loopback endpoints");
        exists = false;
    }

    const std::string nameA, nameB;

private:
    IMidiTransport* transport = nullptr;
    IMidiTransportConfigurationManager* manager = nullptr;
    std::wstring association;
    bool exists = false;

    static std::wstring endpoint(const std::string& name, const std::wstring& side)
    {
        return L"{\"name\":\"" + std::wstring(name.begin(), name.end()) + L"\",\"description\":\"\","
               L"\"uniqueIdentifier\":\"daftest" + side + std::to_wstring(GetCurrentProcessId()) + L"\"}";
    }

    bool request(const std::wstring& change)
    {
        const std::wstring json = L"{\"endpointTransportPluginSettings\":{\"{942BF02D-93C0-4EA8-B03E-D51156CA75E1}\":{" +
                                  change + L"}}}";
        LPWSTR response = nullptr;
        const bool done = SUCCEEDED(manager->UpdateConfiguration(json.c_str(), &response)) && response != nullptr
                       && std::wstring(response).find(L"\"success\":true") != std::wstring::npos;
        CoTaskMemFree(response);
        return done;
    }
};

std::string findId(DeviceType& backend, const std::string& name, const Direction direction)
{
    std::string error;
    for (const DeviceInfo& device : backend.devices(error))
        if (device.name == name && device.direction == direction)
            return device.id;
    return {};
}

std::string describe(const Message& message)
{
    std::string text = std::to_string(message.bytes.size()) + " bytes:";
    for (size_t i = 0; i < message.bytes.size() && i < 12; ++i)
        text += " " + std::to_string(message.bytes[i]);
    return text;
}

// How far a time stamp may be off. WinMM counts whole milliseconds from about when an input is opened.
const uint64_t tolerance = 20000000;

// Send a message and wait for it on the other side
void pass(Output& output, Input& input, const std::vector<uint8_t>& bytes, const std::string& what)
{
    Message sent, received;
    sent.bytes = bytes;
    std::string error;
    const uint64_t before = hostTimeNs();
    require(output.send(sent, error), what + " could not be sent. " + error);
    require(waitFor([&] { return input.read(received); }), what + " did not arrive");
    require(received.bytes == bytes, what + " arrived changed, with " + describe(received));
    require(received.hostTimeNs + tolerance > before && received.hostTimeNs < hostTimeNs() + tolerance,
            what + " has a time from another clock");
}

void run(LoopbackPair& pair)
{
    std::string error;
    std::unique_ptr<DeviceType> backend = DeviceType::create(Backend::WinMM, error);
    require(backend != nullptr && ! backend->pollDeviceChanges(error) && error.empty(), "No list of devices. " + error);

    pair.create();
    require(waitFor([&] { return backend->pollDeviceChanges(error); }), "The new endpoints were not noticed");
    std::string inputA, inputB, outputA, outputB;
    require(waitFor([&] {
        inputA = findId(*backend, pair.nameA, Direction::Input);
        inputB = findId(*backend, pair.nameB, Direction::Input);
        outputA = findId(*backend, pair.nameA, Direction::Output);
        outputB = findId(*backend, pair.nameB, Direction::Output);
        return ! inputA.empty() && ! inputB.empty() && ! outputA.empty() && ! outputB.empty();
    }), "The new endpoints are not in the list");

    std::unique_ptr<Input> input = backend->openInput(inputB, error);
    require(input != nullptr, "The input could not be opened. " + error);
    std::unique_ptr<Output> output = backend->openOutput(outputA, error);
    require(output != nullptr, "The output could not be opened. " + error);

    pass(*output, *input, { 0x90, 60, 100 }, "A note");
    pass(*output, *input, { 0xc5, 7 }, "A program change");
    pass(*output, *input, { 0xf8 }, "A clock tick");
    pass(*output, *input, { 0xf0, 0x7d, 1, 2, 3, 0xf7 }, "A short SysEx message");
    for (const size_t size : { size_t(1000), size_t(5000), size_t(20000), maxMessageSize })
    {
        std::vector<uint8_t> sysex(size);
        for (size_t i = 0; i < size; ++i)
            sysex[i] = static_cast<uint8_t>(i % 127);
        sysex.front() = 0xf0;
        sysex.back() = 0xf7;
        pass(*output, *input, sysex, "A SysEx message of " + std::to_string(size) + " bytes");
    }

    {
        std::unique_ptr<Input> otherInput = backend->openInput(inputA, error);
        std::unique_ptr<Output> otherOutput = backend->openOutput(outputB, error);
        require(otherInput != nullptr && otherOutput != nullptr, "The other direction could not be opened. " + error);
        pass(*otherOutput, *otherInput, { 0x80, 60, 0 }, "A note in the other direction");
        Message none;
        require(! input->read(none), "A message came back to its sender");
    }

    Message scheduled, received;
    scheduled.bytes = { 0x90, 61, 100 };
    std::vector<uint64_t> due(9, hostTimeNs() + 100000000);
    for (size_t i = 0; i < due.size(); ++i)
    {
        scheduled.hostTimeNs = due[i] += i * 23000000;
        require(output->send(scheduled, error), "A note could not be scheduled. " + error);
    }
    std::vector<double> late;
    for (const uint64_t time : due)
    {
        require(waitFor([&] { return input->read(received); }) && received.bytes == scheduled.bytes,
                "A scheduled note did not arrive");
        late.push_back((static_cast<double>(received.hostTimeNs) - static_cast<double>(time)) / 1e6);
    }
    std::sort(late.begin(), late.end());
    require(late[4] > -20.0 && late[4] < 20.0, "Scheduled notes came " + std::to_string(late[4]) + " ms after their time");

    scheduled.hostTimeNs = hostTimeNs() + 100000000;
    require(output->send(scheduled, error), "A note could not be scheduled. " + error);
    output.reset();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    require(! input->read(received), "A closed output sent a note that was still waiting");
    output = backend->openOutput(outputA, error);
    require(output != nullptr, "The output could not be opened again. " + error);
    require(input->droppedPackets() == 0, "Packets were lost");

    backend->devices(error);
    require(! backend->pollDeviceChanges(error), "A change was reported without one");
    require(! input->needsReconnect() && ! output->needsReconnect(), "An open port was reported as gone");
    pair.remove();
    require(waitFor([&] { return backend->pollDeviceChanges(error); }), "The removal was not noticed");
    pair.create();
    require(waitFor([&] { return findId(*backend, pair.nameB, Direction::Input) == inputB
                              && findId(*backend, pair.nameA, Direction::Output) == outputA; }),
            "The endpoints came back with other IDs");
    // The ports that were open stay silent.
    require(waitFor([&] { return input->needsReconnect(); }), "The open input did not notice the removal");
    scheduled.hostTimeNs = 0;
    output->send(scheduled, error);
    require(waitFor([&] { return output->needsReconnect(); }), "The open output did not notice the removal");
    input.reset();
    output.reset();
    input = backend->openInput(inputB, error);
    output = backend->openOutput(outputA, error);
    require(input != nullptr && output != nullptr, "The saved IDs could not be opened. " + error);
    pass(*output, *input, { 0x90, 62, 100 }, "A note after the endpoints came back");
}

} // namespace

int main()
{
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)))
        return 1;

    int result = 0;
    try
    {
        LoopbackPair pair;
        if (pair.connect())
        {
            run(pair);
            std::cout << "WinMM loopback routing, timestamps, scheduling, SysEx and reconnect passed\n";
        }
        else
        {
            std::cout << "Windows MIDI Services is unavailable\n";
            result = 77;
        }
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        result = 1;
    }
    CoUninitialize();
    return result;
}
