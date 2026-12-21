#include "updwarn.h"
#include "update_url.h"
#include "version.h"

#include <mmsystem.h>
#ifdef _MSC_VER
#pragma comment(lib, "winmm.lib")
#endif

#include <cmath>
#include <string>
#include <vector>

using namespace ui;

namespace {
constexpr float kW = 540, kH = 700;
constexpr Color kRed = rgb(0xe5483b), kRedTx = rgb(0xff6b5e), kRedDark = rgb(0x3a1f1c);

std::wstring updateHost() {
    std::wstring u = STRWCLIP_UPDATE_URL;
    size_t p = u.find(L"://");
    if (p == std::wstring::npos) return L"the update server";
    u = u.substr(p + 3);
    p = u.find_first_of(L"/:?");
    return p == std::wstring::npos ? u : u.substr(0, p);
}

struct Row { const wchar_t* title; std::vector<std::wstring> lines; };
}

void UpdateWarning::open(HWND owner, std::function<void(bool)> done) {
    owner_ = owner;
    done_ = std::move(done);
    for (bool& b : ok_) b = false;
    if (!hwnd && !create(L"Turn on automatic updates?", WS_POPUP, WS_EX_DLGMODALFRAME, 0, 0, (int)kW, (int)kH, owner)) {
        if (done_) done_(false);
        return;
    }
    RECT o{}, me{};
    if (!owner || !GetWindowRect(owner, &o)) SystemParametersInfoW(SPI_GETWORKAREA, 0, &o, 0);
    GetWindowRect(hwnd, &me);
    const int w = me.right - me.left, h = me.bottom - me.top;
    int x = (o.left + o.right - w) / 2, y = (o.top + o.bottom - h) / 2;
    MONITORINFO mi{};
    mi.cbSize = sizeof mi;
    if (GetMonitorInfoW(MonitorFromRect(&o, MONITOR_DEFAULTTONEAREST), &mi)) {
        x = (std::max<int>)(mi.rcWork.left, (std::min<int>)(x, mi.rcWork.right - w));
        y = (std::max<int>)(mi.rcWork.top, (std::min<int>)(y, mi.rcWork.bottom - h));
    }
    SetWindowPos(hwnd, HWND_TOP, x, y, 0, 0, SWP_NOSIZE);
    if (owner) EnableWindow(owner, FALSE);
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    invalidate();
    if (HRSRC r = FindResourceW(nullptr, L"UPDWARN_WAV", MAKEINTRESOURCEW(10)))
        if (HGLOBAL g = LoadResource(nullptr, r))
            PlaySoundW(static_cast<LPCWSTR>(LockResource(g)), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

void UpdateWarning::finish(bool allow) {
    later([this, allow] {
        if (owner_) { EnableWindow(owner_, TRUE); SetForegroundWindow(owner_); }
        ShowWindow(hwnd, SW_HIDE);
        auto d = std::move(done_);
        done_ = nullptr;
        if (d) d(allow);
    });
}

LRESULT UpdateWarning::onMessage(UINT msg, WPARAM wp, LPARAM lp, bool& handled) {
    switch (msg) {
        case WM_NCHITTEST: {
            POINT p{ (short)LOWORD(lp), (short)HIWORD(lp) };
            ScreenToClient(hwnd, &p);
            if (p.y / scale() < 24) { handled = true; return HTCAPTION; }
            return 0;
        }
        case WM_CLOSE:
            handled = true;
            if (owner_) { EnableWindow(owner_, TRUE); SetForegroundWindow(owner_); }
            ShowWindow(hwnd, SW_HIDE);
            if (auto d = std::move(done_)) { done_ = nullptr; d(false); }
            return 0;
    }
    (void)wp;
    return 0;
}

void UpdateWarning::frame() {
    for (UINT k : keys)
        if ((k & 0xFFFF) == VK_ESCAPE) { finish(false); return; }
    const float W = width();
    fill({ 0, 0, W, height() }, rgb(0x181818));
    stroke({ 0, 0, W, height() }, col::line2);

    {
        const float cx = W / 2, cy = 60, r = 30, r2 = 26.5f;
        float a[16], b[16];
        for (int i = 0; i < 8; ++i) {
            const float t = 0.39269908f + i * 0.78539816f;
            a[2 * i] = cx + r * std::cos(t);  a[2 * i + 1] = cy + r * std::sin(t);
            b[2 * i] = cx + r2 * std::cos(t); b[2 * i + 1] = cy + r2 * std::sin(t);
        }
        polygon(a, 8, col::white);
        polygon(b, 8, kRed);
        fill({ cx - 2.5f, cy - 15, 5, 19 }, col::white, 2.5f);
        ellipse(cx, cy + 10.5f, 3, 3, col::white);
    }
    float y = 104;
    text({ 20, y, W - 40, 26 }, L"strwClip will connect to the internet", 20, col::white, Bold, Center);
    text({ 20, y + 26, W - 40, 26 }, L"and install programs on its own.", 20, col::white, Bold, Center);
    y += 60;
    text({ 20, y, W - 40, 18 }, L"Before turning this on, review what automatic updates will do.", 12, col::text3, Regular, Center);
    y += 32;

    const std::wstring host = updateHost();
    const Row rows[kRows] = {
        { L"Contact a server every day",
          { L"Once a day strwClip connects to " + host + L". That server",
            L"sees your IP address, when your PC is on, and which",
            L"strwClip version you run." } },
        { L"Download and run programs without asking",
          { L"New versions are downloaded and installed with your",
            L"Windows account's rights. An installer can read, change",
            L"or delete any of your files, including every clip." } },
        { L"Act while you're away",
          { L"After 10 minutes without mouse or keyboard input,",
            L"strwClip closes, updates and restarts itself. Whatever",
            L"was in the replay buffer at that moment is gone." } },
        { L"Trust one signing key, forever",
          { L"Only updates signed with the strwClip developer's key",
            L"are installed. If that key is ever stolen, whoever has",
            L"it can send any program to this PC." } },
    };
    const float x0 = 24, cw = W - 48;
    for (int i = 0; i < kRows; ++i) {
        const float h = 12 + 20 + 15.0f * (float)rows[i].lines.size() + 12;
        Rect card{ x0, y, cw, h };
        fill(card, col::card, 8);
        icon({ card.x + 10, card.y, 30, h }, ico::lock, 16, ok_[i] ? col::text3 : col::text2);
        text({ card.x + 44, card.y + 12, cw - 130, 20 }, rows[i].title, 13, ok_[i] ? col::text2 : col::white, Bold);
        for (size_t l = 0; l < rows[i].lines.size(); ++l)
            text({ card.x + 44, card.y + 32 + 15.0f * (float)l, cw - 130, 15 }, rows[i].lines[l], 12, col::text3);
        Rect b{ card.r() - 70, card.y + (h - 26) / 2, 56, 26 };
        if (!ok_[i]) {
            const bool hov = hovered(b);
            fill(b, hov ? rgb(0x4a2522) : kRedDark, 6);
            text(b, L"OK", 13, kRedTx, Semi, Center);
            if (clicked(b)) ok_[i] = true;
        } else {
            icon(b, ico::check, 14, col::text3);
        }
        y += h + 8;
    }
    y += 4;
    text({ 24, y, W - 48, 16 }, L"Your clips, settings and screen are never sent anywhere.", 12, col::text3, Regular, Center);
    text({ 24, y + 16, W - 48, 16 }, L"You can turn this off again in Settings → General.", 12, col::text3, Regular, Center);

    const float fy = height() - 60;
    lineH(0, W, fy, col::line);
    bool all = true;
    for (bool b : ok_) all = all && b;
    const Rect allow{ 24, fy + 15, 220, 32 };
    if (all) {
        fill(allow, hovered(allow) ? rgb(0x4a2522) : kRedDark, 6);
        text(allow, L"Allow automatic updates", 13, kRedTx, Semi, Center);
        if (clicked(allow)) finish(true);
    } else {
        button(allow, L"Allow automatic updates", Normal, 0, false);
    }
    if (button({ W - 124, fy + 15, 100, 32 }, L"Cancel", Normal)) finish(false);
    if (!all) text({ 254, fy + 15, W - 254 - 132, 32 }, L"Press OK on each item first", 11, col::disabled);
}
