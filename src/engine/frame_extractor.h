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
 * @brief Applies imagePath as the static Windows desktop wallpaper via SystemParametersInfoW.
 */
[[nodiscard]] bool ApplyDesktopWallpaper(
    const std::wstring& imagePath,
    std::wstring* outError = nullptr);

}  // namespace velodesk
