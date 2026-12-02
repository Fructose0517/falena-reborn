using System.Diagnostics;
using System.Runtime.Versioning;
using Microsoft.Win32;

namespace FalenaSetup;

/// <summary>
/// What differs between systems: the build script and its host (setup.ps1 in Windows PowerShell,
/// setup.sh in bash), where the build puts the game, the system summary for bug reports, and how
/// files and folders are shown. Everything else in the setup is the same everywhere.
/// </summary>
public abstract class Platform
{
    /// <summary>
    /// This system's. macOS uses the Linux one until the game builds there (setup.sh, the same
    /// layout); its own (sw_vers, open -R, MoltenVK) comes with that build.
    /// </summary>
    public static readonly Platform Current = OperatingSystem.IsWindows() ? new WindowsPlatform() : new LinuxPlatform();

    /// <summary>The build script at the project's root, which also marks a project folder.</summary>
    public abstract string SetupScriptName { get; }

    /// <summary>The host that runs the scripts, for messages ("... could not be started").</summary>
    public abstract string ScriptHostName { get; }

    /// <summary>The built game, relative to the project folder.</summary>
    public abstract string GameExe { get; }

    /// <summary>The script that starts the game, relative to the project folder.</summary>
    public abstract string PlayScript { get; }

    /// <summary>Whether the build script can install missing build tools itself.</summary>
    public abstract bool CanInstallPrerequisites { get; }

    /// <summary>
    /// A build tool as the setup window lists it. Matches tells which of the build script's
    /// "@@MISSING name|size" names are this tool; OnlyWhenMissing hides it when it is there.
    /// </summary>
    public sealed record Tool(string Name, string Detail, Func<string, bool> Matches, bool OnlyWhenMissing = false);

    /// <summary>The build tools the window lists, in order.</summary>
    public abstract IReadOnlyList<Tool> BuildTools { get; }

    /// <summary>PCSX2's first memory card where PCSX2 keeps it by default (it may not be there).</summary>
    public abstract string Pcsx2Card();

    /// <summary>The build script's arguments for these options.</summary>
    public abstract IReadOnlyList<string> SetupArguments(SetupOptions options);

    /// <summary>A start of a script of the project (setup or play) with these arguments, output redirected.</summary>
    public abstract ProcessStartInfo ScriptStart(string script, IEnumerable<string> arguments);

    /// <summary>The build's Python, newest layout first (tools/jp_voices.py runs with it).</summary>
    public abstract IEnumerable<string> BuildPythons(string root);

    /// <summary>The Vulkan loader's file names, tried in order.</summary>
    public abstract IEnumerable<string> VulkanLibraries { get; }

    /// <summary>"Windows 11 24H2 (build 26100)", "Fedora Linux 45": the system for bug reports.</summary>
    public abstract string SystemName();

    public abstract string CpuName();

    /// <summary>The graphics adapters with their drivers, as the system lists them.</summary>
    public abstract IEnumerable<string> Gpus();

    /// <summary>The system lines of the logs zip's system.txt.</summary>
    public abstract IEnumerable<string> SystemLines();

    /// <summary>Shows a file selected in the file manager (its folder where that cannot select).</summary>
    public abstract void Reveal(string file);

    /// <summary>Opens a text file (THIRD_PARTY_NOTICES.md) in a text viewer.</summary>
    public virtual void OpenText(string file) => Open(file);

    /// <summary>Opens a folder, a URL or a file with the system's default program.</summary>
    public virtual void Open(string target) =>
        Process.Start(new ProcessStartInfo(target) { UseShellExecute = true })?.Dispose();

    /// <summary>Where the logs zip goes: the Desktop, or the home folder when there is none.</summary>
    public virtual string ReportFolder()
    {
        var desktop = Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory);
        return desktop.Length > 0 && Directory.Exists(desktop) ? desktop : Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
    }

    protected static ProcessStartInfo Redirected(string program) => new(program)
    {
        UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true,
    };
}

