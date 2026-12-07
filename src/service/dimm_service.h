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
    // A DIMM whose colour writes fail this many frames in a row is treated
    // as gone: writes to it pause, and it is probed (reads only) again
    // every kRetryFlushes calls of Flush().
    static constexpr int kMaxFailures = 5;
    static constexpr int kRetryFlushes = 150;   // ~5 s at FrameMs=33

    DimmService(std::vector<NamedBus> buses, ServiceOptions options);
    ~DimmService();

    // Finds controllers (releasing any found before). Returns a human
    // readable report for the log. A DIMM found again keeps its pending
    // frame, which is written again if it was being driven.
    std::string Scan();

    // The last Scan() may have missed DIMMs: the bus was busy (another
    // program held the SMBus mutex) or a controller answered the probe but
    // could not be read. Worth scanning again later.
    bool ScanIncomplete() const;

    // Handles one decoded request and returns the reply. Never waits for
    // bus I/O, except Release.
    proto::Message Handle(const proto::Message& request);

    // Writes colours submitted since the last call (latest frame wins).
    // Called by the service's writer thread every FrameMs.
    void Flush();

    // Puts every DIMM back on its own effect (client gone, service stopping).
    void ReleaseAll();

    // After sleep or hibernate the modules may have lost their volatile
    // state (direct mode, and the address remap). Remaps again if that is
    // allowed and makes the next Flush() switch direct mode on again and
    // rewrite the last frame. Returns a report for the log.
    std::string Resync();

    std::vector<proto::DimmInfo> Dimms() const;
    void SetLogger(std::function<void(const std::string&)> log) { log_ = std::move(log); }
    bool WritesEnabled() const { return options_.enableWrites; }

private:
    struct Dimm {
        proto::DimmInfo info;           // fixed after Scan

        // Guarded by mutex_ (the pipe side).
        std::vector<ene::Rgb> pending;
        bool dirty = false;

        // Guarded by io_ (the bus side).
        SmbusBus* bus = nullptr;
        std::unique_ptr<ene::Controller> ctl;
        std::vector<ene::Rgb> written;  // last frame that reached the module
        bool everWritten = false;
        int failures = 0;               // failed frames in a row
        bool lost = false;              // writes paused until it answers again
        int retryIn = 0;                // Flush() calls until the next probe
    };

    void ReleaseLocked();               // io_ held
    void WriteFrame(Dimm& d);           // io_ held
    void RetryLost(Dimm& d);            // io_ held
    void SetDirty(Dimm& d);
    void Log(const std::string& m) const;

    std::vector<NamedBus> buses_;
    ServiceOptions options_;
    // Lock order: io_ before mutex_. io_ serialises all bus I/O and guards
    // the bus-side fields and the dimms_ list itself (only Scan changes the
    // list, holding both). mutex_ guards the pipe-side fields, so requests
    // from the plugin never wait for a slow or stuck bus.
    std::mutex io_;
    mutable std::mutex mutex_;
    std::vector<Dimm> dimms_;
    bool scanIncomplete_ = false;       // guarded by mutex_
    std::function<void(const std::string&)> log_;
};
