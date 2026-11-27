#pragma once

#include <string>

namespace velodesk {

/**
 * @brief Runs VeloDesk.exe as a Windows Service via StartServiceCtrlDispatcherW (--service).
 */
int RunAsWindowsService();

/**
 * @brief Installs and starts VeloDeskSvc pointing to "<exeDir>\VeloDesk.exe" --service.
 *        Also stops and removes legacy ZeroFrameSvc if present.
 */
[[nodiscard]] bool InstallVeloDeskService(std::wstring* outError = nullptr);

/**
 * @brief Stops and removes VeloDeskSvc (and legacy ZeroFrameSvc if present).
 */
[[nodiscard]] bool UninstallVeloDeskService(std::wstring* outError = nullptr);

/**
 * @brief Queries SCM to check whether VeloDeskSvc is currently registered.
 */
[[nodiscard]] bool IsVeloDeskServiceInstalled() noexcept;

}  // namespace velodesk
