// Where the player's files live (DEVLOG "Data folder: Falena-Reborn"): %LOCALAPPDATA%\Falena-Reborn
// holds settings.ini, textures\ (HD packs) and movies\ (HD movies). Until 2026-11-26 it was
// %LOCALAPPDATA%\Suikoden5-PC: the first call moves those three over when the new folder lacks them
// (the setup window does the same). The old folder's other contents (a developer build) stay.
// SUIKODEN_DATA_DIR replaces the folder (RecompLauncher's {data}, set by the setup exe's --play;
// DEVLOG "RecompLauncher"): nothing is moved then. On Linux the folder is
// $XDG_DATA_HOME/Falena-Reborn (~/.local/share/Falena-Reborn); on macOS ~/Library/Application
// Support/Falena-Reborn.
#pragma once
#include "suikoden5_switch.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <initializer_list>
#include <string>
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
#ifdef _WIN32
        const char *local = std::getenv("LOCALAPPDATA");
        if (!local || !local[0])
            return fs::path();
        const fs::path root = fs::path(local) / "Falena-Reborn";
#elif defined(__APPLE__)
        // macOS: ~/Library/Application Support/Falena-Reborn. (There is no older folder to move from.)
        const char *home = std::getenv("HOME");
        if (!home || !home[0])
            return fs::path();
        const fs::path root = fs::path(home) / "Library" / "Application Support" / "Falena-Reborn";
#else
        // Linux: $XDG_DATA_HOME/Falena-Reborn, by default ~/.local/share/Falena-Reborn. (There is no
        // older folder to move from.)
        fs::path base;
        if (const char *xdg = std::getenv("XDG_DATA_HOME"); xdg && xdg[0] == '/')
            base = xdg;
        else if (const char *home = std::getenv("HOME"); home && home[0])
            base = fs::path(home) / ".local" / "share";
        else
            return fs::path();
        const fs::path root = base / "Falena-Reborn";
#endif
        std::error_code ec;
        fs::create_directories(root, ec);
#ifdef _WIN32
        const fs::path old = fs::path(local) / "Suikoden5-PC";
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
#endif
        return root;
    }();
    return dir;
}

// A system font for text the runtime draws itself (dialogue log, title subtitle): the first of
// `windowsNames` in %WINDIR%\Fonts on Windows; on macOS Arial (Bold when `pattern` ends in ":bold");
// elsewhere fontconfig's match for `pattern`
// ("sans-serif", "sans-serif:bold"). Empty when none is found.
inline std::string suikodenSystemFont(std::initializer_list<const char *> windowsNames, const char *pattern)
{
#ifdef _WIN32
    (void)pattern;
    const char *windir = std::getenv("WINDIR");
    const std::string fonts = std::string(windir && *windir ? windir : "C:\\Windows") + "\\Fonts\\";
    for (const char *name : windowsNames)
        if (std::filesystem::exists(fonts + name))
            return fonts + name;
    return {};
#elif defined(__APPLE__)
    (void)windowsNames;
    const bool bold = std::string(pattern).find(":bold") != std::string::npos;
    const char *const candidates[] = {bold ? "/System/Library/Fonts/Supplemental/Arial Bold.ttf"
                                           : "/System/Library/Fonts/Supplemental/Arial.ttf",
                                      bold ? "/Library/Fonts/Arial Bold.ttf" : "/Library/Fonts/Arial.ttf"};
    std::error_code ec;
    for (const char *candidate : candidates)
        if (std::filesystem::is_regular_file(candidate, ec))
            return candidate;
    return {};
#else
    (void)windowsNames;
    std::string path;
    if (FILE *p = popen((std::string("fc-match -f '%{file}' '") + pattern + "' 2>/dev/null").c_str(), "r"))
    {
        char buffer[4096];
        size_t n;
        while ((n = std::fread(buffer, 1, sizeof buffer, p)) > 0)
            path.append(buffer, n);
        pclose(p);
    }
    std::error_code ec;
    // raylib's font loader reads TrueType and OpenType (CFF outlines are not supported).
    const std::string ext = std::filesystem::path(path).extension().string();
    if (path.empty() || !std::filesystem::is_regular_file(path, ec) || (ext != ".ttf" && ext != ".otf" && ext != ".TTF"))
        return {};
    return path;
#endif
}
