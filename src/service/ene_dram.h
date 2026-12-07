// SPDX-License-Identifier: GPL-2.0-or-later
//
// Driver for the ENE SMBus RGB controller found on G.SKILL Trident Z5 RGB
// (and other) DDR5 modules.
//
// The register map and access sequence are ported from OpenRGB's
// ENESMBusController (GPL-2.0-or-later, Adam Honse and contributors),
// reduced to what this project needs: identify the controller, switch it to
// direct mode, write colours, and hand control back to the module's own
// effect. Saving to the controller's flash (ENE_SAVE_VAL) is deliberately not
// implemented.
#pragma once

#include "../common/smbus.h"

#include <cstdint>
#include <string>
#include <vector>

namespace ene {

// 16-bit ENE register addresses.
enum Reg : uint16_t {
    kRegDeviceName = 0x1000,      // 16 bytes, firmware string
    kRegMicronCheck = 0x1030,     // "Micron" here means: not ours, skip
    kRegConfigTable = 0x1C00,     // 64 bytes
    kRegColorsDirect = 0x8000,    // v1: 15 bytes (5 LEDs)
    kRegColorsEffect = 0x8010,
    kRegDirect = 0x8020,          // 1 = direct mode, 0 = internal effect
    kRegMode = 0x8021,
    kRegApply = 0x80A0,
    kRegSlotIndex = 0x80F8,       // RAM only, used by the address remap
    kRegI2cAddress = 0x80F9,      // RAM only, used by the address remap
    kRegColorsDirectV2 = 0x8100,  // v2: 30 bytes (10 LEDs)
    kRegColorsEffectV2 = 0x8160,
};

constexpr uint8_t kApplyVal = 0x01;
constexpr uint8_t kConfigLedCount = 0x02;

// Addresses ENE DRAM controllers are mapped to (same list and order as
// OpenRGB). 0x77 is the power-on default of every unmapped module.
extern const uint8_t kDramAddresses[16];
constexpr uint8_t kDefaultAddress = 0x77;

struct Rgb {
    uint8_t r = 0, g = 0, b = 0;
    bool operator==(const Rgb& o) const { return r == o.r && g == o.g && b == o.b; }
    bool operator!=(const Rgb& o) const { return !(*this == o); }
};

enum class Generation { Unknown, V1, V2 };

// Firmware strings this driver accepts and the register set they use.
// Anything else is rejected unless allowUnknown is set.
Generation GenerationFor(const std::string& firmware);

// Read-only presence test: the controller answers registers 0xA0..0xAF with
// 0x00..0x0F. Uses SMBus reads only.
bool Probe(SmbusBus& bus, uint8_t addr);

class Controller {
public:
    Controller(SmbusBus& bus, uint8_t addr);

    // Reads firmware string and config table. This needs register-pointer
    // writes (SMBus command 0x00), which is how every ENE read works; it does
    // not change lighting state. Returns false if the device is not a usable
    // DRAM controller.
    bool Identify(bool allowUnknownFirmware, std::string* why);

    uint8_t Address() const { return addr_; }
    const std::string& Firmware() const { return firmware_; }
    Generation Gen() const { return gen_; }
    int LedCount() const { return ledCount_; }

    // Lighting writes. Identify() must have succeeded.
    void SetDirect(bool direct);
    void SetColorsDirect(const std::vector<Rgb>& colors);   // size() == LedCount()
    bool IsDirect() const { return direct_; }

    // Raw register access (also used by the remap).
    uint8_t ReadReg(uint16_t reg);
    void WriteReg(uint16_t reg, uint8_t val);
    void WriteRegBlock(uint16_t reg, const uint8_t* data, uint8_t len);

private:
    void SetPointer(uint16_t reg);

    SmbusBus& bus_;
    uint8_t addr_;
    std::string firmware_;
    uint8_t config_[64] = {};
    Generation gen_ = Generation::Unknown;
    uint16_t directReg_ = kRegColorsDirect;
    int ledCount_ = 0;
    bool direct_ = false;
};

// Moves every module still sitting at 0x77 to its own address, like OpenRGB
// does on each scan. Writes to the ENE controllers (volatile, not SPD).
// Returns the number of modules remapped. Only call with explicit opt-in.
int RemapModules(SmbusBus& bus, std::string* log);

} // namespace ene
