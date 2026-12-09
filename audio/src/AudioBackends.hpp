// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC
#pragma once

#include "../AudioDevice.hpp"

START_NAMESPACE_DAF
namespace Audio {
namespace detail {

std::unique_ptr<DeviceType> createAlsa(std::string& error);
std::unique_ptr<DeviceType> createPipeWire(std::string& error);
std::unique_ptr<DeviceType> createCoreAudio(std::string& error);
std::unique_ptr<DeviceType> createWasapi(std::string& error);
std::unique_ptr<DeviceType> createAsio(std::string& error);

} // namespace detail
} // namespace Audio
END_NAMESPACE_DAF
