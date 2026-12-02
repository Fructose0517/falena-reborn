namespace FalenaSetup;

/// <summary>Free space where the game is built.</summary>
public static class Disk
{
    /// <summary>
    /// The drive or mount that holds path (or its nearest existing parent): its name ("C:",
    /// "/home") and free bytes, or null bytes when it cannot be read.
    /// </summary>
    public static (string Name, long? Free) FreeFor(string path)
    {
        try
        {
            var full = Path.GetFullPath(path);
            // The mount with the longest root that contains the path (on Linux "/" holds everything).
            var sep = Path.DirectorySeparatorChar;
            var comparison = OperatingSystem.IsWindows() ? StringComparison.OrdinalIgnoreCase : StringComparison.Ordinal;
            var drive = DriveInfo.GetDrives()
                .Where(d => (full.TrimEnd(sep) + sep).StartsWith(d.RootDirectory.FullName.TrimEnd(sep) + sep, comparison))
                .OrderByDescending(d => d.RootDirectory.FullName.Length)
                .FirstOrDefault();
            if (drive == null)
                return ("?", null);
            var name = OperatingSystem.IsWindows() ? drive.Name.TrimEnd('\\') : drive.RootDirectory.FullName;
            return (name, drive.IsReady ? drive.AvailableFreeSpace : null);
        }
        catch (Exception)
        {
            return ("?", null);
        }
    }
}
