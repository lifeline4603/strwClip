#include "audio.h"

#include <audioclient.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>

namespace {
enum { kActivationTypeProcessLoopback = 1 };
enum { kLoopbackIncludeTree = 0, kLoopbackExcludeTree = 1 };
struct ProcessLoopbackParams { DWORD targetProcessId; DWORD mode; };
struct ActivationParams { DWORD type; ProcessLoopbackParams loopback; };

const GUID kIIDAgileObject = { 0x94ea2b94, 0xe9cc, 0x49e0, { 0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90 } };
const PROPERTYKEY kPKeyFriendlyName = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 14 };

class ActivateHandler : public IActivateAudioInterfaceCompletionHandler {
public:
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    virtual ~ActivateHandler() { CloseHandle(done); }
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IActivateAudioInterfaceCompletionHandler) || riid == kIIDAgileObject) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    STDMETHODIMP_(ULONG) Release() override { ULONG r = --refs_; if (!r) delete this; return r; }
    STDMETHODIMP ActivateCompleted(IActivateAudioInterfaceAsyncOperation*) override { SetEvent(done); return S_OK; }
private:
    std::atomic<ULONG> refs_{1};
};

using ActivateFn = HRESULT (WINAPI*)(LPCWSTR, REFIID, PROPVARIANT*, IActivateAudioInterfaceCompletionHandler*,
                                    IActivateAudioInterfaceAsyncOperation**);

IAudioClient* activateProcessLoopback(DWORD pid, bool include) {
    static ActivateFn activate = (ActivateFn)(void*)GetProcAddress(LoadLibraryW(L"mmdevapi.dll"), "ActivateAudioInterfaceAsync");
    if (!activate) return nullptr;

    ActivationParams params{ kActivationTypeProcessLoopback, { pid, (DWORD)(include ? kLoopbackIncludeTree : kLoopbackExcludeTree) } };
    PROPVARIANT pv{};
    pv.vt = VT_BLOB;
    pv.blob.cbSize = sizeof params;
    pv.blob.pBlobData = reinterpret_cast<BYTE*>(&params);

    auto* handler = new ActivateHandler();
    IActivateAudioInterfaceAsyncOperation* op = nullptr;
    IAudioClient* client = nullptr;
    if (SUCCEEDED(activate(L"VAD\\Process_Loopback", __uuidof(IAudioClient), &pv, handler, &op))
        && WaitForSingleObject(handler->done, 5000) == WAIT_OBJECT_0) {
        HRESULT hr = E_FAIL;
        IUnknown* unk = nullptr;
        if (SUCCEEDED(op->GetActivateResult(&hr, &unk)) && SUCCEEDED(hr) && unk) {
            unk->QueryInterface(__uuidof(IAudioClient), (void**)&client);
            unk->Release();
        }
    }
    if (op) op->Release();
    handler->Release();
    return client;
}

IAudioClient* activateMic(const std::wstring& id) {
    IMMDeviceEnumerator* en = nullptr;
    IMMDevice* dev = nullptr;
    IAudioClient* client = nullptr;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) {
        HRESULT hr = id.empty() ? en->GetDefaultAudioEndpoint(eCapture, eConsole, &dev) : en->GetDevice(id.c_str(), &dev);
        if (FAILED(hr) && !id.empty()) hr = en->GetDefaultAudioEndpoint(eCapture, eConsole, &dev);
        if (SUCCEEDED(hr)) dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&client);
    }
    if (dev) dev->Release();
    if (en) en->Release();
    return client;
}

