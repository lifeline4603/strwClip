#include "ui.h"

#include <dwrite_1.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace ui {

static ID2D1Factory*   g_d2d = nullptr;
static IDWriteFactory* g_dw  = nullptr;

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

void init() {
    using SetCtx = BOOL (WINAPI*)(HANDLE);
    auto setCtx = (SetCtx)(void*)GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext");
    if (!setCtx || !setCtx((HANDLE)-4 )) SetProcessDPIAware();
    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &g_d2d);
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&g_dw));
}

static UINT dpiOf(HWND h) {
    using Fn = UINT (WINAPI*)(HWND);
    static auto fn = (Fn)(void*)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
    if (fn && h) return fn(h);
    HDC dc = GetDC(nullptr);
    UINT d = (UINT)GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(nullptr, dc);
    return d;
}

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

std::wstring formatDuration(int s) {
    if (s < 60) return std::to_wstring(s) + L" s";
    if (s % 60 == 0) return std::to_wstring(s / 60) + L" min";
    wchar_t buf[16];
    swprintf(buf, 16, L"%d:%02d", s / 60, s % 60);
    return buf;
}

namespace {
bool g_hideFromCapture = false;
std::vector<Window*> g_windows;
void applyAffinity(Window* w) {
    if (!w->hwnd) return;
    const bool hide = w->excludeFromCapture && g_hideFromCapture && !GetEnvironmentVariableW(L"STRWCLIP_SHOW_UI_IN_CAPTURE", nullptr, 0);
    SetWindowDisplayAffinity(w->hwnd, hide ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE);
}
}

void setHideFromCapture(bool hide) {
    g_hideFromCapture = hide;
    for (Window* w : g_windows) applyAffinity(w);
}

Window::~Window() { destroy(); }

bool Window::create(const wchar_t* title, DWORD style, DWORD exStyle, int x, int y, int w, int h, HWND owner) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof wc;
        wc.style = CS_DROPSHADOW;
        wc.lpfnWndProc = wndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"strwClipUi";
        RegisterClassExW(&wc);
        registered = true;
    }
    hwnd = CreateWindowExW(exStyle, L"strwClipUi", title, style, x, y, w, h, owner, nullptr, GetModuleHandleW(nullptr), this);
    if (!hwnd) return false;
    dpi_ = dpiOf(hwnd);
    SetWindowPos(hwnd, nullptr, 0, 0, (int)std::lround(w * scale()), (int)std::lround(h * scale()),
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    g_windows.push_back(this);
    applyAffinity(this);
    return true;
}

void Window::destroy() {
    if (hwnd) { HWND h = hwnd; DestroyWindow(h); }
    hwnd = nullptr;
    releaseTarget();
}

void Window::releaseTarget() {
    for (auto& f : formats_) f.second->Release();
    formats_.clear();
    for (auto& b : images_) b.second->Release();
    images_.clear();
    if (brush_) { brush_->Release(); brush_ = nullptr; }
    if (dash_) { dash_->Release(); dash_ = nullptr; }
    if (rt_) { rt_->Release(); rt_ = nullptr; }
}

bool Window::ensureTarget() {
    if (rt_) return true;
    RECT rc;
    GetClientRect(hwnd, &rc);
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties();
    props.dpiX = props.dpiY = (float)dpi_;
    // waiting for vsync here can hang the whole UI thread
    if (FAILED(g_d2d->CreateHwndRenderTarget(props, D2D1::HwndRenderTargetProperties(hwnd, D2D1::SizeU(rc.right, rc.bottom), D2D1_PRESENT_OPTIONS_IMMEDIATELY), &rt_)))
        return false;
    rt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    rt_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1), &brush_);
    D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties();
    sp.dashStyle = D2D1_DASH_STYLE_CUSTOM;
    const float dashes[] = { 3, 2 };
    g_d2d->CreateStrokeStyle(sp, dashes, 2, &dash_);
    return true;
}

ID2D1SolidColorBrush* Window::brush(Color c) {
    brush_->SetColor(D2D1::ColorF(c.r, c.g, c.b, c.a));
    return brush_;
}

