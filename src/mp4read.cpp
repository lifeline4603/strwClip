#include "mp4read.h"

#include <algorithm>
#include <cstring>

namespace {

struct In {
    const uint8_t* p;
    size_t n, pos = 0;
    bool bad = false;
    In(const uint8_t* d, size_t len) : p(d), n(len) {}
    uint32_t u8()  { if (pos + 1 > n) { bad = true; return 0; } return p[pos++]; }
    uint32_t u16() { uint32_t a = u8(); return (a << 8) | u8(); }
    uint32_t u24() { uint32_t a = u16(); return (a << 8) | u8(); }
    uint32_t u32() { uint32_t a = u16(); return (a << 16) | u16(); }
    uint64_t u64() { uint64_t a = u32(); return (a << 32) | u32(); }
    void skip(size_t k) { if (pos + k > n) { bad = true; pos = n; } else pos += k; }
};

struct Box { char type[5]; size_t body, end; };

std::vector<Box> children(const uint8_t* d, size_t from, size_t to) {
    std::vector<Box> out;
    size_t pos = from;
    while (pos + 8 <= to) {
        In in(d + pos, to - pos);
        uint64_t size = in.u32();
        Box b{};
        memcpy(b.type, d + pos + 4, 4);
        size_t hdr = 8;
        if (size == 1) { in.skip(4); size = in.u64(); hdr = 16; }
        else if (size == 0) size = to - pos;
        if (size < hdr || pos + size > to) break;
        b.body = pos + hdr;
        b.end = pos + (size_t)size;
        out.push_back(b);
        pos = b.end;
    }
    return out;
}

const Box* find(const std::vector<Box>& v, const char* type) {
    for (const auto& b : v) if (!memcmp(b.type, type, 4)) return &b;
    return nullptr;
}

uint32_t descLen(In& in) {
    uint32_t len = 0;
    for (int i = 0; i < 4; ++i) { uint32_t b = in.u8(); len = (len << 7) | (b & 0x7F); if (!(b & 0x80)) break; }
    return len;
}

}

void Mp4Reader::close() {
    if (f_) { fclose(f_); f_ = nullptr; }
    tracks_.clear();
    marks_.clear();
}

std::vector<const Mp4Reader::Track*> Mp4Reader::audio() const {
    std::vector<const Track*> v;
    for (const auto& t : tracks_) if (!t.video) v.push_back(&t);
    return v;
}

