#include "clipjobs.h"
#include "games.h"
#include "mp4read.h"

#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace {
bool same(const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) == 0; }
bool info(const std::wstring& p, WIN32_FILE_ATTRIBUTE_DATA& d) { return GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &d) != 0; }
int64_t sizeOf(const std::wstring& p) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    return info(p, d) ? ((int64_t)d.nFileSizeHigh << 32) | d.nFileSizeLow : -1;
}
uint64_t ticks(const FILETIME& f) { return ((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime; }
std::wstring queueFile() { return exeDir() + L"\\compress_queue.txt"; }

std::wstring shareDir() {
    wchar_t t[MAX_PATH + 1];
    const DWORD n = GetTempPathW(MAX_PATH + 1, t);
    return (n && n <= MAX_PATH ? std::wstring(t, n) : exeDir() + L"\\") + L"strwClip Discord";
}
void cleanShareDir() {
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    const std::wstring dir = shareDir();
    WIN32_FIND_DATAW d;
    HANDLE h = FindFirstFileW((dir + L"\\strwClip_*.mp4*").c_str(), &d);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (ticks(now) - ticks(d.ftLastWriteTime) > 2 * 864000000000ULL && ticks(now) > ticks(d.ftLastWriteTime))
            DeleteFileW((dir + L"\\" + d.cFileName).c_str());
    } while (FindNextFileW(h, &d));
    FindClose(h);
}
}

struct ClipJobs::Games { GameDetector det; uint64_t at = 0; bool on = false; };

bool recycleFile(const std::wstring& path, HWND owner, bool ask) {
    std::wstring from = path;
    from.push_back(L'\0');
    SHFILEOPSTRUCTW op{};
    op.hwnd = owner;
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    op.fFlags = (FILEOP_FLAGS)(FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI | (ask ? FOF_WANTNUKEWARNING : 0));
    SHFileOperationW(&op);
    return GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;
}

bool copyFileToClipboard(HWND owner, const std::wstring& path) {
    const size_t bytes = sizeof(DROPFILES) + (path.size() + 2) * sizeof(wchar_t);
    HGLOBAL g = GlobalAlloc(GHND, bytes), e = GlobalAlloc(GHND, sizeof(DWORD));
    if (!g || !e) { if (g) GlobalFree(g); if (e) GlobalFree(e); return false; }
    auto* df = static_cast<DROPFILES*>(GlobalLock(g));
    df->pFiles = sizeof(DROPFILES);
    df->fWide = TRUE;
    memcpy(reinterpret_cast<uint8_t*>(df) + sizeof(DROPFILES), path.c_str(), path.size() * sizeof(wchar_t));
    GlobalUnlock(g);
    *static_cast<DWORD*>(GlobalLock(e)) = DROPEFFECT_COPY;
    GlobalUnlock(e);
    bool open = false;
    for (int i = 0; i < 10 && !open; ++i) { open = OpenClipboard(owner) != 0; if (!open) Sleep(20); }
    if (!open) { GlobalFree(g); GlobalFree(e); return false; }
    EmptyClipboard();
    const bool ok = SetClipboardData(CF_HDROP, g) != nullptr;
    if (!ok) GlobalFree(g);
    if (!ok || !SetClipboardData(RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT), e)) GlobalFree(e);
    CloseClipboard();
    return ok;
}

void ClipJobs::start(HWND notify, UINT msg, const Config& cfg) {
    hwnd_ = notify;
    msg_ = msg;
    configure(cfg);
    if (FILE* f = _wfopen(queueFile().c_str(), L"rb")) {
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
            if (!line.empty()) limit_.push_back(fromUtf8(line));
            a = b + 1;
        }
    }
    det_ = new Games;
    stop_ = false;
    th_ = std::thread([this] { run(); });
}

void ClipJobs::stop() {
    {
        std::lock_guard<std::mutex> lk(m_);
        stop_ = true;
        abort_ = true;
    }
    cv_.notify_all();
    if (th_.joinable()) th_.join();
    delete det_;
    det_ = nullptr;
}

