#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>

#include "decoder.h"

#include <d3d11.h>
#include <d3d9.h>
#include <dxgi.h>
#include <dxva.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>

using Microsoft::WRL::ComPtr;

namespace {
const GUID kH264 = { 0x1b81be68, 0xa0c7, 0x11d3, { 0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5 } };
const GUID kHevc = { 0x5b11d51b, 0x2f4c, 0x4452, { 0xbc, 0xc3, 0x09, 0xf2, 0xa1, 0x16, 0x0c, 0xc0 } };

class Bits {
public:
    Bits(const uint8_t* p, size_t n) {
        d_.reserve(n);
        for (size_t i = 0, zeros = 0; i < n; ++i) {
            if (zeros >= 2 && p[i] == 3) { zeros = 0; continue; }
            zeros = p[i] ? 0 : zeros + 1;
            d_.push_back(p[i]);
        }
    }
    uint32_t u(int n) {
        uint32_t v = 0;
        while (n-- > 0) {
            if (pos_ >= d_.size() * 8) { bad_ = true; return 0; }
            v = v << 1 | (d_[pos_ >> 3] >> (7 - (pos_ & 7)) & 1);
            ++pos_;
        }
        return v;
    }
    bool f() { return u(1) != 0; }
    void skip(size_t n) { pos_ += n; if (pos_ > d_.size() * 8) bad_ = true; }
    uint32_t ue() {
        int z = 0;
        while (!u(1)) if (bad_ || ++z > 31) { bad_ = true; return 0; }
        return (uint32_t)((1ull << z) - 1 + u(z));
    }
    int32_t se() { const uint32_t k = ue(); return k & 1 ? (int32_t)((k + 1) / 2) : -(int32_t)(k / 2); }
    size_t pos() const { return pos_; }
    bool bad() const { return bad_; }
private:
    std::vector<uint8_t> d_;
    size_t pos_ = 0;
    bool bad_ = false;
};

int ceilLog2(uint32_t v) { int n = 0; while ((1u << n) < v) ++n; return n; }

struct Nal { const uint8_t* p; size_t n; };

std::vector<Nal> split(const std::vector<uint8_t>& d) {
    std::vector<Nal> out;
    const size_t n = d.size();
    size_t start = SIZE_MAX;
    auto add = [&](size_t end) {
        if (start == SIZE_MAX) return;
        while (end > start && d[end - 1] == 0) --end;
        if (end > start + 2) out.push_back({ &d[start], end - start });
    };
    for (size_t i = 0; i + 3 <= n;) {
        if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) { add(i); i += 3; start = i; }
        else ++i;
    }
    add(n);
    return out;
}

struct Pic {
    int surf = -1, poc = 0;
    bool lt = false;
    int frameNum = 0, longIdx = 0;
    int field[2] = {};
};

struct H264Sps {
    int profile = 0, level = 0, log2FrameNum = 4, pocType = 0, log2PocLsb = 4, refs = 0, mbW = 0, mbH = 0;
    bool deltaZero = false, direct8 = false;
    int offNonRef = 0, offBottom = 0;
    std::vector<int> offRef;
};
struct H264Pps {
    int sps = 0, l0 = 0, l1 = 0, bipred = 0, qp = 0, qs = 0, cqp = 0, cqp2 = 0;
    bool cabac = false, picOrder = false, weighted = false, deblock = false, cintra = false, redundant = false, t8 = false;
};

struct Rps {
    int neg = 0, pos = 0;
    int delta[32] = {};
    bool used[32] = {};
    int count() const { return neg + pos; }
};
struct HevcSps {
    int w = 0, h = 0, cw = 0, ch = 0, log2Poc = 4, dpb = 1, minCb = 0, diffCb = 0, minTb = 0, diffTb = 0, depthInter = 0, depthIntra = 0;
    bool amp = false, sao = false, pcm = false, pcmFilterOff = false, ltPresent = false, tmvp = false, strong = false;
    int pcmY = 0, pcmC = 0, pcmMin = 0, pcmDiff = 0;
    std::vector<Rps> rps;
    std::vector<int> ltPoc;
    std::vector<bool> ltUsed;
};
struct HevcPps {
    int sps = 0, extra = 0, l0 = 0, l1 = 0, qp = 0, cuQpDepth = 0, cb = 0, cr = 0, cols = 1, rows = 1, beta = 0, tc = 0, merge = 0;
    bool depSlices = false, outputFlag = false, signHide = false, cabacInit = false, cintra = false, tskip = false, cuQp = false,
         sliceChroma = false, weighted = false, bipred = false, bypass = false, tiles = false, wpp = false, uniform = true,
         acrossTiles = true, acrossSlices = false, dbOverride = false, dbOff = false, lists = false, ext = false;
    int colW[20] = {}, rowH[22] = {};
};

bool parseRps(Bits& b, std::vector<Rps>& sets, size_t idx, bool inSlice, Rps& r, int& refDeltas) {
    refDeltas = 0;
    if (idx > 0 && b.f()) {
        const uint32_t back = inSlice ? b.ue() + 1 : 1;
        if (back > idx) return false;
        const Rps& ref = sets[idx - back];
        const bool neg = b.f();
        const int step = (int)b.ue() + 1, d = neg ? -step : step, n = ref.count();
        refDeltas = n;
        bool used[33] = {}, keep[33] = {};
        for (int j = 0; j <= n; ++j) {
            used[j] = b.f();
            keep[j] = used[j] || b.f();
        }
        std::vector<std::pair<int, bool>> v;
        for (int j = 0; j <= n; ++j) if (keep[j]) v.push_back({ (j < n ? ref.delta[j] : 0) + d, used[j] });
        std::vector<std::pair<int, bool>> a, c;
        for (auto& e : v) { if (e.first < 0) a.push_back(e); else if (e.first > 0) c.push_back(e); }
        std::sort(a.begin(), a.end(), [](auto& x, auto& y) { return x.first > y.first; });
        std::sort(c.begin(), c.end(), [](auto& x, auto& y) { return x.first < y.first; });
        if (a.size() + c.size() > 16) return false;
        r.neg = (int)a.size(); r.pos = (int)c.size();
        a.insert(a.end(), c.begin(), c.end());
        for (size_t i = 0; i < a.size(); ++i) { r.delta[i] = a[i].first; r.used[i] = a[i].second; }
        return !b.bad();
    }
    r.neg = (int)b.ue(); r.pos = (int)b.ue();
    if (b.bad() || r.neg < 0 || r.pos < 0 || r.neg > 16 || r.pos > 16 || r.count() > 16) return false;
    for (int i = 0, v = 0; i < r.neg; ++i) { v -= (int)b.ue() + 1; r.delta[i] = v; r.used[i] = b.f(); }
    for (int i = r.neg, v = 0; i < r.count(); ++i) { v += (int)b.ue() + 1; r.delta[i] = v; r.used[i] = b.f(); }
    return !b.bad();
}

