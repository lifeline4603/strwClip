#include "mp4.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace {

struct Buf {
    std::vector<uint8_t> b;
    std::vector<size_t>  open_;

    void u8(uint32_t v)  { b.push_back((uint8_t)v); }
    void u16(uint32_t v) { u8(v >> 8); u8(v); }
    void u24(uint32_t v) { u8(v >> 16); u16(v & 0xFFFF); }
    void u32(uint32_t v) { u16(v >> 16); u16(v & 0xFFFF); }
    void u64(uint64_t v) { u32((uint32_t)(v >> 32)); u32((uint32_t)v); }
    void cc(const char* s) { for (int i = 0; i < 4; ++i) u8((uint8_t)s[i]); }
    void bytes(const uint8_t* p, size_t n) { b.insert(b.end(), p, p + n); }
    void zeros(size_t n) { b.insert(b.end(), n, 0); }

    void box(const char* type) { open_.push_back(b.size()); u32(0); cc(type); }
    void fullbox(const char* type, uint8_t version, uint32_t flags) { box(type); u8(version); u24(flags); }
    void end() {
        size_t s = open_.back(); open_.pop_back();
        uint32_t size = (uint32_t)(b.size() - s);
        b[s] = (uint8_t)(size >> 24); b[s + 1] = (uint8_t)(size >> 16);
        b[s + 2] = (uint8_t)(size >> 8); b[s + 3] = (uint8_t)size;
    }
    void matrix() {
        const uint32_t m[9] = { 0x00010000, 0, 0, 0, 0x00010000, 0, 0, 0, 0x40000000 };
        for (uint32_t v : m) u32(v);
    }
};

struct Nal { size_t off, len; };

size_t findStartCode(const uint8_t* d, size_t n, size_t from, size_t& scLen) {
    for (size_t k = from; k + 3 <= n; ++k) {
        if (d[k] != 0 || d[k + 1] != 0) continue;
        if (d[k + 2] == 1) { scLen = 3; return k; }
        if (k + 4 <= n && d[k + 2] == 0 && d[k + 3] == 1) { scLen = 4; return k; }
    }
    scLen = 0;
    return n;
}

void splitNals(const std::vector<uint8_t>& pkt, std::vector<Nal>& out) {
    const uint8_t* d = pkt.data();
    const size_t n = pkt.size();
    size_t sc = 0;
    size_t s = findStartCode(d, n, 0, sc);
    while (s < n) {
        size_t begin = s + sc, sc2 = 0;
        size_t next = findStartCode(d, n, begin, sc2);
        size_t end = next;
        while (end > begin && d[end - 1] == 0) --end;
        if (end > begin) out.push_back({ begin, end - begin });
        s = next; sc = sc2;
    }
}

int nalType(const uint8_t* nal, bool h264) { return h264 ? (nal[0] & 0x1F) : ((nal[0] >> 1) & 0x3F); }

enum { NAL_VPS = 32, NAL_SPS = 33, NAL_PPS = 34, NAL_AUD = 35 };
enum { AVC_SPS = 7, AVC_PPS = 8, AVC_AUD = 9 };

int paramSlot(int type, bool h264) {
    if (h264) return type == AVC_SPS ? 1 : type == AVC_PPS ? 2 : -1;
    return (type >= NAL_VPS && type <= NAL_PPS) ? type - NAL_VPS : -1;
}
bool keepInSample(int type, bool h264) { return paramSlot(type, h264) < 0 && type != (h264 ? (int)AVC_AUD : (int)NAL_AUD); }

void writeAvcC(Buf& o, const std::vector<std::vector<uint8_t>>& ps) {
    const auto& sps = ps[1];
    o.box("avcC");
    o.u8(1);
    o.u8(sps[1]); o.u8(sps[2]); o.u8(sps[3]);
    o.u8(0xFF);
    o.u8(0xE1); o.u16((uint32_t)sps.size()); o.bytes(sps.data(), sps.size());
    o.u8(1);    o.u16((uint32_t)ps[2].size()); o.bytes(ps[2].data(), ps[2].size());
    if (sps[1] == 100 || sps[1] == 110 || sps[1] == 122 || sps[1] == 144) {
        o.u8(0xFC | 1); o.u8(0xF8); o.u8(0xF8); o.u8(0);
    }
    o.end();
}

