#include "library.h"
#include "common.h"
#include "decoder.h"
#include "mp4read.h"

#include <d3d11.h>
#include <algorithm>
#include <memory>

namespace {
constexpr int kThumbW = 160;

int64_t unixTime(const FILETIME& ft) {
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return (int64_t)(u.QuadPart / 10000000ULL) - 11644473600LL;
}

bool isClip(const WIN32_FIND_DATAW& d) {
    if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return false;
    const size_t n = wcslen(d.cFileName);
    return n > 4 && _wcsicmp(d.cFileName + n - 4, L".mp4") == 0;
}

void scanDir(const std::wstring& dir, const std::wstring& game, std::vector<ClipEntry>& out, std::vector<std::wstring>* subdirs) {
    WIN32_FIND_DATAW d;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &d);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (d.cFileName[0] == L'.') continue;
        if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (subdirs && !(d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) subdirs->push_back(d.cFileName);
            continue;
        }
        if (!isClip(d)) continue;
        ClipEntry c;
        c.path = dir + L"\\" + d.cFileName;
        c.name = d.cFileName;
        c.game = game;
        c.time = unixTime(d.ftLastWriteTime);
        c.bytes = ((int64_t)d.nFileSizeHigh << 32) | d.nFileSizeLow;
        out.push_back(std::move(c));
    } while (FindNextFileW(h, &d));
    FindClose(h);
}

struct ThumbDecoder {
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    ID3D11Texture2D* staging = nullptr;
    std::unique_ptr<VideoDecoder> dec;
    bool h264 = false;
    int w = 0, h = 0, ow = 0, oh = 0;
    bool failed = false;

    ~ThumbDecoder() {
        dec.reset();
        if (staging) staging->Release();
        if (ctx) ctx->Release();
        if (dev) dev->Release();
    }
    bool make(Mp4Reader& rd, std::vector<uint32_t>& px, int& outW, int& outH) {
        if (failed) return false;
        const auto& v = rd.video();
        if (v.samples.empty() || v.width <= 0 || v.height <= 0) return false;
        if (!dev && FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                                             nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) { failed = true; return false; }
        const int tw = kThumbW, th = (std::max)(2, (int)(kThumbW * (int64_t)v.height / v.width) & ~1);
        if (!dec || h264 != v.h264 || w != v.width || h != v.height || ow != tw || oh != th) {
            dec.reset();
            if (staging) { staging->Release(); staging = nullptr; }
            dec = createDecoder(dev, v.h264, v.width, v.height, tw, th);
            if (!dec) { failed = true; return false; }
            h264 = v.h264; w = v.width; h = v.height; ow = tw; oh = th;
            D3D11_TEXTURE2D_DESC sd{};
            sd.Width = tw; sd.Height = th; sd.MipLevels = 1; sd.ArraySize = 1;
            sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM; sd.SampleDesc.Count = 1;
            sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(dev->CreateTexture2D(&sd, nullptr, &staging))) { dec.reset(); return false; }
        } else {
            dec->reset();
        }
        size_t mid = v.samples.size() / 2, kf = mid;
        while (kf > 0 && !v.samples[kf].sync) --kf;
        std::vector<uint8_t> au;
        if (!rd.readAnnexB(kf, true, au)) return false;
        ID3D11Texture2D* tex = dec->decode(au, true);
        if (!tex) return false;
        ctx->CopyResource(staging, tex);
        D3D11_MAPPED_SUBRESOURCE m;
        if (FAILED(ctx->Map(staging, 0, D3D11_MAP_READ, 0, &m))) return false;
        px.resize((size_t)tw * th);
        for (int y = 0; y < th; ++y) memcpy(&px[(size_t)y * tw], (const uint8_t*)m.pData + (size_t)y * m.RowPitch, (size_t)tw * 4);
        ctx->Unmap(staging, 0);
        outW = tw; outH = th;
        return true;
    }
};
}

static std::wstring lower(std::wstring s) {
    if (!s.empty()) CharLowerBuffW(&s[0], (DWORD)s.size());
    return s;
}

void StarList::load() {
    loaded_ = true;
    FILE* f = _wfopen((exeDir() + L"\\starred.txt").c_str(), L"rb");
    if (!f) return;
    std::string s;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
    fclose(f);
    for (size_t a = 0; a < s.size();) {
        size_t b = s.find('\n', a);
        if (b == std::string::npos) b = s.size();
        std::string line = s.substr(a, b - a);
        while (!line.empty() && line.back() == '\r') line.pop_back();
        a = b + 1;
        if (line.empty()) continue;
        paths_.push_back(fromUtf8(line));
        keys_.insert(lower(paths_.back()));
    }
}

