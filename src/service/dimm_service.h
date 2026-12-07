// SPDX-License-Identifier: GPL-2.0-or-later
//
// Platform-independent core of tz5svc: finds the ENE controllers on the
// given SMBus buses, answers pipe requests and writes pending colours.
// The Windows parts (PawnIO buses, service control, named pipe) live in
// service_main.cpp and smbus_pawnio.cpp.
#pragma once

#include "../common/protocol.h"
#include "../common/smbus.h"
#include "ene_dram.h"

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

struct ServiceOptions {
    bool enableWrites = false;          // false: everything but lighting writes (dry run)
    bool allowRemap = false;            // remap modules sitting at 0x77 (writes to ENE)
    bool allowUnknownFirmware = false;  // accept ENE firmware strings not in the list
    std::string nameFormat = "G.SKILL Trident Z5 RGB";   // device name shown in iCUE
};

struct NamedBus {
    std::string tag;                    // short, id-safe, e.g. "piix4_0"
    std::unique_ptr<SmbusBus> bus;
};

class DimmService {
public:
    DimmService(std::vector<NamedBus> buses, ServiceOptions options);
    ~DimmService();

    // Finds controllers. Returns a human readable report for the log.
    std::string Scan();

    // Handles one decoded request and returns the reply.
    proto::Message Handle(const proto::Message& request);

    // Writes colours submitted since the last call (latest frame wins).
    // Called by the service's writer thread every FrameMs.
    void Flush();

    // Puts every DIMM back on its own effect (client gone, service stopping).
    void ReleaseAll();

    std::vector<proto::DimmInfo> Dimms() const;
    void SetLogger(std::function<void(const std::string&)> log) { log_ = std::move(log); }
    bool WritesEnabled() const { return options_.enableWrites; }

private:
    struct Dimm {
        proto::DimmInfo info;
        SmbusBus* bus = nullptr;
        std::unique_ptr<ene::Controller> ctl;
        std::vector<ene::Rgb> pending;
        std::vector<ene::Rgb> written;
        bool dirty = false;
        bool everWritten = false;
    };

    std::vector<NamedBus> buses_;
    ServiceOptions options_;
    mutable std::mutex mutex_;
    std::vector<Dimm> dimms_;
    std::function<void(const std::string&)> log_;
};
