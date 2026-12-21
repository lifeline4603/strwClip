#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#include <d3d11.h>
#include <d3d10.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <mmdeviceapi.h>
#include <audioclient.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <io.h>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "aac.h"
#include "aacdec.h"
#include "common.h"
#include "decoder.h"
#include "encoder.h"
#include "mp4.h"
#include "mp4read.h"
#include "ui.h"
#include "version.h"

using namespace ui;

namespace {

constexpr float kTitle = 32;
constexpr UINT WM_APP_EXPORTED = WM_APP + 1;
// never open dialogs inside frame()
constexpr UINT WM_APP_OPEN_DIALOG = WM_APP + 2;
constexpr UINT WM_APP_CONFIRM_REPLACE = WM_APP + 3;
constexpr int64_t F = AacEncoder::kFrameSamples;

template <class T> void release(T*& p) { if (p) { p->Release(); p = nullptr; } }

int64_t floorDiv(int64_t a, int64_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

std::wstring baseName(const std::wstring& p) {
    size_t s = p.find_last_of(L"\\/");
    return s == std::wstring::npos ? p : p.substr(s + 1);
}
bool exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

std::wstring timeText(double sec, bool fine = true) {
    if (sec < 0) sec = 0;
    int m = (int)(sec / 60);
    double s = sec - m * 60;
    wchar_t b[32];
    if (fine) swprintf(b, 32, L"%d:%05.2f", m, s);
    else swprintf(b, 32, L"%d:%02d", m, (int)s);
    return b;
}

std::wstring sizeText(double bytes) {
    wchar_t b[32];
    if (bytes >= 1e9) swprintf(b, 32, L"%.2f GB", bytes / 1e9);
    else swprintf(b, 32, L"%.1f MB", bytes / 1e6);
    return b;
}

struct Track {
    std::string name;
    int channels = 2, bitrate = 192000;
    int64_t startOffset = 0;
    int64_t pcmStart = 0;
    std::vector<int16_t> pcm;
    std::vector<float> peaks;
    float volume = 1.0f;
    bool muted = false;
    float gain() const { return muted ? 0.0f : volume; }
    float at(int64_t t, int c) const {
        int64_t i = t - pcmStart;
        if (i < 0 || (size_t)((i + 1) * channels) > pcm.size()) return 0;
        return pcm[(size_t)(i * channels + (channels == 1 ? 0 : c))] / 32768.0f;
    }
};

class Player {
public:
    ~Player() { stop(); }
    bool start(const std::vector<std::unique_ptr<Track>>* tracks, int64_t t0) {
        stop();
        tracks_ = tracks;
        t0_ = t0;
        IMMDeviceEnumerator* en = nullptr;
        IMMDevice* dev = nullptr;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) return false;
        HRESULT hr = en->GetDefaultAudioEndpoint(eRender, eConsole, &dev);
        en->Release();
        if (FAILED(hr)) return false;
        hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&client_);
        dev->Release();
        if (FAILED(hr)) return false;
        WAVEFORMATEX wf{};
        wf.wFormatTag = WAVE_FORMAT_PCM; wf.nChannels = 2; wf.nSamplesPerSec = 48000; wf.wBitsPerSample = 16;
        wf.nBlockAlign = 4; wf.nAvgBytesPerSec = 48000 * 4;
        hr = client_->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                 AUDCLNT_STREAMFLAGS_EVENTCALLBACK | 0x80000000  | 0x08000000 ,
                                 400000, 0, &wf, nullptr);
        if (FAILED(hr)) { release(client_); return false; }
        event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        client_->SetEventHandle(event_);
        client_->GetBufferSize(&bufFrames_);
        client_->GetService(IID_PPV_ARGS(&render_));
        client_->GetService(IID_PPV_ARGS(&clock_));
        if (!render_ || !clock_) { stop(); return false; }
        clock_->GetFrequency(&freq_);
        written_ = 0;
        fill();
        client_->Start();
        stop_ = false;
        th_ = std::thread([this] {
            CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            while (!stop_) { WaitForSingleObject(event_, 100); if (!stop_) fill(); }
            CoUninitialize();
        });
        return true;
    }
    void stop() {
        stop_ = true;
        if (event_) SetEvent(event_);
        if (th_.joinable()) th_.join();
        if (client_) client_->Stop();
        release(render_); release(clock_); release(client_);
        if (event_) { CloseHandle(event_); event_ = nullptr; }
    }
    bool running() const { return client_ != nullptr; }
    int64_t now() {
        UINT64 pos = 0, qpc = 0;
        if (!clock_ || FAILED(clock_->GetPosition(&pos, &qpc)) || !freq_) return t0_;
        return t0_ + (int64_t)(pos * 48000 / freq_);
    }

private:
    void fill() {
        UINT32 pad = 0;
        if (FAILED(client_->GetCurrentPadding(&pad))) return;
        UINT32 n = bufFrames_ - pad;
        if (!n) return;
        BYTE* p = nullptr;
        if (FAILED(render_->GetBuffer(n, &p))) return;
        int16_t* out = reinterpret_cast<int16_t*>(p);
        for (UINT32 i = 0; i < n; ++i) {
            const int64_t t = t0_ + written_ + i;
            for (int c = 0; c < 2; ++c) {
                float v = 0;
                for (const auto& tr : *tracks_) { float g = tr->gain(); if (g > 0) v += tr->at(t, c) * g; }
                v = std::max(-1.0f, std::min(1.0f, v));
                out[i * 2 + c] = (int16_t)std::lround(v * 32767);
            }
        }
        render_->ReleaseBuffer(n, 0);
        written_ += n;
    }

    const std::vector<std::unique_ptr<Track>>* tracks_ = nullptr;
    IAudioClient* client_ = nullptr;
    IAudioRenderClient* render_ = nullptr;
    IAudioClock* clock_ = nullptr;
    HANDLE event_ = nullptr;
    UINT32 bufFrames_ = 0;
    UINT64 freq_ = 0;
    int64_t t0_ = 0, written_ = 0;
    std::atomic<bool> stop_{ true };
    std::thread th_;
};

struct ExportJob {
    std::wstring src, dst;
    size_t in = 0, out = 0;
    std::vector<float> gains;
    const std::vector<std::unique_ptr<Track>>* tracks = nullptr;
    std::atomic<float> progress{ 0 };
    std::atomic<bool> cancel{ false };
    bool ok = false;
    bool reencodedHead = false;
    std::string error;
    uint64_t bytes = 0;
};

