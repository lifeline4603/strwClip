#pragma once

#include "clipjobs.h"
#include "common.h"
#include "engine.h"
#include "library.h"
#include "upload.h"
#include "update.h"
#include "version.h"
#include "ui.h"

#include <memory>
#include <string>

constexpr UINT WM_APP_TRAY          = WM_APP + 1;
constexpr UINT WM_APP_SAVED         = WM_APP + 2;
constexpr UINT WM_APP_SHOW_SETTINGS = WM_APP + 3;
constexpr UINT WM_APP_COMMAND       = WM_APP + 4;
constexpr UINT WM_APP_UPDATE        = WM_APP + 5;

constexpr UINT WM_APP_CLIPJOB       = WM_APP + 6;

constexpr const wchar_t* kVersion = STRWCLIP_VERSION_W;

struct ToastInfo {
    enum Kind { Saved, Failed, Notice } kind = Notice;
    std::wstring heading;
    std::wstring title;
    std::wstring detail;
    std::wstring path;
    bool settingsButton = false;
    bool logButton = false;
    bool updateButton = false;
    std::vector<uint32_t> thumb;
    int thumbW = 0, thumbH = 0;
    int seconds = 0;
    bool libraryButton = false;
    bool progress = false;
};

class TrayMenu;
class Toast;
class SettingsWindow;
struct TrayMenuDel { void operator()(TrayMenu*) const; };
struct ToastDel    { void operator()(Toast*) const; };
struct SettingsDel { void operator()(SettingsWindow*) const; };
using TrayMenuPtr = std::unique_ptr<TrayMenu, TrayMenuDel>;
using ToastPtr    = std::unique_ptr<Toast, ToastDel>;
using SettingsPtr = std::unique_ptr<SettingsWindow, SettingsDel>;

class App {
public:
    enum Command { CmdOpenFolder, CmdSettings, CmdPause, CmdQuit, CmdUploads, CmdLibrary, CmdUpdateNow,
                   CmdSave = 100 };

    App();
    ~App();
    int run(bool firstRun);

    Config cfg;
    Engine engine;
    Uploader uploader;
    AppUpdater updater;
    ClipJobs jobs;
    StarList stars;
    bool paused = false;
    std::string engineError;
    bool hotkeyFailed[Config::kMaxHotkeys] = {};
    bool markFailed = false;
    HWND hwnd = nullptr;
    HICON iconSmall = nullptr, iconBig = nullptr, iconSmallOff = nullptr;

    void command(Command c);
    void post(Command c) { PostMessageW(hwnd, WM_APP_COMMAND, (WPARAM)c, 0); }
    void saveSeconds(int seconds);
    void markMoment();
    void discordCopy(const std::wstring& path, bool card);
    bool deleteClip(const std::wstring& path, HWND owner);
    void openClipsFolder();
    void showSettings(int page = -1);
    void togglePause();
    void quit();

    void applySettings(const Config& c);
    static bool needsRestart(const Config& a, const Config& b);
    void suspendHotkeys(bool suspend);

    std::wstring statusLine() const;
    bool uploadLine(std::wstring& text, std::wstring& hint) const;
    bool recording() const { return engine.running(); }
    void showToast(const ToastInfo& t);

private:
    static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT handle(UINT, WPARAM, LPARAM);
    void registerHotkeys();
    void unregisterHotkeys();
    void addTrayIcon();
    void updateTrayIcon();
    void startEngine(bool notifyOnError);
    void onSaved(const SaveResult& r);
    void onUpdate(bool install);
    void onClipJob(const ClipJobs::Result& r);
    int64_t lowDisk() const;
    void checkDisk();
    void syncAutostart();
    void watchEngine();

    TrayMenuPtr menu_;
    ToastPtr    toast_;
    SettingsPtr settings_;
    UINT taskbarCreated_ = 0;
    bool hotkeysSuspended_ = false;
    uint64_t retryAt_ = 0, startedAt_ = 0;
    int retryStep_ = 0;
    uint64_t diskAt_ = 0;
    bool diskWarned_ = false;
};

App& app();

HICON makeLogoIcon(int size, bool active);
void playSaveSound(bool ok);
void playMarkSound();
void hideProgressToast(Toast& t);
TrayMenuPtr makeTrayMenu();
void showTrayMenu(TrayMenu& m, POINT at);
ToastPtr makeToast();
void showToastWindow(Toast& t, const ToastInfo& info);
void openInExplorer(const std::wstring& file);
std::wstring editorExe();
void openInEditor(const std::wstring& clip);

SettingsPtr makeSettings();
void showSettingsWindow(SettingsWindow& w, int page = -1);
constexpr int kSettingsClipsPage = 0, kSettingsUploadPage = 4;
void settingsConfigChanged(SettingsWindow& w);
