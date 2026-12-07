// SPDX-License-Identifier: GPL-2.0-or-later
//
// Simulated SMBus with ENE DRAM controllers, for tests.
#pragma once

#include "../src/common/smbus.h"

#include <algorithm>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

class FakeEneBus : public SmbusBus {
public:
    struct Module {
        uint8_t mem[0x10000] = {};
        uint16_t ptr = 0;
        uint8_t slot = 0xFF;       // last value written to 0x80F8
        uint8_t physSlot = 0xFF;   // DIMM slot it sits in; 0xFF: moves whatever slot is selected
    };

    struct Write {
        uint8_t addr;
        uint8_t command;
        std::vector<uint8_t> data;
        int epoch = 0;   // which Lock() hold it happened in; 0 = not locked
    };

    // Adds a module at `addr` with the given firmware string and LED count.
    Module& Add(uint8_t addr, const char* firmware, uint8_t leds)
    {
        Module& m = modules_[addr];
        std::memcpy(&m.mem[0x1000], firmware, std::min<size_t>(std::strlen(firmware), 15));
        m.mem[0x1C00 + 2] = leds;
        return m;
    }

    // Adds a non-ENE device that answers reads with 0xFF.
    void AddOther(uint8_t addr) { others_.push_back(addr); }

    Module* At(uint8_t addr)
    {
        auto it = modules_.find(addr);
        return it == modules_.end() ? nullptr : &it->second;
    }

    std::vector<Write> writes;
    int blockResult = 0;   // set to -1 to force the byte-write fallback
    // Return true to make a write fail (it is still recorded).
    std::function<bool(const Write&)> failIf;
    std::set<uint8_t> dead;   // addresses that stopped answering
    bool lockFails = false;   // Lock() reports the bus as busy
    int readsOutsidePointerLock = 0;   // 0x81 reads not in the Lock() of their pointer write

    bool Lock() override
    {
        if (lockFails)
            return false;
        if (depth_++ == 0)
            epoch_ = ++epochs_;
        return true;
    }

    void Unlock() override
    {
        if (--depth_ == 0)
            epoch_ = 0;
    }

    int ReadByte(uint8_t addr) override
    {
        if (dead.count(addr))
            return -1;
        if (At(addr))
            return 0;
        for (uint8_t o : others_)
            if (o == addr)
                return 0xFF;
        return -1;
    }

    int ReadByteData(uint8_t addr, uint8_t command) override
    {
        Module* m = At(addr);
        if (dead.count(addr))
            return -1;
        if (!m)
            return ReadByte(addr) < 0 ? -1 : 0xFF;
        if (command >= 0xA0 && command < 0xB0)
            return command - 0xA0;
        if (command == 0x81) {
            if (epoch_ == 0 || epoch_ != pointerEpoch_[addr])
                ++readsOutsidePointerLock;
            return m->mem[m->ptr++];
        }
        return 0;
    }

    int WriteByteData(uint8_t addr, uint8_t command, uint8_t value) override
    {
        if (Record({addr, command, {value}}))
            return -1;
        Module* m = At(addr);
        if (!m)
            return -1;
        if (command == 0x01) {
            uint16_t reg = m->ptr++;
            m->mem[reg] = value;
            if (reg == 0x80F8)
                m->slot = value;
            if (reg == 0x80F9)
                Remap(addr, m->slot, static_cast<uint8_t>(value >> 1));
        }
        return 0;
    }

    int WriteWordData(uint8_t addr, uint8_t command, uint16_t value) override
    {
        if (Record({addr, command, {static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8)}}))
            return -1;
        Module* m = At(addr);
        if (!m)
            return -1;
        if (command == 0x00) {
            m->ptr = static_cast<uint16_t>(((value & 0xFF) << 8) | (value >> 8));
            pointerEpoch_[addr] = epoch_;
        }
        return 0;
    }

    int WriteBlockData(uint8_t addr, uint8_t command, uint8_t len, const uint8_t* data) override
    {
        if (Record({addr, command, std::vector<uint8_t>(data, data + len)}))
            return -1;
        if (blockResult < 0)
            return blockResult;
        Module* m = At(addr);
        if (!m || command != 0x03)
            return -1;
        for (uint8_t i = 0; i < len; ++i)
            m->mem[m->ptr++] = data[i];
        return 0;
    }

    std::string Name() const override { return "fake"; }

    // Writes that change lighting state (anything but pointer writes).
    size_t LightingWrites() const
    {
        size_t n = 0;
        for (const Write& w : writes)
            if (w.command != 0x00)
                ++n;
        return n;
    }

    // Writes that set the ENE register pointer to `reg`.
    size_t PointerWritesTo(uint8_t addr, uint16_t reg) const
    {
        size_t n = 0;
        for (const Write& w : writes)
            if (w.addr == addr && w.command == 0x00 && w.data.size() == 2 &&
                static_cast<uint16_t>(w.data[0] << 8 | w.data[1]) == reg)
                ++n;
        return n;
    }

private:
    // Records a write; true if it should fail.
    bool Record(Write w)
    {
        w.epoch = epoch_;
        writes.push_back(w);
        return dead.count(w.addr) || (failIf && failIf(writes.back()));
    }

    // All modules at 0x77 hear the remap writes; only the one sitting in
    // the selected slot takes the new address.
    void Remap(uint8_t from, uint8_t slot, uint8_t to)
    {
        Module& front = modules_[from];
        if (front.physSlot == 0xFF || front.physSlot == slot) {
            Move(from, to);
            return;
        }
        if (from != 0x77)
            return;
        for (size_t i = 0; i < pendingAt77_.size(); ++i) {
            if (pendingAt77_[i].physSlot == slot) {
                modules_[to] = pendingAt77_[i];
                pendingAt77_.erase(pendingAt77_.begin() + static_cast<std::ptrdiff_t>(i));
                return;
            }
        }
    }

    void Move(uint8_t from, uint8_t to)
    {
        Module m = modules_[from];
        modules_.erase(from);
        modules_[to] = m;
        // Simulate several modules sharing 0x77: the next one shows up there.
        if (from == 0x77 && !pendingAt77_.empty()) {
            modules_[0x77] = pendingAt77_.back();
            pendingAt77_.pop_back();
        }
    }

public:
    // Extra modules hidden behind the one at 0x77 (power-on state of a kit).
    void StackAt77(const char* firmware, uint8_t leds, uint8_t physSlot = 0xFF)
    {
        Module m;
        m.physSlot = physSlot;
        std::memcpy(&m.mem[0x1000], firmware, std::min<size_t>(std::strlen(firmware), 15));
        m.mem[0x1C00 + 2] = leds;
        pendingAt77_.push_back(m);
    }

private:
    std::map<uint8_t, Module> modules_;
    std::vector<uint8_t> others_;
    std::vector<Module> pendingAt77_;
    std::map<uint8_t, int> pointerEpoch_;
    int depth_ = 0;
    int epoch_ = 0;
    int epochs_ = 0;
};
