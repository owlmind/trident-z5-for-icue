// SPDX-License-Identifier: GPL-2.0-or-later
//
// Hardware-free tests for the portable code: ENE driver, pipe protocol and
// the service core. Build and run: see CMakeLists.txt (target tz5_tests).
#include "../src/common/protocol.h"
#include "../src/service/dimm_service.h"
#include "../src/service/ene_dram.h"
#include "../src/plugin/led_mapping.h"
#include "fake_ene_bus.h"

#include <atomic>
#include <cstdio>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failed = 0;
int g_checks = 0;

#define CHECK(cond)                                                                 \
    do {                                                                            \
        ++g_checks;                                                                 \
        if (!(cond)) {                                                              \
            ++g_failed;                                                             \
            std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
        }                                                                           \
    } while (0)

std::vector<std::pair<const char*, std::function<void()>>>& Tests()
{
    static std::vector<std::pair<const char*, std::function<void()>>> t;
    return t;
}

struct Reg {
    Reg(const char* n, std::function<void()> f) { Tests().emplace_back(n, std::move(f)); }
};
#define TEST(name) \
    void name();   \
    Reg reg_##name(#name, name); \
    void name()

struct Rig {
    FakeEneBus* bus;
    std::unique_ptr<DimmService> svc;
};

Rig MakeService(std::function<void(FakeEneBus&)> setup, ServiceOptions opt)
{
    auto bus = std::make_unique<FakeEneBus>();
    setup(*bus);
    Rig rig;
    rig.bus = bus.get();
    std::vector<NamedBus> buses;
    buses.push_back({"piix4_0", std::move(bus)});
    rig.svc = std::make_unique<DimmService>(std::move(buses), opt);
    return rig;
}

proto::Message Req(proto::Type t, std::vector<uint8_t> payload = {})
{
    proto::Message m;
    m.type = t;
    m.payload = std::move(payload);
    return m;
}

// ---------------------------------------------------------------- ENE driver

TEST(ProbeAcceptsEneAndRejectsOthers)
{
    FakeEneBus bus;
    bus.Add(0x70, "AUDA0-E6K5-0101", 8);
    bus.AddOther(0x71);
    CHECK(ene::Probe(bus, 0x70));
    CHECK(!ene::Probe(bus, 0x71));
    CHECK(!ene::Probe(bus, 0x72));
    CHECK(bus.writes.empty());   // probing is read-only
}

TEST(IdentifyKnownFirmware)
{
    FakeEneBus bus;
    bus.Add(0x70, "AUDA0-E6K5-0101", 8);
    ene::Controller c(bus, 0x70);
    std::string why;
    CHECK(c.Identify(false, &why));
    CHECK(c.Firmware() == "AUDA0-E6K5-0101");
    CHECK(c.Gen() == ene::Generation::V2);
    CHECK(c.LedCount() == 8);
    CHECK(bus.LightingWrites() == 0);   // only register-pointer writes
}

TEST(IdentifyRejectsUnknownFirmwareByDefault)
{
    FakeEneBus bus;
    bus.Add(0x70, "SOMETHING-NEW", 8);
    ene::Controller c(bus, 0x70);
    std::string why;
    CHECK(!c.Identify(false, &why));
    CHECK(why.find("unknown ENE firmware") != std::string::npos);
    ene::Controller c2(bus, 0x70);
    CHECK(c2.Identify(true, &why));
    CHECK(c2.Gen() == ene::Generation::V2);   // 8 LEDs do not fit V1
}

TEST(IdentifyRejectsMicron)
{
    FakeEneBus bus;
    auto& m = bus.Add(0x70, "AUDA0-E6K5-0101", 8);
    std::memcpy(&m.mem[0x1030], "Micron", 7);
    ene::Controller c(bus, 0x70);
    CHECK(!c.Identify(true, nullptr));
}

