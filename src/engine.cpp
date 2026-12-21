#include "engine.h"

#include <algorithm>

#include "capture.h"
#include "encoder.h"
#include "ring.h"
#include "mp4.h"
#include "audio.h"

#include <shlobj.h>
#include <wrl/client.h>

#include <cstdio>
#include <ctime>

using Microsoft::WRL::ComPtr;

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace {
struct Pacer {
    HANDLE timer = nullptr;
    LARGE_INTEGER freq{}, start{};
    double periodTicks = 0;

    ~Pacer() { if (timer) CloseHandle(timer); }
    void init(int fps, int64_t startQpc) {
        timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!timer) timer = CreateWaitableTimerW(nullptr, TRUE, nullptr);
        QueryPerformanceFrequency(&freq);
        start.QuadPart = startQpc;
        periodTicks = (double)freq.QuadPart / fps;
    }
    int64_t tickTime(int64_t n) const { return start.QuadPart + (int64_t)(n * periodTicks); }
    int64_t waitFor(int64_t n) {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        int64_t target = start.QuadPart + (int64_t)(n * periodTicks);
        int64_t remain = target - now.QuadPart;
        if (remain > 0) {
            LARGE_INTEGER due;
            due.QuadPart = -(remain * 10'000'000 / freq.QuadPart);
            SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
            WaitForSingleObject(timer, INFINITE);
            return 0;
        }
        return (int64_t)(-remain / periodTicks);
    }
};

struct EncodeStats {
    int64_t ticks = 0, fresh = 0, repeats = 0, ownRepeats = 0, dropped = 0, late = 0;
    double  workSum = 0, workMax = 0;
};

std::wstring clipPath(const std::wstring& dir) {
    time_t t = time(nullptr);
    tm lt{};
    localtime_s(&lt, &t);
    wchar_t stamp[64];
    wcsftime(stamp, 64, L"strwClip_%Y-%m-%d_%H-%M-%S", &lt);
    std::wstring base = dir + L"\\" + stamp;
    std::wstring path = base + L".mp4";
    for (int i = 2; GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; ++i)
        path = base + L"_" + std::to_wstring(i) + L".mp4";
    return path;
}
}

struct Engine::Thumb {
    ComPtr<ID3D11Texture2D> mip, staging;
    ComPtr<ID3D11ShaderResourceView> srv;
    UINT srcW = 0, srcH = 0, level = 0, w = 0, h = 0;
    DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
    int64_t copiedAt = -1;
};

