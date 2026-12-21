#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <windowsx.h>

#include <atomic>
#include <mutex>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "../ui.h"
#include "../updwarn.h"
#include "../version.h"
#include "setup_res.h"

using namespace ui;

namespace {

constexpr float kW = 600, kH = 538, kTitle = 32;
const wchar_t* kUninstallKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\strwClip";
const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

std::wstring knownFolder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring s;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) s = p;
    CoTaskMemFree(p);
    return s;
}

std::wstring selfPath() {
    wchar_t buf[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return std::wstring(buf, n);
}

std::wstring dirOf(const std::wstring& p) {
    size_t s = p.find_last_of(L"\\/");
    return s == std::wstring::npos ? L"." : p.substr(0, s);
}

bool exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

bool sameDir(const std::wstring& a, const std::wstring& b) {
    std::wstring x = a, y = b;
    while (!x.empty() && (x.back() == L'\\' || x.back() == L'/')) x.pop_back();
    while (!y.empty() && (y.back() == L'\\' || y.back() == L'/')) y.pop_back();
    return _wcsicmp(x.c_str(), y.c_str()) == 0;
}

std::wstring regString(HKEY root, const wchar_t* key, const wchar_t* name) {
    wchar_t buf[1024];
    DWORD size = sizeof buf;
    if (RegGetValueW(root, key, name, RRF_RT_REG_SZ, nullptr, buf, &size) != ERROR_SUCCESS) return {};
    return buf;
}

void regSet(HKEY k, const wchar_t* name, const std::wstring& v) {
    RegSetValueExW(k, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(v.c_str()), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
}

void regSetDword(HKEY k, const wchar_t* name, DWORD v) {
    RegSetValueExW(k, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&v), sizeof v);
}

std::wstring unquotePath(const std::wstring& v) {
    if (!v.empty() && v[0] == L'"') {
        size_t e = v.find(L'"', 1);
        return e == std::wstring::npos ? v.substr(1) : v.substr(1, e - 1);
    }
    return v;
}

bool writeResource(int id, const std::wstring& path) {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!r) return false;
    HGLOBAL g = LoadResource(nullptr, r);
    const void* data = g ? LockResource(g) : nullptr;
    DWORD size = SizeofResource(nullptr, r);
    if (!data || !size) return false;
    std::wstring tmp = path + L".new";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD w = 0;
    bool ok = WriteFile(f, data, size, &w, nullptr) && w == size;
    ok = CloseHandle(f) && ok;
    if (!ok) { DeleteFileW(tmp.c_str()); return false; }
    for (int i = 0; i < 20; ++i) {
        if (MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
        Sleep(250);
    }
    DeleteFileW(tmp.c_str());
    return false;
}

bool makeShortcut(const std::wstring& lnk, const std::wstring& target, const std::wstring& desc) {
    IShellLinkW* sl = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&sl)))) return false;
    sl->SetPath(target.c_str());
    sl->SetWorkingDirectory(dirOf(target).c_str());
    sl->SetDescription(desc.c_str());
    sl->SetIconLocation(target.c_str(), 0);
    IPersistFile* pf = nullptr;
    bool ok = SUCCEEDED(sl->QueryInterface(IID_PPV_ARGS(&pf))) && SUCCEEDED(pf->Save(lnk.c_str(), TRUE));
    if (pf) pf->Release();
    sl->Release();
    return ok;
}

bool appRunning() {
    HANDLE m = OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\strwClip-single-instance");
    if (m) CloseHandle(m);
    return m != nullptr;
}

bool inUse(const std::wstring& path) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f != INVALID_HANDLE_VALUE) { CloseHandle(f); return false; }
    return GetLastError() == ERROR_SHARING_VIOLATION;
}

bool quitRunning() {
    HANDLE m = OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\strwClip-single-instance");
    if (!m) return true;
    CloseHandle(m);
    for (int i = 0; i < 100; ++i) {
        if (HWND w = FindWindowW(L"strwClipMain", nullptr)) PostMessageW(w, WM_CLOSE, 0, 0);
        Sleep(100);
        m = OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\strwClip-single-instance");
        if (!m) { Sleep(300); return true; }
        CloseHandle(m);
    }
    return false;
}