class DeviceNotifier : public IMMNotificationClient {
public:
    explicit DeviceNotifier(AudioTrack* t) : track_(t) {
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en_))))
            en_->RegisterEndpointNotificationCallback(this);
    }
    void shutdown() {
        if (en_) { en_->UnregisterEndpointNotificationCallback(this); en_->Release(); en_ = nullptr; }
    }
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient)) { *ppv = this; AddRef(); return S_OK; }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    STDMETHODIMP_(ULONG) Release() override { ULONG r = --refs_; if (!r) delete this; return r; }
    STDMETHODIMP OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override {
        if (flow == eCapture && role == eConsole) track_->requestReopen();
        return S_OK;
    }
    STDMETHODIMP OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
    STDMETHODIMP OnDeviceAdded(LPCWSTR) override { return S_OK; }
    STDMETHODIMP OnDeviceRemoved(LPCWSTR) override { return S_OK; }
    STDMETHODIMP OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }
private:
    virtual ~DeviceNotifier() = default;
    AudioTrack* track_;
    IMMDeviceEnumerator* en_ = nullptr;
    std::atomic<ULONG> refs_{1};
};

}

static constexpr int64_t kRate       = AacEncoder::kSampleRate;
static constexpr int64_t kMixFrames  = kRate * 2;
static constexpr int64_t kMargin     = kRate * 12 / 100;
static constexpr int64_t kMaxCatchUp = kRate * 10;
static constexpr int64_t kTolerance  = kRate / 50;

struct AudioTrack::Capture {
    std::wstring app;
    IAudioClient* client = nullptr;
    IAudioCaptureClient* capture = nullptr;
    HANDLE event = nullptr;
    std::atomic<DWORD> target{0};
    std::atomic<bool> retarget{false};
    DWORD opened = 0;
    int64_t pos = INT64_MIN;
    ULONGLONG lastTry = 0;
    bool announced = false;
};

AudioTrack::AudioTrack(AudioTrackSpec spec, int64_t keepSeconds, int64_t epochQpc)
    : spec_(std::move(spec)), epochQpc_(epochQpc),
      ring_(keepSeconds * kRate / AacEncoder::kFrameSamples + 1),
      mix_((size_t)(kMixFrames * spec_.channels), 0) {
    LARGE_INTEGER f; QueryPerformanceFrequency(&f);
    qpcFreq_ = f.QuadPart;
    size_t n = spec_.kind == AudioTrackSpec::Apps ? spec_.apps.size() : 1;
    for (size_t i = 0; i < n; ++i) {
        caps_.push_back(std::make_unique<Capture>());
        if (spec_.kind == AudioTrackSpec::Apps) caps_.back()->app = spec_.apps[i];
    }
}

AudioTrack::~AudioTrack() { stop(); }

void AudioTrack::start() {
    stop_ = false;
    thread_ = std::thread([this] { run(); });
}

void AudioTrack::stop() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
}

void AudioTrack::setTarget(size_t i, DWORD pid) {
    if (i >= caps_.size()) return;
    if (caps_[i]->target.exchange(pid) != pid) caps_[i]->retarget = true;
}

int64_t AudioTrack::nowSample() const {
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    int64_t d = now.QuadPart - epochQpc_;
    return d / qpcFreq_ * kRate + d % qpcFreq_ * kRate / qpcFreq_;
}

int64_t AudioTrack::qpc100nsToSample(uint64_t t100ns) const {
    int64_t epoch100ns = epochQpc_ / qpcFreq_ * 10'000'000 + epochQpc_ % qpcFreq_ * 10'000'000 / qpcFreq_;
    return ((int64_t)t100ns - epoch100ns) * kRate / 10'000'000;
}