IDWriteTextFormat* Window::format(float size, Weight w, bool icons) {
    uint64_t key = ((uint64_t)(size * 10) << 20) | ((uint64_t)w << 1) | (icons ? 1 : 0);
    auto it = formats_.find(key);
    if (it != formats_.end()) return it->second;
    IDWriteTextFormat* f = nullptr;
    g_dw->CreateTextFormat(icons ? L"Segoe MDL2 Assets" : L"Bahnschrift", nullptr, (DWRITE_FONT_WEIGHT)w,
                           DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &f);
    f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    if (!icons) {
        IDWriteInlineObject* sign = nullptr;
        g_dw->CreateEllipsisTrimmingSign(f, &sign);
        DWRITE_TRIMMING trim{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
        f->SetTrimming(&trim, sign);
        if (sign) sign->Release();
    } else {
        f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    formats_[key] = f;
    return f;
}

void Window::paint() {
    // never paint inside another paint
    if (painting_) { repaintPending_ = true; return; }
    if (!ensureTarget()) return;
    {
        RECT rc;
        GetClientRect(hwnd, &rc);
        const D2D1_SIZE_U px = rt_->GetPixelSize();
        if (px.width != (UINT32)rc.right || px.height != (UINT32)rc.bottom) rt_->Resize(D2D1::SizeU(rc.right, rc.bottom));
    }
    painting_ = true;
    rt_->BeginDraw();
    rt_->SetTransform(D2D1::Matrix3x2F::Identity());
    rt_->Clear(D2D1::ColorF(col::bg.r, col::bg.g, col::bg.b));

    overlays_.clear();
    popupRectNext_ = {};
    clickBlocked_ = false;
    if (popup_ && !popupJustOpened_ && (click_ || rclick_)) {
        if (popupRect_.contains(clickX_, clickY_)) clickBlocked_ = true;
        else { popup_ = 0; click_ = rclick_ = false; }
    }
    const bool hadInput = click_ || rclick_ || !chars.empty() || !keys.empty() || wheel_ != 0;
    if (popup_) {
        auto esc = std::find_if(keys.begin(), keys.end(), [](UINT k) { return (k & 0xFFFF) == VK_ESCAPE; });
        if (esc != keys.end()) { popup_ = 0; keys.erase(esc); }
    }

    frame();
    inOverlay_ = true;
    for (size_t i = 0; i < overlays_.size(); ++i) overlays_[i]();
    inOverlay_ = false;
    popupRect_ = popupRectNext_;
    if (popup_ && popupRect_.w == 0) popup_ = 0;
    popupJustOpened_ = false;

    if (rt_->EndDraw() == D2DERR_RECREATE_TARGET) releaseTarget();
    click_ = rclick_ = false;
    chars.clear();
    keys.clear();
    wheel_ = 0;
    if (hadInput) invalidate();
    painting_ = false;
    std::vector<std::function<void()>> after;
    after.swap(afterFrame_);
    for (auto& f : after) f();
    if (repaintPending_) { repaintPending_ = false; invalidate(); }
}

LRESULT CALLBACK Window::wndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    Window* self;
    if (msg == WM_NCCREATE) {
        self = static_cast<Window*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)self);
        self->hwnd = h;
    } else {
        self = reinterpret_cast<Window*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    }
    if (!self) return DefWindowProcW(h, msg, wp, lp);
    return self->handle(msg, wp, lp);
}

