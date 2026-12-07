// SPDX-License-Identifier: GPL-2.0-or-later
//
// Ported from OpenRGB's ENESMBusController / ENESMBusControllerDetect
// (GPL-2.0-or-later). See ene_dram.h.
#include "ene_dram.h"

#include <cstdio>
#include <cstring>

namespace ene {

const uint8_t kDramAddresses[kDramAddressCount] = {0x70, 0x71, 0x72, 0x73, 0x74, 0x75, 0x76, 0x77,
                                                   0x66, 0x67, 0x39, 0x3A, 0x3B, 0x3C, 0x3D};

namespace {

// Largest SMBus block OpenRGB uses for ENE colour writes: one LED (R, B, G).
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

bool IsReservedAddress(uint8_t addr)
{
    return (addr >= 0x30 && addr <= 0x37) || (addr >= 0x48 && addr <= 0x57);
}

Generation GenerationFor(const std::string& firmware)
{
    // DRAM controllers known to OpenRGB. DIMM_LED-0102 is the original
    // Trident Z RGB, AUDA0-E6K5-0101 the second-generation DRAM controller,
    // which Trident Z5 RGB reports (confirmed on hardware, 8 LEDs).
    if (firmware == "DIMM_LED-0102" || firmware == "DIMM_LED-0103")
        return Generation::V1;
    if (firmware == "AUDA0-E6K5-0101")
        return Generation::V2;
    return Generation::Unknown;
}

bool Probe(SmbusBus& bus, uint8_t addr)
{
    if (IsReservedAddress(addr))
        return false;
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

bool Controller::SetPointer(uint16_t reg)
{
    if (IsReservedAddress(addr_))
        return false;   // never send a register pointer to SPD or PMIC
    // ENE takes the register address big-endian in an SMBus word write to
    // command 0x00; SMBus words go out little-endian, hence the swap.
    return bus_.WriteWordData(addr_, 0x00, static_cast<uint16_t>(((reg << 8) & 0xFF00) | ((reg >> 8) & 0x00FF))) >= 0;
}

int Controller::ReadReg(uint16_t reg)
{
    SmbusLock lock(bus_);
    if (!lock.Held() || !SetPointer(reg))
        return -1;
    return bus_.ReadByteData(addr_, 0x81);
}

bool Controller::ReadRegs(uint16_t reg, uint8_t* out, int count)
{
    for (int i = 0; i < count; ++i) {
        int v = ReadReg(static_cast<uint16_t>(reg + i));
        if (v < 0)
            return false;
        out[i] = static_cast<uint8_t>(v);
    }
    return true;
}

bool Controller::WriteReg(uint16_t reg, uint8_t val)
{
    SmbusLock lock(bus_);
    if (!lock.Held() || !SetPointer(reg))
        return false;
    return bus_.WriteByteData(addr_, 0x01, val) >= 0;
}

bool Controller::WriteRegBlock(uint16_t reg, const uint8_t* data, uint8_t len)
{
    SmbusLock lock(bus_);
    if (!lock.Held() || !SetPointer(reg))
        return false;
    if (bus_.WriteBlockData(addr_, 0x03, len, data) >= 0)
        return true;
    // Same fallback as OpenRGB: byte writes, which auto-increment the
    // pointer. Select the register again first: a block write that failed
    // part-way may have moved the pointer already.
    if (!SetPointer(reg))
        return false;
    for (uint8_t i = 0; i < len; ++i) {
        if (bus_.WriteByteData(addr_, 0x01, data[i]) < 0)
            return false;
    }
    return true;
}

bool Controller::Identify(bool allowUnknownFirmware, std::string* why)
{
    char buf[96];
    uint8_t micron[17] = {};
    if (!ReadRegs(kRegMicronCheck, micron, 16)) {
        if (why) *why = "read error";
        return false;
    }
    if (std::strcmp(reinterpret_cast<const char*>(micron), "Micron") == 0) {
        if (why) *why = "Micron controller, not supported";
        return false;
    }

    uint8_t name[17] = {};
    if (!ReadRegs(kRegDeviceName, name, 16)) {
        if (why) *why = "read error (firmware string)";
        return false;
    }
    name[15] = '\0';
    firmware_ = reinterpret_cast<const char*>(name);

    if (!ReadRegs(kRegConfigTable, config_, static_cast<int>(sizeof(config_)))) {
        if (why) *why = "read error (config table)";
        return false;
    }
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
        std::snprintf(buf, sizeof(buf), "firmware \"%s\", %d LED(s)%s", firmware_.c_str(), ledCount_,
                      ledCount_ != reported ? " (clamped)" : "");
        *why = buf;
    }
    return true;
}

bool Controller::SetDirect(bool direct)
{
    // Only remember the new mode once both writes went through; otherwise
    // the next call sends it again.
    if (!WriteReg(kRegDirect, direct ? 1 : 0) || !WriteReg(kRegApply, kApplyVal))
        return false;
    direct_ = direct;
    return true;
}

bool Controller::SetColorsDirect(const std::vector<Rgb>& colors, const std::vector<Rgb>* previous)
{
    if (ledCount_ <= 0 || static_cast<int>(colors.size()) != ledCount_)
        return false;
    if (previous && previous->size() != colors.size())
        previous = nullptr;
    for (size_t i = 0; i < colors.size(); ++i) {
        const Rgb& c = colors[i];
        if (previous && (*previous)[i] == c)
            continue;   // unchanged LED: keep the bus quiet
        // The controller stores each LED as R, B, G.
        const uint8_t rbg[kMaxBlock] = {c.r, c.b, c.g};
        if (!WriteRegBlock(static_cast<uint16_t>(directReg_ + i * kMaxBlock), rbg, kMaxBlock))
            return false;
    }
    return true;
}

int RemapModules(SmbusBus& bus, std::string* log, bool* incomplete)
{
    int remapped = 0;
    int idx = -1;
    char buf[80];
    for (uint8_t slot = 0; slot < 8; ++slot) {
        // Hold the bus from "is 0x77 still taken / which address is free"
        // to the two remap writes, so nobody else moves a module meanwhile.
        SmbusLock lock(bus);
        if (!lock.Held()) {
            if (log) *log += "bus busy, remap stopped; ";
            if (incomplete) *incomplete = true;
            break;
        }
        if (bus.ReadByte(kDefaultAddress) < 0)
            break;   // nothing left at 0x77
        int res;
        do {
            ++idx;
            if (idx >= kDramAddressCount)
                break;
            res = IsReservedAddress(kDramAddresses[idx]) ? 0 : bus.ReadByte(kDramAddresses[idx]);
        } while (res >= 0);
        if (idx >= kDramAddressCount)
            break;

        const uint8_t target = kDramAddresses[idx];
        Controller at77(bus, kDefaultAddress);
        if (!at77.WriteReg(kRegSlotIndex, slot) || !at77.WriteReg(kRegI2cAddress, static_cast<uint8_t>(target << 1))) {
            if (log) {
                std::snprintf(buf, sizeof(buf), "bus error remapping slot %u, remap stopped; ", slot);
                *log += buf;
            }
            if (incomplete) *incomplete = true;
            break;
        }
        // Every module still at 0x77 hears both writes, but only the one in
        // this slot moves. Nothing at the target means the slot is empty
        // (two sticks usually sit in slots 1 and 3): go on with the next
        // slot and, like OpenRGB, the next address.
        if (bus.ReadByte(target) < 0)
            continue;
        ++remapped;
        if (log) {
            std::snprintf(buf, sizeof(buf), "remapped slot %u to 0x%02X; ", slot, target);
            *log += buf;
        }
    }
    return remapped;
}

} // namespace ene
