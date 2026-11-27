#include "engine/desktop_hook.h"
#include "common/win_helpers.h"

#include <dwmapi.h>
#include <shellapi.h>

#include <cwchar>

namespace zeroframe {
namespace {

struct DefViewSearch {
    HWND owner = nullptr;
    HWND defView = nullptr;
};

[[nodiscard]] bool IsWindowClass(HWND hwnd, const wchar_t* clsName) noexcept {
    if (!hwnd) return false;
    wchar_t buf[128]{};
    const int len = ::GetClassNameW(hwnd, buf, ARRAYSIZE(buf));
    return len > 0 && ::_wcsicmp(buf, clsName) == 0;
}

BOOL CALLBACK EnumDefViewProc(HWND hwnd, LPARAM lParam) noexcept {
    auto* search = reinterpret_cast<DefViewSearch*>(lParam);
    HWND def = ::FindWindowExW(hwnd, nullptr, L"SHELLDLL_DefView", nullptr);
    if (def) {
        search->owner = hwnd;
        search->defView = def;
        return FALSE;
    }
    return TRUE;
}

[[nodiscard]] HWND FindChildWorkerWBehindDefView(HWND parent, HWND defView) noexcept {
    if (defView) {
        HWND child = defView;
        while ((child = ::FindWindowExW(parent, child, L"WorkerW", nullptr)) != nullptr) {
            if (!::FindWindowExW(child, nullptr, L"SHELLDLL_DefView", nullptr)) {
                return child;
            }
        }
    }

    HWND candidate = nullptr;
    HWND child = nullptr;
    while ((child = ::FindWindowExW(parent, child, L"WorkerW", nullptr)) != nullptr) {
        if (!::FindWindowExW(child, nullptr, L"SHELLDLL_DefView", nullptr)) {
            candidate = child;
        }
    }
    return candidate;
}

[[nodiscard]] HWND FindSiblingWorkerWAfter(HWND defViewOwner) noexcept {
    HWND sibling = defViewOwner;
    while ((sibling = ::FindWindowExW(nullptr, sibling, L"WorkerW", nullptr)) != nullptr) {
        if (!::FindWindowExW(sibling, nullptr, L"SHELLDLL_DefView", nullptr)) {
            return sibling;
        }
    }
    return nullptr;
}

[[nodiscard]] bool ProbeDesktopTarget(
    HWND& outProgman,
    HWND& outDefView,
    HWND& outParent,
    DesktopAttachMode& outMode) noexcept {

    HWND progman = ::FindWindowW(L"Progman", nullptr);
    if (!progman) {
        return false;
    }

    // Trigger Explorer to create/raise the desktop WorkerW host.
    DWORD_PTR msgRes = 0;
    ::SendMessageTimeoutW(progman, 0x052C, 0x0D, 0x1, SMTO_NORMAL, 250, &msgRes);

    DefViewSearch search{};
    search.defView = ::FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr);
    if (search.defView) {
        search.owner = progman;
    } else {
        ::EnumWindows(EnumDefViewProc, reinterpret_cast<LPARAM>(&search));
    }

    if (!search.defView || !search.owner) {
        return false;
    }

    HWND targetParent = nullptr;
    DesktopAttachMode mode = DesktopAttachMode::None;

    if (search.owner == progman) {
        // Windows 11 24H2+ RaisedDesktop: SHELLDLL_DefView & WorkerW live inside Progman.
        HWND childWorker = FindChildWorkerWBehindDefView(progman, search.defView);
        if (!childWorker) {
            ::SendMessageTimeoutW(progman, 0x052C, 0, 0, SMTO_NORMAL, 250, &msgRes);
            childWorker = FindChildWorkerWBehindDefView(progman, search.defView);
        }
        if (childWorker) {
            targetParent = childWorker;
            mode = DesktopAttachMode::ProgmanChildWorkerW;
        } else {
            targetParent = progman;
            mode = DesktopAttachMode::ProgmanDirectBehindDefView;
        }
    } else {
        // Windows 10 & Windows 11 < 24H2: top-level WorkerW sibling behind DefView owner.
        HWND sibling = FindSiblingWorkerWAfter(search.owner);
        if (!sibling) {
            ::SendMessageTimeoutW(progman, 0x052C, 0, 0, SMTO_NORMAL, 250, &msgRes);
            search = {};
            ::EnumWindows(EnumDefViewProc, reinterpret_cast<LPARAM>(&search));
            if (search.owner && search.owner != progman) {
                sibling = FindSiblingWorkerWAfter(search.owner);
            }
        }
        if (sibling) {
            targetParent = sibling;
            mode = DesktopAttachMode::TopLevelWorkerW;
        } else {
            targetParent = progman;
            mode = DesktopAttachMode::ProgmanDirectBehindDefView;
        }
    }

