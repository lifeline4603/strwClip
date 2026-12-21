#include "common.h"
#include "games.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <sstream>

Config::Config() {
    AudioTrackSettings rest;
    rest.type = AudioTrackSettings::Rest;
    rest.name = "Game";
    AudioTrackSettings discord;
    discord.type = AudioTrackSettings::Apps;
    discord.name = "Discord";
    discord.apps = { L"Discord.exe", L"DiscordPTB.exe", L"DiscordCanary.exe", L"DiscordDevelopment.exe" };
    tracks = { rest, discord };
    games = defaultGames();
}

std::string toUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

std::wstring fromUtf8(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

std::wstring exeDir() {
    wchar_t buf[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring p(buf, n);
    size_t slash = p.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"." : p.substr(0, slash);
}

std::wstring configPath() { return exeDir() + L"\\strwclip.ini"; }

std::wstring Config::clipsDir() const {
    if (!outputDir.empty()) return outputDir;
    std::wstring dir;
    PWSTR videos = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Videos, 0, nullptr, &videos))) dir = videos;
    CoTaskMemFree(videos);
    if (dir.empty()) dir = exeDir();
    return dir + L"\\strwClip";
}

static std::string keyName(unsigned vk) {
    if (vk >= VK_F1 && vk <= VK_F24) return "F" + std::to_string(vk - VK_F1 + 1);
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) return std::string(1, (char)vk);
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return "Num" + std::to_string(vk - VK_NUMPAD0);
    switch (vk) {
        case VK_SPACE: return "Space";   case VK_INSERT: return "Insert"; case VK_DELETE: return "Delete";
        case VK_HOME: return "Home";     case VK_END: return "End";       case VK_PRIOR: return "PageUp";
        case VK_NEXT: return "PageDown"; case VK_PAUSE: return "Pause";   case VK_SNAPSHOT: return "PrintScreen";
        case VK_SCROLL: return "ScrollLock";
        case VK_MULTIPLY: return "Num*"; case VK_ADD: return "Num+"; case VK_SUBTRACT: return "Num-";
        case VK_DIVIDE: return "Num/";   case VK_DECIMAL: return "Num.";
    }
    char buf[8];
    snprintf(buf, sizeof buf, "0x%02X", vk);
    return buf;
}

std::string hotkeyName(const Hotkey& h) {
    if (!h.vk) return "";
    std::string s;
    if (h.mods & MOD_CONTROL) s += "Ctrl+";
    if (h.mods & MOD_ALT)     s += "Alt+";
    if (h.mods & MOD_SHIFT)   s += "Shift+";
    if (h.mods & MOD_WIN)     s += "Win+";
    return s + keyName(h.vk);
}

bool parseHotkey(const std::string& str, Hotkey& h) {
    h.mods = 0; h.vk = 0;
    if (str.empty()) return true;
    for (size_t start = 0; start < str.size();) {
        size_t plus = str.find('+', start);
        if (plus == str.size() - 1) plus = std::string::npos;
        const std::string part = str.substr(start, plus == std::string::npos ? std::string::npos : plus - start);
        start = plus == std::string::npos ? str.size() : plus + 1;
        if (part == "Ctrl") h.mods |= MOD_CONTROL;
        else if (part == "Alt") h.mods |= MOD_ALT;
        else if (part == "Shift") h.mods |= MOD_SHIFT;
        else if (part == "Win") h.mods |= MOD_WIN;
        else {
            for (unsigned vk = 1; vk < 256; ++vk)
                if (keyName(vk) == part) { h.vk = vk; break; }
            if (!h.vk && part.size() > 2 && part[0] == '0' && part[1] == 'x') h.vk = (unsigned)strtoul(part.c_str(), nullptr, 16);
        }
    }
    return h.vk != 0;
}

using Ini = std::map<std::string, std::string>;

static Ini readIni(const std::wstring& path, bool& exists) {
    Ini ini;
    FILE* f = _wfopen(path.c_str(), L"rb");
    exists = f != nullptr;
    if (!f) return ini;
    std::string data;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) data.append(buf, n);
    fclose(f);
    if (data.size() >= 3 && (uint8_t)data[0] == 0xEF) data.erase(0, 3);

    std::string section;
    std::stringstream ss(data);
    std::string line;
    auto trim = [](std::string s) {
        size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
        return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
    };
    while (std::getline(ss, line)) {
        line = trim(line);
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        if (line.front() == '[' && line.back() == ']') { section = line.substr(1, line.size() - 2); continue; }
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        ini[section + "." + trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
    }
    return ini;
}

