// SPDX-License-Identifier: GPL-2.0-or-later
#include "pipe_client.h"

#include <windows.h>

#include <cstdio>
#include <cwchar>

#define TZ5_SERVICE_EXE_HINT "%ProgramFiles%\\TridentZ5ForIcue\\tz5svc.exe"

namespace {

bool ServerIsTz5svc(HANDLE pipe)
{
    ULONG pid = 0;
    if (!GetNamedPipeServerProcessId(pipe, &pid))
        return false;
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc)
        return false;
    wchar_t image[MAX_PATH] = {};
    DWORD len = MAX_PATH;
    BOOL ok = QueryFullProcessImageNameW(proc, 0, image, &len);
    CloseHandle(proc);
    wchar_t expected[MAX_PATH] = {};
    DWORD n = ExpandEnvironmentStringsW(L"%ProgramFiles%\\TridentZ5ForIcue\\tz5svc.exe", expected, MAX_PATH);
    return ok && n > 0 && n <= MAX_PATH && _wcsicmp(image, expected) == 0;
}

} // namespace

PipeClient::~PipeClient()
{
    Close();
}

bool PipeClient::Connect(std::string* why)
{
    Close();
    HANDLE h = CreateFileA(proto::kPipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                           SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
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

    // Make sure the server is the installed tz5svc.exe (in an admin-only
    // folder), not some program that grabbed the pipe name first.
    if (!ServerIsTz5svc(h)) {
        CloseHandle(h);
        if (why) *why = "pipe server is not " TZ5_SERVICE_EXE_HINT;
        return false;
    }
    pipe_ = h;

    proto::Message reply;
    uint32_t version = 0;
    if (!Transact({proto::Type::Hello, {}}, reply) || reply.type != proto::Type::HelloReply ||
        !proto::DecodeHelloReply(reply.payload, version, writesEnabled_)) {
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
    std::vector<uint8_t> out = proto::Encode(req);
    std::vector<uint8_t> in(proto::kMaxMessage);
    DWORD got = 0;
    if (!TransactNamedPipe(static_cast<HANDLE>(pipe_), out.data(), static_cast<DWORD>(out.size()), in.data(),
                           static_cast<DWORD>(in.size()), &got, nullptr)) {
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
