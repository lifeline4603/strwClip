#include "app.h"

#include <mmsystem.h>
#include <shellapi.h>
#include <shlobj.h>

#include <cmath>
#include <cstring>

using namespace ui;

HICON makeLogoIcon(int size, bool active) {
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof bi;
    bi.bV5Width = size;
    bi.bV5Height = -size;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000; bi.bV5GreenMask = 0x0000FF00; bi.bV5BlueMask = 0x000000FF; bi.bV5AlphaMask = 0xFF000000;
    void* bits = nullptr;
    HDC dc = GetDC(nullptr);
    HBITMAP color = CreateDIBSection(dc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, dc);
    HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
    if (!color || !bits) return nullptr;

    const float barR = active ? 165.0f : 95.0f, barG = active ? 91.0f : 95.0f, barB = active ? 72.0f : 104.0f;
    const float triC = active ? 255.0f : 141.0f;
    const float k = 512.0f / size;
    const float sc = 368.0f / 507.0f;
    const float corner = 104.0f;
    const float halfW = std::max(7.5f, 0.75f * k / sc);
    const float bx = 3.0f + halfW, by0 = 3.0f + halfW, by1 = 510.0f - halfW;
    auto edge = [](float ax, float ay, float bx_, float by_, float px, float py) { return (bx_ - ax) * (py - ay) - (by_ - ay) * (px - ax); };
    uint32_t* px = static_cast<uint32_t*>(bits);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            float a = 0, r = 0, g = 0, b = 0;
            for (int sy = 0; sy < 4; ++sy) {
                for (int sx = 0; sx < 4; ++sx) {
                    const float iu = (x + (sx + 0.5f) / 4) * k, iv = (y + (sy + 0.5f) / 4) * k;
                    const float dx = std::max(0.0f, std::max(corner - iu, iu - (512 - corner)));
                    const float dy = std::max(0.0f, std::max(corner - iv, iv - (512 - corner)));
                    if (dx * dx + dy * dy > corner * corner) continue;
                    const float u = (iu - 256) / sc + 199.5f, v = (iv - 256) / sc + 256.5f;
                    const float cy = std::min(std::max(v, by0), by1);
                    if ((u - bx) * (u - bx) + (v - cy) * (v - cy) <= halfW * halfW) {
                        a += 1; r += barR; g += barG; b += barB;
                        continue;
                    }
                    const float e0 = edge(116, 93, 396, 256.5f, u, v), e1 = edge(396, 256.5f, 116, 420, u, v), e2 = edge(116, 420, 116, 93, u, v);
                    if (e0 >= 0 && e1 >= 0 && e2 >= 0) { a += 1; r += triC; g += triC; b += triC; }
                    else { a += 1; r += 0x16; g += 0x16; b += 0x16; }
                }
            }
            if (a == 0) { px[y * size + x] = 0; continue; }
            const float alpha = a / 16.0f;
            px[y * size + x] = ((uint32_t)(alpha * 255) << 24) | ((uint32_t)(r / a) << 16) | ((uint32_t)(g / a) << 8) | (uint32_t)(b / a);
        }
    }
    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmColor = color;
    ii.hbmMask = mask;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(color);
    DeleteObject(mask);
    return icon;
}

