#include "app.h"
#include "audio.h"
#include "library.h"
#include "updwarn.h"

#include <shellapi.h>
#include <shobjidl.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <map>

using namespace ui;

namespace {
enum Page { PClips, PRecording, PHotkeys, PAudio, PUpload, PGeneral, PCount };
static_assert(PUpload == kSettingsUploadPage, "app.h page id");
static_assert(PClips == kSettingsClipsPage, "app.h page id");
constexpr float kW = 760, kH = 580, kTitle = 32, kNav = 172;
constexpr int kMaxTracks = 6;

bool sameName(const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) == 0; }

bool pickFolder(HWND owner, std::wstring& out) {
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return false;
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    dlg->SetTitle(L"Clips folder");
    bool ok = false;
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) { out = path; ok = true; CoTaskMemFree(path); }
            item->Release();
        }
    }
    dlg->Release();
    return ok;
}
bool pickExe(HWND owner, std::wstring& out) {
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return false;
    COMDLG_FILTERSPEC filter[] = { { L"proton-drive.exe", L"*.exe" } };
    dlg->SetFileTypes(1, filter);
    dlg->SetTitle(L"Find proton-drive.exe");
    bool ok = false;
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) { out = path; ok = true; CoTaskMemFree(path); }
            item->Release();
        }
    }
    dlg->Release();
    return ok;
}

std::wstring sizeText(int64_t bytes) {
    wchar_t b[32];
    if (bytes >= 1000000000) swprintf(b, 32, L"%.2f GB", bytes / 1e9);
    else swprintf(b, 32, L"%.1f MB", bytes / 1e6);
    return b;
}

std::wstring agoText(int64_t t) {
    int64_t d = (int64_t)time(nullptr) - t;
    if (d < 60) return L"just now";
    if (d < 3600) return std::to_wstring(d / 60) + L" min ago";
    if (d < 86400) return std::to_wstring(d / 3600) + L" h ago";
    return std::to_wstring(d / 86400) + L" d ago";
}
}

class SettingsWindow : public Window {
public:
    void open(int page = -1) {
        if (page >= 0 && page < PCount) { page_ = page; if (page == PAudio) apps_ = runningAudioApps(); }
        if (!hwnd) {
            create(L"strwClip Settings", WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU, WS_EX_APPWINDOW, 0, 0, (int)kW, (int)kH);
            SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)app().iconBig);
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)app().iconSmall);
            RECT work, rc;
            SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
            GetWindowRect(hwnd, &rc);
            SetWindowPos(hwnd, nullptr, work.left + (work.right - work.left - (rc.right - rc.left)) / 2,
                         work.top + (work.bottom - work.top - (rc.bottom - rc.top)) / 2, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
        }
        if (!IsWindowVisible(hwnd)) {
            draft_ = app().cfg;
            refreshLists();
            focus = 0;
            addingTrack_ = -1;
        }
        ShowWindow(hwnd, IsIconic(hwnd) ? SW_RESTORE : SW_SHOW);
        if (!SetForegroundWindow(hwnd)) {
            SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
            SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        }
        SetTimer(hwnd, 2, 66, nullptr);
        invalidate();
    }
    void configChanged() { draft_ = app().cfg; invalidate(); }

protected:
    LRESULT onMessage(UINT msg, WPARAM wp, LPARAM lp, bool& handled) override {
        switch (msg) {
            case WM_NCHITTEST: {
                POINT p{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
                ScreenToClient(hwnd, &p);
                float x = p.x / scale(), y = p.y / scale();
                if (y >= 0 && y < kTitle && x < width() - 92) { handled = true; return HTCAPTION; }
                return 0;
            }
            case WM_TIMER:
                if (wp == 2 && page_ == PClips && !IsIconic(hwnd) && GetTickCount64() - libScan_ > 2000) invalidate();
                if (wp == 2 && (page_ == PAudio || page_ == PUpload || page_ == PGeneral || (page_ == PClips && app().jobs.status().active)) && !IsIconic(hwnd)) invalidate();
                return 0;
            case WM_CLOSE:
                hideWindow();
                handled = true;
                return 0;
            case WM_KEYDOWN:
                if (wp == VK_ESCAPE && focus == 0 && !anyPopup() && !escSwallow_) { hideWindow(); handled = true; }
                return 0;
        }
        return 0;
    }

    void frame() override;

private:
    void hideWindow() {
        focus = 0;
        delPath_.clear();
        libMessage_.clear();
        lib_.clear();
        libScan_ = 0;
        updateCapture();
        KillTimer(hwnd, 2);
        ShowWindow(hwnd, SW_HIDE);
    }
    void refreshLists() {
        monitors_ = listMonitors();
        mics_ = micDevices();
        apps_ = runningAudioApps();
    }
    void updateCapture() {
        bool cap = focus >= 101 && focus <= 109;
        if (cap != capturing_) { capturing_ = cap; app().suspendHotkeys(cap); }
    }

    void titleBar();
    void nav();
    void pageRecording(float x0, float& y, float cw);
    void pageHotkeys(float x0, float& y, float cw);
    void pageAudio(float x0, float& y, float cw);
    void pageUpload(float x0, float& y, float cw);
    void pageGeneral(float x0, float& y, float cw);
    void pageUpdates(float x0, float& y, float cw);
    void pageClips(float x0, float& y, float cw);
    bool hotkeyField(int id, Rect r, Hotkey& h);
    void trackCard(float x0, float& y, float cw, size_t i, int number, int& removeTrack);
    void badge(Rect r, const std::wstring& s, bool on);
    float meterValue(int configIndex);
    double bufferMB() const {
        const int sec = draft_.maxClipSeconds();
        int tracks = draft_.audioMode == Config::Desktop ? 1 : (int)draft_.tracks.size();
        if (draft_.mic) ++tracks;
        return ((double)draft_.bitrate() * (sec + 1) + (double)draft_.audioBitrate * tracks * (sec + 3)) / 8 / 1e6 * 1.05;
    }
    void hint(float x, float& y, float w, const std::wstring& s, Color c = col::text3) {
        text({ x, y, w, 18 }, s, 12, c);
        y += 22;
    }

    Config draft_;
    int page_ = PRecording;
    float scroll_[PCount] = {};
    std::vector<std::wstring> monitors_, apps_;
    std::vector<std::pair<std::wstring, std::wstring>> mics_;
    int addingTrack_ = -1;
    std::wstring addText_;
    std::map<int, float> meters_;
    bool dirty_ = false;
    bool capturing_ = false;
    bool escSwallow_ = false;
    std::wstring cliFound_, cliFor_ = L"?";
    std::vector<std::wstring> existing_;
    bool gamesOpen_ = false;
    uint64_t existingTick_ = 0;
    uint64_t cliTick_ = 0;
    ClipLibrary lib_;
    UpdateWarning updWarn_;
    uint64_t libScan_ = 0;
    int libFilter_ = 0;
    size_t libLimit_ = 60;
    std::vector<std::wstring> libGames_;
    Rect content_{};
    std::wstring delPath_;
    std::wstring libMessage_;
};

