using System.Windows;

namespace FalenaSetup;

public partial class App : Application
{
    // "FalenaRebornSetup --collect-logs": the zip of "Collect logs" without the window (support).
    // "--prepare" / "--play": the windowless modes RecompLauncher runs (Cli.cs).
    async void App_Startup(object sender, StartupEventArgs e)
    {
        Cli.UseLauncherData();
        Paths.MigrateOldData();
        if (e.Args.Contains("--prepare") || e.Args.Contains("--play"))
        {
            int code;
            try
            {
                code = e.Args.Contains("--prepare") ? await Cli.Prepare(e.Args) : await Cli.Play(e.Args);
            }
            catch (Exception ex)
            {
                Console.Out.WriteLine("Falena Reborn Setup stopped: " + ex.Message);
                code = 1;
            }
            Shutdown(code);
            return;
        }
        if (e.Args.Contains("--collect-logs"))
        {
            try
            {
                var zip = LogCollector.Collect();
                if (Environment.GetEnvironmentVariable("FALENA_SETUP_LOGS_TO") is not { Length: > 0 })
                    MessageBox.Show($"Saved {zip}", "Falena Reborn Setup");
                Shutdown(0);
            }
            catch (Exception ex)
            {
                MessageBox.Show("The logs could not be collected: " + ex.Message, "Falena Reborn Setup");
                Shutdown(1);
            }
            return;
        }
        // "--check-gpu": the graphics check of the Options page; the result goes to
        // FALENA_SETUP_LOGS_TO\gpu-check.txt (tests) or a message box.
        if (e.Args.Contains("--check-gpu"))
        {
            var result = VulkanCheck.Check();
            if (Environment.GetEnvironmentVariable("FALENA_SETUP_GPU_JSON") is { Length: > 0 } json)
            {
                VulkanCheck.WriteJson(result, json); // (the setup window's own check, CheckIsolated)
                Shutdown(0);
                return;
            }
            var text = VulkanCheck.Describe(result) + Environment.NewLine + string.Join(Environment.NewLine,
                result.Gpus.Select(g => $"{g.Name} | {g.Api} | {(g.Discrete ? "discrete" : "integrated")} | {(g.Ok ? "ok" : "missing: " + string.Join(", ", g.Missing))} | {g.Details}"));
            if (Environment.GetEnvironmentVariable("FALENA_SETUP_LOGS_TO") is { Length: > 0 } dir)
                System.IO.File.WriteAllText(System.IO.Path.Combine(dir, "gpu-check.txt"), text);
            else
                MessageBox.Show(text, "Falena Reborn Setup");
            Shutdown(result.Best != null ? 0 : 3);
            return;
        }
        new MainWindow().Show();
    }
}
