#include "games.h"

#include <shellapi.h>
#include <tlhelp32.h>
#include <winver.h>

#include <cwctype>

#include <cstdio>
#include <set>

#include "common.h"

#ifdef _MSC_VER
#pragma comment(lib, "version.lib")
#endif

static bool sameExe(const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) == 0; }

ProcList::ProcList() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof pe;
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe))
        procs.push_back({ pe.th32ProcessID, pe.th32ParentProcessID, pe.szExeFile });
    CloseHandle(snap);
}

bool ProcList::alive(DWORD pid) const {
    for (const auto& p : procs) if (p.pid == pid) return true;
    return false;
}

std::wstring ProcList::exeOf(DWORD pid) const {
    for (const auto& p : procs) if (p.pid == pid) return p.exe;
    return {};
}

DWORD ProcList::root(const std::wstring& exe) const {
    std::set<DWORD> pids;
    for (const auto& p : procs) if (sameExe(p.exe, exe)) pids.insert(p.pid);
    DWORD any = 0;
    for (const auto& p : procs) {
        if (!sameExe(p.exe, exe)) continue;
        if (!pids.count(p.parent)) return p.pid;
        if (!any) any = p.pid;
    }
    return any;
}

std::wstring exeNameOf(DWORD pid) {
    std::wstring name;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return name;
    wchar_t buf[MAX_PATH];
    DWORD n = MAX_PATH;
    if (QueryFullProcessImageNameW(h, 0, buf, &n)) {
        name.assign(buf, n);
        size_t slash = name.find_last_of(L"\\/");
        if (slash != std::wstring::npos) name = name.substr(slash + 1);
    }
    CloseHandle(h);
    return name;
}

const std::vector<std::wstring>& defaultGames() {
    static const std::vector<std::wstring> g = {
        L"VALORANT-Win64-Shipping.exe", L"cs2.exe", L"FortniteClient-Win64-Shipping.exe", L"r5apex.exe",
        L"r5apex_dx12.exe", L"League of Legends.exe", L"RocketLeague.exe", L"Overwatch.exe",
        L"Marvel-Win64-Shipping.exe", L"TslGame.exe", L"dota2.exe", L"RainbowSix.exe", L"GTA5.exe",
        L"eldenring.exe", L"destiny2.exe", L"cod.exe", L"RobloxPlayerBeta.exe", L"Minecraft.Windows.exe",
    };
    return g;
}

static bool notAGame(const std::wstring& exe) {
    static const wchar_t* list[] = {
        L"explorer.exe", L"chrome.exe", L"msedge.exe", L"firefox.exe", L"opera.exe", L"opera_gx.exe", L"brave.exe",
        L"vivaldi.exe", L"vlc.exe", L"mpc-hc64.exe", L"mpc-be64.exe", L"PotPlayerMini64.exe", L"mpv.exe",
        L"Discord.exe", L"DiscordPTB.exe", L"DiscordCanary.exe", L"DiscordDevelopment.exe", L"Spotify.exe", L"Cider.exe",
        L"ApplicationFrameHost.exe", L"TextInputHost.exe", L"LockApp.exe", L"ShellExperienceHost.exe",
        L"StartMenuExperienceHost.exe", L"SearchApp.exe", L"SearchHost.exe", L"Taskmgr.exe", L"obs64.exe",
        L"Microsoft.Photos.exe", L"PhotosApp.exe", L"Video.UI.exe", L"Code.exe", L"devenv.exe",
        L"CapFrameX.exe", L"steamwebhelper.exe", L"steam.exe", L"RiotClientServices.exe", L"RiotClientUx.exe",
        L"EpicGamesLauncher.exe", L"Battle.net.exe", L"claude.exe", L"Claude.exe", L"Adobe Premiere Pro.exe",
        L"Photoshop.exe", L"AfterFX.exe", L"Resolve.exe", L"WINWORD.EXE", L"EXCEL.EXE", L"POWERPNT.EXE", L"proton-drive.exe",
    };
    for (const wchar_t* n : list) if (sameExe(exe, n)) return true;
    return false;
}

