#pragma once

#include <cstdint>
#include <functional>
#include <string>

struct CompressOptions {
    int64_t target = 0;
    bool h264 = true;
    bool mixAudio = false;
    int maxFps = 0;
};
struct CompressResult {
    int64_t bytes = 0;
    double seconds = 0;
    int width = 0, height = 0, fps = 0;
    std::string error;
};

bool compressClip(const std::wstring& src, const std::wstring& dst, const CompressOptions& o,
                  const std::function<bool(float)>& tick, CompressResult& r);

bool canCompress();
