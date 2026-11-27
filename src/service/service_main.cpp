#include "common/win_helpers.h"

#include <userenv.h>
#include <winsvc.h>
#include <wtsapi32.h>

#include <cwchar>
#include <deque>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <string>

namespace {

SERVICE_STATUS_HANDLE g_statusHandle = nullptr;
SERVICE_STATUS g_serviceStatus{};
HANDLE g_stopEvent = nullptr;
HANDLE g_workEvent = nullptr;

std::mutex g_queueMutex;
std::deque<DWORD> g_pendingSessions;

void ReportServiceStatus(DWORD currentState, DWORD win32ExitCode = NO_ERROR, DWORD waitHintMs = 0) noexcept {
    static DWORD checkPoint = 1;

    g_serviceStatus.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_serviceStatus.dwCurrentState = currentState;
    g_serviceStatus.dwWin32ExitCode = win32ExitCode;
    g_serviceStatus.dwWaitHint = waitHintMs;

    if (currentState == SERVICE_START_PENDING) {
        g_serviceStatus.dwControlsAccepted = 0;
    } else {
        g_serviceStatus.dwControlsAccepted =
            SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_SESSIONCHANGE;
    }

    if (currentState == SERVICE_RUNNING || currentState == SERVICE_STOPPED) {
        g_serviceStatus.dwCheckPoint = 0;
    } else {
        g_serviceStatus.dwCheckPoint = checkPoint++;
    }

    if (g_statusHandle) {
        ::SetServiceStatus(g_statusHandle, &g_serviceStatus);
    }
}

[[nodiscard]] bool IsProcessRunningInSession(const wchar_t* exeName, DWORD targetSessionId) noexcept {
    PWTS_PROCESS_INFOW procs = nullptr;
    DWORD count = 0;
    if (!::WTSEnumerateProcessesW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &procs, &count) || !procs) {
        return false;
    }

    bool found = false;
    for (DWORD i = 0; i < count; ++i) {
        if (procs[i].SessionId == targetSessionId && procs[i].pProcessName != nullptr &&
            ::_wcsicmp(procs[i].pProcessName, exeName) == 0) {
            found = true;
            break;
        }
    }

    ::WTSFreeMemory(procs);
    return found;
}

void QueueSessionLaunch(DWORD sessionId) {
    if (sessionId == 0 || sessionId == 0xFFFFFFFF) {
        return;
    }
    {
        std::lock_guard lock(g_queueMutex);
        for (DWORD existing : g_pendingSessions) {
            if (existing == sessionId) {
                return;
            }
        }
        g_pendingSessions.push_back(sessionId);
    }
    if (g_workEvent) {
        ::SetEvent(g_workEvent);
    }
}

void LaunchZeroFrameInSession(DWORD sessionId) {
    if (sessionId == 0 || sessionId == 0xFFFFFFFF) {
        return;
    }

    const std::filesystem::path exeDir = zeroframe::GetExecutableDir();
    const std::filesystem::path targetExe = exeDir / zeroframe::kAppExeName;
    if (!std::filesystem::exists(targetExe)) {
        return;
    }

    if (IsProcessRunningInSession(zeroframe::kAppExeName, sessionId)) {
        return;
    }

    // Retry briefly if LSA has not finished creating the interactive session token at the exact logon millisecond.
    HANDLE userToken = nullptr;
    for (int attempt = 0; attempt < 12; ++attempt) {
        if (::WTSQueryUserToken(sessionId, &userToken) && userToken != nullptr) {
            break;
        }
        const DWORD err = ::GetLastError();
        if (err != ERROR_NO_TOKEN && err != ERROR_NOT_FOUND) {
            break;
        }
        if (g_stopEvent && ::WaitForSingleObject(g_stopEvent, 25) == WAIT_OBJECT_0) {
            return;
        }
    }
    if (!userToken) {
        return;
    }

    HANDLE primaryToken = nullptr;
    if (!::DuplicateTokenEx(
            userToken,
            MAXIMUM_ALLOWED,
            nullptr,
            SecurityIdentification,
            TokenPrimary,
            &primaryToken)) {
        ::CloseHandle(userToken);
        return;
    }

    // Mandatory environment & window-station setup so %LocalAppData% resolves to the user's profile
    // and ZeroFrame.exe renders on the interactive desktop (winsta0\default).
    LPVOID envBlock = nullptr;
    const BOOL hasEnv = ::CreateEnvironmentBlock(&envBlock, primaryToken, FALSE);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.lpDesktop = const_cast<LPWSTR>(L"winsta0\\default");

    PROCESS_INFORMATION pi{};
    std::wstring cmdLine = L"\"" + targetExe.wstring() + L"\" --autostart";

    DWORD creationFlags = HIGH_PRIORITY_CLASS;
    if (hasEnv && envBlock != nullptr) {
        creationFlags |= CREATE_UNICODE_ENVIRONMENT;
    }

    if (::CreateProcessAsUserW(
            primaryToken,
            targetExe.c_str(),
            cmdLine.data(),
            nullptr,
            nullptr,
            FALSE,
            creationFlags,
            hasEnv ? envBlock : nullptr,
            exeDir.c_str(),
            &si,
            &pi)) {
        ::CloseHandle(pi.hThread);
        ::CloseHandle(pi.hProcess);
    }

    if (envBlock) {
        ::DestroyEnvironmentBlock(envBlock);
    }
    ::CloseHandle(primaryToken);
    ::CloseHandle(userToken);
}