TEST(IdentifyClampsLedCount)
{
    FakeEneBus bus;
    bus.Add(0x70, "DIMM_LED-0102", 12);
    ene::Controller c(bus, 0x70);
    CHECK(c.Identify(false, nullptr));
    CHECK(c.LedCount() == 5);
}

TEST(DirectColorsAreWrittenRbgInBlocksOfThree)
{
    FakeEneBus bus;
    auto& m = bus.Add(0x70, "AUDA0-E6K5-0101", 2);
    ene::Controller c(bus, 0x70);
    CHECK(c.Identify(false, nullptr));
    c.SetDirect(true);
    CHECK(m.mem[0x8020] == 1);
    CHECK(m.mem[0x80A0] == 1);
    c.SetColorsDirect({{10, 20, 30}, {40, 50, 60}});
    const uint8_t expect[] = {10, 30, 20, 40, 60, 50};
    CHECK(std::memcmp(&m.mem[0x8100], expect, 6) == 0);
    for (const auto& w : bus.writes)
        if (w.command == 0x03)
            CHECK(w.data.size() <= 3);
}

TEST(DirectColorsFallBackToByteWrites)
{
    FakeEneBus bus;
    auto& m = bus.Add(0x70, "DIMM_LED-0102", 2);
    bus.blockResult = -1;
    ene::Controller c(bus, 0x70);
    CHECK(c.Identify(false, nullptr));
    c.SetColorsDirect({{1, 2, 3}, {4, 5, 6}});
    const uint8_t expect[] = {1, 3, 2, 4, 6, 5};
    CHECK(std::memcmp(&m.mem[0x8000], expect, 6) == 0);
}

TEST(WrongColorCountIsIgnored)
{
    FakeEneBus bus;
    bus.Add(0x70, "AUDA0-E6K5-0101", 3);
    ene::Controller c(bus, 0x70);
    CHECK(c.Identify(false, nullptr));
    size_t before = bus.writes.size();
    c.SetColorsDirect({{1, 2, 3}});
    CHECK(bus.writes.size() == before);
}

TEST(RemapMovesStackedModules)
{
    FakeEneBus bus;
    bus.Add(0x77, "AUDA0-E6K5-0101", 8);
    bus.StackAt77("AUDA0-E6K5-0101", 8);
    std::string log;
    CHECK(ene::RemapModules(bus, &log) == 2);
    CHECK(bus.At(0x70) != nullptr);
    CHECK(bus.At(0x71) != nullptr);
    CHECK(bus.At(0x77) == nullptr);
}

// ------------------------------------------------------------------ protocol

TEST(ProtocolRoundTrip)
{
    std::vector<proto::DimmInfo> dimms = {{0, 8, "GSKILL_TZ5_piix4_0_70", "Z5 (DIMM 1)", "AUDA0-E6K5-0101"},
                                          {1, 8, "GSKILL_TZ5_piix4_0_71", "Z5 (DIMM 2)", "AUDA0-E6K5-0101"}};
    proto::Message m{proto::Type::DimmList, proto::EncodeDimmList(dimms)};
    auto wire = proto::Encode(m);
    proto::Message back;
    CHECK(proto::Decode(wire.data(), wire.size(), back));
    CHECK(back.type == proto::Type::DimmList);
    std::vector<proto::DimmInfo> out;
    CHECK(proto::DecodeDimmList(back.payload, out));
    CHECK(out.size() == 2 && out[1].id == "GSKILL_TZ5_piix4_0_71" && out[1].ledCount == 8);

    uint8_t idx;
    std::vector<proto::Color> colors;
    CHECK(proto::DecodeSetColors(proto::EncodeSetColors(1, {{1, 2, 3}, {4, 5, 6}}), idx, colors));
    CHECK(idx == 1 && colors.size() == 2 && colors[1].b == 6);
}

