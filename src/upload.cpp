#include "upload.h"

#include <shellapi.h>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <functional>
#include <sstream>

namespace {

constexpr size_t kMaxHistory = 10000;
constexpr uint64_t kGameCooldownMs = 20000;

bool fileExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

int64_t fileSize(const std::wstring& p) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &d)) return -1;
    return ((int64_t)d.nFileSizeHigh << 32) | d.nFileSizeLow;
}

std::wstring baseName(const std::wstring& p) {
    size_t s = p.find_last_of(L"\\/");
    return s == std::wstring::npos ? p : p.substr(s + 1);
}

std::wstring quote(const std::wstring& s) { return L"\"" + s + L"\""; }

struct CliResult {
    bool started = false, aborted = false;
    DWORD exit = (DWORD)-1;
    std::string out;
};

CliResult runCli(const std::wstring& cli, const std::wstring& args, const std::function<bool()>& shouldAbort, DWORD timeoutMs) {
    CliResult r;
    SECURITY_ATTRIBUTES sa{ sizeof sa, nullptr, TRUE };
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return r;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);

    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul;   // never wait for a prompt
    si.hStdOutput = wr;
    si.hStdError = wr;
    PROCESS_INFORMATION pi{};
    std::wstring cmd = quote(cli) + L" " + args;
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li);

    BOOL ok = CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW | CREATE_SUSPENDED | BELOW_NORMAL_PRIORITY_CLASS, nullptr, nullptr, &si, &pi);
    CloseHandle(wr);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) {
        r.out = "couldn't start proton-drive.exe (error " + std::to_string(GetLastError()) + ")";
        CloseHandle(rd);
        CloseHandle(job);
        return r;
    }
    r.started = true;
    AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);

    std::thread reader([&] {
        char buf[4096];
        DWORD n;
        while (ReadFile(rd, buf, sizeof buf, &n, nullptr) && n) {
            r.out.append(buf, n);
            if (r.out.size() > 256 * 1024) r.out.erase(0, r.out.size() - 128 * 1024);
        }
    });
    const uint64_t t0 = GetTickCount64();
    while (WaitForSingleObject(pi.hProcess, 500) == WAIT_TIMEOUT) {
        if (shouldAbort && shouldAbort()) { r.aborted = true; break; }
        if (GetTickCount64() - t0 > timeoutMs) { r.out += "\ntimed out"; break; }
    }
    if (WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT) {
        TerminateJobObject(job, 1);
        WaitForSingleObject(pi.hProcess, 5000);
    }
    reader.join();
    GetExitCodeProcess(pi.hProcess, &r.exit);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(rd);
    CloseHandle(job);
    return r;
}

std::wstring cliError(const CliResult& r) {
    if (!r.started) return fromUtf8(r.out);
    if (r.out.find("ENOENT") != std::string::npos) return L"the clip file is missing";
    std::istringstream ss(r.out);
    std::string line;
    while (std::getline(ss, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        size_t a = line.find_first_not_of(" \t");
        if (a == std::string::npos) continue;
        char c = line[a];
        if (c == '{' || c == '[' || c == ']' || c == '}' || c == '=') continue;
        if (line.size() > 160) line = line.substr(0, 157) + "...";
        return fromUtf8(line.substr(a));
    }
    return L"proton-drive.exe failed (exit code " + std::to_wstring((long)r.exit) + L")";
}

long long jsonInt(const std::string& s, const char* key) {
    std::string k = std::string("\"") + key + "\":";
    size_t p = s.find(k);
    return p == std::string::npos ? -1 : atoll(s.c_str() + p + k.size());
}

std::string jsonStr(const std::string& s, const std::string& key, size_t from = 0) {
    std::string k = "\"" + key + "\":\"";
    size_t p = s.find(k, from);
    if (p == std::string::npos) return {};
    p += k.size();
    size_t e = s.find('"', p);
    return e == std::string::npos ? std::string() : s.substr(p, e - p);
}

bool copyToClipboard(const std::wstring& s) {
    for (int i = 0; i < 10; ++i) {
        if (OpenClipboard(nullptr)) {
            EmptyClipboard();
            size_t bytes = (s.size() + 1) * sizeof(wchar_t);
            HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes);
            bool ok = false;
            if (h) {
                memcpy(GlobalLock(h), s.c_str(), bytes);
                GlobalUnlock(h);
                ok = SetClipboardData(CF_UNICODETEXT, h) != nullptr;
                if (!ok) GlobalFree(h);
            }
            CloseClipboard();
            return ok;
        }
        Sleep(50);
    }
    return false;
}