LRESULT Window::handle(UINT msg, WPARAM wp, LPARAM lp) {
    bool handled = false;
    LRESULT r = onMessage(msg, wp, lp, handled);
    if (handled) return r;
    const float s = scale();
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            BeginPaint(hwnd, &ps);
            EndPaint(hwnd, &ps);
            paint();
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_SIZE:
            sizeW_ = LOWORD(lp) / s;
            sizeH_ = HIWORD(lp) / s;
            if (rt_ && !painting_) rt_->Resize(D2D1::SizeU(LOWORD(lp), HIWORD(lp)));
            invalidate();
            return 0;
        case 0x02E0: {
            dpi_ = HIWORD(wp);
            const RECT* rc = reinterpret_cast<const RECT*>(lp);
            releaseTarget();
            SetWindowPos(hwnd, nullptr, rc->left, rc->top, rc->right - rc->left, rc->bottom - rc->top, SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_MOUSEMOVE:
            mx = GET_X_LPARAM(lp) / s;
            my = GET_Y_LPARAM(lp) / s;
            mouseInside = true;
            if (!tracking_) {
                TRACKMOUSEEVENT t{ sizeof t, TME_LEAVE, hwnd, 0 };
                tracking_ = TrackMouseEvent(&t) != FALSE;
            }
            invalidate();
            return 0;
        case WM_MOUSELEAVE:
            tracking_ = false;
            mouseInside = false;
            if (!down_) { mx = my = -1; }
            invalidate();
            return 0;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
            down_ = true;
            downX_ = mx = GET_X_LPARAM(lp) / s;
            downY_ = my = GET_Y_LPARAM(lp) / s;
            SetCapture(hwnd);
            invalidate();
            return 0;
        case WM_LBUTTONUP:
            if (down_) {
                down_ = false;
                click_ = true;
                clickX_ = mx = GET_X_LPARAM(lp) / s;
                clickY_ = my = GET_Y_LPARAM(lp) / s;
            }
            ReleaseCapture();
            invalidate();
            return 0;
        case WM_RBUTTONUP:
            rclick_ = true;
            clickX_ = downX_ = GET_X_LPARAM(lp) / s;
            clickY_ = downY_ = GET_Y_LPARAM(lp) / s;
            invalidate();
            return 0;
        case WM_CAPTURECHANGED:
            down_ = false;
            return 0;
        case WM_MOUSEWHEEL:
            wheel_ += GET_WHEEL_DELTA_WPARAM(wp) / 120.0f;
            invalidate();
            return 0;
        case WM_CHAR:
            if (wp == 0x16 && OpenClipboard(hwnd)) {
                if (HANDLE hd = GetClipboardData(CF_UNICODETEXT)) {
                    if (const wchar_t* t = static_cast<const wchar_t*>(GlobalLock(hd))) {
                        for (; *t; ++t) if (*t >= 32) chars += *t;
                        GlobalUnlock(hd);
                    }
                }
                CloseClipboard();
            } else if (wp >= 32) {
                chars += (wchar_t)wp;
            }
            invalidate();
            return 0;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            UINT mods = 0;
            if (GetKeyState(VK_CONTROL) < 0) mods |= MOD_CONTROL;
            if (GetKeyState(VK_MENU) < 0)    mods |= MOD_ALT;
            if (GetKeyState(VK_SHIFT) < 0)   mods |= MOD_SHIFT;
            if (GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0) mods |= MOD_WIN;
            keys.push_back((UINT)wp | (mods << 16));
            invalidate();
            if (msg == WM_SYSKEYDOWN && !(wp == VK_F4 && focus == 0)) return 0;
            break;
        }
        case WM_SYSCHAR:
            return 0;
        case WM_DESTROY:
            g_windows.erase(std::remove(g_windows.begin(), g_windows.end(), this), g_windows.end());
            hwnd = nullptr;
            releaseTarget();
            onClosed();
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static D2D1_RECT_F d2r(Rect r) { return D2D1::RectF(r.x, r.y, r.x + r.w, r.y + r.h); }

void Window::fill(Rect r, Color c, float radius) {
    if (radius > 0) rt_->FillRoundedRectangle(D2D1::RoundedRect(d2r(r), radius, radius), brush(c));
    else rt_->FillRectangle(d2r(r), brush(c));
}

void Window::stroke(Rect r, Color c, float radius, float width, bool dashed) {
    Rect q = r.inset(width / 2);
    ID2D1StrokeStyle* st = dashed ? dash_ : nullptr;
    if (radius > 0) rt_->DrawRoundedRectangle(D2D1::RoundedRect(d2r(q), radius, radius), brush(c), width, st);
    else rt_->DrawRectangle(d2r(q), brush(c), width, st);
}

void Window::lineH(float x0, float x1, float y, Color c, float width) {
    rt_->DrawLine(D2D1::Point2F(x0, y), D2D1::Point2F(x1, y), brush(c), width);
}

void Window::ellipse(float cx, float cy, float rx, float ry, Color c) {
    rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rx, ry), brush(c));
}

void Window::text(Rect r, const std::wstring& s, float size, Color c, Weight w, Align a, float tracking) {
    if (s.empty() || r.w <= 0) return;
    IDWriteTextLayout* lay = nullptr;
    if (FAILED(g_dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), format(size, w), r.w, r.h, &lay))) return;
    lay->SetTextAlignment(a == Left ? DWRITE_TEXT_ALIGNMENT_LEADING : a == Center ? DWRITE_TEXT_ALIGNMENT_CENTER : DWRITE_TEXT_ALIGNMENT_TRAILING);
    if (tracking != 0) {
        IDWriteTextLayout1* l1 = nullptr;
        if (SUCCEEDED(lay->QueryInterface(__uuidof(IDWriteTextLayout1), (void**)&l1))) {
            l1->SetCharacterSpacing(0, tracking, 0, DWRITE_TEXT_RANGE{ 0, (UINT32)s.size() });
            l1->Release();
        }
    }
    rt_->DrawTextLayout(D2D1::Point2F(r.x, r.y), lay, brush(c), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    lay->Release();
}

