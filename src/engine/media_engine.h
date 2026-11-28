#pragma once

#include <d3d11.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mfmediaengine.h>
#include <wrl/client.h>

#include <atomic>
#include <mutex>
#include <string>
#include <thread>

namespace velodesk {

/**
 * @brief Hardware-accelerated D3D11 + IMFMediaEngine playback engine supporting
 *        GPU pre-warming before WorkerW exists, zero-burst muted startup, VBlank pacing,
 *        reusable ID3D11Texture2D swap-chain target, and zero-GPU/CPU sleep when paused.
 */
class MediaEnginePlayer final {
public:
    MediaEnginePlayer();
    ~MediaEnginePlayer();

    MediaEnginePlayer(const MediaEnginePlayer&) = delete;
    MediaEnginePlayer& operator=(const MediaEnginePlayer&) = delete;

    [[nodiscard]] bool Initialize(HWND targetHwnd, UINT width, UINT height, std::wstring* outError = nullptr);
    void Shutdown();

    [[nodiscard]] bool LoadSource(
        const std::wstring& videoPath,
        bool muted,
        double volume,
        bool fillModeCrop,
        bool startPlaying,
        std::wstring* outError = nullptr);

    void ClearSource();

    [[nodiscard]] bool Resize(UINT width, UINT height);

    void SetPaused(bool paused);
    void SetMuted(bool muted, double volume);
    void SetFillModeCrop(bool crop);

    [[nodiscard]] bool IsPaused() const noexcept { return paused_.load(std::memory_order_acquire); }
    [[nodiscard]] bool IsReady() const noexcept { return mediaReady_.load(std::memory_order_acquire); }
    [[nodiscard]] bool HasError() const noexcept { return mediaError_.load(std::memory_order_acquire); }
    [[nodiscard]] bool IsMuted() const noexcept { return muted_.load(std::memory_order_acquire); }

    void OnMediaEngineEvent(DWORD event);

private:
    [[nodiscard]] bool CreateDeviceAndSwapChain(HWND targetHwnd, UINT width, UINT height, std::wstring* outError);
    [[nodiscard]] bool CreateMediaEngine(std::wstring* outError);
    [[nodiscard]] bool EnsureReusableBackBufferLocked();
    [[nodiscard]] bool RecoverLostDevice();
    void RenderThreadMain();
    void RenderSingleFrameLocked();
    [[nodiscard]] MFVideoNormalizedRect ComputeSourceRect(UINT targetWidth, UINT targetHeight) const noexcept;

    HWND targetHwnd_ = nullptr;
    UINT width_ = 0;
    UINT height_ = 0;
    UINT videoWidth_ = 0;
    UINT videoHeight_ = 0;
    UINT resetToken_ = 0;

    Microsoft::WRL::ComPtr<ID3D11Device> d3dDevice_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> d3dContext_;
    Microsoft::WRL::ComPtr<ID3D11Multithread> d3dMultithread_;
    Microsoft::WRL::ComPtr<IDXGIFactory2> dxgiFactory_;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> swapChain_;
    // Reusable single ID3D11Texture2D render target for TransferVideoFrame (avoid per-frame GetBuffer churn).
    Microsoft::WRL::ComPtr<ID3D11Texture2D> reusableBackBuffer_;
    Microsoft::WRL::ComPtr<IDXGIOutput> primaryOutput_;
    Microsoft::WRL::ComPtr<IMFDXGIDeviceManager> dxgiDeviceManager_;
    Microsoft::WRL::ComPtr<IMFMediaEngine> mediaEngine_;
    Microsoft::WRL::ComPtr<IMFMediaEngineNotify> notifyCallback_;

    HANDLE wakeEvent_ = nullptr;
    std::jthread renderThread_;
    mutable std::mutex engineMutex_;

    double currentVolume_ = 0.50;

    std::atomic<bool> stopRequested_{false};
    std::atomic<bool> paused_{false};
    std::atomic<bool> prewarmFramePending_{false};
    std::atomic<bool> mediaReady_{false};
    std::atomic<bool> mediaError_{false};
    std::atomic<bool> muted_{true};
    std::atomic<bool> fillModeCrop_{true};
    std::atomic<bool> deviceLost_{false};
};

}  // namespace velodesk
