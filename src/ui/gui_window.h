#pragma once

#include "common/config_manager.h"

#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace velodesk {

struct RuntimeStatus {
    bool hasActiveWallpaper = false;
    bool mediaReady = false;
    bool mediaError = false;
    bool userPaused = false;
    bool fullscreenPaused = false;
    bool batteryPaused = false;
    bool sessionLocked = false;
    bool muted = true;
    double volume = 0.50;
    bool fillModeCrop = true;
    bool pauseOnFullscreen = true;
    bool pauseOnBattery = false;
    bool serviceInstalled = false;
};

struct GuiCallbacks {
    std::function<void(const std::wstring& videoPath)> onAddMp4;
    std::function<void(const std::wstring& wallpaperId)> onSelectWallpaper;
    std::function<void(const std::wstring& wallpaperId)> onDeleteWallpaper;
    std::function<void()> onTogglePlayPause;
    std::function<void()> onToggleMute;
    std::function<void(double volume)> onSetVolume;
    std::function<void()> onToggleInstantBootService;
    std::function<void()> onTogglePauseFullscreen;
    std::function<void()> onTogglePauseBattery;
    std::function<void()> onToggleFillMode;
    std::function<void()> onGuiHidden;
    std::function<AppConfig()> queryConfig;
    std::function<RuntimeStatus()> queryStatus;
};

/**
 * @brief Lazy-loaded hardware-accelerated Direct2D dark-mode GUI.
 *        Does not allocate HWND, Direct2D factories, or thumbnail bitmaps in --autostart
 *        until Show() is invoked, and releases all GPU/D2D resources on Hide() ([X] -> Tray).
 */
class GuiWindow final {
public:
    GuiWindow() = default;
    ~GuiWindow();

    GuiWindow(const GuiWindow&) = delete;
    GuiWindow& operator=(const GuiWindow&) = delete;

    void Initialize(HINSTANCE hInstance, GuiCallbacks callbacks);
    void Destroy();
    void Show();
    void Hide();
    void Refresh();

    [[nodiscard]] HWND hwnd() const noexcept { return hwnd_; }
    [[nodiscard]] bool IsVisible() const noexcept;

private:
    enum class HitTarget {
        None = 0,
        AddMp4Btn,
        Card,
        CardDelete,
        PlayPauseBtn,
        MuteBtn,
        VolumeSlider,
        ToggleInstantBoot,
        ToggleFullscreenPause,
        ToggleBatteryPause,
        ToggleFillMode
    };

    struct CardLayout {
        D2D1_RECT_F cardRect{};
        D2D1_RECT_F thumbRect{};
        D2D1_RECT_F labelRect{};
        D2D1_RECT_F deleteRect{};
        std::wstring id;
        std::wstring name;
        std::wstring thumbPath;
        bool active = false;
    };

    static LRESULT CALLBACK StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    bool EnsureWindowCreated();
    bool EnsureDeviceIndependentResources();
    bool EnsureRenderTarget();
    void ReleaseAllD2dResources();
    ID2D1Bitmap* GetOrLoadThumbnail(const std::wstring& id, const std::wstring& thumbPath);

    void ComputeLayout(const AppConfig& cfg);
    void Render();
    void DrawToggleSwitch(
        const D2D1_RECT_F& rowRect,
        const wchar_t* title,
        bool checked,
        bool hovered);

    HitTarget HitTest(float dipX, float dipY, int* outCardIdx = nullptr) const noexcept;
    void UpdateVolumeFromDipX(float dipX);
    void OpenMp4PickerDialog();

    HINSTANCE hInstance_ = nullptr;
    HWND hwnd_ = nullptr;
    HICON iconBig_ = nullptr;
    HICON iconSmall_ = nullptr;
    UINT dpi_ = 96;
    GuiCallbacks callbacks_;

    Microsoft::WRL::ComPtr<ID2D1Factory> d2dFactory_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwriteFactory_;
    Microsoft::WRL::ComPtr<IWICImagingFactory> wicFactory_;
    Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> renderTarget_;

    Microsoft::WRL::ComPtr<IDWriteTextFormat> titleFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> subtitleFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> sectionFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> bodyFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> smallFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> badgeFormat_;

    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
    std::unordered_map<std::wstring, Microsoft::WRL::ComPtr<ID2D1Bitmap>> thumbCache_;

    float dipWidth_ = 920.0f;
    float dipHeight_ = 640.0f;
    float scrollY_ = 0.0f;
    float maxScrollY_ = 0.0f;

    D2D1_RECT_F addBtnRect_{};
    D2D1_RECT_F galleryAreaRect_{};
    D2D1_RECT_F dockRect_{};
    D2D1_RECT_F playPauseRect_{};
    D2D1_RECT_F muteRect_{};
    D2D1_RECT_F volumeTrackRect_{};
    D2D1_RECT_F toggleBootRect_{};
    D2D1_RECT_F toggleFullscreenRect_{};
    D2D1_RECT_F toggleBatteryRect_{};
    D2D1_RECT_F toggleFillRect_{};
    std::vector<CardLayout> cards_;

    HitTarget hoverTarget_ = HitTarget::None;
    int hoverCardIdx_ = -1;
    bool draggingVolume_ = false;
    bool trackingMouseLeave_ = false;
};

}  // namespace velodesk
