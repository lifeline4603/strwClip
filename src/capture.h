// own D3D11 device: AcquireNextFrame holds the device lock while it waits
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <atomic>
#include <deque>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>

class Capture {
public:
    struct Frame {
        ID3D11Texture2D* tex = nullptr;
        uint64_t seq = 0;
        UINT w = 0, h = 0;
        int slot = -1;
    };

    Capture();
    ~Capture();

    bool init(int monitorIndex, bool drawCursor = false);
    void start();
    void stop();

    Frame lockLatest();
    void  unlock();

    ID3D11Device* device() const { return encDevice_.Get(); }

    std::atomic<uint64_t> updates{0};
    bool presentedBetween(int64_t a, int64_t b);
    bool lost() const;
    std::atomic<uint64_t> reopens{0};

private:
    bool reopen();
    int  acquire(UINT timeoutMs, Microsoft::WRL::ComPtr<ID3D11Texture2D>& tex);
    bool publish(ID3D11Texture2D* tex);
    void run();

    struct Slot {
        Microsoft::WRL::ComPtr<ID3D11Texture2D>  capTex;
        Microsoft::WRL::ComPtr<IDXGIKeyedMutex>  capMutex;
        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> capRtv;
        Microsoft::WRL::ComPtr<ID3D11Texture2D>  encTex;
        Microsoft::WRL::ComPtr<IDXGIKeyedMutex>  encMutex;
        UINT w = 0, h = 0;
        DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
        uint64_t seq = 0;
    };
    bool allocSlot(Slot& s, const D3D11_TEXTURE2D_DESC& d);

    struct Cursor;
    std::unique_ptr<Cursor> cursor_;
    bool pointerUpdate(const DXGI_OUTDUPL_FRAME_INFO& info);
    void drawCursor(Slot& s);

    Microsoft::WRL::ComPtr<ID3D11Device>           encDevice_;
    Microsoft::WRL::ComPtr<ID3D11Device>           capDevice_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext>    capCtx_;
    Microsoft::WRL::ComPtr<IDXGIOutput1>           output_;
    Microsoft::WRL::ComPtr<IDXGIOutputDuplication> dup_;

    Slot        slots_[3];
    int         latest_  = -1;
    int         reading_ = -1;
    int         held_    = -1;
    uint64_t    seq_     = 0;
    std::mutex  m_;

    std::deque<int64_t> presents_;
    std::mutex  pm_;
    std::atomic<uint64_t> failingSince_{0};
    std::thread       thread_;
    std::atomic<bool> stop_{false};
};