std::vector<std::pair<size_t, size_t>> nalUnits(const std::vector<uint8_t>& d) {
    std::vector<std::pair<size_t, size_t>> out;
    size_t i = 0, n = d.size(), start = SIZE_MAX;
    while (i + 3 <= n) {
        if (d[i] == 0 && d[i + 1] == 0 && (d[i + 2] == 1 || (i + 4 <= n && d[i + 2] == 0 && d[i + 3] == 1))) {
            size_t sc = d[i + 2] == 1 ? 3 : 4;
            if (start != SIZE_MAX) { size_t e = i; while (e > start && d[e - 1] == 0) --e; out.push_back({ start, e - start }); }
            i += sc;
            start = i;
        } else ++i;
    }
    if (start != SIZE_MAX && start < n) out.push_back({ start, n - start });
    return out;
}

bool sameParamSets(std::vector<std::vector<uint8_t>> a, std::vector<std::vector<uint8_t>> b, bool h264) {
    if (a.size() != b.size()) return false;
    auto clean = [&](std::vector<uint8_t>& n) {
        std::vector<uint8_t> d;
        for (size_t i = 0, zeros = 0; i < n.size(); ++i) {
            if (zeros >= 2 && n[i] == 3) { zeros = 0; continue; }
            zeros = n[i] ? 0 : zeros + 1;
            d.push_back(n[i]);
        }
        const int t = d.empty() ? -1 : h264 ? d[0] & 31 : d[0] >> 1 & 63;
        const size_t level = h264 ? (t == 7 ? 3 : 0) : t == 32 ? 17 : t == 33 ? 14 : 0;
        if (level && level < d.size()) d[level] = 0;
        n = d;
    };
    for (auto& n : a) clean(n);
    for (auto& n : b) clean(n);
    return a == b;
}

