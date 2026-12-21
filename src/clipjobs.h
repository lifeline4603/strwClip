#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "common.h"
#include "compress.h"

class ClipJobs {
public:
    enum Kind { Discord, Limit };
    struct Result {
        Kind kind = Discord;
        bool ok = false, skipped = false;
        std::wstring path, out;
        CompressResult info;
    };
    struct Status {
        bool active = false;
        Kind kind = Discord;
        std::wstring path;
        float progress = 0;
    };

    ~ClipJobs() { stop(); }
    void start(HWND notify, UINT msg, const Config& cfg);
    void stop();
    void configure(const Config& cfg);
    void discord(const std::wstring& path);
    void limit(const std::wstring& path);
    void forget(const std::wstring& path);
    Status status() const;
    bool pending(const std::wstring& path, Kind k) const;

private:
    void run();
    void discordOne(const std::wstring& path);
    bool limitOne(const std::wstring& path);
    bool gameRunning();
    void post(Result r);
    void saveQueue();

    mutable std::mutex m_;
    std::condition_variable cv_;
    std::thread th_;
    HWND hwnd_ = nullptr;
    UINT msg_ = 0;
    bool stop_ = false;
    std::atomic<bool> abort_{ false };
    int maxMB_ = 0, discordMB_ = 20;
    std::vector<std::wstring> games_;
    std::deque<std::wstring> discord_, limit_;
    Status st_;
    struct Games;
    Games* det_ = nullptr;
};

bool recycleFile(const std::wstring& path, HWND owner, bool ask);
bool copyFileToClipboard(HWND owner, const std::wstring& path);
