#pragma once

#include "common.h"

#include <cstdio>
#include <string>
#include <vector>

class Mp4Reader {
public:
    struct Sample { uint64_t offset; uint32_t size; int64_t time; bool sync; };
    struct Track {
        bool video = false;
        std::string name;
        uint32_t timescale = 0;
        std::vector<Sample> samples;
        bool h264 = false;
        int width = 0, height = 0;
        std::vector<std::vector<uint8_t>> paramSets;
        int channels = 2;
        int bitrate = 0;
        std::vector<uint8_t> asc;
        int64_t startOffset = 0;
    };

    ~Mp4Reader() { close(); }
    bool open(const std::wstring& path, std::string& error);
    void close();

    const Track& video() const { return tracks_[videoIndex_]; }
    std::vector<const Track*> audio() const;
    int fps() const { return fps_; }
    const std::vector<int64_t>& marks() const { return marks_; }
    int64_t frames() const { return (int64_t)video().samples.size(); }
    int64_t frameOf(size_t i) const { return video().samples[i].time / frameTicks_; }

    bool read(const Sample& s, std::vector<uint8_t>& out);
    bool readAnnexB(size_t i, bool paramSets, std::vector<uint8_t>& out);

private:
    FILE* f_ = nullptr;
    std::vector<Track> tracks_;
    size_t videoIndex_ = 0;
    std::vector<int64_t> marks_;
    int fps_ = 60;
    int64_t frameTicks_ = 1000;
};
