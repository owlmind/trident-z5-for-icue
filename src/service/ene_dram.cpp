// SPDX-License-Identifier: GPL-2.0-or-later
//
// Ported from OpenRGB's ENESMBusController / ENESMBusControllerDetect
// (GPL-2.0-or-later). See ene_dram.h.
#include "ene_dram.h"

#include <cstdio>
#include <cstring>

namespace ene {

const uint8_t kDramAddresses[16] = {0x70, 0x71, 0x72, 0x73, 0x74, 0x75, 0x76, 0x77,
                                    0x4F, 0x66, 0x67, 0x39, 0x3A, 0x3B, 0x3C, 0x3D};

namespace {

// Largest SMBus block OpenRGB uses for ENE colour writes.
constexpr uint8_t kMaxBlock = 3;

int MaxLeds(Generation gen)
{
    switch (gen) {
    case Generation::V1: return 5;    // 15 colour bytes at 0x8000
    case Generation::V2: return 10;   // 30 colour bytes at 0x8100
    default: return 0;
    }
}

} // namespace

Generation GenerationFor(const std::string& firmware)
{
    // DRAM controllers known to OpenRGB. DIMM_LED-0102 is the original
    // Trident Z RGB, AUDA0-E6K5-0101 the second-generation DRAM controller.
    // Which string Trident Z5 RGB reports is not confirmed yet: the first
    // run of `tz5svc --scan` on real hardware answers that.
    if (firmware == "DIMM_LED-0102" || firmware == "DIMM_LED-0103")
        return Generation::V1;
    if (firmware == "AUDA0-E6K5-0101")
        return Generation::V2;
    return Generation::Unknown;
}

bool Probe(SmbusBus& bus, uint8_t addr)
{
    int res = bus.ReadByte(addr);
    if (res < 0)
        res = bus.ReadByteData(addr, 0x00);
    if (res < 0)
        return false;
    for (int i = 0xA0; i < 0xB0; ++i) {
        if (bus.ReadByteData(addr, static_cast<uint8_t>(i)) != i - 0xA0)
            return false;
    }
    return true;
}

Controller::Controller(SmbusBus& bus, uint8_t addr) : bus_(bus), addr_(addr) {}

void Controller::SetPointer(uint16_t reg)
{
    // ENE takes the register address big-endian in an SMBus word write to
    // command 0x00; SMBus words go out little-endian, hence the swap.
    bus_.WriteWordData(addr_, 0x00, static_cast<uint16_t>(((reg << 8) & 0xFF00) | ((reg >> 8) & 0x00FF)));
}

uint8_t Controller::ReadReg(uint16_t reg)
{
    SetPointer(reg);
    int v = bus_.ReadByteData(addr_, 0x81);
    return static_cast<uint8_t>(v < 0 ? 0 : v);
}

void Controller::WriteReg(uint16_t reg, uint8_t val)
{
    SetPointer(reg);
    bus_.WriteByteData(addr_, 0x01, val);
}

void Controller::WriteRegBlock(uint16_t reg, const uint8_t* data, uint8_t len)
{
    SetPointer(reg);
    if (bus_.WriteBlockData(addr_, 0x03, len, data) < 0) {
        // Same fallback as OpenRGB: byte writes auto-increment the pointer.
        for (uint8_t i = 0; i < len; ++i)
            bus_.WriteByteData(addr_, 0x01, data[i]);
    }
}

bool Controller::Identify(bool allowUnknownFirmware, std::string* why)
{
    char micron[17] = {};
    for (int i = 0; i < 16; ++i)
        micron[i] = static_cast<char>(ReadReg(static_cast<uint16_t>(kRegMicronCheck + i)));
    if (std::strcmp(micron, "Micron") == 0) {
        if (why) *why = "Micron controller, not supported";
        return false;
    }

    char name[17] = {};
    for (int i = 0; i < 16; ++i)
        name[i] = static_cast<char>(ReadReg(static_cast<uint16_t>(kRegDeviceName + i)));
    name[15] = '\0';
    firmware_ = name;

    for (int i = 0; i < 64; ++i)
        config_[i] = ReadReg(static_cast<uint16_t>(kRegConfigTable + i));
    const int reported = config_[kConfigLedCount];

    gen_ = GenerationFor(firmware_);
    if (gen_ == Generation::Unknown) {
        if (!allowUnknownFirmware) {
            if (why) *why = "unknown ENE firmware \"" + firmware_ + "\" (set AllowUnknownFirmware=1 to try)";
            return false;
        }
        gen_ = reported > MaxLeds(Generation::V1) ? Generation::V2 : Generation::V1;
    }
    directReg_ = gen_ == Generation::V2 ? kRegColorsDirectV2 : kRegColorsDirect;

    if (reported <= 0) {
        if (why) *why = "controller reports 0 LEDs";
        return false;
    }
    ledCount_ = reported > MaxLeds(gen_) ? MaxLeds(gen_) : reported;
    if (why) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "firmware \"%s\", %d LED(s)%s", firmware_.c_str(), ledCount_,
                      ledCount_ != reported ? " (clamped)" : "");
        *why = buf;
    }
    return true;
}

void Controller::SetDirect(bool direct)
{
    WriteReg(kRegDirect, direct ? 1 : 0);
    WriteReg(kRegApply, kApplyVal);
    direct_ = direct;
}

void Controller::SetColorsDirect(const std::vector<Rgb>& colors)
{
    if (ledCount_ <= 0 || static_cast<int>(colors.size()) != ledCount_)
        return;
    // The controller stores each LED as R, B, G.
    std::vector<uint8_t> buf;
    buf.reserve(colors.size() * 3);
    for (const Rgb& c : colors) {
        buf.push_back(c.r);
        buf.push_back(c.b);
        buf.push_back(c.g);
    }
    for (size_t sent = 0; sent < buf.size();) {
        uint8_t n = static_cast<uint8_t>(buf.size() - sent > kMaxBlock ? kMaxBlock : buf.size() - sent);
        WriteRegBlock(static_cast<uint16_t>(directReg_ + sent), &buf[sent], n);
        sent += n;
    }
}

int RemapModules(SmbusBus& bus, std::string* log)
{
    int remapped = 0;
    int idx = -1;
    const int count = static_cast<int>(sizeof(kDramAddresses));
    for (uint8_t slot = 0; slot < 8; ++slot) {
        if (bus.ReadByte(kDefaultAddress) < 0)
            break;   // nothing left at 0x77
        int res;
        do {
            ++idx;
            if (idx >= count)
                break;
            res = bus.ReadByte(kDramAddresses[idx]);
        } while (res >= 0);
        if (idx >= count)
            break;

        Controller at77(bus, kDefaultAddress);
        at77.WriteReg(kRegSlotIndex, slot);
        at77.WriteReg(kRegI2cAddress, static_cast<uint8_t>(kDramAddresses[idx] << 1));
        ++remapped;
        if (log) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "remapped slot %u to 0x%02X; ", slot, kDramAddresses[idx]);
            *log += buf;
        }
    }
    return remapped;
}

} // namespace ene