bool Mp4Reader::open(const std::wstring& path, std::string& error) {
    close();
    f_ = _wfopen(path.c_str(), L"rb");
    if (!f_) { error = "can't open the file"; return false; }

    std::vector<uint8_t> moov;
    uint64_t pos = 0;
    for (;;) {
        uint8_t h[16];
        if (_fseeki64(f_, (int64_t)pos, SEEK_SET) || fread(h, 1, 8, f_) != 8) break;
        In in(h, 8);
        uint64_t size = in.u32();
        if (size == 1) { if (fread(h + 8, 1, 8, f_) != 8) break; In in2(h + 8, 8); size = in2.u64(); }
        if (size == 0) break;
        if (!memcmp(h + 4, "moov", 4)) {
            if (size > (256u << 20)) break;
            moov.resize((size_t)size);
            if (_fseeki64(f_, (int64_t)pos, SEEK_SET) || fread(moov.data(), 1, moov.size(), f_) != moov.size()) moov.clear();
            break;
        }
        pos += size;
    }
    if (moov.empty()) { error = "not an MP4 file (no moov)"; close(); return false; }
    const uint8_t* d = moov.data();

    bool haveVideo = false;
    int64_t videoEditTime = 0;
    (void)videoEditTime;
    struct Pending { size_t track; int64_t mediaTime; int64_t emptyLead; uint32_t movieTs; };
    std::vector<Pending> edits;
    uint32_t movieTs = 0;
    for (const Box& top : children(d, 8, moov.size())) {
        if (!memcmp(top.type, "mvhd", 4)) { In in(d + top.body, top.end - top.body); uint32_t v = in.u8(); in.skip(3); in.skip(v == 1 ? 16 : 8); movieTs = in.u32(); }
        if (!memcmp(top.type, "udta", 4)) {
            const auto ud = children(d, top.body, top.end);
            if (const Box* c = find(ud, "chpl")) {
                In in(d + c->body, c->end - c->body);
                in.skip(8);
                const uint32_t n = in.u8();
                for (uint32_t i = 0; i < n && !in.bad; ++i) {
                    const uint64_t t = in.u64();
                    in.skip(in.u8());
                    if (!in.bad) marks_.push_back((int64_t)t);
                }
            }
        }
        if (memcmp(top.type, "trak", 4)) continue;
        auto trak = children(d, top.body, top.end);
        const Box* mdia = find(trak, "mdia");
        if (!mdia) continue;
        auto md = children(d, mdia->body, mdia->end);
        const Box* mdhd = find(md, "mdhd");
        const Box* hdlr = find(md, "hdlr");
        const Box* minf = find(md, "minf");
        if (!mdhd || !hdlr || !minf) continue;
        Track t;
        {   In in(d + mdhd->body, mdhd->end - mdhd->body);
            uint32_t v = in.u8(); in.skip(3); in.skip(v == 1 ? 16 : 8);
            t.timescale = in.u32(); }
        char handler[5] = {};
        memcpy(handler, d + hdlr->body + 8, 4);
        if (strcmp(handler, "vide") && strcmp(handler, "soun")) continue;
        t.video = !strcmp(handler, "vide");
        if (hdlr->body + 24 < hdlr->end) {
            const char* nm = (const char*)d + hdlr->body + 24;
            t.name.assign(nm, strnlen(nm, hdlr->end - hdlr->body - 24));
        }
        const auto mi = children(d, minf->body, minf->end);
        const Box* stbl = find(mi, "stbl");
        if (!stbl) continue;
        auto st = children(d, stbl->body, stbl->end);
        const Box* stsd = find(st, "stsd");
        const Box* stts = find(st, "stts");
        const Box* stsc = find(st, "stsc");
        const Box* stsz = find(st, "stsz");
        const Box* stco = find(st, "stco");
        const Box* co64 = find(st, "co64");
        const Box* stss = find(st, "stss");
        if (!stsd || !stts || !stsc || !stsz || (!stco && !co64)) continue;

        auto entries = children(d, stsd->body + 8, stsd->end);
        if (entries.empty()) continue;
        const Box& se = entries[0];
        if (t.video) {
            if (memcmp(se.type, "hvc1", 4) && memcmp(se.type, "avc1", 4)) { error = "the video isn't HEVC or H.264"; close(); return false; }
            t.h264 = !memcmp(se.type, "avc1", 4);
            In in(d + se.body, se.end - se.body);
            in.skip(24); t.width = (int)in.u16(); t.height = (int)in.u16();
            auto sub = children(d, se.body + 78, se.end);
            if (const Box* c = find(sub, t.h264 ? "avcC" : "hvcC")) {
                In cin(d + c->body, c->end - c->body);
                if (t.h264) {
                    cin.skip(5);
                    uint32_t nsps = cin.u8() & 0x1F;
                    std::vector<uint8_t> sps, pps;
                    for (uint32_t i = 0; i < nsps; ++i) { uint32_t l = cin.u16(); if (i == 0 && cin.pos + l <= cin.n) sps.assign(cin.p + cin.pos, cin.p + cin.pos + l); cin.skip(l); }
                    uint32_t npps = cin.u8();
                    for (uint32_t i = 0; i < npps; ++i) { uint32_t l = cin.u16(); if (i == 0 && cin.pos + l <= cin.n) pps.assign(cin.p + cin.pos, cin.p + cin.pos + l); cin.skip(l); }
                    t.paramSets = { sps, pps };
                } else {
                    cin.skip(22);
                    uint32_t arrays = cin.u8();
                    for (uint32_t a = 0; a < arrays && !cin.bad; ++a) {
                        cin.u8();
                        uint32_t cnt = cin.u16();
                        for (uint32_t i = 0; i < cnt && !cin.bad; ++i) {
                            uint32_t l = cin.u16();
                            if (cin.pos + l <= cin.n) t.paramSets.emplace_back(cin.p + cin.pos, cin.p + cin.pos + l);
                            cin.skip(l);
                        }
                    }
                }
            }
            if (t.paramSets.size() < (t.h264 ? 2u : 3u)) { error = "the video has no parameter sets"; close(); return false; }
        } else {
            if (memcmp(se.type, "mp4a", 4)) continue;
            In in(d + se.body, se.end - se.body);
            in.skip(16); t.channels = (int)in.u16();
            auto sub = children(d, se.body + 28, se.end);
            if (const Box* e = find(sub, "esds")) {
                In ein(d + e->body + 4, e->end - e->body - 4);
                if (ein.u8() == 0x03) {
                    descLen(ein); ein.skip(2);
                    uint32_t flags = ein.u8();
                    if (flags & 0x80) ein.skip(2);
                    if (flags & 0x40) ein.skip(ein.u8());
                    if (flags & 0x20) ein.skip(2);
                    if (ein.u8() == 0x04) {
                        descLen(ein); ein.skip(5); ein.u32(); t.bitrate = (int)ein.u32();
                        if (ein.u8() == 0x05) {
                            uint32_t l = descLen(ein);
                            if (ein.pos + l <= ein.n) t.asc.assign(ein.p + ein.pos, ein.p + ein.pos + l);
                        }
                    }
                }
            }
            if (t.asc.size() < 2) continue;
        }

        std::vector<uint32_t> sizes;
        {   In in(d + stsz->body, stsz->end - stsz->body);
            in.skip(4);
            uint32_t fixed = in.u32(), n = in.u32();
            if (n > 50'000'000) continue;
            sizes.resize(n);
            for (uint32_t i = 0; i < n; ++i) sizes[i] = fixed ? fixed : in.u32();
            if (in.bad) continue; }
        std::vector<uint64_t> chunks;
        {   const Box* b = stco ? stco : co64;
            In in(d + b->body, b->end - b->body);
            in.skip(4);
            uint32_t n = in.u32();
            for (uint32_t i = 0; i < n && !in.bad; ++i) chunks.push_back(stco ? in.u32() : in.u64()); }
        t.samples.resize(sizes.size());
        {   In in(d + stsc->body, stsc->end - stsc->body);
            in.skip(4);
            uint32_t n = in.u32();
            std::vector<std::pair<uint32_t, uint32_t>> runs;
            for (uint32_t i = 0; i < n; ++i) { uint32_t first = in.u32(), per = in.u32(); in.u32(); runs.push_back({ first, per }); }
            size_t s = 0;
            for (size_t r = 0; r < runs.size(); ++r) {
                uint32_t lastChunk = r + 1 < runs.size() ? runs[r + 1].first - 1 : (uint32_t)chunks.size();
                for (uint32_t c = runs[r].first; c <= lastChunk && c >= 1 && c <= chunks.size(); ++c) {
                    uint64_t off = chunks[c - 1];
                    for (uint32_t k = 0; k < runs[r].second && s < sizes.size(); ++k, ++s) {
                        t.samples[s].offset = off;
                        t.samples[s].size = sizes[s];
                        off += sizes[s];
                    }
                }
            }
            if (s != sizes.size()) { error = "broken sample table"; close(); return false; } }
        {   In in(d + stts->body, stts->end - stts->body);
            in.skip(4);
            uint32_t n = in.u32();
            int64_t time = 0;
            size_t s = 0;
            for (uint32_t i = 0; i < n && !in.bad; ++i) {
                uint32_t cnt = in.u32(), delta = in.u32();
                for (uint32_t k = 0; k < cnt && s < t.samples.size(); ++k, ++s) { t.samples[s].time = time; time += delta; }
            } }
        for (auto& s : t.samples) s.sync = !t.video || !stss;
        if (t.video && stss) {
            In in(d + stss->body, stss->end - stss->body);
            in.skip(4);
            uint32_t n = in.u32();
            for (uint32_t i = 0; i < n && !in.bad; ++i) { uint32_t k = in.u32(); if (k >= 1 && k <= t.samples.size()) t.samples[k - 1].sync = true; }
        }

        Pending pe{ tracks_.size(), 0, 0, 0 };
        if (const Box* edts = find(trak, "edts")) {
            const auto ed = children(d, edts->body, edts->end);
            if (const Box* elst = find(ed, "elst")) {
                In in(d + elst->body, elst->end - elst->body);
                uint32_t v = in.u8(); in.skip(3);
                uint32_t n = in.u32();
                for (uint32_t i = 0; i < n && !in.bad; ++i) {
                    int64_t seg = v == 1 ? (int64_t)in.u64() : in.u32();
                    int64_t mt = v == 1 ? (int64_t)in.u64() : (int32_t)in.u32();
                    in.u32();
                    if (mt == -1) pe.emptyLead += seg;
                    else { pe.mediaTime = mt; break; }
                }
            }
        }
        if (t.video) {
            if (haveVideo) continue;
            haveVideo = true;
            videoIndex_ = tracks_.size();
        } else {
            edits.push_back(pe);
        }
        if (t.samples.empty()) continue;
        tracks_.push_back(std::move(t));
    }
    if (!haveVideo || tracks_.empty() || !tracks_[videoIndex_].video) { error = "no video track"; close(); return false; }

    Track& v = tracks_[videoIndex_];
    int64_t delta = v.samples.size() > 1 ? v.samples[1].time - v.samples[0].time : v.timescale / 60;
    if (delta <= 0) delta = 1;
    for (size_t i = 1; i < v.samples.size(); ++i) delta = std::min<int64_t>(delta, std::max<int64_t>(1, v.samples[i].time - v.samples[i - 1].time));
    frameTicks_ = delta;
    fps_ = (int)((v.timescale + delta / 2) / delta);
    if (fps_ < 1) fps_ = 60;
    const int64_t lastFrame = v.samples.empty() ? 0 : v.samples.back().time / frameTicks_;
    for (int64_t& m : marks_) m = std::max<int64_t>(0, std::min<int64_t>(lastFrame, (int64_t)((double)m * fps_ / 1e7 + 0.5)));
    std::sort(marks_.begin(), marks_.end());
    for (const auto& e : edits) {
        if (e.track >= tracks_.size() || tracks_[e.track].video) continue;
        Track& a = tracks_[e.track];
        const int64_t mt = a.timescale ? e.mediaTime * 48000 / a.timescale : 0;
        const int64_t lead = movieTs ? e.emptyLead * 48000 / movieTs : 0;
        a.startOffset = lead - mt;
    }
    return true;
}

