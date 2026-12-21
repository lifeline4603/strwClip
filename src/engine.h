#pragma once

#include "common.h"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class Capture;
class Encoder;
class PacketRing;
class AudioEngine;

struct SaveResult {
    bool ok = false;
    std::wstring path;
    std::wstring game;
    std::string error;
    int hotkeySeconds = 0;
    double seconds = 0;
    uint64_t bytes = 0;
    int marks = 0;
    int width = 0, height = 0, fps = 0;
    Config::Codec codec = Config::HEVC;
    std::vector<uint32_t> thumb;
    int thumbW = 0, thumbH = 0;
};

class Engine {
public:
    Engine();
    ~Engine();

    bool start(const Config& cfg, std::string& error);
    void stop();
    bool running() const { return running_; }
    bool lost() const { return running_ && lost_; }

    bool save(int seconds, bool gameFolder, std::function<void(SaveResult)> done);

    bool mark();
    double bufferedSeconds() const;
    int outWidth() const { return cfg_.outWidth; }
    int outHeight() const { return cfg_.outHeight; }

    struct Meter { int configTrack; float level; };
    std::vector<Meter> meters();
    std::wstring currentGame() const;

private:
    void encodeLoop();
    void thumbnailTick(void* tex, unsigned w, unsigned h, int64_t tick);

    Config cfg_;
    int64_t epoch_ = 0;
    std::unique_ptr<Capture>     cap_;
    std::unique_ptr<Encoder>     enc_;
    std::unique_ptr<PacketRing>  ring_;
    std::unique_ptr<AudioEngine> audio_;
    std::vector<int>             trackConfigIndex_;
    std::thread       encThread_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> lost_{false};
    bool              running_ = false;

    std::vector<int64_t> marks_;

    std::mutex saveM_;
    std::condition_variable saveCv_;
    int activeSaves_ = 0;

    struct Thumb;
    std::unique_ptr<Thumb> thumb_;
    std::atomic<bool> thumbWanted_{false};
    std::mutex thumbM_;
    std::vector<uint32_t> thumbPixels_;
    int thumbW_ = 0, thumbH_ = 0;
    uint64_t thumbSerial_ = 0;
};

std::vector<std::wstring> listMonitors();
