// SPDX-License-Identifier: GPL-2.0-or-later
#include "dimm_service.h"

#include "../common/version.h"

#include <cstdio>

DimmService::DimmService(std::vector<NamedBus> buses, ServiceOptions options)
    : buses_(std::move(buses)), options_(std::move(options))
{
}

DimmService::~DimmService()
{
    ReleaseAll();
}

void DimmService::Log(const std::string& m) const
{
    if (log_)
        log_(m);
}

std::string DimmService::Scan()
{
    std::lock_guard<std::mutex> io(io_);
    // What the DIMMs known so far were showing, to carry over a rescan.
    struct Kept {
        std::string id;
        std::vector<ene::Rgb> pending;
        bool driven;
    };
    std::vector<Kept> kept;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const Dimm& d : dimms_)
            kept.push_back({d.info.id, d.pending, d.dirty || d.everWritten || d.lost});
    }
    ReleaseLocked();   // a rescan must not leave modules in direct mode
    std::vector<Dimm> found;
    std::string report;
    char buf[160];
    bool incomplete = false;

    for (NamedBus& nb : buses_) {
        SmbusBus& bus = *nb.bus;
        report += "bus " + nb.tag + " (" + bus.Name() + "): ";

        if (options_.allowRemap && options_.enableWrites) {
            std::string log;
            int n = ene::RemapModules(bus, &log, &incomplete);
            std::snprintf(buf, sizeof(buf), "remap %d module(s) ", n);
            report += buf + log;
        } else if (bus.ReadByte(ene::kDefaultAddress) >= 0) {
            report += "[module(s) at 0x77 not remapped: AllowRemap=0 or writes disabled] ";
        }

        for (uint8_t addr : ene::kDramAddresses) {
            if (found.size() >= proto::kMaxDimms)
                break;
            {
                // A busy bus must not look like an empty address.
                SmbusLock lock(bus);
                if (!lock.Held()) {
                    std::snprintf(buf, sizeof(buf), "0x%02X not checked: bus busy; ", addr);
                    report += buf;
                    incomplete = true;
                    continue;
                }
                if (!ene::Probe(bus, addr))
                    continue;
            }
            auto ctl = std::make_unique<ene::Controller>(bus, addr);
            std::string why;
            bool ok = ctl->Identify(options_.allowUnknownFirmware, &why);
            std::snprintf(buf, sizeof(buf), "0x%02X %s: %s; ", addr, ok ? "ok" : "skipped", why.c_str());
            report += buf;
            if (!ok) {
                if (why.compare(0, 10, "read error") == 0)
                    incomplete = true;   // an ENE controller is there but did not read
                continue;
            }

            Dimm d;
            d.info.index = static_cast<uint8_t>(found.size());
            d.info.ledCount = static_cast<uint8_t>(ctl->LedCount());
            std::snprintf(buf, sizeof(buf), "GSKILL_TZ5_%s_%02X", nb.tag.c_str(), addr);
            d.info.id = buf;
            std::snprintf(buf, sizeof(buf), "%s (DIMM %u)", options_.nameFormat.c_str(),
                          static_cast<unsigned>(found.size() + 1));
            d.info.name = buf;
            d.info.firmware = ctl->Firmware();
            d.bus = &bus;
            d.ctl = std::move(ctl);
            d.pending.assign(d.info.ledCount, ene::Rgb{});
            for (const Kept& k : kept) {
                if (k.id == d.info.id && k.pending.size() == d.pending.size()) {
                    d.pending = k.pending;
                    d.dirty = k.driven;
                }
            }
            found.push_back(std::move(d));
        }
        report += "\n";
    }
    std::snprintf(buf, sizeof(buf), "%zu DIMM controller(s) usable, writes %s", found.size(),
                  options_.enableWrites ? "ENABLED" : "disabled (dry run)");
    report += buf;
    if (incomplete)
        report += "; scan incomplete, will scan again";

    std::lock_guard<std::mutex> lock(mutex_);
    dimms_ = std::move(found);
    scanIncomplete_ = incomplete;
    return report;
}

bool DimmService::ScanIncomplete() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return scanIncomplete_;
}

std::vector<proto::DimmInfo> DimmService::Dimms() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<proto::DimmInfo> out;
    out.reserve(dimms_.size());
    for (const Dimm& d : dimms_)
        out.push_back(d.info);
    return out;
}