bool Mp4Reader::read(const Sample& s, std::vector<uint8_t>& out) {
    out.resize(s.size);
    return f_ && !_fseeki64(f_, (int64_t)s.offset, SEEK_SET) && fread(out.data(), 1, s.size, f_) == s.size;
}

bool Mp4Reader::readAnnexB(size_t i, bool paramSets, std::vector<uint8_t>& out) {
    const Track& v = video();
    std::vector<uint8_t> raw;
    if (i >= v.samples.size() || !read(v.samples[i], raw)) return false;
    out.clear();
    static const uint8_t sc[4] = { 0, 0, 0, 1 };
    if (paramSets)
        for (const auto& ps : v.paramSets) { out.insert(out.end(), sc, sc + 4); out.insert(out.end(), ps.begin(), ps.end()); }
    size_t pos = 0;
    while (pos + 4 <= raw.size()) {
        uint32_t len = (uint32_t)raw[pos] << 24 | (uint32_t)raw[pos + 1] << 16 | (uint32_t)raw[pos + 2] << 8 | raw[pos + 3];
        pos += 4;
        if (len > raw.size() - pos) return false;
        out.insert(out.end(), sc, sc + 4);
        out.insert(out.end(), raw.begin() + (ptrdiff_t)pos, raw.begin() + (ptrdiff_t)(pos + len));
        pos += len;
    }
    return true;
}