bool AudioTrack::open(Capture& c) {
    const DWORD target = c.target.load();
    c.opened = target;
    switch (spec_.kind) {
        case AudioTrackSpec::Desktop: c.client = activateProcessLoopback(GetCurrentProcessId(), false); break;
        case AudioTrackSpec::Rest:    c.client = activateProcessLoopback(target ? target : GetCurrentProcessId(), false); break;
        case AudioTrackSpec::Apps:
        case AudioTrackSpec::Game:    if (!target) return false;
                                      c.client = activateProcessLoopback(target, true); break;
        case AudioTrackSpec::Mic:     c.client = activateMic(spec_.micDevice); break;
    }
    if (!c.client) return false;

    WAVEFORMATEX fmt{};
    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = (WORD)spec_.channels;
    fmt.nSamplesPerSec = (DWORD)kRate;
    fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = (WORD)(2 * spec_.channels);
    fmt.nAvgBytesPerSec = fmt.nSamplesPerSec * fmt.nBlockAlign;
    DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    if (spec_.kind != AudioTrackSpec::Mic) flags |= AUDCLNT_STREAMFLAGS_LOOPBACK;

    HRESULT hr = c.client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 1'000'000 , 0, &fmt, nullptr);
    if (SUCCEEDED(hr)) hr = c.client->SetEventHandle(c.event);
    if (SUCCEEDED(hr)) hr = c.client->GetService(__uuidof(IAudioCaptureClient), (void**)&c.capture);
    if (SUCCEEDED(hr)) hr = c.client->Start();
    if (FAILED(hr)) {
        printf("[audio] %s: couldn't start capture (0x%08lX)\n", spec_.name.c_str(), (unsigned long)hr);
        close(c);
        return false;
    }
    c.pos = INT64_MIN;
    if (!c.announced || spec_.kind == AudioTrackSpec::Apps || spec_.kind == AudioTrackSpec::Rest || spec_.kind == AudioTrackSpec::Game) {
        switch (spec_.kind) {
            case AudioTrackSpec::Desktop: printf("[audio] %s: capturing all desktop audio\n", spec_.name.c_str()); break;
            case AudioTrackSpec::Rest:    if (target) printf("[audio] %s: capturing everything except %s (pid %lu)\n", spec_.name.c_str(), toUtf8(exeNameOf(target)).c_str(), target);
                                          else        printf("[audio] %s: capturing everything\n", spec_.name.c_str());
                                          break;
            case AudioTrackSpec::Apps:    printf("[audio] %s: capturing %s (pid %lu)\n", spec_.name.c_str(), toUtf8(c.app).c_str(), target); break;
            case AudioTrackSpec::Game:    printf("[audio] %s: capturing the game, %s (pid %lu)\n", spec_.name.c_str(), toUtf8(exeNameOf(target)).c_str(), target); break;
            case AudioTrackSpec::Mic:     printf("[audio] %s: capturing the %s microphone\n", spec_.name.c_str(), spec_.micDevice.empty() ? "default" : "chosen"); break;
        }
    }
    c.announced = true;
    return true;
}

void AudioTrack::close(Capture& c) {
    if (c.client) c.client->Stop();
    if (c.capture) { c.capture->Release(); c.capture = nullptr; }
    if (c.client)  { c.client->Release();  c.client = nullptr; }
}

void AudioTrack::add(Capture& c, const int16_t* pcm, uint32_t frames, int64_t at) {
    if (c.pos != INT64_MIN && at >= c.pos - kTolerance && at <= c.pos + kTolerance) at = c.pos;
    c.pos = at + frames;
    if (!pcm) return;
    const int ch = spec_.channels;
    for (uint32_t i = 0; i < frames; ++i) {
        int64_t s = at + i;
        if (s < encPos_ || s >= encPos_ + kMixFrames) continue;
        int32_t* dst = &mix_[(size_t)(s % kMixFrames) * ch];
        for (int k = 0; k < ch; ++k) dst[k] += pcm[i * ch + k];
    }
}