void ClipJobs::configure(const Config& cfg) {
    { std::lock_guard<std::mutex> lk(m_); maxMB_ = cfg.maxClipMB; discordMB_ = cfg.discordMB; games_ = cfg.games; }
    cv_.notify_all();
}

void ClipJobs::discord(const std::wstring& path) {
    {
        std::lock_guard<std::mutex> lk(m_);
        if (st_.active && st_.kind == Discord && same(st_.path, path)) return;
        for (const auto& p : discord_) if (same(p, path)) return;
        discord_.push_back(path);
    }
    cv_.notify_all();
}

void ClipJobs::limit(const std::wstring& path) {
    { std::lock_guard<std::mutex> lk(m_); limit_.push_back(path); saveQueue(); }
    cv_.notify_all();
}

void ClipJobs::forget(const std::wstring& path) {
    std::lock_guard<std::mutex> lk(m_);
    auto drop = [&](std::deque<std::wstring>& q) { q.erase(std::remove_if(q.begin(), q.end(), [&](const std::wstring& p) { return same(p, path); }), q.end()); };
    drop(discord_);
    drop(limit_);
    saveQueue();
    if (st_.active && same(st_.path, path)) abort_ = true;
}

ClipJobs::Status ClipJobs::status() const { std::lock_guard<std::mutex> lk(m_); return st_; }

bool ClipJobs::pending(const std::wstring& path, Kind k) const {
    std::lock_guard<std::mutex> lk(m_);
    if (st_.active && st_.kind == k && same(st_.path, path)) return true;
    for (const auto& p : k == Discord ? discord_ : limit_) if (same(p, path)) return true;
    return false;
}

void ClipJobs::saveQueue() {
    if (limit_.empty()) { DeleteFileW(queueFile().c_str()); return; }
    if (FILE* f = _wfopen(queueFile().c_str(), L"wb")) {
        for (const auto& p : limit_) { const std::string s = toUtf8(p) + "\r\n"; fwrite(s.data(), 1, s.size(), f); }
        fclose(f);
    }
}

void ClipJobs::post(Result r) {
    auto* p = new Result(std::move(r));
    if (!PostMessageW(hwnd_, msg_, 0, reinterpret_cast<LPARAM>(p))) delete p;
}

bool ClipJobs::gameRunning() {
    const uint64_t now = GetTickCount64();
    if (det_->at && now - det_->at < 3000) return det_->on;
    std::vector<std::wstring> games;
    { std::lock_guard<std::mutex> lk(m_); games = games_; }
    ProcList pl;
    det_->det.update(pl, games);
    det_->at = now;
    det_->on = det_->det.pid() != 0;
    return det_->on;
}

void ClipJobs::run() {
    canCompress();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    std::unique_lock<std::mutex> lk(m_);
    while (!stop_) {
        abort_ = false;
        Status s;
        s.active = true;
        if (!discord_.empty()) {
            s.kind = Discord;
            s.path = discord_.front();
            discord_.pop_front();
            st_ = s;
            lk.unlock();
            discordOne(s.path);
            lk.lock();
        } else if (!limit_.empty()) {
            s.kind = Limit;
            s.path = limit_.front();
            lk.unlock();
            bool done = false;
            if (!gameRunning()) {
                { std::lock_guard<std::mutex> l2(m_); st_ = s; }
                done = limitOne(s.path);
            }
            lk.lock();
            st_ = Status{};
            auto it = std::find(limit_.begin(), limit_.end(), s.path);
            if (it != limit_.end()) {
                limit_.erase(it);
                if (!done) limit_.push_back(s.path);
                saveQueue();
            }
            if (!done && !stop_ && discord_.empty()) cv_.wait_for(lk, std::chrono::seconds(5), [&] { return stop_ || !discord_.empty(); });
        } else {
            cv_.wait(lk, [&] { return stop_ || !discord_.empty() || !limit_.empty(); });
        }
        st_ = Status{};
    }
    lk.unlock();
    CoUninitialize();
}

