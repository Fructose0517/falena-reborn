using System.IO;
using System.IO.Compression;
using System.Text;
using Microsoft.Win32;

namespace FalenaSetup;

/// <summary>
/// "Collect logs" (DEVLOG "Setup window"): one zip on the Desktop for a bug report with the logs of
/// setup and of the latest game runs (logs\), the game's settings.ini and a short system summary.
/// Nothing from the disc or private\ goes in.
/// </summary>
public static class LogCollector
{
    public static string LogsFolder => Path.Combine(Paths.Root, "logs");

    public static string Collect()
    {
        var stamp = DateTime.Now.ToString("yyyy-MM-dd_HH-mm-ss");
        // FALENA_SETUP_LOGS_TO=<dir> (tests): somewhere else than the Desktop.
        var desktop = Environment.GetEnvironmentVariable("FALENA_SETUP_LOGS_TO") is { Length: > 0 } to
            ? to : Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory);
        var zipPath = Path.Combine(desktop, $"falena-reborn-logs-{stamp}.zip");
        using var zip = ZipFile.Open(zipPath, ZipArchiveMode.Create);
        if (Directory.Exists(LogsFolder))
            foreach (var file in Directory.GetFiles(LogsFolder).OrderByDescending(File.GetLastWriteTimeUtc).Take(30))
                Add(zip, file, "logs/" + Path.GetFileName(file));
        if (File.Exists(Paths.SettingsFile))
            Add(zip, Paths.SettingsFile, "settings.ini");
        // The game's crash dumps (DEVLOG "Crash dumps"): the 3 newest, stacks and modules only.
        var crashes = Path.Combine(Paths.LocalData, "crashes");
        if (Directory.Exists(crashes))
            foreach (var file in Directory.GetFiles(crashes, "*.dmp").OrderByDescending(File.GetLastWriteTimeUtc).Take(3))
                Add(zip, file, "crashes/" + Path.GetFileName(file));
        var entry = zip.CreateEntry("system.txt");
        using (var writer = new StreamWriter(entry.Open(), new UTF8Encoding(false)))
            writer.Write(SystemSummary());
        return zipPath;
    }

    static void Add(ZipArchive zip, string file, string name)
    {
        // Shared read: the game may still be writing its log.
        using var source = new FileStream(file, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
        using var target = zip.CreateEntry(name, CompressionLevel.Optimal).Open();
        source.CopyTo(target);
    }

    public static string SystemSummary()
    {
        var text = new StringBuilder();
        text.AppendLine($"Falena Reborn Setup {typeof(LogCollector).Assembly.GetName().Version}");
        text.AppendLine($"Collected: {DateTime.Now:yyyy-MM-dd HH:mm:ss zzz}");
        text.AppendLine($"Windows: {Environment.OSVersion.VersionString} ({(Environment.Is64BitOperatingSystem ? "64-bit" : "32-bit")})");
        text.AppendLine($"Windows build: {Registry.GetValue(@"HKEY_LOCAL_MACHINE\SOFTWARE\Microsoft\Windows NT\CurrentVersion", "DisplayVersion", "?")}");
        text.AppendLine($"CPU: {Registry.GetValue(@"HKEY_LOCAL_MACHINE\HARDWARE\DESCRIPTION\System\CentralProcessor\0", "ProcessorNameString", "?")}".Trim());
        text.AppendLine($"Logical processors: {Environment.ProcessorCount}");
        text.AppendLine($"Memory: {GC.GetGCMemoryInfo().TotalAvailableMemoryBytes / (1024.0 * 1024 * 1024):0.0} GB");
        foreach (var gpu in Gpus())
            text.AppendLine($"GPU: {gpu}");
        text.AppendLine($".NET: {Environment.Version}");
        text.AppendLine($"Game built: {(Paths.GameBuilt ? "yes, " + File.GetLastWriteTime(Paths.GameExe).ToString("yyyy-MM-dd HH:mm") : "no")}");
        text.AppendLine($"HD texture pack: {(Directory.Exists(Paths.HdTextures) ? "installed" : "not installed")}");
        var provenance = Path.Combine(Paths.Root, @"private\generated\provenance.json");
        text.AppendLine($"Recompiled code: {(File.Exists(provenance) ? "yes" : "no")}");
        return text.ToString();
    }

    // Display adapters from the registry's display class (no WMI needed).
    static IEnumerable<string> Gpus()
    {
        using var key = Registry.LocalMachine.OpenSubKey(@"SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}");
        if (key == null)
            yield break;
        var seen = new HashSet<string>();
        foreach (var name in key.GetSubKeyNames().Where(n => n.All(char.IsDigit)))
        {
            using var adapter = key.OpenSubKey(name);
            if (adapter?.GetValue("DriverDesc") is string desc && seen.Add(desc))
                yield return $"{desc} (driver {adapter.GetValue("DriverVersion") ?? "?"})";
        }
    }
}