struct BitReader {
    std::vector<uint8_t> d;
    size_t pos = 0;
    bool   bad = false;

    BitReader(const uint8_t* p, size_t n) {
        int zeros = 0;
        for (size_t i = 0; i < n; ++i) {
            if (zeros >= 2 && p[i] == 3) { zeros = 0; continue; }
            zeros = (p[i] == 0) ? zeros + 1 : 0;
            d.push_back(p[i]);
        }
    }
    uint32_t u(int bits) {
        uint32_t v = 0;
        for (int i = 0; i < bits; ++i) {
            if (pos >= d.size() * 8) { bad = true; return 0; }
            v = (v << 1) | ((d[pos >> 3] >> (7 - (pos & 7))) & 1);
            ++pos;
        }
        return v;
    }
    uint64_t u64(int bits) { uint64_t v = 0; for (int i = 0; i < bits; ++i) v = (v << 1) | u(1); return v; }
    uint32_t ue() {
        int lz = 0;
        while (u(1) == 0) { if (bad || ++lz > 31) { bad = true; return 0; } }
        return lz ? ((1u << lz) - 1 + u(lz)) : 0;
    }
};

struct SpsInfo {
    uint32_t profileSpace = 0, tier = 0, profileIdc = 0, compat = 0, levelIdc = 0;
    uint64_t constraints = 0;
    uint32_t maxSubLayersMinus1 = 0, temporalIdNesting = 0;
    uint32_t chromaFormat = 1, bitDepthLumaMinus8 = 0, bitDepthChromaMinus8 = 0;
};

bool parseSps(const uint8_t* nal, size_t len, SpsInfo& s) {
    if (len < 4) return false;
    BitReader br(nal + 2, len - 2);
    br.u(4);
    s.maxSubLayersMinus1 = br.u(3);
    s.temporalIdNesting  = br.u(1);
    s.profileSpace = br.u(2);
    s.tier         = br.u(1);
    s.profileIdc   = br.u(5);
    s.compat       = br.u(32);
    s.constraints  = br.u64(48);
    s.levelIdc     = br.u(8);
    bool subProfile[8] = {}, subLevel[8] = {};
    for (uint32_t i = 0; i < s.maxSubLayersMinus1; ++i) { subProfile[i] = br.u(1); subLevel[i] = br.u(1); }
    if (s.maxSubLayersMinus1 > 0)
        for (uint32_t i = s.maxSubLayersMinus1; i < 8; ++i) br.u(2);
    for (uint32_t i = 0; i < s.maxSubLayersMinus1; ++i) {
        if (subProfile[i]) { br.u(32); br.u(32); br.u(24); }
        if (subLevel[i])   br.u(8);
    }
    br.ue();
    s.chromaFormat = br.ue();
    if (s.chromaFormat == 3) br.u(1);
    br.ue(); br.ue();
    if (br.u(1)) { br.ue(); br.ue(); br.ue(); br.ue(); }
    s.bitDepthLumaMinus8   = br.ue();
    s.bitDepthChromaMinus8 = br.ue();
    return !br.bad;
}

struct Sample { uint32_t size; uint32_t delta; bool sync; };

struct Track {
    bool video = false;
    uint32_t id = 0, timescale = 0;
    std::vector<Sample> samples;
    std::vector<uint32_t> group;
    std::vector<std::pair<uint32_t, int32_t>> edits;
    uint32_t movieDuration = 0;
    const Mp4Audio* audio = nullptr;
    std::vector<uint32_t> chunkFirst;
    std::vector<uint64_t> chunkOffset;
};

struct Span { size_t track; uint32_t first, count; };

std::vector<Span> layout(std::vector<Track>& tracks, uint32_t groups, uint64_t dataStart) {
    std::vector<Span> order;
    std::vector<uint32_t> cursor(tracks.size(), 0);
    uint64_t off = dataStart;
    for (auto& t : tracks) { t.chunkFirst.clear(); t.chunkOffset.clear(); }
    for (uint32_t g = 0; g < groups; ++g) {
        for (size_t ti = 0; ti < tracks.size(); ++ti) {
            Track& t = tracks[ti];
            uint32_t first = cursor[ti], i = first;
            uint64_t bytes = 0;
            while (i < t.samples.size() && t.group[i] <= g) bytes += t.samples[i++].size;
            if (i == first) continue;
            t.chunkFirst.push_back(first);
            t.chunkOffset.push_back(off);
            order.push_back({ ti, first, i - first });
            off += bytes;
            cursor[ti] = i;
        }
    }
    return order;
}

