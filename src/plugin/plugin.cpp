// SPDX-License-Identifier: GPL-2.0-or-later
//
// iCUE 5 device plugin: shows each G.SKILL Trident Z5 RGB DIMM as an iCUE
// device and forwards iCUE's colours to tz5svc over a named pipe.
//
// Life cycle as driven by iCUEDevicePluginHost.exe (see docs/research.md):
//   CorsairPluginGetAPIVersion / GetFeatures / GetInstance
//   subscribe(context, callback)  -> worker connects to tz5svc (retrying),
//                                    announces one device per DIMM
//   getDeviceInfo / getDeviceView -> description and pictures
//   setLedsColors (many times)    -> latest frame per DIMM, sent by worker
//   unsubscribe / FreeInstance    -> DIMMs go back to their own effect
//
// Everything iCUE calls is wrapped so no C++ exception reaches the host.
#include "../common/version.h"
#include "../common/winutil.h"
#include "cue_plugin_abi.h"
#include "device_description.h"
#include "led_mapping.h"
#include "pipe_client.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

EXTERN_C IMAGE_DOS_HEADER __ImageBase;

using winutil::Log;

static_assert(sizeof(led::InColor) == sizeof(cue_abi::LedColor), "LedColor layout");

namespace {

struct Settings {
    int32_t apiVersion = 0x69;   // as Corsair's ASUS plugin and msi-gpu-for-icue
    uint32_t features = cue_abi::FeatureDetachedMode;
    // Keyboard type with "custom key" LED ids (as CUEORGBPlugin does) gives
    // lighting layers and per-LED selection on iCUE 5 (tested on Trident Z5).
    // Type 3 + group 3: colours and on/off only. Type 4: Murals only.
    int32_t deviceType = 1;
    int32_t ledGroup = 0;        // keyboard ids; see led_mapping.h
    int32_t ledBase = 267;       // first id of the host's group-0 range (267..368)
    // Each DIMM gets its own ids: with identical ids iCUE applied a layer or
    // LED selection made on one stick to every stick. 12 per DIMM fits 8
    // DIMMs of up to 10 LEDs in 267..368.
    int32_t perDimmOffset = 12;
    int frameMs = 33;
};

const Settings& GetSettings()
{
    static Settings s = [] {
        Settings v;
        std::wstring ini = winutil::DataDir() + L"\\plugin.ini";
        v.apiVersion = winutil::IniInt(ini, L"plugin", L"ApiVersion", v.apiVersion, 8, 0x6A);
        v.deviceType = winutil::IniInt(ini, L"plugin", L"DeviceType", v.deviceType, 1, 64);
        v.ledGroup = winutil::IniInt(ini, L"plugin", L"LedGroup", v.ledGroup, 0, 255);
        v.ledBase = winutil::IniInt(ini, L"plugin", L"LedBase", v.ledBase, 1, 0xFFF0);
        v.perDimmOffset = winutil::IniInt(ini, L"plugin", L"PerDimmOffset", v.perDimmOffset, 0, 1000);
        v.frameMs = winutil::IniInt(ini, L"plugin", L"FrameMs", v.frameMs, 15, 1000);
        return v;
    }();
    return s;
}

struct Dimm {
    proto::DimmInfo info;
    std::vector<proto::Color> colors;
    bool dirty = false;
    int frames = 0;     // accepted setLedsColors calls (for the log)
    int rejected = 0;
    ULONGLONG lastSampleMs = 0;
};

struct State {
    std::mutex lifecycle;   // subscribe / unsubscribe
    std::mutex announce;    // held while calling iCUE's callback
    std::mutex mutex;       // everything below
    std::condition_variable wake;
    std::vector<Dimm> dimms;
    void* context = nullptr;
    cue_abi::ConnectionCallback callback = nullptr;
    std::thread worker;
    bool stopping = false;
};

// Never destroyed on purpose: the host may exit without unsubscribe, and a
// joinable std::thread in a destructor would terminate the process.
State& g = *new State;

template <typename R, typename F>
R Guarded(const char* what, R fallback, F&& fn) noexcept
{
    try {
        return fn();
    } catch (...) {
        Log("%s: unexpected exception", what);
    }
    return fallback;
}

template <typename F>
void GuardedVoid(const char* what, F&& fn) noexcept
{
    try {
        fn();
    } catch (...) {
        Log("%s: unexpected exception", what);
    }
}

std::wstring PluginDir()
{
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(reinterpret_cast<HINSTANCE>(&__ImageBase), path, MAX_PATH);
    std::wstring dir(path);
    return dir.substr(0, dir.find_last_of(L'\\'));
}

led::Layout LayoutFor(const proto::DimmInfo& d)
{
    const Settings& s = GetSettings();
    return {s.ledGroup, d.ledCount, s.ledBase + d.index * s.perDimmOffset};
}

Dimm* Find(const char* id)
{
    if (!id)
        return nullptr;
    for (Dimm& d : g.dimms)
        if (d.info.id == id)
            return &d;
    return nullptr;
}

// Calls iCUE's connection callback for every DIMM, unless unsubscribing.
void Announce(const std::vector<std::string>& ids, bool connected)
{
    std::lock_guard<std::mutex> a(g.announce);
    void* context;
    cue_abi::ConnectionCallback cb;
    {
        std::lock_guard<std::mutex> lock(g.mutex);
        if (g.stopping && connected)
            return;
        context = g.context;
        cb = g.callback;
    }
    if (!cb)
        return;
    for (const std::string& id : ids) {
        Log("%s %s", connected ? "announce" : "disconnect", id.c_str());
        cb(context, id.c_str(), connected ? 1 : 0);
    }
}

// Waits up to `ms`; true if unsubscribe was requested.
bool WaitStopping(std::unique_lock<std::mutex>& lock, int ms)
{
    return g.wake.wait_for(lock, std::chrono::milliseconds(ms), [] { return g.stopping; });
}

void WorkerMain()
{
    PipeClient client;
    int retryMs = 2000;
    std::string lastWhy;

    for (;;) {
        // 1. Connect to tz5svc and learn the DIMMs.
        std::string why;
        std::vector<proto::DimmInfo> list;
        bool ok = client.Connect(&why) && client.ListDimms(list);
        if (ok && list.empty()) {
            // The service scans again for a while after starting; ask later.
            ok = false;
            why = "service found no Trident Z5 DIMMs (yet); see %ProgramData%\\TridentZ5ForIcue\\service.log";
        }
        if (!ok) {
            if (why.empty())
                why = "ListDimms failed";
            if (why != lastWhy)
                Log("tz5svc: %s", why.c_str());
            lastWhy = why;
            client.Close();
            std::unique_lock<std::mutex> lock(g.mutex);
            if (WaitStopping(lock, retryMs))
                return;
            retryMs = std::min(retryMs * 2, 30000);
            continue;
        }
        retryMs = 2000;
        lastWhy.clear();
        Log("tz5svc: %zu DIMM(s), writes %s", list.size(), client.WritesEnabled() ? "enabled" : "DISABLED (dry run)");
        if (client.ServiceVersion() != TZ5_VERSION_NUMBER)
            Log("tz5svc version 0x%06X differs from the plugin's 0x%06X; reinstall both from one package",
                static_cast<unsigned>(client.ServiceVersion()), static_cast<unsigned>(TZ5_VERSION_NUMBER));

        std::vector<std::string> ids;
        {
            std::lock_guard<std::mutex> lock(g.mutex);
            g.dimms.clear();
            for (const proto::DimmInfo& info : list) {
                Dimm d;
                d.info = info;
                d.colors.assign(info.ledCount, proto::Color{});
                g.dimms.push_back(d);
                ids.push_back(info.id);
            }
        }
        Announce(ids, true);

        // 2. Stream the latest frame of each DIMM, at most every FrameMs.
        bool broken = false;
        for (;;) {
            std::vector<std::pair<uint8_t, std::vector<proto::Color>>> frames;
            {
                std::unique_lock<std::mutex> lock(g.mutex);
                g.wake.wait(lock, [] {
                    if (g.stopping)
                        return true;
                    return std::any_of(g.dimms.begin(), g.dimms.end(), [](const Dimm& d) { return d.dirty; });
                });
                if (g.stopping)
                    break;
                for (Dimm& d : g.dimms) {
                    if (d.dirty) {
                        frames.emplace_back(d.info.index, d.colors);
                        d.dirty = false;
                    }
                }
            }
            for (auto& f : frames) {
                if (!client.SetColors(f.first, f.second)) {
                    broken = true;
                    break;
                }
            }
            if (broken)
                break;
            std::unique_lock<std::mutex> lock(g.mutex);
            if (WaitStopping(lock, GetSettings().frameMs))
                break;
        }

        if (!broken) {   // unsubscribe: hand the DIMMs back to their own effect
            client.Release();
            client.Close();
            return;
        }
        Log("tz5svc connection lost, reconnecting");
        client.Close();
        Announce(ids, false);
        std::lock_guard<std::mutex> lock(g.mutex);
        g.dimms.clear();
    }
}

cue_abi::DeviceInfo* GetDeviceInfo(const char* deviceId)
{
    return Guarded("getDeviceInfo", static_cast<cue_abi::DeviceInfo*>(nullptr), [&] {
        std::lock_guard<std::mutex> lock(g.mutex);
        Dimm* d = Find(deviceId);
        if (!d)
            return static_cast<cue_abi::DeviceInfo*>(nullptr);
        device::Params p{d->info.name, d->info.id, GetSettings().deviceType, LayoutFor(d->info), PluginDir()};
        Log("getDeviceInfo(%s): type %d, %d LED(s), ids 0x%X..0x%X", deviceId, p.deviceType, p.layout.count,
            led::IdFor(p.layout, 0), led::IdFor(p.layout, p.layout.count - 1));
        return device::BuildDeviceInfo(p);
    });
}

cue_abi::DeviceView* GetDeviceView(const char* deviceId, int32_t index)
{
    return Guarded("getDeviceView", static_cast<cue_abi::DeviceView*>(nullptr), [&] {
        std::lock_guard<std::mutex> lock(g.mutex);
        Dimm* d = Find(deviceId);
        Log("getDeviceView(%s, %d)", deviceId ? deviceId : "null", index);
        if (!d || index != 0)
            return static_cast<cue_abi::DeviceView*>(nullptr);
        device::Params p{d->info.name, d->info.id, GetSettings().deviceType, LayoutFor(d->info), PluginDir()};
        return device::BuildDeviceView(p);
    });
}

bool SetLedsColors(const char* deviceId, int32_t size, cue_abi::LedColor* colors)
{
    return Guarded("setLedsColors", false, [&] {
        std::lock_guard<std::mutex> lock(g.mutex);
        Dimm* d = Find(deviceId);
        if (!d)
            return false;
        const auto* in = reinterpret_cast<const led::InColor*>(colors);
        bool ok = led::Apply(LayoutFor(d->info), in, size, d->colors);
        // First few calls, then one sample every 10 s, to keep the log small.
        const ULONGLONG now = GetTickCount64();
        const bool sample = now - d->lastSampleMs >= 10000;
        if (sample)
            d->lastSampleMs = now;
        if (d->frames < 3 || sample || (!ok && d->rejected < 3)) {
            std::string ids;
            char buf[48];
            for (int32_t i = 0; i < size && i < 10 && in; ++i) {
                std::snprintf(buf, sizeof(buf), " 0x%X=%d,%d,%d", in[i].ledId, in[i].r, in[i].g, in[i].b);
                ids += buf;
            }
            Log("setLedsColors(%s, %d):%s%s", deviceId, size, ids.c_str(), ok ? "" : "  -> no LED id of ours");
        }
        ++(ok ? d->frames : d->rejected);
        if (!ok)
            return false;
        d->dirty = true;
        g.wake.notify_all();
        return true;
    });
}

void Subscribe(void* context, cue_abi::ConnectionCallback callback)
{
    GuardedVoid("subscribe", [&] {
        Log("subscribe");
        std::lock_guard<std::mutex> life(g.lifecycle);
        std::lock_guard<std::mutex> lock(g.mutex);
        g.context = context;
        g.callback = callback;
        if (!g.worker.joinable()) {
            g.stopping = false;
            g.worker = std::thread([] { GuardedVoid("worker", WorkerMain); });
        }
    });
}

void Unsubscribe()
{
    GuardedVoid("unsubscribe", [] {
        Log("unsubscribe");
        std::lock_guard<std::mutex> life(g.lifecycle);
        std::thread worker;
        {
            std::lock_guard<std::mutex> lock(g.mutex);
            g.stopping = true;
            g.callback = nullptr;
            g.context = nullptr;
            worker = std::move(g.worker);
        }
        g.wake.notify_all();
        { std::lock_guard<std::mutex> barrier(g.announce); }   // let an announcement in flight finish
        if (worker.joinable())
            worker.join();
        std::lock_guard<std::mutex> lock(g.mutex);
        g.dimms.clear();
    });
}

void SetMode(int32_t mode)
{
    GuardedVoid("setMode", [&] { Log("setMode(%d)%s", mode, mode == 1 ? " (detached)" : mode == 2 ? " (attached)" : ""); });
}

void FreeDeviceInfo(cue_abi::DeviceInfo* info)
{
    GuardedVoid("freeDeviceInfo", [&] { device::FreeDeviceInfo(info); });
}

void FreeDeviceView(cue_abi::DeviceView* view)
{
    GuardedVoid("freeDeviceView", [&] { device::FreeDeviceView(view); });
}

} // namespace

