#pragma once

#include <d3d11.h>
#include <cstdint>
#include <memory>
#include <vector>

class VideoDecoder {
public:
    virtual ~VideoDecoder() = default;
    virtual bool init(ID3D11Device* device, bool h264, int width, int height, int outW, int outH) = 0;
    virtual ID3D11Texture2D* decode(const std::vector<uint8_t>& au, bool show = true) = 0;
    virtual void reset() = 0;
    virtual const char* name() const = 0;
};

std::unique_ptr<VideoDecoder> makeD3D11Decoder();
bool canTranscode();

std::unique_ptr<VideoDecoder> createDecoder(ID3D11Device* device, bool h264, int width, int height, int outW, int outH);
