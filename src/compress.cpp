#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>

#include "compress.h"
#include "aac.h"
#include "aacdec.h"
#include "decoder.h"
#include "encoder.h"
#include "mp4.h"
#include "mp4read.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace {
constexpr int64_t F = AacEncoder::kFrameSamples;

struct Plan { int w = 0, h = 0, stride = 1; };

Plan choose(int w, int h, int fps, int stride0, double bps, bool h264) {
    const double need = h264 ? 0.045 : 0.030;
    const int half = (fps / stride0 > 35 && fps % (stride0 * 2) == 0) ? stride0 * 2 : stride0;
    auto size = [&](int hh, int st) {
        Plan p{ w, h, st };
        if (hh < h) { p.h = hh; p.w = std::max(16, (int)std::lround((double)w * hh / h / 16) * 16); }
        return p;
    };
    std::vector<Plan> list = { size(h, stride0) };
    if (h > 1080) list.push_back(size(1080, stride0));
    if (h > 720) { list.push_back(size(720, stride0)); list.push_back(size(720, half)); }
    for (int hh : { 540, 480, 360 }) if (h > hh) list.push_back(size(hh, half));
    for (const Plan& p : list) if ((double)p.w * p.h * fps / p.stride * need <= bps) return p;
    return list.back();
}

bool encodeAac(const std::vector<int16_t>& pcm, int ch, int bitrate, int64_t frames, Mp4Audio& a) {
    AacEncoder enc;
    if (!enc.init(ch, bitrate)) return false;
    a.channels = ch;
    a.bitrate = bitrate;
    a.asc = enc.audioSpecificConfig();
    enc.encode(pcm.data(), pcm.size() / ch, [&](std::vector<uint8_t>&& f) {
        if ((int64_t)a.frames.size() >= frames) return;
        Packet p;
        p.frame = (int64_t)a.frames.size();
        p.data = std::make_shared<std::vector<uint8_t>>(std::move(f));
        a.frames.push_back(std::move(p));
    });
    return !a.frames.empty();
}

bool makeAudio(Mp4Reader& rd, const CompressOptions& o, double seconds, std::vector<Mp4Audio>& out, std::string& error) {
    const auto tracks = rd.audio();
    if (tracks.empty()) return true;
    int64_t bytes = 0;
    for (const auto* t : tracks) for (const auto& s : t->samples) bytes += s.size;
    auto readAll = [&](const Mp4Reader::Track& t, std::vector<std::vector<uint8_t>>& f) {
        f.resize(t.samples.size());
        for (size_t i = 0; i < f.size(); ++i) if (!rd.read(t.samples[i], f[i])) { error = "audio read error"; return false; }
        return true;
    };
    if (!o.mixAudio && bytes <= o.target / 5) {
        for (const auto* t : tracks) {
            std::vector<std::vector<uint8_t>> f;
            if (!readAll(*t, f)) return false;
            Mp4Audio a;
            a.name = t->name; a.channels = t->channels; a.bitrate = t->bitrate; a.asc = t->asc; a.startOffset = t->startOffset;
            for (auto& d : f) {
                Packet p;
                p.frame = (int64_t)a.frames.size();
                p.data = std::make_shared<std::vector<uint8_t>>(std::move(d));
                a.frames.push_back(std::move(p));
            }
            out.push_back(std::move(a));
        }
        return true;
    }
    const int64_t T0 = -F, end = (int64_t)std::ceil(seconds * 48000), n = end + 3 * F - T0;
    const int64_t need = (end - (T0 - AacEncoder::delay()) + F - 1) / F;
    std::vector<float> mix;
    if (o.mixAudio) mix.assign((size_t)n * 2, 0.0f);
    for (const auto* t : tracks) {
        std::vector<std::vector<uint8_t>> f;
        std::vector<int16_t> pcm;
        if (!readAll(*t, f)) return false;
        if (!decodeAac(f, t->asc, t->channels, pcm)) { error = "an audio track didn't decode"; return false; }
        f.clear();
        const int ch = t->channels, outCh = o.mixAudio ? 2 : ch;
        const int64_t start = t->startOffset + F;   // Windows' decoder drops the priming frame
        const int64_t have = (int64_t)pcm.size() / ch;
        std::vector<int16_t> own;
        if (!o.mixAudio) own.assign((size_t)(n * ch), 0);
        for (int64_t i = 0; i < n; ++i) {
            const int64_t k = T0 + i - start;
            if (k < 0 || k >= have) continue;
            for (int c = 0; c < outCh; ++c) {
                const int16_t s = pcm[(size_t)(k * ch + std::min(c, ch - 1))];
                if (o.mixAudio) mix[(size_t)(i * 2 + c)] += s; else own[(size_t)(i * ch + c)] = s;
            }
        }
        if (o.mixAudio) continue;
        Mp4Audio a;
        a.name = t->name;
        a.startOffset = T0 - AacEncoder::delay();
        if (!encodeAac(own, ch, 96000, need, a)) { error = "the AAC encoder didn't start"; return false; }
        out.push_back(std::move(a));
    }
    if (o.mixAudio) {
        std::vector<int16_t> pcm(mix.size());
        for (size_t i = 0; i < mix.size(); ++i) pcm[i] = (int16_t)std::lround(std::max(-32767.0f, std::min(32767.0f, mix[i])));
        Mp4Audio a;
        a.name = "Audio";
        a.startOffset = T0 - AacEncoder::delay();
        const int br = o.target * 8 / std::max(1.0, seconds) > 2.5e6 ? 160000 : 96000;
        if (!encodeAac(pcm, 2, br, need, a)) { error = "the AAC encoder didn't start"; return false; }
        out.push_back(std::move(a));
    }
    return true;
}

