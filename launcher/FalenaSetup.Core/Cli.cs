using System.Diagnostics;
using System.IO;
using System.Text.RegularExpressions;

namespace FalenaSetup;

/// <summary>
/// Windowless modes for RecompLauncher (recomplauncher.json; DEVLOG "RecompLauncher"). Without these
/// arguments and without RECOMPLAUNCHER_DATA the setup window behaves as before.
///
///   --prepare --iso=PATH [--build-tools] [--hd-pack] [--jp-iso=PATH]
///       builds the game with the build script (setup.ps1, setup.sh) and prints "progress F text" lines; exit 0 when built.
///   --play --iso=PATH
///       starts the built game with that disc image; its output goes to logs\play-DATE.log.
///
/// Under the launcher (RECOMPLAUNCHER_DATA set) everything goes into that folder: the build in
/// {data}\game, settings.ini, textures\, voices\ and resume.state in {data} (SUIKODEN_DATA_DIR for
/// the game, runtime/suikoden5_paths.h).
/// </summary>
public static class Cli
{
    /// <summary>Points the setup's folders at RECOMPLAUNCHER_DATA. Called before anything reads Paths.</summary>
    public static void UseLauncherData()
    {
        if (Environment.GetEnvironmentVariable("RECOMPLAUNCHER_DATA") is not { Length: > 0 } data)
            return;
        void Default(string name, string value)
        {
            if (Environment.GetEnvironmentVariable(name) is not { Length: > 0 })
                Environment.SetEnvironmentVariable(name, value);
        }
        Default("FALENA_SETUP_DATA_DIR", data);
        Default("FALENA_SETUP_INSTALL_DIR", Path.Combine(data, "game"));
        Default("SUIKODEN_DATA_DIR", data);
    }

    /// <summary>
    /// Inside RecompLauncher's Flatpak (Linux): its sandbox has no compiler, CMake or FFmpeg headers
    /// and cannot start programs installed on the PC (RecompLauncher's docs/FLATPAK.md), so the game
    /// can neither be built nor run there. Both modes stop with exit code 5 (recomplauncher.json).
    /// </summary>
    static bool InFlatpak => !OperatingSystem.IsWindows() &&
        (Environment.GetEnvironmentVariable("FLATPAK_ID") is { Length: > 0 } || File.Exists("/.flatpak-info"));

    const string FlatpakMessage = "The Flatpak version of RecompLauncher can't build or run Falena Reborn (its sandbox has no compiler). "
        + "Use RecompLauncher's AppImage or .deb version, or FalenaRebornSetup from the game's releases.";

    static string? Value(string[] args, string name) =>
        args.FirstOrDefault(a => a.StartsWith(name + "=", StringComparison.Ordinal)) is { } a ? a[(name.Length + 1)..].Trim('"') : null;

    static string lastProgress = "";
    static void Say(string line)
    {
        if (line.StartsWith("progress ", StringComparison.Ordinal))
        {
            if (line == lastProgress)
                return; // (the compiles print thousands of "[n/total]" lines)
            lastProgress = line;
        }
        Console.Out.WriteLine(line);
        Console.Out.Flush();
    }

    // The build's steps (the build script's "@@STEP id") as parts of the progress bar.
    static readonly (string Id, double Start, string Text)[] Steps =
    {
        ("tools-check", 0.00, "Checking the build tools"),
        ("install", 0.01, "Installing the build tools"),
        ("venv", 0.12, "Preparing the build scripts"),
        ("fetch", 0.13, "Fetching the recompiler and the GPU renderer"),
        ("recompiler", 0.19, "Building the recompiler"),
        ("disc", 0.25, "Checking and reading your disc"),
        ("saves", 0.27, "Checking and reading your disc"),
        ("overlays", 0.27, "Checking and reading your disc"),
        ("recompile", 0.29, "Recompiling the game's code"),
        ("overlay", 0.33, "Recompiling the game's code"),
        ("cddriver", 0.36, "Recompiling the game's code"),
        ("hdpack", 0.37, "Installing the HD texture pack"),
        ("voices", 0.42, "Building the Japanese voices"),
        ("build", 0.45, "Compiling the game (about 15 minutes)"),
        ("done", 1.00, "Built"),
    };