    outProgman = progman;
    outDefView = search.defView;
    outParent = targetParent;
    outMode = mode;
    return targetParent != nullptr;
}

void ApplyAttachmentAndGeometry(DesktopSurfaceInfo& info) noexcept {
    info.screenRect = DesktopHook::ComputePrimaryMonitorRect();
    const LONG width = info.screenRect.right - info.screenRect.left;
    const LONG height = info.screenRect.bottom - info.screenRect.top;

    RECT mapped = info.screenRect;
    ::MapWindowPoints(HWND_DESKTOP, info.parentHwnd, reinterpret_cast<LPPOINT>(&mapped), 2);

    LONG_PTR style = ::GetWindowLongPtrW(info.wallpaperHwnd, GWL_STYLE);
    style &= ~static_cast<LONG_PTR>(WS_POPUP);
    style |= static_cast<LONG_PTR>(WS_CHILD | WS_CLIPSIBLINGS);
    ::SetWindowLongPtrW(info.wallpaperHwnd, GWL_STYLE, style);

    LONG_PTR exStyle = ::GetWindowLongPtrW(info.wallpaperHwnd, GWL_EXSTYLE);
    exStyle |= static_cast<LONG_PTR>(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT);

    const bool useLayered =
        (info.mode == DesktopAttachMode::ProgmanChildWorkerW ||
         info.mode == DesktopAttachMode::ProgmanDirectBehindDefView);
    if (useLayered) {
        exStyle |= static_cast<LONG_PTR>(WS_EX_LAYERED);
    }
    ::SetWindowLongPtrW(info.wallpaperHwnd, GWL_EXSTYLE, exStyle);

    if (useLayered) {
        ::SetLayeredWindowAttributes(info.wallpaperHwnd, 0, 255, LWA_ALPHA);
    }

    HWND insertAfter = HWND_TOP;
    if (info.mode == DesktopAttachMode::ProgmanDirectBehindDefView && info.defViewHwnd) {
        insertAfter = info.defViewHwnd;
    }

    ::SetWindowPos(
        info.wallpaperHwnd,
        insertAfter,
        mapped.left,
        mapped.top,
        width,
        height,
        SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_SHOWWINDOW);

    if (info.mode == DesktopAttachMode::ProgmanChildWorkerW && !::IsWindowVisible(info.parentHwnd)) {
        ::ShowWindow(info.parentHwnd, SW_SHOWNA);
    }

    ::ShowWindow(info.wallpaperHwnd, SW_SHOWNOACTIVATE);
}

}  // namespace

RECT DesktopHook::ComputePrimaryMonitorRect() noexcept {
    const int w = ::GetSystemMetrics(SM_CXSCREEN);
    const int h = ::GetSystemMetrics(SM_CYSCREEN);
    return RECT{0, 0, w > 0 ? w : 1920, h > 0 ? h : 1080};
}

bool DesktopHook::CreateRenderWindow(
    HINSTANCE hInstance,
    WNDPROC wndProc,
    void* userData,
    DesktopSurfaceInfo& outInfo,
    std::wstring* outError) {

    outInfo = DesktopSurfaceInfo{};
    outInfo.screenRect = ComputePrimaryMonitorRect();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = wndProc;
    wc.hInstance = hInstance;
    wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kRenderWindowClass;
    if (::RegisterClassExW(&wc) == 0 && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        if (outError) *outError = L"RegisterClassExW failed: " + FormatHResult(HRESULT_FROM_WIN32(::GetLastError()));
        return false;
    }

    const int width = outInfo.screenRect.right - outInfo.screenRect.left;
    const int height = outInfo.screenRect.bottom - outInfo.screenRect.top;

    // Create unattached borderless WS_POPUP window (hidden until attached to WorkerW)
    // so D3D11 + IMFMediaEngine can pre-warm GPU frames while explorer.exe boots.
    HWND hwnd = ::CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT,
        kRenderWindowClass,
        L"ZeroFrame Render Surface",
        WS_POPUP,
        outInfo.screenRect.left,
        outInfo.screenRect.top,
        width,
        height,
        nullptr,
        nullptr,
        hInstance,
        userData);

    if (!hwnd) {
        if (outError) *outError = L"CreateWindowExW failed: " + FormatHResult(HRESULT_FROM_WIN32(::GetLastError()));
        return false;
    }

    outInfo.wallpaperHwnd = hwnd;
    return true;
}

