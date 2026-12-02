using System.Text;

namespace FalenaSetup;

/// <summary>Reads a child process's output line by line, whatever its encoding.</summary>
public static class ProcessLines
{
    // On Windows the script's output mixes encodings: winget and Python write UTF-8, Windows
    // PowerShell and MSVC the console's OEM code page (French "Remarque : inclusion..."). The console
    // stays OEM (a UTF-8 console made CMake write a wrong /showIncludes prefix, so Ninja lost header
    // dependencies; DEVLOG "Clean-PC install test"), and each line is decoded as UTF-8 when valid,
    // else with the OEM code page (Latin-1 elsewhere, where the tools write UTF-8).
    static readonly Encoding StrictUtf8 = new UTF8Encoding(false, throwOnInvalidBytes: true);
    static Encoding? fallback;

    static string Decode(byte[] bytes, int count)
    {
        try
        {
            return StrictUtf8.GetString(bytes, 0, count);
        }
        catch (DecoderFallbackException)
        {
            if (fallback == null)
            {
                if (OperatingSystem.IsWindows())
                {
                    Encoding.RegisterProvider(CodePagesEncodingProvider.Instance);
                    fallback = Encoding.GetEncoding(System.Globalization.CultureInfo.CurrentCulture.TextInfo.OEMCodePage);
                }
                else
                    fallback = Encoding.Latin1;
            }
            return fallback.GetString(bytes, 0, count);
        }
    }

    /// <summary>
    /// Calls onLine for each line of the stream. Lines end at \n, \r\n or a lone \r (winget's
    /// progress), like StreamReader.ReadLine.
    /// </summary>
    public static async Task Pump(Stream stream, Action<string?> onLine)
    {
        var buffer = new byte[8192];
        var line = new MemoryStream();
        var afterCr = false;
        int read;
        while ((read = await stream.ReadAsync(buffer)) > 0)
        {
            for (var i = 0; i < read; i++)
            {
                var b = buffer[i];
                if (b == (byte)'\n' && afterCr)
                {
                    afterCr = false;
                    continue;
                }
                afterCr = b == (byte)'\r';
                if (b == (byte)'\n' || b == (byte)'\r')
                {
                    onLine(Decode(line.GetBuffer(), (int)line.Length));
                    line.SetLength(0);
                }
                else
                    line.WriteByte(b);
            }
        }
        if (line.Length > 0)
            onLine(Decode(line.GetBuffer(), (int)line.Length));
    }
}