void SettingsWindow::frame() {
    const std::string cur = configText(app().cfg);
    dirty_ = configText(draft_) != cur;

    fill({ 0, 0, width(), height() }, col::bg);
    stroke({ 0, 0, width(), height() }, col::line);
    titleBar();
    nav();

    Rect panel{ kNav, kTitle, width() - kNav - 8, height() - kTitle - 8 };
    fill(panel, col::panel, 8);
    stroke(panel, col::card, 8);

    static const wchar_t* titles[PCount] = { L"CLIPS", L"RECORDING", L"HOTKEYS", L"AUDIO", L"UPLOAD", L"GENERAL" };
    static const wchar_t* subs[PCount] = {
        L"Your saved clips, newest first",
        L"What the replay buffer records",
        L"Global shortcuts, they work in games too",
        L"Each track is a separate stream in the .mp4 (A1, A2… in Premiere)",
        L"Proton Drive, while no game is running",
        L"Startup, sounds and notifications",
    };
    const float px = panel.x + 20;
    float tw = textWidth(titles[page_], 22, Bold, 0.5f);
    text({ px, panel.y + 14, tw + 4, 32 }, titles[page_], 22, col::text, Bold, Left, 0.5f);
    text({ px + tw + 14, panel.y + 20, panel.w - tw - 60, 24 }, subs[page_], 12, col::text3);

    const float footerH = dirty_ ? 52.0f : 0.0f;
    Rect content{ panel.x + 1, panel.y + 56, panel.w - 2, panel.h - 57 - footerH };
    float& sc = scroll_[page_];
    float wheel = takeWheel(content);
    sc -= wheel * 48;

    pushClip(content);
    content_ = content;
    const float x0 = px, cw = panel.w - 40;
    float y = content.y + 2 - sc;
    const float yStart = y;
    switch (page_) {
        case PClips:     pageClips(x0, y, cw); break;
        case PRecording: pageRecording(x0, y, cw); break;
        case PHotkeys:   pageHotkeys(x0, y, cw); break;
        case PAudio:     pageAudio(x0, y, cw); break;
        case PUpload:    pageUpload(x0, y, cw); break;
        case PGeneral:   pageGeneral(x0, y, cw); break;
    }
    popClip();
    const float contentH = y - yStart + 16;
    const float maxScroll = std::max(0.0f, contentH - content.h);
    sc = std::max(0.0f, std::min(sc, maxScroll));
    if (maxScroll > 0) {
        float bh = content.h * content.h / contentH;
        float by = content.y + (content.h - bh) * (sc / maxScroll);
        fill({ panel.r() - 7, by + 2, 3, bh - 4 }, col::line2, 1.5f);
    }

    if (dirty_) {
        Rect f{ panel.x + 1, panel.b() - footerH, panel.w - 2, footerH - 1 };
        fill(f, col::panel, 8);
        lineH(f.x, f.r(), f.y + 0.5f, col::card);
        const bool restart = App::needsRestart(app().cfg, draft_);
        icon({ f.x + 18, f.y, 16, f.h }, restart ? ico::warning : ico::edit, 13, restart ? col::warn : col::text3);
        text({ f.x + 42, f.y, f.w - 290, f.h },
             restart ? L"Saving restarts the buffer (it starts empty)" : L"Unsaved changes", 12, col::text2);
        if (button({ f.r() - 214, f.y + 11, 96, 30 }, L"Revert", Ghost)) { draft_ = app().cfg; focus = 0; }
        if (button({ f.r() - 110, f.y + 11, 96, 30 }, L"Save", Accent, ico::check)) {
            focus = 0;
            updateCapture();
            app().applySettings(draft_);
            draft_ = app().cfg;
        }
    }
    updateCapture();
}

void SettingsWindow::titleBar() {
    fill({ 4, 6, 2, 20 }, col::accent);
    float x = 12;
    text({ x, 0, 150, kTitle }, L"Strawhat Fanclub", 14, col::white);
    x += textWidth(L"Strawhat Fanclub", 14);
    fill({ x + 9, 15, 10, 3 }, col::white);
    x += 26;
    text({ x, 0, 80, kTitle }, L"strwClip", 14, col::white);
    x += textWidth(L"strwClip", 14) + 10;
    text({ x, 1, 100, kTitle }, L"SETTINGS", 11, col::text3, Bold, Left, 0.9f);

    Rect mn{ width() - 93, 1, 46, kTitle - 1 }, cl{ width() - 47, 1, 46, kTitle - 1 };
    if (hovered(mn)) fill(mn, col::line);
    icon(mn, ico::minimize, 10, col::text2);
    if (clicked(mn)) ShowWindow(hwnd, SW_MINIMIZE);
    if (hovered(cl)) fill(cl, rgb(0xc42b1c));
    icon(cl, ico::close, 10, hovered(cl) ? col::white : col::text2);
    if (clicked(cl)) hideWindow();
}

void SettingsWindow::nav() {
    static const wchar_t* names[PCount] = { L"Clips", L"Recording", L"Hotkeys", L"Audio", L"Upload", L"General" };
    static const wchar_t glyphs[PCount] = { ico::play, ico::video, ico::keyboard, ico::volume, ico::upload, ico::gear };
    float y = kTitle + 6;
    for (int i = 0; i < PCount; ++i) {
        Rect r{ 8, y, kNav - 16, 36 };
        bool on = page_ == i, hov = hovered(r);
        if (on) {
            fill(r, col::line, 5);
            fill({ r.x, r.y + 9, 3, r.h - 18 }, col::accent, 1.5f);
        } else if (hov) {
            fill(r, rgb(0x1b1b1b), 5);
        }
        icon({ r.x + 10, r.y, 18, r.h }, glyphs[i], 14, on ? col::text : col::text3);
        text({ r.x + 38, r.y, r.w - 44, r.h }, names[i], 13, on ? col::text : hov ? col::text : col::text2, on ? Semi : Regular);
        if (clicked(r) && !on) { page_ = i; focus = 0; closePopup(); addingTrack_ = -1; delPath_.clear(); if (i == PAudio) apps_ = runningAudioApps(); }
        y += 38;
    }
    text({ 18, height() - 42, 120, 24 }, std::wstring(L"v") + kVersion, 11, col::text3);
}

void SettingsWindow::badge(Rect r, const std::wstring& s, bool on) {
    fill(r, on ? col::accent : col::line, 3);
    text(r, s, 11, on ? col::white : col::text3, Bold, Center);
}

float SettingsWindow::meterValue(int configIndex) {
    float v = 0;
    for (const auto& m : app().engine.meters()) if (m.configTrack == configIndex) v = m.level;
    float& s = meters_[configIndex];
    s = std::max(v, s * 0.8f);
    return dirty_ ? 0 : s;
}