bool encodeVideo(Mp4Reader& rd, ID3D11Device* dev, const Plan& p, double bps, bool h264, std::vector<Packet>& out,
                 const std::function<bool(float)>& tick, std::string& error) {
    const auto& v = rd.video();
    auto dec = createDecoder(dev, v.h264, v.width, v.height, p.w, p.h);
    if (!dec) { error = "this GPU can't decode the clip (needs an AMD GPU for now)"; return false; }
    Config cfg;
    cfg.codec = h264 ? Config::H264 : Config::HEVC;
    cfg.outWidth = p.w; cfg.outHeight = p.h;
    cfg.fps = rd.fps() / p.stride;
    cfg.gopSeconds = 2;
    cfg.bitrateBps = (int64_t)bps;
    auto enc = createEncoder(dev, (UINT)p.w, (UINT)p.h, cfg);
    if (!enc) { error = "the GPU video encoder didn't start"; return false; }
    auto sink = [&](Packet k) { out.push_back(std::move(k)); };
    std::vector<uint8_t> au;
    const size_t n = v.samples.size();
    bool ok = true;
    int64_t lastOut = -1;
    for (size_t i = 0; i < n && ok; ++i) {
        const int64_t f = rd.frameOf(i), k = f / p.stride;
        const bool use = k != lastOut;
        if (!rd.readAnnexB(i, v.samples[i].sync, au)) { error = "read error"; ok = false; break; }
        ID3D11Texture2D* tex = dec->decode(au, use);
        if (use) {
            if (!tex) { error = "a frame didn't decode"; ok = false; break; }
            if (!enc->encode(tex, (UINT)p.w, (UINT)p.h, k, sink)) { error = "a frame didn't encode"; ok = false; break; }
            lastOut = k;
        }
        if (!tick((float)(i + 1) / n)) { error = "stopped"; ok = false; }
    }
    if (ok) enc->flush(sink);
    enc->shutdown();
    if (ok && (out.empty() || !out.front().idr)) { error = "the encoder gave no keyframe"; ok = false; }
    return ok;
}
}