[SupportedOSPlatform("windows")]
sealed class WindowsPlatform : Platform
{
    public override string SetupScriptName => "setup.ps1";
    public override string ScriptHostName => "Windows PowerShell";
    public override string GameExe => Path.Combine("build", "windows-runtime", "ps2xRuntime", "FalenaReborn.exe");
    public override string PlayScript => Path.Combine("tools", "play.ps1");
    public override bool CanInstallPrerequisites => true;

    static Func<string, bool> Starts(string prefix) => name => name.StartsWith(prefix, StringComparison.OrdinalIgnoreCase);

    // (winget: listed only when missing; setup.ps1 installs it first, DEVLOG "Clean-PC install test")
    public override IReadOnlyList<Tool> BuildTools { get; } = new Tool[]
    {
        new("Windows Package Manager", "winget: installs Visual Studio", Starts("Windows Package Manager"), OnlyWhenMissing: true),
        new("Git", "", Starts("Git")),
        new("Python", "portable copy in the game's folder", Starts("Python")),
        new("Visual Studio", "Build Tools: C++ compiler, CMake tools, Windows SDK", Starts("Visual Studio")),
    };

    public override string Pcsx2Card() =>
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments), "PCSX2", "memcards", "Mcd001.ps2");

    public override IReadOnlyList<string> SetupArguments(SetupOptions o)
    {
        var args = new List<string>();
        if (o.CheckOnly)
            args.Add("-CheckOnly");
        if (o.Iso != null)
            args.AddRange(new[] { "-Iso", o.Iso });
        if (o.Jobs is { } jobs)
            args.AddRange(new[] { "-Jobs", jobs.ToString() });
        if (o.ImportCard != null)
            args.AddRange(new[] { "-ImportCard", o.ImportCard });
        if (o.InstallPrerequisites)
            args.Add("-InstallPrerequisites");
        if (o.HdPack != null)
            args.AddRange(new[] { "-HdPack", o.HdPack });
        if (o.JapaneseIso != null)
            args.AddRange(new[] { "-JapaneseIso", o.JapaneseIso });
        return args;
    }

    public override ProcessStartInfo ScriptStart(string script, IEnumerable<string> arguments)
    {
        var info = Redirected("powershell.exe");
        foreach (var a in new[] { "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", script }.Concat(arguments))
            info.ArgumentList.Add(a);
        return info;
    }

    // (setup's portable Python; .venv from builds before 2026-11-30)
    public override IEnumerable<string> BuildPythons(string root) => new[]
    {
        Path.Combine(root, ".tools", "python", "python.exe"),
        Path.Combine(root, ".venv", "Scripts", "python.exe"),
    };

    public override IEnumerable<string> VulkanLibraries => new[] { "vulkan-1.dll" };

    // Read without WMI.
    public override string SystemName()
    {
        try
        {
            using var nt = Registry.LocalMachine.OpenSubKey(@"SOFTWARE\Microsoft\Windows NT\CurrentVersion");
            int.TryParse(nt?.GetValue("CurrentBuild") as string, out var build);
            return $"Windows {(build >= 22000 ? "11" : "10")} {nt?.GetValue("DisplayVersion")} (build {build})";
        }
        catch (Exception)
        {
            return "Windows";
        }
    }

    public override string CpuName()
    {
        try
        {
            using var p0 = Registry.LocalMachine.OpenSubKey(@"HARDWARE\DESCRIPTION\System\CentralProcessor\0");
            return (p0?.GetValue("ProcessorNameString") as string ?? "").Trim();
        }
        catch (Exception)
        {
            return "";
        }
    }

    // Display adapters from the registry's display class (no WMI needed).
    public override IEnumerable<string> Gpus()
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

    public override IEnumerable<string> SystemLines()
    {
        yield return $"Windows: {Environment.OSVersion.VersionString} ({(Environment.Is64BitOperatingSystem ? "64-bit" : "32-bit")})";
        yield return $"Windows build: {Registry.GetValue(@"HKEY_LOCAL_MACHINE\SOFTWARE\Microsoft\Windows NT\CurrentVersion", "DisplayVersion", "?")}";
        yield return $"CPU: {Registry.GetValue(@"HKEY_LOCAL_MACHINE\HARDWARE\DESCRIPTION\System\CentralProcessor\0", "ProcessorNameString", "?")}".Trim();
    }

    public override void Reveal(string file) =>
        Process.Start(new ProcessStartInfo("explorer.exe", $"/select,\"{file}\"") { UseShellExecute = true })?.Dispose();

    public override void Open(string target)
    {
        // (a folder opens in Explorer: the shell would also take a folder, but explorer.exe is what
        // the window always used)
        if (Directory.Exists(target))
            Process.Start(new ProcessStartInfo("explorer.exe", $"\"{target}\"") { UseShellExecute = true })?.Dispose();
        else
            base.Open(target);
    }

    // (.md has no program on a fresh Windows)
    public override void OpenText(string file) =>
        Process.Start(new ProcessStartInfo("notepad.exe", $"\"{file}\"") { UseShellExecute = true })?.Dispose();
}

