# VeloDesk

Ultra-lightweight, single-binary (`VeloDesk.exe`) Windows 10/11 live `.mp4` wallpaper engine with integrated Windows Service (`VeloDeskSvc`), GPU pre-warming, and native Direct2D dark-mode GUI.

## Architecture

A single statically-linked executable (`dist/VeloDesk.exe`, zero external CRT/runtime DLLs) operates in three modes:

1. **`VeloDesk.exe --service`** (Windows Service `VeloDeskSvc`, `SERVICE_AUTO_START` under `LocalSystem`)
   - Listens to `SERVICE_CONTROL_SESSIONCHANGE` (`WTS_SESSION_LOGON` / `WTS_SESSION_UNLOCK`).
   - Uses `WTSQueryUserToken` + `CreateEnvironmentBlock` (`userenv.lib`) + `lpDesktop = L"winsta0\\default"` + `CreateProcessAsUserW` to launch `VeloDesk.exe --autostart` concurrently with `explorer.exe`.
2. **`VeloDesk.exe --autostart`** (GPU Pre-Warming & 5ms Desktop Hook)
   - Elevates to `HIGH_PRIORITY_CLASS`, initializes Direct3D 11 (`ID3D11Multithread`) + `IMFMediaEngine`, pre-warms frame `0` into GPU memory, polls `Progman` / `WorkerW` every `5ms`, and unpauses immediately when the desktop appears — skipping GUI creation (`0 MB` GUI VRAM).
3. **`VeloDesk.exe`** (Direct2D Dark-Mode Gallery & Control Panel + System Tray)
   - Single-instance (`Global\VeloDeskSingleInstance`), embedded `velodesk.ico` icon (`16/32/48/256`).
   - Drag-and-drop `.mp4` files, `IFileOpenDialog` picker, `320px` scaled library thumbnails (`%LocalAppData%\VeloDesk\library\`), full-res static desktop sync (`cached_first_frame.jpg`), 1-click toggles (*Instant Boot Service*, *Auto-Pause Fullscreen*, *Pause on Battery*, *Aspect Fill/Fit*).
   - Closing `[X]` hides to System Tray, releases all Direct2D/WIC bitmaps and render targets, and trims the process working set (`SetProcessWorkingSetSize(-1, -1)`).

## Build (MSVC / CMake)

```bat
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
```

Release binary output: `dist\VeloDesk.exe`.

## Usage

- Double-click `dist\VeloDesk.exe` to open the dark-mode control panel.
- Drag & drop any `.mp4` onto the window (or click **+ Add MP4 Wallpaper**).
- Toggle **Instant Boot Service** (or run `VeloDesk.exe --install-service` as Administrator) to enable `VeloDeskSvc` at logon.
