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

/**
 * @brief Applies imagePath asynchronously on a background thread to both:
 *        - Windows Desktop static wallpaper (SystemParametersInfoW)
 *        - Windows Lock Screen (C++/WinRT LockScreen::SetImageFileAsync) when syncLockScreen is true.
 */
bool ApplyDesktopWallpaper(
    const std::wstring& imagePath,
    bool syncLockScreen = false,
    std::wstring* outError = nullptr);

}  // namespace velodesk
