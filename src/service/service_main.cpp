// SPDX-License-Identifier: GPL-2.0-or-later
//
// tz5svc.exe: Windows service that owns SMBus access for the Trident Z5
// iCUE plugin.
//
//   tz5svc.exe               run as the "TridentZ5ForIcue" service (SCM)
//   tz5svc.exe --scan        find DIMM controllers and print a report;
//                            never writes lighting registers (admin console)
//   tz5svc.exe --demo RRGGBB set every DIMM to one colour for 5 s, then hand
//                            control back to the module (admin console)
//   tz5svc.exe --console     run the pipe server in the console
//
// Settings: %ProgramData%\TridentZ5ForIcue\service.ini, [service] section,
// see dist/service.example.ini. Writes are OFF unless EnableWrites=1.
#include "../common/protocol.h"
#include "../common/version.h"
#include "../common/winutil.h"
#include "dimm_service.h"
#include "smbus_pawnio.h"

#include <windows.h>
#include <sddl.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using winutil::Log;

namespace {

constexpr const wchar_t* kServiceName = L"TridentZ5ForIcue";

SERVICE_STATUS_HANDLE g_statusHandle = nullptr;
SERVICE_STATUS g_status = {};
HANDLE g_stopEvent = nullptr;
std::atomic<bool> g_stopping{false};

struct Config {
    ServiceOptions options;
    int frameMs = 33;
};

Config LoadConfig()
{
    std::wstring ini = winutil::DataDir() + L"\\service.ini";
    Config c;
    c.options.enableWrites = winutil::IniInt(ini, L"service", L"EnableWrites", 0, 0, 1) != 0;
    c.options.allowRemap = winutil::IniInt(ini, L"service", L"AllowRemap", 0, 0, 1) != 0;
    c.options.allowUnknownFirmware = winutil::IniInt(ini, L"service", L"AllowUnknownFirmware", 0, 0, 1) != 0;
    c.options.nameFormat = winutil::IniString(ini, L"service", L"DeviceName", "G.SKILL Trident Z5 RGB");
    c.frameMs = winutil::IniInt(ini, L"service", L"FrameMs", 33, 15, 1000);
    return c;
}

std::unique_ptr<DimmService> CreateService(const ServiceOptions& options)
{
    std::string log;
    std::vector<NamedBus> buses = pawnio::OpenDramBuses(&log);
    Log("PawnIO: %s", log.c_str());
    auto svc = std::make_unique<DimmService>(std::move(buses), options);
    svc->SetLogger([](const std::string& m) { Log("%s", m.c_str()); });
    Log("scan:\n%s", svc->Scan().c_str());
    return svc;
}

// ------------------------------------------------------------------ pipe

// SYSTEM and administrators: full access. Interactive users (the account
// iCUE's plugin host runs as): read/write. Remote clients are rejected.
SECURITY_ATTRIBUTES* PipeSecurity()
{
    static SECURITY_ATTRIBUTES sa = [] {
        SECURITY_ATTRIBUTES s{};
        s.nLength = sizeof(s);
        ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;IU)",
                                                             SDDL_REVISION_1, &s.lpSecurityDescriptor, nullptr);
        return s;
    }();
    return &sa;
}

// Pipes with a connected client; RunServer disconnects them at stop, which
// fails their pending ReadFile.
std::mutex g_pipesMutex;
std::set<HANDLE> g_pipes;

void ServeClient(HANDLE pipe, DimmService& svc)
{
    std::vector<uint8_t> buf(proto::kMaxMessage);
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(pipe, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr))
            break;   // disconnected, message too long, or cancelled at stop
        proto::Message req;
        proto::Message reply;
        if (proto::Decode(buf.data(), got, req)) {
            reply = svc.Handle(req);
        } else {
            reply.type = proto::Type::Status;
            reply.payload = proto::EncodeStatus(proto::StatusCode::BadRequest);
        }
        std::vector<uint8_t> out = proto::Encode(reply);
        DWORD put = 0;
        if (!WriteFile(pipe, out.data(), static_cast<DWORD>(out.size()), &put, nullptr))
            break;
    }
    // The plugin host went away (iCUE closed or crashed): give the modules
    // their own effect back instead of freezing on the last frame.
    svc.ReleaseAll();
    {
        std::lock_guard<std::mutex> lock(g_pipesMutex);
        g_pipes.erase(pipe);
    }
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
    Log("client disconnected, DIMMs released");
}

void RunServer(DimmService& svc, int frameMs)
{
    std::thread writer([&] {
        while (WaitForSingleObject(g_stopEvent, static_cast<DWORD>(frameMs)) == WAIT_TIMEOUT)
            svc.Flush();
    });

    std::vector<std::thread> clients;
    bool first = true;
    while (!g_stopping) {
        DWORD mode = PIPE_ACCESS_DUPLEX | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0);
        HANDLE pipe = CreateNamedPipeA(proto::kPipeName, mode,
                                       PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                       4, proto::kMaxMessage, proto::kMaxMessage, 0, PipeSecurity());
        if (pipe == INVALID_HANDLE_VALUE) {
            Log("CreateNamedPipe failed: %lu", GetLastError());
            if (WaitForSingleObject(g_stopEvent, 1000) == WAIT_OBJECT_0)
                break;
            continue;
        }
        first = false;
        BOOL ok = ConnectNamedPipe(pipe, nullptr) ? TRUE : (GetLastError() == ERROR_PIPE_CONNECTED);
        if (!ok || g_stopping) {
            CloseHandle(pipe);
            continue;
        }
        Log("client connected");
        {
            std::lock_guard<std::mutex> lock(g_pipesMutex);
            g_pipes.insert(pipe);
        }
        clients.emplace_back(ServeClient, pipe, std::ref(svc));
    }

    {
        std::lock_guard<std::mutex> lock(g_pipesMutex);
        for (HANDLE p : g_pipes)
            DisconnectNamedPipe(p);
    }
    for (std::thread& t : clients)
        t.join();
    writer.join();
    svc.ReleaseAll();
}