void runExport(ExportJob& job) {
    Mp4Reader rd;
    if (!rd.open(job.src, job.error)) return;
    const auto& v = rd.video();
    const int fps = rd.fps();
    const size_t A = job.in, B = job.out;
    size_t G = A;
    while (G > 0 && !v.samples[G].sync) --G;
    size_t N;
    if (v.samples[A].sync) N = A;
    else { N = A + 1; while (N <= B && !v.samples[N].sync) ++N; }
    const int64_t frameA = rd.frameOf(A);

    std::vector<Packet> head;
    while (N > A) {
        head.clear();
        job.reencodedHead = true;
        ID3D11Device* dev = nullptr;
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                                     nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, nullptr))) { job.error = "no D3D11 device"; return; }
        {
            auto dec = createDecoder(dev, v.h264, v.width, v.height, v.width, v.height);
            uint64_t gopBytes = 0;
            size_t gEnd = std::min(N, v.samples.size());
            for (size_t i = G; i < gEnd; ++i) gopBytes += v.samples[i].size;
            double mbps = gopBytes * 8.0 * fps / std::max<size_t>(1, gEnd - G) / 1e6 * 1.3;
            Config cfg;
            cfg.codec = v.h264 ? Config::H264 : Config::HEVC;
            cfg.outWidth = v.width; cfg.outHeight = v.height; cfg.fps = fps; cfg.gopSeconds = 1;
            cfg.bitrateMbps = (int)std::max(8.0, std::min(150.0, mbps));
            auto enc = dec ? createEncoder(dev, (UINT)v.width, (UINT)v.height, cfg) : nullptr;
            if (!dec || !enc) { job.error = "the GPU video decoder/encoder didn't start"; dev->Release(); return; }
            auto sink = [&](Packet p) { head.push_back(std::move(p)); };
            std::vector<uint8_t> au;
            for (size_t i = G; i < N && i <= B && !job.cancel; ++i) {
                if (!rd.readAnnexB(i, v.samples[i].sync, au)) { job.error = "read error"; break; }
                ID3D11Texture2D* tex = dec->decode(au, i >= A);
                if (i < A) continue;
                if (!tex) { job.error = "a frame didn't decode"; break; }
                if (!enc->encode(tex, (UINT)v.width, (UINT)v.height, rd.frameOf(i) - frameA, sink)) { job.error = "a frame didn't encode"; break; }
                job.progress = 0.3f * (float)(i - G + 1) / (float)(N - G);
            }
            enc->flush(sink);
            enc->shutdown();
        }
        dev->Release();
        if (!job.error.empty() || job.cancel) return;
        if (head.empty() || !head.front().idr) { job.error = "re-encoding the cut didn't give a keyframe"; return; }
        // one set of VPS/SPS/PPS per file
        std::vector<std::vector<uint8_t>> ps;
        const auto& d = *head.front().data;
        for (auto [o, l] : nalUnits(d)) {
            int t = v.h264 ? (d[o] & 0x1F) : ((d[o] >> 1) & 0x3F);
            bool isPs = v.h264 ? (t == 7 || t == 8) : (t >= 32 && t <= 34);
            if (isPs) ps.emplace_back(d.begin() + (ptrdiff_t)o, d.begin() + (ptrdiff_t)(o + l));
        }
        if (N > B || sameParamSets(ps, v.paramSets, v.h264)) break;
        printf("[edit] the encoder's headers differ from the clip's: re-encoding the whole cut\n");
        N = B + 1;
    }

    std::vector<Mp4VideoSample> meta;
    for (const auto& p : head) meta.push_back({ p.frame, p.idr });
    for (size_t i = N; i <= B; ++i) meta.push_back({ rd.frameOf(i) - frameA, v.samples[i].sync });
    if (meta.empty()) { job.error = "nothing to save"; return; }
    const size_t headN = head.size();
    const size_t total = meta.size();
    std::atomic<size_t> fetched{ 0 };
    auto getData = [&](size_t i, std::vector<uint8_t>& scratch) -> const std::vector<uint8_t>* {
        size_t f = ++fetched;
        job.progress = 0.3f + 0.7f * std::min(1.0f, f / (2.0f * total));
        if (job.cancel) return nullptr;
        if (i < headN) return head[i].data.get();
        const size_t s = N + (i - headN);
        return rd.readAnnexB(s, v.samples[s].sync, scratch) ? &scratch : nullptr;
    };

    const int64_t startSample = frameA * 48000 / fps;
    const int64_t endSample = (rd.frameOf(B) + 1) * 48000 / fps;
    const auto atracks = rd.audio();
    std::vector<Mp4Audio> audio;
    for (size_t k = 0; k < atracks.size() && k < job.tracks->size(); ++k) {
        const Mp4Reader::Track& at = *atracks[k];
        const Track& tr = *(*job.tracks)[k];
        const float g = job.gains[k];
        Mp4Audio a;
        a.name = at.name;
        a.channels = at.channels;
        a.asc = at.asc;
        a.bitrate = at.bitrate;
        if (std::fabs(g - 1.0f) < 0.005f) {
            int64_t kFrom = std::max<int64_t>(0, floorDiv(startSample - at.startOffset, F) - 1);
            int64_t kTo = std::min<int64_t>((int64_t)at.samples.size(), floorDiv(endSample - at.startOffset + F - 1, F));
            for (int64_t j = kFrom; j < kTo; ++j) {
                auto buf = std::make_shared<std::vector<uint8_t>>();
                if (!rd.read(at.samples[(size_t)j], *buf)) { job.error = "audio read error"; return; }
                Packet p; p.data = buf; p.frame = j;
                a.frames.push_back(std::move(p));
            }
            a.startOffset = at.startOffset + kFrom * F - startSample;
        } else {
            int br = at.bitrate;
            if (br != 96000 && br != 128000 && br != 160000 && br != 192000) br = 192000;
            AacEncoder enc;
            if (!enc.init(at.channels, br)) { job.error = "the AAC encoder didn't start"; return; }
            a.bitrate = br;
            a.asc = enc.audioSpecificConfig();
            const int64_t T0 = startSample - F;
            const int64_t T1 = endSample + 3 * F;
            std::vector<int16_t> pcm;
            const int ch = at.channels;
            pcm.reserve((size_t)(T1 - T0) * ch);
            for (int64_t t = T0; t < T1; ++t)
                for (int c = 0; c < ch; ++c) {
                    float s = tr.at(t, c) * g;
                    pcm.push_back((int16_t)std::lround(std::max(-1.0f, std::min(1.0f, s)) * 32767));
                }
            std::vector<std::vector<uint8_t>> frames;
            enc.encode(pcm.data(), pcm.size() / ch, [&](std::vector<uint8_t>&& f) { frames.push_back(std::move(f)); });
            const int64_t D = AacEncoder::delay();
            const int64_t need = floorDiv(endSample - (T0 - D) + F - 1, F);
            for (int64_t j = 0; j < (int64_t)frames.size() && j < need; ++j) {
                Packet p;
                p.data = std::make_shared<std::vector<uint8_t>>(std::move(frames[(size_t)j]));
                p.frame = j;
                a.frames.push_back(std::move(p));
            }
            a.startOffset = T0 - D - startSample;
        }
        if (!a.frames.empty()) audio.push_back(std::move(a));
    }

    Mp4Video mv{ v.width, v.height, fps, v.h264 };
    for (int64_t m : rd.marks()) if (m >= frameA && m <= rd.frameOf(B)) mv.marks.push_back(m - frameA);
    const std::wstring part = job.dst + L".part";
    if (!writeClipMp4(part, meta, getData, mv, audio, job.error)) {
        if (job.cancel) job.error = "cancelled";
        DeleteFileW(part.c_str());
        return;
    }
    rd.close();
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (GetFileAttributesExW(part.c_str(), GetFileExInfoStandard, &fa)) job.bytes = ((uint64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
    job.progress = 1;
    job.ok = true;
}

class EditorWindow : public Window {
public:
    bool open(const std::wstring& path) {
        if (!hwnd) {
            RECT work;
            SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
            create(L"strwClip Editor", WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU, WS_EX_APPWINDOW, 0, 0, 1180, 820);
            HICON iconBig = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, 32, 32, 0);
            HICON iconSmall = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, 16, 16, 0);
            if (iconBig) SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)iconBig);
            if (iconSmall) SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)iconSmall);
            RECT rc;
            GetWindowRect(hwnd, &rc);
            int w = std::min<int>(rc.right - rc.left, work.right - work.left), h = std::min<int>(rc.bottom - rc.top, work.bottom - work.top);
            SetWindowPos(hwnd, nullptr, work.left + (work.right - work.left - w) / 2, work.top + (work.bottom - work.top - h) / 2, w, h, SWP_NOZORDER);
            DragAcceptFiles(hwnd, TRUE);
            ShowWindow(hwnd, SW_SHOW);
            SetForegroundWindow(hwnd);
        }
        return path.empty() ? true : load(path);
    }

protected:
    LRESULT onMessage(UINT msg, WPARAM wp, LPARAM lp, bool& handled) override {
        switch (msg) {
            case WM_NCHITTEST: {
                POINT p{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
                ScreenToClient(hwnd, &p);
                float x = p.x / scale(), y = p.y / scale();
                if (!IsZoomed(hwnd)) {
                    const float e = 6, W = width(), H = height();
                    const bool l = x < e, r = x >= W - e, t = y < e, b = y >= H - e;
                    if (t && l) { handled = true; return HTTOPLEFT; }
                    if (t && r) { handled = true; return HTTOPRIGHT; }
                    if (b && l) { handled = true; return HTBOTTOMLEFT; }
                    if (b && r) { handled = true; return HTBOTTOMRIGHT; }
                    if (l) { handled = true; return HTLEFT; }
                    if (r) { handled = true; return HTRIGHT; }
                    if (t) { handled = true; return HTTOP; }
                    if (b) { handled = true; return HTBOTTOM; }
                }
                if (y >= 0 && y < kTitle && x < width() - 140) { handled = true; return HTCAPTION; }
                return 0;
            }
            case WM_NCCALCSIZE:
                if (wp) {
                    if (IsZoomed(hwnd)) {
                        auto* p = reinterpret_cast<NCCALCSIZE_PARAMS*>(lp);
                        MONITORINFO mi{}; mi.cbSize = sizeof mi;
                        if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) p->rgrc[0] = mi.rcWork;
                    }
                    handled = true;
                    return 0;
                }
                return 0;
            case WM_GETMINMAXINFO: {
                auto* mm = reinterpret_cast<MINMAXINFO*>(lp);
                MONITORINFO mi{}; mi.cbSize = sizeof mi;
                if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) {
                    mm->ptMaxPosition = { mi.rcWork.left - mi.rcMonitor.left, mi.rcWork.top - mi.rcMonitor.top };
                    mm->ptMaxSize = { mi.rcWork.right - mi.rcWork.left, mi.rcWork.bottom - mi.rcWork.top };
                }
                const float s = scale() > 0 ? scale() : 1.0f;
                mm->ptMinTrackSize = { (LONG)(900 * s), (LONG)((560 + tracks_.size() * 40.0f) * s) };
                handled = true;
                return 0;
            }
            case WM_NCLBUTTONDBLCLK:
                if (wp == HTCAPTION) { toggleMax(); handled = true; }
                return 0;
            case WM_DROPFILES: {
                wchar_t f[MAX_PATH];
                if (DragQueryFileW((HDROP)wp, 0, f, MAX_PATH) && !exporting()) load(f);
                DragFinish((HDROP)wp);
                handled = true;
                return 0;
            }
            case WM_APP_EXPORTED: exportFinished(); handled = true; return 0;
            case WM_APP_OPEN_DIALOG: openDialog(); handled = true; return 0;
            case WM_APP_CONFIRM_REPLACE:
                handled = true;
                if (!exporting() && MessageBoxW(hwnd, L"Replace the original clip with the edited one?\n\nThe original goes to the Recycle Bin.",
                                                L"strwClip Editor", MB_OKCANCEL | MB_ICONQUESTION) == IDOK)
                    startExport(true);
                return 0;
            case WM_TIMER: invalidate(); return 0;
            case WM_CLOSE:
                if (exporting()) { job_->cancel = true; handled = true; closeAfterExport_ = true; }
                return 0;
        }
        return 0;
    }
    void onClosed() override {
        player_.stop();
        if (worker_.joinable()) worker_.join();
        PostQuitMessage(0);
    }

    void frame() override;

