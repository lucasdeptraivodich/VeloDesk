#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace zeroframe {

struct WallpaperItem {
    std::wstring id;
    std::wstring name;
    std::wstring videoPath;
    std::wstring thumbPath;
};

struct AppConfig {
    std::wstring activeId;
    std::wstring activeVideoPath;
    std::wstring activeThumbPath;

    bool muted = true;
    double volume = 0.50;
    bool userPaused = false;
    bool fillModeCrop = true;
    bool pauseOnFullscreen = true;
    bool pauseOnBattery = false;
    bool pauseOnLock = true;

    std::vector<WallpaperItem> library;
};

class ConfigManager final {
public:
    [[nodiscard]] static std::filesystem::path GetDataDir();
    [[nodiscard]] static std::filesystem::path GetLibraryDir();
    [[nodiscard]] static std::filesystem::path GetConfigPath();

    /**
     * @brief Generates a stable unique identifier for a video file path.
     */
    [[nodiscard]] static std::wstring MakeWallpaperId(const std::wstring& videoPath);

    /**
     * @brief Loads configuration & gallery items from %LocalAppData%\ZeroFrame\config.json.
     *        Creates directory structure if absent.
     */
    static bool Load(AppConfig& outConfig, std::wstring* outError = nullptr);

    /**
     * @brief Atomically writes %LocalAppData%\ZeroFrame\config.json.
     */
    static bool Save(const AppConfig& config, std::wstring* outError = nullptr);
};

}  // namespace zeroframe