proto::Message DimmService::Handle(const proto::Message& req)
{
    using proto::Type;
    using proto::StatusCode;
    proto::Message reply;
    reply.type = Type::Status;

    switch (req.type) {
    case Type::Hello:
        reply.type = Type::HelloReply;
        reply.payload = proto::EncodeHelloReply(TZ5_VERSION_NUMBER, options_.enableWrites);
        return reply;

    case Type::ListDimms:
        reply.type = Type::DimmList;
        reply.payload = proto::EncodeDimmList(Dimms());
        return reply;

    case Type::SetColors: {
        uint8_t index;
        std::vector<proto::Color> colors;
        if (!proto::DecodeSetColors(req.payload, index, colors)) {
            reply.payload = proto::EncodeStatus(StatusCode::BadRequest);
            return reply;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        if (index >= dimms_.size()) {
            reply.payload = proto::EncodeStatus(StatusCode::NoSuchDimm);
            return reply;
        }
        Dimm& d = dimms_[index];
        // Fewer colours than LEDs: the rest keep their value; extra ones are ignored.
        for (size_t i = 0; i < colors.size() && i < d.pending.size(); ++i)
            d.pending[i] = {colors[i].r, colors[i].g, colors[i].b};
        d.dirty = true;
        reply.payload = proto::EncodeStatus(options_.enableWrites ? StatusCode::Ok : StatusCode::WritesDisabled);
        return reply;
    }

    case Type::Release:
        ReleaseAll();
        reply.payload = proto::EncodeStatus(StatusCode::Ok);
        return reply;

    default:
        reply.payload = proto::EncodeStatus(StatusCode::BadRequest);
        return reply;
    }
}

void DimmService::SetDirty(Dimm& d)
{
    std::lock_guard<std::mutex> lock(mutex_);
    d.dirty = true;
}

void DimmService::Flush()
{
    if (!options_.enableWrites)
        return;
    std::lock_guard<std::mutex> io(io_);
    for (Dimm& d : dimms_) {
        if (d.lost)
            RetryLost(d);
        else
            WriteFrame(d);
    }
}

void DimmService::WriteFrame(Dimm& d)
{
    std::vector<ene::Rgb> frame;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!d.dirty)
            return;
        d.dirty = false;
        frame = d.pending;
    }
    const bool incremental = d.everWritten && d.ctl->IsDirect();
    if (incremental && frame == d.written)
        return;   // nothing changed, keep the bus quiet

    bool ok = (d.ctl->IsDirect() || d.ctl->SetDirect(true)) &&
              d.ctl->SetColorsDirect(frame, incremental ? &d.written : nullptr);
    if (ok) {
        if (!d.everWritten && d.failures == 0)
            Log("first colour write to " + d.info.id);
        if (d.failures > 0)
            Log(d.info.id + ": colour writes work again");
        d.written = std::move(frame);
        d.everWritten = true;
        d.failures = 0;
        return;
    }

    // Some LEDs may show the new frame and some the old one: rewrite all of
    // them, and switch direct mode on again, on the next attempt.
    d.everWritten = false;
    d.ctl->ForgetState();
    SetDirty(d);
    if (++d.failures == 1)
        Log(d.info.id + ": colour write failed (bus error), retrying");
    if (d.failures >= kMaxFailures) {
        d.lost = true;
        d.retryIn = kRetryFlushes;
        char buf[160];
        std::snprintf(buf, sizeof(buf), "%s: %d colour writes failed in a row; pausing writes, checking again every %d frames",
                      d.info.id.c_str(), d.failures, kRetryFlushes);
        Log(buf);
    }
}

void DimmService::RetryLost(Dimm& d)
{
    if (--d.retryIn > 0)
        return;
    d.retryIn = kRetryFlushes;
    if (!ene::Probe(*d.bus, d.ctl->Address()))
        return;
    Log(d.info.id + ": answers again, resuming writes");
    d.lost = false;
    d.failures = 0;
    d.everWritten = false;
    d.ctl->ForgetState();
    SetDirty(d);   // write the latest frame
}

void DimmService::ReleaseAll()
{
    std::lock_guard<std::mutex> io(io_);
    ReleaseLocked();
}

void DimmService::ReleaseLocked()
{
    for (Dimm& d : dimms_) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            d.dirty = false;
        }
        if (options_.enableWrites && d.ctl && d.ctl->IsDirect() && !d.lost) {
            // Back to the module's own (saved) effect.
            if (!d.ctl->SetDirect(false))
                Log(d.info.id + ": could not hand the module back to its own effect (bus error)");
        }
        d.everWritten = false;
    }
}

std::string DimmService::Resync()
{
    std::lock_guard<std::mutex> io(io_);
    std::string report;
    if (options_.allowRemap && options_.enableWrites) {
        for (NamedBus& nb : buses_) {
            std::string log;
            int n = ene::RemapModules(*nb.bus, &log);
            char buf[64];
            std::snprintf(buf, sizeof(buf), "bus %s: remap %d module(s) ", nb.tag.c_str(), n);
            report += buf + log;
        }
    }
    int driven = 0;
    for (Dimm& d : dimms_) {
        const bool wasDriven = d.everWritten || d.lost;
        if (d.ctl)
            d.ctl->ForgetState();
        d.everWritten = false;
        d.failures = 0;
        d.lost = false;
        if (wasDriven) {
            SetDirty(d);
            ++driven;
        }
    }
    char buf[96];
    std::snprintf(buf, sizeof(buf), "%d of %zu DIMM(s) will get direct mode and their last frame again", driven,
                  dimms_.size());
    report += buf;
    return report;
}