DWORD WINAPI ServiceCtrlHandlerEx(DWORD control, DWORD eventType, LPVOID eventData, LPVOID /*context*/) {
    switch (control) {
        case SERVICE_CONTROL_STOP:
        case SERVICE_CONTROL_SHUTDOWN:
            ReportServiceStatus(SERVICE_STOP_PENDING, NO_ERROR, 3000);
            if (g_stopEvent) {
                ::SetEvent(g_stopEvent);
            }
            return NO_ERROR;

        case SERVICE_CONTROL_SESSIONCHANGE:
            if ((eventType == WTS_SESSION_LOGON || eventType == WTS_SESSION_UNLOCK) && eventData != nullptr) {
                const auto* notif = reinterpret_cast<const WTSSESSION_NOTIFICATION*>(eventData);
                QueueSessionLaunch(notif->dwSessionId);
            }
            return NO_ERROR;

        case SERVICE_CONTROL_INTERROGATE:
            return NO_ERROR;

        default:
            return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

void WINAPI ServiceMain(DWORD /*argc*/, LPWSTR* /*argv*/) {
    g_statusHandle = ::RegisterServiceCtrlHandlerExW(zeroframe::kServiceName, ServiceCtrlHandlerEx, nullptr);
    if (!g_statusHandle) {
        return;
    }

    ReportServiceStatus(SERVICE_START_PENDING, NO_ERROR, 2000);

    g_stopEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_workEvent = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!g_stopEvent || !g_workEvent) {
        if (g_stopEvent) ::CloseHandle(g_stopEvent);
        if (g_workEvent) ::CloseHandle(g_workEvent);
        ReportServiceStatus(SERVICE_STOPPED, ::GetLastError());
        return;
    }

    ReportServiceStatus(SERVICE_RUNNING);

    // If a user is already logged in when the service starts (e.g. just enabled in GUI),
    // ensure ZeroFrame.exe is running in the active console session.
    const DWORD activeSession = ::WTSGetActiveConsoleSessionId();
    if (activeSession != 0 && activeSession != 0xFFFFFFFF) {
        QueueSessionLaunch(activeSession);
    }

    const HANDLE handles[2] = {g_stopEvent, g_workEvent};
    for (;;) {
        const DWORD waitRes = ::WaitForMultipleObjects(2, handles, FALSE, INFINITE);
        if (waitRes == WAIT_OBJECT_0) {
            break;
        }
        if (waitRes == WAIT_OBJECT_0 + 1) {
            for (;;) {
                DWORD sessionId = 0;
                {
                    std::lock_guard lock(g_queueMutex);
                    if (g_pendingSessions.empty()) {
                        break;
                    }
                    sessionId = g_pendingSessions.front();
                    g_pendingSessions.pop_front();
                }
                LaunchZeroFrameInSession(sessionId);
            }
        } else {
            break;
        }
    }

    ::CloseHandle(g_workEvent);
    ::CloseHandle(g_stopEvent);
    g_workEvent = nullptr;
    g_stopEvent = nullptr;

    ReportServiceStatus(SERVICE_STOPPED);
}

bool InstallServiceCli() {
    SC_HANDLE scm = ::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE);
    if (!scm) {
        std::wcerr << L"OpenSCManagerW failed (run as Administrator): "
                   << zeroframe::FormatHResult(HRESULT_FROM_WIN32(::GetLastError())) << L"\n";
        return false;
    }

    const std::wstring quotedPath = L"\"" + zeroframe::GetExecutablePath().wstring() + L"\"";
    SC_HANDLE svc = ::OpenServiceW(scm, zeroframe::kServiceName, SERVICE_ALL_ACCESS);
    if (!svc) {
        svc = ::CreateServiceW(
            scm,
            zeroframe::kServiceName,
            zeroframe::kServiceDisplayName,
            SERVICE_ALL_ACCESS,
            SERVICE_WIN32_OWN_PROCESS,
            SERVICE_AUTO_START,
            SERVICE_ERROR_NORMAL,
            quotedPath.c_str(),
            nullptr,
            nullptr,
            nullptr,
            nullptr,
            nullptr);
        if (!svc) {
            std::wcerr << L"CreateServiceW failed: "
                       << zeroframe::FormatHResult(HRESULT_FROM_WIN32(::GetLastError())) << L"\n";
            ::CloseServiceHandle(scm);
            return false;
        }
    } else {
        ::ChangeServiceConfigW(
            svc,
            SERVICE_WIN32_OWN_PROCESS,
            SERVICE_AUTO_START,
            SERVICE_ERROR_NORMAL,
            quotedPath.c_str(),
            nullptr,
            nullptr,
            nullptr,
            nullptr,
            nullptr,
            zeroframe::kServiceDisplayName);
    }

    SERVICE_DESCRIPTIONW desc{};
    desc.lpDescription = const_cast<LPWSTR>(
        L"Launches ZeroFrame.exe into user sessions immediately at logon for 0ms live wallpaper startup.");
    ::ChangeServiceConfig2W(svc, SERVICE_CONFIG_DESCRIPTION, &desc);

    ::StartServiceW(svc, 0, nullptr);
    ::CloseServiceHandle(svc);
    ::CloseServiceHandle(scm);
    std::wcout << L"ZeroFrameSvc installed and started (SERVICE_AUTO_START).\n";
    return true;
}