TEST(ProtocolRejectsGarbage)
{
    proto::Message m;
    uint8_t junk[16] = {1, 2, 3};
    CHECK(!proto::Decode(junk, sizeof(junk), m));
    auto wire = proto::Encode({proto::Type::Hello, {}});
    wire.push_back(0);   // length mismatch
    CHECK(!proto::Decode(wire.data(), wire.size(), m));
    uint8_t idx;
    std::vector<proto::Color> colors;
    CHECK(!proto::DecodeSetColors({0, 2, 1, 2, 3}, idx, colors));   // truncated
    CHECK(!proto::DecodeSetColors({0, 200}, idx, colors));          // too many LEDs
    std::vector<proto::DimmInfo> dimms;
    CHECK(!proto::DecodeDimmList({1, 0, 8, 50}, dimms));            // string overruns
}

// -------------------------------------------------------------- service core

TEST(ServiceDryRunNeverWritesLighting)
{
    ServiceOptions opt;   // writes disabled by default
    auto rig = MakeService([](FakeEneBus& b) { b.Add(0x70, "AUDA0-E6K5-0101", 8); }, opt);
    std::string report = rig.svc->Scan();
    CHECK(rig.svc->Dimms().size() == 1);
    CHECK(report.find("dry run") != std::string::npos);

    auto reply = rig.svc->Handle(Req(proto::Type::SetColors, proto::EncodeSetColors(0, {{255, 0, 0}})));
    proto::StatusCode code;
    CHECK(proto::DecodeStatus(reply.payload, code) && code == proto::StatusCode::WritesDisabled);
    rig.svc->Flush();
    rig.svc->ReleaseAll();
    CHECK(rig.bus->LightingWrites() == 0);
}

TEST(ServiceDoesNotRemapWithoutOptIn)
{
    ServiceOptions opt;
    opt.enableWrites = true;
    auto rig = MakeService(
        [](FakeEneBus& b) {
            b.Add(0x77, "AUDA0-E6K5-0101", 8);
            b.StackAt77("AUDA0-E6K5-0101", 8);
        },
        opt);
    std::string report = rig.svc->Scan();
    CHECK(report.find("not remapped") != std::string::npos);
    CHECK(rig.bus->At(0x70) == nullptr);
    CHECK(rig.bus->LightingWrites() == 0);
}

TEST(ServiceRemapsWithOptIn)
{
    ServiceOptions opt;
    opt.enableWrites = true;
    opt.allowRemap = true;
    auto rig = MakeService(
        [](FakeEneBus& b) {
            b.Add(0x77, "AUDA0-E6K5-0101", 8);
            b.StackAt77("AUDA0-E6K5-0101", 8);
        },
        opt);
    rig.svc->Scan();
    CHECK(rig.svc->Dimms().size() == 2);
}

TEST(ServiceWritesLatestFrameAndSkipsDuplicates)
{
    ServiceOptions opt;
    opt.enableWrites = true;
    auto rig = MakeService([](FakeEneBus& b) { b.Add(0x70, "AUDA0-E6K5-0101", 2); }, opt);
    rig.svc->Scan();
    auto* m = rig.bus->At(0x70);

    rig.svc->Handle(Req(proto::Type::SetColors, proto::EncodeSetColors(0, {{1, 1, 1}, {1, 1, 1}})));
    rig.svc->Handle(Req(proto::Type::SetColors, proto::EncodeSetColors(0, {{9, 8, 7}, {6, 5, 4}})));
    rig.svc->Flush();
    CHECK(m->mem[0x8020] == 1);
    const uint8_t expect[] = {9, 7, 8, 6, 4, 5};
    CHECK(std::memcmp(&m->mem[0x8100], expect, 6) == 0);

    size_t before = rig.bus->writes.size();
    rig.svc->Handle(Req(proto::Type::SetColors, proto::EncodeSetColors(0, {{9, 8, 7}, {6, 5, 4}})));
    rig.svc->Flush();
    CHECK(rig.bus->writes.size() == before);   // unchanged frame, bus stays quiet

    auto reply = rig.svc->Handle(Req(proto::Type::Release));
    CHECK(m->mem[0x8020] == 0);
    proto::StatusCode code;
    CHECK(proto::DecodeStatus(reply.payload, code) && code == proto::StatusCode::Ok);
}

