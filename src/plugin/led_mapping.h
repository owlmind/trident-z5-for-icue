// SPDX-License-Identifier: GPL-2.0-or-later
//
// Maps iCUE LED ids to DIMM LED indices. Header-only and platform
// independent so the tests can cover it.
//
// For plugin API versions 0x66..0x6A iCUE translates plugin LED ids
// "(group << 16) | index" (index from 1) through a table in
// iCUEDevicePluginHost.exe. Read from iCUE 5 (Dec 2026):
//   group 0: keyboard keys (CPLK_*)       group 1: mouse zones 1..10 (CPLM_*)
//   group 2: motherboard zones 1..100     group 3: GPU zones 1..50 (CPLGPU_*)
// (the translation table's group 0 only covers indices 267..368).
// There is no DRAM group. Tested on Trident Z5 + iCUE 5:
//   type 4 + group 3: Murals only        type 3 + group 3: colours, on/off
//   type 3 + group 2: broken             type 1 + group 0 from 267: layers, per-LED
// Group, first index, per-DIMM offset and device type are plugin.ini settings.
#pragma once

#include "../common/protocol.h"

#include <cstdint>
#include <vector>

namespace led {

struct Layout {
    int32_t group = 3;
    int32_t count = 0;
    int32_t base = 1;   // index of the first LED within the group
};

// Same layout as cue_abi::LedColor.
struct InColor {
    int32_t ledId;
    int32_t r, g, b;
};

inline int32_t IdFor(const Layout& l, int index)
{
    return (l.group << 16) | (index + l.base);
}

inline int IndexFor(const Layout& l, int32_t ledId)
{
    if ((ledId >> 16) != l.group)
        return -1;
    int idx = (ledId & 0xFFFF) - l.base;
    return idx >= 0 && idx < l.count ? idx : -1;
}

inline uint8_t Clamp(int32_t v)
{
    return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

// Writes the colours of our LEDs into `out` (size l.count; LEDs iCUE did not
// send keep their previous value). Returns false if no colour was ours.
inline bool Apply(const Layout& l, const InColor* in, int size, std::vector<proto::Color>& out)
{
    if (!in || size <= 0 || static_cast<int>(out.size()) != l.count)
        return false;
    bool any = false;
    for (int i = 0; i < size; ++i) {
        int idx = IndexFor(l, in[i].ledId);
        if (idx < 0)
            continue;
        out[static_cast<size_t>(idx)] = {Clamp(in[i].r), Clamp(in[i].g), Clamp(in[i].b)};
        any = true;
    }
    return any;
}

} // namespace led
