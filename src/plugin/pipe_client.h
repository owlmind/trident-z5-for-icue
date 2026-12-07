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

    // How long one request may take before the connection is dropped, so a
    // stuck service cannot block iCUE's plugin host (unsubscribe joins the
    // thread that talks to the service).
    static constexpr unsigned long kTimeoutMs = 3000;

    // Connects and performs Hello. False if tz5svc is not running.
    bool Connect(std::string* why);
    void Close();
    bool Connected() const { return pipe_ != nullptr; }

    bool WritesEnabled() const { return writesEnabled_; }
    uint32_t ServiceVersion() const { return serviceVersion_; }
    bool ListDimms(std::vector<proto::DimmInfo>& out);
    bool SetColors(uint8_t index, const std::vector<proto::Color>& colors);
    bool Release();

private:
    bool Transact(const proto::Message& req, proto::Message& reply);

    void* pipe_ = nullptr;    // HANDLE, opened for overlapped I/O
    void* event_ = nullptr;   // HANDLE, manual-reset, for Transact
    bool writesEnabled_ = false;
    uint32_t serviceVersion_ = 0;
};