void SettingsWindow::pageRecording(float x0, float& y, float cw) {
    auto row = [&](const wchar_t* lbl) {
        label({ x0, y, 120, 32 }, lbl);
        Rect r{ x0 + 130, y, cw - 130, 32 };
        y += 44;
        return r;
    };

    {
        std::vector<std::wstring> opts = monitors_;
        if (opts.empty()) opts.push_back(L"Monitor 1");
        int sel = std::min<int>(draft_.monitorIndex, (int)opts.size() - 1);
        if (dropdown(1, { x0 + 130, y, 300, 32 }, opts, sel)) draft_.monitorIndex = sel;
        row(L"MONITOR");
    }
    {
        std::vector<std::pair<int, int>> res = { { 0, 0 }, { 2560, 1440 }, { 1920, 1080 }, { 1600, 900 }, { 1280, 720 } };
        auto it = std::find(res.begin(), res.end(), std::make_pair(draft_.outWidth, draft_.outHeight));
        if (it == res.end()) { res.push_back({ draft_.outWidth, draft_.outHeight }); it = res.end() - 1; }
        std::vector<std::wstring> opts;
        for (auto& r : res) opts.push_back(r.first ? std::to_wstring(r.first) + L" × " + std::to_wstring(r.second) : L"Native (monitor size)");
        int sel = (int)(it - res.begin());
        if (dropdown(2, { x0 + 130, y, 300, 32 }, opts, sel)) { draft_.outWidth = res[sel].first; draft_.outHeight = res[sel].second; }
        row(L"RESOLUTION");
    }
    {
        std::vector<int> fps = { 30, 60, 120, 144 };
        if (std::find(fps.begin(), fps.end(), draft_.fps) == fps.end()) fps.push_back(draft_.fps);
        std::vector<std::wstring> opts;
        for (int f : fps) opts.push_back(std::to_wstring(f) + L" fps");
        int sel = (int)(std::find(fps.begin(), fps.end(), draft_.fps) - fps.begin());
        if (dropdown(3, { x0 + 130, y, 300, 32 }, opts, sel)) draft_.fps = fps[sel];
        row(L"FRAME RATE");
    }
    {
        std::vector<int> br = { 10, 15, 20, 25, 30, 40, 50, 60, 80 };
        if (std::find(br.begin(), br.end(), draft_.bitrateMbps) == br.end()) br.push_back(draft_.bitrateMbps);
        std::sort(br.begin(), br.end());
        std::vector<std::wstring> opts;
        for (int b : br) opts.push_back(std::to_wstring(b) + L" Mbit/s" + (b == 30 ? L"  · default" : L""));
        int sel = (int)(std::find(br.begin(), br.end(), draft_.bitrateMbps) - br.begin());
        if (dropdown(4, { x0 + 130, y, 300, 32 }, opts, sel)) draft_.bitrateMbps = br[sel];
        row(L"BITRATE");
    }
    {
        int sel = draft_.codec == Config::HEVC ? 0 : 1;
        if (segmented({ x0 + 130, y, 300, 34 }, { L"HEVC (H.265)", L"H.264" }, sel)) draft_.codec = sel ? Config::H264 : Config::HEVC;
        label({ x0, y, 120, 34 }, L"CODEC");
        y += 40;
        float hy = y;
        hint(x0 + 130, hy, cw - 130, sel == 0 ? L"Smaller files at the same quality. Tagged hvc1, so Premiere on Mac opens it."
                                              : L"Plays everywhere, about a third bigger than HEVC at the same quality.");
        y = hy + 8;
    }
    {
        label({ x0, y, 120, 28 }, L"MOUSE CURSOR");
        toggle({ x0 + 130, y, 36, 28 }, draft_.cursor);
        text({ x0 + 176, y, cw - 176, 28 }, L"Show it in clips (games hide it anyway)", 12, col::text3);
        y += 40;
    }
    {
        label({ x0, y, 120, 32 }, L"CLIPS FOLDER");
        Rect box{ x0 + 130, y, cw - 130 - 196, 32 };
        fill(box, col::bg, 5);
        stroke(box, col::line2, 5);
        text(box.inset(10, 0), draft_.clipsDir(), 12, draft_.outputDir.empty() ? col::text2 : col::text);
        if (button({ box.r() + 8, y, 92, 32 }, L"Change…"))
            later([this] { std::wstring picked; if (pickFolder(hwnd, picked)) { draft_.outputDir = picked; invalidate(); } });
        if (button({ box.r() + 108, y, 88, 32 }, L"Open", Normal, ico::folder)) {
            std::wstring d = draft_.clipsDir();
            CreateDirectoryW(d.c_str(), nullptr);
            later([d] { ShellExecuteW(nullptr, L"open", d.c_str(), nullptr, nullptr, SW_SHOWNORMAL); });
        }
        y += 40;
        if (!draft_.outputDir.empty()) {
            if (button({ x0 + 130, y - 2, 150, 26 }, L"Use Videos\\strwClip", Ghost)) draft_.outputDir.clear();
            y += 30;
        }
        y += 6;
    }
    {
        label({ x0, y, 120, 28 }, L"GAME FOLDERS");
        toggle({ x0 + 130, y, 36, 28 }, draft_.gameFolders);
        text({ x0 + 176, y, cw - 176, 28 }, L"Clips go into a folder named after the game (e.g. Valorant)", 12, col::text3);
        y += 40;
    }
    {
        const bool can = canCompress();
        auto pick = [&](int id, std::vector<int> mb, int& v, auto name) {
            if (std::find(mb.begin(), mb.end(), v) == mb.end()) { mb.push_back(v); std::sort(mb.begin(), mb.end()); }
            std::vector<std::wstring> opts;
            for (int m : mb) opts.push_back(name(m));
            int sel = (int)(std::find(mb.begin(), mb.end(), v) - mb.begin());
            if (dropdown(id, { x0 + 130, y, 300, 32 }, opts, sel, can)) v = mb[sel];
        };
        label({ x0, y, 120, 32 }, L"CLIP SIZE LIMIT");
        pick(7, { 0, 20, 50, 100, 200, 300, 500, 1000 }, draft_.maxClipMB, [](int m) { return m ? std::to_wstring(m) + L" MB" : std::wstring(L"No limit"); });
        y += 38;
        hint(x0 + 130, y, cw - 130, !can ? L"Needs an AMD or NVIDIA GPU." : L"Bigger clips are compressed to fit once no game runs.");
        if (can && draft_.maxClipMB) hint(x0 + 130, y, cw - 130, L"The full-quality original goes to the Recycle Bin.", col::warn);
        y += 8;
        label({ x0, y, 120, 32 }, L"DISCORD COPY");
        pick(8, { 10, 20, 50, 100, 500 }, draft_.discordMB, [](int m) {
            return std::to_wstring(m) + (m == 20 ? L" MB  · free" : m == 50 ? L" MB  · Nitro Basic" : m == 500 ? L" MB  · Nitro" : L" MB");
        });
        y += 38;
        hint(x0 + 130, y, cw - 130, L"The most a copy made with the Discord button can be.");
        y += 8;
    }
    {
        const int sec = draft_.maxClipSeconds();
        Rect card{ x0, y, cw, 58 };
        fill(card, col::card, 6);
        stroke(card, col::line, 6);
        icon({ card.x + 12, card.y, 20, card.h }, ico::clock, 15, col::accentTx);
        wchar_t buf[200];
        swprintf(buf, 200, L"The buffer holds the last %ls: about %.0f MB of RAM at this bitrate.", formatDuration(sec).c_str(), bufferMB());
        text({ card.x + 42, card.y + 9, card.w - 54, 20 }, buf, 13, col::text);
        text({ card.x + 42, card.y + 29, card.w - 54, 20 }, L"Nothing is written to disk until you save a clip.", 12, col::text3);
        y += 58 + 8;
    }
}

bool SettingsWindow::hotkeyField(int id, Rect r, Hotkey& h) {
    bool changed = false;
    if (clicked(r)) focus = focus == id ? 0 : id;
    else if (focus == id && clickedOutside(r)) focus = 0;
    const bool cap = focus == id;
    if (cap) {
        for (UINT key : keys) {
            const UINT k = key & 0xFFFF, mods = key >> 16;
            if (k == VK_SHIFT || k == VK_CONTROL || k == VK_MENU || k == VK_LWIN || k == VK_RWIN ||
                k == VK_LSHIFT || k == VK_RSHIFT || k == VK_LCONTROL || k == VK_RCONTROL || k == VK_LMENU || k == VK_RMENU)
                continue;
            if (k == VK_ESCAPE && !mods) { focus = 0; break; }
            if ((k == VK_BACK || k == VK_DELETE) && !mods) { h.vk = 0; h.mods = 0; changed = true; focus = 0; break; }
            const bool fkey = k >= VK_F1 && k <= VK_F24;
            const bool special = k == VK_INSERT || k == VK_HOME || k == VK_END || k == VK_PRIOR || k == VK_NEXT ||
                                 k == VK_PAUSE || k == VK_SCROLL || (k >= VK_NUMPAD0 && k <= VK_DIVIDE);
            if (!mods && !fkey && !special) continue;
            h.mods = mods;
            h.vk = k;
            changed = true;
            focus = 0;
            break;
        }
    }
    const bool hov = hovered(r);
    fill(r, col::bg, 5);
    stroke(r, cap ? col::accent : hov ? col::line3 : col::line2, 5);
    if (cap) {
        text(r.inset(12, 0), L"Press the new keys…", 13, col::accentTx);
    } else if (!h.vk) {
        text(r.inset(12, 0), L"Not set · click to set", 13, col::disabled);
    } else {
        std::wstring name = widen(hotkeyName(h));
        float x = r.x + 10;
        size_t start = 0;
        while (start <= name.size()) {
            size_t plus = name.find(L'+', start);
            if (plus == name.size() - 1) plus = std::wstring::npos;
            std::wstring part = name.substr(start, plus == std::wstring::npos ? std::wstring::npos : plus - start);
            float w = std::max(24.0f, textWidth(part, 12, Semi) + 14);
            Rect kc{ x, r.y + 6, w, r.h - 12 };
            fill(kc, col::line, 4);
            stroke(kc, col::line2, 4);
            text(kc, part, 12, col::text, Semi, Center);
            x += w + 6;
            if (plus == std::wstring::npos) break;
            start = plus + 1;
        }
    }
    return changed;
}