bool DesktopHook::TryAttachToDesktop(DesktopSurfaceInfo& info) {
    if (!info.wallpaperHwnd || !::IsWindow(info.wallpaperHwnd)) {
        return false;
    }

    HWND progman = nullptr;
    HWND defView = nullptr;
    HWND parent = nullptr;
    DesktopAttachMode mode = DesktopAttachMode::None;
    if (!ProbeDesktopTarget(progman, defView, parent, mode)) {
        return false;
    }

    if (::GetParent(info.wallpaperHwnd) != parent) {
        if (::SetParent(info.wallpaperHwnd, parent) == nullptr && ::GetLastError() != 0) {
            return false;
        }
    }

    info.progmanHwnd = progman;
    info.defViewHwnd = defView;
    info.parentHwnd = parent;
    info.mode = mode;
    info.attached = true;

    ApplyAttachmentAndGeometry(info);
    return true;
}

bool DesktopHook::EnsureAttachedAndSized(DesktopSurfaceInfo& info, bool& outResized) {
    outResized = false;
    if (!info.wallpaperHwnd || !::IsWindow(info.wallpaperHwnd)) {
        return false;
    }

    const RECT desired = ComputePrimaryMonitorRect();
    const bool sizeChanged =
        desired.right != info.screenRect.right || desired.bottom != info.screenRect.bottom;
    const bool parentInvalid =
        !info.attached || !info.parentHwnd || !::IsWindow(info.parentHwnd) ||
        ::GetParent(info.wallpaperHwnd) != info.parentHwnd;

    if (!sizeChanged && !parentInvalid) {
        return true;
    }

    if (parentInvalid) {
        if (!TryAttachToDesktop(info)) {
            return false;
        }
        outResized = sizeChanged;
        return true;
    }

    ApplyAttachmentAndGeometry(info);
    outResized = sizeChanged;
    return true;
}

void DesktopHook::DestroyRenderWindow(DesktopSurfaceInfo& info) {
    if (info.wallpaperHwnd && ::IsWindow(info.wallpaperHwnd)) {
        ::DestroyWindow(info.wallpaperHwnd);
    }
    info = DesktopSurfaceInfo{};
}

bool DesktopHook::IsFullscreenForegroundApp(HWND wallpaperHwnd) noexcept {
    QUERY_USER_NOTIFICATION_STATE quns = QUNS_ACCEPTS_NOTIFICATIONS;
    if (SUCCEEDED(::SHQueryUserNotificationState(&quns))) {
        if (quns == QUNS_RUNNING_D3D_FULL_SCREEN || quns == QUNS_PRESENTATION_MODE) {
            return true;
        }
    }

    HWND fg = ::GetForegroundWindow();
    if (!fg || fg == wallpaperHwnd || fg == ::GetDesktopWindow() || fg == ::GetShellWindow()) {
        return false;
    }

    DWORD fgPid = 0;
    ::GetWindowThreadProcessId(fg, &fgPid);
    if (fgPid == ::GetCurrentProcessId()) {
        return false;
    }

    if (!::IsWindowVisible(fg) || ::IsIconic(fg)) {
        return false;
    }

    DWORD cloaked = 0;
    if (SUCCEEDED(::DwmGetWindowAttribute(fg, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
        return false;
    }

    if (IsWindowClass(fg, L"Progman") ||
        IsWindowClass(fg, L"WorkerW") ||
        IsWindowClass(fg, L"Shell_TrayWnd") ||
        IsWindowClass(fg, L"Shell_SecondaryTrayWnd") ||
        IsWindowClass(fg, L"NotifyIconOverflowWindow") ||
        IsWindowClass(fg, L"TaskListThumbnailWnd")) {
        return false;
    }

    HMONITOR fgMon = ::MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
    if (!fgMon) {
        return false;
    }

    if (wallpaperHwnd && ::IsWindow(wallpaperHwnd)) {
        HMONITOR wpMon = ::MonitorFromWindow(wallpaperHwnd, MONITOR_DEFAULTTOPRIMARY);
        if (wpMon && fgMon != wpMon) {
            return false;
        }
    }

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!::GetMonitorInfoW(fgMon, &mi)) {
        return false;
    }

    RECT fgRect{};
    if (!::GetWindowRect(fg, &fgRect)) {
        return false;
    }

    return fgRect.left <= mi.rcMonitor.left &&
           fgRect.top <= mi.rcMonitor.top &&
           fgRect.right >= mi.rcMonitor.right &&
           fgRect.bottom >= mi.rcMonitor.bottom;
}

bool DesktopHook::IsOnBatteryPower() noexcept {
    SYSTEM_POWER_STATUS sps{};
    if (!::GetSystemPowerStatus(&sps)) {
        return false;
    }
    return sps.ACLineStatus == 0;
}

}  // namespace zeroframe
