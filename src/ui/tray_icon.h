#pragma once

#include <windows.h>

#include <functional>

namespace zeroframe {

struct TrayCallbacks {
    std::function<void()> onOpenGui;
    std::function<void()> onTogglePause;
    std::function<void()> onToggleMute;
    std::function<void()> onExitApp;
    std::function<bool()> queryPaused;
    std::function<bool()> queryMuted;
};

/**
 * @brief Lightweight Win32 System Tray icon controller using Shell_NotifyIconW.
 */
class TrayIcon final {
public:
    static constexpr UINT kCallbackMessage = WM_APP + 20;

    TrayIcon() = default;
    ~TrayIcon();

    TrayIcon(const TrayIcon&) = delete;
    TrayIcon& operator=(const TrayIcon&) = delete;

    bool Create(HWND ownerHwnd, TrayCallbacks callbacks);
    void Destroy();
    void UpdateTooltip(const wchar_t* text);
    void HandleMessage(WPARAM wParam, LPARAM lParam);

private:
    void ShowContextMenu();

    HWND ownerHwnd_ = nullptr;
    TrayCallbacks callbacks_;
    bool created_ = false;
};

}  // namespace zeroframe