float Window::textWidth(const std::wstring& s, float size, Weight w, float tracking) {
    if (s.empty()) return 0;
    IDWriteTextLayout* lay = nullptr;
    if (FAILED(g_dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), format(size, w), 10000, 100, &lay))) return 0;
    DWRITE_TEXT_METRICS m{};
    lay->GetMetrics(&m);
    lay->Release();
    return m.widthIncludingTrailingWhitespace + tracking * s.size();
}

void Window::icon(Rect r, wchar_t glyph, float size, Color c) {
    IDWriteTextFormat* f = format(size, Regular, true);
    rt_->DrawText(&glyph, 1, f, d2r(r), brush(c));
}

void Window::image(Rect r, const uint32_t* bgra, int w, int h, uint64_t key) {
    if (!bgra || w <= 0 || h <= 0) return;
    ID2D1Bitmap* bmp = nullptr;
    auto it = images_.find(key);
    if (it != images_.end()) bmp = it->second;
    else {
        if (images_.size() > 48) { for (auto& b : images_) b.second->Release(); images_.clear(); }
        D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
        if (FAILED(rt_->CreateBitmap(D2D1::SizeU(w, h), bgra, w * 4, bp, &bmp))) return;
        images_[key] = bmp;
    }
    rt_->DrawBitmap(bmp, d2r(r), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
}

void Window::logo(float x, float y, float size) {
    const float k = size / 512.0f;
    const float halfW = std::max(7.5f, 0.75f / (k * scale()));
    auto P = [&](float px, float py) { return D2D1::Point2F(x + px * k, y + py * k); };
    rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x + (10.5f - halfW) * k, y + 3 * k, x + (10.5f + halfW) * k, y + 510 * k), halfW * k, halfW * k),
                              brush(col::accent));
    ID2D1PathGeometry* g = nullptr;
    if (SUCCEEDED(g_d2d->CreatePathGeometry(&g))) {
        ID2D1GeometrySink* sk = nullptr;
        if (SUCCEEDED(g->Open(&sk))) {
            sk->BeginFigure(P(116, 93), D2D1_FIGURE_BEGIN_FILLED);
            sk->AddLine(P(396, 256.5f));
            sk->AddLine(P(116, 420));
            sk->EndFigure(D2D1_FIGURE_END_CLOSED);
            sk->Close();
            sk->Release();
            rt_->FillGeometry(g, brush(col::white));
        }
        g->Release();
    }
}

void Window::polygon(const float* xy, int n, Color c) {
    ID2D1PathGeometry* g = nullptr;
    if (n < 3 || FAILED(g_d2d->CreatePathGeometry(&g))) return;
    ID2D1GeometrySink* sk = nullptr;
    if (SUCCEEDED(g->Open(&sk))) {
        sk->BeginFigure(D2D1::Point2F(xy[0], xy[1]), D2D1_FIGURE_BEGIN_FILLED);
        for (int i = 1; i < n; ++i) sk->AddLine(D2D1::Point2F(xy[2 * i], xy[2 * i + 1]));
        sk->EndFigure(D2D1_FIGURE_END_CLOSED);
        sk->Close();
        sk->Release();
        rt_->FillGeometry(g, brush(c));
    }
    g->Release();
}

void Window::pushClip(Rect r) { rt_->PushAxisAlignedClip(d2r(r), D2D1_ANTIALIAS_MODE_ALIASED); }
void Window::popClip() { rt_->PopAxisAlignedClip(); }

bool Window::hovered(Rect r) const {
    if (!r.contains(mx, my)) return false;
    if (!inOverlay_ && popup_ && popupRect_.contains(mx, my)) return false;
    return mouseInside || down_;
}

bool Window::clicked(Rect r) {
    if (!click_ || (clickBlocked_ && !inOverlay_)) return false;
    return r.contains(clickX_, clickY_) && r.contains(downX_, downY_);
}

bool Window::clickedOutside(Rect r) const {
    return click_ && !r.contains(clickX_, clickY_);
}

bool Window::rightClicked(Rect r) {
    if (!rclick_ || (clickBlocked_ && !inOverlay_)) return false;
    return r.contains(clickX_, clickY_);
}

bool Window::pressed(Rect r) const {
    return down_ && r.contains(downX_, downY_) && r.contains(mx, my) && !(popup_ && !inOverlay_ && popupRect_.contains(mx, my));
}