private:
    bool load(const std::wstring& path);
    void showFrame(size_t i, bool quick = false);
    void play(bool on);
    void seek(size_t i) { if (playing_) play(false); cur_ = std::min(i, last()); showFrame(cur_); }
    size_t last() const { return rd_.frames() ? (size_t)rd_.frames() - 1 : 0; }
    double timeOf(size_t i) const { return rd_.frames() ? rd_.frameOf(std::min(i, last())) / (double)rd_.fps() : 0; }
    size_t sampleAtTime(double sec) const {
        int64_t f = (int64_t)std::floor(sec * rd_.fps() + 0.5);
        size_t lo = 0, hi = last();
        while (lo < hi) { size_t m = (lo + hi) / 2; if (rd_.frameOf(m) < f) lo = m + 1; else hi = m; }
        return lo;
    }
    void toggleMax() { later([this] { ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE); }); }
    bool exporting() const { return job_ && worker_.joinable() && !jobDone_; }
    void startExport(bool replace);
    void exportFinished();
    void titleBar();
    bool slider(Rect r, float& v, float maxV, bool enabled);
    void timeline(Rect r);
    void closeLater() { PostMessageW(hwnd, WM_CLOSE, 0, 0); }
    void openDialog() {
        IFileOpenDialog* dlg = nullptr;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return;
        COMDLG_FILTERSPEC f[] = { { L"Clips (*.mp4)", L"*.mp4" } };
        dlg->SetFileTypes(1, f);
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->Show(hwnd)) && SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR p = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p))) { std::wstring s = p; CoTaskMemFree(p); load(s); }
            item->Release();
        }
        dlg->Release();
    }

    std::wstring path_;
    Mp4Reader rd_;
    std::vector<std::unique_ptr<Track>> tracks_;
    std::string loadError_;
    uint64_t fileBytes_ = 0;

    ID3D11Device* dev_ = nullptr;
    ID3D11DeviceContext* ctx_ = nullptr;
    ID3D11Texture2D* staging_ = nullptr;
    std::unique_ptr<VideoDecoder> dec_;
    int pw_ = 0, ph_ = 0;
    std::vector<uint32_t> pixels_;
    ID2D1Bitmap* bmp_ = nullptr;
    ID2D1RenderTarget* bmpOwner_ = nullptr;
    bool pixelsNew_ = false;
    int64_t decPos_ = -1;
    size_t cur_ = 0;
    size_t in_ = 0, out_ = 0;
    std::vector<float> wave_;

    Player player_;
    bool playing_ = false;
    LARGE_INTEGER playQpc_{};
    size_t playFrom_ = 0;

    int drag_ = 0;

    std::unique_ptr<ExportJob> job_;
    std::thread worker_;
    std::atomic<bool> jobDone_{ false };
    bool replace_ = false, closeAfterExport_ = false;
    std::wstring message_, messagePath_;
    bool messageError_ = false;

};

bool EditorWindow::load(const std::wstring& path) {
    play(false);
    loadError_.clear();
    message_.clear();
    tracks_.clear();
    wave_.clear();
    dec_.reset();
    release(staging_);
    decPos_ = -1;
    path_ = path;
    if (!rd_.open(path, loadError_)) { invalidate(); return false; }
    const auto& v = rd_.video();
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) fileBytes_ = ((uint64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;

    if (!dev_) {
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                                     nullptr, 0, D3D11_SDK_VERSION, &dev_, nullptr, &ctx_))) { loadError_ = "no Direct3D 11 GPU"; return false; }
        ID3D10Multithread* mt = nullptr;
        if (SUCCEEDED(dev_->QueryInterface(__uuidof(ID3D10Multithread), (void**)&mt))) { mt->SetMultithreadProtected(TRUE); mt->Release(); }
    }
    pw_ = std::min(v.width, 1280) & ~1;
    ph_ = (int)((int64_t)v.height * pw_ / v.width) & ~1;
    dec_ = createDecoder(dev_, v.h264, v.width, v.height, pw_, ph_);
    if (!dec_) { loadError_ = "this GPU can't decode the clip"; rd_.close(); invalidate(); return false; }
    D3D11_TEXTURE2D_DESC sd{};
    sd.Width = (UINT)pw_; sd.Height = (UINT)ph_; sd.MipLevels = 1; sd.ArraySize = 1;
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM; sd.SampleDesc.Count = 1; sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    dev_->CreateTexture2D(&sd, nullptr, &staging_);
    pixels_.assign((size_t)pw_ * ph_, 0xFF000000);
    release(bmp_);

    const int64_t nFrames = rd_.frameOf(last()) + 1;
    wave_.assign((size_t)nFrames, 0);
    for (const auto* at : rd_.audio()) {
        auto t = std::make_unique<Track>();
        t->name = at->name;
        t->channels = at->channels;
        t->bitrate = at->bitrate;
        t->startOffset = at->startOffset;
        t->pcmStart = at->startOffset + 1024;   // Windows' decoder drops the priming frame
        std::vector<std::vector<uint8_t>> frames(at->samples.size());
        for (size_t i = 0; i < frames.size(); ++i) rd_.read(at->samples[i], frames[i]);
        if (!decodeAac(frames, at->asc, at->channels, t->pcm)) printf("[edit] couldn't decode audio track %s\n", at->name.c_str());
        t->peaks.assign((size_t)nFrames, 0);
        const int fps = rd_.fps();
        for (int64_t f = 0; f < nFrames; ++f) {
            float pk = 0;
            for (int64_t s = f * 48000 / fps; s < (f + 1) * 48000 / fps; s += 4)
                for (int c = 0; c < t->channels; ++c) pk = std::max(pk, std::fabs(t->at(s, c)));
            t->peaks[(size_t)f] = pk;
            wave_[(size_t)f] = std::max(wave_[(size_t)f], pk);
        }
        tracks_.push_back(std::move(t));
    }
    in_ = 0;
    out_ = last();
    cur_ = 0;
    showFrame(0);
    std::wstring title = L"strwClip Editor · " + baseName(path);
    SetWindowTextW(hwnd, title.c_str());
    invalidate();
    return true;
}

