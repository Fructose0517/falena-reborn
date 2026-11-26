using System.Windows;

namespace FalenaSetup;

public partial class App : Application
{
    // "FalenaRebornSetup --collect-logs": the zip of "Collect logs" without the window (support).
    void App_Startup(object sender, StartupEventArgs e)
    {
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
        new MainWindow().Show();
    }
}