void SettingsWindow::pageHotkeys(float x0, float& y, float cw) {
    static const std::vector<int> lengths = { 10, 15, 20, 30, 45, 60, 90, 120, 180, 300, 600 };
    std::vector<Hotkey>& hk = draft_.hotkeys;
    int remove = -1;
    for (size_t i = 0; i < hk.size(); ++i) {
        Hotkey& h = hk[i];
        Rect card{ x0, y, cw, 56 };
        fill(card, col::card, 6);
        stroke(card, col::line, 6);
        const float ry = card.y + 11;
        badge({ card.x + 12, card.y + 19, 24, 18 }, std::to_wstring(i + 1), h.vk != 0);
        hotkeyField(101 + (int)i, { card.x + 48, ry, 210, 34 }, h);
        text({ card.x + 272, ry, 100, 34 }, L"saves the last", 13, col::text2);
        std::vector<int> ls = lengths;
        if (std::find(ls.begin(), ls.end(), h.seconds) == ls.end()) { ls.push_back(h.seconds); std::sort(ls.begin(), ls.end()); }
        std::vector<std::wstring> opts;
        for (int s : ls) opts.push_back(formatDuration(s));
        int sel = (int)(std::find(ls.begin(), ls.end(), h.seconds) - ls.begin());
        if (dropdown(110 + (int)i, { card.x + 368, ry, 110, 34 }, opts, sel)) h.seconds = ls[sel];
        if (hk.size() > 1 && iconButton({ card.r() - 40, card.y + 15, 28, 26 }, ico::del, col::text3, 12)) remove = (int)i;
        y += 56 + 8;

        int dupOf = -1;
        for (size_t j = 0; j < i && dupOf < 0; ++j) if (h.vk && hk[j].vk == h.vk && hk[j].mods == h.mods) dupOf = (int)j;
        bool taken = false;
        const auto& live = app().cfg.hotkeys;
        for (size_t j = 0; j < live.size(); ++j) if (h.vk && app().hotkeyFailed[j] && live[j].vk == h.vk && live[j].mods == h.mods) taken = true;
        const std::wstring problem = dupOf >= 0 ? L"Same keys as " + std::to_wstring(dupOf + 1) + L": only that one will work." :
                                     taken ? L"Taken by another app" : L"";
        if (!problem.empty()) {
            icon({ x0 + 12, y - 2, 18, 20 }, ico::warning, 12, col::warn);
            text({ x0 + 36, y - 2, cw - 36, 20 }, problem, 12, col::warn);
            y += 26;
        }
    }
    if (remove >= 0) { hk.erase(hk.begin() + remove); focus = 0; }

    y += 2;
    const bool full = hk.size() >= Config::kMaxHotkeys;
    if (button({ x0, y, 140, 32 }, L"Add hotkey", Normal, ico::add, !full)) {
        Hotkey h;
        for (int s : { 60, 15, 300, 10, 90, 180, 45, 20 }) {
            h.seconds = s;
            if (std::none_of(hk.begin(), hk.end(), [s](const Hotkey& o) { return o.seconds == s; })) break;
        }
        hk.push_back(h);
        focus = 100 + (int)hk.size();
        scroll_[PHotkeys] = 1e6f;
    }
    if (full) text({ x0 + 152, y, cw - 152, 32 }, L"That's the most: " + std::to_wstring(Config::kMaxHotkeys), 12, col::text3);
    y += 44;
    {
        Hotkey& m = draft_.markKey;
        Rect card{ x0, y, cw, 56 };
        fill(card, col::card, 6);
        stroke(card, col::line, 6);
        icon({ card.x + 12, card.y, 24, card.h }, ico::flag, 14, m.vk ? col::accentTx : col::text3);
        hotkeyField(109, { card.x + 48, card.y + 11, 210, 34 }, m);
        text({ card.x + 272, card.y + 9, card.w - 284, 20 }, L"marks this moment", 13, col::text2);
        text({ card.x + 272, card.y + 28, card.w - 284, 18 }, L"The mark shows on the clip in the editor", 12, col::text3);
        y += 56 + 8;
        bool dup = false;
        for (const auto& h : hk) if (m.vk && h.vk == m.vk && h.mods == m.mods) dup = true;
        const Hotkey& lm = app().cfg.markKey;
        const bool taken = m.vk && app().markFailed && lm.vk == m.vk && lm.mods == m.mods;
        if (dup || taken) {
            icon({ x0 + 12, y - 2, 18, 20 }, ico::warning, 12, col::warn);
            text({ x0 + 36, y - 2, cw - 36, 20 }, dup ? L"Already a save hotkey: it only saves." : L"Taken by another app", 12, col::warn);
            y += 26;
        }
        y += 4;
    }
    wchar_t buf[160];
    swprintf(buf, 160, L"The buffer keeps the longest one, %ls: about %.0f MB of RAM.", formatDuration(draft_.maxClipSeconds()).c_str(), bufferMB());
    hint(x0, y, cw, buf, col::text2);
    hint(x0, y, cw, L"Click a shortcut, then press the new keys. Esc cancels, Backspace removes the keys.");
    hint(x0, y, cw, L"Letters and digits need Ctrl, Alt, Shift or Win. F-keys work on their own.");
}

void SettingsWindow::trackCard(float x0, float& y, float cw, size_t i, int number, int& removeTrack) {
    AudioTrackSettings& t = draft_.tracks[i];
    const bool rest = t.type == AudioTrackSettings::Rest;
    const bool game = t.type == AudioTrackSettings::Game;
    std::vector<std::wstring>& list = game ? draft_.games : t.apps;
    const bool folded = game && !gamesOpen_;

    const float chipH = 26, gap = 6;
    const float cx0 = x0 + 12 + 76, cmax = x0 + cw - 12;
    struct Chip { Rect r; size_t app; };
    std::vector<Chip> chips;
    float cx = cx0, cy = 0;
    if (!rest && !folded) {
        for (size_t k = 0; k < list.size(); ++k) {
            float w = textWidth(list[k], 12) + 36;
            if (cx + w > cmax && cx > cx0) { cx = cx0; cy += chipH + gap; }
            chips.push_back({ { cx, cy, w, chipH }, k });
            cx += w + gap;
        }
    }
    const bool adding = addingTrack_ == (int)i;
    float addW = adding ? 300.0f : 96.0f;
    if (!rest && !folded) { if (cx + addW > cmax && cx > cx0) { cx = cx0; cy += chipH + gap; } }
    const float chipsH = rest ? 22 : folded ? chipH : cy + chipH;
    const float nowH = game ? 34.0f : 0.0f;
    const float h = 12 + 30 + 10 + nowH + chipsH + 12 + 6 + 12;

    Rect card{ x0, y, cw, h };
    fill(card, col::card, 6);
    stroke(card, col::line, 6);
    const bool active = rest || game || !t.apps.empty();
    badge({ card.x + 12, card.y + 17, 26, 18 }, active ? L"A" + std::to_wstring(number) : L"A\u2013", active);

    std::wstring name = widen(t.name);
    if (textField(200 + (int)i, { card.x + 48, card.y + 12, 190, 28 }, name, L"Track name", 24)) t.name = toUtf8(name);
    text({ card.x + 250, card.y + 12, 260, 28 }, rest ? L"everything else" : game ? L"follows the game you\u2019re playing" : L"only these apps", 12, col::text3);
    if (iconButton({ card.r() - 40, card.y + 13, 28, 26 }, ico::del, col::text3, 12)) removeTrack = (int)i;

    float ry = card.y + 12 + 30 + 10;
    if (game) {
        label({ card.x + 12, ry, 70, chipH }, L"NOW");
        std::wstring now = app().engine.currentGame();
        if (now.empty()) text({ cx0, ry, cmax - cx0, chipH }, L"no game running \u00b7 any fullscreen app counts, plus the list below", 13, col::text3);
        else text({ cx0, ry, cmax - cx0, chipH }, now, 13, col::accentTx, Semi);
        ry += nowH;
    }
    label({ card.x + 12, ry, 70, chipH }, rest ? L"SOURCE" : game ? L"GAMES" : L"APPS");
    if (rest) {
        text({ cx0, ry, cmax - cx0, 22 }, L"Everything the PC plays that isn’t in another track", 13, col::text2);
    } else if (folded) {
        std::wstring n = std::to_wstring(list.size()) + (list.size() == 1 ? L" game on the list" : L" games on the list");
        text({ cx0, ry, 200, chipH }, n + L", for windowed games", 12, col::text2);
        if (button({ cx0 + 210, ry, 110, chipH }, L"Show list", Ghost)) gamesOpen_ = true;
    } else {
        int removeApp = -1;
        for (auto& c : chips) {
            Rect r{ c.r.x, ry + c.r.y, c.r.w, chipH };
            fill(r, rgb(0x2a2a2a), 13);
            stroke(r, col::line2, 13);
            text({ r.x + 11, r.y, r.w - 32, r.h }, list[c.app], 12, col::text);
            if (iconButton({ r.r() - 24, r.y + 4, 18, 18 }, ico::close, col::text3, 7, col::line2)) removeApp = (int)c.app;
        }
        Rect add{ cx, ry + cy, addW, chipH };
        if (!adding) {
            bool hov = hovered(add);
            if (hov) fill(add, col::line, 13);
            stroke(add, col::line3, 13, 1, true);
            text(add, game ? L"+ Add game" : L"+ Add app", 12, hov ? col::text : col::text2, Regular, Center);
            if (clicked(add)) { apps_ = runningAudioApps(); openPopup(300 + (int)i); }
            std::vector<std::wstring> opts;
            for (const auto& a : apps_) {
                bool used = false;
                if (game) { for (const auto& x : list) if (sameName(x, a)) used = true; }
                else for (const auto& tr : draft_.tracks) for (const auto& x : tr.apps) if (sameName(x, a)) used = true;
                if (!used) opts.push_back(a);
            }
            const size_t typed = opts.size();
            opts.push_back(L"Type an .exe name…");
            int pick = popupList(300 + (int)i, add, opts, 260);
            if (pick >= 0 && (size_t)pick < typed) list.push_back(opts[pick]);
            else if (pick == (int)typed) { addingTrack_ = (int)i; addText_.clear(); focus = 400; }
        } else {
            bool enter = false;
            for (UINT k : keys) if ((k & 0xFFFF) == VK_RETURN) enter = true;
            textField(400, { add.x, add.y - 1, 190, chipH + 2 }, addText_, game ? L"e.g. cs2.exe" : L"e.g. Spotify.exe", 60);
            bool commit = button({ add.x + 196, add.y - 1, 60, chipH + 2 }, L"Add", Accent) || (enter && !addText_.empty());
            if (iconButton({ add.x + 262, add.y, 26, chipH }, ico::close, col::text3, 9)) addingTrack_ = -1;
            if (commit && !addText_.empty()) {
                std::wstring n = addText_;
                if (n.size() < 4 || _wcsicmp(n.c_str() + n.size() - 4, L".exe") != 0) n += L".exe";
                bool dup = false;
                for (const auto& x : list) if (sameName(x, n)) dup = true;
                if (!dup) list.push_back(n);
                addingTrack_ = -1;
                focus = 0;
            } else if (enter && addText_.empty()) {
                addingTrack_ = -1;
            }
        }
        if (removeApp >= 0) list.erase(list.begin() + removeApp);
        if (game && button({ card.x + 8, ry + chipH + 6, 62, 24 }, L"Hide", Ghost)) gamesOpen_ = false;
        if (!game && t.apps.empty() && !adding) {
            text({ cx + addW + 10, ry + cy, cmax - cx - addW - 10, chipH }, L"no apps yet: this track is skipped", 12, col::text3);
        }
    }
    float my2 = card.b() - 18;
    meter({ card.x + 12, my2, card.w - 24, 6 }, meterValue((int)i));
    y += h + 10;
}