sealed class LinuxPlatform : Platform
{
    public override string SetupScriptName => "setup.sh";
    public override string ScriptHostName => "bash";
    public override string GameExe => Path.Combine("build", "linux-runtime", "ps2xRuntime", "FalenaReborn");
    public override string PlayScript => "play.sh";
    // (setup.sh installs nothing: it prints the distribution's package command, @@INSTALL-COMMAND)
    public override bool CanInstallPrerequisites => false;

    // setup.sh's "@@MISSING" names: git, cmake, ninja, pkg-config, "a C++ compiler (...)",
    // "Python 3.11 or newer (with venv)", "<pkg-config module> (development files)".
    public override IReadOnlyList<Tool> BuildTools { get; } = new Tool[]
    {
        new("Git", "", name => name == "git"),
        new("Python", "3.11 or newer, with venv", name => name.StartsWith("Python", StringComparison.Ordinal)),
        new("CMake and Ninja", "", name => name is "cmake" or "ninja"),
        new("C++ compiler", "g++ or clang++", name => name.StartsWith("a C++ compiler", StringComparison.Ordinal)),
        new("pkg-config", "", name => name == "pkg-config"),
        new("Libraries", "FFmpeg, X11 and OpenGL development files", name => name.EndsWith("(development files)", StringComparison.Ordinal)),
    };

    // The native PCSX2 first, then its Flatpak.
    public override string Pcsx2Card()
    {
        var home = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
        var config = Environment.GetEnvironmentVariable("XDG_CONFIG_HOME") is { Length: > 0 } c ? c : Path.Combine(home, ".config");
        var native = Path.Combine(config, "PCSX2", "memcards", "Mcd001.ps2");
        var flatpak = Path.Combine(home, ".var", "app", "net.pcsx2.PCSX2", "config", "PCSX2", "memcards", "Mcd001.ps2");
        return !File.Exists(native) && File.Exists(flatpak) ? flatpak : native;
    }

    public override IReadOnlyList<string> SetupArguments(SetupOptions o)
    {
        var args = new List<string>();
        if (o.CheckOnly)
            args.Add("--check-only");
        if (o.Iso != null)
            args.AddRange(new[] { "--iso", o.Iso });
        if (o.Jobs is { } jobs)
            args.AddRange(new[] { "--jobs", jobs.ToString() });
        if (o.ImportCard != null)
            args.AddRange(new[] { "--import-card", o.ImportCard });
        if (o.HdPack != null)
            args.AddRange(new[] { "--hd-pack", o.HdPack });
        if (o.JapaneseIso != null)
            args.AddRange(new[] { "--japanese-iso", o.JapaneseIso });
        return args;
    }

