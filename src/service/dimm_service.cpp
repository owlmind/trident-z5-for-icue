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

std::string DimmService::Scan()
{
    std::lock_guard<std::mutex> lock(mutex_);
    dimms_.clear();
    std::string report;
    char buf[160];

    for (NamedBus& nb : buses_) {
        SmbusBus& bus = *nb.bus;
        report += "bus " + nb.tag + " (" + bus.Name() + "): ";

        if (options_.allowRemap && options_.enableWrites) {
            std::string log;
            int n = ene::RemapModules(bus, &log);
            std::snprintf(buf, sizeof(buf), "remap %d module(s) ", n);
            report += buf + log;
        } else if (bus.ReadByte(ene::kDefaultAddress) >= 0) {
            report += "[module(s) at 0x77 not remapped: AllowRemap=0 or writes disabled] ";
        }

        for (uint8_t addr : ene::kDramAddresses) {
            if (dimms_.size() >= proto::kMaxDimms)
                break;
            if (!ene::Probe(bus, addr))
                continue;
            auto ctl = std::make_unique<ene::Controller>(bus, addr);
            std::string why;
            bool ok = ctl->Identify(options_.allowUnknownFirmware, &why);
            std::snprintf(buf, sizeof(buf), "0x%02X %s: %s; ", addr, ok ? "ok" : "skipped", why.c_str());
            report += buf;
            if (!ok)
                continue;

            Dimm d;
            d.info.index = static_cast<uint8_t>(dimms_.size());
            d.info.ledCount = static_cast<uint8_t>(ctl->LedCount());
            std::snprintf(buf, sizeof(buf), "GSKILL_TZ5_%s_%02X", nb.tag.c_str(), addr);
            d.info.id = buf;
            std::snprintf(buf, sizeof(buf), "%s (DIMM %u)", options_.nameFormat.c_str(),
                          static_cast<unsigned>(dimms_.size() + 1));
            d.info.name = buf;
            d.info.firmware = ctl->Firmware();
            d.bus = &bus;
            d.ctl = std::move(ctl);
            d.pending.assign(d.info.ledCount, ene::Rgb{});
            dimms_.push_back(std::move(d));
        }
        report += "\n";
    }
    std::snprintf(buf, sizeof(buf), "%zu DIMM controller(s) usable, writes %s", dimms_.size(),
                  options_.enableWrites ? "ENABLED" : "disabled (dry run)");
    report += buf;
    return report;
}

std::vector<proto::DimmInfo> DimmService::Dimms() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<proto::DimmInfo> out;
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

void DimmService::Flush()
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (!options_.enableWrites)
        return;
    for (Dimm& d : dimms_) {
        if (!d.dirty)
            continue;
        d.dirty = false;
        if (d.everWritten && d.pending == d.written)
            continue;   // nothing changed, keep the bus quiet
        if (!d.ctl->IsDirect())
            d.ctl->SetDirect(true);
        d.ctl->SetColorsDirect(d.pending);
        if (!d.everWritten && log_)
            log_("first colour write to " + d.info.id);
        d.written = d.pending;
        d.everWritten = true;
    }
}

void DimmService::ReleaseAll()
{
    std::lock_guard<std::mutex> lock(mutex_);
    for (Dimm& d : dimms_) {
        d.dirty = false;
        if (options_.enableWrites && d.ctl && d.ctl->IsDirect())
            d.ctl->SetDirect(false);   // back to the module's own (saved) effect
        d.everWritten = false;
    }
}