void EditorWindow::showFrame(size_t i, bool quick) {
    if (!dec_ || i > last()) return;
    if ((int64_t)i == decPos_) return;
    if (quick) {
        size_t kf = i;
        while (kf > 0 && !rd_.video().samples[kf].sync) --kf;
        const size_t cost = (decPos_ >= 0 && (int64_t)i > decPos_ && (int64_t)kf <= decPos_) ? i - (size_t)decPos_ : i - kf + 1;
        if (cost > 8) i = kf;
        if ((int64_t)i == decPos_) return;
    }
    const auto& v = rd_.video();
    size_t from;
    if (decPos_ >= 0 && (int64_t)i > decPos_) {
        from = (size_t)decPos_ + 1;
        for (size_t k = from; k <= i; ++k) if (v.samples[k].sync) from = k;
        if (from != (size_t)decPos_ + 1) dec_->reset();
    } else {
        from = i;
        while (from > 0 && !v.samples[from].sync) --from;
        dec_->reset();
    }
    std::vector<uint8_t> au;
    ID3D11Texture2D* tex = nullptr;
    for (size_t k = from; k <= i; ++k) {
        if (!rd_.readAnnexB(k, v.samples[k].sync, au)) break;
        tex = dec_->decode(au, k == i);
    }
    decPos_ = (int64_t)i;
    if (!tex) printf("[edit] frame %zu: no picture (decoded from %zu)\n", i, from);
    if (!tex || !staging_) return;
    ctx_->CopyResource(staging_, tex);
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ctx_->Map(staging_, 0, D3D11_MAP_READ, 0, &m))) {
        for (int y = 0; y < ph_; ++y) memcpy(&pixels_[(size_t)y * pw_], (const uint8_t*)m.pData + (size_t)y * m.RowPitch, (size_t)pw_ * 4);
        ctx_->Unmap(staging_, 0);
        pixelsNew_ = true;
    }
}

void EditorWindow::play(bool on) {
    if (on == playing_) return;
    playing_ = on;
    if (on) {
        if (cur_ >= out_ || cur_ < in_) cur_ = in_;
        playFrom_ = cur_;
        QueryPerformanceCounter(&playQpc_);
        if (!tracks_.empty()) player_.start(&tracks_, (int64_t)std::llround(timeOf(cur_) * 48000));
        SetTimer(hwnd, 1, 8, nullptr);
    } else {
        player_.stop();
        KillTimer(hwnd, 1);
    }
}

bool EditorWindow::slider(Rect r, float& v, float maxV, bool enabled) {
    const float cy = r.y + r.h / 2;
    Rect bar{ r.x, cy - 2, r.w, 4 };
    fill(bar, col::line, 2);
    const float x = r.x + r.w * std::min(1.0f, v / maxV);
    fill({ r.x, cy - 2, x - r.x, 4 }, enabled ? col::accent : col::line3, 2);
    const float x100 = r.x + r.w * (1.0f / maxV);
    fill({ x100 - 0.5f, cy - 6, 1, 12 }, col::line3);
    const bool hot = enabled && (hovered(r) || pressed(r));
    ellipse(x, cy, hot ? 8.0f : 7.0f, hot ? 8.0f : 7.0f, enabled ? col::white : col::text3);
    if (enabled && pressed(r)) {
        float nv = (mx - r.x) / r.w * maxV;
        if (std::fabs(nv - 1.0f) < 0.04f) nv = 1.0f;
        v = std::max(0.0f, std::min(maxV, nv));
        return true;
    }
    return false;
}

