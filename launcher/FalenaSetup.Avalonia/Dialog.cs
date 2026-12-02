using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;

namespace FalenaSetup;

/// <summary>The message boxes the WPF window had (Avalonia has none): a message, or a yes/no question.</summary>
static class Dialog
{
    public static Task Show(Window owner, string text) => Open(owner, text, ask: false);

    public static Task<bool> Ask(Window owner, string text) => Open(owner, text, ask: true);

    /// <summary>A message window of its own (no owner): closed by OK.</summary>
    public static Window Window(string text)
    {
        var window = Make(text, ask: false, _ => { });
        window.WindowStartupLocation = WindowStartupLocation.CenterScreen;
        window.ShowInTaskbar = true;
        return window;
    }

    static async Task<bool> Open(Window owner, string text, bool ask)
    {
        var answer = false;
        var dialog = Make(text, ask, result => answer = result);
        await dialog.ShowDialog(owner);
        return answer;
    }

    static Window Make(string text, bool ask, Action<bool> answered)
    {
        var dialog = new Window
        {
            Title = "Falena Reborn Setup", Width = 420, SizeToContent = SizeToContent.Height, CanResize = false,
            WindowStartupLocation = WindowStartupLocation.CenterOwner, ShowInTaskbar = false,
            Background = (IBrush)Application.Current!.Resources["Ground"]!,
        };
        var buttons = new StackPanel { Orientation = Orientation.Horizontal, HorizontalAlignment = HorizontalAlignment.Right, Spacing = 12, Margin = new Thickness(0, 20, 0, 0) };
        Button Make(string label, string theme, bool result)
        {
            var button = new Button { Content = label, Theme = (Avalonia.Styling.ControlTheme)Application.Current!.Resources[theme]! };
            button.Click += (_, _) => { answered(result); dialog.Close(); };
            return button;
        }
        if (ask)
        {
            buttons.Children.Add(Make("No", "Secondary", false));
            buttons.Children.Add(Make("Yes", "Primary", true));
        }
        else
            buttons.Children.Add(Make("OK", "Primary", true));
        dialog.Content = new StackPanel
        {
            Margin = new Thickness(24, 22),
            Children = { new SelectableTextBlock { Text = text, TextWrapping = TextWrapping.Wrap }, buttons },
        };
        return dialog;
    }
}