void Engine::thumbnailTick(void* texPtr, unsigned w, unsigned h, int64_t tick) {
    Thumb& t = *thumb_;
    ID3D11Device* dev = cap_->device();
    ComPtr<ID3D11DeviceContext> ctx;
    dev->GetImmediateContext(&ctx);

    if (t.copiedAt >= 0) {
        if (tick - t.copiedAt < 2) return;
        D3D11_MAPPED_SUBRESOURCE m;
        HRESULT hr = ctx->Map(t.staging.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING && tick - t.copiedAt < 30) return;
        t.copiedAt = -1;
        if (FAILED(hr)) return;
        std::vector<uint32_t> px((size_t)t.w * t.h);
        for (UINT y = 0; y < t.h; ++y)
            memcpy(&px[(size_t)y * t.w], (const uint8_t*)m.pData + (size_t)y * m.RowPitch, t.w * 4);
        ctx->Unmap(t.staging.Get(), 0);
        std::lock_guard<std::mutex> lk(thumbM_);
        thumbPixels_ = std::move(px);
        thumbW_ = (int)t.w;
        thumbH_ = (int)t.h;
        ++thumbSerial_;
        return;
    }
    if (!texPtr || !thumbWanted_.exchange(false)) return;
    auto* tex = static_cast<ID3D11Texture2D*>(texPtr);
    D3D11_TEXTURE2D_DESC sd;
    tex->GetDesc(&sd);
    if (sd.Format != DXGI_FORMAT_B8G8R8A8_UNORM) return;

    if (!t.mip || t.srcW != w || t.srcH != h) {
        t = Thumb{};
        t.srcW = w; t.srcH = h; t.fmt = sd.Format;
        while ((w >> t.level) > 160) ++t.level;
        t.w = std::max(1u, w >> t.level);
        t.h = std::max(1u, h >> t.level);
        D3D11_TEXTURE2D_DESC d{};
        d.Width = w; d.Height = h; d.MipLevels = t.level + 1; d.ArraySize = 1;
        d.Format = sd.Format; d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        d.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
        if (FAILED(dev->CreateTexture2D(&d, nullptr, &t.mip))) { t = Thumb{}; return; }
        if (FAILED(dev->CreateShaderResourceView(t.mip.Get(), nullptr, &t.srv))) { t = Thumb{}; return; }
        D3D11_TEXTURE2D_DESC s{};
        s.Width = t.w; s.Height = t.h; s.MipLevels = 1; s.ArraySize = 1; s.Format = sd.Format;
        s.SampleDesc.Count = 1; s.Usage = D3D11_USAGE_STAGING; s.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(dev->CreateTexture2D(&s, nullptr, &t.staging))) { t = Thumb{}; return; }
    }
    D3D11_BOX box{ 0, 0, 0, w, h, 1 };
    ctx->CopySubresourceRegion(t.mip.Get(), 0, 0, 0, 0, tex, 0, &box);
    ctx->GenerateMips(t.srv.Get());
    ctx->CopySubresourceRegion(t.staging.Get(), 0, 0, 0, 0, t.mip.Get(), t.level, nullptr);
    t.copiedAt = tick;
}

Engine::Engine() : thumb_(std::make_unique<Thumb>()) {}
Engine::~Engine() { stop(); }

bool Engine::start(const Config& cfgIn, std::string& error) {
    stop();
    cfg_ = cfgIn;
    const std::wstring dir = cfg_.clipsDir();
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    if (GetFileAttributesW(dir.c_str()) == INVALID_FILE_ATTRIBUTES) {
        error = "can't create the clips folder " + toUtf8(dir);
        return false;
    }

    cap_ = std::make_unique<Capture>();
    if (!cap_->init(cfg_.monitorIndex, cfg_.cursor)) {
        error = "screen capture failed to start (monitor " + std::to_string(cfg_.monitorIndex + 1) + ")";
        cap_.reset();
        return false;
    }
    Capture::Frame first = cap_->lockLatest();
    cap_->unlock();
    if (cfg_.outWidth <= 0 || cfg_.outHeight <= 0) {
        cfg_.outWidth = (int)first.w & ~1;
        cfg_.outHeight = (int)first.h & ~1;
    }

    enc_ = createEncoder(cap_->device(), first.w, first.h, cfg_);
    if (!enc_) {
        error = cfg_.codec == Config::HEVC ? "the GPU's HEVC encoder failed to start (needs an AMD or NVIDIA GPU)"
                                           : "the GPU's H.264 encoder failed to start (needs an AMD or NVIDIA GPU)";
        cap_.reset();
        return false;
    }
    const int maxSec = cfg_.maxClipSeconds();
    ring_ = std::make_unique<PacketRing>((int64_t)maxSec * cfg_.fps);

    printf("[info] monitor %d: %ux%u -> %dx%d @ %d fps, %d Mbit/s %s, buffer %d s (+1 s GOP)\n",
           cfg_.monitorIndex + 1, first.w, first.h, cfg_.outWidth, cfg_.outHeight, cfg_.fps,
           cfg_.bitrateMbps, cfg_.codec == Config::HEVC ? "HEVC" : "H.264", maxSec);
    printf("[info] clips go to %s\n", toUtf8(dir).c_str());

    LARGE_INTEGER epoch;
    QueryPerformanceCounter(&epoch);
    epoch_ = epoch.QuadPart;
    audio_ = std::make_unique<AudioEngine>(cfg_, epoch_);
    audio_->start();
    cap_->start();
    marks_.clear();
    stop_ = false;
    lost_ = false;
    *thumb_ = Thumb{};
    encThread_ = std::thread([this] { encodeLoop(); });
    running_ = true;
    printf("[info] recording to RAM\n");
    return true;
}