void writeHvcC(Buf& o, const SpsInfo& s, const std::vector<std::vector<uint8_t>>& ps) {
    o.box("hvcC");
    o.u8(1);
    o.u8((s.profileSpace << 6) | (s.tier << 5) | s.profileIdc);
    o.u32(s.compat);
    o.u16((uint32_t)(s.constraints >> 32)); o.u32((uint32_t)s.constraints);
    o.u8(s.levelIdc);
    o.u16(0xF000);
    o.u8(0xFC);
    o.u8(0xFC | s.chromaFormat);
    o.u8(0xF8 | s.bitDepthLumaMinus8);
    o.u8(0xF8 | s.bitDepthChromaMinus8);
    o.u16(0);
    o.u8((0 << 6) | ((s.maxSubLayersMinus1 + 1) << 3) | (s.temporalIdNesting << 2) | 3);
    o.u8(3);
    const int types[3] = { NAL_VPS, NAL_SPS, NAL_PPS };
    for (int i = 0; i < 3; ++i) {
        o.u8(0x80 | types[i]);
        o.u16(1);
        o.u16((uint32_t)ps[i].size());
        o.bytes(ps[i].data(), ps[i].size());
    }
    o.end();
}

void writeEsds(Buf& o, const Mp4Audio& a) {
    const uint32_t ascLen = (uint32_t)a.asc.size();
    const uint32_t decCfgLen = 13 + 2 + ascLen;
    const uint32_t esLen = 3 + 2 + decCfgLen + 3;
    o.fullbox("esds", 0, 0);
    o.u8(0x03); o.u8(esLen); o.u16(0); o.u8(0);
    o.u8(0x04); o.u8(decCfgLen);
    o.u8(0x40);
    o.u8(0x15);
    o.u24(6144 / 8 * a.channels);
    o.u32((uint32_t)a.bitrate); o.u32((uint32_t)a.bitrate);
    o.u8(0x05); o.u8(ascLen); o.bytes(a.asc.data(), ascLen);
    o.u8(0x06); o.u8(1); o.u8(0x02);
    o.end();
}