class D3D11Decoder : public VideoDecoder {
public:
    bool init(ID3D11Device* device, bool h264, int width, int height, int outW, int outH) override;
    ID3D11Texture2D* decode(const std::vector<uint8_t>& au, bool show) override;
    void reset() override { dpb_.clear(); started_ = false; }
    const char* name() const override { return "D3D11"; }

private:
    bool sizeDecoder(int w, int h, int refs);
    bool makeProcessor();
    bool submit(const void* pp, UINT ppSize, const void* qm, UINT qmSize, const std::vector<Nal>& slices);
    bool put(D3D11_VIDEO_DECODER_BUFFER_TYPE type, const void* data, UINT size, D3D11_VIDEO_DECODER_BUFFER_DESC& d);
    int freeSurface() const;
    ID3D11Texture2D* convert(int surf);
    bool no(const char* what) { if (!warned_) fprintf(stderr, "[error] D3D11 decoder: %s\n", what); warned_ = true; return false; }

    bool sps264(const Nal& n);
    bool pps264(const Nal& n);
    bool pic264(const std::vector<Nal>& slices);
    bool spsHevc(const Nal& n);
    bool ppsHevc(const Nal& n);
    bool picHevc(const std::vector<Nal>& slices);

    ComPtr<ID3D11Device> dev_;
    ComPtr<ID3D11DeviceContext> ctx_;
    ComPtr<ID3D11VideoDevice> vdev_;
    ComPtr<ID3D11VideoContext> vctx_;
    ComPtr<ID3D11VideoDecoder> dec_;
    ComPtr<ID3D11Texture2D> surfaces_, out_;
    std::vector<ComPtr<ID3D11VideoDecoderOutputView>> views_;
    std::vector<ComPtr<ID3D11VideoProcessorInputView>> inViews_;
    ComPtr<ID3D11VideoProcessorEnumerator> vpEnum_;
    ComPtr<ID3D11VideoProcessor> vp_;
    ComPtr<ID3D11VideoProcessorOutputView> outView_;
    bool h264_ = false, started_ = false, warned_ = false;
    int w_ = 0, h_ = 0, outW_ = 0, outH_ = 0, codedW_ = 0, codedH_ = 0;
    UINT report_ = 0;
    int cur_ = -1;

    std::vector<Pic> dpb_;
    std::map<int, H264Sps> sps4_;
    std::map<int, H264Pps> pps4_;
    std::map<int, HevcSps> sps5_;
    std::map<int, HevcPps> pps5_;
    int prevMsb_ = 0, prevLsb_ = 0, prevFrameNum_ = 0, prevFrameOff_ = 0, prevTid0_ = 0;
    bool prevReset_ = false;
};

bool supported(ID3D11VideoDevice* v, const GUID& profile) {
    BOOL ok = FALSE;
    return SUCCEEDED(v->CheckVideoDecoderFormat(&profile, DXGI_FORMAT_NV12, &ok)) && ok;
}

bool D3D11Decoder::init(ID3D11Device* device, bool h264, int width, int height, int outW, int outH) {
    dev_ = device;
    dev_->GetImmediateContext(&ctx_);
    h264_ = h264; w_ = width; h_ = height; outW_ = outW; outH_ = outH;
    if (FAILED(dev_.As(&vdev_)) || FAILED(ctx_.As(&vctx_))) return no("no video device");
    ComPtr<ID3D10Multithread> mt;
    if (SUCCEEDED(ctx_.As(&mt))) mt->SetMultithreadProtected(TRUE);
    if (!supported(vdev_.Get(), h264 ? kH264 : kHevc)) return no(h264 ? "this GPU has no H.264 decoding" : "this GPU has no HEVC decoding");
    return makeProcessor();
}