void Engine::stop() {
    if (!running_) return;
    stop_ = true;
    encThread_.join();
    cap_->stop();
    audio_->stop();
    {
        std::unique_lock<std::mutex> lk(saveM_);
        saveCv_.wait(lk, [&] { return activeSaves_ == 0; });
    }
    *thumb_ = Thumb{};
    enc_->shutdown();
    audio_.reset();
    ring_.reset();
    enc_.reset();
    cap_.reset();
    running_ = false;
    printf("[info] recording stopped\n");
}

double Engine::bufferedSeconds() const {
    if (!running_) return 0;
    double s = 0, mb = 0;
    ring_->stats(cfg_.fps, s, mb);
    return s;
}

std::vector<Engine::Meter> Engine::meters() {
    std::vector<Meter> out;
    if (!running_) return out;
    std::vector<float> lv = audio_->meterLevels();
    for (size_t i = 0; i < lv.size(); ++i) out.push_back({ audio_->configIndex(i), lv[i] });
    return out;
}

std::wstring Engine::currentGame() const { return running_ ? audio_->currentGame() : L""; }

void Engine::encodeLoop() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    auto sink = [&](Packet p) { ring_->push(std::move(p)); };

    Pacer pacer;
    pacer.init(cfg_.fps, epoch_);
    LARGE_INTEGER qf; QueryPerformanceFrequency(&qf);

    const int64_t statsEvery = (int64_t)cfg_.fps * 30;
    EncodeStats st, total;
    uint64_t lastSeq = 0, lastUpdates = cap_->updates.load();
    int64_t pendingRepeat = -1;
    int failStreak = 0;
    const int64_t copyLatency = qf.QuadPart * 3 / 2000;

    for (int64_t n = 0; !stop_; ++n) {
        const int64_t late = pacer.waitFor(n);
        if (late > 0) ++st.late;
        if (late > (int64_t)cfg_.fps * 10) {
            printf("[info] %.0f s missed (the PC slept?), the buffer starts over\n", late / (double)cfg_.fps);
            n += late;
            ring_->restart(n);
            pendingRepeat = -1;
        }
        LARGE_INTEGER t0; QueryPerformanceCounter(&t0);

        if (pendingRepeat >= 0) {
            if (cap_->presentedBetween(pacer.tickTime(pendingRepeat - 1) - copyLatency, pacer.tickTime(pendingRepeat) - copyLatency)) ++st.ownRepeats;
            pendingRepeat = -1;
        }
        Capture::Frame fr = cap_->lockLatest();
        if (fr.seq == lastSeq && n > 0) { ++st.repeats; pendingRepeat = n; } else ++st.fresh;
        lastSeq = fr.seq;
        bool ok = fr.tex && enc_->encode(fr.tex, fr.w, fr.h, n, sink);
        thumbnailTick(fr.tex, fr.w, fr.h, n);
        cap_->unlock();
        if (!ok) ++st.dropped;
        failStreak = ok ? 0 : failStreak + 1;
        if (!lost_ && (failStreak >= cfg_.fps * 5 || (n % cfg_.fps == 0 && cap_->lost()))) {
            printf("[error] the GPU or the monitor is gone (driver reset?), restarting is needed\n");
            lost_ = true;
        }

        LARGE_INTEGER t1; QueryPerformanceCounter(&t1);
        double ms = (t1.QuadPart - t0.QuadPart) * 1000.0 / qf.QuadPart;
        st.workSum += ms;
        if (ms > st.workMax) st.workMax = ms;
        ++st.ticks;

        if (st.ticks == statsEvery) {
            uint64_t upd = cap_->updates.load();
            double ringSec = 0, ringMB = 0;
            ring_->stats(cfg_.fps, ringSec, ringMB);
            printf("[stats] last 30 s: %lld new, %lld repeated (%lld with a new image strwClip missed), %lld dropped | "
                   "desktop updates %.0f/s | work avg %.2f ms max %.2f ms, late %lld | buffer %.0f s, %.0f MB | audio peaks: %s\n",
                   (long long)st.fresh, (long long)st.repeats, (long long)st.ownRepeats, (long long)st.dropped,
                   (upd - lastUpdates) / 30.0,
                   st.workSum / st.ticks, st.workMax, (long long)st.late,
                   ringSec, ringMB, audio_->statsLevels().c_str());
            lastUpdates = upd;
            total.ticks += st.ticks; total.fresh += st.fresh; total.repeats += st.repeats; total.ownRepeats += st.ownRepeats;
            total.dropped += st.dropped; total.late += st.late;
            st = EncodeStats{};
        }
    }
    if (!lost_) enc_->flush(sink);
    total.ticks += st.ticks; total.fresh += st.fresh; total.repeats += st.repeats; total.ownRepeats += st.ownRepeats;
    total.dropped += st.dropped; total.late += st.late;
    printf("[done] %lld frames: %lld new, %lld repeated (%lld missed by strwClip), %lld dropped, %lld late ticks, %llu capture reopens\n",
           (long long)total.ticks, (long long)total.fresh, (long long)total.repeats, (long long)total.ownRepeats,
           (long long)total.dropped, (long long)total.late, (unsigned long long)cap_->reopens.load());
}