void writeTrak(Buf& o, const Track& t, const Mp4Video& v, const SpsInfo* sps,
               const std::vector<std::vector<uint8_t>>* ps, uint32_t now, bool co64) {
    uint64_t mediaDur = 0;
    for (const auto& s : t.samples) mediaDur += s.delta;

    o.box("trak");
    o.fullbox("tkhd", 0, 0x3);
    o.u32(now); o.u32(now);
    o.u32(t.id); o.u32(0);
    o.u32(t.movieDuration);
    o.zeros(8);
    o.u16(0); o.u16(0);
    o.u16(t.video ? 0 : 0x0100); o.u16(0);
    o.matrix();
    o.u32(t.video ? (uint32_t)v.width << 16 : 0); o.u32(t.video ? (uint32_t)v.height << 16 : 0);
    o.end();

    if (!t.edits.empty()) {
        o.box("edts");
        o.fullbox("elst", 0, 0); o.u32((uint32_t)t.edits.size());
        for (const auto& e : t.edits) { o.u32(e.first); o.u32((uint32_t)e.second); o.u16(1); o.u16(0); }
        o.end();
        o.end();
    }

    o.box("mdia");
    o.fullbox("mdhd", 0, 0);
    o.u32(now); o.u32(now);
    o.u32(t.timescale); o.u32((uint32_t)mediaDur);
    o.u16(0x55C4); o.u16(0);
    o.end();
    o.fullbox("hdlr", 0, 0);
    o.u32(0); o.cc(t.video ? "vide" : "soun"); o.zeros(12);
    {   std::string name = t.video ? "Video" : t.audio->name;
        o.bytes((const uint8_t*)name.c_str(), name.size() + 1); }
    o.end();

    o.box("minf");
    if (t.video) { o.fullbox("vmhd", 0, 1); o.zeros(8); o.end(); }
    else         { o.fullbox("smhd", 0, 0); o.u16(0); o.u16(0); o.end(); }
    o.box("dinf");
    o.fullbox("dref", 0, 0); o.u32(1);
    o.fullbox("url ", 0, 1); o.end();
    o.end();
    o.end();

    o.box("stbl");
    o.fullbox("stsd", 0, 0); o.u32(1);
    if (t.video) {
        o.box(v.h264 ? "avc1" : "hvc1");
        o.zeros(6); o.u16(1);
        o.zeros(16);
        o.u16((uint32_t)v.width); o.u16((uint32_t)v.height);
        o.u32(0x00480000); o.u32(0x00480000);
        o.u32(0); o.u16(1);
        {   uint8_t comp[32] = {};
            const char* name = v.h264 ? "strwClip H.264" : "strwClip HEVC";
            const size_t len = strlen(name);
            comp[0] = (uint8_t)len;
            memcpy(comp + 1, name, len);
            o.bytes(comp, 32); }
        o.u16(0x0018); o.u16(0xFFFF);
        if (v.h264) writeAvcC(o, *ps); else writeHvcC(o, *sps, *ps);
        o.box("colr"); o.cc("nclx");
        o.u16(1); o.u16(1); o.u16(1); o.u8(0);
        o.end();
        o.end();
    } else {
        o.box("mp4a");
        o.zeros(6); o.u16(1);
        o.zeros(8);
        o.u16((uint32_t)t.audio->channels); o.u16(16);
        o.u16(0); o.u16(0);
        o.u32((uint32_t)t.timescale << 16);
        writeEsds(o, *t.audio);
        o.end();
    }
    o.end();

    {   std::vector<std::pair<uint32_t, uint32_t>> runs;
        for (const auto& s : t.samples) {
            if (!runs.empty() && runs.back().second == s.delta) ++runs.back().first;
            else runs.push_back({ 1, s.delta });
        }
        o.fullbox("stts", 0, 0); o.u32((uint32_t)runs.size());
        for (auto& r : runs) { o.u32(r.first); o.u32(r.second); }
        o.end(); }

    if (t.video) {
        std::vector<uint32_t> sync;
        for (size_t i = 0; i < t.samples.size(); ++i) if (t.samples[i].sync) sync.push_back((uint32_t)i + 1);
        o.fullbox("stss", 0, 0); o.u32((uint32_t)sync.size());
        for (uint32_t s : sync) o.u32(s);
        o.end();
    }

    {   std::vector<std::pair<uint32_t, uint32_t>> runs;
        const size_t nc = t.chunkFirst.size();
        for (size_t c = 0; c < nc; ++c) {
            uint32_t end = (c + 1 < nc) ? t.chunkFirst[c + 1] : (uint32_t)t.samples.size();
            uint32_t count = end - t.chunkFirst[c];
            if (runs.empty() || runs.back().second != count) runs.push_back({ (uint32_t)c + 1, count });
        }
        o.fullbox("stsc", 0, 0); o.u32((uint32_t)runs.size());
        for (auto& r : runs) { o.u32(r.first); o.u32(r.second); o.u32(1); }
        o.end(); }

    o.fullbox("stsz", 0, 0); o.u32(0); o.u32((uint32_t)t.samples.size());
    for (const auto& s : t.samples) o.u32(s.size);
    o.end();

    o.fullbox(co64 ? "co64" : "stco", 0, 0); o.u32((uint32_t)t.chunkOffset.size());
    for (uint64_t off : t.chunkOffset) { if (co64) o.u64(off); else o.u32((uint32_t)off); }
    o.end();

    o.end();
    o.end();
    o.end();
    o.end();
}

