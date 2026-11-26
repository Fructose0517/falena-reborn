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

    public static void Apply(Preset preset)
    {
        var path = Paths.SettingsFile;
        var lines = File.Exists(path) ? File.ReadAllLines(path).ToList() : new List<string>();
        foreach (var (key, value) in Values(preset))
        {
            lines.RemoveAll(line => line.TrimStart().StartsWith(key + "=", StringComparison.Ordinal));
            if (value.Length > 0)
                lines.Add($"{key}={value}");
        }
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        File.WriteAllLines(path, lines);
    }
}
