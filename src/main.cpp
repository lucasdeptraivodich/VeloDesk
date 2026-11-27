#include "common/config_manager.h"
#include "common/win_helpers.h"
#include "engine/desktop_hook.h"
#include "engine/frame_extractor.h"
#include "engine/media_engine.h"
#include "ui/gui_window.h"
#include "ui/tray_icon.h"

#include <mfapi.h>
#include <shellapi.h>
#include <winsvc.h>
#include <wtsapi32.h>

#include <algorithm>
#include <filesystem>
#include <string>

namespace {

constexpr UINT_PTR kAttachTimerId = 1;
constexpr UINT kAttachIntervalMs = 5;

constexpr UINT_PTR kHealthTimerId = 2;
constexpr UINT kHealthIntervalMs = 500;

struct ZeroFrameApp {
    HINSTANCE hInstance = nullptr;
    HWND controlHwnd = nullptr;

    zeroframe::AppConfig config;
    zeroframe::DesktopHook desktopHook;
    zeroframe::DesktopSurfaceInfo surfaceInfo;
    zeroframe::MediaEnginePlayer player;
    zeroframe::GuiWindow gui;
    zeroframe::TrayIcon tray;

    bool engineInitialized = false;
    bool autostartAttachPending = false;
    bool fullscreenPaused = false;
    bool batteryPaused = false;
    bool sessionLocked = false;
    bool serviceInstalled = false;
};

void EnablePerMonitorDpiAwareness() noexcept {
    using SetDpiCtxFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
    if (HMODULE user32 = ::GetModuleHandleW(L"user32.dll")) {
        auto fn = reinterpret_cast<SetDpiCtxFn>(::GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
        if (fn && fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
            return;
        }
    }
    ::SetProcessDPIAware();
}

[[nodiscard]] bool QueryServiceInstalled() noexcept {
    SC_HANDLE scm = ::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return false;
    SC_HANDLE svc = ::OpenServiceW(scm, zeroframe::kServiceName, SERVICE_QUERY_STATUS);
    const bool installed = (svc != nullptr);
    if (svc) ::CloseServiceHandle(svc);
    ::CloseServiceHandle(scm);
    return installed;
}

void UpdateEffectivePlayback(ZeroFrameApp& app) {
    if (!app.engineInitialized) {
        return;
    }
    const bool waitingDesktop = !app.surfaceInfo.attached;
    const bool shouldPause =
        waitingDesktop ||
        app.config.activeVideoPath.empty() ||
        app.config.userPaused ||
        app.fullscreenPaused ||
        app.batteryPaused ||
        app.sessionLocked;
    app.player.SetPaused(shouldPause);
}

LRESULT CALLBACK RenderSurfaceWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_NCHITTEST:
            return HTTRANSPARENT;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            ::BeginPaint(hwnd, &ps);
            ::EndPaint(hwnd, &ps);
            return 0;
        }
        default:
            return ::DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

void EnsureEngineStartedAndLoad(ZeroFrameApp& app, bool allowPrewarmOnly) {
    std::wstring err;
    if (!app.engineInitialized) {
        if (!app.desktopHook.CreateRenderWindow(app.hInstance, RenderSurfaceWndProc, &app, app.surfaceInfo, &err)) {
            return;
        }
        const UINT w = static_cast<UINT>(app.surfaceInfo.screenRect.right - app.surfaceInfo.screenRect.left);
        const UINT h = static_cast<UINT>(app.surfaceInfo.screenRect.bottom - app.surfaceInfo.screenRect.top);
        if (!app.player.Initialize(app.surfaceInfo.wallpaperHwnd, w, h, &err)) {
            app.desktopHook.DestroyRenderWindow(app.surfaceInfo);
            return;
        }
        app.engineInitialized = true;
    }

    if (!app.config.activeVideoPath.empty() && std::filesystem::exists(app.config.activeVideoPath)) {
        const bool attachedNow = app.surfaceInfo.attached || app.desktopHook.TryAttachToDesktop(app.surfaceInfo);
        const bool startPlayingNow =
            attachedNow &&
            !app.config.userPaused &&
            !app.fullscreenPaused &&
            !app.batteryPaused &&
            !app.sessionLocked;

        static_cast<void>(app.player.LoadSource(
            app.config.activeVideoPath,
            app.config.muted,
            app.config.volume,
            app.config.fillModeCrop,
            startPlayingNow,
            &err));

        if (!attachedNow && allowPrewarmOnly && app.controlHwnd) {
            app.autostartAttachPending = true;
            ::SetTimer(app.controlHwnd, kAttachTimerId, kAttachIntervalMs, nullptr);
        }
    }

    UpdateEffectivePlayback(app);
}

void ActivateWallpaperItem(ZeroFrameApp& app, const zeroframe::WallpaperItem& item) {
    app.config.activeId = item.id;
    app.config.activeVideoPath = item.videoPath;
    app.config.activeThumbPath = item.thumbPath;
    app.config.userPaused = false;
    zeroframe::ConfigManager::Save(app.config);

    // Sync first frame immediately as static Windows desktop wallpaper for seamless boot/lockscreen continuity.
    if (!item.thumbPath.empty() && std::filesystem::exists(item.thumbPath)) {
        static_cast<void>(zeroframe::ApplyDesktopWallpaper(item.thumbPath));
    }

    EnsureEngineStartedAndLoad(app, false);
    if (app.engineInitialized && !app.surfaceInfo.attached && app.controlHwnd) {
        ::SetTimer(app.controlHwnd, kAttachTimerId, kAttachIntervalMs, nullptr);
    }
    app.gui.Refresh();
}

void AddMp4ToLibraryAndActivate(ZeroFrameApp& app, const std::wstring& videoPath) {
    std::error_code ec;
    const std::filesystem::path absPath = std::filesystem::absolute(videoPath, ec);
    if (!std::filesystem::exists(absPath, ec) || std::filesystem::is_directory(absPath, ec)) {
        return;
    }

    const std::wstring id = zeroframe::ConfigManager::MakeWallpaperId(absPath.wstring());
    const std::filesystem::path thumbPath = zeroframe::ConfigManager::GetLibraryDir() / (id + L".jpg");

    std::wstring err;
    if (!zeroframe::ExtractFirstFrameToJpeg(absPath.wstring(), thumbPath.wstring(), 0.90f, &err)) {
        ::MessageBoxW(
            app.gui.hwnd(),
            (L"Could not decode first frame from video:\n" + err).c_str(),
            L"ZeroFrame",
            MB_ICONERROR | MB_OK);
        return;
    }

    zeroframe::WallpaperItem item;
    item.id = id;
    item.name = absPath.stem().wstring();
    item.videoPath = absPath.wstring();
    item.thumbPath = thumbPath.wstring();

    auto it = std::find_if(app.config.library.begin(), app.config.library.end(), [&](const auto& existing) {
        return existing.id == id;
    });
    if (it != app.config.library.end()) {
        *it = item;
    } else {
        app.config.library.insert(app.config.library.begin(), item);
    }

    ActivateWallpaperItem(app, item);
}

void DeleteWallpaperFromLibrary(ZeroFrameApp& app, const std::wstring& id) {
    auto it = std::find_if(app.config.library.begin(), app.config.library.end(), [&](const auto& item) {
        return item.id == id;
    });
    if (it == app.config.library.end()) {
        return;
    }

    if (!it->thumbPath.empty()) {
        std::error_code ec;
        std::filesystem::remove(it->thumbPath, ec);
    }

    const bool wasActive = (app.config.activeId == id);
    app.config.library.erase(it);

    if (wasActive) {
        if (!app.config.library.empty()) {
            ActivateWallpaperItem(app, app.config.library.front());
            return;
        }
        app.config.activeId.clear();
        app.config.activeVideoPath.clear();
        app.config.activeThumbPath.clear();
        UpdateEffectivePlayback(app);
    }

    zeroframe::ConfigManager::Save(app.config);
    app.gui.Refresh();
}

void ToggleInstantBootService(ZeroFrameApp& app) {
    const std::filesystem::path svcExe = zeroframe::GetExecutableDir() / zeroframe::kServiceExeName;
    if (!std::filesystem::exists(svcExe)) {
        ::MessageBoxW(
            app.gui.hwnd(),
            L"ZeroFrameSvc.exe was not found next to ZeroFrame.exe.",
            L"ZeroFrame Service",
            MB_ICONERROR | MB_OK);
        return;
    }

    const bool currentlyInstalled = QueryServiceInstalled();
    const wchar_t* param = currentlyInstalled ? L"--uninstall" : L"--install";

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.hwnd = app.gui.hwnd();
    sei.lpVerb = L"runas";
    sei.lpFile = svcExe.c_str();
    sei.lpParameters = param;
    sei.lpDirectory = svcExe.parent_path().c_str();
    sei.nShow = SW_HIDE;

    if (::ShellExecuteExW(&sei)) {
        if (sei.hProcess) {
            ::WaitForSingleObject(sei.hProcess, 15000);
            ::CloseHandle(sei.hProcess);
        }
    }

    app.serviceInstalled = QueryServiceInstalled();
    app.gui.Refresh();
}

void RunHealthAndPowerChecks(ZeroFrameApp& app) {
    if (app.engineInitialized && !app.config.activeVideoPath.empty()) {
        if (!app.surfaceInfo.wallpaperHwnd || !::IsWindow(app.surfaceInfo.wallpaperHwnd)) {
            app.player.Shutdown();
            app.surfaceInfo = zeroframe::DesktopSurfaceInfo{};
            app.engineInitialized = false;
            EnsureEngineStartedAndLoad(app, false);
            return;
        }

        bool resized = false;
        if (app.desktopHook.EnsureAttachedAndSized(app.surfaceInfo, resized) && resized) {
            const UINT w = static_cast<UINT>(app.surfaceInfo.screenRect.right - app.surfaceInfo.screenRect.left);
            const UINT h = static_cast<UINT>(app.surfaceInfo.screenRect.bottom - app.surfaceInfo.screenRect.top);
            static_cast<void>(app.player.Resize(w, h));
        }
    }

    const bool newFullscreen =
        app.config.pauseOnFullscreen &&
        !app.sessionLocked &&
        app.surfaceInfo.attached &&
        zeroframe::DesktopHook::IsFullscreenForegroundApp(app.surfaceInfo.wallpaperHwnd);

    const bool newBattery =
        app.config.pauseOnBattery &&
        zeroframe::DesktopHook::IsOnBatteryPower();

    if (newFullscreen != app.fullscreenPaused || newBattery != app.batteryPaused) {
        app.fullscreenPaused = newFullscreen;
        app.batteryPaused = newBattery;
        UpdateEffectivePlayback(app);
        app.gui.Refresh();
    }
}

LRESULT CALLBACK ControlWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* app = reinterpret_cast<ZeroFrameApp*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        app = static_cast<ZeroFrameApp*>(cs->lpCreateParams);
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
        return TRUE;
    }
    if (!app) {
        return ::DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    if (msg == zeroframe::TrayIcon::kCallbackMessage) {
        app->tray.HandleMessage(wParam, lParam);
        return 0;
    }

    switch (msg) {
        case WM_TIMER:
            if (wParam == kAttachTimerId) {
                if (app->desktopHook.TryAttachToDesktop(app->surfaceInfo)) {
                    ::KillTimer(hwnd, kAttachTimerId);
                    app->autostartAttachPending = false;
                    UpdateEffectivePlayback(*app);
                    app->gui.Refresh();
                }
            } else if (wParam == kHealthTimerId) {
                RunHealthAndPowerChecks(*app);
            }
            return 0;

        case WM_WTSSESSION_CHANGE:
            if (app->config.pauseOnLock) {
                if (wParam == WTS_SESSION_LOCK) {
                    app->sessionLocked = true;
                    UpdateEffectivePlayback(*app);
                } else if (wParam == WTS_SESSION_UNLOCK) {
                    app->sessionLocked = false;
                    if (app->engineInitialized && !app->config.activeVideoPath.empty()) {
                        bool resized = false;
                        static_cast<void>(app->desktopHook.EnsureAttachedAndSized(app->surfaceInfo, resized));
                    }
                    UpdateEffectivePlayback(*app);
                }
                app->gui.Refresh();
            }
            return 0;

        case WM_POWERBROADCAST:
            if (wParam == PBT_APMPOWERSTATUSCHANGE) {
                RunHealthAndPowerChecks(*app);
            }
            return TRUE;

        case zeroframe::WM_ZEROFRAME_SHOW_GUI:
            app->gui.Show();
            return 1;

        case WM_DESTROY:
            ::KillTimer(hwnd, kAttachTimerId);
            ::KillTimer(hwnd, kHealthTimerId);
            ::WTSUnRegisterSessionNotification(hwnd);
            app->tray.Destroy();
            app->gui.Destroy();
            app->player.Shutdown();
            app->desktopHook.DestroyRenderWindow(app->surfaceInfo);
            app->engineInitialized = false;
            ::PostQuitMessage(0);
            return 0;

        default:
            return ::DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

[[nodiscard]] bool HasAutostartFlag() noexcept {
    int argc = 0;
    LPWSTR* argv = ::CommandLineToArgvW(::GetCommandLineW(), &argc);
    if (!argv) return false;
    bool autostart = false;
    for (int i = 1; i < argc; ++i) {
        if (::_wcsicmp(argv[i], L"--autostart") == 0) {
            autostart = true;
            break;
        }
    }
    ::LocalFree(argv);
    return autostart;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE /*hPrevInstance*/, PWSTR /*lpCmdLine*/, int /*nCmdShow*/) {
    // Elevate immediately for zero-latency GPU pre-warming and 5ms desktop attach loop.
    ::SetPriorityClass(::GetCurrentProcess(), HIGH_PRIORITY_CLASS);
    EnablePerMonitorDpiAwareness();

    const bool isAutostart = HasAutostartFlag();

    HANDLE instanceMutex = ::CreateMutexW(nullptr, FALSE, zeroframe::kSingleInstanceMutex);
    if (instanceMutex && ::GetLastError() == ERROR_ALREADY_EXISTS) {
        if (!isAutostart) {
            if (HWND existingCtrl = ::FindWindowW(zeroframe::kControlWindowClass, nullptr)) {
                ::AllowSetForegroundWindow(ASFW_ANY);
                ::PostMessageW(existingCtrl, zeroframe::WM_ZEROFRAME_SHOW_GUI, 0, 0);
            }
        }
        ::CloseHandle(instanceMutex);
        return 0;
    }

    zeroframe::ComInitializer comInit(COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (!comInit || FAILED(::MFStartup(MF_VERSION, MFSTARTUP_LITE))) {
        if (instanceMutex) ::CloseHandle(instanceMutex);
        return 1;
    }

    ZeroFrameApp app;
    app.hInstance = hInstance;
    zeroframe::ConfigManager::Load(app.config);
    app.serviceInstalled = QueryServiceInstalled();

    // Hidden top-level control window receives WTS session lock/unlock, power events, tray & single-instance IPC.
    WNDCLASSEXW ctrlWc{};
    ctrlWc.cbSize = sizeof(ctrlWc);
    ctrlWc.lpfnWndProc = ControlWndProc;
    ctrlWc.hInstance = hInstance;
    ctrlWc.lpszClassName = zeroframe::kControlWindowClass;
    ::RegisterClassExW(&ctrlWc);

    app.controlHwnd = ::CreateWindowExW(
        WS_EX_TOOLWINDOW,
        zeroframe::kControlWindowClass,
        L"ZeroFrameControl",
        WS_OVERLAPPED,
        0, 0, 0, 0,
        nullptr,
        nullptr,
        hInstance,
        &app);

    if (!app.controlHwnd) {
        ::MFShutdown();
        if (instanceMutex) ::CloseHandle(instanceMutex);
        return 1;
    }

    ::WTSRegisterSessionNotification(app.controlHwnd, NOTIFY_FOR_THIS_SESSION);

    // Pre-warming phase: initialize D3D11 + IMFMediaEngine and buffer frame 0 BEFORE entering message loop.
    if (!app.config.activeVideoPath.empty() && std::filesystem::exists(app.config.activeVideoPath)) {
        EnsureEngineStartedAndLoad(app, true);
    }

    zeroframe::TrayCallbacks trayCbs;
    trayCbs.onOpenGui = [&app]() { app.gui.Show(); };
    trayCbs.onTogglePause = [&app]() {
        app.config.userPaused = !app.config.userPaused;
        zeroframe::ConfigManager::Save(app.config);
        UpdateEffectivePlayback(app);
        app.gui.Refresh();
    };
    trayCbs.onToggleMute = [&app]() {
        app.config.muted = !app.config.muted;
        zeroframe::ConfigManager::Save(app.config);
        if (app.engineInitialized) {
            app.player.SetMuted(app.config.muted, app.config.volume);
        }
        app.gui.Refresh();
    };
    trayCbs.onExitApp = [&app]() { ::DestroyWindow(app.controlHwnd); };
    trayCbs.queryPaused = [&app]() { return app.config.userPaused; };
    trayCbs.queryMuted = [&app]() { return app.config.muted; };
    app.tray.Create(app.controlHwnd, std::move(trayCbs));

    zeroframe::GuiCallbacks guiCbs;
    guiCbs.onAddMp4 = [&app](const std::wstring& path) { AddMp4ToLibraryAndActivate(app, path); };
    guiCbs.onSelectWallpaper = [&app](const std::wstring& id) {
        auto it = std::find_if(app.config.library.begin(), app.config.library.end(), [&](const auto& item) {
            return item.id == id;
        });
        if (it != app.config.library.end()) {
            ActivateWallpaperItem(app, *it);
        }
    };
    guiCbs.onDeleteWallpaper = [&app](const std::wstring& id) { DeleteWallpaperFromLibrary(app, id); };
    guiCbs.onTogglePlayPause = [&app]() {
        app.config.userPaused = !app.config.userPaused;
        zeroframe::ConfigManager::Save(app.config);
        UpdateEffectivePlayback(app);
    };
    guiCbs.onToggleMute = [&app]() {
        app.config.muted = !app.config.muted;
        zeroframe::ConfigManager::Save(app.config);
        if (app.engineInitialized) {
            app.player.SetMuted(app.config.muted, app.config.volume);
        }
    };
    guiCbs.onSetVolume = [&app](double vol) {
        app.config.volume = std::clamp(vol, 0.0, 1.0);
        if (vol > 0.01 && app.config.muted) {
            app.config.muted = false;
        }
        zeroframe::ConfigManager::Save(app.config);
        if (app.engineInitialized) {
            app.player.SetMuted(app.config.muted, app.config.volume);
        }
    };
    guiCbs.onToggleInstantBootService = [&app]() { ToggleInstantBootService(app); };
    guiCbs.onTogglePauseFullscreen = [&app]() {
        app.config.pauseOnFullscreen = !app.config.pauseOnFullscreen;
        zeroframe::ConfigManager::Save(app.config);
        RunHealthAndPowerChecks(app);
    };
    guiCbs.onTogglePauseBattery = [&app]() {
        app.config.pauseOnBattery = !app.config.pauseOnBattery;
        zeroframe::ConfigManager::Save(app.config);
        RunHealthAndPowerChecks(app);
    };
    guiCbs.onToggleFillMode = [&app]() {
        app.config.fillModeCrop = !app.config.fillModeCrop;
        zeroframe::ConfigManager::Save(app.config);
        if (app.engineInitialized) {
            app.player.SetFillModeCrop(app.config.fillModeCrop);
        }
    };
    guiCbs.queryConfig = [&app]() { return app.config; };
    guiCbs.queryStatus = [&app]() {
        zeroframe::RuntimeStatus st;
        st.hasActiveWallpaper = !app.config.activeVideoPath.empty();
        st.mediaReady = app.engineInitialized && app.player.IsReady();
        st.mediaError = app.engineInitialized && app.player.HasError();
        st.userPaused = app.config.userPaused;
        st.fullscreenPaused = app.fullscreenPaused;
        st.batteryPaused = app.batteryPaused;
        st.sessionLocked = app.sessionLocked;
        st.muted = app.config.muted;
        st.volume = app.config.volume;
        st.fillModeCrop = app.config.fillModeCrop;
        st.pauseOnFullscreen = app.config.pauseOnFullscreen;
        st.pauseOnBattery = app.config.pauseOnBattery;
        st.serviceInstalled = app.serviceInstalled;
        return st;
    };

    app.gui.Create(hInstance, std::move(guiCbs), !isAutostart);
    ::SetTimer(app.controlHwnd, kHealthTimerId, kHealthIntervalMs, nullptr);

    MSG msg{};
    while (::GetMessageW(&msg, nullptr, 0, 0) > 0) {
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }

    ::MFShutdown();
    if (instanceMutex) {
        ::CloseHandle(instanceMutex);
    }
    return static_cast<int>(msg.wParam);
}