void EditorWindow::timeline(Rect r) {
    const size_t n = last() + 1;
    const double dur = timeOf(last()) + 1.0 / rd_.fps();
    auto xOf = [&](size_t i) { return r.x + (float)(timeOf(i) / dur) * r.w; };
    auto sampleAt = [&](float x) { return sampleAtTime(std::max(0.0f, std::min(1.0f, (x - r.x) / r.w)) * dur); };

    fill(r, col::bg0, 6);
    if (!wave_.empty()) {
        const int cols = (int)r.w;
        for (int c = 0; c < cols; c += 2) {
            size_t f0 = (size_t)((double)c / cols * wave_.size()), f1 = std::max(f0 + 1, (size_t)((double)(c + 2) / cols * wave_.size()));
            float pk = 0;
            for (size_t f = f0; f < f1 && f < wave_.size(); ++f) pk = std::max(pk, wave_[f]);
            float h = std::sqrt(pk) * (r.h - 16) * 0.9f;
            if (h > 0.5f) fill({ r.x + c, r.y + r.h / 2 - h / 2, 1.2f, h }, col::line2);
        }
    }
    for (int s = 0; s <= (int)dur; ++s) {
        bool big = s % 5 == 0;
        float x = r.x + (float)(s / dur) * r.w;
        fill({ x, r.b() - (big ? 8.0f : 4.0f), 1, big ? 8.0f : 4.0f }, col::line3);
    }
    const float xi = xOf(in_), xo = xOf(out_) + r.w / (float)n;
    fill({ r.x, r.y, xi - r.x, r.h }, rgb(0x000000, 0.55f));
    fill({ xo, r.y, r.r() - xo, r.h }, rgb(0x000000, 0.55f));
    fill({ xi, r.y, xo - xi, r.h }, rgb(0xa55b48, 0.16f));
    lineH(xi, xo, r.y + 1, col::accent, 2);
    lineH(xi, xo, r.b() - 1, col::accent, 2);
    Rect hi{ xi - 6, r.y - 4, 12, r.h + 8 }, ho{ xo - 6, r.y - 4, 12, r.h + 8 };
    for (int k = 0; k < 2; ++k) {
        Rect h = k ? ho : hi;
        bool hot = hovered(h) || drag_ == 2 + k;
        fill({ h.x + 3, h.y, 6, h.h }, hot ? col::accentHi : col::accent, 3);
        fill({ h.x + 5.5f, h.y + h.h / 2 - 6, 1, 12 }, col::white);
    }
    for (int64_t m : rd_.marks()) {
        const float x = xOf(sampleAtTime((double)m / rd_.fps()));
        fill({ x - 0.75f, r.y, 1.5f, r.h }, rgb(0xffc428, 0.7f));
        const float tri[] = { x - 0.75f, r.y - 8, x + 9, r.y - 3.5f, x - 0.75f, r.y + 1 };
        polygon(tri, 3, col::warn);
    }
    const float xp = xOf(cur_);
    fill({ xp - 1, r.y - 6, 2, r.h + 12 }, col::white);
    fill({ xp - 5, r.y - 8, 10, 6 }, col::white, 2);

    const bool busy = exporting();
    Rect hit{ r.x - 6, r.y - 10, r.w + 12, r.h + 20 };
    if (!busy && drag_ == 0 && pressed(hit)) {
        if (pressed(hi)) drag_ = 2;
        else if (pressed(ho)) drag_ = 3;
        else drag_ = 1;
        if (playing_) play(false);
    }
    if (drag_) {
        if (!pressed(hit) && !(GetKeyState(VK_LBUTTON) < 0)) { drag_ = 0; showFrame(cur_); }
        else {
            size_t s = sampleAt(mx);
            if (drag_ == 1) {
                for (int64_t m : rd_.marks()) { const size_t k = sampleAtTime((double)m / rd_.fps()); if (std::fabs(xOf(k) - mx) < 5) s = k; }
                cur_ = s; showFrame(cur_, true); }
            if (drag_ == 2) { in_ = std::min(s, out_); cur_ = in_; showFrame(cur_, true); }
            if (drag_ == 3) { out_ = std::max(s, in_); cur_ = out_; showFrame(cur_, true); }
        }
    }
}

void EditorWindow::titleBar() {
    fill({ 4, 6, 2, 20 }, col::accent);
    float x = 12;
    text({ x, 0, 150, kTitle }, L"Strawhat Fanclub", 14, col::white);
    x += textWidth(L"Strawhat Fanclub", 14);
    fill({ x + 9, 15, 10, 3 }, col::white);
    x += 26;
    text({ x, 0, 80, kTitle }, L"strwClip", 14, col::white);
    x += textWidth(L"strwClip", 14) + 10;
    text({ x, 1, 80, kTitle }, L"EDITOR", 11, col::text3, Bold, Left, 0.9f);
    x += 70;
    if (!path_.empty()) text({ x, 0, width() - x - 150, kTitle }, baseName(path_), 12, col::text2);
    Rect mn{ width() - 139, 1, 46, kTitle - 1 }, mx2{ width() - 93, 1, 46, kTitle - 1 }, cl{ width() - 47, 1, 46, kTitle - 1 };
    if (hovered(mn)) fill(mn, col::line);
    icon(mn, ico::minimize, 10, col::text2);
    if (clicked(mn)) ShowWindow(hwnd, SW_MINIMIZE);
    if (hovered(mx2)) fill(mx2, col::line);
    icon(mx2, IsZoomed(hwnd) ? (wchar_t)0xE923 : (wchar_t)0xE922, 10, col::text2);
    if (clicked(mx2)) toggleMax();
    if (hovered(cl)) fill(cl, rgb(0xc42b1c));
    icon(cl, ico::close, 10, hovered(cl) ? col::white : col::text2);
    if (clicked(cl)) closeLater();
}

