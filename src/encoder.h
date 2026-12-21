#pragma once

#include "common.h"

#include <d3d11.h>
#include <functional>
#include <memory>

class Encoder {
public:
    using PacketSink = std::function<void(Packet)>;
    virtual ~Encoder() = default;

    virtual bool init(ID3D11Device* device, UINT inW, UINT inH, const Config& cfg) = 0;
    virtual bool encode(ID3D11Texture2D* tex, UINT w, UINT h, int64_t frameIndex, const PacketSink& sink) = 0;
    virtual void flush(const PacketSink& sink) = 0;
    virtual void shutdown() = 0;
    virtual const char* name() const = 0;
};

std::unique_ptr<Encoder> makeAmfEncoder();
std::unique_ptr<Encoder> makeNvEncoder();

std::unique_ptr<Encoder> createEncoder(ID3D11Device* device, UINT inW, UINT inH, const Config& cfg);