void setIniValue(const std::wstring& path, const char* key, const char* value) {
    std::string s;
    if (FILE* f = _wfopen(path.c_str(), L"rb")) {
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
        fclose(f);
    }
    const std::string k = std::string(key) + "=";
    size_t p = 0;
    bool done = false;
    while (p < s.size()) {
        size_t e = s.find('\n', p);
        if (e == std::string::npos) e = s.size();
        if (s.compare(p, k.size(), k) == 0) {
            size_t end = (e > p && s[e - 1] == '\r') ? e - 1 : e;
            s.replace(p, end - p, k + value);
            done = true;
            break;
        }
        p = e + 1;
    }
    if (!done) s += std::string(s.empty() ? "" : "\r\n") + "[general]\r\n" + k + value + "\r\n";
    if (FILE* f = _wfopen(path.c_str(), L"wb")) { fwrite(s.data(), 1, s.size(), f); fclose(f); }
}

bool iniSays(const std::wstring& path, const char* line) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return false;
    std::string s;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
    fclose(f);
    return s.find(line) != std::string::npos;
}

bool pickFolder(HWND owner, std::wstring& out) {
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return false;
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    dlg->SetTitle(L"Install strwClip in");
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

class SetupWindow : public Window {
public:
    int silentUpdate() {
        mode = Install;
        dir_ = regString(HKEY_CURRENT_USER, kUninstallKey, L"InstallLocation");
        if (dir_.empty() || !exists(dir_ + L"\\strwclip.exe")) return 1;
        startMenuLnk_ = knownFolder(FOLDERID_Programs) + L"\\strwClip.lnk";
        desktopLnk_ = knownFolder(FOLDERID_Desktop) + L"\\strwClip.lnk";
        editorLnk_ = knownFolder(FOLDERID_Programs) + L"\\strwClip Editor.lnk";
        desktop_ = exists(desktopLnk_);
        editor_ = exists(dir_ + L"\\strwclip-edit.exe");
        migrate_ = false;
        refreshIni();
        if (editor_ && inUse(dir_ + L"\\strwclip-edit.exe")) return 3;
        const std::wstring err = doInstall();
        if (!appRunning()) ShellExecuteW(nullptr, L"open", (dir_ + L"\\strwclip.exe").c_str(), nullptr, dir_.c_str(), SW_SHOWNORMAL);
        return err.empty() ? 0 : 2;
    }

    enum Mode { Install, Uninstall } mode = Install;
    enum Page { Options, Working, Done, Failed } page = Options;

    void open(Mode m, const std::wstring& uninstallDir) {
        mode = m;
        startMenuLnk_ = knownFolder(FOLDERID_Programs) + L"\\strwClip.lnk";
        desktopLnk_ = knownFolder(FOLDERID_Desktop) + L"\\strwClip.lnk";
        editorLnk_ = knownFolder(FOLDERID_Programs) + L"\\strwClip Editor.lnk";
        if (mode == Install) {
            std::wstring loc = regString(HKEY_CURRENT_USER, kUninstallKey, L"InstallLocation");
            oldVersion_ = regString(HKEY_CURRENT_USER, kUninstallKey, L"DisplayVersion");
            dir_ = !loc.empty() ? loc : knownFolder(FOLDERID_LocalAppData) + L"\\Programs\\strwClip";
            desktop_ = exists(desktopLnk_);
            editor_ = exists(dir_ + L"\\strwclip-edit.exe");
            std::wstring run = unquotePath(regString(HKEY_CURRENT_USER, kRunKey, L"strwClip"));
            if (!run.empty() && !sameDir(dirOf(run), dir_) && exists(dirOf(run) + L"\\strwclip.ini")) migrateFrom_ = dirOf(run);
            refreshIni();
        } else {
            dir_ = uninstallDir;
            oldVersion_ = regString(HKEY_CURRENT_USER, kUninstallKey, L"DisplayVersion");
        }
        excludeFromCapture = false;
        create(mode == Install ? L"strwClip Setup" : L"Uninstall strwClip", WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU, WS_EX_APPWINDOW, 0, 0, (int)kW, (int)kH);
        HICON iconBig = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, 48, 48, 0);
        HICON iconSmall = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, 16, 16, 0);
        SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)iconBig);
        SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)iconSmall);
        RECT work, rc;
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        GetWindowRect(hwnd, &rc);
        SetWindowPos(hwnd, nullptr, work.left + (work.right - work.left - (rc.right - rc.left)) / 2,
                     work.top + (work.bottom - work.top - (rc.bottom - rc.top)) / 2, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
        ShowWindow(hwnd, SW_SHOW);
        SetForegroundWindow(hwnd);
        invalidate();
    }

