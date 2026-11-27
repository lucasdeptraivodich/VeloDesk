#include "ui/tray_icon.h"

#include <shellapi.h>

#include <cwchar>

namespace zeroframe {
namespace {

constexpr UINT kTrayUid = 1;

enum TrayMenuId : UINT {
    IDM_OPEN_GUI = 4001,
    IDM_TOGGLE_PAUSE = 4002,
    IDM_TOGGLE_MUTE = 4003,
    IDM_EXIT_APP = 4004
};

}  // namespace

TrayIcon::~TrayIcon() {
    Destroy();
}

bool TrayIcon::Create(HWND ownerHwnd, TrayCallbacks callbacks) {
    Destroy();
    ownerHwnd_ = ownerHwnd;
    callbacks_ = std::move(callbacks);

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = ownerHwnd_;
    nid.uID = kTrayUid;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = kCallbackMessage;
    nid.hIcon = ::LoadIconW(nullptr, IDI_APPLICATION);
    ::wcscpy_s(nid.szTip, L"ZeroFrame Live Wallpaper");

    created_ = (::Shell_NotifyIconW(NIM_ADD, &nid) != FALSE);
    return created_;
}

void TrayIcon::Destroy() {
    if (!created_) {
        return;
    }
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = ownerHwnd_;
    nid.uID = kTrayUid;
    ::Shell_NotifyIconW(NIM_DELETE, &nid);
    created_ = false;
    ownerHwnd_ = nullptr;
}

void TrayIcon::UpdateTooltip(const wchar_t* text) {
    if (!created_ || !text) {
        return;
    }
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = ownerHwnd_;
    nid.uID = kTrayUid;
    nid.uFlags = NIF_TIP;
    ::wcsncpy_s(nid.szTip, text, _TRUNCATE);
    ::Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void TrayIcon::HandleMessage(WPARAM /*wParam*/, LPARAM lParam) {
    const UINT msg = static_cast<UINT>(LOWORD(lParam));
    if (msg == WM_LBUTTONUP || msg == WM_LBUTTONDBLCLK) {
        if (callbacks_.onOpenGui) {
            callbacks_.onOpenGui();
        }
    } else if (msg == WM_RBUTTONUP || msg == WM_CONTEXTMENU) {
        ShowContextMenu();
    }
}

void TrayIcon::ShowContextMenu() {
    POINT pt{};
    ::GetCursorPos(&pt);

    const bool paused = callbacks_.queryPaused ? callbacks_.queryPaused() : false;
    const bool muted = callbacks_.queryMuted ? callbacks_.queryMuted() : true;

    HMENU menu = ::CreatePopupMenu();
    if (!menu) return;

    ::AppendMenuW(menu, MF_STRING, IDM_OPEN_GUI, L"Open ZeroFrame");
    ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(menu, MF_STRING, IDM_TOGGLE_PAUSE, paused ? L"Resume" : L"Pause");
    ::AppendMenuW(menu, MF_STRING, IDM_TOGGLE_MUTE, muted ? L"Unmute" : L"Mute");
    ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(menu, MF_STRING, IDM_EXIT_APP, L"Exit");

    ::SetMenuDefaultItem(menu, IDM_OPEN_GUI, FALSE);
    ::SetForegroundWindow(ownerHwnd_);

    const UINT cmd = ::TrackPopupMenu(
        menu,
        TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN,
        pt.x,
        pt.y,
        0,
        ownerHwnd_,
        nullptr);
    ::PostMessageW(ownerHwnd_, WM_NULL, 0, 0);
    ::DestroyMenu(menu);

    switch (cmd) {
        case IDM_OPEN_GUI:
            if (callbacks_.onOpenGui) callbacks_.onOpenGui();
            break;
        case IDM_TOGGLE_PAUSE:
            if (callbacks_.onTogglePause) callbacks_.onTogglePause();
            break;
        case IDM_TOGGLE_MUTE:
            if (callbacks_.onToggleMute) callbacks_.onToggleMute();
            break;
        case IDM_EXIT_APP:
            if (callbacks_.onExitApp) callbacks_.onExitApp();
            break;
        default:
            break;
    }
}

}  // namespace zeroframe