bool canCompress() {
    static const bool ok = [] {
        HMODULE m = LoadLibraryExW(L"amfrt64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        return m != nullptr;
    }();
    return ok;
}

bool compressClip(const std::wstring& src, const std::wstring& dst, const CompressOptions& o,
                  const std::function<bool(float)>& tick, CompressResult& r) {
    Mp4Reader rd;
    if (!rd.open(src, r.error)) return false;
    const auto& v = rd.video();
    if (v.samples.empty() || !v.samples[0].sync) { r.error = "the clip doesn't start on a keyframe"; return false; }
    const int fps = rd.fps();
    const int64_t frames = rd.frameOf(v.samples.size() - 1) + 1;
    r.seconds = (double)frames / fps;

    std::vector<Mp4Audio> audio;
    if (!makeAudio(rd, o, r.seconds, audio, r.error)) return false;
    int64_t audioBytes = 0, audioFrames = 0, srcVideo = 0;
    for (const auto& a : audio) { audioFrames += (int64_t)a.frames.size(); for (const auto& p : a.frames) audioBytes += (int64_t)p.data->size(); }
    for (const auto& s : v.samples) srcVideo += s.size;
    const int64_t budget = o.target - audioBytes - (frames + audioFrames) * 9 - 8192;
    if (budget < 0 || budget * 8 / r.seconds < 100000) { r.error = "the clip is too long for this size"; return false; }

    int stride = 1;
    if (o.maxFps > 0) while (stride < fps && (fps / stride > o.maxFps || fps % stride)) ++stride;

    ID3D11Device* dev = nullptr;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                                 nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, nullptr))) { r.error = "no Direct3D 11 GPU"; return false; }

    double room = budget * 8 / r.seconds * 0.95;
    const double cap = std::min(80e6, srcVideo * 8 / r.seconds * (o.h264 && !v.h264 ? 1.5 : 1.0));
    std::vector<Packet> video;
    Plan plan;
    float shown = 0;
    bool ok = false;
    for (int pass = 1; pass <= 5; ++pass) {
        const double bps = std::min(room, cap);
        plan = choose(v.width, v.height, fps, stride, room, o.h264);
        video.clear();
        const float from = shown, to = from + (0.98f - from) * 0.85f;
        if (!encodeVideo(rd, dev, plan, bps, o.h264, video, [&](float p) { shown = from + (to - from) * p; return tick(shown); }, r.error)) break;
        int64_t bytes = 0;
        for (const auto& p : video) bytes += (int64_t)p.data->size();
        printf("[compress] try %d: %dx%d @ %d fps, %.2f Mbit/s -> %.2f of %.2f MB video\n", pass, plan.w, plan.h, fps / plan.stride, bps / 1e6, bytes / 1e6, budget / 1e6);
        if (bytes <= budget) { ok = true; break; }
        room = bps * budget / bytes * 0.95;
    }
    dev->Release();
    if (!ok) { if (r.error.empty()) r.error = "couldn't get the clip under the limit"; return false; }

    Mp4Video mv{ plan.w, plan.h, fps / plan.stride, o.h264 };
    for (int64_t m : rd.marks()) mv.marks.push_back(m / plan.stride);
    if (!writeClipMp4(dst, video, mv, audio, r.error)) { DeleteFileW(dst.c_str()); return false; }
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (GetFileAttributesExW(dst.c_str(), GetFileExInfoStandard, &fa)) r.bytes = ((int64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
    Mp4Reader check;
    std::string e;
    if (r.bytes <= 0 || r.bytes > o.target || !check.open(dst, e) || check.frames() != (int64_t)video.size()) {
        r.error = r.bytes > o.target ? "couldn't get the clip under the limit" : "the new file didn't read back";
        check.close();
        DeleteFileW(dst.c_str());
        return false;
    }
    r.width = plan.w; r.height = plan.h; r.fps = fps / plan.stride;
    tick(1.0f);
    return true;
}
