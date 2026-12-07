// SPDX-License-Identifier: GPL-2.0-or-later
#include "pipe_client.h"

#include <windows.h>

#include <cstdio>

namespace {

// The real server is a Windows service, and services run in session 0.
// Programs started by a user run in session 1 or higher, so a user-level
// program that grabbed the pipe name first is rejected. (0.1.0 compared the
// server's image path instead, but a standard user may not open a
// LocalSystem process, so that check always failed.)
bool ServerIsService(HANDLE pipe, std::string* why)
{
    ULONG session = 0xFFFFFFFF;
    if (!GetNamedPipeServerSessionId(pipe, &session)) {
        if (why) {
            char buf[80];
            std::snprintf(buf, sizeof(buf), "cannot query pipe server session (error %lu)",
                          static_cast<unsigned long>(GetLastError()));
            *why = buf;
        }
        return false;
    }
    if (session != 0) {
        if (why) {
            char buf[96];
            std::snprintf(buf, sizeof(buf), "pipe server runs in session %lu, not as a service; ignoring it",
                          static_cast<unsigned long>(session));
            *why = buf;
        }
        return false;
    }
    return true;
}

} // namespace

PipeClient::~PipeClient()
{
    Close();
    if (event_)
        CloseHandle(static_cast<HANDLE>(event_));
}

bool PipeClient::Connect(std::string* why)
{
    Close();
    if (!event_)
        event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!event_) {
        if (why) *why = "CreateEvent failed";
        return false;
    }
    HANDLE h = CreateFileA(proto::kPipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        if (err == ERROR_PIPE_BUSY)
            WaitNamedPipeA(proto::kPipeName, 500);
        if (why) {
            char buf[96];
            std::snprintf(buf, sizeof(buf), "cannot open pipe (error %lu); is the TridentZ5ForIcue service running?",
                          static_cast<unsigned long>(err));
            *why = buf;
        }
        return false;
    }
    DWORD mode = PIPE_READMODE_MESSAGE;
    SetNamedPipeHandleState(h, &mode, nullptr, nullptr);

    // Make sure the server is a service, not some program that grabbed the
    // pipe name first.
    if (!ServerIsService(h, why)) {
        CloseHandle(h);
        return false;
    }
    pipe_ = h;

    proto::Message reply;
    if (!Transact({proto::Type::Hello, {}}, reply) || reply.type != proto::Type::HelloReply ||
        !proto::DecodeHelloReply(reply.payload, serviceVersion_, writesEnabled_)) {
        Close();
        if (why) *why = "service did not answer Hello";
        return false;
    }
    return true;
}

void PipeClient::Close()
{
    if (pipe_) {
        CloseHandle(static_cast<HANDLE>(pipe_));
        pipe_ = nullptr;
    }
}

bool PipeClient::Transact(const proto::Message& req, proto::Message& reply)
{
    if (!pipe_)
        return false;
    HANDLE pipe = static_cast<HANDLE>(pipe_);
    HANDLE event = static_cast<HANDLE>(event_);
    std::vector<uint8_t> out = proto::Encode(req);
    std::vector<uint8_t> in(proto::kMaxMessage);
    DWORD got = 0;
    OVERLAPPED ov{};
    ov.hEvent = event;
    ResetEvent(event);
    if (!TransactNamedPipe(pipe, out.data(), static_cast<DWORD>(out.size()), in.data(), static_cast<DWORD>(in.size()),
                           nullptr, &ov) &&
        GetLastError() != ERROR_IO_PENDING) {
        Close();
        return false;
    }
    // Completed at once or later: either way the event is set when done.
    if (WaitForSingleObject(event, kTimeoutMs) != WAIT_OBJECT_0) {
        CancelIoEx(pipe, &ov);
        GetOverlappedResult(pipe, &ov, &got, TRUE);   // ov and the buffers must outlive the I/O
        Close();
        return false;
    }
    if (!GetOverlappedResult(pipe, &ov, &got, FALSE)) {
        Close();
        return false;
    }
    if (!proto::Decode(in.data(), got, reply)) {
        Close();
        return false;
    }
    return true;
}

bool PipeClient::ListDimms(std::vector<proto::DimmInfo>& out)
{
    proto::Message reply;
    return Transact({proto::Type::ListDimms, {}}, reply) && reply.type == proto::Type::DimmList &&
           proto::DecodeDimmList(reply.payload, out);
}

bool PipeClient::SetColors(uint8_t index, const std::vector<proto::Color>& colors)
{
    proto::Message reply;
    proto::StatusCode code;
    return Transact({proto::Type::SetColors, proto::EncodeSetColors(index, colors)}, reply) &&
           proto::DecodeStatus(reply.payload, code) &&
           (code == proto::StatusCode::Ok || code == proto::StatusCode::WritesDisabled);
}

bool PipeClient::Release()
{
    proto::Message reply;
    return Transact({proto::Type::Release, {}}, reply);
}