static DWORD fullscreenForeground(bool anyWindow = false) {
    HWND fg = GetForegroundWindow();
    if (!fg || !IsWindowVisible(fg) || IsIconic(fg)) return 0;
    wchar_t cls[64];
    GetClassNameW(fg, cls, 64);
    if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"Shell_TrayWnd")) return 0;
    if (anyWindow) {
        DWORD p = 0;
        GetWindowThreadProcessId(fg, &p);
        return p == GetCurrentProcessId() ? 0 : p;
    }
    RECT wr;
    if (!GetWindowRect(fg, &wr)) return 0;
    MONITORINFO mi{};
    mi.cbSize = sizeof mi;
    if (!GetMonitorInfoW(MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST), &mi)) return 0;
    bool covers = wr.left <= mi.rcMonitor.left && wr.top <= mi.rcMonitor.top &&
                  wr.right >= mi.rcMonitor.right && wr.bottom >= mi.rcMonitor.bottom;
    if (!covers) {
        QUERY_USER_NOTIFICATION_STATE st;
        if (FAILED(SHQueryUserNotificationState(&st)) || st != QUNS_RUNNING_D3D_FULL_SCREEN) return 0;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId() ? 0 : pid;
}

bool GameDetector::update(const ProcList& pl, const std::vector<std::wstring>& games) {
    DWORD found = 0;
    std::wstring exe;
    const char* how = "";
    if (DWORD pid = fullscreenForeground()) {
        std::wstring e = pl.exeOf(pid);
        if (e.empty()) e = exeNameOf(pid);
        if (!e.empty() && !notAGame(e)) { exe = e; found = pl.root(e); how = "fullscreen"; if (!found) found = pid; }
    }
    if (pid_ && pl.alive(pid_)) {
        if (!found) {
            if (DWORD pid = fullscreenForeground(true)) {
                const std::wstring e = pl.exeOf(pid);
                for (const auto& g : games) if (!e.empty() && sameExe(e, g)) { exe = e; found = pl.root(e); how = "in the games list"; break; }
            }
        }
        if (!found || found == pid_) { rival_ = 0; return false; }
        const uint64_t now = GetTickCount64();
        if (rival_ != found) { rival_ = found; rivalSince_ = now; return false; }
        if (now - rivalSince_ < 10000) return false;
    }
    rival_ = 0;
    if (!found) {
        for (const auto& g : games) {
            if (DWORD pid = pl.root(g)) { found = pid; exe = pl.exeOf(pid); how = "in the games list"; break; }
        }
    }
    if (found == pid_) return false;
    std::wstring name = found ? gameDisplayName(exe, found) : L"";
    {
        std::lock_guard<std::mutex> lk(m_);
        if (found) printf("[game] %s (%s, pid %lu, %s)\n", toUtf8(name).c_str(), toUtf8(exe).c_str(), found, how);
        else printf("[game] %s exited\n", toUtf8(exe_).c_str());
        if (!name_.empty()) { lastName_ = name_; lastExit_ = GetTickCount64(); }
        exe_ = found ? exe : L"";
        name_ = name;
    }
    pid_ = found;
    return true;
}

std::wstring GameDetector::name(uint64_t maxAgeMs) const {
    std::lock_guard<std::mutex> lk(m_);
    if (!name_.empty()) return name_;
    if (maxAgeMs && !lastName_.empty() && GetTickCount64() - lastExit_ <= maxAgeMs) return lastName_;
    return {};
}

static std::wstring fileDescription(DWORD pid) {
    std::wstring path;
    if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t buf[MAX_PATH];
        DWORD n = MAX_PATH;
        if (QueryFullProcessImageNameW(h, 0, buf, &n)) path.assign(buf, n);
        CloseHandle(h);
    }
    if (path.empty()) return {};
    DWORD dummy = 0, size = GetFileVersionInfoSizeW(path.c_str(), &dummy);
    if (!size) return {};
    std::vector<BYTE> data(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) return {};
    struct Lang { WORD lang, cp; } *langs = nullptr;
    UINT len = 0;
    if (!VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", (void**)&langs, &len) || len < sizeof(Lang)) return {};
    wchar_t key[64];
    swprintf(key, 64, L"\\StringFileInfo\\%04x%04x\\FileDescription", langs[0].lang, langs[0].cp);
    wchar_t* s = nullptr;
    if (!VerQueryValueW(data.data(), key, (void**)&s, &len) || !s) return {};
    return s;
}