void SettingsWindow::pageAudio(float x0, float& y, float cw) {
    int mode = draft_.audioMode == Config::Desktop ? 0 : 1;
    if (segmented({ x0, y, 340, 34 }, { L"Desktop audio", L"Separate tracks" }, mode))
        draft_.audioMode = mode ? Config::Tracks : Config::Desktop;
    y += 42;
    hint(x0, y, cw, mode == 0 ? L"Everything you hear goes on one track."
                              : L"Pick the apps for each track, e.g. the game on A1 and Discord on A2.");
    y += 4;

    int number = 1;
    if (mode == 0) {
        Rect card{ x0, y, cw, 82 };
        fill(card, col::card, 6);
        stroke(card, col::line, 6);
        badge({ card.x + 12, card.y + 15, 26, 18 }, L"A1", true);
        text({ card.x + 48, card.y + 10, 200, 28 }, L"Desktop", 13, col::text, Semi);
        text({ card.x + 120, card.y + 10, card.w - 140, 28 }, L"everything the PC plays, except strwClip’s own sounds", 12, col::text3);
        meter({ card.x + 12, card.b() - 24, card.w - 24, 6 }, meterValue(-1));
        y += 82 + 10;
        number = 2;
    } else {
        int removeTrack = -1;
        bool haveRest = false, haveGame = false;
        int appTracks = 0;
        for (size_t i = 0; i < draft_.tracks.size(); ++i) {
            const auto& t = draft_.tracks[i];
            if (t.type == AudioTrackSettings::Rest && haveRest) continue;
            if (t.type == AudioTrackSettings::Game && haveGame) continue;
            if (t.type == AudioTrackSettings::Rest) haveRest = true;
            else if (t.type == AudioTrackSettings::Game) { haveGame = true; ++appTracks; }
            else if (!t.apps.empty()) ++appTracks;
            trackCard(x0, y, cw, i, number, removeTrack);
            if (t.type != AudioTrackSettings::Apps || !t.apps.empty()) ++number;
        }
        if (removeTrack >= 0) {
            draft_.tracks.erase(draft_.tracks.begin() + removeTrack);
            if (addingTrack_ == removeTrack) addingTrack_ = -1;
            focus = 0;
        }
        if (haveRest && appTracks >= 2) {
            icon({ x0, y, 18, 36 }, ico::warning, 12, col::warn);
            text({ x0 + 24, y, cw - 24, 18 }, L"Windows can leave only one app out of “everything else”.", 12, col::warn);
            text({ x0 + 24, y + 18, cw - 24, 18 }, L"If apps of two tracks play at once, the second one is also heard there.", 12, col::text3);
            y += 44;
        }
        const bool full = draft_.tracks.size() >= (size_t)kMaxTracks;
        if (button({ x0, y, 130, 32 }, L"Add track", Normal, ico::add, !full)) {
            AudioTrackSettings t;
            t.type = AudioTrackSettings::Apps;
            t.name = "Track " + std::to_string(draft_.tracks.size() + 1);
            draft_.tracks.push_back(t);
        }
        float bx = x0 + 138;
        if (!haveGame && button({ bx, y, 176, 32 }, L"Add \u201ccurrent game\u201d", Normal, ico::add, !full)) {
            AudioTrackSettings t;
            t.type = AudioTrackSettings::Game;
            t.name = "Game";
            draft_.tracks.insert(draft_.tracks.begin(), t);
        }
        if (!haveGame) bx += 184;
        if (!haveRest && button({ bx, y, 210, 32 }, L"Add \u201ceverything else\u201d", Normal, ico::add, !full)) {
            AudioTrackSettings t;
            t.type = AudioTrackSettings::Rest;
            t.name = haveGame ? "Other" : "Game";
            if (haveGame) draft_.tracks.push_back(t); else draft_.tracks.insert(draft_.tracks.begin(), t);
        }
        y += 32 + 14;
        if (draft_.tracks.empty() && !draft_.mic) { hint(x0, y, cw, L"No tracks: clips will have no sound.", col::warn); }
    }

    {
        const bool on = draft_.mic;
        Rect card{ x0, y, cw, 98 };
        fill(card, on ? col::card : col::cardOff, 6);
        stroke(card, on ? col::line : rgb(0x252525), 6);
        badge({ card.x + 12, card.y + 15, 26, 18 }, on ? L"A" + std::to_wstring(number) : L"A–", on);
        text({ card.x + 48, card.y + 10, 120, 28 }, L"Microphone", 13, on ? col::text : col::text2, Semi);
        text({ card.x + 140, card.y + 10, card.w - 210, 28 }, on ? L"its own track" : L"off · not recorded", 12, col::text3);
        bool v = draft_.mic;
        if (toggle({ card.r() - 48, card.y + 10, 36, 28 }, v)) draft_.mic = v;

        std::vector<std::wstring> opts = { L"Windows default" };
        int sel = 0;
        for (size_t k = 0; k < mics_.size(); ++k) {
            opts.push_back(mics_[k].second);
            if (mics_[k].first == draft_.micDevice) sel = (int)k + 1;
        }
        if (!draft_.micDevice.empty() && sel == 0) { opts.push_back(L"(disconnected device)"); sel = (int)opts.size() - 1; }
        label({ card.x + 12, card.y + 46, 70, 32 }, L"INPUT");
        if (dropdown(5, { card.x + 88, card.y + 46, 300, 32 }, opts, sel, on))
            draft_.micDevice = sel == 0 ? L"" : (size_t)sel <= mics_.size() ? mics_[sel - 1].first : draft_.micDevice;
        meter({ card.x + 400, card.y + 59, card.w - 412, 6 }, on ? meterValue(-2) : 0);
        y += 98 + 14;
    }

    {
        static const int rates[] = { 96000, 128000, 160000, 192000 };
        std::vector<std::wstring> opts;
        int sel = 3;
        for (int k = 0; k < 4; ++k) {
            opts.push_back(L"AAC · 48 kHz · " + std::to_wstring(rates[k] / 1000) + L" kbps / track");
            if (rates[k] == draft_.audioBitrate) sel = k;
        }
        label({ x0, y, 120, 32 }, L"AUDIO FORMAT");
        if (dropdown(6, { x0 + 130, y, 300, 32 }, opts, sel)) draft_.audioBitrate = rates[sel];
        y += 40;
    }
}