float Window::takeWheel(Rect r) {
    if (wheel_ == 0 || !r.contains(mx, my) || (popup_ && !inOverlay_)) return 0;
    float w = wheel_;
    wheel_ = 0;
    return w;
}

bool Window::button(Rect r, const std::wstring& label, ButtonStyle st, wchar_t glyph, bool enabled) {
    const bool hov = enabled && hovered(r);
    Color bg = col::line, border = col::line2, fg = col::text;
    switch (st) {
        case Normal: bg = hov ? rgb(0x3a3a3a) : col::line; break;
        case Accent: bg = hov ? col::accentHi : col::accent; border = bg; fg = col::white; break;
        case Ghost:  bg = hov ? col::line : rgb(0, 0); border = rgb(0, 0); fg = hov ? col::text : col::text2; break;
        case Danger: bg = hov ? rgb(0x3a2420) : rgb(0, 0); border = hov ? rgb(0x6a3a30) : col::line2; fg = hov ? col::accentTx : col::text2; break;
    }
    if (!enabled) { bg = col::card; border = col::line; fg = col::disabled; }
    if (pressed(r) && enabled) bg = st == Accent ? col::accent : col::line2;
    fill(r, bg, 5);
    if (border.a > 0) stroke(r, border, 5);
    float tw = textWidth(label, 13, Regular);
    float total = tw + (glyph ? (label.empty() ? 12 : 19) : 0);
    float x = r.x + (r.w - total) / 2;
    if (glyph) { icon({ x, r.y, 12, r.h }, glyph, 12, fg); x += 19; }
    text({ x, r.y, tw + 2, r.h }, label, 13, fg);
    return enabled && clicked(r);
}

bool Window::iconButton(Rect r, wchar_t glyph, Color c, float size, Color hoverBg) {
    bool hov = hovered(r);
    if (hov) fill(r, hoverBg, 4);
    icon(r, glyph, size, hov ? col::text : c);
    return clicked(r);
}

bool Window::toggle(Rect r, bool& v, bool enabled) {
    Rect t{ r.x, r.y + (r.h - 20) / 2, 36, 20 };
    const bool hov = enabled && hovered(t);
    if (v) {
        fill(t, enabled ? (hov ? col::accentHi : col::accent) : col::line, 10);
        ellipse(t.r() - 10, t.y + 10, 7, 7, col::bg);
    } else {
        fill(t, col::bg, 10);
        stroke(t, hov ? col::text3 : col::line3, 10);
        ellipse(t.x + 9, t.y + 10, 6, 6, enabled ? col::text3 : col::disabled);
    }
    if (enabled && clicked(t)) { v = !v; return true; }
    return false;
}

static int g_pickId = 0, g_pickIdx = -1;

int Window::popupList(int id, Rect anchor, const std::vector<std::wstring>& options, float width) {
    if (g_pickId == id) { int i = g_pickIdx; g_pickId = 0; return i; }
    if (!popupOpen(id)) return -1;
    deferred([this, id, anchor, options, width] {
        const float itemH = 28, pad = 4;
        float h = options.size() * itemH + 2 * pad;
        float y = anchor.b() + 4;
        if (y + h > height() - 6) y = std::max(6.0f, anchor.y - 4 - h);
        float x = std::min(anchor.x, width > 0 ? this->width() - width - 6 : anchor.x);
        Rect box{ x, y, width, std::min(h, height() - 12) };
        popupRectNext_ = box;
        fill({ box.x, box.y + 3, box.w, box.h }, rgb(0, 0.35f), 7);
        fill(box, col::card, 6);
        stroke(box, col::line2, 6);
        pushClip(box);
        for (size_t i = 0; i < options.size(); ++i) {
            Rect it{ box.x + pad, box.y + pad + i * itemH, box.w - 2 * pad, itemH };
            if (hovered(it)) fill(it, col::line, 4);
            text(it.inset(10, 0), options[i], 13, col::text);
            if (clicked(it)) { g_pickId = id; g_pickIdx = (int)i; closePopup(); invalidate(); }
        }
        popClip();
    });
    return -1;
}