void AudioTrack::mixUpTo(int64_t target) {
    const int ch = spec_.channels;
    if (target - encPos_ > kMaxCatchUp) {
        const int64_t skip = (target - encPos_) / AacEncoder::kFrameSamples;
        encPos_ += skip * AacEncoder::kFrameSamples;
        aacOut_ += skip;
        std::fill(mix_.begin(), mix_.end(), 0);
        ring_.clear();
    }
    while (encPos_ < target) {
        int64_t start = encPos_ % kMixFrames;
        int64_t n = std::min<int64_t>({ target - encPos_, 4800, kMixFrames - start });
        pcmOut_.resize((size_t)(n * ch));
        int pk = 0;
        int32_t* src = &mix_[(size_t)(start * ch)];
        for (int64_t i = 0; i < n * ch; ++i) {
            int32_t v = std::max(-32768, std::min(32767, src[i]));
            src[i] = 0;
            pcmOut_[(size_t)i] = (int16_t)v;
            int a = v < 0 ? -v : v;
            if (a > pk) pk = a;
        }
        if (pk > statsPeak_.load()) statsPeak_ = pk;
        if (pk > meterPeak_.load()) meterPeak_ = pk;
        aac_.encode(pcmOut_.data(), (size_t)n, [this](std::vector<uint8_t>&& f) {
            Packet p;
            p.data = std::make_shared<const std::vector<uint8_t>>(std::move(f));
            p.frame = aacOut_++;
            p.idr = true;
            ring_.push(std::move(p));
        });
        encPos_ += n;
    }
}

void AudioTrack::run() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (!aac_.init(spec_.channels, spec_.bitrate)) {
        printf("[audio] %s: AAC encoder failed, track disabled\n", spec_.name.c_str());
        CoUninitialize();
        return;
    }
    for (auto& c : caps_) c->event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    DeviceNotifier* notifier = nullptr;
    if (spec_.kind == AudioTrackSpec::Mic && spec_.micDevice.empty()) notifier = new DeviceNotifier(this);

    encPos_ = std::max<int64_t>(0, nowSample() - kMargin);
    aacOut_ = 0;
    {
        int64_t pad = encPos_;
        encPos_ = 0;
        std::fill(mix_.begin(), mix_.end(), 0);
        mixUpTo(pad);
    }

    std::vector<HANDLE> handles;
    std::vector<Capture*> live;
    while (!stop_) {
        const bool reopenAll = reopenAll_.exchange(false);
        handles.clear();
        live.clear();
        const ULONGLONG now = GetTickCount64();
        for (auto& cp : caps_) {
            Capture& c = *cp;
            if (c.client && (reopenAll || (c.retarget.exchange(false) && c.target.load() != c.opened))) close(c);
            if (!c.client && now - c.lastTry >= 2000) { c.lastTry = now; open(c); }
            if (c.client) { handles.push_back(c.event); live.push_back(&c); }
        }

        if (handles.empty()) Sleep(20);
        else WaitForMultipleObjects((DWORD)handles.size(), handles.data(), FALSE, 20);

        for (Capture* cp : live) {
            Capture& c = *cp;
            for (;;) {
                UINT32 next = 0;
                HRESULT hr = c.capture->GetNextPacketSize(&next);
                if (FAILED(hr)) {
                    if (spec_.kind == AudioTrackSpec::Mic) printf("[audio] %s: capture lost (0x%08lX), reconnecting\n", spec_.name.c_str(), (unsigned long)hr);
                    close(c);
                    break;
                }
                if (next == 0) break;
                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                UINT64 devPos = 0, qpc = 0;
                if (FAILED(c.capture->GetBuffer(&data, &frames, &flags, &devPos, &qpc))) { close(c); break; }
                int64_t at = (qpc && !(flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR)) ? qpc100nsToSample(qpc) : nowSample() - frames;
                add(c, (flags & AUDCLNT_BUFFERFLAGS_SILENT) ? nullptr : reinterpret_cast<const int16_t*>(data), frames, at);
                c.capture->ReleaseBuffer(frames);
            }
        }
        mixUpTo(nowSample() - kMargin);
    }
    for (auto& c : caps_) { close(*c); CloseHandle(c->event); c->event = nullptr; }
    if (notifier) { notifier->shutdown(); notifier->Release(); }
    CoUninitialize();
}

