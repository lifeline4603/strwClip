#pragma once

#include <cstdint>
#include <functional>
#include <vector>

struct IMFTransform;
struct IMFSample;

class AacEncoder {
public:
    static constexpr int kSampleRate = 48000;
    static constexpr int kFrameSamples = 1024;

    static int delay();

    ~AacEncoder();
    bool init(int channels, int bitrate);
    bool encode(const int16_t* pcm, size_t frames, const std::function<void(std::vector<uint8_t>&&)>& sink);

    int channels() const { return channels_; }
    int bitrate()  const { return bitrate_; }
    std::vector<uint8_t> audioSpecificConfig() const;

private:
    bool drain(const std::function<void(std::vector<uint8_t>&&)>& sink);

    IMFTransform* mft_ = nullptr;
    int channels_ = 2, bitrate_ = 0;
    uint32_t outBufSize_ = 0;
    bool providesSamples_ = false;
    int64_t inputPos_ = 0;
};