TEST(ServiceRejectsBadIndex)
{
    ServiceOptions opt;
    opt.enableWrites = true;
    auto rig = MakeService([](FakeEneBus& b) { b.Add(0x70, "AUDA0-E6K5-0101", 2); }, opt);
    rig.svc->Scan();
    auto reply = rig.svc->Handle(Req(proto::Type::SetColors, proto::EncodeSetColors(5, {{1, 2, 3}})));
    proto::StatusCode code;
    CHECK(proto::DecodeStatus(reply.payload, code) && code == proto::StatusCode::NoSuchDimm);
}

TEST(ServiceNeverSavesToFlash)
{
    ServiceOptions opt;
    opt.enableWrites = true;
    auto rig = MakeService([](FakeEneBus& b) { b.Add(0x70, "AUDA0-E6K5-0101", 2); }, opt);
    rig.svc->Scan();
    rig.svc->Handle(Req(proto::Type::SetColors, proto::EncodeSetColors(0, {{1, 2, 3}, {4, 5, 6}})));
    rig.svc->Flush();
    rig.svc->ReleaseAll();
    for (const auto& w : rig.bus->writes)
        CHECK(!(w.command == 0x01 && !w.data.empty() && w.data[0] == 0xAA));
}

// ------------------------------------------------- bus safety and recovery

// Frame helper: n LEDs of one colour.
std::vector<proto::Color> Frame(int n, uint8_t r, uint8_t g, uint8_t b)
{
    return std::vector<proto::Color>(static_cast<size_t>(n), proto::Color{r, g, b});
}

bool SetColors(DimmService& svc, uint8_t index, const std::vector<proto::Color>& colors)
{
    auto reply = svc.Handle(Req(proto::Type::SetColors, proto::EncodeSetColors(index, colors)));
    proto::StatusCode code;
    return proto::DecodeStatus(reply.payload, code) && code == proto::StatusCode::Ok;
}

TEST(RegisterAccessKeepsTheBusLockedFromPointerToData)
{
    FakeEneBus bus;
    bus.Add(0x70, "AUDA0-E6K5-0101", 2);
    ene::Controller c(bus, 0x70);
    CHECK(c.Identify(false, nullptr));
    CHECK(c.SetDirect(true));
    CHECK(c.SetColorsDirect({{1, 2, 3}, {4, 5, 6}}));
    CHECK(bus.readsOutsidePointerLock == 0);
    for (size_t i = 0; i < bus.writes.size(); ++i) {
        CHECK(bus.writes[i].epoch != 0);
        // A data write right after a pointer write is part of the same hold.
        if (bus.writes[i].command == 0x00 && i + 1 < bus.writes.size() && bus.writes[i + 1].command != 0x00)
            CHECK(bus.writes[i + 1].epoch == bus.writes[i].epoch);
    }
}

TEST(FailedPointerWriteSendsNoData)
{
    FakeEneBus bus;
    auto& m = bus.Add(0x70, "AUDA0-E6K5-0101", 2);
    ene::Controller c(bus, 0x70);
    CHECK(c.Identify(false, nullptr));
    // The pointer write to the apply register fails: the 0x01 data byte
    // must not go out (it would land on 0x8021, the mode register).
    bus.failIf = [](const FakeEneBus::Write& w) { return w.command == 0x00 && w.data == std::vector<uint8_t>{0x80, 0xA0}; };
    size_t before = bus.writes.size();
    CHECK(!c.SetDirect(true));
    CHECK(!c.IsDirect());
    CHECK(m.mem[0x8021] == 0);
    size_t dataWrites = 0;
    for (size_t i = before; i < bus.writes.size(); ++i)
        if (bus.writes[i].command == 0x01)
            ++dataWrites;
    CHECK(dataWrites == 1);   // only the 0x8020 write, whose pointer worked
    bus.failIf = nullptr;
    CHECK(c.SetDirect(true));
    CHECK(c.IsDirect() && m.mem[0x80A0] == 1);
}

