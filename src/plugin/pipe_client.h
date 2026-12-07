// SPDX-License-Identifier: GPL-2.0-or-later
//
// Client side of the tz5svc named pipe (see common/protocol.h).
#pragma once

#include "../common/protocol.h"

#include <string>
#include <vector>

class PipeClient {
public:
    PipeClient() = default;
    ~PipeClient();
    PipeClient(const PipeClient&) = delete;
    PipeClient& operator=(const PipeClient&) = delete;

    // Connects and performs Hello. False if tz5svc is not running.
    bool Connect(std::string* why);
    void Close();
    bool Connected() const { return pipe_ != nullptr; }

    bool WritesEnabled() const { return writesEnabled_; }
    bool ListDimms(std::vector<proto::DimmInfo>& out);
    bool SetColors(uint8_t index, const std::vector<proto::Color>& colors);
    bool Release();

private:
    bool Transact(const proto::Message& req, proto::Message& reply);

    void* pipe_ = nullptr;   // HANDLE
    bool writesEnabled_ = false;
};
