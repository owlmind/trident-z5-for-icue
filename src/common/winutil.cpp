// SPDX-License-Identifier: GPL-2.0-or-later
#include "winutil.h"

#include <windows.h>
#include <shlobj.h>

#include <cstdarg>
#include <cstdio>
#include <mutex>

namespace winutil {
namespace {

std::mutex g_logMutex;
std::wstring g_logPath;
bool g_stdout = false;

std::wstring KnownDir(REFKNOWNFOLDERID id)
{
    PWSTR p = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)))
        dir = std::wstring(p) + L"\\TridentZ5ForIcue";
    CoTaskMemFree(p);
    if (!dir.empty())
        CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

} // namespace

std::wstring DataDir()
{
    return KnownDir(FOLDERID_ProgramData);
}

std::wstring UserDataDir()
{
    return KnownDir(FOLDERID_LocalAppData);
}

int IniInt(const std::wstring& ini, const wchar_t* section, const wchar_t* key, int def, int lo, int hi)
{
    int v = static_cast<int>(GetPrivateProfileIntW(section, key, def, ini.c_str()));
    return v < lo ? lo : (v > hi ? hi : v);
}

std::string IniString(const std::wstring& ini, const wchar_t* section, const wchar_t* key, const char* def)
{
    char buf[128] = {};
    std::wstring wsection(section), wkey(key);
    std::string s(wsection.begin(), wsection.end()), k(wkey.begin(), wkey.end());
    std::string path(ini.begin(), ini.end());   // ASCII paths only (ProgramData)
    GetPrivateProfileStringA(s.c_str(), k.c_str(), def, buf, sizeof(buf), path.c_str());
    return buf;
}

void SetLogFile(const std::wstring& path, bool alsoStdout)
{
    std::lock_guard<std::mutex> lock(g_logMutex);
    g_logPath = path;
    g_stdout = alsoStdout;
}

void Log(const char* fmt, ...)
{
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    SYSTEMTIME t;
    GetLocalTime(&t);
    char line[1100];
    snprintf(line, sizeof(line), "%04u-%02u-%02u %02u:%02u:%02u.%03u %s\n", t.wYear, t.wMonth, t.wDay, t.wHour,
             t.wMinute, t.wSecond, t.wMilliseconds, msg);

    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_stdout)
        fputs(line, stdout);
    if (g_logPath.empty())
        return;
    WIN32_FILE_ATTRIBUTE_DATA attr;
    const wchar_t* mode = L"ab";
    if (GetFileAttributesExW(g_logPath.c_str(), GetFileExInfoStandard, &attr) && attr.nFileSizeLow > (1u << 20))
        mode = L"wb";
    FILE* f = _wfopen(g_logPath.c_str(), mode);
    if (f) {
        fputs(line, f);
        fclose(f);
    }
}

} // namespace winutil