void ClipJobs::discordOne(const std::wstring& path) {
    int mb;
    { std::lock_guard<std::mutex> lk(m_); mb = discordMB_; }
    Result r;
    r.kind = Discord;
    r.path = path;
    CompressOptions o;
    o.target = (int64_t)mb * 1000000;
    o.mixAudio = true;
    o.maxFps = 60;

    {
        Mp4Reader rd;
        std::string e;
        const int64_t size = sizeOf(path);
        if (rd.open(path, e) && rd.frames() && rd.video().h264 && rd.audio().size() <= 1 && size <= o.target) {
            r.ok = true;
            r.out = path;
            r.info.bytes = size;
            r.info.fps = rd.fps(); r.info.width = rd.video().width; r.info.height = rd.video().height;
            r.info.seconds = (double)(rd.frameOf((size_t)rd.frames() - 1) + 1) / rd.fps();
            rd.close();
            post(std::move(r));
            return;
        }
    }
    cleanShareDir();
    const std::wstring dir = shareDir();
    CreateDirectoryW(dir.c_str(), nullptr);
    const size_t slash = path.find_last_of(L"\\/");
    std::wstring name = slash == std::wstring::npos ? path : path.substr(slash + 1);
    if (name.size() > 4) name.resize(name.size() - 4);
    if (name.rfind(L"strwClip_", 0) != 0) name = L"strwClip_" + name;
    r.out = dir + L"\\" + name + L".mp4";
    const std::wstring part = r.out + L".part";
    r.ok = compressClip(path, part, o, [&](float p) {
        std::lock_guard<std::mutex> lk(m_);
        st_.progress = p;
        return !abort_;
    }, r.info);
    if (r.ok && !MoveFileExW(part.c_str(), r.out.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        r.out = dir + L"\\" + name + L"_" + std::to_wstring(GetTickCount64()) + L".mp4";
        if (!MoveFileExW(part.c_str(), r.out.c_str(), 0)) { r.ok = false; r.info.error = "couldn't write to the temp folder"; DeleteFileW(part.c_str()); }
    }
    if (abort_) return;
    printf("[discord] %s: %s\n", toUtf8(path).c_str(), r.ok ? "ready" : r.info.error.c_str());
    post(std::move(r));
}

bool ClipJobs::limitOne(const std::wstring& path) {
    int mb;
    { std::lock_guard<std::mutex> lk(m_); mb = maxMB_; }
    Result r;
    r.kind = Limit;
    r.path = path;
    WIN32_FILE_ATTRIBUTE_DATA fa;
    const int64_t target = (int64_t)mb * 1000000;
    if (!mb || !info(path, fa) || sizeOf(path) <= target) { r.skipped = true; post(std::move(r)); return true; }
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | DELETE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);

    CompressOptions o;
    o.target = target;
    {
        Mp4Reader rd;
        std::string e;
        o.h264 = rd.open(path, e) && rd.video().h264;
    }
    const std::wstring part = path + L".part";
    bool interrupted = false;
    r.ok = compressClip(path, part, o, [&](float p) {
        bool other;
        { std::lock_guard<std::mutex> lk(m_); st_.progress = p; other = !discord_.empty(); }
        interrupted = abort_ || other || gameRunning();
        return !interrupted;
    }, r.info);
    if (interrupted && !r.ok) return false;
    if (r.ok) {
        HANDLE f = CreateFileW(part.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (f != INVALID_HANDLE_VALUE) { SetFileTime(f, &fa.ftCreationTime, nullptr, &fa.ftLastWriteTime); CloseHandle(f); }
        if (!recycleFile(path, nullptr, false)) { DeleteFileW(part.c_str()); return false; }
        if (!MoveFileExW(part.c_str(), path.c_str(), 0)) { r.ok = false; r.info.error = "the original is in the Recycle Bin, but the new clip couldn't take its name"; }
    }
    printf("[limit] %s: %s", toUtf8(path).c_str(), r.ok ? "" : r.info.error.c_str());
    if (r.ok) printf("%.1f MB, %dx%d @ %d fps", r.info.bytes / 1e6, r.info.width, r.info.height, r.info.fps);
    printf("\n");
    post(std::move(r));
    return true;
}
