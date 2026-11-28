// Where the player's files live (DEVLOG "Data folder: Falena-Reborn"): %LOCALAPPDATA%\Falena-Reborn
// holds settings.ini, textures\ (HD packs) and movies\ (HD movies). Until 2026-11-26 it was
// %LOCALAPPDATA%\Suikoden5-PC: the first call moves those three over when the new folder lacks them
// (the setup window does the same). The old folder's other contents (a developer build) stay.
// SUIKODEN_DATA_DIR replaces the folder (RecompLauncher's {data}, set by the setup exe's --play;
// DEVLOG "RecompLauncher"): nothing is moved then.
#pragma once
#include "suikoden5_switch.h"

#include <cstdlib>
#include <filesystem>
#include <mutex>

inline std::filesystem::path suikodenDataDir()
{
    namespace fs = std::filesystem;
    static const fs::path dir = [] {
        if (const char *data = suikodenSwitch(suikoden_switch::DATA_DIR); data && data[0])
        {
            std::error_code ec;
            fs::create_directories(data, ec);
            return fs::path(data);
        }
        const char *local = std::getenv("LOCALAPPDATA");
        if (!local || !local[0])
            return fs::path();
        const fs::path root = fs::path(local) / "Falena-Reborn";
        const fs::path old = fs::path(local) / "Suikoden5-PC";
        std::error_code ec;
        fs::create_directories(root, ec);
        if (fs::is_directory(old, ec))
        {
            if (fs::exists(old / "settings.ini", ec) && !fs::exists(root / "settings.ini", ec))
                fs::copy_file(old / "settings.ini", root / "settings.ini", ec);
            for (const char *sub : {"textures", "movies"})
                if (fs::is_directory(old / sub, ec) && !fs::exists(root / sub, ec))
                {
                    fs::rename(old / sub, root / sub, ec); // same volume: a move, no copy
                    ec.clear();
                }
        }
        return root;
    }();
    return dir;
}
