// SPDX-License-Identifier: GPL-2.0-or-later
//
// Small Windows helpers shared by tz5svc and the plugin: data folder,
// settings.ini, a size-capped log file.
#pragma once

#include <string>

namespace winutil {

// %ProgramData%\TridentZ5ForIcue (created if missing).
std::wstring DataDir();

// %LOCALAPPDATA%\TridentZ5ForIcue (created if missing). The plugin runs as
// the logged-in user and cannot write to ProgramData's admin-only folder.
std::wstring UserDataDir();

int IniInt(const std::wstring& ini, const wchar_t* section, const wchar_t* key, int def, int lo, int hi);
std::string IniString(const std::wstring& ini, const wchar_t* section, const wchar_t* key, const char* def);

// Appends a timestamped line; starts over at 1 MB. Never throws.
void SetLogFile(const std::wstring& path, bool alsoStdout);
void Log(const char* fmt, ...);

} // namespace winutil