    // What a finished build was made from; written last, removed before a build starts.
    static string Marker => Path.Combine(Paths.Root, ".prepared");

    public static async Task<int> Prepare(string[] args)
    {
        if (InFlatpak)
        {
            Say(FlatpakMessage);
            return 5;
        }
        var iso = Value(args, "--iso");
        if (iso == null || !File.Exists(iso))
        {
            Say("The disc image was not found: " + (iso ?? "(none given)"));
            return 2;
        }
        var jpIso = Value(args, "--jp-iso");
        var setup = new SetupOptions
        {
            Iso = iso,
            Jobs = Math.Max(1, Environment.ProcessorCount - 2),
            InstallPrerequisites = args.Contains("--build-tools") && Platform.Current.CanInstallPrerequisites,
            HdPack = args.Contains("--hd-pack") ? "default" : null,
            JapaneseIso = jpIso is { Length: > 0 } && File.Exists(jpIso) ? jpIso : null,
        };
        var options = Platform.Current.SetupArguments(setup);
        var made = $"{AppInfo.Version} {SourceDownload.Ref}|{string.Join("|", options.Where(o => o != "-InstallPrerequisites" && !o.All(char.IsDigit)))}";
        if (Paths.GameBuilt && SourceDownload.UpToDate() && File.Exists(Marker) && File.ReadAllText(Marker) == made)
        {
            Say("progress 1 Already built");
            return 0;
        }
        if (File.Exists(Marker))
            File.Delete(Marker);
        try
        {
            if (!SourceDownload.UpToDate())
            {
                Say("progress 0 Downloading the project's files");
                await SourceDownload.Fetch(new Progress<(long Bytes, long Total)>(_ => { }));
            }
        }
        catch (Exception ex)
        {
            Say("The project's files could not be downloaded: " + ex.Message);
            return 1;
        }

        var info = Platform.Current.ScriptStart(Paths.SetupScript, options);
        info.WorkingDirectory = Paths.Root;
        info.Environment["FALENA_SETUP_MACHINE"] = "1";
        Directory.CreateDirectory(LogCollector.LogsFolder);
        using var log = new StreamWriter(Path.Combine(LogCollector.LogsFolder, $"setup-{DateTime.Now:yyyy-MM-dd_HH-mm-ss}.log"));
        log.WriteLine($"Falena Reborn Setup (RecompLauncher): {string.Join(" ", options)}");
        string? failure = null;
        string? installCommand = null; // (setup.sh: the distribution's package command for missing tools)
        int step = 0;
        double stepFraction = 0; // (never backwards: build-linux.sh runs ninja more than once in a step)
        var gate = new object();
        void OnLine(string? line)
        {
            if (line == null)
                return;
            lock (gate)
            {
                log.WriteLine(line);
                if (line.StartsWith("@@STEP ", StringComparison.Ordinal))
                {
                    var id = line[7..].Trim();
                    var i = Array.FindIndex(Steps, s => s.Id == id);
                    if (i >= 0)
                    {
                        step = i;
                        stepFraction = 0;
                        Say(FormattableString.Invariant($"progress {Steps[i].Start:0.000} {Steps[i].Text}"));
                    }
                    return;
                }
                if (line.StartsWith("@@FAIL ", StringComparison.Ordinal))
                {
                    failure = line[7..].Trim();
                    return;
                }
                if (line.StartsWith("@@INSTALL-COMMAND ", StringComparison.Ordinal))
                {
                    installCommand = line[18..].Trim();
                    return;
                }
                if (line.StartsWith("@@", StringComparison.Ordinal))
                    return;
                // "[n/total]" lines of the compiles move the bar inside their step.
                var m = Regex.Match(line, @"^\[(\d+)/(\d+)\]");
                if (m.Success && step + 1 < Steps.Length)
                {
                    var fraction = stepFraction = Math.Max(stepFraction, double.Parse(m.Groups[1].Value) / Math.Max(1, double.Parse(m.Groups[2].Value)));
                    var next = Steps.Skip(step + 1).First(s => s.Start > Steps[step].Start).Start;
                    Say(FormattableString.Invariant($"progress {Steps[step].Start + (next - Steps[step].Start) * fraction:0.000} {Steps[step].Text}"));
                }
                Say(line);
            }
        }
        Process process;
        try
        {
            process = Process.Start(info)!;
        }
        catch (Exception ex)
        {
            Say($"{Platform.Current.ScriptHostName} could not be started: " + ex.Message);
            return 1;
        }
        var pumps = Task.WhenAll(ProcessLines.Pump(process.StandardOutput.BaseStream, OnLine),
                                 ProcessLines.Pump(process.StandardError.BaseStream, OnLine));
        await process.WaitForExitAsync();
        await pumps;
        log.WriteLine($"exit code {process.ExitCode}");
        if (process.ExitCode != 0 || !Paths.GameBuilt)
        {
            // (the player reads the last lines first: the reason goes last)
            Say(failure ?? $"The build stopped with code {process.ExitCode}. The full log is in {LogCollector.LogsFolder}.");
            // (last: the command that gets the player going again)
            if (installCommand != null)
                Say("Install the missing build tools in a terminal, then set up again: " + installCommand);
            return process.ExitCode != 0 ? process.ExitCode : 1;
        }
        File.WriteAllText(Marker, made);
        Say("progress 1 Built");
        return 0;
    }

