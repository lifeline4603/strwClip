#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace ui {

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    float r() const { return x + w; }
    float b() const { return y + h; }
    bool contains(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; }
    Rect inset(float d) const { return { x + d, y + d, w - 2 * d, h - 2 * d }; }
    Rect inset(float dx, float dy) const { return { x + dx, y + dy, w - 2 * dx, h - 2 * dy }; }
};

struct Color { float r, g, b, a; };
constexpr Color rgb(uint32_t hex, float a = 1.0f) {
    return { ((hex >> 16) & 0xFF) / 255.0f, ((hex >> 8) & 0xFF) / 255.0f, (hex & 0xFF) / 255.0f, a };
}

namespace col {
constexpr Color bg0      = rgb(0x0c0c0c);
constexpr Color bg       = rgb(0x101010);
constexpr Color panel    = rgb(0x151515);
constexpr Color card     = rgb(0x202020);
constexpr Color cardOff  = rgb(0x1a1a1a);
constexpr Color line     = rgb(0x303030);
constexpr Color line2    = rgb(0x404040);
constexpr Color line3    = rgb(0x505050);
constexpr Color text     = rgb(0xececef);
constexpr Color text2    = rgb(0xb9b9c2);
constexpr Color text3    = rgb(0x8d8d97);
constexpr Color disabled = rgb(0x5f5f68);
constexpr Color white    = rgb(0xffffff);
constexpr Color accent   = rgb(0xa55b48);
constexpr Color accentHi = rgb(0xb86a56);
constexpr Color accentTx = rgb(0xe8a08f);
constexpr Color warn     = rgb(0xffc428);
}

enum Weight { Regular = 400, Semi = 600, Bold = 700 };
enum Align { Left, Center, Right };

namespace ico {
constexpr wchar_t video = 0xE714, keyboard = 0xE765, volume = 0xE767, upload = 0xE898, gear = 0xE713;
constexpr wchar_t folder = 0xED25, save = 0xE74E, play = 0xE768, pause = 0xE769, close = 0xE8BB;
constexpr wchar_t add = 0xE710, del = 0xE74D, mic = 0xE720, chevron = 0xE70D, minimize = 0xE921;
constexpr wchar_t power = 0xE7E8, clock = 0xE823, warning = 0xE7BA, check = 0xE73E, cancel = 0xE711;
constexpr wchar_t record = 0xE7C8, edit = 0xE70F, download = 0xE896, refresh = 0xE72C, lock = 0xE72E;
constexpr wchar_t share = 0xE72D, copy = 0xE8C8, star = 0xE734, starOn = 0xE735, flag = 0xE7C1;
}

void init();
void setHideFromCapture(bool hide);

class Window {
public:
    virtual ~Window();
    HWND hwnd = nullptr;
    bool excludeFromCapture = true;

    bool create(const wchar_t* title, DWORD style, DWORD exStyle, int x, int y, int w, int h, HWND owner = nullptr);
    void destroy();
    void invalidate() { if (hwnd) InvalidateRect(hwnd, nullptr, FALSE); }
    float scale() const { return dpi_ / 96.0f; }
    float width() const { return sizeW_; }
    float height() const { return sizeH_; }

protected:
    virtual void frame() = 0;
    virtual LRESULT onMessage(UINT msg, WPARAM wp, LPARAM lp, bool& handled) { (void)msg; (void)wp; (void)lp; handled = false; return 0; }
    virtual void onClosed() {}

    void fill(Rect r, Color c, float radius = 0);
    void stroke(Rect r, Color c, float radius = 0, float width = 1, bool dashed = false);
    void lineH(float x0, float x1, float y, Color c, float width = 1);
    void ellipse(float cx, float cy, float rx, float ry, Color c);
    void text(Rect r, const std::wstring& s, float size, Color c, Weight w = Regular, Align a = Left,
              float tracking = 0);
    float textWidth(const std::wstring& s, float size, Weight w = Regular, float tracking = 0);
    void icon(Rect r, wchar_t glyph, float size, Color c);
    void image(Rect r, const uint32_t* bgra, int w, int h, uint64_t key);
    void logo(float x, float y, float size);
    void polygon(const float* xy, int n, Color c);
    void pushClip(Rect r);
    void popClip();

    float mx = -1, my = -1;
    bool  mouseInside = false;
    bool  hovered(Rect r) const;
    bool  clicked(Rect r);
    bool  rightClicked(Rect r);
    bool  clickedOutside(Rect r) const;
    bool  pressed(Rect r) const;
    float takeWheel(Rect r);
    bool  anyClick() const { return click_; }

    int focus = 0;
    std::wstring chars;
    std::vector<UINT> keys;

    enum ButtonStyle { Normal, Accent, Ghost, Danger };
    bool button(Rect r, const std::wstring& label, ButtonStyle st = Normal, wchar_t glyph = 0, bool enabled = true);
    bool iconButton(Rect r, wchar_t glyph, Color c = col::text3, float size = 10, Color hover = col::line);
    bool toggle(Rect r, bool& v, bool enabled = true);
    bool dropdown(int id, Rect r, const std::vector<std::wstring>& options, int& sel, bool enabled = true);
    int  popupList(int id, Rect anchor, const std::vector<std::wstring>& options, float width);
    bool textField(int id, Rect r, std::wstring& s, const wchar_t* placeholder, size_t maxLen = 60);
    void meter(Rect r, float level);
    void label(Rect r, const std::wstring& s);
    bool segmented(Rect r, const std::vector<std::wstring>& options, int& sel);

    void openPopup(int id) { popup_ = id; popupJustOpened_ = true; }
    void closePopup() { popup_ = 0; }
    bool popupOpen(int id) const { return popup_ == id; }
    bool anyPopup() const { return popup_ != 0; }
    void deferred(std::function<void()> f) { overlays_.push_back(std::move(f)); }
    void later(std::function<void()> f) { afterFrame_.push_back(std::move(f)); }

    ID2D1HwndRenderTarget* rt() { return rt_; }

private:
    static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT handle(UINT, WPARAM, LPARAM);
    void paint();
    bool ensureTarget();
    void releaseTarget();
    ID2D1SolidColorBrush* brush(Color c);
    IDWriteTextFormat* format(float size, Weight w, bool icons = false);

    ID2D1HwndRenderTarget* rt_ = nullptr;
    ID2D1SolidColorBrush* brush_ = nullptr;
    ID2D1StrokeStyle* dash_ = nullptr;
    std::map<uint64_t, IDWriteTextFormat*> formats_;
    std::map<uint64_t, ID2D1Bitmap*> images_;
    UINT dpi_ = 96;
    float sizeW_ = 0, sizeH_ = 0;

    bool down_ = false, click_ = false, rclick_ = false;
    float downX_ = 0, downY_ = 0, clickX_ = 0, clickY_ = 0;
    float wheel_ = 0;
    bool  tracking_ = false;

    int popup_ = 0;
    bool popupJustOpened_ = false;
    Rect popupRect_{}, popupRectNext_{};
    bool inOverlay_ = false;
    std::vector<std::function<void()>> overlays_;
    std::vector<std::function<void()>> afterFrame_;
    bool painting_ = false, repaintPending_ = false;
    bool clickBlocked_ = false;
};

std::wstring formatDuration(int seconds);
std::wstring widen(const std::string& s);

}
