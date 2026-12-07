// SPDX-License-Identifier: GPL-2.0-or-later
//
// The ioctl names and argument packing follow OpenRGB's i2c_smbus_pawnio.cpp
// (GPL-2.0-or-later) and the PawnIO.Modules sources.
#include "smbus_pawnio.h"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <memory>

namespace pawnio {
namespace {

// Mutex every SMBus user on Windows is expected to hold (iCUE, OpenRGB,
// HWiNFO, SignalRGB, ...). iCUE itself talks to Corsair DRAM over the same
// bus, so skipping it would interleave transactions.
constexpr const char* kSmbusMutex = "Global\\Access_SMBUS.HTP.Method";

using PawnOpen = HRESULT(WINAPI*)(PHANDLE);
using PawnLoad = HRESULT(WINAPI*)(HANDLE, const UCHAR*, SIZE_T);
using PawnExecute = HRESULT(WINAPI*)(HANDLE, PCSTR, const ULONG64*, SIZE_T, PULONG64, SIZE_T, PSIZE_T);
using PawnClose = HRESULT(WINAPI*)(HANDLE);

struct Lib {
    HMODULE dll = nullptr;
    PawnOpen open = nullptr;
    PawnLoad load = nullptr;
    PawnExecute execute = nullptr;
    PawnClose close = nullptr;
};

Lib& GetLib()
{
    static Lib lib = [] {
        Lib l;
        // PawnIO's setup installs the DLL here; fall back to the search path.
        wchar_t path[MAX_PATH];
        DWORD n = GetEnvironmentVariableW(L"ProgramFiles", path, MAX_PATH);
        if (n > 0 && n < MAX_PATH - 32) {
            std::wstring full = std::wstring(path) + L"\\PawnIO\\PawnIOLib.dll";
            l.dll = LoadLibraryExW(full.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        }
        if (!l.dll)
            l.dll = LoadLibraryExW(L"PawnIOLib.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_APPLICATION_DIR);
        if (l.dll) {
            l.open = reinterpret_cast<PawnOpen>(reinterpret_cast<void*>(GetProcAddress(l.dll, "pawnio_open")));
            l.load = reinterpret_cast<PawnLoad>(reinterpret_cast<void*>(GetProcAddress(l.dll, "pawnio_load")));
            l.execute = reinterpret_cast<PawnExecute>(reinterpret_cast<void*>(GetProcAddress(l.dll, "pawnio_execute")));
            l.close = reinterpret_cast<PawnClose>(reinterpret_cast<void*>(GetProcAddress(l.dll, "pawnio_close")));
        }
        return l;
    }();
    return lib;
}

std::wstring ExeDir()
{
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring dir(path);
    return dir.substr(0, dir.find_last_of(L'\\'));
}

// Linux i2c-dev constants, as the PawnIO modules expect them.
enum : ULONG64 { kWrite = 0, kRead = 1 };
enum : ULONG64 { kSizeByte = 1, kSizeByteData = 2, kSizeWordData = 3, kSizeBlockData = 5 };

union SmbusData {
    uint8_t byte;
    uint16_t word;
    uint8_t block[34];   // [0] = length
};
static_assert(sizeof(SmbusData) == 34, "i2c_smbus_data layout");

class PawnBus : public SmbusBus {
public:
    PawnBus(HANDLE handle, std::string name) : handle_(handle), name_(std::move(name))
    {
        mutex_ = CreateMutexA(nullptr, FALSE, kSmbusMutex);
    }

    ~PawnBus() override
    {
        if (mutex_)
            CloseHandle(mutex_);
        GetLib().close(handle_);
    }

    int ReadByte(uint8_t addr) override
    {
        SmbusData d{};
        return Xfer(addr, kRead, 0, kSizeByte, &d) < 0 ? -1 : d.byte;
    }

    int ReadByteData(uint8_t addr, uint8_t command) override
    {
        SmbusData d{};
        return Xfer(addr, kRead, command, kSizeByteData, &d) < 0 ? -1 : d.byte;
    }

    int WriteByteData(uint8_t addr, uint8_t command, uint8_t value) override
    {
        SmbusData d{};
        d.byte = value;
        return Xfer(addr, kWrite, command, kSizeByteData, &d);
    }

    int WriteWordData(uint8_t addr, uint8_t command, uint16_t value) override
    {
        SmbusData d{};
        d.word = value;
        return Xfer(addr, kWrite, command, kSizeWordData, &d);
    }

    int WriteBlockData(uint8_t addr, uint8_t command, uint8_t len, const uint8_t* data) override
    {
        if (len == 0 || len > 32)
            return -1;
        SmbusData d{};
        d.block[0] = len;
        std::memcpy(&d.block[1], data, len);
        return Xfer(addr, kWrite, command, kSizeBlockData, &d);
    }

    std::string Name() const override { return name_; }

private:
    int Xfer(uint8_t addr, ULONG64 rw, uint8_t command, ULONG64 size, SmbusData* data)
    {
        ULONG64 in[9] = {addr, rw, command, size};
        std::memcpy(&in[4], data, sizeof(SmbusData));
        ULONG64 out[5] = {};
        SIZE_T returned = 0;

        if (mutex_)
            WaitForSingleObject(mutex_, INFINITE);   // WAIT_ABANDONED also grants ownership
        HRESULT hr = GetLib().execute(handle_, "ioctl_smbus_xfer", in, 9, out, 5, &returned);
        if (mutex_)
            ReleaseMutex(mutex_);

        if (FAILED(hr))
            return -1;
        std::memcpy(data, out, sizeof(SmbusData));
        return 0;
    }

    HANDLE handle_;
    HANDLE mutex_ = nullptr;
    std::string name_;
};

// Loads `module` into a new PawnIO executor. Returns nullptr and logs why on
// failure (module missing, no admin rights, chipset not supported).
HANDLE Start(const wchar_t* module, std::string* log)
{
    Lib& lib = GetLib();
    char buf[200];
    std::wstring path = ExeDir() + L"\\" + module;
    std::vector<char> blob;
    if (FILE* f = _wfopen(path.c_str(), L"rb")) {
        char chunk[8192];
        size_t n;
        while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0)
            blob.insert(blob.end(), chunk, chunk + n);
        fclose(f);
    }
    if (blob.empty()) {
        std::snprintf(buf, sizeof(buf), "%ls: not found next to tz5svc.exe\n", module);
        *log += buf;
        return nullptr;
    }

    HANDLE h = nullptr;
    HRESULT hr = lib.open(&h);
    if (FAILED(hr)) {
        std::snprintf(buf, sizeof(buf), "%ls: pawnio_open failed 0x%08lX%s\n", module, static_cast<unsigned long>(hr),
                      hr == E_ACCESSDENIED ? " (needs administrator rights)" : "");
        *log += buf;
        return nullptr;
    }
    hr = lib.load(h, reinterpret_cast<const UCHAR*>(blob.data()), blob.size());
    if (FAILED(hr)) {
        std::snprintf(buf, sizeof(buf), "%ls: not supported on this chipset (0x%08lX)\n", module,
                      static_cast<unsigned long>(hr));
        *log += buf;
        lib.close(h);
        return nullptr;
    }
    std::snprintf(buf, sizeof(buf), "%ls: loaded\n", module);
    *log += buf;
    return h;
}

} // namespace

std::vector<NamedBus> OpenDramBuses(std::string* log)
{
    std::vector<NamedBus> buses;
    Lib& lib = GetLib();
    if (!lib.open || !lib.load || !lib.execute || !lib.close) {
        *log += "PawnIO is not installed (PawnIOLib.dll not found). Install it from https://pawnio.eu\n";
        return buses;
    }

    if (HANDLE h = Start(L"SmbusI801.bin", log))
        buses.push_back({"i801", std::make_unique<PawnBus>(h, "PawnIO i801")});

    if (HANDLE h = Start(L"SmbusPIIX4.bin", log)) {
        // DRAM sits on port 0 of AMD's FCH SMBus.
        ULONG64 port = 0;
        ULONG64 out = 0;
        SIZE_T returned = 0;
        HANDLE m = CreateMutexA(nullptr, FALSE, kSmbusMutex);
        if (m)
            WaitForSingleObject(m, INFINITE);
        HRESULT hr = lib.execute(h, "ioctl_piix4_port_sel", &port, 1, &out, 1, &returned);
        if (m) {
            ReleaseMutex(m);
            CloseHandle(m);
        }
        if (SUCCEEDED(hr)) {
            buses.push_back({"piix4_0", std::make_unique<PawnBus>(h, "PawnIO PIIX4 port 0")});
        } else {
            *log += "SmbusPIIX4.bin: selecting port 0 failed\n";
            lib.close(h);
        }
    }
    return buses;
}

} // namespace pawnio