bool D3D11Decoder::makeProcessor() {
    D3D11_TEXTURE2D_DESC d{};
    d.Width = (UINT)outW_; d.Height = (UINT)outH_; d.MipLevels = 1; d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM; d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    if (FAILED(dev_->CreateTexture2D(&d, nullptr, &out_))) return no("output texture");

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{};
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputWidth = (UINT)w_; cd.InputHeight = (UINT)h_;
    cd.OutputWidth = (UINT)outW_; cd.OutputHeight = (UINT)outH_;
    cd.InputFrameRate = cd.OutputFrameRate = { 60, 1 };
    cd.Usage = D3D11_VIDEO_USAGE_OPTIMAL_QUALITY;
    if (FAILED(vdev_->CreateVideoProcessorEnumerator(&cd, &vpEnum_)) || FAILED(vdev_->CreateVideoProcessor(vpEnum_.Get(), 0, &vp_)))
        return no("video processor");
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE in{}, out{};
    in.YCbCr_Matrix = 1;
    in.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    out.RGB_Range = 0;
    out.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
    vctx_->VideoProcessorSetStreamColorSpace(vp_.Get(), 0, &in);
    vctx_->VideoProcessorSetOutputColorSpace(vp_.Get(), &out);
    vctx_->VideoProcessorSetStreamFrameFormat(vp_.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    vctx_->VideoProcessorSetStreamAutoProcessingMode(vp_.Get(), 0, FALSE);
    RECT src{ 0, 0, w_, h_ }, dst{ 0, 0, outW_, outH_ };
    vctx_->VideoProcessorSetStreamSourceRect(vp_.Get(), 0, TRUE, &src);
    vctx_->VideoProcessorSetStreamDestRect(vp_.Get(), 0, TRUE, &dst);
    vctx_->VideoProcessorSetOutputTargetRect(vp_.Get(), TRUE, &dst);
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC od{};
    od.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    if (FAILED(vdev_->CreateVideoProcessorOutputView(out_.Get(), vpEnum_.Get(), &od, &outView_))) return no("output view");
    return true;
}

bool D3D11Decoder::sizeDecoder(int w, int h, int refs) {
    const UINT count = (UINT)std::min(16, std::max(1, refs)) + 3;
    if (dec_ && w == codedW_ && h == codedH_ && views_.size() >= count) return true;
    if (w < w_ || h < h_) return no("the stream is smaller than the clip says");
    dpb_.clear();
    views_.clear(); inViews_.clear(); surfaces_.Reset(); dec_.Reset();

    const GUID& profile = h264_ ? kH264 : kHevc;
    D3D11_VIDEO_DECODER_DESC dd{};
    dd.Guid = profile; dd.SampleWidth = (UINT)w; dd.SampleHeight = (UINT)h; dd.OutputFormat = DXGI_FORMAT_NV12;
    UINT n = 0;
    D3D11_VIDEO_DECODER_CONFIG cfg{};
    bool found = false;
    vdev_->GetVideoDecoderConfigCount(&dd, &n);
    for (UINT i = 0; i < n && !found; ++i) {
        D3D11_VIDEO_DECODER_CONFIG c{};
        if (FAILED(vdev_->GetVideoDecoderConfig(&dd, i, &c))) continue;
        if (c.ConfigBitstreamRaw == (h264_ ? 2u : 1u)) { cfg = c; found = true; }
    }
    if (!found) return no("this picture size isn't supported");

    const UINT align = h264_ ? 16 : 128;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = ((UINT)w + align - 1) & ~(align - 1);
    td.Height = ((UINT)h + align - 1) & ~(align - 1);
    td.MipLevels = 1; td.ArraySize = count; td.Format = DXGI_FORMAT_NV12; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_DECODER;
    if (FAILED(dev_->CreateTexture2D(&td, nullptr, &surfaces_))) return no("no memory for the pictures");
    if (FAILED(vdev_->CreateVideoDecoder(&dd, &cfg, &dec_))) return no("the decoder didn't start");
    for (UINT i = 0; i < count; ++i) {
        D3D11_VIDEO_DECODER_OUTPUT_VIEW_DESC vd{};
        vd.DecodeProfile = profile; vd.ViewDimension = D3D11_VDOV_DIMENSION_TEXTURE2D; vd.Texture2D.ArraySlice = i;
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC id{};
        id.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D; id.Texture2D.ArraySlice = i;
        ComPtr<ID3D11VideoDecoderOutputView> v;
        ComPtr<ID3D11VideoProcessorInputView> iv;
        if (FAILED(vdev_->CreateVideoDecoderOutputView(surfaces_.Get(), &vd, &v)) ||
            FAILED(vdev_->CreateVideoProcessorInputView(surfaces_.Get(), vpEnum_.Get(), &id, &iv))) { dec_.Reset(); return no("picture views"); }
        views_.push_back(v);
        inViews_.push_back(iv);
    }
    codedW_ = w; codedH_ = h;
    return true;
}

int D3D11Decoder::freeSurface() const {
    for (int i = 0; i < (int)views_.size(); ++i) {
        bool used = i == cur_;
        for (const Pic& p : dpb_) used = used || p.surf == i;
        if (!used) return i;
    }
    return -1;
}

ID3D11Texture2D* D3D11Decoder::convert(int surf) {
    D3D11_VIDEO_PROCESSOR_STREAM st{};
    st.Enable = TRUE;
    st.pInputSurface = inViews_[(size_t)surf].Get();
    return SUCCEEDED(vctx_->VideoProcessorBlt(vp_.Get(), outView_.Get(), 0, 1, &st)) ? out_.Get() : nullptr;
}

bool D3D11Decoder::put(D3D11_VIDEO_DECODER_BUFFER_TYPE type, const void* data, UINT size, D3D11_VIDEO_DECODER_BUFFER_DESC& d) {
    void* p = nullptr;
    UINT cap = 0;
    if (FAILED(vctx_->GetDecoderBuffer(dec_.Get(), type, &cap, &p))) return false;
    const bool fits = cap >= size;
    if (fits) memcpy(p, data, size);
    vctx_->ReleaseDecoderBuffer(dec_.Get(), type);
    d = {};
    d.BufferType = type;
    d.DataSize = size;
    return fits;
}

bool D3D11Decoder::submit(const void* pp, UINT ppSize, const void* qm, UINT qmSize, const std::vector<Nal>& slices) {
    std::vector<uint8_t> bits;
    std::vector<DXVA_Slice_H264_Short> ctl;
    static_assert(sizeof(DXVA_Slice_H264_Short) == 10 && sizeof(DXVA_Slice_HEVC_Short) == 10, "slice layout");
    for (const Nal& s : slices) {
        DXVA_Slice_H264_Short c{};
        c.BSNALunitDataLocation = (UINT)bits.size();
        c.SliceBytesInBuffer = (UINT)s.n + 3;
        ctl.push_back(c);
        const uint8_t sc[3] = { 0, 0, 1 };
        bits.insert(bits.end(), sc, sc + 3);
        bits.insert(bits.end(), s.p, s.p + s.n);
    }
    const size_t pad = (128 - bits.size() % 128) % 128;
    bits.resize(bits.size() + pad);
    ctl.back().SliceBytesInBuffer += (UINT)pad;

    HRESULT hr = E_FAIL;
    for (int i = 0; i < 500; ++i) {
        hr = vctx_->DecoderBeginFrame(dec_.Get(), views_[(size_t)cur_].Get(), 0, nullptr);
        if (hr != E_PENDING && hr != D3DERR_WASSTILLDRAWING) break;
        Sleep(1);
    }
    if (FAILED(hr)) return no("begin frame");
    D3D11_VIDEO_DECODER_BUFFER_DESC d[4];
    UINT n = 0;
    bool ok = put(D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS, pp, ppSize, d[n++]);
    if (ok && qm) ok = put(D3D11_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX, qm, qmSize, d[n++]);
    ok = ok && put(D3D11_VIDEO_DECODER_BUFFER_BITSTREAM, bits.data(), (UINT)bits.size(), d[n++]);
    ok = ok && put(D3D11_VIDEO_DECODER_BUFFER_SLICE_CONTROL, ctl.data(), (UINT)(ctl.size() * sizeof ctl[0]), d[n++]);
    ok = ok && SUCCEEDED(vctx_->SubmitDecoderBuffers(dec_.Get(), n, d));
    ok = SUCCEEDED(vctx_->DecoderEndFrame(dec_.Get())) && ok;
    return ok || no("a picture was refused");
}

ID3D11Texture2D* D3D11Decoder::decode(const std::vector<uint8_t>& au, bool show) {
    std::vector<Nal> slices;
    for (const Nal& n : split(au)) {
        const int t = h264_ ? n.p[0] & 31 : n.p[0] >> 1 & 63;
        bool ok = true;
        if (h264_) {
            if (t == 7) ok = sps264(n);
            else if (t == 8) ok = pps264(n);
            else if (t == 1 || t == 5) slices.push_back(n);
        } else {
            if (t == 33) ok = spsHevc(n);
            else if (t == 34) ok = ppsHevc(n);
            else if (t < 32) slices.push_back(n);
        }
        if (!ok) return nullptr;
    }
    cur_ = -1;
    if (slices.empty()) return nullptr;
    if (!(h264_ ? pic264(slices) : picHevc(slices))) return nullptr;
    return show ? convert(cur_) : nullptr;
}

bool D3D11Decoder::sps264(const Nal& n) {
    Bits b(n.p + 1, n.n - 1);
    H264Sps s;
    s.profile = (int)b.u(8); b.skip(8); s.level = (int)b.u(8);
    const int id = (int)b.ue();
    if (s.profile >= 100) {
        if (b.ue() != 1 || b.ue() || b.ue()) return no("only 8-bit 4:2:0 video is supported");
        b.skip(1);
        if (b.f()) return no("scaling matrices aren't supported");
    }
    s.log2FrameNum = (int)b.ue() + 4;
    s.pocType = (int)b.ue();
    if (s.pocType == 0) s.log2PocLsb = (int)b.ue() + 4;
    else if (s.pocType == 1) {
        s.deltaZero = b.f(); s.offNonRef = b.se(); s.offBottom = b.se();
        const uint32_t k = b.ue();
        if (k > 255) return no("bad SPS");
        for (uint32_t i = 0; i < k; ++i) s.offRef.push_back(b.se());
    }
    s.refs = (int)b.ue(); b.skip(1);
    s.mbW = (int)b.ue() + 1; s.mbH = (int)b.ue() + 1;
    if (!b.f()) return no("interlaced video isn't supported");
    s.direct8 = b.f();
    if (b.bad() || s.log2FrameNum > 16 || s.log2PocLsb > 16 || s.refs > 16) return no("bad SPS");
    sps4_[id] = s;
    return true;
}

bool D3D11Decoder::pps264(const Nal& n) {
    size_t len = n.n - 1;
    Bits b(n.p + 1, len);
    H264Pps p;
    const int id = (int)b.ue();
    p.sps = (int)b.ue();
    p.cabac = b.f(); p.picOrder = b.f();
    if (b.ue()) return no("slice groups aren't supported");
    p.l0 = (int)b.ue(); p.l1 = (int)b.ue();
    p.weighted = b.f(); p.bipred = (int)b.u(2);
    p.qp = b.se(); p.qs = b.se(); p.cqp = p.cqp2 = b.se();
    p.deblock = b.f(); p.cintra = b.f(); p.redundant = b.f();
    if (b.bad()) return no("bad PPS");
    Bits end(n.p + 1, len);
    size_t total = 0, last = 0;
    while (true) { const uint32_t v = end.u(1); if (end.bad()) break; ++total; if (v) last = total; }
    if (b.pos() + 1 < last) {
        p.t8 = b.f();
        if (b.f()) return no("scaling matrices aren't supported");
        p.cqp2 = b.se();
    }
    pps4_[id] = p;
    return true;
}

bool D3D11Decoder::pic264(const std::vector<Nal>& slices) {
    const Nal& n = slices[0];
    const bool idr = (n.p[0] & 31) == 5, ref = (n.p[0] >> 5 & 3) != 0;
    if (!started_ && !idr) return no("decoding must start on a keyframe");
    Bits b(n.p + 1, std::min<size_t>(n.n - 1, 512));
    b.ue();
    const int type = (int)b.ue() % 5;
    const auto pi = pps4_.find((int)b.ue());
    if (pi == pps4_.end() || !sps4_.count(pi->second.sps)) return no("missing SPS/PPS");
    const H264Pps& p = pi->second;
    const H264Sps& s = sps4_[p.sps];
    const int frameNum = (int)b.u(s.log2FrameNum), maxFrameNum = 1 << s.log2FrameNum;
    if (idr) b.ue();
    int lsb = 0, dBottom = 0, d0 = 0, d1 = 0;
    if (s.pocType == 0) { lsb = (int)b.u(s.log2PocLsb); if (p.picOrder) dBottom = b.se(); }
    else if (s.pocType == 1 && !s.deltaZero) { d0 = b.se(); if (p.picOrder) d1 = b.se(); }
    if (p.redundant) b.ue();
    int l0 = p.l0 + 1, l1 = p.l1 + 1;
    const bool isB = type == 1, isP = type == 0 || type == 3;
    if (isB) b.skip(1);
    if ((isP || isB) && b.f()) { l0 = (int)b.ue() + 1; if (isB) l1 = (int)b.ue() + 1; }
    if (l0 > 32 || l1 > 32) return no("bad slice header");
    for (int list = 0; list < (isB ? 2 : isP ? 1 : 0); ++list)
        if (b.f()) while (!b.bad() && b.ue() != 3) b.ue();
    if ((p.weighted && isP) || (p.bipred == 1 && isB)) {
        b.ue(); b.ue();
        for (int list = 0; list < (isB ? 2 : 1); ++list)
            for (int i = 0; i < (list ? l1 : l0); ++i) {
                if (b.f()) { b.se(); b.se(); }
                if (b.f()) for (int k = 0; k < 4; ++k) b.se();
            }
    }
    bool longIdr = false, adaptive = false;
    struct Op { int op, a, c; };
    std::vector<Op> ops;
    if (ref) {
        if (idr) { b.skip(1); longIdr = b.f(); }
        else if ((adaptive = b.f())) {
            while (!b.bad()) {
                Op o{ (int)b.ue(), 0, 0 };
                if (!o.op) break;
                if (o.op != 5) o.a = (int)b.ue();
                if (o.op == 3) o.c = (int)b.ue();
                ops.push_back(o);
            }
        }
    }
    if (b.bad()) return no("bad slice header");
    if (idr) dpb_.clear();
    if (!sizeDecoder(s.mbW * 16, s.mbH * 16, s.refs)) return false;

    Pic c;
    c.frameNum = frameNum;
    int frameOff = 0;
    if (s.pocType == 0) {
        const int maxLsb = 1 << s.log2PocLsb, pm = idr ? 0 : prevMsb_, pl = idr ? 0 : prevLsb_;
        int msb = pm;
        if (lsb < pl && pl - lsb >= maxLsb / 2) msb += maxLsb;
        else if (lsb > pl && lsb - pl > maxLsb / 2) msb -= maxLsb;
        c.field[0] = msb + lsb;
        c.field[1] = c.field[0] + dBottom;
        if (ref) { prevMsb_ = msb; prevLsb_ = lsb; }
    } else {
        const int po = prevReset_ ? 0 : prevFrameOff_;
        frameOff = idr ? 0 : prevFrameNum_ > frameNum ? po + maxFrameNum : po;
        if (s.pocType == 2) c.field[0] = c.field[1] = idr ? 0 : 2 * (frameOff + frameNum) - (ref ? 0 : 1);
        else {
            const int k = (int)s.offRef.size();
            int abs = k ? frameOff + frameNum : 0, e = 0, cycle = 0;
            if (!ref && abs > 0) --abs;
            for (int o : s.offRef) cycle += o;
            if (abs > 0) { e = (abs - 1) / k * cycle; for (int i = 0; i <= (abs - 1) % k; ++i) e += s.offRef[(size_t)i]; }
            if (!ref) e += s.offNonRef;
            c.field[0] = e + d0;
            c.field[1] = c.field[0] + s.offBottom + d1;
        }
    }
    cur_ = c.surf = freeSurface();
    if (cur_ < 0) return no("no free picture");

    DXVA_PicParams_H264 pp{};
    pp.wFrameWidthInMbsMinus1 = (USHORT)(s.mbW - 1);
    pp.wFrameHeightInMbsMinus1 = (USHORT)(s.mbH - 1);
    pp.CurrPic.bPicEntry = (UCHAR)cur_;
    pp.num_ref_frames = (UCHAR)s.refs;
    bool intra = true;
    for (const Nal& x : slices) { Bits q(x.p + 1, std::min<size_t>(x.n - 1, 32)); q.ue(); const int t = (int)q.ue() % 5; intra = intra && (t == 2 || t == 4); }
    pp.wBitFields = (USHORT)(1 << 4 | (ref ? 1 : 0) << 6 | (p.cintra ? 1 : 0) << 7 | (p.weighted ? 1 : 0) << 8 | p.bipred << 9 | 1 << 11 | 1 << 12 |
                             (p.t8 ? 1 : 0) << 13 | (s.level >= 31 ? 1 : 0) << 14 | (intra ? 1 : 0) << 15);
    pp.Reserved16Bits = 3;
    pp.StatusReportFeedbackNumber = ++report_;
    for (auto& e : pp.RefFrameList) e.bPicEntry = 0xFF;
    for (size_t i = 0; i < dpb_.size() && i < 16; ++i) {
        const Pic& r = dpb_[i];
        pp.RefFrameList[i].bPicEntry = (UCHAR)(r.surf | (r.lt ? 0x80 : 0));
        pp.FieldOrderCntList[i][0] = r.field[0];
        pp.FieldOrderCntList[i][1] = r.field[1];
        pp.FrameNumList[i] = (USHORT)(r.lt ? r.longIdx : r.frameNum);
        pp.UsedForReferenceFlags |= 3u << (2 * i);
    }
    pp.CurrFieldOrderCnt[0] = c.field[0];
    pp.CurrFieldOrderCnt[1] = c.field[1];
    pp.pic_init_qs_minus26 = (CHAR)p.qs;
    pp.chroma_qp_index_offset = (CHAR)p.cqp;
    pp.second_chroma_qp_index_offset = (CHAR)p.cqp2;
    pp.ContinuationFlag = 1;
    pp.pic_init_qp_minus26 = (CHAR)p.qp;
    pp.num_ref_idx_l0_active_minus1 = (UCHAR)p.l0;
    pp.num_ref_idx_l1_active_minus1 = (UCHAR)p.l1;
    pp.frame_num = (USHORT)frameNum;
    pp.log2_max_frame_num_minus4 = (UCHAR)(s.log2FrameNum - 4);
    pp.pic_order_cnt_type = (UCHAR)s.pocType;
    pp.log2_max_pic_order_cnt_lsb_minus4 = (UCHAR)(s.log2PocLsb - 4);
    pp.delta_pic_order_always_zero_flag = s.deltaZero;
    pp.direct_8x8_inference_flag = s.direct8;
    pp.entropy_coding_mode_flag = p.cabac;
    pp.pic_order_present_flag = p.picOrder;
    pp.deblocking_filter_control_present_flag = p.deblock;
    pp.redundant_pic_cnt_present_flag = p.redundant;
    DXVA_Qmatrix_H264 qm;
    memset(&qm, 16, sizeof qm);
    if (!submit(&pp, sizeof pp, &qm, sizeof qm, slices)) return false;

    prevReset_ = false;
    if (ref) {
        auto drop = [&](auto pred) { dpb_.erase(std::remove_if(dpb_.begin(), dpb_.end(), pred), dpb_.end()); };
        auto num = [&](const Pic& r) { return r.frameNum > frameNum ? r.frameNum - maxFrameNum : r.frameNum; };
        if (idr) { c.lt = longIdr; }
        else if (adaptive) {
            for (const Op& o : ops) {
                const int want = frameNum - (o.a + 1);
                if (o.op == 1) drop([&](const Pic& r) { return !r.lt && num(r) == want; });
                else if (o.op == 2) drop([&](const Pic& r) { return r.lt && r.longIdx == o.a; });
                else if (o.op == 3) {
                    drop([&](const Pic& r) { return r.lt && r.longIdx == o.c; });
                    for (Pic& r : dpb_) if (!r.lt && num(r) == want) { r.lt = true; r.longIdx = o.c; }
                } else if (o.op == 4) drop([&](const Pic& r) { return r.lt && r.longIdx >= o.a; });
                else if (o.op == 5) {
                    dpb_.clear();
                    const int t = std::min(c.field[0], c.field[1]);
                    c.field[0] -= t; c.field[1] -= t; c.frameNum = 0;
                    prevMsb_ = 0; prevLsb_ = c.field[0]; prevReset_ = true;
                } else if (o.op == 6) {
                    drop([&](const Pic& r) { return r.lt && r.longIdx == o.a; });
                    c.lt = true; c.longIdx = o.a;
                }
            }
        }
        while ((int)dpb_.size() >= std::max(1, s.refs)) {
            int oldest = -1;
            for (int i = 0; i < (int)dpb_.size(); ++i)
                if (!dpb_[(size_t)i].lt && (oldest < 0 || num(dpb_[(size_t)i]) < num(dpb_[(size_t)oldest]))) oldest = i;
            dpb_.erase(dpb_.begin() + std::max(0, oldest));
        }
        dpb_.push_back(c);
    }
    prevFrameNum_ = prevReset_ ? 0 : frameNum;
    prevFrameOff_ = frameOff;
    started_ = true;
    return true;
}

bool D3D11Decoder::spsHevc(const Nal& n) {
    Bits b(n.p + 2, n.n - 2);
    HevcSps s;
    b.skip(4);
    const int sub = (int)b.u(3);
    b.skip(1 + 96);
    bool pr[8] = {}, lv[8] = {};
    for (int i = 0; i < sub; ++i) { pr[i] = b.f(); lv[i] = b.f(); }
    if (sub > 0) b.skip((size_t)(8 - sub) * 2);
    for (int i = 0; i < sub; ++i) { if (pr[i]) b.skip(88); if (lv[i]) b.skip(8); }
    const int id = (int)b.ue();
    if (b.ue() != 1) return no("only 8-bit 4:2:0 video is supported");
    s.w = (int)b.ue(); s.h = (int)b.ue();
    if (b.f()) { b.ue(); b.ue(); b.ue(); b.ue(); }
    if (b.ue() || b.ue()) return no("only 8-bit 4:2:0 video is supported");
    s.log2Poc = (int)b.ue() + 4;
    for (int i = b.f() ? 0 : sub; i <= sub; ++i) { s.dpb = (int)b.ue() + 1; b.ue(); b.ue(); }
    s.minCb = (int)b.ue(); s.diffCb = (int)b.ue(); s.minTb = (int)b.ue(); s.diffTb = (int)b.ue();
    s.depthInter = (int)b.ue(); s.depthIntra = (int)b.ue();
    if (b.f()) return no("scaling lists aren't supported");
    s.amp = b.f(); s.sao = b.f();
    if ((s.pcm = b.f())) { s.pcmY = (int)b.u(4); s.pcmC = (int)b.u(4); s.pcmMin = (int)b.ue(); s.pcmDiff = (int)b.ue(); s.pcmFilterOff = b.f(); }
    const uint32_t sets = b.ue();
    if (sets > 64) return no("bad SPS");
    for (uint32_t i = 0; i < sets; ++i) {
        Rps r;
        int unused;
        if (!parseRps(b, s.rps, i, false, r, unused)) return no("bad SPS");
        s.rps.push_back(r);
    }
    if ((s.ltPresent = b.f())) {
        const uint32_t k = b.ue();
        if (k > 32) return no("bad SPS");
        for (uint32_t i = 0; i < k; ++i) { s.ltPoc.push_back((int)b.u(s.log2Poc)); s.ltUsed.push_back(b.f()); }
    }
    s.tmvp = b.f(); s.strong = b.f();
    if (b.bad() || s.log2Poc > 16 || s.dpb > 16 || s.minCb > 3) return no("bad SPS");
    const int cb = s.minCb + 3;
    s.cw = s.w >> cb; s.ch = s.h >> cb;
    sps5_[id] = s;
    return true;
}

bool D3D11Decoder::ppsHevc(const Nal& n) {
    Bits b(n.p + 2, n.n - 2);
    HevcPps p;
    const int id = (int)b.ue();
    p.sps = (int)b.ue();
    p.depSlices = b.f(); p.outputFlag = b.f(); p.extra = (int)b.u(3); p.signHide = b.f(); p.cabacInit = b.f();
    p.l0 = (int)b.ue(); p.l1 = (int)b.ue(); p.qp = b.se();
    p.cintra = b.f(); p.tskip = b.f();
    if ((p.cuQp = b.f())) p.cuQpDepth = (int)b.ue();
    p.cb = b.se(); p.cr = b.se();
    p.sliceChroma = b.f(); p.weighted = b.f(); p.bipred = b.f(); p.bypass = b.f(); p.tiles = b.f(); p.wpp = b.f();
    if (p.tiles) {
        p.cols = (int)b.ue() + 1; p.rows = (int)b.ue() + 1;
        if (p.cols > 20 || p.rows > 22) return no("bad PPS");
        if (!(p.uniform = b.f())) {
            for (int i = 0; i < p.cols - 1; ++i) p.colW[i] = (int)b.ue();
            for (int i = 0; i < p.rows - 1; ++i) p.rowH[i] = (int)b.ue();
        }
        p.acrossTiles = b.f();
    }
    p.acrossSlices = b.f();
    if (b.f()) {
        p.dbOverride = b.f();
        if (!(p.dbOff = b.f())) { p.beta = b.se(); p.tc = b.se(); }
    }
    if (b.f()) return no("scaling lists aren't supported");
    p.lists = b.f(); p.merge = (int)b.ue(); p.ext = b.f();
    if (b.bad()) return no("bad PPS");
    pps5_[id] = p;
    return true;
}

bool D3D11Decoder::picHevc(const std::vector<Nal>& slices) {
    const Nal& n = slices[0];
    const int nut = n.p[0] >> 1 & 63, tid = (n.p[1] & 7) - 1;
    const bool irap = nut >= 16 && nut <= 23, idr = nut == 19 || nut == 20;
    if (!started_ && !irap) return no("decoding must start on a keyframe");
    Bits b(n.p + 2, std::min<size_t>(n.n - 2, 512));
    if (!b.f()) return no("the first slice is missing");
    if (irap) b.skip(1);
    const auto pi = pps5_.find((int)b.ue());
    if (pi == pps5_.end() || !sps5_.count(pi->second.sps)) return no("missing SPS/PPS");
    const HevcPps& p = pi->second;
    HevcSps& s = sps5_[p.sps];
    b.skip((size_t)p.extra);
    b.ue();
    if (p.outputFlag) b.skip(1);

    int poc = 0, rpsBits = 0, refDeltas = 0;
    Rps rps;
    struct Lt { int poc; bool full, used; };
    std::vector<Lt> lts;
    if (!idr) {
        const int maxLsb = 1 << s.log2Poc, lsb = (int)b.u(s.log2Poc);
        int msb = 0;
        if (!(irap && !started_)) {
            const int pl = prevTid0_ & (maxLsb - 1), pm = prevTid0_ - pl;
            msb = lsb < pl && pl - lsb >= maxLsb / 2 ? pm + maxLsb : lsb > pl && lsb - pl > maxLsb / 2 ? pm - maxLsb : pm;
        }
        poc = msb + lsb;
        if (!b.f()) {
            const size_t at = b.pos();
            if (!parseRps(b, s.rps, s.rps.size(), true, rps, refDeltas)) return no("bad slice header");
            rpsBits = (int)(b.pos() - at);
        } else {
            const size_t i = s.rps.size() > 1 ? b.u(ceilLog2((uint32_t)s.rps.size())) : 0;
            if (i >= s.rps.size()) return no("bad slice header");
            rps = s.rps[i];
        }
        if (s.ltPresent) {
            const int inSps = s.ltPoc.empty() ? 0 : (int)b.ue(), total = inSps + (int)b.ue();
            if (total > 32) return no("bad slice header");
            int cycle = 0;
            for (int i = 0; i < total; ++i) {
                Lt l{};
                if (i < inSps) {
                    const size_t k = s.ltPoc.size() > 1 ? b.u(ceilLog2((uint32_t)s.ltPoc.size())) : 0;
                    if (k >= s.ltPoc.size()) return no("bad slice header");
                    l.poc = s.ltPoc[k]; l.used = s.ltUsed[k];
                } else { l.poc = (int)b.u(s.log2Poc); l.used = b.f(); }
                if (i == 0 || i == inSps) cycle = 0;
                if ((l.full = b.f())) { cycle += (int)b.ue(); l.poc += poc - cycle * maxLsb - lsb; }
                lts.push_back(l);
            }
        }
    }
    if (b.bad()) return no("bad slice header");
    if (idr || (irap && !started_)) dpb_.clear();
    if (!sizeDecoder(s.w, s.h, s.dpb)) return false;

    std::vector<int> before, after, lt;
    std::vector<Pic> keep;
    auto find = [&](int want, int mask) {
        for (const Pic& r : dpb_) if ((r.poc & mask) == (want & mask)) return &r;
        return (const Pic*)nullptr;
    };
    auto take = [&](const Pic* r, bool isLt, bool used, std::vector<int>& set) {
        if (r) { keep.push_back(*r); keep.back().lt = isLt; }
        if (used) set.push_back(r ? (int)keep.size() - 1 : 0xFF);
    };
    for (const Lt& l : lts) take(find(l.poc, l.full ? -1 : (1 << s.log2Poc) - 1), true, l.used, lt);
    for (int i = 0; i < rps.count(); ++i) take(find(poc + rps.delta[i], -1), false, rps.used[i], i < rps.neg ? before : after);
    if (keep.size() > 15 || before.size() > 8 || after.size() > 8 || lt.size() > 8) return no("too many reference pictures");
    dpb_ = keep;

    Pic c;
    c.poc = poc;
    cur_ = c.surf = freeSurface();
    if (cur_ < 0) return no("no free picture");

    DXVA_PicParams_HEVC pp{};
    pp.PicWidthInMinCbsY = (USHORT)s.cw;
    pp.PicHeightInMinCbsY = (USHORT)s.ch;
    pp.wFormatAndSequenceInfoFlags = (USHORT)(1 | (s.log2Poc - 4) << 9);
    pp.CurrPic.bPicEntry = (UCHAR)cur_;
    pp.sps_max_dec_pic_buffering_minus1 = (UCHAR)(s.dpb - 1);
    pp.log2_min_luma_coding_block_size_minus3 = (UCHAR)s.minCb;
    pp.log2_diff_max_min_luma_coding_block_size = (UCHAR)s.diffCb;
    pp.log2_min_transform_block_size_minus2 = (UCHAR)s.minTb;
    pp.log2_diff_max_min_transform_block_size = (UCHAR)s.diffTb;
    pp.max_transform_hierarchy_depth_inter = (UCHAR)s.depthInter;
    pp.max_transform_hierarchy_depth_intra = (UCHAR)s.depthIntra;
    pp.num_short_term_ref_pic_sets = (UCHAR)s.rps.size();
    pp.num_long_term_ref_pics_sps = (UCHAR)s.ltPoc.size();
    pp.num_ref_idx_l0_default_active_minus1 = (UCHAR)p.l0;
    pp.num_ref_idx_l1_default_active_minus1 = (UCHAR)p.l1;
    pp.init_qp_minus26 = (CHAR)p.qp;
    pp.ucNumDeltaPocsOfRefRpsIdx = (UCHAR)refDeltas;
    pp.wNumBitsForShortTermRPSInSlice = (USHORT)rpsBits;
    auto bit = [](bool v, int at) { return (UINT32)(v ? 1 : 0) << at; };
    pp.dwCodingParamToolFlags = bit(s.amp, 1) | bit(s.sao, 2) | bit(s.pcm, 3) | (UINT32)s.pcmY << 4 | (UINT32)s.pcmC << 8 | (UINT32)s.pcmMin << 12 |
        (UINT32)s.pcmDiff << 14 | bit(s.pcmFilterOff, 16) | bit(s.ltPresent, 17) | bit(s.tmvp, 18) | bit(s.strong, 19) | bit(p.depSlices, 20) |
        bit(p.outputFlag, 21) | (UINT32)p.extra << 22 | bit(p.signHide, 25) | bit(p.cabacInit, 26);
    pp.dwCodingSettingPicturePropertyFlags = bit(p.cintra, 0) | bit(p.tskip, 1) | bit(p.cuQp, 2) | bit(p.sliceChroma, 3) | bit(p.weighted, 4) |
        bit(p.bipred, 5) | bit(p.bypass, 6) | bit(p.tiles, 7) | bit(p.wpp, 8) | bit(p.tiles && p.uniform, 9) | bit(p.tiles && p.acrossTiles, 10) |
        bit(p.acrossSlices, 11) | bit(p.dbOverride, 12) | bit(p.dbOff, 13) | bit(p.lists, 14) | bit(p.ext, 15) | bit(irap, 16) | bit(idr, 17) | bit(irap, 18);
    pp.pps_cb_qp_offset = (CHAR)p.cb;
    pp.pps_cr_qp_offset = (CHAR)p.cr;
    if (p.tiles) {
        pp.num_tile_columns_minus1 = (UCHAR)(p.cols - 1);
        pp.num_tile_rows_minus1 = (UCHAR)(p.rows - 1);
        for (int i = 0; i < p.cols - 1; ++i) pp.column_width_minus1[i] = (USHORT)p.colW[i];
        for (int i = 0; i < p.rows - 1; ++i) pp.row_height_minus1[i] = (USHORT)p.rowH[i];
    }
    pp.diff_cu_qp_delta_depth = (UCHAR)p.cuQpDepth;
    pp.pps_beta_offset_div2 = (CHAR)p.beta;
    pp.pps_tc_offset_div2 = (CHAR)p.tc;
    pp.log2_parallel_merge_level_minus2 = (UCHAR)p.merge;
    pp.CurrPicOrderCntVal = poc;
    memset(pp.RefPicList, 0xFF, sizeof pp.RefPicList);
    for (size_t i = 0; i < keep.size(); ++i) {
        pp.RefPicList[i].bPicEntry = (UCHAR)(keep[i].surf | (keep[i].lt ? 0x80 : 0));
        pp.PicOrderCntValList[i] = keep[i].poc;
    }
    memset(pp.RefPicSetStCurrBefore, 0xFF, 8);
    memset(pp.RefPicSetStCurrAfter, 0xFF, 8);
    memset(pp.RefPicSetLtCurr, 0xFF, 8);
    for (size_t i = 0; i < before.size(); ++i) pp.RefPicSetStCurrBefore[i] = (UCHAR)before[i];
    for (size_t i = 0; i < after.size(); ++i) pp.RefPicSetStCurrAfter[i] = (UCHAR)after[i];
    for (size_t i = 0; i < lt.size(); ++i) pp.RefPicSetLtCurr[i] = (UCHAR)lt[i];
    pp.StatusReportFeedbackNumber = ++report_;
    if (!submit(&pp, sizeof pp, nullptr, 0, slices)) return false;

    dpb_.push_back(c);
    const bool leading = nut >= 6 && nut <= 9, nonRef = nut <= 14 && !(nut & 1);
    if (tid == 0 && !leading && !nonRef) prevTid0_ = poc;
    started_ = true;
    return true;
}
}

std::unique_ptr<VideoDecoder> makeD3D11Decoder() { return std::make_unique<D3D11Decoder>(); }

bool canTranscode() {
    static const bool ok = [] {
        ComPtr<ID3D11Device> dev;
        ComPtr<ID3D11VideoDevice> v;
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0,
                                     D3D11_SDK_VERSION, &dev, nullptr, nullptr)) || FAILED(dev.As(&v))) return false;
        ComPtr<IDXGIDevice> d;
        ComPtr<IDXGIAdapter> a;
        DXGI_ADAPTER_DESC desc{};
        if (FAILED(dev.As(&d)) || FAILED(d->GetAdapter(&a)) || FAILED(a->GetDesc(&desc))) return false;
        if (desc.VendorId != 0x1002 && desc.VendorId != 0x10DE) return false;
        return supported(v.Get(), kH264) || supported(v.Get(), kHevc);
    }();
    return ok;
}
