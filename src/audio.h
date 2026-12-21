#pragma once

#include "common.h"
#include "aac.h"
#include "games.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct Config;

class AudioRing {
public:
    explicit AudioRing(int64_t keepFrames) : keep_(keepFrames) {}
    void push(Packet p) {
        std::lock_guard<std::mutex> lk(m_);
        q_.push_back(std::move(p));
        while ((int64_t)q_.size() > keep_) q_.pop_front();
    }
    void clear() { std::lock_guard<std::mutex> lk(m_); q_.clear(); }
    std::vector<Packet> range(int64_t from, int64_t to) const {
        std::lock_guard<std::mutex> lk(m_);
        std::vector<Packet> out;
        for (const auto& p : q_) if (p.frame >= from && p.frame < to) out.push_back(p);
        return out;
    }
private:
    mutable std::mutex m_;
    std::deque<Packet> q_;
    int64_t keep_;
};

struct AudioTrackSpec {
    enum Kind { Desktop, Rest, Apps, Game, Mic } kind = Desktop;
    std::string name;
    std::vector<std::wstring> apps;
    std::wstring micDevice;
    int channels = 2;
    int bitrate = 192000;
    int configIndex = -1;
};

class AudioTrack {
public:
    AudioTrack(AudioTrackSpec spec, int64_t keepSeconds, int64_t epochQpc);
    ~AudioTrack();
    void start();
    void stop();

    void setTarget(size_t capture, DWORD pid);

    const AudioTrackSpec& spec() const { return spec_; }
    const AudioRing& ring() const { return ring_; }
    float takeStatsPeak() { return statsPeak_.exchange(0) / 32768.0f; }
    float takeMeterPeak() { return meterPeak_.exchange(0) / 32768.0f; }
    void  requestReopen() { reopenAll_ = true; }

private:
    struct Capture;
    void run();
    bool open(Capture& c);
    void close(Capture& c);
    void add(Capture& c, const int16_t* pcm, uint32_t frames, int64_t at);
    void mixUpTo(int64_t target);
    int64_t nowSample() const;
    int64_t qpc100nsToSample(uint64_t t100ns) const;

    AudioTrackSpec spec_;
    int64_t        epochQpc_, qpcFreq_;
    AudioRing      ring_;
    AacEncoder     aac_;
    std::vector<std::unique_ptr<Capture>> caps_;

    std::vector<int32_t> mix_;
    int64_t              encPos_ = 0;
    int64_t              aacOut_ = 0;
    std::vector<int16_t> pcmOut_;

    std::atomic<int>  statsPeak_{0}, meterPeak_{0};
    std::atomic<bool> reopenAll_{false};
    std::atomic<bool> stop_{false};
    std::thread       thread_;
};

class AudioEngine {
public:
    AudioEngine(const Config& cfg, int64_t epochQpc);
    ~AudioEngine() { stop(); }
    void start();
    void stop();

    struct Clip {
        const AudioTrack* track;
        std::vector<Packet> frames;
        int64_t startOffset;
    };
    std::vector<Clip> clip(int64_t f0, int64_t f1, int fps) const;
    std::string statsLevels();
    std::vector<float> meterLevels();
    int configIndex(size_t track) const { return tracks_[track]->spec().configIndex; }
    size_t trackCount() const { return tracks_.size(); }
    std::wstring currentGame() const { return game_.exe(); }
    std::wstring gameName(uint64_t maxAgeMs) const { return game_.name(maxAgeMs); }

private:
    void resolveTargets();
    std::vector<std::unique_ptr<AudioTrack>> tracks_;
    std::vector<std::wstring> games_;
    GameDetector game_;
    bool warned_ = false;
    std::atomic<bool> stop_{false};
    std::thread watcher_;
    HANDLE wake_ = nullptr;
};

std::vector<std::wstring> runningAudioApps();
std::vector<std::pair<std::wstring, std::wstring>> micDevices();