AudioEngine::AudioEngine(const Config& cfg, int64_t epochQpc) {
    const int64_t keep = cfg.maxClipSeconds() + 3;
    auto add = [&](AudioTrackSpec s) {
        s.bitrate = cfg.audioBitrate;
        tracks_.push_back(std::make_unique<AudioTrack>(std::move(s), keep, epochQpc));
    };
    if (cfg.audioMode == Config::Desktop) {
        AudioTrackSpec s;
        s.kind = AudioTrackSpec::Desktop;
        s.name = "Desktop";
        add(s);
    } else {
        bool haveRest = false, haveGame = false;
        for (size_t i = 0; i < cfg.tracks.size(); ++i) {
            const auto& t = cfg.tracks[i];
            AudioTrackSpec s;
            s.name = t.name;
            s.configIndex = (int)i;
            if (t.type == AudioTrackSettings::Rest) {
                if (haveRest) continue;
                haveRest = true;
                s.kind = AudioTrackSpec::Rest;
            } else if (t.type == AudioTrackSettings::Game) {
                if (haveGame) continue;
                haveGame = true;
                s.kind = AudioTrackSpec::Game;
            } else {
                if (t.apps.empty()) continue;
                s.kind = AudioTrackSpec::Apps;
                s.apps = t.apps;
            }
            add(s);
        }
    }
    if (cfg.mic) {
        AudioTrackSpec s;
        s.kind = AudioTrackSpec::Mic;
        s.name = "Mic";
        s.configIndex = -2;
        s.channels = 1;
        s.micDevice = cfg.micDevice;
        add(s);
    }
    games_ = cfg.games;
    wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
}

void AudioEngine::resolveTargets() {
    const ProcList pl;
    game_.update(pl, games_);
    AudioTrack* rest = nullptr;
    DWORD excluded = 0;
    int running = 0;
    for (auto& t : tracks_) {
        const auto kind = t->spec().kind;
        if (kind == AudioTrackSpec::Rest) rest = t.get();
        if (kind == AudioTrackSpec::Game) {
            DWORD pid = game_.pid();
            t->setTarget(0, pid);
            if (pid) { if (!excluded) excluded = pid; ++running; }
        }
        if (kind != AudioTrackSpec::Apps) continue;
        for (size_t i = 0; i < t->spec().apps.size(); ++i) {
            DWORD pid = pl.root(t->spec().apps[i]);
            t->setTarget(i, pid);
            if (pid) { if (!excluded) excluded = pid; ++running; }
        }
    }
    if (!rest) return;
    if (running > 1 && !warned_)
        printf("[audio] %s: %d apps of other tracks are running; Windows can leave out only one, so the others are in this track too\n",
               rest->spec().name.c_str(), running);
    warned_ = running > 1;
    rest->setTarget(0, excluded);
}

void AudioEngine::start() {
    stop_ = false;
    resolveTargets();
    for (auto& t : tracks_) t->start();
    watcher_ = std::thread([this] {
        while (WaitForSingleObject(wake_, 2000) == WAIT_TIMEOUT && !stop_) resolveTargets();
    });
}

void AudioEngine::stop() {
    stop_ = true;
    if (wake_) SetEvent(wake_);
    if (watcher_.joinable()) watcher_.join();
    for (auto& t : tracks_) t->stop();
}

std::vector<AudioEngine::Clip> AudioEngine::clip(int64_t f0, int64_t f1, int fps) const {
    const int64_t F = AacEncoder::kFrameSamples, D = AacEncoder::delay();
    const int64_t startSample = f0 * kRate / fps;
    const int64_t endSample = (f1 + 1) * kRate / fps;
    auto floorDiv = [](int64_t a, int64_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); };
    const int64_t kFrom = floorDiv(startSample + D, F) - 1;
    const int64_t kTo = floorDiv(endSample + D + F - 1, F);

    std::vector<Clip> out;
    for (const auto& t : tracks_) {
        Clip c{ t.get(), t->ring().range(std::max<int64_t>(kFrom, 0), kTo), 0 };
        if (c.frames.empty()) continue;
        c.startOffset = c.frames.front().frame * F - D - startSample;
        out.push_back(std::move(c));
    }
    return out;
}

