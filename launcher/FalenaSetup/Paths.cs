using System.IO;
using System.Text.Json;

namespace FalenaSetup;

/// <summary>Where the project and its outputs are, and the state setup.ps1 keeps (.setup.json).</summary>
public static class Paths
{
    // The project folder: the first folder above the exe that holds setup.ps1 (under
    // launcher\FalenaSetup\bin\... while developing, or the exe placed in a project copy); otherwise
    // the install folder, where the released exe downloads the project's files (SourceDownload).
    public static readonly string Root = FindRoot() ?? InstallRoot;

    // %LOCALAPPDATA%\Falena-Reborn\game; FALENA_SETUP_INSTALL_DIR overrides it (tests).
    public static string InstallRoot => Environment.GetEnvironmentVariable("FALENA_SETUP_INSTALL_DIR") is { Length: > 0 } d
        ? d : Path.Combine(LocalData, "game");
    public static bool HasSource => File.Exists(SetupScript);

    public static string SetupScript => Path.Combine(Root, "setup.ps1");
    public static string StateFile => Path.Combine(Root, ".setup.json");
    public static string GameExe => Path.Combine(Root, @"build\windows-runtime\ps2xRuntime\FalenaReborn.exe");
    public static string PlayScript => Path.Combine(Root, @"tools\play.ps1");
    public static string SavesFolder => Path.Combine(Root, @"private\game\mc0");
    // The player's files: settings.ini, textures\, movies\ (runtime/suikoden5_paths.h), and the
    // installed game in game\. Was %LOCALAPPDATA%\Suikoden5-PC until 2026-11-26 (MigrateOldData).
    // FALENA_SETUP_DATA_DIR overrides it (tests).
    public static string LocalData => Environment.GetEnvironmentVariable("FALENA_SETUP_DATA_DIR") is { Length: > 0 } d
        ? d : Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Falena-Reborn");
    static string OldLocalData => Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Suikoden5-PC");

    /// <summary>Moves settings.ini, textures\ and movies\ from the old folder when the new one lacks them
    /// (as the game does on start). Anything else there (a developer build) stays.</summary>
    public static void MigrateOldData()
    {
        try
        {
            if (Environment.GetEnvironmentVariable("FALENA_SETUP_DATA_DIR") is { Length: > 0 } || !Directory.Exists(OldLocalData))
                return;
            Directory.CreateDirectory(LocalData);
            var oldIni = Path.Combine(OldLocalData, "settings.ini");
            var newIni = Path.Combine(LocalData, "settings.ini");
            if (File.Exists(oldIni) && !File.Exists(newIni))
                File.Copy(oldIni, newIni);
            foreach (var sub in new[] { "textures", "movies" })
            {
                string from = Path.Combine(OldLocalData, sub), to = Path.Combine(LocalData, sub);
                if (Directory.Exists(from) && !Directory.Exists(to))
                    Directory.Move(from, to);
            }
        }
        catch (Exception)
        {
            // (in use or no access: the files stay where they are; the game tries again)
        }
    }
    // The game's settings.ini (runtime/suikoden5_settings.cpp); SUIKODEN_SETTINGS points elsewhere (tests).
    public static string SettingsFile => Environment.GetEnvironmentVariable("SUIKODEN_SETTINGS") is { Length: > 0 } s && s != "0"
        ? s : Path.Combine(LocalData, "settings.ini");
    public static string HdTextures => Path.Combine(LocalData, @"textures\SLUS-21291\replacements");

    // The prepared disc's boot ELF (tools/project.py prepare writes "boot" into the manifest; older US
    // preparations have none).
    public static string BootElf
    {
        get
        {
            try
            {
                var manifest = Path.Combine(Root, @"private\game\disc-manifest.json");
                using var doc = System.Text.Json.JsonDocument.Parse(File.ReadAllText(manifest));
                if (doc.RootElement.TryGetProperty("boot", out var boot) && boot.GetString() is { } name &&
                    Array.Exists(IsoCheck.Discs, d => d.Boot == name))
                    return Path.Combine(Root, @"private\game", name);
            }
            catch (Exception)
            {
                // (no manifest yet, or unreadable: the US name, as before)
            }
            return Path.Combine(Root, @"private\game\SLUS_212.91");
        }
    }

    public static bool GameBuilt => File.Exists(GameExe) && File.Exists(BootElf);

    public static string? SavedIso()
    {
        try
        {
            if (!File.Exists(StateFile))
                return null;
            using var doc = JsonDocument.Parse(File.ReadAllText(StateFile));
            return doc.RootElement.TryGetProperty("iso", out var iso) ? iso.GetString() : null;
        }
        catch (Exception)
        {
            return null;
        }
    }

    static string? FindRoot()
    {
        if (Environment.GetEnvironmentVariable("FALENA_SETUP_INSTALL_DIR") is { Length: > 0 })
            return null;
        for (var dir = new DirectoryInfo(AppContext.BaseDirectory); dir != null; dir = dir.Parent)
            if (File.Exists(Path.Combine(dir.FullName, "setup.ps1")))
                return dir.FullName;
        return null;
    }
}
