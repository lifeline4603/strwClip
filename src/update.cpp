#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include "update.h"
#include "update_url.h"
#include "app.h"
#include "games.h"
#include "update_key.h"
#include "version.h"

#include <bcrypt.h>
#include <winhttp.h>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <utility>

#ifdef _MSC_VER
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")
#endif

namespace {
constexpr uint64_t kCheckEveryS = 24 * 3600;
constexpr DWORD kIdleMs = 10 * 60 * 1000;
constexpr size_t kMaxJson = 64 * 1024, kMaxSetup = 100 * 1024 * 1024;
const wchar_t* kUninstallKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\strwClip";

std::wstring updateUrl() {
    wchar_t env[1024];
    if (GetEnvironmentVariableW(L"STRWCLIP_UPDATE_URL_TEST", env, 1024)) return env;
    std::wstring u = STRWCLIP_UPDATE_URL;
    if (!u.empty() && u.back() == L'/') u += L"latest.json";
    return u;
}

std::vector<int> parseVersion(const std::wstring& v) {
    std::vector<int> out;
    int cur = -1;
    for (wchar_t c : v) {
        if (c >= L'0' && c <= L'9') cur = (cur < 0 ? 0 : cur) * 10 + (c - L'0');
        else if (c == L'.') { out.push_back(cur < 0 ? 0 : cur); cur = -1; }
        else break;
    }
    if (cur >= 0) out.push_back(cur);
    return out;
}
bool newer(const std::wstring& a, const std::wstring& b) {
    std::vector<int> x = parseVersion(a), y = parseVersion(b);
    if (x.empty()) return false;
    x.resize((std::max)(x.size(), y.size()));
    y.resize(x.size());
    return x > y;
}

// stops a failed install from retrying over and over
const wchar_t* const kTriedFile = L"tried.txt";
std::pair<std::wstring, int64_t> readTried(const std::wstring& path) {
    char v[32] = "";
    long long t = 0;
    if (FILE* f = _wfopen(path.c_str(), L"rb")) {
        if (fscanf(f, "%31s %lld", v, &t) != 2) v[0] = 0;
        fclose(f);
    }
    return { std::wstring(v, v + strlen(v)), t };
}
void writeTried(const std::wstring& path, const std::wstring& version) {
    if (FILE* f = _wfopen(path.c_str(), L"wb")) {
        fprintf(f, "%ls %lld", version.c_str(), (long long)time(nullptr));
        fclose(f);
    }
}

std::string jsonStr(const std::string& s, const char* key) {
    const std::string k = std::string("\"") + key + "\"";
    size_t p = s.find(k);
    if (p == std::string::npos) return {};
    p = s.find(':', p + k.size());
    if (p == std::string::npos) return {};
    p = s.find('"', p);
    if (p == std::string::npos) return {};
    std::string out;
    for (++p; p < s.size() && s[p] != '"'; ++p) {
        if (s[p] == '\\' && p + 1 < s.size()) ++p;
        out += s[p];
    }
    return out;
}

std::wstring widen(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}

std::vector<uint8_t> unhex(const std::string& h) {
    std::vector<uint8_t> v;
    auto nib = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
    for (size_t i = 0; i + 1 < h.size(); i += 2) {
        int a = nib(h[i]), b = nib(h[i + 1]);
        if (a < 0 || b < 0) return {};
        v.push_back((uint8_t)(a * 16 + b));
    }
    return v;
}

BCRYPT_ALG_HANDLE alg(LPCWSTR name) {
    BCRYPT_ALG_HANDLE h = nullptr;
    BCryptOpenAlgorithmProvider(&h, name, nullptr, 0);
    return h;
}

std::vector<uint8_t> sha256(const uint8_t* p, size_t n) {
    static BCRYPT_ALG_HANDLE h = alg(BCRYPT_SHA256_ALGORITHM);
    std::vector<uint8_t> d(32);
    if (!h || BCryptHash(h, nullptr, 0, (PUCHAR)p, (ULONG)n, d.data(), 32)) return {};
    return d;
}

bool sha256File(const std::wstring& path, std::vector<uint8_t>& out) {
    static BCRYPT_ALG_HANDLE h = alg(BCRYPT_SHA256_ALGORITHM);
    BCRYPT_HASH_HANDLE hh = nullptr;
    if (!h || BCryptCreateHash(h, &hh, nullptr, 0, nullptr, 0, 0)) return false;
    FILE* f = _wfopen(path.c_str(), L"rb");
    bool ok = f != nullptr;
    if (f) {
        std::vector<uint8_t> buf(1 << 16);
        size_t n;
        while ((n = fread(buf.data(), 1, buf.size(), f)) > 0) BCryptHashData(hh, buf.data(), (ULONG)n, 0);
        fclose(f);
    }
    out.assign(32, 0);
    ok = ok && BCryptFinishHash(hh, out.data(), 32, 0) == 0;
    BCryptDestroyHash(hh);
    return ok;
}

bool signatureOk(const std::vector<uint8_t>& fileSha, const std::wstring& version, const std::vector<uint8_t>& sig) {
    if (fileSha.size() != 32 || sig.size() != 64) return false;
    std::vector<uint8_t> msg = fileSha;
    char v[64];
    snprintf(v, sizeof v, "strwClip update %ls", version.c_str());
    msg.insert(msg.end(), v, v + strlen(v));
    std::vector<uint8_t> digest = sha256(msg.data(), msg.size());
    static BCRYPT_ALG_HANDLE ecdsa = alg(BCRYPT_ECDSA_P256_ALGORITHM);
    BCRYPT_KEY_HANDLE key = nullptr;
    if (!ecdsa || digest.empty() ||
        BCryptImportKeyPair(ecdsa, nullptr, BCRYPT_ECCPUBLIC_BLOB, &key, (PUCHAR)kUpdatePublicKey, (ULONG)sizeof kUpdatePublicKey, 0))
        return false;
    const bool ok = BCryptVerifySignature(key, nullptr, digest.data(), 32, (PUCHAR)sig.data(), 64, 0) == 0;
    BCryptDestroyKey(key);
    return ok;
}

bool httpGet(const std::wstring& url, std::string* body, const std::wstring* file, size_t max, std::wstring& error, const bool& stop) {
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof uc;
    wchar_t host[256], path[2048];
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) { error = L"bad address"; return false; }
    const bool https = uc.nScheme == INTERNET_SCHEME_HTTPS;
    if (!https && !GetEnvironmentVariableW(L"STRWCLIP_UPDATE_URL_TEST", nullptr, 0)) { error = L"not https"; return false; }   // http is for local tests only
    HINTERNET s = WinHttpOpen(L"strwClip/" STRWCLIP_VERSION_W, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) s = WinHttpOpen(L"strwClip/" STRWCLIP_VERSION_W, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) { error = L"no network"; return false; }
    WinHttpSetTimeouts(s, 10000, 10000, 15000, 30000);
    HINTERNET c = WinHttpConnect(s, host, uc.nPort, 0);
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, https ? WINHTTP_FLAG_SECURE : 0) : nullptr;
    bool ok = false;
    FILE* f = nullptr;
    if (r && WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(r, nullptr)) {
        DWORD code = 0, sz = sizeof code;
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &sz, WINHTTP_NO_HEADER_INDEX);
        if (code != 200) error = L"server answered " + std::to_wstring(code);
        else if (file && !(f = _wfopen(file->c_str(), L"wb"))) error = L"can't write the download";
        else {
            size_t total = 0;
            std::vector<char> buf(1 << 16);
            ok = true;
            for (;;) {
                DWORD got = 0;
                if (stop) { ok = false; error = L"stopped"; break; }
                if (!WinHttpReadData(r, buf.data(), (DWORD)buf.size(), &got)) { ok = false; error = L"download interrupted"; break; }
                if (!got) break;
                total += got;
                if (total > max) { ok = false; error = L"too large"; break; }
                if (body) body->append(buf.data(), got);
                if (f && fwrite(buf.data(), 1, got, f) != got) { ok = false; error = L"disk full?"; break; }
            }
        }
    } else if (error.empty()) {
        error = L"can't reach the update server (" + std::to_wstring(GetLastError()) + L")";
    }
    if (f) fclose(f);
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);
    return ok;
}