protected:
    LRESULT onMessage(UINT msg, WPARAM, LPARAM lp, bool& handled) override {
        switch (msg) {
            case WM_NCHITTEST: {
                POINT p{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
                ScreenToClient(hwnd, &p);
                float x = p.x / scale(), y = p.y / scale();
                if (y >= 0 && y < kTitle && x < width() - 92) { handled = true; return HTCAPTION; }
                return 0;
            }
            case WM_TIMER:
                if (page == Working && finished_) { page = failed_ ? Failed : Done; KillTimer(hwnd, 1); if (worker_.joinable()) worker_.join(); }
                invalidate();
                return 0;
            case WM_CLOSE:
                if (page == Working) { handled = true; return 0; }
                return 0;
        }
        return 0;
    }
    void onClosed() override {
        if (worker_.joinable()) worker_.join();
        PostQuitMessage(0);
    }

    void frame() override {
        fill({ 0, 0, width(), height() }, col::bg);
        stroke({ 0, 0, width(), height() }, col::line);
        titleBar();
        const float x0 = 36;
        float y = kTitle + 26;
        logo(x0, y, 44);
        text({ x0 + 60, y - 2, 300, 28 }, L"strwClip", 22, col::white, Bold);
        text({ x0 + 60, y + 26, 400, 20 }, L"Lightweight replay buffer \u00b7 " STRWCLIP_VERSION_W, 12, col::text3);
        y += 76;
        const float cw = width() - 2 * x0;
        if (mode == Install) {
            switch (page) {
                case Options: installOptions(x0, y, cw); break;
                case Working: working(x0, y, cw); break;
                case Done: installDone(x0, y, cw); break;
                case Failed: failed(x0, y, cw); break;
            }
        } else {
            switch (page) {
                case Options: uninstallOptions(x0, y, cw); break;
                case Working: working(x0, y, cw); break;
                case Done: uninstallDone(x0, y, cw); break;
                case Failed: failed(x0, y, cw); break;
            }
        }
    }

private:
    void closeLater() { PostMessageW(hwnd, WM_CLOSE, 0, 0); }

    void titleBar() {
        fill({ 4, 6, 2, 20 }, col::accent);
        float x = 12;
        text({ x, 0, 150, kTitle }, L"Strawhat Fanclub", 14, col::white);
        x += textWidth(L"Strawhat Fanclub", 14);
        fill({ x + 9, 15, 10, 3 }, col::white);
        x += 26;
        text({ x, 0, 80, kTitle }, L"strwClip", 14, col::white);
        x += textWidth(L"strwClip", 14) + 10;
        text({ x, 1, 120, kTitle }, mode == Install ? L"SETUP" : L"UNINSTALL", 11, col::text3, Bold, Left, 0.9f);
        Rect mn{ width() - 93, 1, 46, kTitle - 1 }, cl{ width() - 47, 1, 46, kTitle - 1 };
        if (hovered(mn)) fill(mn, col::line);
        icon(mn, ico::minimize, 10, col::text2);
        if (clicked(mn)) ShowWindow(hwnd, SW_MINIMIZE);
        const bool canClose = page != Working;
        if (canClose && hovered(cl)) fill(cl, rgb(0xc42b1c));
        icon(cl, ico::close, 10, canClose && hovered(cl) ? col::white : (canClose ? col::text2 : col::disabled));
        if (canClose && clicked(cl)) closeLater();
    }

    bool toggleRow(float x0, float& y, float cw, const std::wstring& title, const std::wstring& desc, bool& v) {
        text({ x0, y, cw - 60, 20 }, title, 13, col::text, Semi);
        text({ x0, y + 20, cw - 60, 18 }, desc, 12, col::text3);
        const bool changed = toggle({ x0 + cw - 40, y + 5, 36, 28 }, v);
        y += 48;
        return changed;
    }

    void footer(const std::wstring& primary, ButtonStyle st, bool& primaryClicked, const wchar_t* secondary = L"Cancel") {
        const float y = height() - 64;
        lineH(0, width(), y - 0.5f, col::line);
        primaryClicked = button({ width() - 36 - 140, y + 14, 140, 36 }, primary, st);
        if (secondary && button({ width() - 36 - 140 - 110, y + 14, 100, 36 }, secondary, Ghost)) closeLater();
    }

    void refreshIni() {
        const std::wstring ini = dir_ + L"\\strwclip.ini";
        hasIni_ = exists(ini);
        if (hasIni_) autostart_ = iniSays(ini, "start_with_windows=1");
        else if (!migrateFrom_.empty()) autostart_ = iniSays(migrateFrom_ + L"\\strwclip.ini", "start_with_windows=1");
        autoUpdate_ = hasIni_ && iniSays(ini, "auto_update=1");
    }

    void installOptions(float x0, float y, float cw) {
        if (!oldVersion_.empty()) {
            const bool same = oldVersion_ == STRWCLIP_VERSION_W;
            text({ x0, y, cw, 20 }, same ? L"Reinstalls strwClip " STRWCLIP_VERSION_W L". Your settings stay."
                                         : L"Updates strwClip " + oldVersion_ + L" to " STRWCLIP_VERSION_W L". Your settings stay.", 13, col::accentTx, Semi);
            y += 30;
        }
        label({ x0, y, 100, 32 }, L"INSTALL IN");
        Rect box{ x0 + 100, y, cw - 100 - 100, 32 };
        fill(box, col::panel, 5);
        stroke(box, col::line2, 5);
        text(box.inset(10, 0), dir_, 12, col::text2);
        if (button({ box.r() + 8, y, 92, 32 }, L"Change…")) later([this] {
            std::wstring picked;
            if (!pickFolder(hwnd, picked)) return;
            dir_ = picked;
            if (dir_.size() < 9 || _wcsicmp(dir_.c_str() + dir_.size() - 9, L"\\strwClip") != 0) dir_ += L"\\strwClip";
            refreshIni();
            invalidate();
        });
        y += 48;
        toggleRow(x0, y, cw, L"Start with Windows", L"strwClip starts in the tray when you sign in", autostart_);
        toggleRow(x0, y, cw, L"Desktop shortcut", L"A Start menu shortcut is always added", desktop_);
        if (!migrateFrom_.empty() && !hasIni_)
            toggleRow(x0, y, cw, L"Bring over your settings", L"From " + migrateFrom_, migrate_);
        toggleRow(x0, y, cw, L"Clip editor (add-on)", L"Cut clips and change track volumes, from the save card · about 1.5 MB", editor_);
        if (toggleRow(x0, y, cw, L"Automatic updates", L"Off by default · connects to the internet once a day", autoUpdate_) && autoUpdate_) {
            autoUpdate_ = false;
            later([this] { warn_.excludeFromCapture = false; warn_.open(hwnd, [this](bool allow) { autoUpdate_ = allow; invalidate(); }); });
        }
        bool go = false;
        footer(oldVersion_.empty() ? L"Install" : oldVersion_ == STRWCLIP_VERSION_W ? L"Reinstall" : L"Update", Accent, go);
        if (go) start();
    }

    void uninstallOptions(float x0, float y, float cw) {
        text({ x0, y, cw, 22 }, L"Remove strwClip" + (oldVersion_.empty() ? std::wstring() : L" " + oldVersion_) + L" from this PC?", 15, col::text, Semi);
        y += 28;
        text({ x0, y, cw, 18 }, dir_, 12, col::text3);
        y += 36;
        toggleRow(x0, y, cw, L"Keep my settings", L"strwclip.ini and the upload queue stay, for a later install", keep_);
        text({ x0, y, cw, 18 }, L"Your clips (Videos\\strwClip) are never deleted.", 12, col::text2);
        y += 20;
        text({ x0, y, cw, 18 }, L"Proton Drive keeps its own sign-in in Proton’s CLI.", 12, col::text3);
        bool go = false;
        footer(L"Uninstall", Danger, go);
        if (go) start();
    }

    void working(float x0, float y, float cw) {
        text({ x0, y, cw, 22 }, mode == Install ? L"Installing…" : L"Removing…", 15, col::text, Semi);
        y += 36;
        Rect bar{ x0, y, cw, 6 };
        fill(bar, col::line, 3);
        fill({ bar.x, bar.y, bar.w * std::min(1.0f, step_ / (float)steps_), bar.h }, col::accent, 3);
        y += 18;
        text({ x0, y, cw, 18 }, status(), 12, col::text3);
    }

    void installDone(float x0, float y, float cw) {
        icon({ x0, y, 22, 24 }, ico::check, 16, col::accentTx);
        text({ x0 + 30, y, cw - 30, 24 }, oldVersion_.empty() ? L"strwClip is installed" : L"strwClip is updated", 15, col::text, Semi);
        y += 36;
        text({ x0, y, cw, 18 }, L"It lives in the tray, next to the clock. There’s no main window.", 12, col::text2);
        y += 20;
        text({ x0, y, cw, 18 }, L"Alt+F9 saves the last 30 s, Alt+F10 the last 2 min. Clips go to Videos\\strwClip.", 12, col::text2);
        y += 38;
        toggleRow(x0, y, cw, L"Start strwClip now", L"", launch_);
        bool go = false;
        footer(L"Finish", Accent, go, nullptr);
        if (go) {
            if (launch_) later([d = dir_] { ShellExecuteW(nullptr, L"open", (d + L"\\strwclip.exe").c_str(), nullptr, d.c_str(), SW_SHOWNORMAL); });
            closeLater();
        }
    }

    void uninstallDone(float x0, float y, float cw) {
        icon({ x0, y, 22, 24 }, ico::check, 16, col::accentTx);
        text({ x0 + 30, y, cw - 30, 24 }, L"strwClip is removed", 15, col::text, Semi);
        y += 36;
        text({ x0, y, cw, 18 }, keep_ ? L"Your settings and clips are still there." : L"Your clips are still in Videos\\strwClip.", 12, col::text2);
        bool go = false;
        footer(L"Close", Accent, go, nullptr);
        if (go) closeLater();
    }

    void failed(float x0, float y, float cw) {
        icon({ x0, y, 22, 24 }, ico::warning, 16, col::warn);
        text({ x0 + 30, y, cw - 30, 24 }, mode == Install ? L"Setup couldn’t finish" : L"Uninstall couldn’t finish", 15, col::text, Semi);
        y += 36;
        text({ x0, y, cw, 18 }, error_, 12, col::warn);
        bool go = false;
        footer(L"Close", Normal, go, nullptr);
        if (go) closeLater();
    }

    std::wstring status() {
        std::lock_guard<std::mutex> lk(m_);
        return status_;
    }
    void setStatus(const std::wstring& s) {
        std::lock_guard<std::mutex> lk(m_);
        status_ = s;
        ++step_;
    }

    void start() {
        page = Working;
        step_ = 0;
        steps_ = mode == Install ? 7 : 5;
        finished_ = false;
        failed_ = false;
        SetTimer(hwnd, 1, 50, nullptr);
        worker_ = std::thread([this] {
            CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            std::wstring err = mode == Install ? doInstall() : doUninstall();
            CoUninitialize();
            error_ = err;
            failed_ = !err.empty();
            finished_ = true;
        });
    }

    std::wstring doInstall() {
        setStatus(L"Closing strwClip if it’s running");
        if (!quitRunning()) return L"strwClip is still running. Quit it from the tray and try again.";

        setStatus(L"Copying files");
        if (SHCreateDirectoryExW(nullptr, dir_.c_str(), nullptr) != ERROR_SUCCESS && !exists(dir_)) return L"Couldn’t create " + dir_;
        const std::wstring exe = dir_ + L"\\strwclip.exe";
        if (!writeResource(IDR_APP, exe)) return L"Couldn’t write " + exe;
        writeResource(IDR_README, dir_ + L"\\README.txt");
        writeResource(IDR_PRIVACY, dir_ + L"\\PRIVACY.md");
        const std::wstring editor = dir_ + L"\\strwclip-edit.exe";
        if (editor_) {
            if (!writeResource(IDR_EDITOR, editor)) return L"Couldn’t write " + editor + L". Close the clip editor and try again.";
        } else if (exists(editor) && !DeleteFileW(editor.c_str())) {
            return L"Couldn’t remove " + editor + L". Close the clip editor and try again.";
        }
        const std::wstring self = selfPath(), uninst = dir_ + L"\\uninstall.exe";
        if (_wcsicmp(self.c_str(), uninst.c_str()) != 0 && !CopyFileW(self.c_str(), uninst.c_str(), FALSE)) return L"Couldn’t write " + uninst;

        setStatus(L"Settings");
        const std::wstring ini = dir_ + L"\\strwclip.ini";
        if (!exists(ini) && migrate_ && !migrateFrom_.empty()) {
            for (const wchar_t* f : { L"strwclip.ini", L"upload_queue.txt", L"upload_done.txt", L"starred.txt", L"compress_queue.txt" })
                CopyFileW((migrateFrom_ + L"\\" + f).c_str(), (dir_ + L"\\" + f).c_str(), TRUE);
        }
        if (!exists(ini)) setIniValue(ini, "first_run", "1");
        setIniValue(ini, "start_with_windows", autostart_ ? "1" : "0");
        setIniValue(ini, "auto_update", autoUpdate_ ? "1" : "0");

        setStatus(L"Shortcuts");
        makeShortcut(startMenuLnk_, exe, L"strwClip replay buffer");
        if (desktop_) makeShortcut(desktopLnk_, exe, L"strwClip replay buffer");
        else DeleteFileW(desktopLnk_.c_str());
        if (editor_) makeShortcut(editorLnk_, editor, L"strwClip clip editor");
        else DeleteFileW(editorLnk_.c_str());

        setStatus(L"Start with Windows");
        HKEY k;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
            if (autostart_) regSet(k, L"strwClip", L"\"" + exe + L"\"");
            else RegDeleteValueW(k, L"strwClip");
            RegCloseKey(k);
        }

        setStatus(L"Apps & features entry");
        if (RegCreateKeyExW(HKEY_CURRENT_USER, kUninstallKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
            regSet(k, L"DisplayName", L"strwClip");
            regSet(k, L"DisplayVersion", STRWCLIP_VERSION_W);
            regSet(k, L"Publisher", L"Strawhat Fanclub");
            regSet(k, L"DisplayIcon", exe);
            regSet(k, L"InstallLocation", dir_);
            regSet(k, L"UninstallString", L"\"" + uninst + L"\" --uninstall");
            regSet(k, L"QuietUninstallString", L"\"" + uninst + L"\" --uninstall");
            regSetDword(k, L"NoModify", 1);
            regSetDword(k, L"NoRepair", 1);
            WIN32_FILE_ATTRIBUTE_DATA d{};
            DWORD kb = 0;
            if (GetFileAttributesExW(exe.c_str(), GetFileExInfoStandard, &d)) kb = d.nFileSizeLow / 1024 * 2 + 64;
            if (editor_ && GetFileAttributesExW(editor.c_str(), GetFileExInfoStandard, &d)) kb += d.nFileSizeLow / 1024;
            regSetDword(k, L"EstimatedSize", kb);
            SYSTEMTIME st;
            GetLocalTime(&st);
            wchar_t date[16];
            swprintf(date, 16, L"%04d%02d%02d", st.wYear, st.wMonth, st.wDay);
            regSet(k, L"InstallDate", date);
            RegCloseKey(k);
        }
        setStatus(L"Done");
        return {};
    }

    std::wstring doUninstall() {
        setStatus(L"Closing strwClip");
        if (!quitRunning()) return L"strwClip is still running. Quit it from the tray and try again.";

        setStatus(L"Removing shortcuts and autostart");
        DeleteFileW(startMenuLnk_.c_str());
        DeleteFileW(desktopLnk_.c_str());
        DeleteFileW(editorLnk_.c_str());
        std::wstring run = unquotePath(regString(HKEY_CURRENT_USER, kRunKey, L"strwClip"));
        if (!run.empty() && sameDir(dirOf(run), dir_)) {
            HKEY k;
            if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &k) == ERROR_SUCCESS) { RegDeleteValueW(k, L"strwClip"); RegCloseKey(k); }
        }

        setStatus(L"Removing files");
        std::vector<std::wstring> files = { L"strwclip.exe", L"strwclip-edit.exe", L"uninstall.exe", L"README.txt", L"PRIVACY.md", L"strwclip.log", L"strwclip.old.log", L"strwclip.paused", L"strwclip.ini.tmp" };
        if (!keep_) for (const wchar_t* f : { L"strwclip.ini", L"upload_queue.txt", L"upload_done.txt", L"starred.txt", L"compress_queue.txt" }) files.push_back(f);
        std::wstring locked;
        for (const auto& f : files) {
            const std::wstring p = dir_ + L"\\" + f;
            if (!exists(p)) continue;
            bool ok = false;
            for (int i = 0; i < 20 && !(ok = DeleteFileW(p.c_str()) != 0); ++i) Sleep(250);
            if (!ok && (f == L"strwclip.exe" || f == L"strwclip-edit.exe")) locked = p;
        }
        {
            const std::wstring up = dir_ + L"\\update";
            for (const wchar_t* pat : { L"\\strwClip-Setup-*", L"\\tried.txt" }) {
                WIN32_FIND_DATAW d;
                HANDLE h = FindFirstFileW((up + pat).c_str(), &d);
                if (h == INVALID_HANDLE_VALUE) continue;
                do DeleteFileW((up + L"\\" + d.cFileName).c_str()); while (FindNextFileW(h, &d));
                FindClose(h);
            }
            RemoveDirectoryW(up.c_str());
        }
        RemoveDirectoryW(dir_.c_str());

        setStatus(L"Apps & features entry");
        RegDeleteKeyW(HKEY_CURRENT_USER, kUninstallKey);
        setStatus(L"Done");
        if (!locked.empty()) return L"Couldn’t delete " + locked + L". Delete it by hand.";
        return {};
    }

    std::wstring dir_, oldVersion_, migrateFrom_, startMenuLnk_, desktopLnk_, editorLnk_;
    bool autostart_ = true, desktop_ = false, editor_ = false, migrate_ = true, launch_ = true, keep_ = true, hasIni_ = false;
    bool autoUpdate_ = false;
    UpdateWarning warn_;
    std::thread worker_;
    std::atomic<bool> finished_{ false }, failed_{ false };
    std::atomic<int> step_{ 0 };
    int steps_ = 1;
    std::mutex m_;
    std::wstring status_, error_;
};

