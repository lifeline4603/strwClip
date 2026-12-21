#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "encoder.h"

#include <d3d11.h>
#include <wrl/client.h>
#include <cstdio>
#include <deque>
#include <vector>

#include "ffnvcodec/nvEncodeAPI.h"

using Microsoft::WRL::ComPtr;

namespace {

#define CHECK_NV(x, msg) do { NVENCSTATUS _s = (x); if (_s != NV_ENC_SUCCESS) { fprintf(stderr, "[error] NVENC %s (status %d)\n", msg, (int)_s); return false; } } while (0)
#define CHECK_HR(x, msg) do { HRESULT _h = (x); if (FAILED(_h)) { fprintf(stderr, "[error] %s 0x%08lX\n", msg, (unsigned long)_h); return false; } } while (0)

typedef NVENCSTATUS(NVENCAPI* CreateInstanceFn)(NV_ENCODE_API_FUNCTION_LIST*);
typedef NVENCSTATUS(NVENCAPI* MaxVersionFn)(uint32_t*);

class NvEncoder : public Encoder {
public:
    ~NvEncoder() override { shutdown(); }
    bool init(ID3D11Device* device, UINT inW, UINT inH, const Config& cfg) override;
    bool encode(ID3D11Texture2D* tex, UINT w, UINT h, int64_t frameIndex, const PacketSink& sink) override;
    void flush(const PacketSink& sink) override;
    void shutdown() override;
    const char* name() const override { return "NVIDIA NVENC"; }

private:
    static constexpr int kSlots = 4;
    struct Slot {
        ComPtr<ID3D11Texture2D> nv12;
        ComPtr<ID3D11VideoProcessorOutputView> outView;
        NV_ENC_REGISTERED_PTR reg = nullptr;
        NV_ENC_INPUT_PTR mapped = nullptr;
        NV_ENC_OUTPUT_PTR bitstream = nullptr;
    };
    struct InView { ComPtr<ID3D11Texture2D> tex; ComPtr<ID3D11VideoProcessorInputView> view; };

    bool initProcessor(UINT w, UINT h);
    ID3D11VideoProcessorInputView* inputView(ID3D11Texture2D* tex);
    bool collect(int slot, const PacketSink& sink);

