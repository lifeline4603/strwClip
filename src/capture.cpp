#include "capture.h"

#include <d3dcompiler.h>

#include <cstdio>
#include <cstring>
#include <vector>

using Microsoft::WRL::ComPtr;

static const char kCursorHlsl[] = R"(
cbuffer C : register(b0) { float4 rect; };
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V vs(uint id : SV_VertexID) {
    float2 t = float2(id & 1, id >> 1);
    V o;
    o.pos = float4(lerp(rect.x, rect.z, t.x), lerp(rect.y, rect.w, t.y), 0, 1);
    o.uv = t;
    return o;
}
Texture2D tex : register(t0);
SamplerState smp : register(s0);
float4 ps(V i) : SV_Target { return tex.Sample(smp, i.uv); }
)";

struct Capture::Cursor {
    bool enabled = false, ready = false;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11Buffer> cb;
    ComPtr<ID3D11SamplerState> smp;
    ComPtr<ID3D11BlendState> blendAlpha, blendInvert;
    ComPtr<ID3D11RasterizerState> raster;
    ComPtr<ID3D11ShaderResourceView> color, invert;
    int w = 0, h = 0;
    bool visible = false;
    int x = 0, y = 0;
    std::vector<uint8_t> buf;

    bool init(ID3D11Device* dev) {
        HMODULE dll = LoadLibraryW(L"d3dcompiler_47.dll");
        if (!dll) return false;
        using CompileFn = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
        auto compile = reinterpret_cast<CompileFn>(reinterpret_cast<void*>(GetProcAddress(dll, "D3DCompile")));
        if (!compile) return false;
        ComPtr<ID3DBlob> vsb, psb, err;
        if (FAILED(compile(kCursorHlsl, sizeof kCursorHlsl - 1, "cursor", nullptr, nullptr, "vs", "vs_4_0", 0, 0, &vsb, &err))) return false;
        if (FAILED(compile(kCursorHlsl, sizeof kCursorHlsl - 1, "cursor", nullptr, nullptr, "ps", "ps_4_0", 0, 0, &psb, &err))) return false;
        if (FAILED(dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs))) return false;
        if (FAILED(dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps))) return false;
        D3D11_BUFFER_DESC bd{ 16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
        if (FAILED(dev->CreateBuffer(&bd, nullptr, &cb))) return false;
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(dev->CreateSamplerState(&sd, &smp))) return false;
        D3D11_BLEND_DESC b{};
        auto& rt = b.RenderTarget[0];
        rt.BlendEnable = TRUE;
        rt.SrcBlend = D3D11_BLEND_SRC_ALPHA;
        rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        rt.BlendOp = D3D11_BLEND_OP_ADD;
        rt.SrcBlendAlpha = D3D11_BLEND_ONE;
        rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (FAILED(dev->CreateBlendState(&b, &blendAlpha))) return false;
        rt.SrcBlend = D3D11_BLEND_INV_DEST_COLOR;
        rt.DestBlend = D3D11_BLEND_INV_SRC_COLOR;
        rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
        if (FAILED(dev->CreateBlendState(&b, &blendInvert))) return false;
        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        if (FAILED(dev->CreateRasterizerState(&rd, &raster))) return false;
        return true;
    }

    static ComPtr<ID3D11ShaderResourceView> texture(ID3D11Device* dev, const std::vector<uint32_t>& px, int w, int h) {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = w;
        d.Height = h;
        d.MipLevels = 1;
        d.ArraySize = 1;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_IMMUTABLE;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{ px.data(), (UINT)w * 4, 0 };
        ComPtr<ID3D11Texture2D> t;
        ComPtr<ID3D11ShaderResourceView> v;
        if (SUCCEEDED(dev->CreateTexture2D(&d, &init, &t))) dev->CreateShaderResourceView(t.Get(), nullptr, &v);
        return v;
    }

    void setShape(ID3D11Device* dev, const DXGI_OUTDUPL_POINTER_SHAPE_INFO& si) {
        color.Reset();
        invert.Reset();
        const bool mono = si.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME;
        w = (int)si.Width;
        h = mono ? (int)si.Height / 2 : (int)si.Height;
        if (w <= 0 || h <= 0 || w > 512 || h > 512) { w = h = 0; return; }
        std::vector<uint32_t> c((size_t)w * h, 0), inv((size_t)w * h, 0);
        bool anyInvert = false;
        for (int yy = 0; yy < h; ++yy) {
            for (int xx = 0; xx < w; ++xx) {
                uint32_t& out = c[(size_t)yy * w + xx];
                uint32_t& iv = inv[(size_t)yy * w + xx];
                if (mono) {
                    const uint8_t mask = (uint8_t)(0x80 >> (xx & 7));
                    bool andBit = (buf[(size_t)yy * si.Pitch + xx / 8] & mask) != 0;
                    bool xorBit = (buf[(size_t)(yy + h) * si.Pitch + xx / 8] & mask) != 0;
                    if (!andBit) out = xorBit ? 0xFFFFFFFFu : 0xFF000000u;
                    else if (xorBit) { iv = 0xFFFFFFFFu; anyInvert = true; }
                } else {
                    uint32_t p;
                    memcpy(&p, &buf[(size_t)yy * si.Pitch + xx * 4], 4);
                    if (si.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR) {
                        out = p;
                    } else {
                        if ((p >> 24) == 0) out = p | 0xFF000000u;
                        else if (p & 0x00FFFFFFu) { iv = 0xFFFFFFFFu; anyInvert = true; }
                    }
                }
            }
        }
        if (si.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR) {
            bool anyAlpha = false;
            for (uint32_t p : c) if (p >> 24) { anyAlpha = true; break; }
            if (!anyAlpha) for (uint32_t& p : c) p |= 0xFF000000u;
        }
        color = texture(dev, c, w, h);
        if (anyInvert) invert = texture(dev, inv, w, h);
    }
};

