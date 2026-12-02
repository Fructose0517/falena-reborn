using System.IO;
using System.Text.Json;

namespace FalenaSetup;

/// <summary>hd-pack.json: the HD texture pack's version, size, checksum and its author's link.</summary>
public sealed class HdPack
{
    public string Author { get; init; } = "";
    public string Version { get; init; } = "";
    public string File { get; init; } = "";
    public long Size { get; init; }
    public long UnpackedSize { get; init; }
    public string Url { get; init; } = "";
    public string Page { get; init; } = "";

    public static HdPack? Read()
    {
        try
        {
            using var doc = JsonDocument.Parse(System.IO.File.ReadAllText(Path.Combine(Paths.Root, "hd-pack.json")));
            var r = doc.RootElement;
            string S(string name) => r.TryGetProperty(name, out var v) && v.ValueKind == JsonValueKind.String ? v.GetString() ?? "" : "";
            long L(string name) => r.TryGetProperty(name, out var v) && v.ValueKind == JsonValueKind.Number ? v.GetInt64() : 0;
            return new HdPack
            {
                Author = S("author"), Version = S("version"), File = S("file"), Size = L("size"), UnpackedSize = L("unpacked_size"),
                Url = S("url"), Page = S("page"),
            };
        }
        catch (Exception)
        {
            return null;
        }
    }
}