void SettingsWindow::pageUpload(float x0, float& y, float cw) {
    Uploader& up = app().uploader;
    const Uploader::Status st = up.status();
    auto card = [&](float h) {
        Rect r{ x0, y, cw, h };
        fill(r, col::card, 6);
        stroke(r, col::line, 6);
        return r;
    };

    {
        Rect c = card(64);
        icon({ c.x + 14, c.y + 18, 28, 28 }, ico::upload, 20, col::accentTx);
        text({ c.x + 52, c.y + 10, c.w - 120, 22 }, L"Upload clips to Proton Drive", 13, col::text, Semi);
        text({ c.x + 52, c.y + 32, c.w - 120, 20 }, L"Each saved clip is uploaded, but only while no game is running", 12, col::text3);
        toggle({ c.r() - 50, c.y + 18, 36, 28 }, draft_.uploadEnabled);
        y += 64 + 10;
    }
    if (!draft_.uploadEnabled && !app().cfg.uploadEnabled) {
        hint(x0, y, cw, L"Uses Proton’s official Drive CLI. You sign in on Proton’s page; strwClip never sees your password.");
        return;
    }

    {
        if (cliFor_ != draft_.protonCli || GetTickCount64() - cliTick_ > 3000) {
            cliFor_ = draft_.protonCli;
            cliFound_ = findProtonCli(draft_.protonCli);
            cliTick_ = GetTickCount64();
        }
        Rect c = card(124);
        float ry = c.y + 12;
        const float vx = c.x + 100, vw = c.w - 112;
        label({ c.x + 14, ry, 80, 24 }, L"CLI");
        if (!cliFound_.empty()) text({ vx, ry, vw, 24 }, cliFound_, 12, col::text2);
        else text({ vx, ry, vw, 24 }, draft_.protonCli.empty() ? L"proton-drive.exe not found" : L"that file doesn’t exist", 13, col::warn, Semi);
        ry += 28;
        if (button({ vx, ry, 120, 28 }, L"Choose file…"))
            later([this] { std::wstring picked; if (pickExe(hwnd, picked)) { draft_.protonCli = picked; invalidate(); } });
        float bx = vx + 128;
        if (cliFound_.empty() && button({ bx, ry, 140, 28 }, L"Download page", Normal, ico::upload)) {
            later([] { ShellExecuteW(nullptr, L"open", L"https://proton.me/drive/download", nullptr, nullptr, SW_SHOWNORMAL); });
        }
        if (cliFound_.empty()) bx += 148;
        if (!draft_.protonCli.empty() && button({ bx, ry, 150, 28 }, L"Find it myself", Ghost)) draft_.protonCli.clear();
        ry += 40;

        label({ c.x + 14, ry, 80, 24 }, L"ACCOUNT");
        switch (st.account) {
            case Uploader::Status::SignedIn:
                text({ vx, ry, 70, 24 }, L"Signed in", 13, col::accentTx, Semi);
                if (!st.email.empty()) text({ vx + 72, ry, vw - 272, 24 }, st.email, 12, col::text2);
                break;
            case Uploader::Status::SignedOut:
                text({ vx, ry, vw - 200, 24 }, L"Not signed in", 13, col::warn, Semi);
                break;
            case Uploader::Status::Checking: text({ vx, ry, vw - 200, 24 }, L"Checking…", 13, col::text3); break;
            default: text({ vx, ry, vw - 200, 24 }, app().cfg.uploadEnabled ? L"not checked yet" : L"save to check", 13, col::text3); break;
        }
        const bool live = app().cfg.uploadEnabled && !st.cli.empty();
        if (button({ c.r() - 192, ry - 2, 90, 28 }, L"Sign in", Normal, 0, live)) up.signIn();
        if (button({ c.r() - 96, ry - 2, 82, 28 }, L"Check", Normal, 0, live && st.account != Uploader::Status::Checking)) up.checkAccount();
        ry += 28;
        if (st.account == Uploader::Status::SignedOut && !st.accountError.empty())
            text({ vx, ry - 4, vw, 18 }, st.accountError, 11, col::text3);
        y += 124 + 10;
    }

    {
        Rect c = card(152);
        float ry = c.y + 12;
        label({ c.x + 14, ry, 80, 28 }, L"FOLDER");
        text({ c.x + 100, ry, 80, 28 }, L"/my-files/", 13, col::text3);
        textField(500, { c.x + 172, ry, 220, 28 }, draft_.uploadFolder, L"strwClip", 80);
        ry += 40;
        lineH(c.x + 14, c.r() - 14, ry - 6, col::line);
        text({ c.x + 14, ry, c.w - 80, 20 }, L"Pause while a game is running", 13, col::text, Semi);
        text({ c.x + 14, ry + 20, c.w - 80, 18 }, L"An upload stops when a game starts and starts over 20 s after it closes", 12, col::text3);
        toggle({ c.r() - 50, ry + 4, 36, 28 }, draft_.uploadPauseGaming);
        ry += 50;
        text({ c.x + 14, ry, c.w - 80, 20 }, L"Delete the local clip after upload", 13, col::text, Semi);
        text({ c.x + 14, ry + 20, c.w - 80, 18 }, L"Moves it to the Recycle Bin once it’s on Proton Drive", 12, col::text3);
        toggle({ c.r() - 50, ry + 4, 36, 28 }, draft_.uploadDeleteLocal);
        y += 152 + 10;
    }

    {
        const bool hasErr = !st.lastError.empty();
        Rect c = card(hasErr ? 96.0f : 76.0f);
        float ry = c.y + 12;
        std::wstring line;
        Color lc = col::text;
        wchar_t buf[256];
        switch (st.state) {
            case Uploader::Status::Off: line = L"Upload is off · save to turn it on"; lc = col::text3; break;
            case Uploader::Status::NoCli: line = L"Waiting for proton-drive.exe"; lc = col::warn; break;
            case Uploader::Status::Idle: line = L"All clips uploaded"; break;
            case Uploader::Status::Uploading:
                swprintf(buf, 256, L"Uploading %ls · %ls · %ls", st.current.c_str(), sizeText(st.currentBytes).c_str(),
                         formatDuration((int)((GetTickCount() - st.startedTick) / 1000)).c_str());
                line = buf;
                lc = col::accentTx;
                break;
            case Uploader::Status::Gaming: line = L"Paused while " + st.game + L" runs"; break;
            case Uploader::Status::Waiting: line = L"Trying again in " + formatDuration(st.retryInSec); lc = col::warn; break;
            case Uploader::Status::Paused: line = L"Paused by you"; break;
        }
        text({ c.x + 14, ry, c.w - 220, 22 }, line, 13, lc, Semi);
        text({ c.x + 14, ry + 24, c.w - 220, 18 },
             st.queued == 0 ? std::wstring(L"Nothing in the queue") : std::to_wstring(st.queued) + (st.queued == 1 ? L" clip in the queue" : L" clips in the queue"),
             12, col::text3);
        if (hasErr) text({ c.x + 14, ry + 46, c.w - 28, 18 }, st.lastError, 12, col::warn);
        const bool live = app().cfg.uploadEnabled;
        if (up.paused()) { if (button({ c.r() - 206, ry + 6, 100, 30 }, L"Resume", Normal, ico::play, live)) up.setPaused(false); }
        else if (button({ c.r() - 206, ry + 6, 100, 30 }, L"Pause", Normal, ico::pause, live)) up.setPaused(true);
        if (button({ c.r() - 100, ry + 6, 86, 30 }, L"Retry", Normal, 0, live && st.state == Uploader::Status::Waiting)) up.retryNow();
        y += c.h + 14;
    }

    if (app().cfg.uploadEnabled) {
        if (GetTickCount64() - existingTick_ > 3000) {
            existing_ = up.notUploaded(app().cfg.clipsDir());
            existingTick_ = GetTickCount64();
        }
        if (!existing_.empty()) {
            int64_t total = 0;
            for (const auto& p : existing_) {
                WIN32_FILE_ATTRIBUTE_DATA d;
                if (GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &d)) total += ((int64_t)d.nFileSizeHigh << 32) | d.nFileSizeLow;
            }
            std::wstring n = std::to_wstring(existing_.size()) + (existing_.size() == 1 ? L" older clip" : L" older clips");
            text({ x0, y, cw - 200, 30 }, n + L" in the clips folder never uploaded \u00b7 " + sizeText(total), 12, col::text2);
            if (button({ x0 + cw - 190, y, 190, 30 }, L"Upload them too", Normal, ico::upload)) {
                up.enqueueAll(existing_);
                existingTick_ = 0;
            }
            y += 42;
        }
    }

    if (!st.recent.empty()) {
        label({ x0, y, 200, 20 }, L"RECENT UPLOADS");
        y += 24;
        for (size_t i = 0; i < st.recent.size(); ++i) {
            const auto& d = st.recent[i];
            Rect r{ x0, y, cw, 40 };
            fill(r, col::card, 6);
            size_t slash = d.remote.find_last_of(L'/');
            std::wstring name = slash == std::wstring::npos ? d.remote : d.remote.substr(slash + 1);
            text({ r.x + 14, r.y, r.w - 300, r.h }, name, 12, col::text);
            text({ r.r() - 286, r.y, 140, r.h }, sizeText(d.bytes) + L" · " + agoText(d.time), 12, col::text3, Regular, Right);
            std::wstring lbl = st.linkBusy == (int)i ? L"Making link…" : d.link.empty() ? L"Copy link" : L"Copy again";
            if (button({ r.r() - 136, r.y + 6, 124, 28 }, lbl, Normal, 0, st.linkBusy < 0 && !st.cli.empty())) up.makeLink((int)i);
            y += 44;
        }
        if (!st.linkError.empty()) hint(x0, y, cw, st.linkError, col::warn);
        hint(x0, y, cw, L"Copy link makes a public link: anyone who has it can watch the clip.");
    }
}