bool Engine::mark() {
    if (!running_) return false;
    LARGE_INTEGER now, f;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&f);
    const int64_t frame = (int64_t)((double)(now.QuadPart - epoch_) * cfg_.fps / f.QuadPart);
    const int64_t oldest = frame - (int64_t)(cfg_.maxClipSeconds() + 5) * cfg_.fps;
    marks_.erase(std::remove_if(marks_.begin(), marks_.end(), [&](int64_t m) { return m < oldest; }), marks_.end());
    marks_.push_back(frame);
    printf("[mark] moment marked (%zu in the buffer)\n", marks_.size());
    return true;
}

bool Engine::save(int seconds, bool gameFolder, std::function<void(SaveResult)> done) {
    if (!running_) return false;
    std::vector<Packet> pkts = ring_->snapshot((int64_t)seconds * cfg_.fps);
    if (pkts.empty()) { printf("[save] nothing buffered yet\n"); return false; }
    std::wstring dir = cfg_.clipsDir(), game;
    if (gameFolder) {
        game = audio_->gameName((uint64_t)seconds * 1000);
        if (!game.empty()) {
            const std::wstring sub = dir + L"\\" + game;
            SHCreateDirectoryExW(nullptr, sub.c_str(), nullptr);
            const DWORD at = GetFileAttributesW(sub.c_str());
            if (at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_DIRECTORY)) dir = sub;
            else { printf("[save] can't create %s, saving in the clips folder\n", toUtf8(sub).c_str()); game.clear(); }
        }
    }
    std::vector<int64_t> marks;
    for (int64_t m : marks_) if (m >= pkts.front().frame && m <= pkts.back().frame + cfg_.fps / 4)
        marks.push_back(std::min(m, pkts.back().frame) - pkts.front().frame);
    std::wstring path = clipPath(dir);
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);

    uint64_t serial;
    {
        std::lock_guard<std::mutex> lk(thumbM_);
        serial = thumbSerial_;
    }
    thumbWanted_ = true;
    { std::lock_guard<std::mutex> lk(saveM_); ++activeSaves_; }

    std::thread([this, pkts = std::move(pkts), path, game, seconds, serial, marks, done = std::move(done)]() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        // let the audio reach the last video frame
        Sleep(300);
        SaveResult r;
        r.path = path;
        r.game = game;
        r.hotkeySeconds = seconds;
        r.marks = (int)marks.size();
        r.width = cfg_.outWidth; r.height = cfg_.outHeight; r.fps = cfg_.fps; r.codec = cfg_.codec;

        std::vector<Mp4Audio> tracks;
        for (auto& c : audio_->clip(pkts.front().frame, pkts.back().frame, cfg_.fps)) {
            Mp4Audio a;
            a.name = c.track->spec().name;
            a.channels = c.track->spec().channels;
            a.bitrate = c.track->spec().bitrate;
            uint16_t asc = (uint16_t)((2 << 11) | (3 << 7) | (a.channels << 3));
            a.asc = { (uint8_t)(asc >> 8), (uint8_t)asc };
            a.frames = std::move(c.frames);
            a.startOffset = c.startOffset;
            tracks.push_back(std::move(a));
        }
        LARGE_INTEGER qf, t0, t1;
        QueryPerformanceFrequency(&qf); QueryPerformanceCounter(&t0);

        // the uploader must never see a half-written clip
        const std::wstring part = path + L".part";
        Mp4Video v{ cfg_.outWidth, cfg_.outHeight, cfg_.fps, cfg_.codec == Config::H264, marks };
        bool ok = writeClipMp4(part, pkts, v, tracks, r.error);
        if (ok && !MoveFileExW(part.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            ok = false; r.error = "rename failed";
            DeleteFileW(part.c_str());
        }
        QueryPerformanceCounter(&t1);
        r.ok = ok;
        r.seconds = (pkts.back().frame - pkts.front().frame + 1) / (double)cfg_.fps;
        if (ok) {
            for (const auto& p : pkts) r.bytes += p.data->size();
            std::string names;
            for (const auto& a : tracks) {
                for (const auto& p : a.frames) r.bytes += p.data->size();
                names += names.empty() ? " + " : ", ";
                names += a.name;
            }
            printf("[save] %d s -> %.1f s clip (video%s), %.1f MB, written in %.0f ms: %s\n",
                   seconds, r.seconds, names.c_str(), r.bytes / 1e6, (t1.QuadPart - t0.QuadPart) * 1000.0 / qf.QuadPart,
                   toUtf8(path).c_str());
        } else {
            DeleteFileW(path.c_str());
            printf("[save] FAILED (%s): %s\n", r.error.c_str(), toUtf8(path).c_str());
        }
        {
            std::lock_guard<std::mutex> lk(thumbM_);
            if (thumbSerial_ != serial) { r.thumb = thumbPixels_; r.thumbW = thumbW_; r.thumbH = thumbH_; }
        }
        if (done) done(std::move(r));
        { std::lock_guard<std::mutex> lk(saveM_); --activeSaves_; }
        saveCv_.notify_all();
    }).detach();
    return true;
}

std::vector<std::wstring> listMonitors() {
    std::vector<std::wstring> out;
    ComPtr<IDXGIFactory1> f;
    ComPtr<IDXGIAdapter1> a;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&f))) || FAILED(f->EnumAdapters1(0, &a))) return out;
    ComPtr<IDXGIOutput> o;
    for (UINT i = 0; SUCCEEDED(a->EnumOutputs(i, &o)); ++i, o.Reset()) {
        DXGI_OUTPUT_DESC d;
        o->GetDesc(&d);
        MONITORINFO mi{};
        mi.cbSize = sizeof mi;
        GetMonitorInfoW(d.Monitor, &mi);
        int w = d.DesktopCoordinates.right - d.DesktopCoordinates.left;
        int h = d.DesktopCoordinates.bottom - d.DesktopCoordinates.top;
        std::wstring s = L"Monitor " + std::to_wstring(i + 1) + L" · " + std::to_wstring(w) + L"×" + std::to_wstring(h);
        if (mi.dwFlags & MONITORINFOF_PRIMARY) s += L" · primary";
        out.push_back(s);
    }
    return out;
}