void toRecycleBin(const std::wstring& path) {
    std::wstring from = path;
    from.push_back(L'\0');
    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
    SHFileOperationW(&op);
}

std::wstring queuePath() { return exeDir() + L"\\upload_queue.txt"; }
std::wstring donePath() { return exeDir() + L"\\upload_done.txt"; }

void writeAtomic(const std::wstring& path, const std::string& text) {
    std::wstring tmp = path + L".tmp";
    FILE* f = _wfopen(tmp.c_str(), L"wb");
    if (!f) return;
    bool ok = fwrite(text.data(), 1, text.size(), f) == text.size();
    ok = fclose(f) == 0 && ok;
    if (ok) MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

std::string readFile(const std::wstring& path) {
    std::string s;
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return s;
    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
    fclose(f);
    return s;
}

uint64_t backoffMs(int attempts) {
    static const uint64_t steps[] = { 30000, 120000, 600000, 1800000 };
    return steps[std::min(std::max(attempts, 1), 4) - 1];
}

}

std::wstring findProtonCli(const std::wstring& configured) {
    if (!configured.empty()) return fileExists(configured) ? configured : std::wstring();
    std::vector<std::wstring> c;
    c.push_back(exeDir() + L"\\proton-drive.exe");
    wchar_t buf[MAX_PATH];
    if (SearchPathW(nullptr, L"proton-drive.exe", nullptr, MAX_PATH, buf, nullptr)) c.push_back(buf);
    if (DWORD n = GetEnvironmentVariableW(L"USERPROFILE", buf, MAX_PATH); n && n < MAX_PATH)
        c.push_back(std::wstring(buf) + L"\\Downloads\\proton-drive.exe");
    for (const auto& p : c) if (fileExists(p)) return p;
    return {};
}

Uploader::Uploader() = default;
Uploader::~Uploader() { stop(); }

void Uploader::start(const Config& cfg) {
    if (th_.joinable()) return;
    stop_ = false;
    loadState();
    configure(cfg);
    th_ = std::thread([this] { run(); });
}

void Uploader::stop() {
    {
        std::lock_guard<std::mutex> lk(m_);
        stop_ = true;
        wake_ = true;
    }
    cv_.notify_all();
    if (th_.joinable()) th_.join();
    for (auto& t : side_) if (t.joinable()) t.join();
    side_.clear();
}

void Uploader::configure(const Config& cfg) {
    bool check = false;
    {
        std::lock_guard<std::mutex> lk(m_);
        std::wstring folder = cfg.uploadFolder;
        while (!folder.empty() && (folder.front() == L'/' || folder.front() == L'\\' || folder.front() == L' ')) folder.erase(0, 1);
        while (!folder.empty() && (folder.back() == L'/' || folder.back() == L'\\' || folder.back() == L' ')) folder.pop_back();
        std::replace(folder.begin(), folder.end(), L'\\', L'/');
        if (folder.empty()) folder = L"strwClip";
        if (folder != folder_) okFolders_.clear();
        clipsDir_ = cfg.clipsDir();
        folder_ = folder;
        check = cfg.uploadEnabled && (!enabled_ || cliSetting_ != cfg.protonCli);
        enabled_ = cfg.uploadEnabled;
        pauseGaming_ = cfg.uploadPauseGaming;
        deleteAfter_ = cfg.uploadDeleteLocal;
        games_ = cfg.games;
        cliSetting_ = cfg.protonCli;
        cli_ = findProtonCli(cliSetting_);
        st_.cli = cli_;
        wake_ = true;
    }
    cv_.notify_all();
    if (check) checkAccount();
}

void Uploader::enqueue(const std::wstring& path) {
    {
        std::lock_guard<std::mutex> lk(m_);
        if (!enabled_) return;
        for (const auto& it : queue_) if (_wcsicmp(it.path.c_str(), path.c_str()) == 0) return;
        queue_.push_back({ path, 0 });
        saveQueue();
        wake_ = true;
    }
    printf("[upload] queued %s\n", toUtf8(baseName(path)).c_str());
    cv_.notify_all();
}