static std::vector<uint8_t> makeWav(bool ok) {
    const int rate = 48000;
    std::vector<int16_t> s(rate * 40 / 1000, 0);
    auto tone = [&](float f0, float f1, int ms, float vol) {
        int n = rate * ms / 1000;
        float ph = 0;
        for (int i = 0; i < n; ++i) {
            float t = (float)i / n;
            float env = std::min(1.0f, i / (rate * 0.004f)) * (1 - t) * (1 - t);
            float f = f0 + (f1 - f0) * t;
            ph += 6.2831853f * f / rate;
            s.push_back((int16_t)(std::sin(ph) * env * vol * 32767));
        }
    };
    auto gap = [&](int ms) { s.insert(s.end(), rate * ms / 1000, 0); };
    if (ok) { tone(880, 900, 55, 0.22f); gap(15); tone(1320, 1360, 90, 0.22f); }
    else    { tone(220, 200, 90, 0.30f); gap(40); tone(220, 200, 120, 0.30f); }

    std::vector<uint8_t> w(44 + s.size() * 2);
    auto u32 = [&](size_t o, uint32_t v) { memcpy(&w[o], &v, 4); };
    auto u16 = [&](size_t o, uint16_t v) { memcpy(&w[o], &v, 2); };
    memcpy(&w[0], "RIFF", 4); u32(4, (uint32_t)w.size() - 8); memcpy(&w[8], "WAVEfmt ", 8);
    u32(16, 16); u16(20, 1); u16(22, 1); u32(24, rate); u32(28, rate * 2); u16(32, 2); u16(34, 16);
    memcpy(&w[36], "data", 4); u32(40, (uint32_t)s.size() * 2);
    memcpy(&w[44], s.data(), s.size() * 2);
    return w;
}

