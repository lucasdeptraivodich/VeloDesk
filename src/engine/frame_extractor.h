#pragma once

#include <string>

namespace zeroframe {

/**
 * @brief Extracts frame 00:00.000 of videoPath using IMFSourceReader and encodes it as JPEG via WIC.
 */
[[nodiscard]] bool ExtractFirstFrameToJpeg(
    const std::wstring& videoPath,
    const std::wstring& outputJpegPath,
    float jpegQuality = 0.90f,
    std::wstring* outError = nullptr);

/**
 * @brief Applies imagePath as the static Windows desktop wallpaper via SystemParametersInfoW
 *        for lockscreen-to-desktop visual continuity.
 */
[[nodiscard]] bool ApplyDesktopWallpaper(
    const std::wstring& imagePath,
    std::wstring* outError = nullptr);

}  // namespace zeroframe
