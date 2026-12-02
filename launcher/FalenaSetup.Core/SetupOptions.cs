namespace FalenaSetup;

/// <summary>
/// What a run of the build script is asked to do. Platform.SetupArguments turns it into
/// setup.ps1's parameters (-Iso ...) or setup.sh's options (--iso ...).
/// </summary>
public sealed record SetupOptions
{
    public string? Iso { get; init; }
    public int? Jobs { get; init; }
    public string? ImportCard { get; init; }
    /// <summary>Install missing build tools (Windows: winget and portable copies). setup.sh installs nothing.</summary>
    public bool InstallPrerequisites { get; init; }
    /// <summary>An archive, a URL, or "default" (hd-pack.json's link).</summary>
    public string? HdPack { get; init; }
    public string? JapaneseIso { get; init; }
    /// <summary>Only check the build tools: exit 0 when all are there, 2 when some are missing.</summary>
    public bool CheckOnly { get; init; }
}