TEST(ReadErrorsFailIdentify)
{
    FakeEneBus bus;
    bus.Add(0x70, "AUDA0-E6K5-0101", 8);
    bus.failIf = [](const FakeEneBus::Write& w) { return w.command == 0x00 && w.data == std::vector<uint8_t>{0x10, 0x05}; };
    ene::Controller c(bus, 0x70);
    std::string why;
    CHECK(!c.Identify(false, &why));
    CHECK(why.find("read error") != std::string::npos);
}

TEST(BusyBusIsAnErrorNotAWait)
{
    FakeEneBus bus;
    bus.Add(0x70, "AUDA0-E6K5-0101", 2);
    ene::Controller c(bus, 0x70);
    CHECK(c.Identify(false, nullptr));
    bus.lockFails = true;
    size_t before = bus.writes.size();
    CHECK(!c.SetDirect(true));
    CHECK(c.ReadReg(0x1000) < 0);
    CHECK(bus.writes.size() == before);
}

TEST(ByteFallbackSelectsTheRegisterAgain)
{
    FakeEneBus bus;
    bus.Add(0x70, "DIMM_LED-0102", 1);
    ene::Controller c(bus, 0x70);
    CHECK(c.Identify(false, nullptr));
    bus.blockResult = -1;
    size_t before = bus.writes.size();
    CHECK(c.SetColorsDirect({{1, 2, 3}}));
    // pointer, failed block, pointer again, three bytes
    CHECK(bus.writes.size() - before == 6);
    CHECK(bus.writes[before + 2].command == 0x00);
}

TEST(ReservedAddressesAreNeverTouched)
{
    FakeEneBus bus;
    bus.Add(0x4F, "AUDA0-E6K5-0101", 8);   // answers like ENE, but 0x48..0x4F is the DDR5 PMIC range
    bus.Add(0x50, "AUDA0-E6K5-0101", 8);
    CHECK(!ene::Probe(bus, 0x4F));
    ene::Controller pmic(bus, 0x4F);
    CHECK(!pmic.Identify(true, nullptr));
    CHECK(!pmic.WriteReg(0x8020, 1));
    ene::Controller spd(bus, 0x50);
    CHECK(!spd.WriteReg(0x8020, 1));
    CHECK(bus.writes.empty());
    for (uint8_t a : ene::kDramAddresses)
        CHECK(!ene::IsReservedAddress(a));
}

TEST(ScanSkipsReservedAddresses)
{
    ServiceOptions opt;
    auto rig = MakeService([](FakeEneBus& b) { b.Add(0x4F, "AUDA0-E6K5-0101", 8); }, opt);
    rig.svc->Scan();
    CHECK(rig.svc->Dimms().empty());
    CHECK(rig.bus->writes.empty());
}

TEST(OnlyChangedLedsAreWritten)
{
    ServiceOptions opt;
    opt.enableWrites = true;
    auto rig = MakeService([](FakeEneBus& b) { b.Add(0x70, "AUDA0-E6K5-0101", 4); }, opt);
    rig.svc->Scan();
    auto* m = rig.bus->At(0x70);
    CHECK(SetColors(*rig.svc, 0, Frame(4, 10, 20, 30)));
    rig.svc->Flush();
    size_t before = rig.bus->writes.size();
    auto frame = Frame(4, 10, 20, 30);
    frame[2] = {1, 2, 3};
    CHECK(SetColors(*rig.svc, 0, frame));
    rig.svc->Flush();
    CHECK(rig.bus->writes.size() - before == 2);   // one pointer write, one 3-byte block
    CHECK(m->mem[0x8106] == 1 && m->mem[0x8107] == 3 && m->mem[0x8108] == 2);
    CHECK(m->mem[0x8100] == 10);
}