    public static async Task<int> Play(string[] args)
    {
        if (InFlatpak)
        {
            Say(FlatpakMessage);
            return 5;
        }
        var iso = Value(args, "--iso");
        if (!Paths.GameBuilt)
            return 2;
        if (iso == null || !File.Exists(iso))
            return 3;
        var info = new ProcessStartInfo(Paths.GameExe)
        {
            UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true,
            WorkingDirectory = Path.GetDirectoryName(Paths.GameExe)!,
        };
        info.ArgumentList.Add(Paths.GameElf);
        // As tools/play.ps1 and play.sh: the runtime reads the disc through the image and the disc's CD service.
        info.Environment["SUIKODEN_DISC_IMAGE"] = iso;
        info.Environment["SUIKODEN_EXPERIMENTAL_CDVD"] = "1";
        Directory.CreateDirectory(LogCollector.LogsFolder);
        var logPath = Path.Combine(LogCollector.LogsFolder, $"play-{DateTime.Now:yyyy-MM-dd_HH-mm-ss}.log");
        using (var log = new FileStream(logPath, FileMode.Create, FileAccess.Write, FileShare.ReadWrite))
        {
            var gate = new object();
            async Task Copy(Stream from)
            {
                var buffer = new byte[16384];
                int read;
                while ((read = await from.ReadAsync(buffer)) > 0)
                    lock (gate)
                    {
                        log.Write(buffer, 0, read);
                        log.Flush();
                    }
            }
            var process = Process.Start(info)!;
            await Task.WhenAll(Copy(process.StandardOutput.BaseStream), Copy(process.StandardError.BaseStream), process.WaitForExitAsync());
            Environment.ExitCode = process.ExitCode;
        }
        // The 10 newest runs are kept (as tools/play.ps1 and play.sh).
        foreach (var old in Directory.GetFiles(LogCollector.LogsFolder, "play-*.log").OrderByDescending(f => f).Skip(10))
            try { File.Delete(old); } catch (IOException) { }
        return Environment.ExitCode;
    }
}
