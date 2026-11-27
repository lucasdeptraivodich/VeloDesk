# ZeroFrame

Ultra-lightweight, zero-latency Windows 10/11 live `.mp4` wallpaper engine & native Direct2D dark-mode gallery in modern C++20.

## Architecture

ZeroFrame uses a **Two-Tier Windows Service + GPU Pre-Warming Engine** architecture with zero DLL injection into `explorer.exe`:

1. **`ZeroFrameSvc.exe`** (`CONSOLE` subsystem, `<2 MB` RAM, runs as `LocalSystem` at `SERVICE_AUTO_START`)
   - Listens for `SERVICE_CONTROL_SESSIONCHANGE` (`WTS_SESSION_LOGON` / `WTS_SESSION_UNLOCK`).
   - Uses `WTSQueryUserToken`, `CreateEnvironmentBlock` (`userenv.lib`), `CREATE_UNICODE_ENVIRONMENT`, `HIGH_PRIORITY_CLASS`, and `lpDesktop = L"winsta0\\default"` with `CreateProcessAsUserW` to launch `ZeroFrame.exe --autostart` into the user session concurrently with `explorer.exe`.

2. **`ZeroFrame.exe`** (`WIN32` subsystem, single-instance via `Local\ZeroFrame_InstanceMutex`)
   - **GPU Pre-Warming (`--autostart`):** Elevates to `HIGH_PRIORITY_CLASS`, initializes Direct3D 11 (`ID3D11Multithread::SetMultithreadProtected(TRUE)`), `IMFDXGIDeviceManager`, and `IMFMediaEngine`, applies saved audio mute/volume before `SetSource`, and pre-buffers frame `0` into GPU memory while `explorer.exe` starts.
   - **5ms Desktop Attach Loop:** Polls every `5ms` for `Progman` / `SHELLDLL_DefView`, sends `0x052C`, attaches to `WorkerW` (handling both Windows 10/pre-24H2 top-level siblings and Windows 11 `24H2+` nested/layered `Progman` hierarchies), and immediately unpauses the pre-buffered swap chain.
   - **Native Direct2D Dark-Mode GUI & System Tray:**
     - Immersive dark title bar (`DWMWA_USE_IMMERSIVE_DARK_MODE`).
     - Drag-and-drop `.mp4` support (`WM_DROPFILES`) and modern `IFileOpenDialog` picker.
     - Saved wallpaper thumbnail gallery cached via `IMFSourceReader` (`00:00.000`) into `%LocalAppData%\ZeroFrame\library\` + synced to `SPI_SETDESKWALLPAPER`.
     - 1-click toggles: **Instant Boot Service** (prompts UAC only when toggled), **Auto-Pause Fullscreen**, **Pause on Battery** (`GetSystemPowerStatus`), **Aspect Fill/Fit**, Play/Pause, Mute & Volume slider.
     - Closing `[X]` hides to System Tray (`Shell_NotifyIconW`) and releases Direct2D render target resources (`0 MB` GUI VRAM while minimized to tray).

## Build Instructions (MSVC / Developer Command Prompt)

Open **x64 Native Tools Command Prompt for VS 2022** (or PowerShell) in the repo root:

```bat
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
```

Outputs:
- `build\bin\Release\ZeroFrame.exe`
- `build\bin\Release\ZeroFrameSvc.exe`

## Quick Usage & Testing

1. Launch `build\bin\Release\ZeroFrame.exe`.
2. Drag and drop any `.mp4` onto the dark-mode window (or click **+ Add MP4 Wallpaper**).
3. Click the **Instant Boot Service** toggle in the bottom-right dock (approving the UAC prompt once) to install and start `ZeroFrameSvc.exe`, or run from an elevated prompt:
   ```bat
   build\bin\Release\ZeroFrameSvc.exe --install
   ```
4. Verify service status:
   ```bat
   sc query ZeroFrameSvc
   ```
5. Close `[X]` to hide `ZeroFrame.exe` to the System Tray while playback continues, or right-click the tray icon -> **Exit**.