bool loadConfig(Config& c, const std::wstring& path) {
    bool exists = false;
    Ini ini = readIni(path, exists);
    if (!exists) return false;
    auto get = [&](const char* k, const std::string& def) { auto it = ini.find(k); return it == ini.end() ? def : it->second; };
    auto geti = [&](const char* k, int def) { auto it = ini.find(k); return it == ini.end() ? def : atoi(it->second.c_str()); };

    c.monitorIndex = geti("video.monitor", c.monitorIndex);
    std::string res = get("video.resolution", "1920x1080");
    if (res == "native") { c.outWidth = 0; c.outHeight = 0; }
    else if (sscanf(res.c_str(), "%dx%d", &c.outWidth, &c.outHeight) != 2) { c.outWidth = 1920; c.outHeight = 1080; }
    c.fps = geti("video.fps", c.fps);
    if (c.fps < 10 || c.fps > 240) c.fps = 60;
    c.bitrateMbps = geti("video.bitrate_mbps", c.bitrateMbps);
    if (c.bitrateMbps < 2 || c.bitrateMbps > 150) c.bitrateMbps = 30;
    c.codec = get("video.codec", "hevc") == "h264" ? Config::H264 : Config::HEVC;
    c.cursor = geti("video.cursor", 0) != 0;

    c.hotkeys.resize((size_t)std::max(1, std::min((int)Config::kMaxHotkeys, geti("hotkeys.count", 2))));
    for (size_t i = 0; i < c.hotkeys.size(); ++i) {
        std::string k = "hotkeys.save" + std::to_string(i + 1);
        auto it = ini.find(k);
        if (it != ini.end()) parseHotkey(it->second, c.hotkeys[i]);
        c.hotkeys[i].seconds = geti((k + "_seconds").c_str(), c.hotkeys[i].seconds);
        if (c.hotkeys[i].seconds < 5 || c.hotkeys[i].seconds > 600) c.hotkeys[i].seconds = 30;
    }

    if (ini.count("hotkeys.mark")) parseHotkey(ini["hotkeys.mark"], c.markKey);

    c.outputDir = fromUtf8(get("output.folder", ""));
    c.gameFolders = geti("output.game_folders", 1) != 0;
    c.maxClipMB = geti("output.max_clip_mb", 0);
    if (c.maxClipMB) c.maxClipMB = std::max(5, std::min(10000, c.maxClipMB));
    c.discordMB = std::max(5, std::min(1000, geti("output.discord_mb", c.discordMB)));

    c.audioMode = get("audio.mode", "tracks") == "desktop" ? Config::Desktop : Config::Tracks;
    c.audioBitrate = geti("audio.bitrate_kbps", c.audioBitrate / 1000) * 1000;
    if (c.audioBitrate != 96000 && c.audioBitrate != 128000 && c.audioBitrate != 160000) c.audioBitrate = 192000;
    c.mic = geti("audio.mic", 0) != 0;
    c.micDevice = fromUtf8(get("audio.mic_device", ""));
    int nt = geti("audio.tracks", -1);
    if (nt >= 0) {
        c.tracks.clear();
        for (int i = 1; i <= nt && i <= 8; ++i) {
            std::string p = "audio.track" + std::to_string(i) + "_";
            AudioTrackSettings t;
            t.name = get((p + "name").c_str(), "Track " + std::to_string(i));
            std::string type = get((p + "type").c_str(), "apps");
            t.type = type == "rest" ? AudioTrackSettings::Rest : type == "game" ? AudioTrackSettings::Game : AudioTrackSettings::Apps;
            std::stringstream ss(get((p + "apps").c_str(), ""));
            std::string app;
            while (std::getline(ss, app, ';')) if (!app.empty()) t.apps.push_back(fromUtf8(app));
            c.tracks.push_back(t);
        }
    }

    if (ini.count("games.list")) {
        c.games.clear();
        std::stringstream ss(get("games.list", ""));
        std::string g;
        while (std::getline(ss, g, ';')) if (!g.empty()) c.games.push_back(fromUtf8(g));
    }

    c.uploadEnabled = geti("upload.enabled", 0) != 0;
    c.protonCli = fromUtf8(get("upload.cli", ""));
    c.uploadFolder = fromUtf8(get("upload.folder", toUtf8(c.uploadFolder)));
    c.uploadPauseGaming = geti("upload.pause_while_gaming", 1) != 0;
    c.uploadDeleteLocal = geti("upload.delete_after_upload", 0) != 0;

    c.startWithWindows = geti("general.start_with_windows", 0) != 0;
    c.saveSound = geti("general.save_sound", 1) != 0;
    c.toast = geti("general.toast", 1) != 0;
    c.hideFromCapture = geti("general.hide_from_capture", 0) != 0;
    c.autoUpdate = geti("general.auto_update", 0) != 0;
    c.firstRunPending = geti("general.first_run", 0) != 0;
    return true;
}