Capture::Capture() = default;
Capture::~Capture() { stop(); }

bool Capture::pointerUpdate(const DXGI_OUTDUPL_FRAME_INFO& info) {
    Cursor& c = *cursor_;
    bool changed = false;
    if (info.LastMouseUpdateTime.QuadPart != 0) {
        bool vis = info.PointerPosition.Visible != FALSE;
        int x = info.PointerPosition.Position.x, y = info.PointerPosition.Position.y;
        changed = vis != c.visible || (vis && (x != c.x || y != c.y));
        c.visible = vis;
        c.x = x;
        c.y = y;
    }
    if (info.PointerShapeBufferSize) {
        if (c.buf.size() < info.PointerShapeBufferSize) c.buf.resize(info.PointerShapeBufferSize);
        UINT need = 0;
        DXGI_OUTDUPL_POINTER_SHAPE_INFO si{};
        if (SUCCEEDED(dup_->GetFramePointerShape((UINT)c.buf.size(), c.buf.data(), &need, &si))) {
            c.setShape(capDevice_.Get(), si);
            changed = changed || c.visible;
        }
    }
    return changed;
}

void Capture::drawCursor(Slot& s) {
    Cursor& c = *cursor_;
    if (!c.visible || !c.color || !s.capRtv) return;
    if (c.x >= (int)s.w || c.y >= (int)s.h || c.x + c.w <= 0 || c.y + c.h <= 0) return;
    const float rect[4] = { c.x * 2.0f / s.w - 1, 1 - c.y * 2.0f / s.h, (c.x + c.w) * 2.0f / s.w - 1, 1 - (c.y + c.h) * 2.0f / s.h };
    ID3D11DeviceContext* ctx = capCtx_.Get();
    ctx->UpdateSubresource(c.cb.Get(), 0, nullptr, rect, 0, 0);
    D3D11_VIEWPORT vp{ 0, 0, (float)s.w, (float)s.h, 0, 1 };
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetState(c.raster.Get());
    ID3D11RenderTargetView* rtv = s.capRtv.Get();
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ctx->VSSetShader(c.vs.Get(), nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, c.cb.GetAddressOf());
    ctx->PSSetShader(c.ps.Get(), nullptr, 0);
    ctx->PSSetSamplers(0, 1, c.smp.GetAddressOf());
    ID3D11ShaderResourceView* srv = c.color.Get();
    ctx->PSSetShaderResources(0, 1, &srv);
    ctx->OMSetBlendState(c.blendAlpha.Get(), nullptr, 0xFFFFFFFF);
    ctx->Draw(4, 0);
    if (c.invert) {
        srv = c.invert.Get();
        ctx->PSSetShaderResources(0, 1, &srv);
        ctx->OMSetBlendState(c.blendInvert.Get(), nullptr, 0xFFFFFFFF);
        ctx->Draw(4, 0);
    }
    ID3D11ShaderResourceView* none = nullptr;
    ctx->PSSetShaderResources(0, 1, &none);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
}

