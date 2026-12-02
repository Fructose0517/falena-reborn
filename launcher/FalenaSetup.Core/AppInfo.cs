using System.Reflection;

namespace FalenaSetup;

/// <summary>
/// The program's version and source: read from the program that runs (the window's exe, which CI
/// stamps with Version and SourceRef), not from this library.
/// </summary>
public static class AppInfo
{
    public static Assembly Assembly => Assembly.GetEntryAssembly() ?? typeof(AppInfo).Assembly;

    public static Version? Version => Assembly.GetName().Version;

    /// <summary>"0.1.0": the version CI stamps from the release tag.</summary>
    public static string ShortVersion => Version is { } v ? $"{v.Major}.{v.Minor}.{v.Build}" : "?";

    /// <summary>The SourceRef CI stamps (a tag or a commit); null in a local build.</summary>
    public static string? SourceRef => Assembly.GetCustomAttributes<AssemblyMetadataAttribute>()
        .FirstOrDefault(a => a.Key == "SourceRef")?.Value is { } r && !string.IsNullOrWhiteSpace(r) ? r.Trim() : null;
}
