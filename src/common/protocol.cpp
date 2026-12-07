// SPDX-License-Identifier: GPL-2.0-or-later
#include "protocol.h"

namespace proto {
namespace {

void Put16(std::vector<uint8_t>& v, uint16_t x)
{
    v.push_back(static_cast<uint8_t>(x));
    v.push_back(static_cast<uint8_t>(x >> 8));
}

void Put32(std::vector<uint8_t>& v, uint32_t x)
{
    for (int i = 0; i < 4; ++i)
        v.push_back(static_cast<uint8_t>(x >> (8 * i)));
}

uint32_t Get32(const uint8_t* p)
{
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

uint16_t Get16(const uint8_t* p)
{
    return static_cast<uint16_t>(p[0] | p[1] << 8);
}

// Length-prefixed string, at most 255 bytes.
void PutStr(std::vector<uint8_t>& v, const std::string& s)
{
    size_t n = s.size() > 255 ? 255 : s.size();
    v.push_back(static_cast<uint8_t>(n));
    v.insert(v.end(), s.begin(), s.begin() + static_cast<std::ptrdiff_t>(n));
}

bool GetStr(const std::vector<uint8_t>& p, size_t& pos, std::string& out)
{
    if (pos >= p.size())
        return false;
    size_t n = p[pos++];
    if (pos + n > p.size())
        return false;
    out.assign(reinterpret_cast<const char*>(&p[pos]), n);
    pos += n;
    return true;
}

} // namespace

std::vector<uint8_t> Encode(const Message& m)
{
    std::vector<uint8_t> v;
    v.reserve(kHeaderSize + m.payload.size());
    Put32(v, kMagic);
    Put16(v, kVersion);
    Put16(v, static_cast<uint16_t>(m.type));
    Put32(v, static_cast<uint32_t>(m.payload.size()));
    v.insert(v.end(), m.payload.begin(), m.payload.end());
    return v;
}

bool Decode(const uint8_t* data, size_t size, Message& out)
{
    if (!data || size < kHeaderSize || size > kMaxMessage)
        return false;
    if (Get32(data) != kMagic || Get16(data + 4) != kVersion)
        return false;
    uint32_t len = Get32(data + 8);
    if (len != size - kHeaderSize)
        return false;
    out.type = static_cast<Type>(Get16(data + 6));
    out.payload.assign(data + kHeaderSize, data + size);
    return true;
}

std::vector<uint8_t> EncodeHelloReply(uint32_t serviceVersion, bool writesEnabled)
{
    std::vector<uint8_t> v;
    Put32(v, serviceVersion);
    v.push_back(writesEnabled ? 1 : 0);
    return v;
}

bool DecodeHelloReply(const std::vector<uint8_t>& p, uint32_t& serviceVersion, bool& writesEnabled)
{
    if (p.size() != 5)
        return false;
    serviceVersion = Get32(p.data());
    writesEnabled = p[4] != 0;
    return true;
}

std::vector<uint8_t> EncodeDimmList(const std::vector<DimmInfo>& dimms)
{
    std::vector<uint8_t> v;
    size_t n = dimms.size() > kMaxDimms ? kMaxDimms : dimms.size();
    v.push_back(static_cast<uint8_t>(n));
    for (size_t i = 0; i < n; ++i) {
        v.push_back(dimms[i].index);
        v.push_back(dimms[i].ledCount);
        PutStr(v, dimms[i].id);
        PutStr(v, dimms[i].name);
        PutStr(v, dimms[i].firmware);
    }
    return v;
}

bool DecodeDimmList(const std::vector<uint8_t>& p, std::vector<DimmInfo>& out)
{
    out.clear();
    if (p.empty() || p[0] > kMaxDimms)
        return false;
    size_t pos = 1;
    for (int i = 0; i < p[0]; ++i) {
        if (pos + 2 > p.size())
            return false;
        DimmInfo d;
        d.index = p[pos++];
        d.ledCount = p[pos++];
        if (d.ledCount > kMaxLeds)
            return false;
        if (!GetStr(p, pos, d.id) || !GetStr(p, pos, d.name) || !GetStr(p, pos, d.firmware))
            return false;
        out.push_back(d);
    }
    return pos == p.size();
}

std::vector<uint8_t> EncodeSetColors(uint8_t index, const std::vector<Color>& colors)
{
    std::vector<uint8_t> v;
    size_t n = colors.size() > kMaxLeds ? kMaxLeds : colors.size();
    v.push_back(index);
    v.push_back(static_cast<uint8_t>(n));
    for (size_t i = 0; i < n; ++i) {
        v.push_back(colors[i].r);
        v.push_back(colors[i].g);
        v.push_back(colors[i].b);
    }
    return v;
}

bool DecodeSetColors(const std::vector<uint8_t>& p, uint8_t& index, std::vector<Color>& colors)
{
    if (p.size() < 2)
        return false;
    index = p[0];
    size_t n = p[1];
    if (n > kMaxLeds || p.size() != 2 + 3 * n)
        return false;
    colors.resize(n);
    for (size_t i = 0; i < n; ++i)
        colors[i] = {p[2 + 3 * i], p[3 + 3 * i], p[4 + 3 * i]};
    return true;
}

std::vector<uint8_t> EncodeStatus(StatusCode code)
{
    return {static_cast<uint8_t>(code)};
}

bool DecodeStatus(const std::vector<uint8_t>& p, StatusCode& code)
{
    if (p.size() != 1)
        return false;
    code = static_cast<StatusCode>(p[0]);
    return true;
}

} // namespace proto