bool installed() {
    wchar_t loc[MAX_PATH] = L"";
    DWORD n = sizeof loc;
    if (RegGetValueW(HKEY_CURRENT_USER, kUninstallKey, L"InstallLocation", RRF_RT_REG_SZ, nullptr, loc, &n) != ERROR_SUCCESS) return false;
    std::wstring a = loc, b = exeDir();
    while (!a.empty() && (a.back() == L'\\' || a.back() == L'/')) a.pop_back();
    while (!b.empty() && (b.back() == L'\\' || b.back() == L'/')) b.pop_back();
    return _wcsicmp(a.c_str(), b.c_str()) == 0;
}

DWORD idleMs() {
    LASTINPUTINFO li{ sizeof li, 0 };
    return GetLastInputInfo(&li) ? GetTickCount() - li.dwTime : 0;
}
}

void AppUpdater::start(HWND notify, bool automatic, const std::vector<std::wstring>& games) {
    std::lock_guard<std::mutex> lk(m_);
    notify_ = notify;
    automatic_ = automatic;
    games_ = games;
    if (updateUrl().empty()) { st_.state = Status::Unavailable; st_.why = L"This build has no update address"; return; }
    if (!installed() && !GetEnvironmentVariableW(L"STRWCLIP_UPDATE_URL_TEST", nullptr, 0)) { st_.state = Status::Unavailable; st_.why = L"Only installed copies update (this one runs from its own folder)"; return; }
    if (!th_.joinable()) { stop_ = false; th_ = std::thread([this] { run(); }); }
}

