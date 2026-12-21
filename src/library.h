#pragma once

#include <windows.h>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

struct ClipEntry {
    std::wstring path, name, game;
    int64_t time = 0;
    int64_t bytes = 0;
};

class StarList {
public:
    bool has(const std::wstring& path);
    void set(const std::wstring& path, bool on);
private:
    void load();
    bool loaded_ = false;
    std::vector<std::wstring> paths_;
    std::set<std::wstring> keys_;
};

class ClipLibrary {
public:
    struct Details {
        bool done = false;
        double seconds = -1;
        int width = 0, height = 0;
        int marks = 0;
        std::shared_ptr<const std::vector<uint32_t>> thumb;
        int thumbW = 0, thumbH = 0;
        uint64_t serial = 0;
    };

    ~ClipLibrary() { clear(); }
    void scan(const std::wstring& clipsDir);
    const std::vector<ClipEntry>& clips() const { return clips_; }
    Details details(const ClipEntry& c, HWND notify);
    void clear();

private:
    void run();
    static std::wstring key(const ClipEntry& c);

    std::vector<ClipEntry> clips_;
    std::mutex m_;
    std::condition_variable cv_;
    std::map<std::wstring, Details> details_;
    std::deque<std::pair<std::wstring, std::wstring>> queue_;
    std::thread worker_;
    HWND notify_ = nullptr;
    bool stop_ = false;
    uint64_t serial_ = 0;
};