TEST(FailingDimmIsPausedAndResumedWhenItAnswersAgain)
{
    ServiceOptions opt;
    opt.enableWrites = true;
    auto rig = MakeService([](FakeEneBus& b) { b.Add(0x70, "AUDA0-E6K5-0101", 2); }, opt);
    rig.svc->Scan();
    auto* m = rig.bus->At(0x70);
    std::vector<std::string> log;
    rig.svc->SetLogger([&](const std::string& s) { log.push_back(s); });

    CHECK(SetColors(*rig.svc, 0, Frame(2, 1, 1, 1)));
    rig.svc->Flush();
    rig.bus->dead.insert(0x70);   // e.g. the module went away
    CHECK(SetColors(*rig.svc, 0, Frame(2, 2, 2, 2)));
    for (int i = 0; i < DimmService::kMaxFailures; ++i)
        rig.svc->Flush();
    size_t before = rig.bus->writes.size();
    for (int i = 0; i < DimmService::kRetryFlushes - 1; ++i)
        rig.svc->Flush();
    CHECK(rig.bus->writes.size() == before);   // paused: no writes, only an occasional probe (reads)

    rig.bus->dead.clear();
    m->mem[0x8020] = 0;   // it came back in its own effect mode
    CHECK(SetColors(*rig.svc, 0, Frame(2, 9, 9, 9)));
    rig.svc->Flush();     // retry probe succeeds
    rig.svc->Flush();     // latest frame written, direct mode switched on again
    CHECK(m->mem[0x8020] == 1);
    CHECK(m->mem[0x8100] == 9 && m->mem[0x8103] == 9);
    bool pausedLogged = false, backLogged = false;
    for (const auto& l : log) {
        pausedLogged |= l.find("pausing writes") != std::string::npos;
        backLogged |= l.find("answers again") != std::string::npos;
    }
    CHECK(pausedLogged && backLogged);
}

TEST(ResyncAfterResumeRestoresDirectModeAndFrame)
{
    ServiceOptions opt;
    opt.enableWrites = true;
    auto rig = MakeService([](FakeEneBus& b) { b.Add(0x70, "AUDA0-E6K5-0101", 2); }, opt);
    rig.svc->Scan();
    auto* m = rig.bus->At(0x70);
    CHECK(SetColors(*rig.svc, 0, Frame(2, 7, 8, 9)));
    rig.svc->Flush();
    // Power loss (hibernate): volatile registers are back to defaults.
    std::memset(&m->mem[0x8000], 0, 0x200);
    rig.svc->Resync();
    rig.svc->Flush();   // no new frame from iCUE needed
    CHECK(m->mem[0x8020] == 1 && m->mem[0x80A0] == 1);
    const uint8_t expect[] = {7, 9, 8, 7, 9, 8};
    CHECK(std::memcmp(&m->mem[0x8100], expect, 6) == 0);
}

TEST(ResyncLeavesUndrivenDimmsAlone)
{
    ServiceOptions opt;
    opt.enableWrites = true;
    auto rig = MakeService([](FakeEneBus& b) { b.Add(0x70, "AUDA0-E6K5-0101", 2); }, opt);
    rig.svc->Scan();
    rig.svc->Resync();
    rig.svc->Flush();
    CHECK(rig.bus->LightingWrites() == 0);
}

TEST(RescanFindsModuleThatWasNotReadyAtStart)
{
    ServiceOptions opt;
    auto rig = MakeService([](FakeEneBus& b) { b.dead.insert(0x70); b.Add(0x70, "AUDA0-E6K5-0101", 8); }, opt);
    rig.svc->Scan();
    CHECK(rig.svc->Dimms().empty());
    rig.bus->dead.clear();
    rig.svc->Scan();
    CHECK(rig.svc->Dimms().size() == 1);
}

