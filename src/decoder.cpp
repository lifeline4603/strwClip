#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "decoder.h"

#include <dxgi.h>

#include <cstdio>
#include <cstring>

#include "core/Factory.h"
#include "components/Component.h"
#include "components/VideoDecoderUVD.h"
#include "components/VideoConverter.h"
#include "components/ColorSpace.h"

namespace {

class AmfDecoder : public VideoDecoder {
public:
    ~AmfDecoder() override { shutdown(); }
    bool init(ID3D11Device* device, bool h264, int width, int height, int outW, int outH) override;
    ID3D11Texture2D* decode(const std::vector<uint8_t>& au, bool show) override;
    void reset() override {
        if (dec_ && pts_) dec_->Flush();
        pts_ = 0; submitted_ = received_ = 0; last_ = nullptr;
    }
    const char* name() const override { return "AMD AMF"; }

private:
    void shutdown();
    ID3D11Texture2D* convert(amf::AMFSurfacePtr s);

    amf::AMFFactory*     factory_ = nullptr;
    amf::AMFContextPtr   context_;
    amf::AMFComponentPtr dec_, conv_;
    ID3D11Device*        device_ = nullptr;
    ID3D11DeviceContext* ctx_ = nullptr;
    ID3D11Texture2D*     out_ = nullptr;
    int w_ = 0, h_ = 0, outW_ = 0, outH_ = 0;
    amf_pts pts_ = 0;
    int64_t submitted_ = 0, received_ = 0;
    amf::AMFSurfacePtr last_;
    bool take(bool wait);
};

#define FAIL(x, msg) do { AMF_RESULT _r = (x); if (_r != AMF_OK) { fprintf(stderr, "[error] %s (amf=%d)\n", msg, (int)_r); return false; } } while (0)

bool AmfDecoder::init(ID3D11Device* device, bool h264, int width, int height, int outW, int outH) {
    device_ = device;
    device_->GetImmediateContext(&ctx_);
    w_ = width; h_ = height; outW_ = outW; outH_ = outH;
    HMODULE dll = LoadLibraryW(AMF_DLL_NAME);
    if (!dll) return false;
    auto amfInit = (AMFInit_Fn)GetProcAddress(dll, AMF_INIT_FUNCTION_NAME);
    if (!amfInit) return false;
    FAIL(amfInit(AMF_FULL_VERSION, &factory_), "AMFInit");
    FAIL(factory_->CreateContext(&context_), "CreateContext");
    FAIL(context_->InitDX11(device), "InitDX11");
    FAIL(factory_->CreateComponent(context_, h264 ? AMFVideoDecoderUVD_H264_AVC : AMFVideoDecoderHW_H265_HEVC, &dec_), "create decoder");
    dec_->SetProperty(AMF_VIDEO_DECODER_REORDER_MODE, (amf_int64)AMF_VIDEO_DECODER_MODE_LOW_LATENCY);
    dec_->SetProperty(AMF_TIMESTAMP_MODE, (amf_int64)AMF_TS_DECODE);
    FAIL(dec_->Init(amf::AMF_SURFACE_NV12, width, height), "decoder Init");
    FAIL(factory_->CreateComponent(context_, AMFVideoConverter, &conv_), "create converter");
    conv_->SetProperty(AMF_VIDEO_CONVERTER_MEMORY_TYPE, amf::AMF_MEMORY_DX11);
    conv_->SetProperty(AMF_VIDEO_CONVERTER_OUTPUT_FORMAT, amf::AMF_SURFACE_BGRA);
    conv_->SetProperty(AMF_VIDEO_CONVERTER_OUTPUT_SIZE, ::AMFConstructSize(outW, outH));
    conv_->SetProperty(AMF_VIDEO_CONVERTER_COLOR_PROFILE, (amf_int64)AMF_VIDEO_CONVERTER_COLOR_PROFILE_709);
    FAIL(conv_->Init(amf::AMF_SURFACE_NV12, width, height), "converter Init");

    D3D11_TEXTURE2D_DESC d{};
    d.Width = (UINT)outW; d.Height = (UINT)outH; d.MipLevels = 1; d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM; d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    if (FAILED(device->CreateTexture2D(&d, nullptr, &out_))) return false;
    return true;
}

ID3D11Texture2D* AmfDecoder::convert(amf::AMFSurfacePtr s) {
    if (conv_->SubmitInput(s) != AMF_OK) return nullptr;
    amf::AMFDataPtr o;
    for (int i = 0; i < 100 && !o; ++i) if (conv_->QueryOutput(&o) != AMF_OK || !o) { o = nullptr; Sleep(0); }
    amf::AMFSurfacePtr os(o);
    if (!os) return nullptr;
    auto* tex = static_cast<ID3D11Texture2D*>(os->GetPlaneAt(0)->GetNative());
    if (!tex) return nullptr;
    D3D11_TEXTURE2D_DESC d;
    tex->GetDesc(&d);
    D3D11_BOX box{ 0, 0, 0, (UINT)outW_, (UINT)outH_, 1 };
    ctx_->CopySubresourceRegion(out_, 0, 0, 0, 0, tex, 0, &box);
    return out_;
}

bool AmfDecoder::take(bool wait) {
    for (int i = 0; i < (wait ? 400 : 1); ++i) {
        amf::AMFDataPtr o;
        AMF_RESULT r = dec_->QueryOutput(&o);
        if (r == AMF_OK && o) {
            amf::AMFSurfacePtr s(o);
            ++received_;
            if (s) last_ = s;
            return true;
        }
        if (r != AMF_OK && r != AMF_REPEAT) return false;
        if (wait) { if (i < 20) Sleep(0); else Sleep(1); }
    }
    return false;
}

ID3D11Texture2D* AmfDecoder::decode(const std::vector<uint8_t>& au, bool show) {
    amf::AMFBufferPtr buf;
    if (context_->AllocBuffer(amf::AMF_MEMORY_HOST, au.size(), &buf) != AMF_OK) return nullptr;
    memcpy(buf->GetNative(), au.data(), au.size());
    buf->SetPts(pts_);
    pts_ += 10000;
    for (int tries = 0;; ++tries) {
        AMF_RESULT r = dec_->SubmitInput(buf);
        if (r == AMF_OK || r == AMF_REPEAT) break;   // REPEAT: the data was taken
        if ((r == AMF_INPUT_FULL || r == AMF_DECODER_NO_FREE_SURFACES) && tries < 200) { take(true); continue; }
        return nullptr;
    }
    ++submitted_;
    while (take(false)) {}
    if (!show) return nullptr;
    while (received_ < submitted_) if (!take(true)) break;
    if (received_ < submitted_ || !last_) return nullptr;
    ID3D11Texture2D* t = convert(last_);
    last_ = nullptr;
    return t;
}

void AmfDecoder::shutdown() {
    if (dec_)  { dec_->Terminate();  dec_ = nullptr; }
    if (conv_) { conv_->Terminate(); conv_ = nullptr; }
    if (context_) { context_->Terminate(); context_ = nullptr; }
    if (out_) { out_->Release(); out_ = nullptr; }
    if (ctx_) { ctx_->Release(); ctx_ = nullptr; }
}

}

static bool isAmd(ID3D11Device* device) {
    IDXGIDevice* d = nullptr;
    IDXGIAdapter* a = nullptr;
    DXGI_ADAPTER_DESC desc{};
    if (SUCCEEDED(device->QueryInterface(__uuidof(IDXGIDevice), (void**)&d))) {
        if (SUCCEEDED(d->GetAdapter(&a))) { a->GetDesc(&desc); a->Release(); }
        d->Release();
    }
    return desc.VendorId == 0x1002;
}

std::unique_ptr<VideoDecoder> createDecoder(ID3D11Device* device, bool h264, int width, int height, int outW, int outH) {
    if (isAmd(device)) {
        auto amf = std::make_unique<AmfDecoder>();
        if (amf->init(device, h264, width, height, outW, outH)) return amf;
    }
    auto d = makeD3D11Decoder();
    if (d->init(device, h264, width, height, outW, outH)) return d;
    return nullptr;
}
