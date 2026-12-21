#pragma once

#include <windows.h>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class AppUpdater {
public:
    struct Status {
        enum State { Unavailable, Idle, Checking, Downloading, UpToDate, Ready, Failed } state = Idle;
        std::wstring why;
        std::wstring version;
        std::wstring error;
        std::wstring waitingFor;
        int64_t lastCheck = 0;
    };

    void start(HWND notify, bool automatic, const std::vector<std::wstring>& games);
    void configure(bool automatic, const std::vector<std::wstring>& games);
    void checkNow();
    bool installNow(std::wstring& error);
    Status status();
    void stop();
    ~AppUpdater() { stop(); }

private:
    void run();
    bool check(std::wstring& error);
    bool readyFileOk(const std::wstring& path, const std::wstring& version, const std::vector<uint8_t>& sha, const std::vector<uint8_t>& sig);

    std::mutex m_;
    std::condition_variable cv_;
    std::thread th_;
    HWND notify_ = nullptr;
    bool automatic_ = false, stop_ = false, checkRequested_ = false;
    std::vector<std::wstring> games_;
    Status st_;
    bool triedLately(const std::wstring& version);
    std::wstring readyPath_, notified_, installPosted_;
};