static std::wstring folderSafe(std::wstring s) {
    std::wstring out;
    for (wchar_t c : s) {
        if (c < 32 || wcschr(L"<>:\"/\\|?*", c)) c = L' ';
        if (c == L' ' && (out.empty() || out.back() == L' ')) continue;
        out += c;
    }
    while (!out.empty() && (out.back() == L' ' || out.back() == L'.')) out.pop_back();
    if (out.size() > 60) out.resize(60);
    while (!out.empty() && out.back() == L' ') out.pop_back();
    static const wchar_t* reserved[] = { L"CON", L"PRN", L"AUX", L"NUL", L"COM1", L"COM2", L"COM3", L"COM4", L"LPT1", L"LPT2", L"LPT3" };
    for (const wchar_t* r : reserved) if (_wcsicmp(out.c_str(), r) == 0) out += L"_";
    return out;
}

std::wstring gameDisplayName(const std::wstring& exe, DWORD pid) {
    static const struct { const wchar_t* exe; const wchar_t* name; } known[] = {
        { L"VALORANT-Win64-Shipping.exe", L"Valorant" }, { L"cs2.exe", L"Counter-Strike 2" },
        { L"FortniteClient-Win64-Shipping.exe", L"Fortnite" }, { L"r5apex.exe", L"Apex Legends" },
        { L"r5apex_dx12.exe", L"Apex Legends" }, { L"League of Legends.exe", L"League of Legends" },
        { L"RocketLeague.exe", L"Rocket League" }, { L"Overwatch.exe", L"Overwatch 2" },
        { L"Marvel-Win64-Shipping.exe", L"Marvel Rivals" }, { L"TslGame.exe", L"PUBG" }, { L"dota2.exe", L"Dota 2" },
        { L"RainbowSix.exe", L"Rainbow Six Siege" }, { L"RainbowSix_Vulkan.exe", L"Rainbow Six Siege" },
        { L"GTA5.exe", L"GTA V" }, { L"GTA5_Enhanced.exe", L"GTA V" }, { L"eldenring.exe", L"Elden Ring" },
        { L"destiny2.exe", L"Destiny 2" }, { L"cod.exe", L"Call of Duty" }, { L"RobloxPlayerBeta.exe", L"Roblox" },
        { L"Minecraft.Windows.exe", L"Minecraft" }, { L"javaw.exe", L"Minecraft" }, { L"sbox.exe", L"s&box" },
        { L"hl2.exe", L"Half-Life 2" }, { L"gmod.exe", L"Garry's Mod" }, { L"csgo.exe", L"CS GO" },
        { L"DeadByDaylight-Win64-Shipping.exe", L"Dead by Daylight" }, { L"FallGuys_client_game.exe", L"Fall Guys" },
        { L"Warframe.x64.exe", L"Warframe" }, { L"EscapeFromTarkov.exe", L"Escape from Tarkov" },
        { L"deadlock.exe", L"Deadlock" }, { L"project8.exe", L"Deadlock" }, { L"TheFinals.exe", L"The Finals" },
        { L"Discovery.exe", L"The Finals" }, { L"bf2042.exe", L"Battlefield 2042" }, { L"bf6.exe", L"Battlefield 6" },
        { L"Cyberpunk2077.exe", L"Cyberpunk 2077" }, { L"witcher3.exe", L"The Witcher 3" }, { L"osu!.exe", L"osu!" },
        { L"Terraria.exe", L"Terraria" }, { L"Among Us.exe", L"Among Us" }, { L"RDR2.exe", L"Red Dead Redemption 2" },
    };
    for (const auto& k : known) if (sameExe(exe, k.exe)) return folderSafe(k.name);

    std::wstring d = folderSafe(fileDescription(pid));
    std::wstring lower = d;
    for (auto& c : lower) c = towlower(c);
    bool junk = d.size() < 2 || d.size() > 40;
    for (const wchar_t* w : { L"shipping", L"unreal", L"unity", L"launcher", L"bootstrap", L"win64", L"client", L".exe", L"game.exe" })
        if (lower.find(w) != std::wstring::npos) junk = true;
    if (!junk) return d;

    std::wstring s = exe;
    auto cut = [&](const wchar_t* suf) {
        size_t n = wcslen(suf);
        if (s.size() > n && _wcsicmp(s.c_str() + s.size() - n, suf) == 0) { s.resize(s.size() - n); return true; }
        return false;
    };
    cut(L".exe");
    for (bool again = true; again;) {
        again = false;
        for (const wchar_t* suf : { L"-Win64-Shipping", L"-WinGDK-Shipping", L"-Shipping", L"_dx12", L"_dx11", L"_Vulkan", L"_x64", L"64", L"_BE", L"_EAC" })
            if (cut(suf)) again = true;
    }
    s = folderSafe(s);
    return s.empty() ? L"Game" : s;
}