TEST(RescanReleasesDimmsFirst)
{
    ServiceOptions opt;
    opt.enableWrites = true;
    auto rig = MakeService([](FakeEneBus& b) { b.Add(0x70, "AUDA0-E6K5-0101", 2); }, opt);
    rig.svc->Scan();
    CHECK(SetColors(*rig.svc, 0, Frame(2, 1, 2, 3)));
    rig.svc->Flush();
    CHECK(rig.bus->At(0x70)->mem[0x8020] == 1);
    rig.svc->Scan();
    CHECK(rig.bus->At(0x70)->mem[0x8020] == 0);
}

TEST(PipeRequestsRunWhileTheBusIsBusy)
{
    // The pipe side and the writer thread at the same time (run the tests
    // under -fsanitize=thread to check the locking).
    ServiceOptions opt;
    opt.enableWrites = true;
    auto rig = MakeService([](FakeEneBus& b) { b.Add(0x70, "AUDA0-E6K5-0101", 8); b.Add(0x71, "AUDA0-E6K5-0101", 8); }, opt);
    rig.svc->Scan();
    std::atomic<bool> stop{false};
    std::thread writer([&] {
        int n = 0;
        while (!stop) {
            rig.svc->Flush();
            if (++n % 50 == 0)
                rig.svc->Resync();
        }
    });
    int ok = 0;
    for (int i = 0; i < 2000; ++i) {
        uint8_t v = static_cast<uint8_t>(i);
        ok += SetColors(*rig.svc, static_cast<uint8_t>(i % 2), Frame(8, v, v, v)) ? 1 : 0;
        if (i % 500 == 0)
            rig.svc->Handle(Req(proto::Type::Release));
        if (i % 100 == 0)
            CHECK(rig.svc->Dimms().size() == 2);
    }
    stop = true;
    writer.join();
    CHECK(ok == 2000);
}

TEST(RemapSkipsEmptySlots)
{
    // Two sticks in the usual slots 1 and 3; slots 0 and 2 are empty.
    FakeEneBus bus;
    bus.Add(0x77, "AUDA0-E6K5-0101", 8).physSlot = 1;
    bus.StackAt77("AUDA0-E6K5-0101", 8, 3);
    std::string log;
    bool incomplete = false;
    CHECK(ene::RemapModules(bus, &log, &incomplete) == 2);
    CHECK(!incomplete);
    CHECK(bus.At(0x77) == nullptr);
    CHECK(bus.At(0x71) != nullptr && bus.At(0x71)->physSlot == 1);
    CHECK(bus.At(0x73) != nullptr && bus.At(0x73)->physSlot == 3);
    CHECK(bus.At(0x70) == nullptr && bus.At(0x72) == nullptr);
}

TEST(ScanWithBusyBusIsIncomplete)
{
    ServiceOptions opt;
    opt.enableWrites = true;
    auto rig = MakeService([](FakeEneBus& b) {
        b.Add(0x70, "AUDA0-E6K5-0101", 2);
        b.Add(0x71, "AUDA0-E6K5-0101", 2);
    }, opt);
    rig.bus->lockFails = true;
    std::string report = rig.svc->Scan();
    CHECK(rig.svc->Dimms().empty());
    CHECK(rig.svc->ScanIncomplete());
    CHECK(report.find("bus busy") != std::string::npos);

    rig.bus->lockFails = false;
    rig.svc->Scan();
    CHECK(rig.svc->Dimms().size() == 2);
    CHECK(!rig.svc->ScanIncomplete());
}

TEST(ScanWithUnreadableControllerIsIncomplete)
{
    ServiceOptions opt;
    opt.enableWrites = true;
    auto rig = MakeService([](FakeEneBus& b) {
        b.Add(0x70, "AUDA0-E6K5-0101", 2);
        b.Add(0x71, "AUDA0-E6K5-0101", 2);
    }, opt);
    // 0x71 answers the probe but its register-pointer writes fail.
    rig.bus->failIf = [](const FakeEneBus::Write& w) { return w.addr == 0x71; };
    rig.svc->Scan();
    CHECK(rig.svc->Dimms().size() == 1);
    CHECK(rig.svc->ScanIncomplete());
}

