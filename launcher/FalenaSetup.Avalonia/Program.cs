using Avalonia;

namespace FalenaSetup;

static class Program
{
    // Without arguments: the setup window. The windowless modes are the WPF exe's (App.xaml.cs):
    //   --prepare / --play: what RecompLauncher runs (Cli.cs);
    //   --collect-logs: the logs zip without the window (support);
    //   --check-gpu: the graphics check, in a child process of the window (VulkanCheck.CheckIsolated)
    //     or printed. Without a window their results go to stdout, not to a message box.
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
                Console.Out.WriteLine($"Saved {LogCollector.Collect()}");
                return 0;
            }
            catch (Exception ex)
            {
                Console.Out.WriteLine("The logs could not be collected: " + ex.Message);
                return 1;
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
            else
                Console.Out.WriteLine(text);
            return result.Best != null ? 0 : 3;
        }
        return BuildAvaloniaApp().StartWithClassicDesktopLifetime(args);
    }

    // (also the XAML previewer's entry)
    public static AppBuilder BuildAvaloniaApp() => AppBuilder.Configure<App>().UsePlatformDetect().WithInterFont().LogToTrace();
}