static HRESULT makeDevice(IDXGIAdapter1* adapter, ComPtr<ID3D11Device>& dev, ComPtr<ID3D11DeviceContext>& ctx) {
    D3D_FEATURE_LEVEL fl[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    return D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                             fl, 2, D3D11_SDK_VERSION, &dev, nullptr, &ctx);
}

bool Capture::init(int monitorIndex, bool drawCursor) {
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
    ComPtr<IDXGIAdapter1> adapter;
    if (FAILED(factory->EnumAdapters1(0, &adapter))) return false;
    ComPtr<IDXGIOutput> out;
    if (FAILED(adapter->EnumOutputs(monitorIndex, &out))) {
        fprintf(stderr, "[error] monitor %d not found on adapter 0\n", monitorIndex);
        return false;
    }
    if (FAILED(out.As(&output_))) return false;

    DXGI_ADAPTER_DESC1 ad{};
    adapter->GetDesc1(&ad);
    char name[128];
    WideCharToMultiByte(CP_UTF8, 0, ad.Description, -1, name, sizeof name, nullptr, nullptr);
    printf("[info] GPU: %s\n", name);

    ComPtr<ID3D11DeviceContext> encCtx;
    HRESULT hr = makeDevice(adapter.Get(), encDevice_, encCtx);
    if (SUCCEEDED(hr)) hr = makeDevice(adapter.Get(), capDevice_, capCtx_);
    if (FAILED(hr)) { fprintf(stderr, "[error] D3D11CreateDevice 0x%08lX\n", (unsigned long)hr); return false; }

    ComPtr<ID3D10Multithread> mt;
    if (SUCCEEDED(encDevice_.As(&mt))) mt->SetMultithreadProtected(TRUE);

    cursor_ = std::make_unique<Cursor>();
    if (drawCursor) {
        cursor_->enabled = cursor_->init(capDevice_.Get());
        printf(cursor_->enabled ? "[info] drawing the mouse cursor\n" : "[warn] can't draw the mouse cursor (no d3dcompiler_47.dll)\n");
    }

    for (int i = 0; i < 30 && latest_ < 0; ++i) {
        if (!dup_ && !reopen()) { Sleep(100); continue; }
        ComPtr<ID3D11Texture2D> tex;
        int r = acquire(100, tex);
        if (r < 0) { dup_.Reset(); continue; }
        if (r > 0) { publish(tex.Get()); tex.Reset(); dup_->ReleaseFrame(); }
    }
    if (latest_ < 0) { fprintf(stderr, "[error] no first frame from Desktop Duplication\n"); return false; }
    return true;
}

bool Capture::reopen() {
    dup_.Reset();
    const HRESULT hr = output_->DuplicateOutput(capDevice_.Get(), &dup_);
    if (SUCCEEDED(hr) || hr == E_ACCESSDENIED || hr == DXGI_ERROR_SESSION_DISCONNECTED) failingSince_ = 0;
    else if (!failingSince_) failingSince_ = GetTickCount64();
    return SUCCEEDED(hr);
}

bool Capture::lost() const {
    if (FAILED(encDevice_->GetDeviceRemovedReason()) || FAILED(capDevice_->GetDeviceRemovedReason())) return true;
    const uint64_t since = failingSince_;
    return since && GetTickCount64() - since > 10000;
}

