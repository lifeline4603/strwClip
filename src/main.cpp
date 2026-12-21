#include "app.h"

#include <io.h>
#include <shellapi.h>
#include <shlobj.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

static App* g_app = nullptr;
App& app() { return *g_app; }

static constexpr UINT kTrayId = 1;
static constexpr UINT_PTR kWatchTimer = 1;
static constexpr int kMarkHotkeyId = 100;

static std::wstring pausedMarker() { return exeDir() + L"\\strwclip.paused"; }
static void leavePausedMarker() {
    HANDLE h = CreateFileW(pausedMarker().c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
}
static bool takePausedMarker() {
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(pausedMarker().c_str(), GetFileExInfoStandard, &d)) return false;
    DeleteFileW(pausedMarker().c_str());
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    auto t = [](const FILETIME& f) { return (int64_t)(((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime); };
    return t(now) - t(d.ftLastWriteTime) < 10LL * 60 * 10'000'000;
}

App::App() { g_app = this; }
App::~App() { g_app = nullptr; }

std::wstring App::statusLine() const {
    if (engine.running())
        return L"Buffer running · " + ui::formatDuration(cfg.maxClipSeconds()) + L" · " +
               std::to_wstring(engine.outHeight()) + L"p" + std::to_wstring(cfg.fps);
    if (paused) return L"Paused · nothing is being recorded";
    return L"Not recording · " + ui::widen(engineError);
}

void App::startEngine(bool notifyOnError) {
    engineError.clear();
    if (!engine.start(cfg, engineError)) {
        printf("[error] %s\n", engineError.c_str());
        if (notifyOnError) {
            ToastInfo t;
            t.kind = ToastInfo::Failed;
            t.heading = L"NOT RECORDING";
            t.title = L"strwClip couldn’t start the buffer";
            t.detail = ui::widen(engineError);
            t.settingsButton = true;
            t.logButton = true;
            showToast(t);
        }
    } else {
        startedAt_ = GetTickCount64();
    }
    updateTrayIcon();
}

void App::watchEngine() {
    const uint64_t now = GetTickCount64();
    if (paused) { retryAt_ = 0; retryStep_ = 0; return; }
    if (engine.running() && !engine.lost()) {
        if (retryStep_ && now - startedAt_ > 60000) { retryAt_ = 0; retryStep_ = 0; }
        return;
    }
    if (now < retryAt_) return;
    static const int waits[] = { 10, 30, 60, 300 };
    const bool wasRunning = engine.running();
    retryAt_ = now + waits[std::min(retryStep_, 3)] * 1000ULL;
    ++retryStep_;
    printf("[info] %s the buffer (try %d)\n", wasRunning ? "restarting" : "starting", retryStep_);
    engine.stop();
    startEngine(wasRunning && retryStep_ == 1);
}

void App::togglePause() {
    if (paused) {
        paused = false;
        startEngine(true);
    } else {
        paused = true;
        engine.stop();
        updateTrayIcon();
    }
}

bool App::needsRestart(const Config& a, const Config& b) {
    Config x = b;
    x.startWithWindows = a.startWithWindows;
    x.saveSound = a.saveSound;
    x.toast = a.toast;
    x.hideFromCapture = a.hideFromCapture;
    x.autoUpdate = a.autoUpdate;
    x.gameFolders = a.gameFolders;
    x.uploadEnabled = a.uploadEnabled;
    x.protonCli = a.protonCli;
    x.uploadFolder = a.uploadFolder;
    x.uploadPauseGaming = a.uploadPauseGaming;
    x.uploadDeleteLocal = a.uploadDeleteLocal;
    x.maxClipMB = a.maxClipMB;
    x.discordMB = a.discordMB;
    x.markKey = a.markKey;
    x.hotkeys = a.hotkeys;
    return a.maxClipSeconds() != b.maxClipSeconds() || configText(x) != configText(a);
}

void App::applySettings(const Config& c) {
    const bool restart = needsRestart(cfg, c);
    cfg = c;
    if (!saveConfig(cfg, configPath())) printf("[warn] couldn't write %s\n", toUtf8(configPath()).c_str());
    printf("[info] settings saved%s\n", restart ? ", restarting the buffer" : "");
    unregisterHotkeys();
    if (!hotkeysSuspended_) registerHotkeys();
    syncAutostart();
    ui::setHideFromCapture(cfg.hideFromCapture);
    uploader.configure(cfg);
    updater.configure(cfg.autoUpdate, cfg.games);
    jobs.configure(cfg);
    diskAt_ = 0;
    if (restart && !paused) {
        engine.stop();
        startEngine(true);
    }
    updateTrayIcon();
}

void App::syncAutostart() {
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_SET_VALUE | KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
        return;
    if (cfg.startWithWindows) {
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring v = L"\"" + std::wstring(exe) + L"\"";
        RegSetValueExW(key, L"strwClip", 0, REG_SZ, reinterpret_cast<const BYTE*>(v.c_str()), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(key, L"strwClip");
    }
    RegCloseKey(key);
}

void App::registerHotkeys() {
    for (bool& f : hotkeyFailed) f = false;
    for (int i = 0; i < (int)cfg.hotkeys.size(); ++i) {
        const Hotkey& h = cfg.hotkeys[i];
        if (!h.vk) continue;
        bool dup = false;
        for (int j = 0; j < i; ++j) if (cfg.hotkeys[j].vk == h.vk && cfg.hotkeys[j].mods == h.mods) dup = true;
        if (dup) continue;
        if (RegisterHotKey(hwnd, i + 1, h.mods | MOD_NOREPEAT, h.vk)) {
            printf("[info] %s = save last %d s\n", hotkeyName(h).c_str(), h.seconds);
        } else {
            hotkeyFailed[i] = true;
            printf("[warn] %s is taken by another app (error %lu)\n", hotkeyName(h).c_str(), GetLastError());
        }
    }
    markFailed = false;
    const Hotkey& m = cfg.markKey;
    if (!m.vk) return;
    for (const auto& h : cfg.hotkeys) if (h.vk == m.vk && h.mods == m.mods) return;
    if (RegisterHotKey(hwnd, kMarkHotkeyId, m.mods | MOD_NOREPEAT, m.vk)) printf("[info] %s = mark a moment\n", hotkeyName(m).c_str());
    else {
        markFailed = true;
        printf("[warn] %s is taken by another app (error %lu)\n", hotkeyName(m).c_str(), GetLastError());
    }
}

void App::unregisterHotkeys() {
    for (int i = 0; i < (int)Config::kMaxHotkeys; ++i) UnregisterHotKey(hwnd, i + 1);
    UnregisterHotKey(hwnd, kMarkHotkeyId);
}

void App::suspendHotkeys(bool suspend) {
    if (suspend == hotkeysSuspended_) return;
    hotkeysSuspended_ = suspend;
    if (suspend) unregisterHotkeys();
    else registerHotkeys();
}

void App::saveSeconds(int seconds) {
    ToastInfo t;
    t.kind = ToastInfo::Failed;
    t.heading = L"NOTHING SAVED";
    if (!engine.running()) {
        t.title = paused ? L"The buffer is paused" : L"The buffer isn’t running";
        t.detail = paused ? L"Resume it from the tray menu" : ui::widen(engineError);
    } else {
        HWND h = hwnd;
        bool started = engine.save(seconds, cfg.gameFolders, [h](SaveResult r) {
            PostMessageW(h, WM_APP_SAVED, 0, reinterpret_cast<LPARAM>(new SaveResult(std::move(r))));
        });
        if (started) {
            if (cfg.saveSound) playSaveSound(true);
            return;
        }
        t.title = L"Nothing buffered yet";
        t.detail = L"Try again in a second";
    }
    if (cfg.saveSound) playSaveSound(false);
    showToast(t);
}

void App::onSaved(const SaveResult& r) {
    ToastInfo t;
    if (r.ok) {
        t.kind = ToastInfo::Saved;
        t.heading = L"CLIP SAVED";
        size_t slash = r.path.find_last_of(L"\\/");
        t.title = slash == std::wstring::npos ? r.path : r.path.substr(slash + 1);
        wchar_t buf[128];
        const std::wstring last = r.marks ? L"· " + std::to_wstring(r.marks) + (r.marks == 1 ? L" mark" : L" marks")
                                          : r.codec == Config::HEVC ? L"HEVC" : L"H.264";
        swprintf(buf, 128, L"%ls · %.1f MB · %dp%d %ls", ui::formatDuration((int)std::lround(r.seconds)).c_str(),
                 r.bytes / 1e6, r.height, r.fps, last.c_str());
        t.detail = buf;
        if (!r.game.empty()) t.title = r.game;
        t.path = r.path;
        t.thumb = r.thumb;
        t.thumbW = r.thumbW;
        t.thumbH = r.thumbH;
        t.seconds = (int)std::lround(r.seconds);
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        const int64_t size = GetFileAttributesExW(r.path.c_str(), GetFileExInfoStandard, &fa) ? ((int64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow : 0;
        if (cfg.maxClipMB && canCompress() && size > cfg.maxClipMB * 1000000LL) {
            jobs.limit(r.path);
            t.heading += L" · WILL COMPRESS";
        } else if (cfg.uploadEnabled) {
            uploader.enqueue(r.path);
            t.heading += L" · UPLOAD QUEUED";
        }
        const int64_t left = lowDisk();
        if (left >= 0) {
            wchar_t b[64];
            swprintf(b, 64, L"SAVED · ONLY %.1f GB LEFT", left / 1e9);
            t.heading = b;
            diskWarned_ = true;
        }
        if (cfg.toast || left >= 0) showToast(t);
    } else {
        if (cfg.saveSound) playSaveSound(false);
        t.kind = ToastInfo::Failed;
        t.heading = L"SAVE FAILED";
        t.title = L"The clip couldn’t be written";
        t.detail = ui::widen(r.error);
        t.logButton = true;
        showToast(t);
    }
}

void App::markMoment() {
    const bool ok = engine.mark();
    if (cfg.saveSound) { if (ok) playMarkSound(); else playSaveSound(false); }
    if (ok) return;
    ToastInfo t;
    t.kind = ToastInfo::Failed;
    t.heading = L"NOT MARKED";
    t.title = paused ? L"The buffer is paused" : L"The buffer isn’t running";
    t.detail = paused ? L"Resume it from the tray menu" : ui::widen(engineError);
    showToast(t);
}

void App::discordCopy(const std::wstring& path, bool card) {
    jobs.discord(path);
    if (!card) return;
    ToastInfo t;
    t.kind = ToastInfo::Notice;
    t.heading = L"DISCORD COPY";
    t.title = L"Making a copy under " + std::to_wstring(cfg.discordMB) + L" MB…";
    t.path = path;
    t.progress = true;
    showToast(t);
}

void App::onClipJob(const ClipJobs::Result& r) {
    if (r.kind == ClipJobs::Limit) {
        if (!r.ok && !r.skipped) {
            ToastInfo t;
            t.kind = ToastInfo::Failed;
            t.heading = L"NOT COMPRESSED";
            t.title = L"A clip stays over the size limit";
            t.detail = ui::widen(r.info.error);
            t.logButton = true;
            showToast(t);
        }
        if (cfg.uploadEnabled && GetFileAttributesW(r.path.c_str()) != INVALID_FILE_ATTRIBUTES) uploader.enqueue(r.path);
        return;
    }
    if (toast_) hideProgressToast(*toast_);
    const bool copied = r.ok && copyFileToClipboard(hwnd, r.out);
    ToastInfo t;
    if (copied) {
        t.kind = ToastInfo::Notice;
        t.heading = L"COPIED FOR DISCORD";
        t.title = L"Press Ctrl+V in Discord";
        wchar_t buf[128];
        swprintf(buf, 128, L"%ls · %.1f MB · %dp%d", ui::formatDuration((int)std::lround(r.info.seconds)).c_str(), r.info.bytes / 1e6, r.info.height, r.info.fps);
        t.detail = buf;
    } else {
        t.kind = ToastInfo::Failed;
        t.heading = L"NO DISCORD COPY";
        t.title = r.ok ? L"Another app is blocking the clipboard" : L"The copy couldn’t be made";
        t.detail = r.ok ? L"Try again" : ui::widen(r.info.error);
    }
    showToast(t);
}

bool App::deleteClip(const std::wstring& path, HWND owner) {
    jobs.forget(path);
    for (int i = 0; i < 6; ++i) {
        if (i) Sleep(80);
        HANDLE h = CreateFileW(path.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) { if (GetLastError() == ERROR_FILE_NOT_FOUND) break; continue; }
        CloseHandle(h);
        if (recycleFile(path, owner, true)) { stars.set(path, false); printf("[library] to the Recycle Bin: %s\n", toUtf8(path).c_str()); return true; }
        return false;
    }
    return GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;
}

int64_t App::lowDisk() const {
    ULARGE_INTEGER avail{};
    if (!GetDiskFreeSpaceExW(cfg.clipsDir().c_str(), &avail, nullptr, nullptr)) return -1;
    const double clip = (double)cfg.bitrate() * cfg.maxClipSeconds() / 8;
    return (double)avail.QuadPart < std::max(2e9, clip * 5) ? (int64_t)avail.QuadPart : -1;
}

void App::checkDisk() {
    const uint64_t now = GetTickCount64();
    if (now < diskAt_) return;
    diskAt_ = now + 60000;
    const int64_t left = lowDisk();
    if (left < 0) { diskWarned_ = false; return; }
    if (diskWarned_) return;
    diskWarned_ = true;
    printf("[warn] low disk space: %.2f GB left for clips\n", left / 1e9);
    const double clip = (double)cfg.bitrate() * cfg.maxClipSeconds() / 8;
    const int n = (int)(left / std::max(1.0, clip));
    ToastInfo t;
    t.kind = ToastInfo::Failed;
    t.heading = L"LOW DISK SPACE";
    wchar_t buf[96];
    swprintf(buf, 96, L"%.1f GB left for clips", left / 1e9);
    t.title = buf;
    t.detail = n < 1 ? L"The next clip may not fit" : L"Room for about " + std::to_wstring(n) + L" more " + ui::formatDuration(cfg.maxClipSeconds()) + (n == 1 ? L" clip" : L" clips");
    t.libraryButton = true;
    showToast(t);
}

void App::showToast(const ToastInfo& t) {
    if (!toast_) toast_ = makeToast();
    showToastWindow(*toast_, t);
}

void App::openClipsFolder() {
    std::wstring d = cfg.clipsDir();
    SHCreateDirectoryExW(nullptr, d.c_str(), nullptr);
    ShellExecuteW(nullptr, L"open", d.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void App::showSettings(int page) {
    if (!settings_) settings_ = makeSettings();
    showSettingsWindow(*settings_, page);
}

bool App::uploadLine(std::wstring& text, std::wstring& hint) const {
    if (!cfg.uploadEnabled) return false;
    const Uploader::Status st = uploader.status();
    hint = st.queued ? std::to_wstring(st.queued) + L" queued" : L"";
    switch (st.state) {
        case Uploader::Status::NoCli:     text = L"Upload: CLI not found"; break;
        case Uploader::Status::Idle:      text = L"Uploads: all done"; break;
        case Uploader::Status::Uploading: text = L"Uploading to Proton Drive"; break;
        case Uploader::Status::Gaming:    text = L"Uploads wait for the game"; break;
        case Uploader::Status::Waiting:   text = L"Upload failed, retrying"; hint = ui::formatDuration(st.retryInSec); break;
        case Uploader::Status::Paused:    text = L"Uploads paused"; break;
        default:                          text = L"Upload starting"; break;
    }
    return true;
}

void App::quit() { DestroyWindow(hwnd); }

void App::command(Command c) {
    if (c >= CmdSave) {
        const size_t i = (size_t)(c - CmdSave);
        if (i < cfg.hotkeys.size()) saveSeconds(cfg.hotkeys[i].seconds);
        return;
    }
    switch (c) {
        case CmdOpenFolder: openClipsFolder(); break;
        case CmdSettings:   showSettings(); break;
        case CmdPause:      togglePause(); break;
        case CmdQuit:       quit(); break;
        case CmdUploads:    showSettings(kSettingsUploadPage); break;
        case CmdLibrary:    showSettings(kSettingsClipsPage); break;
        case CmdUpdateNow:  onUpdate(true); break;
        case CmdSave: break;
    }
}

void App::addTrayIcon() {
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof nid;
    nid.hWnd = hwnd;
    nid.uID = kTrayId;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    nid.uCallbackMessage = WM_APP_TRAY;
    nid.hIcon = recording() ? iconSmall : iconSmallOff;
    wcscpy_s(nid.szTip, L"strwClip");
    Shell_NotifyIconW(NIM_ADD, &nid);
    nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &nid);
    updateTrayIcon();
}

void App::updateTrayIcon() {
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof nid;
    nid.hWnd = hwnd;
    nid.uID = kTrayId;
    nid.uFlags = NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    nid.hIcon = recording() ? iconSmall : iconSmallOff;
    std::wstring tip = L"strwClip · " + statusLine();
    wcsncpy_s(nid.szTip, tip.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

LRESULT CALLBACK App::wndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_app && g_app->hwnd == h) return g_app->handle(msg, wp, lp);
    return DefWindowProcW(h, msg, wp, lp);
}

LRESULT App::handle(UINT msg, WPARAM wp, LPARAM lp) {
    if (taskbarCreated_ && msg == taskbarCreated_) { addTrayIcon(); return 0; }
    switch (msg) {
        case WM_HOTKEY:
            if (wp == (WPARAM)kMarkHotkeyId) markMoment();
            else if (wp >= 1 && wp <= cfg.hotkeys.size()) saveSeconds(cfg.hotkeys[wp - 1].seconds);
            return 0;
        case WM_APP_TRAY:
            switch (LOWORD(lp)) {
                case WM_CONTEXTMENU:
                case NIN_SELECT:
                case NIN_KEYSELECT: {
                    if (!menu_) menu_ = makeTrayMenu();
                    POINT p{ GET_X_LPARAM(wp), GET_Y_LPARAM(wp) };
                    showTrayMenu(*menu_, p);
                    break;
                }
            }
            return 0;
        case WM_APP_SAVED: {
            SaveResult* r = reinterpret_cast<SaveResult*>(lp);
            onSaved(*r);
            delete r;
            return 0;
        }
        case WM_APP_SHOW_SETTINGS: showSettings(); return 0;
        case WM_APP_COMMAND: command((Command)wp); return 0;
        case WM_TIMER: if (wp == kWatchTimer) { watchEngine(); checkDisk(); } return 0;
        case WM_APP_CLIPJOB: {
            auto* r = reinterpret_cast<ClipJobs::Result*>(lp);
            onClipJob(*r);
            delete r;
            return 0;
        }
        case WM_APP_UPDATE: onUpdate(wp == 1); return 0;
        case WM_CLOSE: DestroyWindow(hwnd); return 0;
        case WM_ENDSESSION: if (wp) engine.stop(); return 0;
        case WM_DESTROY: {
            NOTIFYICONDATAW nid{};
            nid.cbSize = sizeof nid;
            nid.hWnd = hwnd;
            nid.uID = kTrayId;
            Shell_NotifyIconW(NIM_DELETE, &nid);
            PostQuitMessage(0);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int App::run(bool firstRun) {
    ui::setHideFromCapture(cfg.hideFromCapture);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = wndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"strwClipMain";
    RegisterClassExW(&wc);
    hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, L"strwClipMain", L"strwClip", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) return 1;
    taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");

    iconSmall = makeLogoIcon(GetSystemMetrics(SM_CXSMICON), true);
    iconSmallOff = makeLogoIcon(GetSystemMetrics(SM_CXSMICON), false);
    iconBig = makeLogoIcon(GetSystemMetrics(SM_CXICON), true);

    registerHotkeys();
    syncAutostart();
    paused = takePausedMarker();
    if (paused) printf("[info] was paused before the update, stays paused\n");
    else startEngine(true);
    SetTimer(hwnd, kWatchTimer, 2000, nullptr);
    uploader.start(cfg);
    jobs.start(hwnd, WM_APP_CLIPJOB, cfg);
    updater.start(hwnd, cfg.autoUpdate, cfg.games);
    addTrayIcon();

    if (firstRun && engine.running()) {
        ToastInfo t;
        t.kind = ToastInfo::Notice;
        t.heading = L"STRWCLIP IS RECORDING";
        std::vector<Hotkey> set;
        for (const auto& h : cfg.hotkeys) if (h.vk) set.push_back(h);
        t.title = set.empty() ? L"Set a hotkey to save clips"
                              : ui::widen(hotkeyName(set[0])) + L" saves the last " + ui::formatDuration(set[0].seconds);
        t.detail = set.size() < 2 ? L"The tray icon has the rest"
                                  : ui::widen(hotkeyName(set[1])) + L" saves " + ui::formatDuration(set[1].seconds) + L" · the tray icon has the rest";
        t.settingsButton = true;
        showToast(t);
    }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    unregisterHotkeys();
    printf("[info] quitting\n");
    engine.stop();
    jobs.stop();
    uploader.stop();
    updater.stop();
    settings_.reset();
    toast_.reset();
    menu_.reset();
    return 0;
}

static BOOL WINAPI onConsoleCtrl(DWORD) {
    if (g_app && g_app->hwnd) PostMessageW(g_app->hwnd, WM_CLOSE, 0, 0);
    Sleep(4000);
    return TRUE;
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool console = false, quitOther = false;
    for (int i = 1; i < argc; ++i) {
        if (!wcscmp(argv[i], L"--console")) console = true;
        else if (!wcscmp(argv[i], L"--quit")) quitOther = true;
    }
    LocalFree(argv);

    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\strwClip-single-instance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = nullptr;
        for (int i = 0; i < 20 && !other; ++i) { other = FindWindowW(L"strwClipMain", nullptr); if (!other) Sleep(100); }
        if (other) {
            if (quitOther) {
                DWORD pid = 0;
                GetWindowThreadProcessId(other, &pid);
                HANDLE proc = OpenProcess(SYNCHRONIZE, FALSE, pid);
                PostMessageW(other, WM_CLOSE, 0, 0);
                if (proc) { WaitForSingleObject(proc, 10000); CloseHandle(proc); }
            } else {
                AllowSetForegroundWindow(ASFW_ANY);
                PostMessageW(other, WM_APP_SHOW_SETTINGS, 0, 0);
            }
        }
        return 0;
    }
    if (quitOther) return 0;

    if (console) {
        if (!AttachConsole(ATTACH_PARENT_PROCESS)) AllocConsole();
        freopen("CONOUT$", "w", stdout);
        freopen("CONOUT$", "w", stderr);
        SetConsoleOutputCP(CP_UTF8);
        SetConsoleCtrlHandler(onConsoleCtrl, TRUE);
    } else {
        std::wstring log = exeDir() + L"\\strwclip.log";
        MoveFileExW(log.c_str(), (exeDir() + L"\\strwclip.old.log").c_str(), MOVEFILE_REPLACE_EXISTING);
        if (!_wfreopen(log.c_str(), L"w", stdout)) freopen("NUL", "w", stdout);
        _dup2(_fileno(stdout), _fileno(stderr));
    }
    setvbuf(stdout, nullptr, _IONBF, 0);
    {
        SYSTEMTIME st;
        GetLocalTime(&st);
        printf("[info] strwClip %s started %04d-%02d-%02d %02d:%02d:%02d\n", toUtf8(kVersion).c_str(),
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
    ui::init();

    int rc;
    {
        App a;
        const std::wstring ini = configPath();
        const bool firstRun = !loadConfig(a.cfg, ini) || a.cfg.firstRunPending;
        if (firstRun) {
            a.cfg.firstRunPending = false;
            saveConfig(a.cfg, ini);
            printf("[info] wrote default settings to %s\n", toUtf8(ini).c_str());
        } else {
            printf("[info] settings from %s\n", toUtf8(ini).c_str());
        }
        rc = a.run(firstRun);
    }
    CoUninitialize();
    ReleaseMutex(mutex);
    CloseHandle(mutex);
    return rc;
}

void App::onUpdate(bool install) {
    const AppUpdater::Status st = updater.status();
    if (st.state != AppUpdater::Status::Ready) return;
    if (!install) {
        ToastInfo t;
        t.kind = ToastInfo::Notice;
        t.heading = L"UPDATE READY";
        t.title = L"strwClip " + st.version + L" is downloaded";
        t.detail = L"Installs by itself when you're away, or now (strwClip restarts)";
        t.updateButton = true;
        showToast(t);
        return;
    }
    std::wstring err;
    if (paused) leavePausedMarker();
    if (updater.installNow(err)) return;
    DeleteFileW(pausedMarker().c_str());
    ToastInfo t;
    t.kind = ToastInfo::Failed;
    t.heading = L"UPDATE FAILED";
    t.title = err;
    t.logButton = true;
    showToast(t);
}
