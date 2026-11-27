#pragma once

#include <windows.h>

#include <string>

namespace velodesk {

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

    [[nodiscard]] bool CreateRenderWindow(
        HINSTANCE hInstance,
        WNDPROC wndProc,
        void* userData,
        DesktopSurfaceInfo& outInfo,
        std::wstring* outError = nullptr);

    [[nodiscard]] bool TryAttachToDesktop(DesktopSurfaceInfo& info);
    [[nodiscard]] bool EnsureAttachedAndSized(DesktopSurfaceInfo& info, bool& outResized);
    void DestroyRenderWindow(DesktopSurfaceInfo& info);

    [[nodiscard]] static RECT ComputePrimaryMonitorRect() noexcept;
    [[nodiscard]] static bool IsFullscreenForegroundApp(HWND wallpaperHwnd) noexcept;
    [[nodiscard]] static bool IsOnBatteryPower() noexcept;
};

}  // namespace velodesk
