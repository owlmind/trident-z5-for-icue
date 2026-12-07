// SPDX-License-Identifier: GPL-2.0-or-later
//
// Minimal SMBus transaction interface. The service implements it on top of
// PawnIO (Windows); the tests implement it with a simulated ENE controller.
// Return values follow the Linux i2c-dev convention: >= 0 is data or
// success, < 0 is an error.
#pragma once

#include <cstdint>
#include <string>

class SmbusBus {
public:
    virtual ~SmbusBus() = default;

    virtual int ReadByte(uint8_t addr) = 0;
    virtual int ReadByteData(uint8_t addr, uint8_t command) = 0;
    virtual int WriteByteData(uint8_t addr, uint8_t command, uint8_t value) = 0;
    virtual int WriteWordData(uint8_t addr, uint8_t command, uint16_t value) = 0;
    // len is 1..32.
    virtual int WriteBlockData(uint8_t addr, uint8_t command, uint8_t len, const uint8_t* data) = 0;

    // Human readable name for logs, e.g. "PawnIO i801".
    virtual std::string Name() const = 0;
};
