#pragma once

#include "common.h"

#include <functional>
#include <string>
#include <vector>

struct Mp4Video {
    int width  = 0;
    int height = 0;
    int fps    = 60;
    bool h264  = false;
    std::vector<int64_t> marks = {};
};

struct Mp4Audio {
    std::string name;
    int channels = 2;
    int bitrate  = 0;
    std::vector<uint8_t> asc;
    std::vector<Packet> frames;
    int64_t startOffset = 0;
};

// pkts must start with an IDR, no B-frames
bool writeClipMp4(const std::wstring& path, const std::vector<Packet>& pkts, const Mp4Video& video,
                  const std::vector<Mp4Audio>& audio, std::string& error);

struct Mp4VideoSample { int64_t frame; bool idr; };
using Mp4SampleData = std::function<const std::vector<uint8_t>*(size_t i, std::vector<uint8_t>& scratch)>;
bool writeClipMp4(const std::wstring& path, const std::vector<Mp4VideoSample>& samples, const Mp4SampleData& getData,
                  const Mp4Video& video, const std::vector<Mp4Audio>& audio, std::string& error);
