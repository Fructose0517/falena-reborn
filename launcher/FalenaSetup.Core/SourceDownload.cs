using System.IO;
using System.IO.Compression;
using System.Net.Http;

namespace FalenaSetup;

/// <summary>
/// The released exe comes alone: the build script (setup.ps1, setup.sh) and the scripts it runs are downloaded from the
/// project's GitHub source archive into the install folder (Paths.InstallRoot). The archive holds
/// only the project's own files (no game code or data); the game is built from the player's disc.
/// </summary>
public static class SourceDownload
{
    public const string Repo = "https://github.com/Fructose0517/falena-reborn";

    // The source this exe was built from: CI stamps the tag (releases) or the commit (main builds)
    // as SourceRef (FalenaSetup.csproj); a local build takes main.
    public static string Ref => AppInfo.SourceRef ?? "main";

    // FALENA_SETUP_SOURCE_URL overrides the archive (tests): an http(s) URL or a local .zip path.
    static string Url => Environment.GetEnvironmentVariable("FALENA_SETUP_SOURCE_URL") is { Length: > 0 } u
        ? u : $"{Repo}/archive/{Ref}.zip";

    static string Marker => Path.Combine(Paths.Root, ".source-ref");

    /// <summary>True when the files are there and match this exe (always, in a project copy).</summary>
    public static bool UpToDate()
    {
        if (!Paths.HasSource)
            return false;
        if (!File.Exists(Marker))
            return true; // a git checkout or a copy the player made: never overwritten
        return File.ReadAllText(Marker).Trim() == Url;
    }

    /// <summary>
    /// Downloads and unpacks the archive over Paths.Root. Files of the player's build (private\,
    /// build\, external\, .setup.json) are not in the archive, so they are kept.
    /// progress(bytes, total or -1) is called on the caller's context.
    /// </summary>
    public static async Task Fetch(IProgress<(long Bytes, long Total)> progress, CancellationToken cancel = default)
    {
        Directory.CreateDirectory(Paths.Root);
        var zipPath = Path.Combine(Paths.Root, ".source-download.zip");
        if (File.Exists(Url))
            File.Copy(Url, zipPath, overwrite: true);
        else
        {
            using var http = new HttpClient { Timeout = TimeSpan.FromMinutes(10) };
            http.DefaultRequestHeaders.UserAgent.ParseAdd("FalenaRebornSetup/" + AppInfo.Version);
            using var response = await http.GetAsync(Url, HttpCompletionOption.ResponseHeadersRead, cancel);
            if (!response.IsSuccessStatusCode)
                throw new IOException($"{Url} answered {(int)response.StatusCode} {response.ReasonPhrase}.");
            var total = response.Content.Headers.ContentLength ?? -1;
            await using (var input = await response.Content.ReadAsStreamAsync(cancel))
            await using (var output = File.Create(zipPath))
            {
                var buffer = new byte[1 << 16];
                long done = 0;
                int read;
                while ((read = await input.ReadAsync(buffer, cancel)) > 0)
                {
                    await output.WriteAsync(buffer.AsMemory(0, read), cancel);
                    done += read;
                    progress.Report((done, total));
                }
            }
        }
        await Task.Run(() => Unpack(zipPath), cancel);
        File.Delete(zipPath);
        File.WriteAllText(Marker, Url);
    }

    // GitHub archives put everything under one "<repo>-<ref>/" folder: it is dropped.
    static void Unpack(string zipPath)
    {
        using var zip = ZipFile.OpenRead(zipPath);
        var root = Path.GetFullPath(Paths.Root) + Path.DirectorySeparatorChar;
        foreach (var entry in zip.Entries)
        {
            var slash = entry.FullName.IndexOf('/');
            var relative = slash < 0 ? "" : entry.FullName[(slash + 1)..];
            if (relative.Length == 0)
                continue;
            var target = Path.GetFullPath(Path.Combine(root, relative.Replace('/', Path.DirectorySeparatorChar)));
            if (!target.StartsWith(root, StringComparison.OrdinalIgnoreCase))
                throw new IOException("The archive has a path outside the install folder: " + entry.FullName);
            if (relative.EndsWith('/'))
            {
                Directory.CreateDirectory(target);
                continue;
            }
            Directory.CreateDirectory(Path.GetDirectoryName(target)!);
            entry.ExtractToFile(target, overwrite: true);
            // The scripts' executable bits (setup.sh runs tools/build-linux.sh directly): from the
            // archive's Unix mode, which GitHub's archives carry.
            if (!OperatingSystem.IsWindows() && (entry.ExternalAttributes >> 16 & 0x49) != 0)
                File.SetUnixFileMode(target, File.GetUnixFileMode(target) | UnixFileMode.UserExecute | UnixFileMode.GroupExecute | UnixFileMode.OtherExecute);
        }
        var script = Platform.Current.SetupScriptName;
        if (!File.Exists(Path.Combine(root, script)))
            throw new IOException($"The downloaded archive has no {script}.");
    }
}