bool Window::dropdown(int id, Rect r, const std::vector<std::wstring>& options, int& sel, bool enabled) {
    bool changed = false;
    if (g_pickId == id) {
        if (g_pickIdx >= 0 && g_pickIdx != sel) { sel = g_pickIdx; changed = true; }
        g_pickId = 0;
    }
    const bool hov = enabled && hovered(r);
    const bool open = popupOpen(id);
    fill(r, col::card, 5);
    stroke(r, open ? col::accent : hov ? col::line3 : col::line2, 5);
    std::wstring cur = sel >= 0 && sel < (int)options.size() ? options[sel] : L"";
    text({ r.x + 10, r.y, r.w - 34, r.h }, cur, 13, enabled ? col::text : col::disabled);
    icon({ r.r() - 26, r.y, 20, r.h }, ico::chevron, 10, enabled ? col::text3 : col::disabled);
    if (enabled && clicked(r)) { if (open) closePopup(); else openPopup(id); }
    if (popupOpen(id)) {
        deferred([this, id, r, options, sel] {
            const float itemH = 28, pad = 4;
            float h = options.size() * itemH + 2 * pad;
            float y = r.b() + 4;
            if (y + h > height() - 6) y = std::max(6.0f, r.y - 4 - h);
            Rect box{ r.x, y, r.w, std::min(h, height() - 12) };
            popupRectNext_ = box;
            fill({ box.x, box.y + 3, box.w, box.h }, rgb(0, 0.35f), 7);
            fill(box, col::card, 6);
            stroke(box, col::line2, 6);
            pushClip(box);
            for (size_t i = 0; i < options.size(); ++i) {
                Rect it{ box.x + pad, box.y + pad + i * itemH, box.w - 2 * pad, itemH };
                if (hovered(it)) fill(it, col::line, 4);
                if ((int)i == sel) fill({ it.x, it.y + 7, 3, it.h - 14 }, col::accent, 1.5f);
                text(it.inset(10, 0), options[i], 13, (int)i == sel ? col::white : col::text);
                if (clicked(it)) { g_pickId = id; g_pickIdx = (int)i; closePopup(); invalidate(); }
            }
            popClip();
        });
    }
    return changed;
}

bool Window::textField(int id, Rect r, std::wstring& s, const wchar_t* placeholder, size_t maxLen) {
    bool changed = false;
    if (clicked(r)) focus = id;
    else if (focus == id && anyClick() && !r.contains(clickX_, clickY_)) focus = 0;
    const bool focused = focus == id;
    if (focused) {
        for (wchar_t c : chars) if (s.size() < maxLen) { s += c; changed = true; }
        for (UINT key : keys) {
            UINT k = key & 0xFFFF;
            if (k == VK_BACK && !s.empty()) { s.pop_back(); changed = true; }
            if (k == VK_RETURN || k == VK_ESCAPE || k == VK_TAB) focus = 0;
        }
    }
    const bool hov = hovered(r);
    fill(r, col::bg, 5);
    stroke(r, focused ? col::accent : hov ? col::line3 : col::line2, 5);
    Rect in{ r.x + 10, r.y, r.w - 20, r.h };
    if (s.empty() && !focused) text(in, placeholder ? placeholder : L"", 13, col::disabled);
    else text(in, s, 13, col::text);
    if (focused) {
        float cx = std::min(in.r(), in.x + textWidth(s, 13) + 1);
        rt_->DrawLine(D2D1::Point2F(cx, r.y + 7), D2D1::Point2F(cx, r.b() - 7), brush(col::text), 1);
    }
    return changed;
}

void Window::meter(Rect r, float level) {
    fill(r, col::bg, r.h / 2);
    if (level <= 0.0005f) return;
    float db = 20 * std::log10(level);
    float f = std::max(0.0f, std::min(1.0f, (db + 60) / 60));
    if (f > 0) fill({ r.x, r.y, std::max(r.h, r.w * f), r.h }, col::accent, r.h / 2);
}

void Window::label(Rect r, const std::wstring& s) { text(r, s, 11, col::text3, Bold, Left, 0.9f); }

bool Window::segmented(Rect r, const std::vector<std::wstring>& options, int& sel) {
    fill(r, col::bg, 6);
    stroke(r, col::line, 6);
    bool changed = false;
    float w = (r.w - 6) / options.size();
    for (size_t i = 0; i < options.size(); ++i) {
        Rect it{ r.x + 3 + i * w, r.y + 3, w, r.h - 6 };
        bool on = (int)i == sel;
        bool hov = hovered(it);
        if (on) fill(it, col::line, 4);
        else if (hov) fill(it, col::card, 4);
        text(it, options[i], 13, on ? col::white : hov ? col::text2 : col::text3, on ? Semi : Regular, Center);
        if (!on && clicked(it)) { sel = (int)i; changed = true; }
    }
    return changed;
}

}
