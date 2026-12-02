using Avalonia;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Markup.Xaml;

namespace FalenaSetup;

public partial class App : Application
{
    /// <summary>A windowless mode's result (Program.Message): shown alone instead of the setup window.</summary>
    public static string? Message;

    public override void Initialize() => AvaloniaXamlLoader.Load(this);

    public override void OnFrameworkInitializationCompleted()
    {
        if (ApplicationLifetime is IClassicDesktopStyleApplicationLifetime desktop)
            desktop.MainWindow = Message != null ? Dialog.Window(Message) : new MainWindow();
        base.OnFrameworkInitializationCompleted();
    }
}
