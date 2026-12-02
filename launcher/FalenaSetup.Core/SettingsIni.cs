using System.IO;

namespace FalenaSetup;

/// <summary>
/// Writes picture presets into the game's settings.ini (NAME=value lines, read at the game's start;
/// the same file the in-game PC Settings page writes). Only the preset's keys change; other lines
/// are kept as they are.
/// </summary>
public static class SettingsIni
{
    public enum Preset { Original, Enhanced, Smooth }

    // Original: the PS2's picture (4:3, its own textures, 2x internal, 30 fps). Enhanced: the
    // defaults (16:9, 4x, HD textures). Smooth: Enhanced at 60 fps. An empty value removes the line
    // (the game's default then applies).
    public static IReadOnlyDictionary<string, string> Values(Preset preset) => preset switch
    {
        Preset.Original => new Dictionary<string, string>
        {
            ["SUIKODEN_WIDESCREEN"] = "0", ["SUIKODEN_PGS_4X"] = "0", ["SUIKODEN_HD_TEXTURES"] = "0", ["SUIKODEN_FPS60"] = "",
        },
        Preset.Smooth => new Dictionary<string, string>
        {
            ["SUIKODEN_WIDESCREEN"] = "", ["SUIKODEN_PGS_4X"] = "", ["SUIKODEN_HD_TEXTURES"] = "", ["SUIKODEN_FPS60"] = "1",
        },
        _ => new Dictionary<string, string>
        {
            ["SUIKODEN_WIDESCREEN"] = "", ["SUIKODEN_PGS_4X"] = "", ["SUIKODEN_HD_TEXTURES"] = "", ["SUIKODEN_FPS60"] = "",
        },
    };

    public static void Apply(Preset preset) => Set(Values(preset));

    /// <summary>
    /// With only integrated graphics, Picture quality Medium (SUIKODEN_PGS_SS=4): the default x16
    /// supersampling runs at ~14 fps on one (DEVLOG "Hardware tiers", "Low picture setting").
    /// A quality the player chose (any value set) is kept. True when it was set now.
    /// </summary>
    public static bool ApplyIntegratedGpuQuality()
    {
        if (Get("SUIKODEN_PGS_SS").Length > 0)
            return false;
        Set(new Dictionary<string, string> { ["SUIKODEN_PGS_SS"] = "4" });
        return true;
    }

    /// <summary>
    /// The preset settings.ini holds now (Enhanced when none of the preset's keys is set), or null
    /// when its picture settings are a mix of no preset (changed on the PC Settings page). Setting
    /// up again starts on it, so a player's earlier choice is kept (DEVLOG "Setup window: the
    /// picture preset is kept").
    /// </summary>
    public static Preset? Current()
    {
        foreach (var preset in new[] { Preset.Enhanced, Preset.Smooth, Preset.Original })
            if (Values(preset).All(kv => Get(kv.Key) == kv.Value))
                return preset;
        return null;
    }

    /// <summary>The value of NAME in settings.ini, or "" when it is not set.</summary>
    public static string Get(string key)
    {
        var path = Paths.SettingsFile;
        if (!File.Exists(path))
            return "";
        var line = File.ReadAllLines(path).LastOrDefault(l => l.TrimStart().StartsWith(key + "=", StringComparison.Ordinal));
        return line == null ? "" : line[(line.IndexOf('=') + 1)..].Trim();
    }

    /// <summary>Sets NAME=value lines (an empty value removes the line).</summary>
    public static void Set(IReadOnlyDictionary<string, string> values)
    {
        var path = Paths.SettingsFile;
        var lines = File.Exists(path) ? File.ReadAllLines(path).ToList() : new List<string>();
        foreach (var (key, value) in values)
        {
            lines.RemoveAll(line => line.TrimStart().StartsWith(key + "=", StringComparison.Ordinal));
            if (value.Length > 0)
                lines.Add($"{key}={value}");
        }
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        File.WriteAllLines(path, lines);
    }
}