void playSaveSound(bool ok) {
    static const std::vector<uint8_t> good = makeWav(true), bad = makeWav(false);
    const auto& w = ok ? good : bad;
    PlaySoundW(reinterpret_cast<LPCWSTR>(w.data()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

void playMarkSound() {
    static const std::vector<uint8_t> w = [] {
        std::vector<uint8_t> v = makeWav(true);
        const int rate = 48000, n = rate * 60 / 1000;
        v.assign(v.begin(), v.begin() + 44);
        float ph = 0;
        for (int i = 0; i < n; ++i) {
            const float t = (float)i / n, env = std::min(1.0f, i / (rate * 0.003f)) * (1 - t) * (1 - t);
            ph += 6.2831853f * 1050 / rate;
            const int16_t s = (int16_t)(std::sin(ph) * env * 0.18f * 32767);
            v.push_back((uint8_t)s); v.push_back((uint8_t)(s >> 8));
        }
        const uint32_t riff = (uint32_t)v.size() - 8, data = (uint32_t)v.size() - 44;
        memcpy(&v[4], &riff, 4); memcpy(&v[40], &data, 4);
        return v;
    }();
    PlaySoundW(reinterpret_cast<LPCWSTR>(w.data()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

void openInExplorer(const std::wstring& file) {
    PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(file.c_str());
    if (pidl) {
        SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
        ILFree(pidl);
    }
}

std::wstring editorExe() {
    const std::wstring p = exeDir() + L"\\strwclip-edit.exe";
    return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES ? p : std::wstring();
}

void openInEditor(const std::wstring& clip) {
    const std::wstring exe = editorExe();
    if (exe.empty()) return;
    const std::wstring args = L"\"" + clip + L"\"";
    ShellExecuteW(nullptr, L"open", exe.c_str(), args.c_str(), exeDir().c_str(), SW_SHOWNORMAL);
}

class TrayMenu : public Window {
public:
    void show(POINT at) {
        const float W = 308;
        std::wstring upT, upH;
        const float H = 6 + 54 + 6 + 32.0f * saveRows().size() + 9 + 32 * 3 + 9 + 32 * 2 + 6 + (app().uploadLine(upT, upH) ? 32.0f : 0.0f);
        if (hwnd) SetWindowPos(hwnd, nullptr, 0, 0, (int)std::lround(W * scale()), (int)std::lround(H * scale()), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        if (!hwnd) create(L"strwClip", WS_POPUP, WS_EX_TOOLWINDOW | WS_EX_TOPMOST, 0, 0, (int)W, (int)H);
        MONITORINFO mi{};
        mi.cbSize = sizeof mi;
        GetMonitorInfoW(MonitorFromPoint(at, MONITOR_DEFAULTTONEAREST), &mi);
        RECT rc;
        GetWindowRect(hwnd, &rc);
        int w = rc.right - rc.left, h = rc.bottom - rc.top;
        int x = std::max<int>(mi.rcWork.left, std::min<int>(at.x - w, mi.rcWork.right - w));
        int y = at.y - h;
        if (y < mi.rcWork.top) y = at.y;
        y = std::max<int>(mi.rcWork.top, std::min<int>(y, mi.rcWork.bottom - h));
        SetWindowPos(hwnd, HWND_TOPMOST, x, y, 0, 0, SWP_NOSIZE | SWP_SHOWWINDOW);
        SetForegroundWindow(hwnd);
        invalidate();
    }
    void hide() { if (hwnd) ShowWindow(hwnd, SW_HIDE); }

protected:
    static std::vector<int> saveRows() {
        const Config& c = app().cfg;
        std::vector<int> out;
        for (size_t i = 0; i < c.hotkeys.size(); ++i)
            if (c.hotkeys[i].vk || c.hotkeys[i].seconds <= c.maxClipSeconds()) out.push_back((int)i);
        return out;
    }
    LRESULT onMessage(UINT msg, WPARAM wp, LPARAM, bool& handled) override {
        if (msg == WM_ACTIVATE && LOWORD(wp) == WA_INACTIVE) { hide(); handled = true; }
        if (msg == WM_KEYDOWN && wp == VK_ESCAPE) { hide(); handled = true; }
        return 0;
    }

    bool item(float& y, wchar_t glyph, const std::wstring& label, const std::wstring& hint, bool enabled = true) {
        Rect r{ 6, y, width() - 12, 32 };
        y += 32;
        bool hov = enabled && hovered(r);
        if (hov) fill(r, col::line, 5);
        Color fg = enabled ? col::text : col::disabled;
        icon({ r.x + 6, r.y, 22, r.h }, glyph, 13, enabled ? (hov ? col::text : col::text3) : col::disabled);
        text({ r.x + 36, r.y, r.w - 120, r.h }, label, 13, fg);
        if (!hint.empty()) text({ r.r() - 100, r.y, 90, r.h }, hint, 11, enabled ? col::text3 : col::disabled, Regular, Right);
        return enabled && clicked(r);
    }
    void separator(float& y) { lineH(14, width() - 14, y + 4.5f, col::line); y += 9; }

    void frame() override {
        App& a = app();
        fill({ 0, 0, width(), height() }, col::bg);
        stroke({ 0, 0, width(), height() }, col::line);

        Rect hd{ 6, 6, width() - 12, 54 };
        fill(hd, rgb(0x161616), 5);
        fill({ hd.x + 8, hd.y + 10, 2, 18 }, col::accent);
        float x = hd.x + 18;
        text({ x, hd.y + 8, 140, 22 }, L"Strawhat Fanclub", 14, col::white);
        x += textWidth(L"Strawhat Fanclub", 14) + 8;
        fill({ x, hd.y + 18, 10, 3 }, col::white);
        text({ x + 17, hd.y + 8, 100, 22 }, L"strwClip", 14, col::white);
        Color dot = a.recording() ? col::accentTx : (a.paused ? col::text3 : col::warn);
        ellipse(hd.x + 21, hd.y + 39, 3.5f, 3.5f, dot);
        text({ hd.x + 30, hd.y + 30, hd.w - 36, 18 }, a.statusLine(), 12, col::text3);

        float y = hd.b() + 6;
        const bool rec = a.recording();
        App::Command cmd = (App::Command)-1;
        for (int i : saveRows()) {
            const Hotkey& h = a.cfg.hotkeys[i];
            if (item(y, ico::save, L"Save last " + formatDuration(h.seconds), widen(hotkeyName(h)), rec)) cmd = (App::Command)(App::CmdSave + i);
        }
        separator(y);
        if (item(y, ico::video, L"Clip library", L"")) cmd = App::CmdLibrary;
        if (item(y, ico::folder, L"Open clips folder", L"")) cmd = App::CmdOpenFolder;
        if (item(y, ico::gear, L"Settings", L"")) cmd = App::CmdSettings;
        std::wstring up, upHint;
        if (a.uploadLine(up, upHint) && item(y, ico::upload, up, upHint)) cmd = App::CmdUploads;
        separator(y);
        if (item(y, a.paused ? ico::play : ico::pause, a.paused ? L"Resume buffer" : L"Pause buffer", L"")) cmd = App::CmdPause;
        if (item(y, ico::power, L"Quit strwClip", L"")) cmd = App::CmdQuit;
        if (cmd != (App::Command)-1) { hide(); a.post(cmd); }
    }
};

TrayMenuPtr makeTrayMenu() { return TrayMenuPtr(new TrayMenu()); }
void TrayMenuDel::operator()(TrayMenu* m) const { delete m; }
void showTrayMenu(TrayMenu& m, POINT at) { m.show(at); }

class Toast : public Window {
public:
    void show(const ToastInfo& info) {
        info_ = info;
        ++serial_;
        const float W = 364;
        // must match frame()
        const bool hasButton = info_.updateButton || info_.settingsButton || info_.logButton || info_.libraryButton;
        const float H = info_.kind == ToastInfo::Saved ? 44 + 54 + 12 + 30 + 14.0f
                                                       : 44 + 60 + (hasButton ? 28 + 14.0f : 0.0f);
        if (!hwnd) create(L"strwClip", WS_POPUP, WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, 0, 0, (int)W, (int)H);
        else SetWindowPos(hwnd, nullptr, 0, 0, (int)std::lround(W * scale()), (int)std::lround(H * scale()), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        RECT work;
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        RECT rc;
        GetWindowRect(hwnd, &rc);
        int m = (int)std::lround(16 * scale());
        SetWindowPos(hwnd, HWND_TOPMOST, work.right - (rc.right - rc.left) - m, work.bottom - (rc.bottom - rc.top) - m, 0, 0,
                     SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        SetTimer(hwnd, 1, 6000, nullptr);
        if (info_.progress) SetTimer(hwnd, 2, 100, nullptr); else KillTimer(hwnd, 2);
        invalidate();
    }
    void endProgress() { if (info_.progress) hide(); }
    void hide() { if (hwnd) { KillTimer(hwnd, 1); KillTimer(hwnd, 2); info_.progress = false; ShowWindow(hwnd, SW_HIDE); } }

protected:
    LRESULT onMessage(UINT msg, WPARAM wp, LPARAM, bool& handled) override {
        if (msg == WM_TIMER && wp == 2) { invalidate(); handled = true; return 0; }
        if (msg == WM_TIMER && wp == 1) {
            if (info_.progress && app().jobs.pending(info_.path, ClipJobs::Discord)) return 0;
            if (mouseInside) return 0;
            hide();
            handled = true;
        }
        if (msg == WM_MOUSEACTIVATE) { handled = true; return MA_NOACTIVATE; }
        if (msg == WM_MOUSELEAVE) SetTimer(hwnd, 1, 2500, nullptr);
        return 0;
    }

    void frame() override {
        fill({ 0, 0, width(), height() }, col::bg);
        stroke({ 0, 0, width(), height() }, col::line);
        Color bar = info_.kind == ToastInfo::Failed ? col::warn : col::accent;
        fill({ 0, 0, 3, height() }, bar);

        float x = 15, y = 12;
        logo(x, y + 4, 14);
        text({ x + 21, y, 220, 22 }, L"Strawhat Fanclub · strwClip", 12, col::text3);
        text({ width() - 80, y, 40, 22 }, L"now", 11, col::text3, Regular, Right);
        if (iconButton({ width() - 34, y, 22, 22 }, ico::close, col::text3, 9)) { hide(); return; }
        y += 32;

        App& a = app();
        if (info_.kind == ToastInfo::Saved) {
            Rect th{ x, y, 96, 54 };
            fill(th, rgb(0x2a2a2a), 4);
            if (!info_.thumb.empty()) {
                image(th, info_.thumb.data(), info_.thumbW, info_.thumbH, serial_);
            } else {
                icon(th, ico::video, 18, col::text3);
            }
            std::wstring dur = formatDuration((int)std::lround(info_.seconds));
            float bw = textWidth(dur, 10) + 8;
            fill({ th.r() - bw - 4, th.b() - 17, bw, 14 }, rgb(0, 0.7f), 3);
            text({ th.r() - bw - 4, th.b() - 17, bw, 14 }, dur, 10, col::text, Regular, Center);

            float tx = th.r() + 12, tw = width() - tx - 14;
            text({ tx, y + 2, tw, 14 }, info_.heading, 10, col::accentTx, Bold, Left, 1.4f);
            text({ tx, y + 17, tw, 20 }, info_.title, 14, col::white, Bold);
            text({ tx, y + 37, tw, 16 }, info_.detail, 12, col::text3);
            y += 54 + 12;
            const bool share = canCompress();
            float bx = x;
            if (share) {
                if (button({ bx, y, 104, 30 }, L"Discord", Normal, ico::share)) { later([p = info_.path] { app().discordCopy(p, true); }); hide(); return; }
                bx += 112;
            }
            if (button({ bx, y, 80, 30 }, L"Play", Normal, ico::play)) {
                later([p = info_.path] { ShellExecuteW(nullptr, L"open", p.c_str(), nullptr, nullptr, SW_SHOWNORMAL); });
                hide();
            }
            if (!editorExe().empty() && button({ bx + 88, y, 80, 30 }, L"Edit", Normal, ico::edit)) {
                later([p = info_.path] { openInEditor(p); });
                hide();
            }
            if (iconButton({ width() - 14 - 34, y, 34, 30 }, ico::folder, col::text2, 14)) { later([p = info_.path] { openInExplorer(p); }); hide(); }
        } else {
            Color hc = info_.kind == ToastInfo::Failed ? col::warn : col::accentTx;
            text({ x, y, width() - 30, 14 }, info_.heading, 10, hc, Bold, Left, 1.4f);
            text({ x, y + 16, width() - 30, 20 }, info_.title, 14, col::white, Bold);
            if (info_.progress) {
                const ClipJobs::Status st = a.jobs.status();
                const float p = st.active && st.kind == ClipJobs::Discord ? st.progress : 0;
                Rect bar{ x, y + 41, width() - 30, 6 };
                fill(bar, col::line, 3);
                fill({ bar.x, bar.y, std::max(6.0f, bar.w * p), bar.h }, col::accent, 3);
            } else {
                text({ x, y + 36, width() - 30, 16 }, info_.detail, 12, col::text3);
            }
            y += 60;
            if (info_.updateButton) {
                if (button({ x, y, 130, 28 }, L"Update now", Accent, ico::download)) { hide(); a.post(App::CmdUpdateNow); }
            } else if (info_.libraryButton) {
                if (button({ x, y, 130, 28 }, L"Clip library", Normal, ico::video)) { hide(); a.post(App::CmdLibrary); }
            } else if (info_.settingsButton) {
                if (button({ x, y, 110, 28 }, L"Settings", Normal, ico::gear)) { hide(); a.post(App::CmdSettings); }
            } else if (info_.logButton) {
                if (button({ x, y, 130, 28 }, L"Open log", Normal, ico::edit)) {
                    later([] { std::wstring log = exeDir() + L"\\strwclip.log"; ShellExecuteW(nullptr, L"open", L"notepad.exe", log.c_str(), nullptr, SW_SHOWNORMAL); });
                    hide();
                }
            }
        }
    }

private:
    ToastInfo info_;
    uint64_t serial_ = 0;
};

ToastPtr makeToast() { return ToastPtr(new Toast()); }
void ToastDel::operator()(Toast* t) const { delete t; }
void showToastWindow(Toast& t, const ToastInfo& info) { t.show(info); }
void hideProgressToast(Toast& t) { t.endProgress(); }