std::string configText(const Config& c) {
    std::string s;
    auto kv = [&](const std::string& k, const std::string& v) { s += k + "=" + v + "\r\n"; };
    s += "; strwClip settings. The settings window writes this file; you can also edit it while strwClip is closed.\r\n\r\n";
    s += "[video]\r\n";
    kv("monitor", std::to_string(c.monitorIndex));
    kv("resolution", c.outWidth ? std::to_string(c.outWidth) + "x" + std::to_string(c.outHeight) : "native");
    kv("fps", std::to_string(c.fps));
    kv("bitrate_mbps", std::to_string(c.bitrateMbps));
    kv("codec", c.codec == Config::H264 ? "h264" : "hevc");
    kv("cursor", c.cursor ? "1" : "0");
    s += "\r\n[hotkeys]\r\n";
    kv("count", std::to_string(c.hotkeys.size()));
    for (size_t i = 0; i < c.hotkeys.size(); ++i) {
        std::string k = "save" + std::to_string(i + 1);
        kv(k, hotkeyName(c.hotkeys[i]));
        kv(k + "_seconds", std::to_string(c.hotkeys[i].seconds));
    }
    kv("mark", hotkeyName(c.markKey));
    s += "\r\n[output]\r\n";
    kv("folder", toUtf8(c.outputDir));
    kv("game_folders", c.gameFolders ? "1" : "0");
    kv("max_clip_mb", std::to_string(c.maxClipMB));
    kv("discord_mb", std::to_string(c.discordMB));
    s += "\r\n[audio]\r\n";
    kv("mode", c.audioMode == Config::Desktop ? "desktop" : "tracks");
    kv("bitrate_kbps", std::to_string(c.audioBitrate / 1000));
    kv("mic", c.mic ? "1" : "0");
    kv("mic_device", toUtf8(c.micDevice));
    kv("tracks", std::to_string(c.tracks.size()));
    for (size_t i = 0; i < c.tracks.size(); ++i) {
        const auto& t = c.tracks[i];
        std::string p = "track" + std::to_string(i + 1) + "_";
        std::string apps;
        for (const auto& a : t.apps) { if (!apps.empty()) apps += ";"; apps += toUtf8(a); }
        kv(p + "name", t.name);
        kv(p + "type", t.type == AudioTrackSettings::Rest ? "rest" : t.type == AudioTrackSettings::Game ? "game" : "apps");
        kv(p + "apps", apps);
    }
    s += "\r\n[games]\r\n";
    {
        std::string list;
        for (const auto& g : c.games) { if (!list.empty()) list += ";"; list += toUtf8(g); }
        kv("list", list);
    }
    s += "\r\n[upload]\r\n";
    kv("enabled", c.uploadEnabled ? "1" : "0");
    kv("cli", toUtf8(c.protonCli));
    kv("folder", toUtf8(c.uploadFolder));
    kv("pause_while_gaming", c.uploadPauseGaming ? "1" : "0");
    kv("delete_after_upload", c.uploadDeleteLocal ? "1" : "0");
    s += "\r\n[general]\r\n";
    kv("start_with_windows", c.startWithWindows ? "1" : "0");
    kv("save_sound", c.saveSound ? "1" : "0");
    kv("toast", c.toast ? "1" : "0");
    kv("hide_from_capture", c.hideFromCapture ? "1" : "0");
    kv("auto_update", c.autoUpdate ? "1" : "0");

    return s;
}

bool saveConfig(const Config& c, const std::wstring& path) {
    const std::string s = configText(c);
    std::wstring tmp = path + L".tmp";
    FILE* f = _wfopen(tmp.c_str(), L"wb");
    if (!f) return false;
    bool ok = fwrite(s.data(), 1, s.size(), f) == s.size();
    ok = fclose(f) == 0 && ok;
    return ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}
