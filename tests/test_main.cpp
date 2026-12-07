// SPDX-License-Identifier: GPL-2.0-or-later
//
// Hardware-free tests for the portable code: ENE driver, pipe protocol and
// the service core. Build and run: see CMakeLists.txt (target tz5_tests).
#include "../src/common/protocol.h"
#include "../src/service/dimm_service.h"
#include "../src/service/ene_dram.h"
#include "../src/plugin/led_mapping.h"
#include "fake_ene_bus.h"

#include <cstdio>
#include <functional>
#include <string>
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