std::string AudioEngine::statsLevels() {
    std::string s;
    for (auto& t : tracks_) {
        float p = t->takeStatsPeak();
        char buf[96];
        if (p < 0.0005f) snprintf(buf, sizeof buf, "%s silent", t->spec().name.c_str());
        else             snprintf(buf, sizeof buf, "%s %.0f dB", t->spec().name.c_str(), 20 * std::log10(p));
        if (!s.empty()) s += ", ";
        s += buf;
    }
    return s.empty() ? "no audio tracks" : s;
}

std::vector<float> AudioEngine::meterLevels() {
    std::vector<float> v;
    for (auto& t : tracks_) v.push_back(t->takeMeterPeak());
    return v;
}

std::vector<std::wstring> runningAudioApps() {
    std::set<std::wstring, bool (*)(const std::wstring&, const std::wstring&)> names(
        [](const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; });
    IMMDeviceEnumerator* en = nullptr;
    IMMDeviceCollection* devs = nullptr;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))
        && SUCCEEDED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &devs))) {
        UINT n = 0;
        devs->GetCount(&n);
        for (UINT i = 0; i < n; ++i) {
            IMMDevice* dev = nullptr;
            IAudioSessionManager2* mgr = nullptr;
            IAudioSessionEnumerator* sessions = nullptr;
            if (SUCCEEDED(devs->Item(i, &dev))
                && SUCCEEDED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, (void**)&mgr))
                && SUCCEEDED(mgr->GetSessionEnumerator(&sessions))) {
                int count = 0;
                sessions->GetCount(&count);
                for (int k = 0; k < count; ++k) {
                    IAudioSessionControl* ctl = nullptr;
                    IAudioSessionControl2* ctl2 = nullptr;
                    DWORD pid = 0;
                    if (SUCCEEDED(sessions->GetSession(k, &ctl)) && SUCCEEDED(ctl->QueryInterface(IID_PPV_ARGS(&ctl2)))
                        && SUCCEEDED(ctl2->GetProcessId(&pid)) && pid && pid != GetCurrentProcessId()) {
                        std::wstring name = exeNameOf(pid);
                        if (!name.empty()) names.insert(name);
                    }
                    if (ctl2) ctl2->Release();
                    if (ctl) ctl->Release();
                }
            }
            if (sessions) sessions->Release();
            if (mgr) mgr->Release();
            if (dev) dev->Release();
        }
    }
    if (devs) devs->Release();
    if (en) en->Release();
    return std::vector<std::wstring>(names.begin(), names.end());
}

std::vector<std::pair<std::wstring, std::wstring>> micDevices() {
    std::vector<std::pair<std::wstring, std::wstring>> out;
    IMMDeviceEnumerator* en = nullptr;
    IMMDeviceCollection* devs = nullptr;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))
        && SUCCEEDED(en->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &devs))) {
        UINT n = 0;
        devs->GetCount(&n);
        for (UINT i = 0; i < n; ++i) {
            IMMDevice* dev = nullptr;
            IPropertyStore* props = nullptr;
            LPWSTR id = nullptr;
            if (SUCCEEDED(devs->Item(i, &dev)) && SUCCEEDED(dev->GetId(&id)) && SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props))) {
                PROPVARIANT pv;
                PropVariantInit(&pv);
                std::wstring name = L"Microphone";
                if (SUCCEEDED(props->GetValue(kPKeyFriendlyName, &pv)) && pv.vt == VT_LPWSTR) name = pv.pwszVal;
                PropVariantClear(&pv);
                out.push_back({ id, name });
            }
            if (id) CoTaskMemFree(id);
            if (props) props->Release();
            if (dev) dev->Release();
        }
    }
    if (devs) devs->Release();
    if (en) en->Release();
    return out;
}