extern "C" {

__declspec(dllexport) int32_t CorsairPluginGetAPIVersion()
{
    return Guarded("getApiVersion", Settings{}.apiVersion, [] {
        static std::once_flag once;
        std::call_once(once, [] {
            winutil::SetLogFile(winutil::UserDataDir() + L"\\plugin.log", false);
            char exe[MAX_PATH] = {};
            GetModuleFileNameA(nullptr, exe, MAX_PATH);
            Log("trident-z5-for-icue %s loaded by %s", TZ5_VERSION_STRING, exe);
        });
        return GetSettings().apiVersion;
    });
}

__declspec(dllexport) uint32_t CorsairPluginGetFeatures()
{
    return Guarded("getFeatures", Settings{}.features, [] { return GetSettings().features; });
}

__declspec(dllexport) cue_abi::Instance* CorsairPluginGetInstance()
{
    return Guarded("getInstance", static_cast<cue_abi::Instance*>(nullptr), [] {
        Log("getInstance (api 0x%X, type %d, led group %d, base %d, per-DIMM offset %d)", GetSettings().apiVersion,
            GetSettings().deviceType, GetSettings().ledGroup, GetSettings().ledBase, GetSettings().perDimmOffset);
        auto* inst = new cue_abi::Instance{};
        inst->getDeviceInfo = GetDeviceInfo;
        inst->setLedsColors = SetLedsColors;
        inst->subscribe = Subscribe;
        inst->unsubscribe = Unsubscribe;
        inst->getDeviceView = GetDeviceView;
        inst->freeDeviceInfo = FreeDeviceInfo;
        inst->freeDeviceView = FreeDeviceView;
        inst->setMode = SetMode;
        return inst;
    });
}

__declspec(dllexport) void CorsairPluginFreeInstance(cue_abi::Instance* instance)
{
    GuardedVoid("freeInstance", [&] {
        Log("freeInstance");
        Unsubscribe();   // the worker must be gone before the DLL is unloaded
        delete instance;
    });
}

} // extern "C"