std::vector<uint8_t> buildMoov(const std::vector<Track>& tracks, const Mp4Video& v, const SpsInfo& sps,
                               const std::vector<std::vector<uint8_t>>& ps, bool co64) {
    const uint32_t now = (uint32_t)((uint64_t)time(nullptr) + 2082844800ULL);
    Buf o;
    o.box("moov");
    o.fullbox("mvhd", 0, 0);
    o.u32(now); o.u32(now);
    o.u32(tracks[0].timescale); o.u32(tracks[0].movieDuration);
    o.u32(0x00010000); o.u16(0x0100); o.zeros(10);
    o.matrix();
    o.zeros(24);
    o.u32((uint32_t)tracks.size() + 1);
    o.end();
    for (const auto& t : tracks) writeTrak(o, t, v, &sps, &ps, now, co64);
    if (!v.marks.empty()) {
        const size_t n = std::min<size_t>(v.marks.size(), 255);
        o.box("udta");
        o.fullbox("chpl", 1, 0);
        o.u32(0);
        o.u8((uint32_t)n);
        for (size_t i = 0; i < n; ++i) {
            const std::string name = "Mark " + std::to_string(i + 1);
            o.u64((uint64_t)v.marks[i] * 10000000ULL / (uint64_t)v.fps);
            o.u8((uint32_t)name.size());
            o.bytes(reinterpret_cast<const uint8_t*>(name.data()), name.size());
        }
        o.end();
        o.end();
    }
    o.end();
    return o.b;
}

}

bool writeClipMp4(const std::wstring& path, const std::vector<Packet>& pkts, const Mp4Video& video,
                  const std::vector<Mp4Audio>& audio, std::string& error) {
    std::vector<Mp4VideoSample> meta;
    meta.reserve(pkts.size());
    for (const auto& p : pkts) meta.push_back({ p.frame, p.idr });
    auto get = [&](size_t i, std::vector<uint8_t>&) { return pkts[i].data.get(); };
    return writeClipMp4(path, meta, get, video, audio, error);
}