TEST(RescanKeepsFrameOfDrivenDimm)
{
    ServiceOptions opt;
    opt.enableWrites = true;
    auto rig = MakeService([](FakeEneBus& b) { b.Add(0x70, "AUDA0-E6K5-0101", 2); }, opt);
    rig.svc->Scan();
    rig.svc->Handle(Req(proto::Type::SetColors, proto::EncodeSetColors(0, {{9, 8, 7}, {6, 5, 4}})));
    rig.svc->Flush();
    auto* m = rig.bus->At(0x70);
    CHECK(m->mem[0x8020] == 1);

    rig.svc->Scan();               // releases the module...
    CHECK(m->mem[0x8020] == 0);
    std::memset(&m->mem[0x8100], 0, 6);
    rig.svc->Flush();              // ...and the kept frame goes out again
    CHECK(m->mem[0x8020] == 1);
    CHECK(m->mem[0x8100] == 9 && m->mem[0x8101] == 7 && m->mem[0x8102] == 8);
    CHECK(m->mem[0x8103] == 6 && m->mem[0x8104] == 4 && m->mem[0x8105] == 5);
}

TEST(RescanLeavesUndrivenDimmAlone)
{
    ServiceOptions opt;
    opt.enableWrites = true;
    auto rig = MakeService([](FakeEneBus& b) { b.Add(0x70, "AUDA0-E6K5-0101", 2); }, opt);
    rig.svc->Scan();
    rig.svc->Scan();
    rig.svc->Flush();
    CHECK(rig.bus->LightingWrites() == 0);
}

TEST(RemapStopsOnBusError)
{
    FakeEneBus bus;
    bus.Add(0x77, "AUDA0-E6K5-0101", 8);
    bus.StackAt77("AUDA0-E6K5-0101", 8);
    bus.failIf = [](const FakeEneBus::Write& w) { return w.command == 0x00 && w.data == std::vector<uint8_t>{0x80, 0xF9}; };
    std::string log;
    CHECK(ene::RemapModules(bus, &log) == 0);
    CHECK(log.find("bus error") != std::string::npos);
    CHECK(bus.At(0x77) != nullptr && bus.At(0x70) == nullptr);
}

// --------------------------------------------------------------- LED mapping

TEST(LedIdsRoundTrip)
{
    led::Layout layout{3, 8};
    CHECK(led::IdFor(layout, 0) == 0x30001);
    CHECK(led::IndexFor(layout, 0x30008) == 7);
    CHECK(led::IndexFor(layout, 0x30009) == -1);
    CHECK(led::IndexFor(layout, 0x40001) == -1);
}

TEST(LedBaseShiftsIds)
{
    led::Layout layout{0, 8, 267};
    CHECK(led::IdFor(layout, 0) == 267);
    CHECK(led::IndexFor(layout, 274) == 7);
    CHECK(led::IndexFor(layout, 266) == -1);
}

TEST(LedColorsMapToIndices)
{
    led::Layout layout{3, 3};
    std::vector<led::InColor> in = {{0x30003, 300, -5, 7}, {0x30001, 1, 2, 3}, {0x12345, 9, 9, 9}};
    std::vector<proto::Color> out(3);
    CHECK(led::Apply(layout, in.data(), static_cast<int>(in.size()), out));
    CHECK(out[0].r == 1 && out[2].r == 255 && out[2].g == 0 && out[2].b == 7);
    CHECK(!led::Apply(layout, in.data() + 2, 1, out));   // nothing of ours
}

} // namespace

int main()
{
    for (auto& t : Tests()) {
        int before = g_failed;
        t.second();
        std::printf("%s %s\n", g_failed == before ? "ok  " : "FAIL", t.first);
    }
    std::printf("%zu tests, %d checks, %d failed\n", Tests().size(), g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