void AppUpdater::configure(bool automatic, const std::vector<std::wstring>& games) {
    std::lock_guard<std::mutex> lk(m_);
    automatic_ = automatic;
    games_ = games;
    cv_.notify_all();
}

void AppUpdater::checkNow() {
    std::lock_guard<std::mutex> lk(m_);
    checkRequested_ = true;
    cv_.notify_all();
}

AppUpdater::Status AppUpdater::status() {
    std::lock_guard<std::mutex> lk(m_);
    return st_;
}

void AppUpdater::stop() {
    {
        std::lock_guard<std::mutex> lk(m_);
        stop_ = true;
    }
    cv_.notify_all();
    if (th_.joinable()) th_.join();
}

bool AppUpdater::installNow(std::wstring& error) {
    std::wstring setup;
    {
        std::lock_guard<std::mutex> lk(m_);
        if (st_.state != Status::Ready || readyPath_.empty()) { error = L"no update downloaded"; return false; }
        setup = readyPath_;
    }
    std::wstring cmd = L"\"" + setup + L"\" --silent";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, FALSE, 0, nullptr, exeDir().c_str(), &si, &pi)) {
        error = L"couldn't start the setup (" + std::to_wstring(GetLastError()) + L")";
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    printf("[update] installing %s\n", "the downloaded version");
    return true;
}

bool AppUpdater::readyFileOk(const std::wstring& path, const std::wstring& version, const std::vector<uint8_t>& sha, const std::vector<uint8_t>& sig) {
    std::vector<uint8_t> got;
    return sha256File(path, got) && got == sha && signatureOk(got, version, sig);
}