void EditorWindow::frame() {
    fill({ 0, 0, width(), height() }, col::bg);
    stroke({ 0, 0, width(), height() }, col::line);
    titleBar();

    if (path_.empty() || !loadError_.empty()) {
        float y = height() / 2 - 60;
        logo(width() / 2 - 24, y, 48);
        text({ 0, y + 64, width(), 28 }, loadError_.empty() ? L"Drop a clip here" : L"Couldn’t open the clip", 18, col::text, Semi, Center);
        text({ 0, y + 94, width(), 20 }, loadError_.empty() ? L"or open one" : widen(loadError_), 12, col::text3, Regular, Center);
        if (button({ width() / 2 - 60, y + 128, 120, 32 }, L"Open clip\u2026", Accent, ico::folder)) PostMessageW(hwnd, WM_APP_OPEN_DIALOG, 0, 0);
        return;
    }

    const bool busy = exporting();
    const int fps = rd_.fps();

    bool moved = false;
    auto go = [&](size_t i) { if (playing_) play(false); cur_ = std::min(i, last()); moved = true; };
    for (UINT k : keys) {
        if (busy) break;
        const UINT vk = k & 0xFFFF, mods = k >> 16;
        const size_t step = (mods & MOD_SHIFT) ? (size_t)fps : 1;
        if ((vk == VK_LEFT || vk == VK_RIGHT) && (mods & MOD_CONTROL)) {
            size_t to = cur_;
            for (int64_t m : rd_.marks()) {
                const size_t s = sampleAtTime((double)m / fps);
                if (vk == VK_LEFT && s < cur_) to = s;
                if (vk == VK_RIGHT && s > cur_) { to = s; break; }
            }
            go(to);
        }
        else if (vk == VK_SPACE) { if (moved) { showFrame(cur_); moved = false; } play(!playing_); }
        else if (vk == VK_LEFT) go(cur_ > step ? cur_ - step : 0);
        else if (vk == VK_RIGHT) go(cur_ + step);
        else if (vk == VK_HOME) go(in_);
        else if (vk == VK_END) go(out_);
        else if (vk == 0x49) in_ = std::min(cur_, out_);
        else if (vk == 0x4F) out_ = std::max(cur_, in_);
    }
    if (moved) showFrame(cur_);

    if (playing_) {
        double t;
        if (player_.running()) t = player_.now() / 48000.0;
        else {
            LARGE_INTEGER now, f;
            QueryPerformanceCounter(&now); QueryPerformanceFrequency(&f);
            t = timeOf(playFrom_) + (now.QuadPart - playQpc_.QuadPart) / (double)f.QuadPart;
        }
        size_t s = sampleAtTime(std::max(t, 0.0));
        if (s >= out_ && t >= timeOf(out_)) { cur_ = out_; showFrame(cur_); play(false); }
        else if (s > cur_ || cur_ == playFrom_) { cur_ = std::max(cur_, s); showFrame(cur_); }
    }

    const float pad = 16;
    const float trackRowH = 40;
    const float bottomH = 12 + 48 + 76 + 24 + (float)tracks_.size() * trackRowH + 64 + 10;
    Rect video{ pad, kTitle + 8, width() - 2 * pad, height() - kTitle - 8 - bottomH };

    fill(video, rgb(0x000000), 6);
    {
        float vw = video.w, vh = vw * ph_ / pw_;
        if (vh > video.h) { vh = video.h; vw = vh * pw_ / ph_; }
        Rect vr{ video.x + (video.w - vw) / 2, video.y + (video.h - vh) / 2, vw, vh };
        ID2D1RenderTarget* t = rt();
        if (bmp_ && bmpOwner_ != t) release(bmp_);
        if (!bmp_) {
            D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
            if (SUCCEEDED(t->CreateBitmap(D2D1::SizeU((UINT32)pw_, (UINT32)ph_), pixels_.data(), (UINT32)pw_ * 4, bp, &bmp_))) bmpOwner_ = t;
            pixelsNew_ = false;
        }
        if (bmp_ && pixelsNew_) { bmp_->CopyFromMemory(nullptr, pixels_.data(), (UINT32)pw_ * 4); pixelsNew_ = false; }
        if (bmp_) t->DrawBitmap(bmp_, D2D1::RectF(vr.x, vr.y, vr.r(), vr.b()), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        if (!busy && clicked(video)) play(!playing_);
    }

    float y = video.b() + 12;
    {
        Rect pb{ pad, y, 40, 36 };
        if (button(pb, L"", Accent, playing_ ? ico::pause : ico::play, !busy)) play(!playing_);
        const double sel = timeOf(out_) - timeOf(in_) + 1.0 / fps;
        text({ pad + 52, y, 220, 36 }, timeText(timeOf(cur_)) + L"  /  " + timeText(timeOf(last()) + 1.0 / fps), 14, col::text, Semi);
        float x = pad + 270;
        if (button({ x, y + 2, 32, 32 }, L"", Ghost, (wchar_t)0xE76B, !busy)) seek(cur_ > 0 ? cur_ - 1 : 0);
        if (button({ x + 34, y + 2, 32, 32 }, L"", Ghost, (wchar_t)0xE76C, !busy)) seek(cur_ + 1);
        x += 80;
        if (button({ x, y + 2, 116, 32 }, L"Start here", Normal, 0, !busy)) in_ = std::min(cur_, out_);
        if (button({ x + 122, y + 2, 116, 32 }, L"End here", Normal, 0, !busy)) out_ = std::max(cur_, in_);
        text({ x + 250, y, 400, 36 }, rd_.marks().empty() ? L"I / O keys · Space plays · ← → one frame (Shift: 1 s)" : L"I / O · Space plays · ← → one frame (Shift: 1 s, Ctrl: next mark)", 11, col::text3);
        std::wstring s = L"CLIP " + timeText(timeOf(in_)) + L" → " + timeText(timeOf(out_) + 1.0 / fps) + L"  ·  " + timeText(sel);
        text({ width() - pad - 330, y, 330, 36 }, s, 12, col::accentTx, Semi, Right);
        y += 48;
    }
    timeline({ pad + 6, y + 8, width() - 2 * pad - 12, 50 });
    y += 66 + 10;

    {
        label({ pad, y, 200, 18 }, L"AUDIO TRACKS");
        text({ pad + 110, y, 500, 18 }, tracks_.empty() ? L"none in this clip" : L"each stays its own track · 100% is copied untouched", 11, col::text3);
        y += 24;
        for (size_t k = 0; k < tracks_.size(); ++k) {
            Track& t = *tracks_[k];
            Rect row{ pad, y, width() - 2 * pad, trackRowH - 6 };
            fill(row, col::card, 6);
            text({ row.x + 12, row.y, 40, row.h }, L"A" + std::to_wstring(k + 1), 11, col::text3, Bold);
            text({ row.x + 44, row.y, 150, row.h }, widen(t.name), 13, t.muted ? col::text3 : col::text, Semi);
            Rect mb{ row.x + 196, row.y + 3, 30, row.h - 6 };
            if (iconButton(mb, t.muted ? (wchar_t)0xE74F : ico::volume, t.muted ? col::warn : col::text2, 13) && !busy) t.muted = !t.muted;
            Rect sr{ row.x + 240, row.y, std::min(420.0f, row.w - 400), row.h };
            slider(sr, t.volume, 2.0f, !busy && !t.muted);
            wchar_t pct[16];
            swprintf(pct, 16, L"%d%%", (int)std::lround(t.volume * 100));
            text({ sr.r() + 14, row.y, 60, row.h }, t.muted ? L"muted" : pct, 12, t.muted ? col::warn : col::text2, Semi);
            if (!busy && !t.muted && std::fabs(t.volume - 1.0f) > 0.004f && button({ sr.r() + 70, row.y + 5, 60, row.h - 10 }, L"100%", Ghost)) t.volume = 1.0f;
            const int64_t f = rd_.frameOf(cur_);
            float lv = (f >= 0 && (size_t)f < t.peaks.size()) ? t.peaks[(size_t)f] * t.gain() : 0;
            meter({ row.r() - 130, row.y + row.h / 2 - 3, 116, 6 }, std::min(1.0f, std::sqrt(lv)));
            y += trackRowH;
        }
    }

    {
        Rect bar{ 0, height() - 64, width(), 64 };
        fill(bar, col::panel);
        lineH(0, width(), bar.y, col::line);
        const float by = bar.y + 14;
        if (busy) {
            const float p = job_->progress;
            Rect pr{ pad, by + 12, width() - 2 * pad - 140, 8 };
            fill(pr, col::line, 4);
            fill({ pr.x, pr.y, pr.w * p, pr.h }, col::accent, 4);
            text({ pad, by - 12, 400, 20 }, replace_ ? L"Replacing the clip…" : L"Saving a copy…", 12, col::text2);
            if (button({ width() - pad - 120, by, 120, 36 }, L"Cancel", Normal)) job_->cancel = true;
            SetTimer(hwnd, 2, 50, nullptr);
        } else {
            KillTimer(hwnd, 2);
            uint64_t vb = 0;
            const auto& v = rd_.video();
            for (size_t i = in_; i <= out_ && i < v.samples.size(); ++i) vb += v.samples[i].size;
            double secs = timeOf(out_) - timeOf(in_) + 1.0 / fps;
            for (const auto& t : tracks_) vb += (uint64_t)(t->bitrate / 8.0 * secs);
            if (!message_.empty()) {
                icon({ pad, by, 20, 36 }, messageError_ ? ico::warning : ico::check, 14, messageError_ ? col::warn : col::accentTx);
                text({ pad + 26, by, width() - 2 * pad - 560, 36 }, message_, 12, messageError_ ? col::warn : col::text);
                if (!messagePath_.empty() && button({ width() - pad - 520, by + 2, 118, 32 }, L"Show file", Ghost, ico::folder)) {
                    later([p = messagePath_] { if (PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(p.c_str())) { SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0); ILFree(pidl); } });
                }
            } else {
                text({ pad, by, 500, 36 }, L"New clip " + timeText(secs) + L" · about " + sizeText((double)vb) + L"   (original " + sizeText((double)fileBytes_) + L")", 12, col::text3);
            }
            const bool whole = in_ == 0 && out_ == last();
            bool changed = !whole;
            for (const auto& t : tracks_) if (t->gain() != 1.0f) changed = true;
            if (button({ width() - pad - 390, by, 190, 36 }, L"Replace original", Danger, 0, changed)) {
                PostMessageW(hwnd, WM_APP_CONFIRM_REPLACE, 0, 0);
            }
            if (button({ width() - pad - 190, by, 190, 36 }, L"Save copy", Accent, ico::save, changed)) startExport(false);
        }
    }
}