void deleteSelfLater() {
    const std::wstring q = L"\"" + selfPath() + L"\"";
    std::wstring cmd = L"cmd.exe /c for /l %i in (1,1,30) do (ping -n 2 127.0.0.1 >nul & del /f /q " + q + L" 2>nul & if not exist " + q + L" exit /b)";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool uninstall = false;
    bool silent = false;
    std::wstring fromDir;
    for (int i = 1; i < argc; ++i) {
        if (!wcscmp(argv[i], L"--uninstall")) uninstall = true;
        else if (!wcscmp(argv[i], L"--silent")) silent = true;
        else if (!wcscmp(argv[i], L"--uninstall-from") && i + 1 < argc) { uninstall = true; fromDir = argv[++i]; }
    }

    if (uninstall && fromDir.empty()) {
        // run from %TEMP% so the install folder can be deleted
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        std::wstring copy = std::wstring(tmp) + L"strwclip-uninstall.exe";
        std::wstring dir = dirOf(selfPath());
        if (CopyFileW(selfPath().c_str(), copy.c_str(), FALSE)) {
            std::wstring cmd = L"\"" + copy + L"\" --uninstall-from \"" + dir + L"\"";
            STARTUPINFOW si{};
            si.cb = sizeof si;
            PROCESS_INFORMATION pi{};
            if (CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
                return 0;
            }
        }
        fromDir = dir;
    }

    if (silent && !uninstall) {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        SetupWindow w;
        const int rc = w.silentUpdate();
        CoUninitialize();
        return rc;
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ui::init();
    SetupWindow w;
    w.open(uninstall ? SetupWindow::Uninstall : SetupWindow::Install, fromDir);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    CoUninitialize();
    if (uninstall && _wcsicmp(dirOf(selfPath()).c_str(), fromDir.c_str()) != 0) deleteSelfLater();
    return 0;
}
