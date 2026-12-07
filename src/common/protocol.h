// SPDX-License-Identifier: GPL-2.0-or-later
//
// Messages between the iCUE plugin (client, runs as the logged-in user) and
// tz5svc (server, runs as LocalSystem) over the named pipe kPipeName.
//
// Every message is one pipe message: a 12-byte header followed by the
// payload. Integers are little-endian. Every request gets exactly one reply.
// The service only ever exposes "set the colours of DIMM n"; there is no
// generic SMBus access over the pipe.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace proto {

constexpr const char* kPipeName = "\\\\.\\pipe\\tz5-icue-v1";
constexpr uint32_t kMagic = 0x5A354754;   // "TG5Z"
constexpr uint16_t kVersion = 1;
constexpr size_t kHeaderSize = 12;
constexpr size_t kMaxMessage = 4096;
constexpr int kMaxLeds = 16;
constexpr int kMaxDimms = 8;

enum class Type : uint16_t {
    Hello = 1,        // -> HelloReply
    ListDimms = 2,    // -> DimmList
    SetColors = 3,    // SetColorsRequest -> Status
    Release = 4,      // -> Status; all DIMMs go back to their own effect
    HelloReply = 101,
    DimmList = 102,
    Status = 103,
};

enum class StatusCode : uint8_t { Ok = 0, BadRequest = 1, NoSuchDimm = 2, WritesDisabled = 3, IoError = 4 };

struct Color {
    uint8_t r = 0, g = 0, b = 0;
};

struct DimmInfo {
    uint8_t index = 0;
    uint8_t ledCount = 0;
    std::string id;         // stable, e.g. "GSKILL_TZ5_piix4_0_70" (<= 47 chars)
    std::string name;       // shown in iCUE
    std::string firmware;   // ENE firmware string
};

struct Message {
    Type type = Type::Hello;
    std::vector<uint8_t> payload;
};

// Framing.
std::vector<uint8_t> Encode(const Message& m);
bool Decode(const uint8_t* data, size_t size, Message& out);

// Payloads.
std::vector<uint8_t> EncodeHelloReply(uint32_t serviceVersion, bool writesEnabled);
bool DecodeHelloReply(const std::vector<uint8_t>& p, uint32_t& serviceVersion, bool& writesEnabled);

std::vector<uint8_t> EncodeDimmList(const std::vector<DimmInfo>& dimms);
bool DecodeDimmList(const std::vector<uint8_t>& p, std::vector<DimmInfo>& out);

std::vector<uint8_t> EncodeSetColors(uint8_t index, const std::vector<Color>& colors);
bool DecodeSetColors(const std::vector<uint8_t>& p, uint8_t& index, std::vector<Color>& colors);

std::vector<uint8_t> EncodeStatus(StatusCode code);
bool DecodeStatus(const std::vector<uint8_t>& p, StatusCode& code);

} // namespace proto