bool Capture::allocSlot(Slot& s, const D3D11_TEXTURE2D_DESC& d) {
    s = Slot{};
    D3D11_TEXTURE2D_DESC nd{};
    nd.Width = d.Width;
    nd.Height = d.Height;
    nd.MipLevels = 1;
    nd.ArraySize = 1;
    nd.Format = d.Format;
    nd.SampleDesc.Count = 1;
    nd.Usage = D3D11_USAGE_DEFAULT;
    nd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    nd.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    if (FAILED(capDevice_->CreateTexture2D(&nd, nullptr, &s.capTex))) return false;
    if (FAILED(s.capTex.As(&s.capMutex))) return false;
    if (cursor_ && cursor_->enabled && FAILED(capDevice_->CreateRenderTargetView(s.capTex.Get(), nullptr, &s.capRtv))) return false;

    ComPtr<IDXGIResource> res;
    HANDLE shared = nullptr;
    if (FAILED(s.capTex.As(&res)) || FAILED(res->GetSharedHandle(&shared))) return false;
    if (FAILED(encDevice_->OpenSharedResource(shared, IID_PPV_ARGS(&s.encTex)))) return false;
    if (FAILED(s.encTex.As(&s.encMutex))) return false;

    s.w = d.Width; s.h = d.Height; s.fmt = d.Format;
    return true;
}

int Capture::acquire(UINT timeoutMs, ComPtr<ID3D11Texture2D>& tex) {
    DXGI_OUTDUPL_FRAME_INFO info{};
    ComPtr<IDXGIResource> res;
    HRESULT hr = dup_->AcquireNextFrame(timeoutMs, &info, &res);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) return 0;
    if (FAILED(hr)) return -1;
    if (info.LastPresentTime.QuadPart != 0) {
        updates += info.AccumulatedFrames ? info.AccumulatedFrames : 1;
        static const int64_t oneSecond = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return (int64_t)f.QuadPart; }();
        std::lock_guard<std::mutex> lk(pm_);
        while (!presents_.empty() && presents_.front() < info.LastPresentTime.QuadPart - oneSecond) presents_.pop_front();
        presents_.push_back(info.LastPresentTime.QuadPart);
    }
    const bool pointerChanged = cursor_->enabled && pointerUpdate(info);
    if ((info.LastPresentTime.QuadPart != 0 || latest_ < 0 || pointerChanged) && SUCCEEDED(res.As(&tex))) return 1;
    dup_->ReleaseFrame();
    return 0;
}

bool Capture::publish(ID3D11Texture2D* tex) {
    bool published = false;
    {
        {
            D3D11_TEXTURE2D_DESC d{};
            tex->GetDesc(&d);

            int w = 0;
            {
                std::lock_guard<std::mutex> lk(m_);
                while (w == latest_ || w == reading_) ++w;
            }
            Slot& s = slots_[w];
            bool ready = s.capTex && s.w == d.Width && s.h == d.Height && s.fmt == d.Format;
            if (!ready) ready = allocSlot(s, d);
            if (ready && s.capMutex->AcquireSync(0, 100) == S_OK) {
                capCtx_->CopyResource(s.capTex.Get(), tex);
                if (cursor_->enabled) drawCursor(s);
                s.capMutex->ReleaseSync(0);
                std::lock_guard<std::mutex> lk(m_);
                s.seq = ++seq_;
                latest_ = w;
                published = true;
            }
        }
    }
    return published;
}

void Capture::run() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    while (!stop_) {
        if (!dup_) {
            if (!reopen()) { Sleep(200); continue; }
            ++reopens;
        }
        ComPtr<ID3D11Texture2D> tex;
        const int r = acquire(100, tex);
        if (r < 0) { dup_.Reset(); continue; }
        if (r > 0) { publish(tex.Get()); tex.Reset(); dup_->ReleaseFrame(); }
    }
}

void Capture::start() {
    stop_ = false;
    thread_ = std::thread([this] { run(); });
}

bool Capture::presentedBetween(int64_t a, int64_t b) {
    std::lock_guard<std::mutex> lk(pm_);
    while (!presents_.empty() && presents_.front() <= a) presents_.pop_front();
    return !presents_.empty() && presents_.front() <= b;
}

void Capture::stop() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
}

Capture::Frame Capture::lockLatest() {
    int idx;
    {
        std::lock_guard<std::mutex> lk(m_);
        reading_ = idx = latest_;
    }
    Slot& s = slots_[idx];
    Frame f{ nullptr, s.seq, s.w, s.h, idx };
    if (s.encMutex->AcquireSync(0, 100) == S_OK) { f.tex = s.encTex.Get(); held_ = idx; }
    return f;
}

void Capture::unlock() {
    if (held_ >= 0) { slots_[held_].encMutex->ReleaseSync(0); held_ = -1; }
    std::lock_guard<std::mutex> lk(m_);
    reading_ = -1;
}