bool AppUpdater::check(std::wstring& error) {
    std::string json;
    if (!httpGet(updateUrl(), &json, nullptr, kMaxJson, error, stop_)) return false;
    const std::wstring version = widen(jsonStr(json, "version")), url = widen(jsonStr(json, "url"));
    const std::vector<uint8_t> sha = unhex(jsonStr(json, "sha256")), sig = unhex(jsonStr(json, "sig"));
    if (version.empty() || url.empty() || sha.size() != 32 || sig.size() != 64) { error = L"latest.json is incomplete"; return false; }
    {
        std::lock_guard<std::mutex> lk(m_);
        st_.lastCheck = (int64_t)time(nullptr);
    }
    if (!newer(version, STRWCLIP_VERSION_W)) {
        std::lock_guard<std::mutex> lk(m_);
        st_.state = Status::UpToDate;
        st_.version = version;
        return true;
    }
    if (!signatureOk(sha, version, sig)) { error = L"latest.json isn't signed with strwClip's key, ignored"; return false; }

    const std::wstring dir = exeDir() + L"\\update";
    CreateDirectoryW(dir.c_str(), nullptr);
    const std::wstring file = dir + L"\\strwClip-Setup-" + version + L".exe";
    if (!readyFileOk(file, version, sha, sig)) {
        for (;;) {
            std::vector<std::wstring> games;
            {
                std::unique_lock<std::mutex> lk(m_);
                if (stop_) return false;
                games = games_;
            }
            GameDetector det;
            ProcList pl;
            det.update(pl, games);
            if (!det.pid()) break;
            std::wstring game = det.name();
            if (game.empty()) game = det.exe();
            std::unique_lock<std::mutex> lk(m_);
            if (st_.waitingFor != game) printf("[update] %ls is ready to download, waiting until %ls closes\n", version.c_str(), game.c_str());
            st_.waitingFor = game;
            st_.version = version;
            cv_.wait_for(lk, std::chrono::seconds(30), [&] { return stop_; });
        }
        {
            std::lock_guard<std::mutex> lk(m_);
            st_.state = Status::Downloading;
            st_.version = version;
            st_.waitingFor.clear();
        }
        const std::wstring part = file + L".part";
        if (!httpGet(url, nullptr, &part, kMaxSetup, error, stop_)) { DeleteFileW(part.c_str()); return false; }
        if (!readyFileOk(part, version, sha, sig)) {
            DeleteFileW(part.c_str());
            error = L"the download doesn't match its signature, deleted";
            return false;
        }
        MoveFileExW(part.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    WIN32_FIND_DATAW d;
    HANDLE h = FindFirstFileW((dir + L"\\strwClip-Setup-*.exe").c_str(), &d);
    if (h != INVALID_HANDLE_VALUE) {
        do { if (dir + L"\\" + d.cFileName != file) DeleteFileW((dir + L"\\" + d.cFileName).c_str()); } while (FindNextFileW(h, &d));
        FindClose(h);
    }
    std::lock_guard<std::mutex> lk(m_);
    st_.state = Status::Ready;
    st_.version = version;
    readyPath_ = file;
    printf("[update] %ls downloaded and verified\n", version.c_str());
    if (notified_ != version && notify_) { notified_ = version; PostMessageW(notify_, WM_APP_UPDATE, 0, 0); }
    return true;
}

bool AppUpdater::triedLately(const std::wstring& version) {
    const auto t = readTried(exeDir() + L"\\update\\" + kTriedFile);
    const int64_t age = (int64_t)time(nullptr) - t.second;
    return t.first == version && age >= 0 && age < 24 * 3600;
}

void AppUpdater::run() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    {
        std::unique_lock<std::mutex> lk(m_);
        if (cv_.wait_for(lk, std::chrono::seconds(20), [&] { return stop_ || checkRequested_; }) && stop_) return;
    }
    const std::wstring dir = exeDir() + L"\\update";
    {
        WIN32_FIND_DATAW d;
        HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &d);
        if (h != INVALID_HANDLE_VALUE) {
            const std::wstring prefix = L"strwClip-Setup-";
            do {
                if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                const std::wstring n = d.cFileName;
                const bool part = n.size() > 5 && n.compare(n.size() - 5, 5, L".part") == 0;
                if (!part && n.compare(0, prefix.size(), prefix) == 0 && newer(n.substr(prefix.size()), STRWCLIP_VERSION_W)) continue;
                if (n == kTriedFile && newer(readTried(dir + L"\\" + n).first, STRWCLIP_VERSION_W)) continue;
                DeleteFileW((dir + L"\\" + n).c_str());
            } while (FindNextFileW(h, &d));
            FindClose(h);
        }
        RemoveDirectoryW(dir.c_str());
    }
    uint64_t nextCheck = GetTickCount64() + 40 * 1000;
    std::unique_lock<std::mutex> lk(m_);
    while (!stop_) {
        cv_.wait_for(lk, std::chrono::seconds(60), [&] { return stop_ || checkRequested_; });
        if (stop_) break;
        const bool manual = checkRequested_;
        checkRequested_ = false;
        if (manual || (automatic_ && st_.state != Status::Ready && GetTickCount64() >= nextCheck)) {
            st_.state = Status::Checking;
            st_.error.clear();
            st_.waitingFor.clear();
            lk.unlock();
            std::wstring err;
            const bool ok = check(err);
            lk.lock();
            if (!ok && !stop_) {
                st_.state = Status::Failed;
                st_.error = err;
                printf("[update] check failed: %ls\n", err.c_str());
            }
            nextCheck = GetTickCount64() + (ok ? kCheckEveryS : 3600) * 1000;
        }
        if (automatic_ && st_.state == Status::Ready && idleMs() >= kIdleMs) {
            std::vector<std::wstring> games = games_;
            lk.unlock();
            GameDetector det;
            ProcList pl;
            det.update(pl, games);
            const bool gaming = det.pid() != 0;
            lk.lock();
            if (!gaming && !stop_ && notify_ && installPosted_ != st_.version && !triedLately(st_.version)) {
                installPosted_ = st_.version;
                writeTried(dir + L"\\" + kTriedFile, st_.version);
                PostMessageW(notify_, WM_APP_UPDATE, 1, 0);
            }
        }
    }
}