void EditorWindow::startExport(bool replace) {
    play(false);
    replace_ = replace;
    message_.clear();
    messagePath_.clear();
    job_ = std::make_unique<ExportJob>();
    job_->src = path_;
    job_->in = in_;
    job_->out = out_;
    job_->tracks = &tracks_;
    for (const auto& t : tracks_) job_->gains.push_back(t->gain());
    std::wstring stem = path_.size() > 4 && _wcsicmp(path_.c_str() + path_.size() - 4, L".mp4") == 0 ? path_.substr(0, path_.size() - 4) : path_;
    if (replace) job_->dst = stem + L".editing.mp4";
    else {
        job_->dst = stem + L"_edit.mp4";
        for (int i = 2; exists(job_->dst) || exists(job_->dst + L".part"); ++i) job_->dst = stem + L"_edit" + std::to_wstring(i) + L".mp4";
    }
    jobDone_ = false;
    if (worker_.joinable()) worker_.join();
    HWND h = hwnd;
    ExportJob* j = job_.get();
    worker_ = std::thread([this, j, h] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        runExport(*j);
        CoUninitialize();
        jobDone_ = true;
        PostMessageW(h, WM_APP_EXPORTED, 0, 0);
    });
    invalidate();
}

void EditorWindow::exportFinished() {
    if (worker_.joinable()) worker_.join();
    ExportJob& j = *job_;
    const std::wstring part = j.dst + L".part";
    if (!j.ok) {
        DeleteFileW(part.c_str());
        messageError_ = !j.cancel;
        message_ = j.cancel ? L"Cancelled, nothing was changed" : L"Couldn’t save: " + widen(j.error);
        if (closeAfterExport_) closeLater();
        invalidate();
        return;
    }
    if (!replace_) {
        if (!MoveFileExW(part.c_str(), j.dst.c_str(), 0)) { messageError_ = true; message_ = L"Couldn’t rename the saved file"; DeleteFileW(part.c_str()); }
        else { messageError_ = false; message_ = L"Saved " + baseName(j.dst) + L" · " + sizeText((double)j.bytes); messagePath_ = j.dst; }
    } else {
        const std::wstring orig = path_;
        rd_.close();
        dec_.reset();
        std::wstring from = orig + L'\0';
        SHFILEOPSTRUCTW op{};
        op.hwnd = hwnd;
        op.wFunc = FO_DELETE;
        op.pFrom = from.c_str();
        op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
        const bool binned = SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted && !exists(orig);
        if (!binned) {
            DeleteFileW(part.c_str());
            messageError_ = true;
            message_ = L"Couldn’t move the original to the Recycle Bin (is it open somewhere?), nothing was changed";
            load(orig);
        } else if (!MoveFileExW(part.c_str(), orig.c_str(), 0)) {
            messageError_ = true;
            message_ = L"The original is in the Recycle Bin, but the new clip couldn’t take its name: " + baseName(part);
        } else {
            load(orig);
            messageError_ = false;
            message_ = L"Replaced · " + sizeText((double)j.bytes) + L" · the original is in the Recycle Bin";
            messagePath_ = orig;
        }
    }
    if (closeAfterExport_) closeLater();
    invalidate();
}

}

#ifndef STRWCLIP_EDITOR_TEST
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    if (const wchar_t* log = _wgetenv(L"STRWCLIP_EDIT_LOG"); log && *log) {
        FILE* f;
        _wfreopen_s(&f, log, L"w", stdout);
        setvbuf(stdout, nullptr, _IONBF, 0);
        _dup2(_fileno(stdout), _fileno(stderr));
    }
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring path = argc > 1 ? argv[1] : L"";
    LocalFree(argv);

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ui::init();
    {
        EditorWindow w;
        if (!path.empty()) {
            wchar_t full[MAX_PATH];
            if (GetFullPathNameW(path.c_str(), MAX_PATH, full, nullptr)) path = full;
        }
        w.open(path);
        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    CoUninitialize();
    return 0;
}
#endif
