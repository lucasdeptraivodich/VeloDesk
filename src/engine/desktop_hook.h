#pragma once

#include <windows.h>

#include <string>

namespace zeroframe {

enum class DesktopAttachMode {
    None = 0,
    TopLevelWorkerW,
    ProgmanChildWorkerW,
    ProgmanDirectBehindDefView
};

struct DesktopSurfaceInfo {
    HWND wallpaperHwnd = nullptr;
    HWND parentHwnd = nullptr;
    HWND progmanHwnd = nullptr;
    HWND defViewHwnd = nullptr;
    DesktopAttachMode mode = DesktopAttachMode::None;
    RECT screenRect{};
    bool attached = false;
};

/**
 * @brief Manages render-surface creation (for immediate GPU pre-warming before explorer.exe finishes),
 *        5ms Progman/WorkerW discovery & attachment (Win10 & Win11 24H2+), fullscreen & battery checks.
 */
class DesktopHook final {
public:
    DesktopHook() = default;
    ~DesktopHook() = default;

    DesktopHook(const DesktopHook&) = delete;
    DesktopHook& operator=(const DesktopHook&) = delete;

    /**
     * @brief Creates the borderless WS_POPUP render surface window (initially hidden until attached)
     *        so D3D11 & IMFMediaEngine can pre-warm video frames while explorer.exe initializes.
     */
    [[nodiscard]] bool CreateRenderWindow(
        HINSTANCE hInstance,
        WNDPROC wndProc,
        void* userData,
        DesktopSurfaceInfo& outInfo,
        std::wstring* outError = nullptr);

    /**
     * @brief Non-blocking probe & attach into WorkerW behind SHELLDLL_DefView.
     *        Safe to call every 5ms at logon until explorer.exe creates Progman/SHELLDLL_DefView.
     */
    [[nodiscard]] bool TryAttachToDesktop(DesktopSurfaceInfo& info);

    /**
     * @brief Verifies parent validity & monitor geometry, reattaching or resizing if changed.
     */
    [[nodiscard]] bool EnsureAttachedAndSized(DesktopSurfaceInfo& info, bool& outResized);

    void DestroyRenderWindow(DesktopSurfaceInfo& info);

    [[nodiscard]] static RECT ComputePrimaryMonitorRect() noexcept;
    [[nodiscard]] static bool IsFullscreenForegroundApp(HWND wallpaperHwnd) noexcept;
    [[nodiscard]] static bool IsOnBatteryPower() noexcept;
};

}  // namespace zeroframe
