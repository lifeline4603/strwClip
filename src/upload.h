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
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "common.h"
#include "games.h"

std::wstring findProtonCli(const std::wstring& configured);

class Uploader {
public:
    struct Done {
        std::wstring local, remote;
        int64_t bytes = 0;
        int64_t time = 0;
        std::wstring link;
    };
    struct Status {
        enum State { Off, NoCli, Idle, Uploading, Gaming, Waiting, Paused } state = Off;
        enum Account { Unknown, Checking, SignedIn, SignedOut } account = Unknown;
        std::wstring cli, email, accountError;
        std::wstring current;
        int64_t currentBytes = 0;
        uint32_t startedTick = 0;
        int queued = 0;
        std::wstring game;
        int retryInSec = 0;
        std::wstring lastError;
        std::vector<Done> recent;
        int linkBusy = -1;
        std::wstring linkError;
    };

    Uploader();
    ~Uploader();
    void start(const Config& cfg);
    void stop();
    void configure(const Config& cfg);
    void enqueue(const std::wstring& path);
    std::vector<std::wstring> notUploaded(const std::wstring& dir) const;
    int enqueueAll(const std::vector<std::wstring>& paths);
    void retryNow();
    void setPaused(bool p);
    bool paused() const { return manualPause_; }
    void checkAccount();
    void makeLink(int recentIndex);
    void signIn();
    Status status() const;

private:
    struct Item { std::wstring path; int attempts = 0; };
    void run();
    bool gameRunning(std::wstring& name);
    bool ensureFolder(const std::wstring& rel);
    std::wstring gameFolderOf(const std::wstring& path) const;
    void uploadOne(Item it);
    void rotateQueue();
    void loadState();
    void saveQueue();
    void saveDone();
    void doCheckAccount();
    void doMakeLink(int idx);
    std::wstring remoteFolder() const;

    mutable std::mutex m_;
    std::condition_variable cv_;
    std::thread th_;
    bool stop_ = false, wake_ = false;
    std::atomic<bool> manualPause_{ false };
    bool enabled_ = false, pauseGaming_ = true, deleteAfter_ = false;
    std::wstring cli_, folder_;
    std::vector<std::wstring> games_;
    std::deque<Item> queue_;
    std::vector<Done> done_;
    Status st_;
    std::set<std::wstring> okFolders_;
    std::wstring clipsDir_;
    uint64_t retryAt_ = 0;
    uint64_t lastGameTick_ = 0;
    std::wstring cliSetting_;
    GameDetector det_;
    std::wstring lastGame_;
    uint64_t lastGameCheck_ = 0;
    std::vector<std::thread> side_;
};
