// SPDX-License-Identifier: GPL-2.0-or-later
//
// Builds the DeviceInfo / DeviceView structures iCUE asks for. Pictures are
// in <plugin folder>\images\dimm\, drawn by tools/make_images.py; the light
// bar rectangle below must match that script.
#pragma once

#include "cue_plugin_abi.h"
#include "led_mapping.h"

#include <string>

namespace device {

struct LightBar {
    int left = 70, top = 28, right = 1130, bottom = 92;   // in device_view.png pixels
};

struct Params {
    std::string name;
    std::string id;
    int32_t deviceType = 4;
    led::Layout layout;
    std::wstring pluginDir;
};

cue_abi::DeviceInfo* BuildDeviceInfo(const Params& p);
void FreeDeviceInfo(cue_abi::DeviceInfo* info);

cue_abi::DeviceView* BuildDeviceView(const Params& p);
void FreeDeviceView(cue_abi::DeviceView* view);

// Lowercase hex SHA-256 of a file, "" if unreadable.
std::string Sha256File(const std::wstring& path);

} // namespace device
