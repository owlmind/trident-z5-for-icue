// SPDX-License-Identifier: GPL-2.0-or-later
//
// Structure filling follows derdiggn/msi-gpu-for-icue (GPL-2.0-or-later).
#include "device_description.h"

#include "../common/winutil.h"

#include <windows.h>
#include <bcrypt.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace device {
namespace {

char* Dup(const std::string& s)
{
    return _strdup(s.c_str());
}

cue_abi::Image* MakeImage(const char* file, const std::wstring& pluginDir)
{
    std::string rel = std::string("images/dimm/") + file;
    std::wstring full = pluginDir + L"\\images\\dimm\\";
    for (const char* c = file; *c; ++c)
        full += static_cast<wchar_t>(*c);
    auto* img = new cue_abi::Image;
    img->path = Dup(rel);
    img->hash = Dup(Sha256File(full));
    if (!*img->hash)
        winutil::Log("image missing: %s", rel.c_str());
    return img;
}

void FreeImage(cue_abi::Image* img)
{
    if (!img)
        return;
    free(img->path);
    free(img->hash);
    delete img;
}

} // namespace

std::string Sha256File(const std::wstring& path)
{
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f)
        return "";
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    unsigned char digest[32] = {};
    bool ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 &&
              BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0;
    unsigned char buf[16384];
    size_t n;
    while (ok && (n = fread(buf, 1, sizeof(buf), f)) > 0)
        ok = BCryptHashData(hash, buf, static_cast<ULONG>(n), 0) == 0;
    ok = ok && !ferror(f) && BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0;
    if (hash)
        BCryptDestroyHash(hash);
    if (alg)
        BCryptCloseAlgorithmProvider(alg, 0);
    fclose(f);
    if (!ok)
        return "";
    std::string hex;
    char h[3];
    for (unsigned char c : digest) {
        std::snprintf(h, sizeof(h), "%02x", c);
        hex += h;
    }
    return hex;
}

cue_abi::DeviceInfo* BuildDeviceInfo(const Params& p)
{
    auto* info = new cue_abi::DeviceInfo{};
    info->deviceName = Dup(p.name);
    info->deviceType = p.deviceType;
    info->deviceId = Dup(p.id);
    info->numberOfDeviceView = 1;
    info->thumbnail = MakeImage("thumbnail.png", p.pluginDir);
    info->promoImage = MakeImage("promo.png", p.pluginDir);

    const int n = p.layout.count;
    info->ledPositions = new cue_abi::LedPositions;
    info->ledPositions->numberOfLed = n;
    info->ledPositions->ledPosition = new cue_abi::LedPosition[static_cast<size_t>(n)];
    LightBar bar;
    const double step = double(bar.right - bar.left) / (n > 0 ? n : 1);
    for (int i = 0; i < n; ++i) {
        auto& pos = info->ledPositions->ledPosition[i];
        pos = {};
        pos.ledId = led::IdFor(p.layout, i);
        pos.x = bar.left + step * (i + 0.5);   // centre of the LED's segment, so spatial effects line up
        pos.y = (bar.top + bar.bottom) / 2.0;
    }
    return info;
}

void FreeDeviceInfo(cue_abi::DeviceInfo* info)
{
    if (!info)
        return;
    free(info->deviceName);
    free(info->deviceId);
    FreeImage(info->thumbnail);
    FreeImage(info->promoImage);
    if (info->ledPositions) {
        delete[] info->ledPositions->ledPosition;
        delete info->ledPositions;
    }
    delete info;
}

cue_abi::DeviceView* BuildDeviceView(const Params& p)
{
    auto* view = new cue_abi::DeviceView{};
    view->view = MakeImage("device_view.png", p.pluginDir);
    view->mask = MakeImage("device_view_mask.png", p.pluginDir);   // iCUE shows no picture without it
    view->actionZones = nullptr;

    const int n = p.layout.count;
    view->ledView = new cue_abi::LedViews;
    view->ledView->numberOfLed = n;
    view->ledView->view = new cue_abi::LedView[static_cast<size_t>(n)];
    LightBar bar;
    const double step = double(bar.right - bar.left) / (n > 0 ? n : 1);
    for (int i = 0; i < n; ++i) {
        int x0 = bar.left + int(step * i) + (i > 0 ? 3 : 0);
        int x1 = bar.left + int(step * (i + 1)) - (i + 1 < n ? 3 : 0);
        char path[160];
        std::snprintf(path, sizeof(path), "M %d %d L %d %d L %d %d L %d %d Z", x0, bar.top, x1, bar.top, x1,
                      bar.bottom, x0, bar.bottom);
        auto& v = view->ledView->view[i];
        v.ledId = led::IdFor(p.layout, i);
        v.path = Dup(path);
        v.appearance = cue_abi::ZoneAppearance::SvgPath;
        v.text = nullptr;
    }
    return view;
}

void FreeDeviceView(cue_abi::DeviceView* view)
{
    if (!view)
        return;
    FreeImage(view->view);
    FreeImage(view->mask);
    if (view->ledView) {
        for (int32_t i = 0; i < view->ledView->numberOfLed; ++i)
            free(view->ledView->view[i].path);
        delete[] view->ledView->view;
        delete view->ledView;
    }
    delete view;
}

} // namespace device
