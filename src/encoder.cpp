#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "encoder.h"

#include <dxgi.h>
#include <cstdio>

#include "core/Factory.h"
#include "components/Component.h"
#include "core/Version.h"
#include "components/VideoEncoderHEVC.h"
#include "components/VideoEncoderVCE.h"
#include "components/VideoConverter.h"
#include "components/ColorSpace.h"

namespace {

class AmfEncoder : public Encoder {
public:
    ~AmfEncoder() override { shutdown(); }
    bool init(ID3D11Device* device, UINT inW, UINT inH, const Config& cfg) override;
    bool encode(ID3D11Texture2D* tex, UINT w, UINT h, int64_t frameIndex, const PacketSink& sink) override;
    void flush(const PacketSink& sink) override;
    void shutdown() override;
    const char* name() const override { return "AMD AMF"; }

private:
    bool initConverter(UINT w, UINT h);
    bool drain(const PacketSink& sink);

    Config cfg_;
    amf::AMFFactory*      factory_ = nullptr;
    amf::AMFContextPtr    context_;
    amf::AMFComponentPtr  conv_;
    amf::AMFComponentPtr  enc_;
    UINT    convW_ = 0, convH_ = 0;
    amf_pts frameDur_ = 0;
};

#define CHECK_AMF(x, msg) do { AMF_RESULT _r = (x); if (_r != AMF_OK) { fprintf(stderr, "[error] %s (amf=%d)\n", msg, (int)_r); return false; } } while (0)

bool AmfEncoder::init(ID3D11Device* device, UINT inW, UINT inH, const Config& cfg) {
    cfg_ = cfg;
    frameDur_ = AMF_SECOND / cfg.fps;

    HMODULE amfDll = LoadLibraryW(AMF_DLL_NAME);
    if (!amfDll) { fprintf(stderr, "[error] amfrt64.dll not found (AMD driver installed?)\n"); return false; }
    auto amfInit = (AMFInit_Fn)GetProcAddress(amfDll, AMF_INIT_FUNCTION_NAME);
    if (!amfInit) { fprintf(stderr, "[error] AMFInit missing in amfrt64.dll\n"); return false; }
    CHECK_AMF(amfInit(AMF_FULL_VERSION, &factory_), "AMFInit (driver older than the SDK headers?)");

    CHECK_AMF(factory_->CreateContext(&context_), "CreateContext");
    CHECK_AMF(context_->InitDX11(device), "InitDX11");

    if (!initConverter(inW, inH)) return false;

    const amf_int64 gop = (amf_int64)cfg.fps * cfg.gopSeconds;
    if (cfg.codec == Config::HEVC) {
        CHECK_AMF(factory_->CreateComponent(context_, AMFVideoEncoder_HEVC, &enc_), "create HEVC encoder (GPU without HEVC?)");
        enc_->SetProperty(AMF_VIDEO_ENCODER_HEVC_USAGE, (amf_int64)AMF_VIDEO_ENCODER_HEVC_USAGE_TRANSCODING);
        enc_->SetProperty(AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET, (amf_int64)AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET_BALANCED);
        enc_->SetProperty(AMF_VIDEO_ENCODER_HEVC_FRAMESIZE, ::AMFConstructSize(cfg.outWidth, cfg.outHeight));
        enc_->SetProperty(AMF_VIDEO_ENCODER_HEVC_FRAMERATE, ::AMFConstructRate(cfg.fps, 1));
        enc_->SetProperty(AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD, (amf_int64)AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD_PEAK_CONSTRAINED_VBR);
        enc_->SetProperty(AMF_VIDEO_ENCODER_HEVC_TARGET_BITRATE, cfg.bitrate());
        enc_->SetProperty(AMF_VIDEO_ENCODER_HEVC_PEAK_BITRATE, cfg.peakBitrate());
        enc_->SetProperty(AMF_VIDEO_ENCODER_HEVC_GOP_SIZE, gop);
        enc_->SetProperty(AMF_VIDEO_ENCODER_HEVC_NUM_GOPS_PER_IDR, (amf_int64)1);
        enc_->SetProperty(AMF_VIDEO_ENCODER_HEVC_HEADER_INSERTION_MODE,
                          (amf_int64)AMF_VIDEO_ENCODER_HEVC_HEADER_INSERTION_MODE_IDR_ALIGNED);
        enc_->SetProperty(AMF_VIDEO_ENCODER_HEVC_OUTPUT_COLOR_PROFILE, (amf_int64)AMF_VIDEO_CONVERTER_COLOR_PROFILE_709);
        enc_->SetProperty(AMF_VIDEO_ENCODER_HEVC_OUTPUT_TRANSFER_CHARACTERISTIC, (amf_int64)AMF_COLOR_TRANSFER_CHARACTERISTIC_BT709);
        enc_->SetProperty(AMF_VIDEO_ENCODER_HEVC_OUTPUT_COLOR_PRIMARIES, (amf_int64)AMF_COLOR_PRIMARIES_BT709);
    } else {
        CHECK_AMF(factory_->CreateComponent(context_, AMFVideoEncoderVCE_AVC, &enc_), "create H.264 encoder");
        enc_->SetProperty(AMF_VIDEO_ENCODER_USAGE, (amf_int64)AMF_VIDEO_ENCODER_USAGE_TRANSCODING);
        enc_->SetProperty(AMF_VIDEO_ENCODER_PROFILE, (amf_int64)AMF_VIDEO_ENCODER_PROFILE_HIGH);
        enc_->SetProperty(AMF_VIDEO_ENCODER_QUALITY_PRESET, (amf_int64)AMF_VIDEO_ENCODER_QUALITY_PRESET_BALANCED);
        enc_->SetProperty(AMF_VIDEO_ENCODER_FRAMESIZE, ::AMFConstructSize(cfg.outWidth, cfg.outHeight));
        enc_->SetProperty(AMF_VIDEO_ENCODER_FRAMERATE, ::AMFConstructRate(cfg.fps, 1));
        enc_->SetProperty(AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD, (amf_int64)AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_PEAK_CONSTRAINED_VBR);
        enc_->SetProperty(AMF_VIDEO_ENCODER_TARGET_BITRATE, cfg.bitrate());
        enc_->SetProperty(AMF_VIDEO_ENCODER_PEAK_BITRATE, cfg.peakBitrate());
        enc_->SetProperty(AMF_VIDEO_ENCODER_IDR_PERIOD, gop);
        enc_->SetProperty(AMF_VIDEO_ENCODER_HEADER_INSERTION_SPACING, gop);
        enc_->SetProperty(AMF_VIDEO_ENCODER_B_PIC_PATTERN, (amf_int64)0);
        enc_->SetProperty(AMF_VIDEO_ENCODER_OUTPUT_COLOR_PROFILE, (amf_int64)AMF_VIDEO_CONVERTER_COLOR_PROFILE_709);
        enc_->SetProperty(AMF_VIDEO_ENCODER_OUTPUT_TRANSFER_CHARACTERISTIC, (amf_int64)AMF_COLOR_TRANSFER_CHARACTERISTIC_BT709);
        enc_->SetProperty(AMF_VIDEO_ENCODER_OUTPUT_COLOR_PRIMARIES, (amf_int64)AMF_COLOR_PRIMARIES_BT709);
    }
    CHECK_AMF(enc_->Init(amf::AMF_SURFACE_NV12, cfg.outWidth, cfg.outHeight), "encoder Init");
    return true;
}

bool AmfEncoder::initConverter(UINT w, UINT h) {
    if (conv_) { conv_->Terminate(); conv_ = nullptr; }
    CHECK_AMF(factory_->CreateComponent(context_, AMFVideoConverter, &conv_), "create converter");
    conv_->SetProperty(AMF_VIDEO_CONVERTER_MEMORY_TYPE, amf::AMF_MEMORY_DX11);
    conv_->SetProperty(AMF_VIDEO_CONVERTER_OUTPUT_FORMAT, amf::AMF_SURFACE_NV12);
    conv_->SetProperty(AMF_VIDEO_CONVERTER_OUTPUT_SIZE, ::AMFConstructSize(cfg_.outWidth, cfg_.outHeight));
    conv_->SetProperty(AMF_VIDEO_CONVERTER_COLOR_PROFILE, (amf_int64)AMF_VIDEO_CONVERTER_COLOR_PROFILE_709);
    CHECK_AMF(conv_->Init(amf::AMF_SURFACE_BGRA, (amf_int32)w, (amf_int32)h), "converter Init");
    convW_ = w; convH_ = h;
    return true;
}

bool AmfEncoder::encode(ID3D11Texture2D* tex, UINT w, UINT h, int64_t frameIndex, const PacketSink& sink) {
    if (w != convW_ || h != convH_) {   // the desktop mode changed
        printf("[info] capture size changed to %ux%u, scaling to %dx%d\n", w, h, cfg_.outWidth, cfg_.outHeight);
        if (!initConverter(w, h)) return false;
    }

    amf::AMFSurfacePtr in;
    if (context_->CreateSurfaceFromDX11Native(tex, &in, nullptr) != AMF_OK) return false;
    in->SetPts(frameIndex * frameDur_);
    in->SetDuration(frameDur_);

    if (conv_->SubmitInput(in) != AMF_OK) return false;
    amf::AMFDataPtr convOut;
    for (int i = 0; i < 50 && !convOut; ++i) {
        if (conv_->QueryOutput(&convOut) != AMF_OK || !convOut) { convOut = nullptr; Sleep(0); }
    }
    if (!convOut) return false;
    convOut->SetPts(frameIndex * frameDur_);
    convOut->SetDuration(frameDur_);

    for (int tries = 0;; ++tries) {
        AMF_RESULT r = enc_->SubmitInput(convOut);
        if (r == AMF_INPUT_FULL && tries < 100) { drain(sink); Sleep(1); continue; }
        if (r != AMF_OK) return false;
        break;
    }
    drain(sink);
    return true;
}

bool AmfEncoder::drain(const PacketSink& sink) {
    for (;;) {
        amf::AMFDataPtr data;
        AMF_RESULT r = enc_->QueryOutput(&data);
        if (r == AMF_EOF) return false;
        if (r != AMF_OK || !data) return true;
        amf::AMFBufferPtr buf(data);
        if (!buf) continue;

        amf_int64 type = -1;
        bool idr;
        if (cfg_.codec == Config::HEVC) {
            buf->GetProperty(AMF_VIDEO_ENCODER_HEVC_OUTPUT_DATA_TYPE, &type);
            idr = type == AMF_VIDEO_ENCODER_HEVC_OUTPUT_DATA_TYPE_IDR;
        } else {
            buf->GetProperty(AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE, &type);
            idr = type == AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE_IDR;
        }

        Packet p;
        const auto* bytes = static_cast<const uint8_t*>(buf->GetNative());
        p.data  = std::make_shared<const std::vector<uint8_t>>(bytes, bytes + buf->GetSize());
        p.frame = (buf->GetPts() + frameDur_ / 2) / frameDur_;
        p.idr   = idr;
        sink(std::move(p));
    }
}

void AmfEncoder::flush(const PacketSink& sink) {
    if (!enc_) return;
    enc_->Drain();
    for (int i = 0; i < 2000 && drain(sink); ++i) Sleep(1);
}

void AmfEncoder::shutdown() {
    if (enc_)     { enc_->Terminate();     enc_ = nullptr; }
    if (conv_)    { conv_->Terminate();    conv_ = nullptr; }
    if (context_) { context_->Terminate(); context_ = nullptr; }
}

}

std::unique_ptr<Encoder> makeAmfEncoder() { return std::make_unique<AmfEncoder>(); }

std::unique_ptr<Encoder> createEncoder(ID3D11Device* device, UINT inW, UINT inH, const Config& cfg) {
    UINT vendor = 0;
    IDXGIDevice* dxgi = nullptr;
    if (SUCCEEDED(device->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxgi))) {
        IDXGIAdapter* ad = nullptr;
        DXGI_ADAPTER_DESC d{};
        if (SUCCEEDED(dxgi->GetAdapter(&ad))) { ad->GetDesc(&d); vendor = d.VendorId; ad->Release(); }
        dxgi->Release();
    }
    std::unique_ptr<Encoder> (*order[2])() = { makeAmfEncoder, makeNvEncoder };
    if (vendor == 0x10DE) std::swap(order[0], order[1]);
    for (auto make : order) {
        auto e = make();
        if (e->init(device, inW, inH, cfg)) {
            printf("[info] encoder: %s (GPU vendor 0x%04X)\n", e->name(), vendor);
            return e;
        }
        e->shutdown();
        fprintf(stderr, "[warn] %s didn't start\n", e->name());
    }
    return nullptr;
}