bool UninstallServiceCli() {
    SC_HANDLE scm = ::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) {
        std::wcerr << L"OpenSCManagerW failed (run as Administrator): "
                   << zeroframe::FormatHResult(HRESULT_FROM_WIN32(::GetLastError())) << L"\n";
        return false;
    }

    SC_HANDLE svc = ::OpenServiceW(scm, zeroframe::kServiceName, SERVICE_STOP | SERVICE_QUERY_STATUS | DELETE);
    if (!svc) {
        const DWORD err = ::GetLastError();
        ::CloseServiceHandle(scm);
        if (err == ERROR_SERVICE_DOES_NOT_EXIST) {
            std::wcout << L"ZeroFrameSvc is not installed.\n";
            return true;
        }
        std::wcerr << L"OpenServiceW failed: " << zeroframe::FormatHResult(HRESULT_FROM_WIN32(err)) << L"\n";
        return false;
    }

    SERVICE_STATUS status{};
    ::ControlService(svc, SERVICE_CONTROL_STOP, &status);
    for (int i = 0; i < 20; ++i) {
        if (!::QueryServiceStatus(svc, &status) || status.dwCurrentState == SERVICE_STOPPED) {
            break;
        }
        ::Sleep(100);
    }

    const bool ok = (::DeleteService(svc) != FALSE);
    if (!ok) {
        std::wcerr << L"DeleteService failed: "
                   << zeroframe::FormatHResult(HRESULT_FROM_WIN32(::GetLastError())) << L"\n";
    } else {
        std::wcout << L"ZeroFrameSvc uninstalled.\n";
    }

    ::CloseServiceHandle(svc);
    ::CloseServiceHandle(scm);
    return ok;
}

}  // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc > 1) {
        const std::wstring arg = argv[1];
        if (arg == L"--install") {
            return InstallServiceCli() ? 0 : 1;
        }
        if (arg == L"--uninstall") {
            return UninstallServiceCli() ? 0 : 1;
        }
        std::wcout << L"ZeroFrameSvc - Zero-Latency Session Launcher Service\n"
                   << L"Usage:\n"
                   << L"  ZeroFrameSvc.exe --install     Register and start Windows Service (Admin)\n"
                   << L"  ZeroFrameSvc.exe --uninstall   Stop and remove Windows Service (Admin)\n";
        return 0;
    }

    const SERVICE_TABLE_ENTRYW dispatchTable[] = {
        {const_cast<LPWSTR>(zeroframe::kServiceName), ServiceMain},
        {nullptr, nullptr}
    };

    if (!::StartServiceCtrlDispatcherW(dispatchTable)) {
        const DWORD err = ::GetLastError();
        if (err == ERROR_FAILED_SERVICE_CONTROLLER_CONNECT) {
            std::wcout << L"ZeroFrameSvc.exe is a Windows Service. Run with --install / --uninstall or toggle Instant Boot Mode inside ZeroFrame.exe.\n";
        }
        return 1;
    }

    return 0;
}