void SettingsWindow::pageGeneral(float x0, float& y, float cw) {
    auto row = [&](const wchar_t* title, const wchar_t* desc, bool& v) {
        Rect card{ x0, y, cw, 62 };
        fill(card, col::card, 6);
        stroke(card, col::line, 6);
        text({ card.x + 14, card.y + 10, card.w - 80, 22 }, title, 13, col::text, Semi);
        text({ card.x + 14, card.y + 32, card.w - 80, 20 }, desc, 12, col::text3);
        toggle({ card.r() - 50, card.y + 17, 36, 28 }, v);
        y += 62 + 8;
    };
    row(L"Start with Windows", L"strwClip starts in the tray when you sign in", draft_.startWithWindows);
    row(L"Save sound", L"A short blip when you press a save hotkey", draft_.saveSound);
    row(L"Notification", L"A card in the bottom-right corner after each save", draft_.toast);
    row(L"Hide strwClip from captures", L"Keeps its windows out of your clips, but they turn black in screenshots and screen sharing", draft_.hideFromCapture);
    pageUpdates(x0, y, cw);
    y += 8;
    if (button({ x0, y, 160, 32 }, L"Open settings file", Normal, ico::edit))
        later([] { ShellExecuteW(nullptr, L"open", L"notepad.exe", configPath().c_str(), nullptr, SW_SHOWNORMAL); });
    if (button({ x0 + 168, y, 120, 32 }, L"Open log", Normal, ico::edit)) {
        later([] { std::wstring log = exeDir() + L"\\strwclip.log"; ShellExecuteW(nullptr, L"open", L"notepad.exe", log.c_str(), nullptr, SW_SHOWNORMAL); });
    }
    y += 32 + 20;
    logo(x0, y, 18);
    text({ x0 + 26, y - 2, cw - 26, 22 }, std::wstring(L"strwClip ") + kVersion + L" · Strawhat Fanclub", 12, col::text3);
    y += 24;
}

SettingsPtr makeSettings() { return SettingsPtr(new SettingsWindow()); }
void SettingsDel::operator()(SettingsWindow* w) const { delete w; }
void showSettingsWindow(SettingsWindow& w, int page) { w.open(page); }
void settingsConfigChanged(SettingsWindow& w) { w.configChanged(); }

