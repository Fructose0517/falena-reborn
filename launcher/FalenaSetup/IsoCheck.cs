using System.IO;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;

namespace FalenaSetup;

/// <summary>
/// Checks a disc image before anything is installed (Python may not be there yet): an ISO 9660
/// image whose SYSTEM.CNF boots one of the supported releases, and whose boot ELF has that release's
/// SHA-256 (tools/discs.py: the address lists fit only those ELFs).
/// </summary>
public static class IsoCheck
{
    public sealed record Disc(string Boot, string Serial, string Region, string ElfSha256);

    // Same table as tools/discs.py.
    public static readonly Disc[] Discs =
    {
        new("SLUS_212.91", "SLUS-21291", "USA", "2fba51f3b8b2ee28edf31d3275e9ce262117147900f8a916886000444510f495"),
        new("SLES_540.87", "SLES-54087", "Europe", "622504e6f817f187d1a5856fedc577c485c8a1a5b23445150780385939afc766"),
    };
    const int Sector = 2048;

    public sealed record Result(bool Ok, string Headline, string Detail, long Size, Disc? Disc = null);

    public static Result Check(string path)
    {
        try
        {
            if (!File.Exists(path))
                return new(false, "File not found", "Choose the disc image file (.iso).", 0);
            using var stream = File.OpenRead(path);
            var size = stream.Length;
            var pvd = Read(stream, 16, Sector);
            if (pvd[0] != 1 || Encoding.ASCII.GetString(pvd, 1, 5) != "CD001")
                return new(false, "Not a disc image", "This file is not an ISO 9660 disc image. Choose the .iso of your PlayStation 2 disc.", size);
            var root = DirectoryRecord(pvd, 156);
            var cnf = Find(stream, root, "SYSTEM.CNF");
            if (cnf is null)
                return new(false, "Not a PlayStation 2 disc", "SYSTEM.CNF is missing from this disc image.", size);
            var text = Encoding.ASCII.GetString(Read(stream, cnf.Value.Lba, cnf.Value.Size));
            var boot = Regex.Match(text, @"BOOT2\s*=\s*cdrom0:[\\/]+([^;\r\n]+)", RegexOptions.IgnoreCase);
            if (!boot.Success)
                return new(false, "Not a PlayStation 2 game disc", "SYSTEM.CNF has no BOOT2 entry.", size);
            var bootName = boot.Groups[1].Value.Trim();
            var disc = Array.Find(Discs, d => d.Boot.Equals(bootName, StringComparison.OrdinalIgnoreCase));
            if (disc is null)
                return new(false, $"Another game or region ({bootName})",
                    "Falena Reborn needs Suikoden V, North American (SLUS-21291) or European (SLES-54087) release.", size);
            var elf = Find(stream, root, disc.Boot);
            if (elf is null)
                return new(false, "The game program is missing", $"{disc.Boot} was not found on this disc image.", size);
            var hash = Convert.ToHexString(SHA256.HashData(Read(stream, elf.Value.Lba, elf.Value.Size))).ToLowerInvariant();
            if (hash != disc.ElfSha256)
                return new(false, "Unknown version of the game program",
                    $"The disc is {disc.Serial}, but its game program differs from the known release (another revision, or a damaged dump). The recompiler's address lists only fit the known release.", size);
            return new(true, $"Suikoden V — {disc.Region} ({disc.Serial}), known release", "Game program checksum matches.", size, disc);
        }
        catch (Exception e)
        {
            return new(false, "The disc image could not be read", e.Message, 0);
        }
    }

    readonly record struct Entry(long Lba, int Size);

    static Entry DirectoryRecord(byte[] data, int offset) =>
        new(BitConverter.ToUInt32(data, offset + 2), (int)BitConverter.ToUInt32(data, offset + 10));

    // A file in the root directory (the game's SYSTEM.CNF and boot ELF live there).
    static Entry? Find(Stream stream, Entry dir, string name)
    {
        var data = Read(stream, dir.Lba, dir.Size);
        for (var at = 0; at < data.Length;)
        {
            int length = data[at];
            if (length == 0)
            {
                at = (at / Sector + 1) * Sector; // records do not cross sectors
                continue;
            }
            int nameLength = data[at + 32];
            var id = Encoding.ASCII.GetString(data, at + 33, nameLength);
            var semicolon = id.IndexOf(';');
            if (semicolon >= 0)
                id = id[..semicolon];
            if (id.Equals(name, StringComparison.OrdinalIgnoreCase))
                return DirectoryRecord(data, at);
            at += length;
        }
        return null;
    }

    static byte[] Read(Stream stream, long lba, int size)
    {
        var buffer = new byte[size];
        stream.Position = lba * Sector;
        var done = 0;
        while (done < size)
        {
            var n = stream.Read(buffer, done, size - done);
            if (n <= 0)
                throw new EndOfStreamException("The disc image ends early (incomplete file?).");
            done += n;
        }
        return buffer;
    }
}