    // Through bash, so a script without its executable bit (an unpacked archive) still runs.
    public override ProcessStartInfo ScriptStart(string script, IEnumerable<string> arguments)
    {
        var info = Redirected("bash");
        info.ArgumentList.Add(script);
        foreach (var a in arguments)
            info.ArgumentList.Add(a);
        return info;
    }

    public override IEnumerable<string> BuildPythons(string root) => new[] { Path.Combine(root, ".venv", "bin", "python") };

    public override IEnumerable<string> VulkanLibraries => OperatingSystem.IsMacOS()
        ? new[] { "libvulkan.1.dylib", "libMoltenVK.dylib" }
        : new[] { "libvulkan.so.1", "libvulkan.so" };

    public override string SystemName()
    {
        try
        {
            foreach (var line in File.ReadLines("/etc/os-release"))
                if (line.StartsWith("PRETTY_NAME=", StringComparison.Ordinal))
                    return line[12..].Trim('"');
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
        return System.Runtime.InteropServices.RuntimeInformation.OSDescription;
    }

    public override string CpuName()
    {
        try
        {
            foreach (var line in File.ReadLines("/proc/cpuinfo"))
                if (line.StartsWith("model name", StringComparison.Ordinal) && line.IndexOf(':') is var colon and > 0)
                    return line[(colon + 1)..].Trim();
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
        return "";
    }

    // lspci's display controllers when it is there; otherwise the kernel's DRM cards (driver and
    // PCI ids only, without lspci's name list).
    public override IEnumerable<string> Gpus()
    {
        var found = new List<string>();
        try
        {
            var info = Redirected("lspci");
            info.ArgumentList.Add("-mm");
            using var process = Process.Start(info)!;
            var output = process.StandardOutput.ReadToEnd();
            process.WaitForExit(5000);
            foreach (var line in output.Split('\n'))
            {
                // Slot "Class" "Vendor" "Device" ...
                var fields = System.Text.RegularExpressions.Regex.Matches(line, "\"([^\"]*)\"").Select(m => m.Groups[1].Value).ToList();
                if (fields.Count >= 3 && System.Text.RegularExpressions.Regex.IsMatch(fields[0], "VGA|3D|Display"))
                    found.Add($"{fields[1]} {fields[2]}");
            }
        }
        catch (Exception)
        {
            // (no lspci)
        }
        if (found.Count > 0)
            return found;
        try
        {
            foreach (var card in Directory.GetDirectories("/sys/class/drm", "card*").Where(d => !Path.GetFileName(d).Contains('-')).Order())
            {
                var device = Path.Combine(card, "device");
                string Read(string name) => File.Exists(Path.Combine(device, name)) ? File.ReadAllText(Path.Combine(device, name)).Trim() : "?";
                var driver = File.ReadLines(Path.Combine(device, "uevent")).FirstOrDefault(l => l.StartsWith("DRIVER=", StringComparison.Ordinal))?[7..] ?? "?";
                found.Add($"{Read("vendor")}:{Read("device")} (driver {driver})");
            }
        }
        catch (Exception)
        {
            // (no /sys)
        }
        return found;
    }

    public override IEnumerable<string> SystemLines()
    {
        yield return $"System: {SystemName()}";
        string kernel;
        try { kernel = File.ReadAllText("/proc/sys/kernel/osrelease").Trim(); }
        catch (Exception) { kernel = Environment.OSVersion.Version.ToString(); }
        yield return $"Kernel: {kernel} ({System.Runtime.InteropServices.RuntimeInformation.OSArchitecture})";
        yield return $"Session: {Environment.GetEnvironmentVariable("XDG_SESSION_TYPE") ?? "?"} {Environment.GetEnvironmentVariable("XDG_CURRENT_DESKTOP") ?? ""}".TrimEnd();
        yield return $"CPU: {CpuName()}";
    }

    // (file managers differ in how they select a file: the folder opens instead)
    public override void Reveal(string file) => Open(Path.GetDirectoryName(file) ?? file);
}