void SettingsWindow::pageClips(float x0, float& y, float cw) {
    const uint64_t now = GetTickCount64();
    if (!libScan_ || now - libScan_ > 2000) {
        lib_.scan(app().cfg.clipsDir());
        libScan_ = now;
        libGames_.clear();
        for (const auto& c : lib_.clips())
            if (!c.game.empty() && std::find(libGames_.begin(), libGames_.end(), c.game) == libGames_.end()) libGames_.push_back(c.game);
        std::sort(libGames_.begin(), libGames_.end(), [](const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; });
        if (libFilter_ > (int)libGames_.size() + 2) libFilter_ = 0;
    }
    const bool editor = !editorExe().empty();

    std::vector<std::wstring> opts = { L"All clips", L"Starred" };
    for (const auto& g : libGames_) opts.push_back(g);
    if (!libGames_.empty()) opts.push_back(L"No game");
    std::vector<const ClipEntry*> shown;
    int64_t bytes = 0;
    for (const auto& c : lib_.clips()) {
        const bool match = libFilter_ == 0 || (libFilter_ == 1 ? app().stars.has(c.path) :
                           libFilter_ <= (int)libGames_.size() + 1 ? c.game == libGames_[libFilter_ - 2] : c.game.empty());
        if (!match) continue;
        shown.push_back(&c);
        bytes += c.bytes;
    }
    const float rowY = y;
    y += 46;

    if (!editor) hint(x0, y, cw, L"Install the clip editor add-on (run strwClip Setup again) to cut clips from here.", col::text3);
    if (shown.empty()) {
        text({ x0, y + 30, cw, 22 }, lib_.clips().empty() ? L"No clips yet" : libFilter_ == 1 ? L"No starred clips" : L"No clips for this game", 15, col::text2, Semi, Center);
        text({ x0, y + 56, cw, 18 }, libFilter_ == 1 && !lib_.clips().empty() ? L"Click the star on a clip to keep it here" : L"Saved clips show up here", 12, col::text3, Regular, Center);
        y += 100;
    }

    if (!libMessage_.empty()) hint(x0, y, cw, libMessage_, col::warn);
    const bool share = canCompress();
    const ClipJobs::Status job = app().jobs.status();

    const float rowH = 66;
    const size_t n = std::min(shown.size(), libLimit_);
    for (size_t i = 0; i < n; ++i) {
        const ClipEntry& c = *shown[i];
        Rect r{ x0, y, cw, rowH - 6 };
        y += rowH;
        if (r.b() < content_.y || r.y > content_.b()) continue;
        const bool hov = hovered(r);
        fill(r, hov ? rgb(0x262626) : col::card, 6);
        stroke(r, col::line, 6);

        const ClipLibrary::Details d = lib_.details(c, hwnd);
        Rect th{ r.x + 8, r.y + 6, 85, 48 };
        fill(th, rgb(0x2a2a2a), 4);
        if (d.thumb && !d.thumb->empty()) {
            float tw = th.w, thh = tw * d.thumbH / std::max(1, d.thumbW);
            if (thh > th.h) { thh = th.h; tw = thh * d.thumbW / std::max(1, d.thumbH); }
            image({ th.x + (th.w - tw) / 2, th.y + (th.h - thh) / 2, tw, thh }, d.thumb->data(), d.thumbW, d.thumbH, d.serial | (1ull << 40));
        } else {
            icon(th, ico::video, 14, col::disabled);
        }
        if (d.seconds >= 0) {
            const std::wstring dur = formatDuration((int)std::lround(d.seconds));
            const float bw = textWidth(dur, 10) + 8;
            fill({ th.r() - bw - 3, th.b() - 16, bw, 13 }, rgb(0, 0.7f), 3);
            text({ th.r() - bw - 3, th.b() - 16, bw, 13 }, dur, 10, col::text, Regular, Center);
        }

        const float tx = th.r() + 12, bx = r.r() - 6 - 30.0f * (5 + (editor ? 1 : 0) + (share ? 1 : 0));
        const bool starred = app().stars.has(c.path);
        text({ tx, r.y + 9, bx - tx - 8, 20 }, c.game.empty() ? c.name : c.game, 13, col::text, Semi);

        std::wstring det;
        bool detAccent = false;
        if (delPath_ == c.path) {
            det = L"Move it to the Recycle Bin?";
            if (button({ r.r() - 176, r.y + 15, 90, 30 }, L"Delete", Danger, ico::del)) {
                delPath_.clear();
                later([this, p = c.path] {
                    libMessage_ = app().deleteClip(p, hwnd) ? L"" : L"Couldn’t delete the clip. Is it open in another app?";
                    libScan_ = 0;
                    invalidate();
                });
            }
            if (button({ r.r() - 80, r.y + 15, 72, 30 }, L"Keep", Ghost)) delPath_.clear();
        } else {
            float b = bx;
            auto act = [&](wchar_t glyph, const wchar_t* tip, Color ic) {
                const Rect ir{ b, r.y + 16, 28, 28 };
                b += 30;
                if (hovered(ir)) { det = tip; detAccent = true; }
                return iconButton(ir, glyph, ic, 13);
            };
            if (act(starred ? ico::starOn : ico::star, starred ? L"Remove the star" : L"Star it", starred ? col::warn : col::text3)) app().stars.set(c.path, !starred);
            if (editor && act(ico::edit, L"Edit: cut it, change the volumes", col::text2)) later([p = c.path] { openInEditor(p); });
            if (share && act(ico::share, L"Copy for Discord (small, one audio track)", col::text2)) app().discordCopy(c.path, false);
            if (act(ico::copy, L"Copy the file", col::text2))
                libMessage_ = copyFileToClipboard(hwnd, c.path) ? L"" : L"Another app is blocking the clipboard, try again.";
            if (act(ico::play, L"Play", col::text2)) later([p = c.path] { ShellExecuteW(nullptr, L"open", p.c_str(), nullptr, nullptr, SW_SHOWNORMAL); });
            if (act(ico::folder, L"Show in folder", col::text2)) later([p = c.path] { openInExplorer(p); });
            if (act(ico::del, L"Delete", col::text2)) delPath_ = c.path;
        }
        if (det.empty()) {
            if (job.active && job.path == c.path) {
                det = (job.kind == ClipJobs::Discord ? L"Making a Discord copy… " : L"Compressing… ") + std::to_wstring((int)(job.progress * 100)) + L"%";
                detAccent = true;
            } else if (share && app().jobs.pending(c.path, ClipJobs::Discord)) {
                det = L"Discord copy: waiting for the one before";
            } else {
                wchar_t when[64] = L"";
                const time_t t = (time_t)c.time, today = time(nullptr);
                tm lt{}, nt{};
                localtime_s(&nt, &today);
                if (localtime_s(&lt, &t) == 0) wcsftime(when, 64, lt.tm_year == nt.tm_year ? L"%d %b, %H:%M" : L"%d %b %Y", &lt);
                det = when;
                if (d.done && d.seconds < 0) det += L" · can’t read it";
                det += L" · " + sizeText(c.bytes);
                if (d.marks) det += L" · " + std::to_wstring(d.marks) + (d.marks == 1 ? L" mark" : L" marks");
                if (app().jobs.pending(c.path, ClipJobs::Limit)) det += L" · to compress";
            }
        }
        text({ tx, r.y + 31, bx - tx - 8, 18 }, det, 12, detAccent ? col::accentTx : col::text3);

        if (delPath_ != c.path && clicked({ r.x, r.y, bx - r.x, r.h }))
            later([p = c.path, editor] { if (editor) openInEditor(p); else ShellExecuteW(nullptr, L"open", p.c_str(), nullptr, nullptr, SW_SHOWNORMAL); });
    }
    if (shown.size() > n) {
        if (button({ x0 + cw / 2 - 70, y + 4, 140, 30 }, L"Show more", Ghost)) libLimit_ += 60;
        y += 44;
    }

    label({ x0, rowY + 4, 60, 28 }, L"SHOW");
    std::wstring total = std::to_wstring(shown.size()) + (shown.size() == 1 ? L" clip" : L" clips") + L" · " + sizeText(bytes);
    text({ x0 + 260, rowY + 4, cw - 260 - 130, 28 }, total, 12, col::text3);
    if (button({ x0 + cw - 120, rowY + 2, 120, 32 }, L"Open folder", Normal, ico::folder)) later([] { app().openClipsFolder(); });
    if (dropdown(400, { x0 + 52, rowY + 2, 196, 32 }, opts, libFilter_)) libLimit_ = 60;
}

void SettingsWindow::pageUpdates(float x0, float& y, float cw) {
    const AppUpdater::Status st = app().updater.status();
    const bool avail = st.state != AppUpdater::Status::Unavailable;
    Rect card{ x0, y, cw, 98 };
    fill(card, col::card, 6);
    stroke(card, col::line, 6);
    text({ card.x + 14, card.y + 10, card.w - 80, 22 }, L"Automatic updates", 13, col::text, Semi);
    text({ card.x + 14, card.y + 32, card.w - 80, 20 },
         avail ? L"Checks once a day and installs while you're away from the PC (never during a game)" : st.why, 12, col::text3);
    if (avail && toggle({ card.r() - 50, card.y + 17, 36, 28 }, draft_.autoUpdate) && draft_.autoUpdate && !app().cfg.autoUpdate) {
        draft_.autoUpdate = false;
        later([this] {
            updWarn_.open(hwnd, [this](bool allow) {
                if (allow) draft_.autoUpdate = true;
                invalidate();
            });
        });
    }

    std::wstring line;
    Color lc = col::text3;
    switch (st.state) {
        case AppUpdater::Status::Unavailable: line = L"Version " + std::wstring(kVersion); break;
        case AppUpdater::Status::Idle:        line = L"Version " + std::wstring(kVersion) + L" · not checked yet"; break;
        case AppUpdater::Status::Checking:    line = st.waitingFor.empty() ? std::wstring(L"Checking…") : L"Version " + st.version + L" found · downloads once " + st.waitingFor + L" closes"; break;
        case AppUpdater::Status::Downloading: line = L"Downloading " + st.version + L"…"; break;
        case AppUpdater::Status::UpToDate:    line = L"Version " + std::wstring(kVersion) + L" is the newest"; break;
        case AppUpdater::Status::Ready:       line = L"Version " + st.version + L" is ready to install"; lc = col::accentTx; break;
        case AppUpdater::Status::Failed:      line = L"Last check failed: " + st.error; lc = col::warn; break;
    }
    text({ card.x + 14, card.y + 64, card.w - 180, 20 }, line, 12, lc);
    if (avail) {
        const Rect b{ card.r() - 150, card.y + 58, 136, 30 };
        if (st.state == AppUpdater::Status::Ready) {
            if (button(b, L"Update now", Accent, ico::download)) app().post(App::CmdUpdateNow);
        } else if (st.state != AppUpdater::Status::Checking && st.state != AppUpdater::Status::Downloading) {
            if (button(b, L"Check now", Normal, ico::refresh)) app().updater.checkNow();
        }
    }
    y += 98 + 8;
}