bool writeClipMp4(const std::wstring& path, const std::vector<Mp4VideoSample>& pkts, const Mp4SampleData& getData,
                  const Mp4Video& video, const std::vector<Mp4Audio>& audio, std::string& error) {
    if (pkts.empty()) { error = "no packets"; return false; }
    if (!pkts.front().idr) { error = "clip doesn't start on an IDR"; return false; }

    const uint32_t ts = (uint32_t)video.fps * 1000;
    const bool h264 = video.h264;
    std::vector<Track> tracks(1);
    tracks.reserve(1 + audio.size());   // vt below must stay valid
    Track& vt = tracks[0];
    vt.video = true;
    vt.id = 1;
    vt.timescale = ts;

    std::vector<Nal> nals;
    std::vector<uint8_t> data;
    std::vector<std::vector<uint8_t>> ps(3);
    std::vector<int64_t> gopStart;
    const int64_t f0 = pkts.front().frame;
    for (size_t i = 0; i < pkts.size(); ++i) {
        const std::vector<uint8_t>* dp = getData(i, data);
        if (!dp) { error = "couldn't read a video sample"; return false; }
        const auto& d = *dp;
        nals.clear();
        splitNals(d, nals);
        uint32_t size = 0;
        for (const Nal& n : nals) {
            int t = nalType(&d[n.off], h264);
            int slot = paramSlot(t, h264);
            if (i == 0 && slot >= 0 && ps[slot].empty())
                ps[slot].assign(d.begin() + (ptrdiff_t)n.off, d.begin() + (ptrdiff_t)(n.off + n.len));
            if (keepInSample(t, h264)) size += 4 + (uint32_t)n.len;
        }
        int64_t step = (i + 1 < pkts.size()) ? pkts[i + 1].frame - pkts[i].frame : 1;
        if (step < 1) step = 1;
        if (pkts[i].idr) gopStart.push_back((pkts[i].frame - f0) * 48000 / video.fps);
        vt.samples.push_back({ size, (uint32_t)step * 1000, pkts[i].idr });
        vt.group.push_back((uint32_t)gopStart.size() - 1);
        vt.movieDuration += (uint32_t)step * 1000;
    }
    if ((!h264 && ps[0].empty()) || ps[1].size() < 4 || ps[2].empty()) { error = "first IDR has no parameter sets"; return false; }
    SpsInfo sps;
    if (!h264 && !parseSps(ps[1].data(), ps[1].size(), sps)) { error = "couldn't parse SPS"; return false; }
    const uint32_t groups = (uint32_t)gopStart.size();

    for (const Mp4Audio& a : audio) {
        if (a.frames.empty()) continue;
        Track t;
        t.id = (uint32_t)tracks.size() + 1;
        t.timescale = 48000;
        t.audio = &a;
        uint32_t g = 0;
        for (size_t j = 0; j < a.frames.size(); ++j) {
            int64_t at = a.startOffset + (int64_t)j * 1024;
            while (g + 1 < groups && gopStart[g + 1] <= at) ++g;
            t.samples.push_back({ (uint32_t)a.frames[j].data->size(), 1024, true });
            t.group.push_back(g);
        }
        auto toMovie = [&](int64_t samples) { return (uint32_t)(samples * ts / 48000); };
        const int64_t mediaDur = (int64_t)a.frames.size() * 1024;
        if (a.startOffset <= 0) {
            const int64_t mediaTime = -a.startOffset;
            uint32_t seg = std::min(toMovie(mediaDur - mediaTime), vt.movieDuration);
            t.edits.push_back({ seg, (int32_t)mediaTime });
        } else {
            uint32_t lead = std::min(toMovie(a.startOffset), vt.movieDuration);
            uint32_t seg = std::min(toMovie(mediaDur), vt.movieDuration - lead);
            t.edits.push_back({ lead, -1 });
            t.edits.push_back({ seg, 0 });
        }
        for (const auto& e : t.edits) t.movieDuration += e.first;
        tracks.push_back(std::move(t));
    }

    uint64_t payload = 0;
    for (const auto& t : tracks) for (const auto& s : t.samples) payload += s.size;

    Buf ftyp;
    ftyp.box("ftyp"); ftyp.cc("isom"); ftyp.u32(0x200);
    ftyp.cc("isom"); ftyp.cc("iso2"); ftyp.cc("mp41"); ftyp.cc(h264 ? "avc1" : "hvc1");
    ftyp.end();

    const bool large = payload + 16 > 0xFFFFFFFFULL;
    const uint64_t mdatHeader = large ? 16 : 8;
    layout(tracks, groups, 0);
    const size_t moovSize = buildMoov(tracks, video, sps, ps, large).size();
    const uint64_t dataStart = ftyp.b.size() + moovSize + mdatHeader;
    std::vector<Span> order = layout(tracks, groups, dataStart);
    std::vector<uint8_t> moov = buildMoov(tracks, video, sps, ps, large);

    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) { error = "can't create the file"; return false; }
    std::vector<char> iobuf(4 << 20);
    setvbuf(f, iobuf.data(), _IOFBF, iobuf.size());

    bool ok = fwrite(ftyp.b.data(), 1, ftyp.b.size(), f) == ftyp.b.size()
           && fwrite(moov.data(), 1, moov.size(), f) == moov.size();
    Buf hdr;
    if (large) { hdr.u32(1); hdr.cc("mdat"); hdr.u64(payload + 16); }
    else       { hdr.u32((uint32_t)(payload + 8)); hdr.cc("mdat"); }
    ok = ok && fwrite(hdr.b.data(), 1, hdr.b.size(), f) == hdr.b.size();

    for (const Span& sp : order) {
        if (!ok) break;
        const Track& t = tracks[sp.track];
        for (uint32_t i = sp.first; ok && i < sp.first + sp.count; ++i) {
            if (!t.video) {
                const auto& d = *t.audio->frames[i].data;
                ok = fwrite(d.data(), 1, d.size(), f) == d.size();
                continue;
            }
            const std::vector<uint8_t>* dp = getData(i, data);
            if (!dp) { ok = false; break; }
            const auto& d = *dp;
            nals.clear();
            splitNals(d, nals);
            for (const Nal& n : nals) {
                if (!keepInSample(nalType(&d[n.off], h264), h264)) continue;
                uint8_t len[4] = { (uint8_t)(n.len >> 24), (uint8_t)(n.len >> 16), (uint8_t)(n.len >> 8), (uint8_t)n.len };
                if (fwrite(len, 1, 4, f) != 4 || fwrite(&d[n.off], 1, n.len, f) != n.len) { ok = false; break; }
            }
        }
    }
    if (fclose(f) != 0) ok = false;
    if (!ok) { error = "write failed (disk full?)"; _wremove(path.c_str()); }
    return ok;
}
