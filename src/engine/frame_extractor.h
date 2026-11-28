#pragma once

#include <windows.h>

#include <string>

namespace velodesk {

/**
 * @brief Extracts frame 00:00.000 of videoPath using IMFSourceReader and encodes it as JPEG via WIC.
 * @param maxWidth When > 0 (e.g. 320 for library thumbnails), scales proportionally via IWICBitmapScaler.
 *                 When 0 (e.g. cached_first_frame.jpg), preserves native video resolution.
 */
[[nodiscard]] bool ExtractFirstFrameToJpeg(
    const std::wstring& videoPath,
    const std::wstring& outputJpegPath,
    UINT maxWidth = 0,
    float jpegQuality = 0.90f,
    std::wstring* outError = nullptr);

/**
 * @brief Extracts a still image (.heic/.jpg/.jpeg) using WIC and encodes it as JPEG.
 *        When maxWidth > 0 (e.g. 320), downscales proportionally via IWICBitmapScaler.
 */
[[nodiscard]] bool ExtractStillImageToJpeg(
    const std::wstring& stillImagePath,
    const std::wstring& outputJpegPath,
    UINT maxWidth = 0,
    float jpegQuality = 0.90f,
    std::wstring* outError = nullptr);

/**
 * @brief Generates a preview/wallpaper JPEG from a Live Photo still image if available,
 *        automatically falling back to IMFSourceReader on videoPath if WIC lacks the still codec (e.g. .heic).
 */
[[nodiscard]] bool ExtractWallpaperPreviewToJpeg(
    const std::wstring& stillImagePath,
    const std::wstring& videoPath,
    const std::wstring& outputJpegPath,
    UINT maxWidth = 0,
    float jpegQuality = 0.90f,
    std::wstring* outError = nullptr);

struct LockSyncResultPayload {
    std::wstring wallpaperId;
    bool succeeded = false;
    bool userInitiated = false;
    std::wstring error;
};

/**
 * @brief Applies imagePath asynchronously on a background thread to both:
 *        - Windows Desktop static wallpaper (SystemParametersInfoW)
 *        - Windows Lock Screen (C++/WinRT LockScreen::SetImageFileAsync with SetImageStreamAsync fallback)
 *          when syncLockScreen is true.
 *        When syncLockScreen is true and notifyHwnd is valid, posts WM_VELODESK_LOCKSYNC_RESULT
 *        carrying a heap-allocated LockSyncResultPayload* in lParam.
 */
bool ApplyDesktopWallpaper(
    const std::wstring& imagePath,
    bool syncLockScreen = false,
    std::wstring* outError = nullptr,
    HWND notifyHwnd = nullptr,
    const std::wstring& wallpaperId = {},
    bool userInitiated = false);

/**
 * @brief Asynchronously verifies and/or synchronizes the Windows Lock Screen on a background thread
 *        without blocking startup or GUI threads.
 * @param onlyIfNeeded When true, skips updating if cachedImagePath exists and Windows
 *                     LockScreen::OriginalImageFile already points to it.
 * @param allowRegenerateCache When true, extracts cachedImagePath from stillImagePath/videoPath
 *                             on the background thread if needed before syncing Lock Screen.
 */
void SyncLockScreenForWallpaperAsync(
    const std::wstring& wallpaperId,
    const std::wstring& stillImagePath,
    const std::wstring& videoPath,
    const std::wstring& cachedImagePath,
    bool onlyIfNeeded,
    bool allowRegenerateCache,
    bool userInitiated,
    HWND notifyHwnd);

}  // namespace velodesk