    Config cfg_;
    HMODULE dll_ = nullptr;
    NV_ENCODE_API_FUNCTION_LIST nv_{};
    void* enc_ = nullptr;
    ComPtr<ID3D11Device> dev_;
    ComPtr<ID3D11DeviceContext> ctx_;
    ComPtr<ID3D11VideoDevice> vdev_;
    ComPtr<ID3D11VideoContext> vctx_;
    ComPtr<ID3D11VideoProcessorEnumerator> vpEnum_;
    ComPtr<ID3D11VideoProcessor> vp_;
    std::vector<InView> inViews_;
    Slot slots_[kSlots];
    std::deque<int> pending_;
    int next_ = 0;
    UINT inW_ = 0, inH_ = 0;
};

bool NvEncoder::init(ID3D11Device* device, UINT inW, UINT inH, const Config& cfg) {
    cfg_ = cfg;
    dev_ = device;
    dev_->GetImmediateContext(&ctx_);

    dll_ = LoadLibraryExW(L"nvEncodeAPI64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll_) { fprintf(stderr, "[info] nvEncodeAPI64.dll not found (no NVIDIA driver)\n"); return false; }
    auto maxVersion = (MaxVersionFn)GetProcAddress(dll_, "NvEncodeAPIGetMaxSupportedVersion");
    auto createInstance = (CreateInstanceFn)GetProcAddress(dll_, "NvEncodeAPICreateInstance");
    if (!maxVersion || !createInstance) { fprintf(stderr, "[error] nvEncodeAPI64.dll is missing exports\n"); return false; }
    uint32_t v = 0;
    CHECK_NV(maxVersion(&v), "version query");
    if (v < ((NVENCAPI_MAJOR_VERSION << 4) | NVENCAPI_MINOR_VERSION)) {
        fprintf(stderr, "[error] NVIDIA driver too old for NVENC API %d.%d (has %u.%u): update the driver\n",
                NVENCAPI_MAJOR_VERSION, NVENCAPI_MINOR_VERSION, v >> 4, v & 15);
        return false;
    }
    nv_.version = NV_ENCODE_API_FUNCTION_LIST_VER;
    CHECK_NV(createInstance(&nv_), "create instance");

    NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS open{};
    open.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
    open.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX;
    open.device = device;
    open.apiVersion = NVENCAPI_VERSION;
    CHECK_NV(nv_.nvEncOpenEncodeSessionEx(&open, &enc_), "open session (GPU without NVENC, or too many sessions?)");

    const bool hevc = cfg.codec == Config::HEVC;
    const GUID codec = hevc ? NV_ENC_CODEC_HEVC_GUID : NV_ENC_CODEC_H264_GUID;
    const GUID preset = NV_ENC_PRESET_P4_GUID;
    const NV_ENC_TUNING_INFO tuning = NV_ENC_TUNING_INFO_HIGH_QUALITY;

    NV_ENC_PRESET_CONFIG pc{};
    pc.version = NV_ENC_PRESET_CONFIG_VER;
    pc.presetCfg.version = NV_ENC_CONFIG_VER;
    CHECK_NV(nv_.nvEncGetEncodePresetConfigEx(enc_, codec, preset, tuning, &pc), hevc ? "preset (GPU without HEVC?)" : "preset");
    NV_ENC_CONFIG ec = pc.presetCfg;
    ec.version = NV_ENC_CONFIG_VER;

    const uint32_t gop = (uint32_t)(cfg.fps * cfg.gopSeconds);
    ec.profileGUID = hevc ? NV_ENC_HEVC_PROFILE_MAIN_GUID : NV_ENC_H264_PROFILE_HIGH_GUID;
    ec.gopLength = gop;
    ec.frameIntervalP = 1;
    ec.rcParams.rateControlMode = NV_ENC_PARAMS_RC_VBR;
    ec.rcParams.averageBitRate = (uint32_t)cfg.bitrate();
    ec.rcParams.maxBitRate = (uint32_t)cfg.peakBitrate();
    ec.rcParams.enableLookahead = 0;

    auto setVui = [](NV_ENC_CONFIG_H264_VUI_PARAMETERS& vui) {
        vui.videoSignalTypePresentFlag = 1;
        vui.videoFormat = 5;
        vui.videoFullRangeFlag = 0;
        vui.colourDescriptionPresentFlag = 1;
        vui.colourPrimaries = 1;
        vui.transferCharacteristics = 1;
        vui.colourMatrix = 1;
    };
    if (hevc) {
        auto& h = ec.encodeCodecConfig.hevcConfig;
        h.idrPeriod = gop;
        h.repeatSPSPPS = 1;
        h.chromaFormatIDC = 1;
        h.pixelBitDepthMinus8 = 0;
        setVui(h.hevcVUIParameters);
    } else {
        auto& h = ec.encodeCodecConfig.h264Config;
        h.idrPeriod = gop;
        h.repeatSPSPPS = 1;
        h.chromaFormatIDC = 1;
        setVui(h.h264VUIParameters);
    }

    NV_ENC_INITIALIZE_PARAMS ip{};
    ip.version = NV_ENC_INITIALIZE_PARAMS_VER;
    ip.encodeGUID = codec;
    ip.presetGUID = preset;
    ip.tuningInfo = tuning;
    ip.encodeWidth = ip.darWidth = ip.maxEncodeWidth = (uint32_t)cfg.outWidth;
    ip.encodeHeight = ip.darHeight = ip.maxEncodeHeight = (uint32_t)cfg.outHeight;
    ip.frameRateNum = (uint32_t)cfg.fps;
    ip.frameRateDen = 1;
    ip.enablePTD = 1;
    ip.encodeConfig = &ec;
    CHECK_NV(nv_.nvEncInitializeEncoder(enc_, &ip), "initialize encoder");

    CHECK_HR(dev_.As(&vdev_), "ID3D11VideoDevice");
    CHECK_HR(ctx_.As(&vctx_), "ID3D11VideoContext");
    if (!initProcessor(inW, inH)) return false;

    for (Slot& s : slots_) {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = (UINT)cfg.outWidth;
        d.Height = (UINT)cfg.outHeight;
        d.MipLevels = 1;
        d.ArraySize = 1;
        d.Format = DXGI_FORMAT_NV12;
        d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_RENDER_TARGET;
        CHECK_HR(dev_->CreateTexture2D(&d, nullptr, &s.nv12), "NV12 texture");

        NV_ENC_REGISTER_RESOURCE r{};
        r.version = NV_ENC_REGISTER_RESOURCE_VER;
        r.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX;
        r.width = d.Width;
        r.height = d.Height;
        r.resourceToRegister = s.nv12.Get();
        r.bufferFormat = NV_ENC_BUFFER_FORMAT_NV12;
        r.bufferUsage = NV_ENC_INPUT_IMAGE;
        CHECK_NV(nv_.nvEncRegisterResource(enc_, &r), "register surface");
        s.reg = r.registeredResource;

        NV_ENC_CREATE_BITSTREAM_BUFFER b{};
        b.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
        CHECK_NV(nv_.nvEncCreateBitstreamBuffer(enc_, &b), "bitstream buffer");
        s.bitstream = b.bitstreamBuffer;
    }
    return true;
}

bool NvEncoder::initProcessor(UINT w, UINT h) {
    for (Slot& s : slots_) s.outView.Reset();
    inViews_.clear();
    vp_.Reset();
    vpEnum_.Reset();

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{};
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputWidth = w;
    cd.InputHeight = h;
    cd.OutputWidth = (UINT)cfg_.outWidth;
    cd.OutputHeight = (UINT)cfg_.outHeight;
    cd.InputFrameRate = { (UINT)cfg_.fps, 1 };
    cd.OutputFrameRate = { (UINT)cfg_.fps, 1 };
    cd.Usage = D3D11_VIDEO_USAGE_OPTIMAL_QUALITY;
    CHECK_HR(vdev_->CreateVideoProcessorEnumerator(&cd, &vpEnum_), "video processor enumerator");
    CHECK_HR(vdev_->CreateVideoProcessor(vpEnum_.Get(), 0, &vp_), "video processor");

    D3D11_VIDEO_PROCESSOR_COLOR_SPACE in{}, out{};
    in.RGB_Range = 0;
    out.YCbCr_Matrix = 1;
    out.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    vctx_->VideoProcessorSetStreamColorSpace(vp_.Get(), 0, &in);
    vctx_->VideoProcessorSetOutputColorSpace(vp_.Get(), &out);
    vctx_->VideoProcessorSetStreamFrameFormat(vp_.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    vctx_->VideoProcessorSetStreamAutoProcessingMode(vp_.Get(), 0, FALSE);
    RECT src{ 0, 0, (LONG)w, (LONG)h }, dst{ 0, 0, cfg_.outWidth, cfg_.outHeight };
    vctx_->VideoProcessorSetStreamSourceRect(vp_.Get(), 0, TRUE, &src);
    vctx_->VideoProcessorSetStreamDestRect(vp_.Get(), 0, TRUE, &dst);
    vctx_->VideoProcessorSetOutputTargetRect(vp_.Get(), TRUE, &dst);

    for (Slot& s : slots_) {
        if (!s.nv12) continue;
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC od{};
        od.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        CHECK_HR(vdev_->CreateVideoProcessorOutputView(s.nv12.Get(), vpEnum_.Get(), &od, &s.outView), "output view");
    }
    inW_ = w;
    inH_ = h;
    return true;
}

ID3D11VideoProcessorInputView* NvEncoder::inputView(ID3D11Texture2D* tex) {
    for (auto& v : inViews_)
        if (v.tex.Get() == tex) return v.view.Get();
    if (inViews_.size() >= 8) inViews_.erase(inViews_.begin());
    InView v;
    v.tex = tex;
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC d{};
    d.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    if (FAILED(vdev_->CreateVideoProcessorInputView(tex, vpEnum_.Get(), &d, &v.view))) {
        fprintf(stderr, "[error] video processor input view\n");
        return nullptr;
    }
    inViews_.push_back(v);
    return inViews_.back().view.Get();
}

bool NvEncoder::encode(ID3D11Texture2D* tex, UINT w, UINT h, int64_t frameIndex, const PacketSink& sink) {
    if (w != inW_ || h != inH_) {   // the desktop mode changed
        printf("[info] capture size changed to %ux%u, scaling to %dx%d\n", w, h, cfg_.outWidth, cfg_.outHeight);
        if (!initProcessor(w, h)) return false;
    }
    const int si = next_;
    Slot& s = slots_[si];
    if (s.mapped) {
        while (!pending_.empty()) {
            int o = pending_.front();
            collect(o, sink);
            if (o == si) break;
        }
    }
    if (!s.outView) {
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC od{};
        od.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        if (FAILED(vdev_->CreateVideoProcessorOutputView(s.nv12.Get(), vpEnum_.Get(), &od, &s.outView))) return false;
    }
    ID3D11VideoProcessorInputView* iv = inputView(tex);
    if (!iv) return false;

    D3D11_VIDEO_PROCESSOR_STREAM st{};
    st.Enable = TRUE;
    st.pInputSurface = iv;
    if (FAILED(vctx_->VideoProcessorBlt(vp_.Get(), s.outView.Get(), 0, 1, &st))) return false;

    NV_ENC_MAP_INPUT_RESOURCE m{};
    m.version = NV_ENC_MAP_INPUT_RESOURCE_VER;
    m.registeredResource = s.reg;
    if (nv_.nvEncMapInputResource(enc_, &m) != NV_ENC_SUCCESS) return false;
    s.mapped = m.mappedResource;

    NV_ENC_PIC_PARAMS p{};
    p.version = NV_ENC_PIC_PARAMS_VER;
    p.inputWidth = (uint32_t)cfg_.outWidth;
    p.inputHeight = (uint32_t)cfg_.outHeight;
    p.inputPitch = p.inputWidth;
    p.inputBuffer = s.mapped;
    p.outputBitstream = s.bitstream;
    p.bufferFmt = m.mappedBufferFmt;
    p.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
    p.inputTimeStamp = (uint64_t)frameIndex;
    p.inputDuration = 1;
    p.frameIdx = (uint32_t)frameIndex;
    NVENCSTATUS r = nv_.nvEncEncodePicture(enc_, &p);
    if (r != NV_ENC_SUCCESS && r != NV_ENC_ERR_NEED_MORE_INPUT) {
        nv_.nvEncUnmapInputResource(enc_, s.mapped);
        s.mapped = nullptr;
        return false;
    }
    pending_.push_back(si);
    next_ = (next_ + 1) % kSlots;
    // one frame of delay, so locking rarely waits
    if (r == NV_ENC_SUCCESS)
        while (pending_.size() > 1) collect(pending_.front(), sink);
    return true;
}

bool NvEncoder::collect(int si, const PacketSink& sink) {
    Slot& s = slots_[si];
    if (!pending_.empty() && pending_.front() == si) pending_.pop_front();
    NV_ENC_LOCK_BITSTREAM lb{};
    lb.version = NV_ENC_LOCK_BITSTREAM_VER;
    lb.outputBitstream = s.bitstream;
    bool ok = nv_.nvEncLockBitstream(enc_, &lb) == NV_ENC_SUCCESS;
    if (ok) {
        Packet pk;
        const auto* bytes = static_cast<const uint8_t*>(lb.bitstreamBufferPtr);
        pk.data = std::make_shared<const std::vector<uint8_t>>(bytes, bytes + lb.bitstreamSizeInBytes);
        pk.frame = (int64_t)lb.outputTimeStamp;
        pk.idr = lb.pictureType == NV_ENC_PIC_TYPE_IDR;
        nv_.nvEncUnlockBitstream(enc_, s.bitstream);
        if (sink && !pk.data->empty()) sink(std::move(pk));
    }
    if (s.mapped) { nv_.nvEncUnmapInputResource(enc_, s.mapped); s.mapped = nullptr; }
    return ok;
}

void NvEncoder::flush(const PacketSink& sink) {
    if (!enc_) return;
    NV_ENC_PIC_PARAMS p{};
    p.version = NV_ENC_PIC_PARAMS_VER;
    p.encodePicFlags = NV_ENC_PIC_FLAG_EOS;
    nv_.nvEncEncodePicture(enc_, &p);
    while (!pending_.empty()) collect(pending_.front(), sink);
}

void NvEncoder::shutdown() {
    if (enc_) {
        while (!pending_.empty()) collect(pending_.front(), nullptr);
        for (Slot& s : slots_) {
            if (s.mapped) nv_.nvEncUnmapInputResource(enc_, s.mapped);
            if (s.reg) nv_.nvEncUnregisterResource(enc_, s.reg);
            if (s.bitstream) nv_.nvEncDestroyBitstreamBuffer(enc_, s.bitstream);
            s = Slot{};
        }
        nv_.nvEncDestroyEncoder(enc_);
        enc_ = nullptr;
    }
    for (Slot& s : slots_) s = Slot{};
    pending_.clear();
    inViews_.clear();
    vp_.Reset();
    vpEnum_.Reset();
    vctx_.Reset();
    vdev_.Reset();
    ctx_.Reset();
    dev_.Reset();
    if (dll_) { FreeLibrary(dll_); dll_ = nullptr; }
}

}

std::unique_ptr<Encoder> makeNvEncoder() { return std::make_unique<NvEncoder>(); }