std::vector<std::wstring> Uploader::notUploaded(const std::wstring& dir) const {
    std::vector<std::wstring> out;
    std::vector<std::wstring> dirs{ dir };
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
                wcscmp(fd.cFileName, L".") && wcscmp(fd.cFileName, L".."))
                dirs.push_back(dir + L"\\" + fd.cFileName);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::lock_guard<std::mutex> lk(m_);
    auto lower = [](std::wstring s) { if (!s.empty()) CharLowerBuffW(&s[0], (DWORD)s.size()); return s; };
    std::set<std::wstring> known, knownNames;
    for (const auto& d : done_) { known.insert(lower(d.local)); knownNames.insert(lower(baseName(d.remote))); }
    for (const auto& it : queue_) known.insert(lower(it.path));
    for (const auto& d0 : dirs) {
        h = FindFirstFileW((d0 + L"\\*.mp4").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            const std::wstring name = fd.cFileName, full = d0 + L"\\" + name;
            const bool inRoot = &d0 == &dirs[0];
            if (!known.count(lower(full)) && !(inRoot && knownNames.count(lower(name)))) out.push_back(full);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::sort(out.begin(), out.end(), [](const std::wstring& a, const std::wstring& b) { return baseName(a) < baseName(b); });
    return out;
}

int Uploader::enqueueAll(const std::vector<std::wstring>& paths) {
    int n = 0;
    {
        std::lock_guard<std::mutex> lk(m_);
        if (!enabled_) return 0;
        for (const auto& p : paths) {
            bool dup = false;
            for (const auto& it : queue_) if (_wcsicmp(it.path.c_str(), p.c_str()) == 0) { dup = true; break; }
            if (!dup) { queue_.push_back({ p, 0 }); ++n; }
        }
        if (n) saveQueue();
        wake_ = true;
    }
    if (n) printf("[upload] queued %d existing clip(s)\n", n);
    cv_.notify_all();
    return n;
}

void Uploader::retryNow() {
    {
        std::lock_guard<std::mutex> lk(m_);
        retryAt_ = 0;
        wake_ = true;
    }
    cv_.notify_all();
}

void Uploader::setPaused(bool p) {
    manualPause_ = p;
    {
        std::lock_guard<std::mutex> lk(m_);
        wake_ = true;
    }
    cv_.notify_all();
}

Uploader::Status Uploader::status() const {
    std::lock_guard<std::mutex> lk(m_);
    Status s = st_;
    s.queued = (int)queue_.size();
    s.recent.assign(done_.begin(), done_.begin() + std::min<size_t>(done_.size(), 8));
    if (s.state == Status::Waiting) {
        uint64_t now = GetTickCount64();
        s.retryInSec = retryAt_ > now ? (int)((retryAt_ - now + 999) / 1000) : 0;
    }
    return s;
}

std::wstring Uploader::remoteFolder() const { return L"/my-files/" + folder_; }

void Uploader::loadState() {
    std::lock_guard<std::mutex> lk(m_);
    queue_.clear();
    done_.clear();
    std::istringstream q(readFile(queuePath()));
    std::string line;
    while (std::getline(q, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t tab = line.find('\t');
        if (tab == std::string::npos) continue;
        queue_.push_back({ fromUtf8(line.substr(tab + 1)), atoi(line.c_str()) });
    }
    std::istringstream d(readFile(donePath()));
    while (std::getline(d, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::vector<std::string> f;
        std::stringstream ss(line);
        std::string x;
        while (std::getline(ss, x, '\t')) f.push_back(x);
        if (f.size() < 4) continue;
        Done e;
        e.time = atoll(f[0].c_str());
        e.bytes = atoll(f[1].c_str());
        e.remote = fromUtf8(f[2]);
        e.local = fromUtf8(f[3]);
        if (f.size() > 4) e.link = fromUtf8(f[4]);
        done_.push_back(e);
    }
    if (!queue_.empty()) printf("[upload] %zu clip(s) waiting from last time\n", queue_.size());
}

void Uploader::saveQueue() {
    std::string s;
    for (const auto& it : queue_) s += std::to_string(it.attempts) + "\t" + toUtf8(it.path) + "\r\n";
    writeAtomic(queuePath(), s);
}

void Uploader::saveDone() {
    std::string s;
    for (const auto& e : done_)
        s += std::to_string(e.time) + "\t" + std::to_string(e.bytes) + "\t" + toUtf8(e.remote) + "\t" + toUtf8(e.local) + "\t" + toUtf8(e.link) + "\r\n";
    writeAtomic(donePath(), s);
}

bool Uploader::gameRunning(std::wstring& name) {
    std::vector<std::wstring> games;
    {
        std::lock_guard<std::mutex> lk(m_);
        if (!pauseGaming_) return false;
        games = games_;
    }
    const uint64_t now = GetTickCount64();
    lastGameCheck_ = now;
    ProcList pl;
    det_.update(pl, games);
    if (det_.pid()) {
        lastGame_ = det_.exe();
        lastGameTick_ = now;
        name = lastGame_;
        return true;
    }
    if (lastGameTick_ && now - lastGameTick_ < kGameCooldownMs) {
        name = lastGame_ + L" (just closed)";
        return true;
    }
    return false;
}

std::wstring Uploader::gameFolderOf(const std::wstring& path) const {
    const size_t s1 = path.find_last_of(L"\\/");
    if (s1 == std::wstring::npos || s1 == 0) return {};
    const std::wstring parent = path.substr(0, s1);
    const size_t s2 = parent.find_last_of(L"\\/");
    if (s2 == std::wstring::npos) return {};
    std::wstring root = clipsDir_;
    while (!root.empty() && (root.back() == L'\\' || root.back() == L'/')) root.pop_back();
    if (_wcsicmp(parent.substr(0, s2).c_str(), root.c_str()) != 0) return {};
    return parent.substr(s2 + 1);
}

bool Uploader::ensureFolder(const std::wstring& rel) {
    std::wstring cli;
    {
        std::lock_guard<std::mutex> lk(m_);
        if (okFolders_.count(rel)) return true;
        cli = cli_;
    }
    auto abort = [this] { std::lock_guard<std::mutex> lk(m_); return stop_; };
    std::wstring parent = L"/my-files", relDone;
    std::wstringstream ss(rel);
    std::wstring seg;
    while (std::getline(ss, seg, L'/')) {
        if (seg.empty()) continue;
        relDone += (relDone.empty() ? L"" : L"/") + seg;
        std::wstring path = parent + L"/" + seg;
        {
            std::lock_guard<std::mutex> lk(m_);
            if (okFolders_.count(relDone)) { parent = path; continue; }
        }
        CliResult r = runCli(cli, L"filesystem info -j " + quote(path), abort, 120000);
        if (r.exit != 0) {
            if (r.out.find("Node not found") == std::string::npos) {
                std::lock_guard<std::mutex> lk(m_);
                st_.lastError = L"Couldn't reach Proton Drive: " + cliError(r);
                return false;
            }
            CliResult c = runCli(cli, L"filesystem create-folder -j " + quote(parent) + L" " + quote(seg), abort, 120000);
            if (c.exit != 0 && c.out.find("already exists") == std::string::npos) {
                std::lock_guard<std::mutex> lk(m_);
                st_.lastError = L"Couldn't create " + path + L": " + cliError(c);
                return false;
            }
            printf("[upload] created %s on Proton Drive\n", toUtf8(path).c_str());
        }
        parent = path;
        std::lock_guard<std::mutex> lk(m_);
        okFolders_.insert(relDone);
    }
    return true;
}

void Uploader::uploadOne(Item it) {
    const std::wstring name = baseName(it.path);
    const int64_t bytes = fileSize(it.path);
    std::wstring cli, folder;
    {
        std::lock_guard<std::mutex> lk(m_);
        if (bytes < 0) {
            printf("[upload] %s no longer exists, dropped from the queue\n", toUtf8(name).c_str());
            st_.lastError = name + L" no longer exists, skipped";
            if (!queue_.empty()) queue_.pop_front();
            saveQueue();
            return;
        }
        cli = cli_;
        folder = remoteFolder();
        const std::wstring game = gameFolderOf(it.path);
        if (!game.empty()) folder += L"/" + game;
        st_.state = Status::Uploading;
        st_.current = name;
        st_.currentBytes = bytes;
        st_.startedTick = (uint32_t)GetTickCount();
    }
    printf("[upload] uploading %s (%.1f MB)\n", toUtf8(name).c_str(), bytes / 1e6);

    std::wstring stoppedFor;
    auto abort = [&] {
        {
            std::lock_guard<std::mutex> lk(m_);
            if (stop_) { stoppedFor = L"quit"; return true; }
        }
        if (manualPause_) { stoppedFor = L"paused"; return true; }
        if (GetTickCount64() - lastGameCheck_ >= 2000) {
            std::wstring g;
            if (gameRunning(g)) { stoppedFor = g; return true; }
        }
        return false;
    };
    const uint64_t t0 = GetTickCount64();
    CliResult r = runCli(cli, L"filesystem upload -t -f rename -j " + quote(it.path) + L" " + quote(folder), abort, 6 * 3600 * 1000);
    const double secs = (GetTickCount64() - t0) / 1000.0;

    std::lock_guard<std::mutex> lk(m_);
    st_.current.clear();
    if (r.aborted) {
        printf("[upload] stopped %s (%s), it starts over later\n", toUtf8(name).c_str(), toUtf8(stoppedFor).c_str());
        return;
    }
    const long long transferred = jsonInt(r.out, "transferredItems"), skipped = jsonInt(r.out, "skippedItems"),
                    failed = jsonInt(r.out, "failedItems");
    const bool ok = r.exit == 0 && failed == 0 && transferred + skipped >= 1;
    if (ok) {
        printf("[upload] uploaded %s in %.1f s (%.1f Mbit/s)%s\n", toUtf8(name).c_str(), secs, bytes * 8 / 1e6 / std::max(secs, 0.1),
               skipped > 0 ? ", already there" : "");
        if (!queue_.empty()) queue_.pop_front();
        Done d;
        d.local = it.path;
        d.remote = folder + L"/" + name;
        d.bytes = bytes;
        d.time = (int64_t)time(nullptr);
        done_.insert(done_.begin(), d);
        if (done_.size() > kMaxHistory) done_.resize(kMaxHistory);
        st_.lastError.clear();
        st_.account = Status::SignedIn;
        saveQueue();
        saveDone();
        if (deleteAfter_) toRecycleBin(it.path);
    } else {
        std::wstring err = cliError(r);
        if (!queue_.empty()) it.attempts = ++queue_.front().attempts;
        st_.lastError = name + L": " + err;
        if (r.out.find("Node not found") != std::string::npos) okFolders_.clear();
        retryAt_ = GetTickCount64() + backoffMs(it.attempts);
        printf("[upload] %s failed (attempt %d): %s; retrying in %llu s\n", toUtf8(name).c_str(), it.attempts, toUtf8(err).c_str(),
               (unsigned long long)(backoffMs(it.attempts) / 1000));
        rotateQueue();
        saveQueue();
    }
}

void Uploader::rotateQueue() {
    if (queue_.size() < 2) return;
    queue_.push_back(queue_.front());
    queue_.pop_front();
}

void Uploader::run() {
    uint64_t lastCliSearch = 0;
    std::unique_lock<std::mutex> lk(m_);
    while (!stop_) {
        auto wait = [&](uint64_t ms) {
            cv_.wait_for(lk, std::chrono::milliseconds(ms), [&] { return stop_ || wake_; });
            wake_ = false;
        };
        if (!enabled_) { st_.state = Status::Off; wait(3600000); continue; }
        if (cli_.empty()) {
            st_.state = Status::NoCli;
            if (GetTickCount64() - lastCliSearch > 10000) {
                lastCliSearch = GetTickCount64();
                cli_ = findProtonCli(cliSetting_);
                st_.cli = cli_;
                if (!cli_.empty()) { lk.unlock(); checkAccount(); lk.lock(); continue; }
            }
            wait(10000);
            continue;
        }
        if (queue_.empty()) { st_.state = Status::Idle; wait(3600000); continue; }
        if (manualPause_) { st_.state = Status::Paused; wait(3600000); continue; }
        const uint64_t now = GetTickCount64();
        if (now < retryAt_) { st_.state = Status::Waiting; wait(std::min<uint64_t>(retryAt_ - now, 1000)); continue; }

        lk.unlock();
        std::wstring game;
        const bool gaming = gameRunning(game);
        lk.lock();
        if (stop_) break;
        if (gaming) { st_.state = Status::Gaming; st_.game = game; wait(2000); continue; }
        st_.game.clear();

        std::wstring rel = folder_;
        const std::wstring gameDir = gameFolderOf(queue_.front().path);
        if (!gameDir.empty()) rel += L"/" + gameDir;
        lk.unlock();
        bool folderOk = ensureFolder(rel);
        lk.lock();
        if (stop_) break;
        if (!folderOk) { rotateQueue(); retryAt_ = GetTickCount64() + backoffMs(1); continue; }
        if (queue_.empty()) continue;
        Item it = queue_.front();
        lk.unlock();
        uploadOne(it);
        lk.lock();
    }
}

void Uploader::checkAccount() {
    std::lock_guard<std::mutex> lk(m_);
    if (st_.account == Status::Checking || cli_.empty() || stop_) return;
    st_.account = Status::Checking;
    side_.emplace_back([this] { doCheckAccount(); });
}

void Uploader::doCheckAccount() {
    std::wstring cli;
    {
        std::lock_guard<std::mutex> lk(m_);
        cli = cli_;
    }
    auto abort = [this] { std::lock_guard<std::mutex> lk(m_); return stop_; };
    CliResult r = runCli(cli, L"filesystem info -j /my-files", abort, 120000);
    std::lock_guard<std::mutex> lk(m_);
    if (r.exit == 0) {
        st_.account = Status::SignedIn;
        size_t p = r.out.find("\"ownedBy\"");
        st_.email = fromUtf8(jsonStr(r.out, "email", p == std::string::npos ? 0 : p));
        st_.accountError.clear();
        printf("[upload] Proton Drive: signed in\n");
    } else {
        st_.account = Status::SignedOut;
        st_.email.clear();
        st_.accountError = cliError(r);
        printf("[upload] Proton Drive: not signed in or unreachable (%s)\n", toUtf8(st_.accountError).c_str());
    }
}

void Uploader::makeLink(int idx) {
    std::lock_guard<std::mutex> lk(m_);
    if (idx < 0 || idx >= (int)done_.size() || st_.linkBusy >= 0 || cli_.empty() || stop_) return;
    st_.linkError.clear();
    if (!done_[idx].link.empty()) { copyToClipboard(done_[idx].link); return; }
    st_.linkBusy = idx;
    std::wstring remote = done_[idx].remote;
    side_.emplace_back([this, remote] {
        std::wstring cli;
        {
            std::lock_guard<std::mutex> lk(m_);
            cli = cli_;
        }
        auto abort = [this] { std::lock_guard<std::mutex> lk(m_); return stop_; };
        CliResult r = runCli(cli, L"sharing set-url -j " + quote(remote), abort, 120000);
        std::string url;
        size_t p = r.out.find("https://");
        if (r.exit == 0 && p != std::string::npos) {
            size_t e = r.out.find_first_of("\"' \r\n\t", p);
            url = r.out.substr(p, e == std::string::npos ? std::string::npos : e - p);
        }
        std::lock_guard<std::mutex> lk(m_);
        st_.linkBusy = -1;
        if (url.empty()) {
            st_.linkError = L"Couldn't make a link: " + cliError(r);
            printf("[upload] link for %s failed: %s\n", toUtf8(remote).c_str(), r.out.substr(0, 400).c_str());
            return;
        }
        for (auto& d : done_) if (d.remote == remote) d.link = fromUtf8(url);
        saveDone();
        copyToClipboard(fromUtf8(url));
        printf("[upload] public link made for %s\n", toUtf8(remote).c_str());
    });
}

void Uploader::signIn() {
    std::wstring cli;
    {
        std::lock_guard<std::mutex> lk(m_);
        cli = cli_;
        if (cli.empty() || stop_) return;
    }
    std::wstring cmd = L"cmd.exe /c \"" + quote(cli) + L" auth login & echo. & pause\"";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE, nullptr, nullptr, &si, &pi)) return;
    CloseHandle(pi.hThread);
    std::lock_guard<std::mutex> lk(m_);
    side_.emplace_back([this, h = pi.hProcess] {
        while (WaitForSingleObject(h, 500) == WAIT_TIMEOUT) {
            std::lock_guard<std::mutex> lk(m_);
            if (stop_) break;
        }
        CloseHandle(h);
        checkAccount();
    });
}