// Unblocks ConnectNamedPipe in RunServer.
void PokePipe()
{
    HANDLE h = CreateFileA(proto::kPipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE)
        CloseHandle(h);
}

void RequestStop()
{
    g_stopping = true;
    SetEvent(g_stopEvent);
    PokePipe();
}

// --------------------------------------------------------------- service

void SetState(DWORD state, DWORD exitCode = NO_ERROR)
{
    g_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_status.dwCurrentState = state;
    g_status.dwWin32ExitCode = exitCode;
    g_status.dwControlsAccepted = state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN : 0;
    g_status.dwWaitHint = state == SERVICE_RUNNING ? 0 : 5000;
    SetServiceStatus(g_statusHandle, &g_status);
}

DWORD WINAPI ControlHandler(DWORD control, DWORD, LPVOID, LPVOID)
{
    switch (control) {
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_SHUTDOWN:
        SetState(SERVICE_STOP_PENDING);
        RequestStop();
        return NO_ERROR;
    case SERVICE_CONTROL_INTERROGATE:
        return NO_ERROR;
    default:
        return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

void WINAPI ServiceMain(DWORD, LPWSTR*)
{
    g_statusHandle = RegisterServiceCtrlHandlerExW(kServiceName, ControlHandler, nullptr);
    if (!g_statusHandle)
        return;
    SetState(SERVICE_START_PENDING);
    winutil::SetLogFile(winutil::DataDir() + L"\\service.log", false);
    Log("tz5svc %s starting", TZ5_VERSION_STRING);

    Config cfg = LoadConfig();
    auto svc = CreateService(cfg.options);
    SetState(SERVICE_RUNNING);
    RunServer(*svc, cfg.frameMs);
    svc.reset();
    Log("tz5svc stopped");
    SetState(SERVICE_STOPPED);
}

BOOL WINAPI ConsoleCtrl(DWORD)
{
    RequestStop();
    return TRUE;
}

bool ParseColor(const char* s, ene::Rgb& out)
{
    if (!s || std::strlen(s) != 6)
        return false;
    char* end = nullptr;
    unsigned long v = std::strtoul(s, &end, 16);
    if (*end)
        return false;
    out = {static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v)};
    return true;
}

int Usage()
{
    std::printf("tz5svc %s\n"
                "  --scan          find Trident Z5 RGB controllers (no lighting writes)\n"
                "  --demo RRGGBB   show one colour on every DIMM for 5 seconds\n"
                "  --console       run the pipe server in this console\n"
                "Run from an administrator console. Without arguments the program\n"
                "expects to be started by the service manager.\n",
                TZ5_VERSION_STRING);
    return 2;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);

    if (argc == 1) {
        SERVICE_TABLE_ENTRYW table[] = {{const_cast<LPWSTR>(kServiceName), ServiceMain}, {nullptr, nullptr}};
        if (StartServiceCtrlDispatcherW(table))
            return 0;
        return Usage();   // started from a console without arguments
    }

    winutil::SetLogFile(winutil::DataDir() + L"\\service.log", true);
    std::wstring cmd = argv[1];
    Config cfg = LoadConfig();

    if (cmd == L"--scan") {
        ServiceOptions dry = cfg.options;
        dry.enableWrites = false;   // a scan never writes lighting, nor remaps
        auto svc = CreateService(dry);
        return svc->Dimms().empty() ? 1 : 0;
    }

    if (cmd == L"--demo" && argc == 3) {
        char hex[8] = {};
        std::wcstombs(hex, argv[2], sizeof(hex) - 1);
        ene::Rgb color;
        if (!ParseColor(hex, color))
            return Usage();
        ServiceOptions opt = cfg.options;
        opt.enableWrites = true;    // explicit command-line request
        auto svc = CreateService(opt);
        for (const proto::DimmInfo& d : svc->Dimms()) {
            std::vector<proto::Color> colors(d.ledCount, proto::Color{color.r, color.g, color.b});
            svc->Handle({proto::Type::SetColors, proto::EncodeSetColors(d.index, colors)});
        }
        svc->Flush();
        Log("demo colour %s on %zu DIMM(s) for 5 s", hex, svc->Dimms().size());
        Sleep(5000);
        svc->ReleaseAll();
        return 0;
    }

    if (cmd == L"--console") {
        SetConsoleCtrlHandler(ConsoleCtrl, TRUE);
        auto svc = CreateService(cfg.options);
        Log("serving %s, Ctrl+C to stop", proto::kPipeName);
        RunServer(*svc, cfg.frameMs);
        return 0;
    }

    return Usage();
}
