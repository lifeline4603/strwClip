#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <mutex>
#include <string>
#include <vector>

struct ProcList {
    struct Proc { DWORD pid, parent; std::wstring exe; };
    std::vector<Proc> procs;
    ProcList();
    bool alive(DWORD pid) const;
    std::wstring exeOf(DWORD pid) const;
    DWORD root(const std::wstring& exe) const;
};

std::wstring exeNameOf(DWORD pid);

class GameDetector {
public:
    bool update(const ProcList& pl, const std::vector<std::wstring>& games);
    DWORD pid() const { return pid_; }
    std::wstring exe() const { std::lock_guard<std::mutex> lk(m_); return exe_; }
    std::wstring name(uint64_t maxAgeMs = 0) const;

private:
    DWORD pid_ = 0;
    DWORD rival_ = 0;
    uint64_t rivalSince_ = 0;
    mutable std::mutex m_;
    std::wstring exe_, name_, lastName_;
    uint64_t lastExit_ = 0;
};

std::wstring gameDisplayName(const std::wstring& exe, DWORD pid);

const std::vector<std::wstring>& defaultGames();
