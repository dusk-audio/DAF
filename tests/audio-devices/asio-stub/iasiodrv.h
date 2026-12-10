// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC
#pragma once

#ifndef DAF_ASIO_STUB_TEST
# error This file defines test types, not a native driver ABI
#endif

// These types and values are local to the in-process test driver.
#define NATIVE_INT64 1
using ASIOBool = int;
using ASIOError = int;
using ASIOSampleRate = double;
using ASIOSampleType = int;

enum { ASIOFalse, ASIOTrue };
enum { ASE_OK, ASE_InvalidMode };
enum {
    ASIOSTInt16LSB, ASIOSTInt24LSB, ASIOSTInt32LSB, ASIOSTInt32LSB16,
    ASIOSTInt32LSB18, ASIOSTInt32LSB20, ASIOSTInt32LSB24,
    ASIOSTFloat32LSB, ASIOSTFloat64LSB, ASIOSTLastEntry
};
enum {
    kAsioSelectorSupported = 1, kAsioEngineVersion, kAsioResetRequest, kAsioResyncRequest,
    kAsioLatenciesChanged, kAsioSupportsTimeInfo, kAsioOverload
};
enum {
    kSystemTimeValid = 1, kSamplePositionValid = 2, kSampleRateValid = 4,
    kSampleRateChanged = 8, kClockSourceChanged = 16
};

struct ASIOBufferInfo {
    ASIOBool isInput;
    long channelNum;
    void* buffers[2];
};

struct ASIOChannelInfo {
    long channel;
    ASIOBool isInput;
    ASIOSampleType type;
    char name[32];
};

struct AsioTimeInfo {
    unsigned long flags;
    unsigned long long systemTime, samplePosition;
    ASIOSampleRate sampleRate;
};

struct ASIOTime { AsioTimeInfo timeInfo; };

struct ASIOCallbacks {
    void (*bufferSwitch)(long, ASIOBool);
    void (*sampleRateDidChange)(ASIOSampleRate);
    long (*asioMessage)(long, long, void*, double*);
    ASIOTime* (*bufferSwitchTimeInfo)(ASIOTime*, long, ASIOBool);
};

struct IASIO {
    virtual ~IASIO() = default;
    virtual unsigned long Release() = 0;
    virtual ASIOBool init(void*) = 0;
    virtual void getErrorMessage(char*) = 0;
    virtual ASIOError start() = 0;
    virtual ASIOError stop() = 0;
    virtual ASIOError getChannels(long*, long*) = 0;
    virtual ASIOError getLatencies(long*, long*) = 0;
    virtual ASIOError getBufferSize(long*, long*, long*, long*) = 0;
    virtual ASIOError getSampleRate(ASIOSampleRate*) = 0;
    virtual ASIOError canSampleRate(ASIOSampleRate) = 0;
    virtual ASIOError setSampleRate(ASIOSampleRate) = 0;
    virtual ASIOError getSamplePosition(unsigned long long*, unsigned long long*) = 0;
    virtual ASIOError getChannelInfo(ASIOChannelInfo*) = 0;
    virtual ASIOError createBuffers(ASIOBufferInfo*, long, long, ASIOCallbacks*) = 0;
    virtual ASIOError disposeBuffers() = 0;
    virtual ASIOError controlPanel() = 0;
    virtual ASIOError outputReady() = 0;
};
