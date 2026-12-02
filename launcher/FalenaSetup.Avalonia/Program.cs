using Avalonia;

namespace FalenaSetup;

static class Program
{
    // Without arguments: the setup window. The windowless modes (as the WPF exe had them before 2026-12-02):
    //   --prepare / --play: what RecompLauncher runs (Cli.cs);
    //   --collect-logs: the logs zip without the window (support);
    //   --check-gpu: the graphics check, in a child process of the window (VulkanCheck.CheckIsolated)
    //     or shown. Their results also go to stdout; with FALENA_SETUP_LOGS_TO (tests) no window opens.
    [STAThread]
    public static int Main(string[] args)
    {
        Cli.UseLauncherData();
        Paths.MigrateOldData();
        if (args.Contains("--prepare") || args.Contains("--play"))
        {
            try
            {
                return (args.Contains("--prepare") ? Cli.Prepare(args) : Cli.Play(args)).GetAwaiter().GetResult();
            }
            catch (Exception ex)
            {
                Console.Out.WriteLine("Falena Reborn Setup stopped: " + ex.Message);
                return 1;
            }
        }
        if (args.Contains("--collect-logs"))
        {
            try
            {
                return Message($"Saved {LogCollector.Collect()}", 0, args);
            }
            catch (Exception ex)
            {
                return Message("The logs could not be collected: " + ex.Message, 1, args);
            }
        }
        if (args.Contains("--check-gpu"))
        {
            var result = VulkanCheck.Check();
            if (Environment.GetEnvironmentVariable("FALENA_SETUP_GPU_JSON") is { Length: > 0 } json)
            {
                VulkanCheck.WriteJson(result, json);
                return 0;
            }
            var text = VulkanCheck.Describe(result) + Environment.NewLine + string.Join(Environment.NewLine,
                result.Gpus.Select(g => $"{g.Name} | {g.Api} | {(g.Discrete ? "discrete" : "integrated")} | {(g.Ok ? "ok" : "missing: " + string.Join(", ", g.Missing))} | {g.Details}"));
            if (Environment.GetEnvironmentVariable("FALENA_SETUP_LOGS_TO") is { Length: > 0 } dir)
                File.WriteAllText(Path.Combine(dir, "gpu-check.txt"), text);
            return Message(text, result.Best != null ? 0 : 3, args);
        }
        return BuildAvaloniaApp().StartWithClassicDesktopLifetime(args);
    }

    // The result of a windowless mode: printed, and shown in a message window as the WPF exe did
    // (started from Explorer, nobody sees the output), except in tests (FALENA_SETUP_LOGS_TO).
    static int Message(string text, int code, string[] args)
    {
        Console.Out.WriteLine(text);
        if (Environment.GetEnvironmentVariable("FALENA_SETUP_LOGS_TO") is { Length: > 0 })
            return code;
        App.Message = text;
        BuildAvaloniaApp().StartWithClassicDesktopLifetime(args);
        return code;
    }

    // (also the XAML previewer's entry)
    public static AppBuilder BuildAvaloniaApp() => AppBuilder.Configure<App>().UsePlatformDetect().WithInterFont().LogToTrace();
}
