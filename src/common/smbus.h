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

    // Keeps the bus to ourselves across several transactions that belong
    // together, such as an ENE register-pointer write and the read or write
    // it selects: another program's transaction in between could move the
    // pointer. On Windows this holds the SMBus mutex every bus user shares.
    // Calls nest on the same thread. Lock() returns false if the bus could
    // not be had in time; Unlock() only after a successful Lock().
    virtual bool Lock() { return true; }
    virtual void Unlock() {}

    // Human readable name for logs, e.g. "PawnIO i801".
    virtual std::string Name() const = 0;
};

// Scoped SmbusBus::Lock(). Check Held() before using the bus.
class SmbusLock {
public:
    explicit SmbusLock(SmbusBus& bus) : bus_(bus), held_(bus.Lock()) {}
    ~SmbusLock()
    {
        if (held_)
            bus_.Unlock();
    }
    SmbusLock(const SmbusLock&) = delete;
    SmbusLock& operator=(const SmbusLock&) = delete;

    bool Held() const { return held_; }

private:
    SmbusBus& bus_;
    bool held_;
};
