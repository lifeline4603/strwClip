#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct Hotkey {
    unsigned mods = 0;
    unsigned vk = 0;
    int seconds = 30;
};

struct AudioTrackSettings {
    enum Type { Rest, Apps, Game } type = Apps;
    std::string name;
    std::vector<std::wstring> apps;
};

struct Config {
    int     monitorIndex = 0;
    int     outWidth     = 1920;
    int     outHeight    = 1080;
    int     fps          = 60;
    int     bitrateMbps  = 30;
    int64_t bitrateBps   = 0;
    enum Codec { HEVC, H264 } codec = HEVC;
    int     gopSeconds   = 1;
    bool    cursor       = false;

    static constexpr size_t kMaxHotkeys = 8;
    std::vector<Hotkey> hotkeys{ { 0x1, 0x78, 30 }, { 0x1, 0x79, 120 } };

    Hotkey markKey{ 0x1, 0x77, 0 };

    std::wstring outputDir;
    bool gameFolders = true;

    int  maxClipMB = 0;
    int  discordMB = 20;

    enum AudioMode { Desktop, Tracks } audioMode = Tracks;
    std::vector<AudioTrackSettings> tracks;
    bool         mic = false;
    std::wstring micDevice;
    int          audioBitrate = 192000;
    std::vector<std::wstring> games;

    bool         uploadEnabled = false;
    std::wstring protonCli;
    std::wstring uploadFolder = L"strwClip";
    bool         uploadPauseGaming = true;
    bool         uploadDeleteLocal = false;

    bool startWithWindows = false;
    bool saveSound = true;
    bool toast = true;
    bool hideFromCapture = false;
    bool autoUpdate = false;
    bool firstRunPending = false;

    Config();

    int64_t bitrate() const { return bitrateBps ? bitrateBps : (int64_t)bitrateMbps * 1'000'000; }
    int64_t peakBitrate() const { return bitrate() * 3 / 2; }
    int maxClipSeconds() const {
        int m = 0;
        for (const auto& h : hotkeys) if (h.vk && h.seconds > m) m = h.seconds;
        return m ? m : 30;
    }
    std::wstring clipsDir() const;
};

bool loadConfig(Config& c, const std::wstring& path);
bool saveConfig(const Config& c, const std::wstring& path);
std::string configText(const Config& c);
std::wstring configPath();
std::wstring exeDir();

std::string  hotkeyName(const Hotkey& h);
bool         parseHotkey(const std::string& s, Hotkey& h);
std::string  toUtf8(const std::wstring& w);
std::wstring fromUtf8(const std::string& s);

struct Packet {
    std::shared_ptr<const std::vector<uint8_t>> data;
    int64_t frame = 0;
    bool    idr   = false;
};