bool StarList::has(const std::wstring& path) {
    if (!loaded_) load();
    return !keys_.empty() && keys_.count(lower(path)) != 0;
}

void StarList::set(const std::wstring& path, bool on) {
    if (has(path) == on) return;
    const std::wstring k = lower(path);
    if (on) { paths_.push_back(path); keys_.insert(k); }
    else {
        keys_.erase(k);
        paths_.erase(std::remove_if(paths_.begin(), paths_.end(), [&](const std::wstring& p) { return lower(p) == k; }), paths_.end());
    }
    const std::wstring file = exeDir() + L"\\starred.txt", tmp = file + L".tmp";
    FILE* f = _wfopen(tmp.c_str(), L"wb");
    if (!f) return;
    bool ok = true;
    for (const auto& p : paths_) { const std::string u = toUtf8(p) + "\r\n"; ok = fwrite(u.data(), 1, u.size(), f) == u.size() && ok; }
    ok = fclose(f) == 0 && ok;
    if (ok) MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING); else DeleteFileW(tmp.c_str());
}

std::wstring ClipLibrary::key(const ClipEntry& c) {
    return c.path + L"|" + std::to_wstring(c.bytes) + L"|" + std::to_wstring(c.time);
}

void ClipLibrary::scan(const std::wstring& clipsDir) {
    std::vector<ClipEntry> list;
    std::vector<std::wstring> subdirs;
    std::wstring root = clipsDir;
    while (!root.empty() && (root.back() == L'\\' || root.back() == L'/')) root.pop_back();
    scanDir(root, L"", list, &subdirs);
    for (const auto& s : subdirs) scanDir(root + L"\\" + s, s, list, nullptr);
    std::sort(list.begin(), list.end(), [](const ClipEntry& a, const ClipEntry& b) { return a.time != b.time ? a.time > b.time : a.path > b.path; });
    clips_ = std::move(list);
    std::lock_guard<std::mutex> lk(m_);
    std::map<std::wstring, Details> keep;
    for (const auto& c : clips_) {
        auto it = details_.find(key(c));
        if (it != details_.end()) keep.emplace(it->first, std::move(it->second));
    }
    details_.swap(keep);
}

ClipLibrary::Details ClipLibrary::details(const ClipEntry& c, HWND notify) {
    const std::wstring k = key(c);
    std::lock_guard<std::mutex> lk(m_);
    notify_ = notify;
    auto it = details_.find(k);
    if (it != details_.end()) return it->second;
    details_[k] = Details{};
    queue_.emplace_back(k, c.path);
    if (!worker_.joinable()) { stop_ = false; worker_ = std::thread([this] { run(); }); }
    cv_.notify_one();
    return {};
}

void ClipLibrary::clear() {
    {
        std::lock_guard<std::mutex> lk(m_);
        stop_ = true;
        queue_.clear();
    }
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
    std::lock_guard<std::mutex> lk(m_);
    details_.clear();
    clips_.clear();
    clips_.shrink_to_fit();
}

void ClipLibrary::run() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    ThumbDecoder td;
    std::unique_lock<std::mutex> lk(m_);
    while (!stop_) {
        if (queue_.empty()) { cv_.wait(lk); continue; }
        auto [k, path] = queue_.back();
        queue_.pop_back();
        lk.unlock();
        Details d;
        d.done = true;
        Mp4Reader rd;
        std::string err;
        if (rd.open(path, err) && !rd.video().samples.empty()) {
            d.seconds = (double)(rd.frameOf(rd.video().samples.size() - 1) + 1) / rd.fps();
            d.width = rd.video().width;
            d.height = rd.video().height;
            d.marks = (int)rd.marks().size();
            auto px = std::make_shared<std::vector<uint32_t>>();
            if (td.make(rd, *px, d.thumbW, d.thumbH)) d.thumb = std::move(px);
        }
        rd.close();
        lk.lock();
        auto it = details_.find(k);
        if (it != details_.end()) {
            d.serial = ++serial_;
            it->second = std::move(d);
            if (notify_) InvalidateRect(notify_, nullptr, FALSE);
        }
    }
}
