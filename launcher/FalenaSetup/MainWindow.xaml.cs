using System.Diagnostics;
using System.IO;
using System.Text.RegularExpressions;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Shapes;
using Microsoft.Win32;

namespace FalenaSetup;

public partial class MainWindow : Window
{
    static readonly string[] StepNames = { "Your disc", "Build tools", "Options", "Build", "Play" };
    Grid[] pages = Array.Empty<Grid>();
    int page;
    string isoPath = "";
    IsoCheck.Disc? checkedDisc; // the disc the last check accepted
    bool needsInstall;
    Process? setup;
    bool stopping;

    // Build progress: setup.ps1's steps (@@STEP ids) with their weight in seconds, measured on a
    // fresh setup (DEVLOG "Setup for players"); the long compiles report "[n/total]" lines.
    sealed class Phase
    {
        public string Label = "";
        public string[] Ids = Array.Empty<string>();
        public double Seconds;
        public TextBlock? Time;
        public Border? Icon;
        public TextBlock? Text;
        public DateTime? Started;
        public bool Done;
    }
    List<Phase> phases = new();
    Phase? current;
    double currentFraction;
    DateTime buildStarted;
    readonly System.Windows.Threading.DispatcherTimer clock = new() { Interval = TimeSpan.FromSeconds(1) };

    public MainWindow()
    {
        InitializeComponent();
        jpNoteText = JpNote.Text;
        pages = new[] { PageDisc, PageTools, PageOptions, PageBuild, PageReady };
        clock.Tick += (_, _) => UpdateBuildTimes();
        isoPath = Paths.SavedIso() ?? "";
        // Start on the player's current preset; with their own mix, no card is selected and the
        // build leaves the picture settings as they are unless a card is chosen.
        var current = SettingsIni.Current();
        PresetOriginal.IsChecked = current == SettingsIni.Preset.Original;
        PresetEnhanced.IsChecked = current == SettingsIni.Preset.Enhanced;
        PresetSmooth.IsChecked = current == SettingsIni.Preset.Smooth;
        UpdatePresetCards();
        ShowPage(Paths.GameBuilt && File.Exists(isoPath) && auto == null ? 4 : 0);
        IsoBox.Text = auto ?? isoPath;
        if (shotDir != null)
            new System.Windows.Threading.DispatcherTimer(TimeSpan.FromSeconds(60), System.Windows.Threading.DispatcherPriority.Background,
                (_, _) => { if (page == 3) Shot($"4-build-{(int)(DateTime.Now - buildStarted).TotalMinutes:00}min"); }, Dispatcher).Start();
    }

    // Test switches (DEVLOG "Setup window"): FALENA_SETUP_SHOT=<dir> saves a PNG of the window at
    // each page and every minute of the build; FALENA_SETUP_AUTO=<iso> goes through the pages by
    // itself (disc, tools, options with their defaults, build); FALENA_SETUP_AUTO_EXIT=1 closes it
    // on the Ready page, =tools after the tools check, =options on the Options page. FALENA_SETUP_INSTALL_DIR and
    // FALENA_SETUP_SOURCE_URL (a .zip path) test the released exe's download (SourceDownload).
    // FALENA_SETUP_AUTO_VOICES=<Japanese iso> builds the Japanese voices from the Ready page.
    // FALENA_SETUP_AUTO_INSTALL=1 lets auto mode install missing build tools (winget).
    readonly string? shotDir = Environment.GetEnvironmentVariable("FALENA_SETUP_SHOT") is { Length: > 0 } d ? d : null;
    readonly string? auto = Environment.GetEnvironmentVariable("FALENA_SETUP_AUTO") is { Length: > 0 } a ? a : null;

    void Shot(string name)
    {
        if (shotDir == null)
            return;
        if (!IsLoaded)
        {
            // (before the window is shown it has no size: capture after its first render)
            EventHandler? once = null;
            once = (_, _) => { ContentRendered -= once; Shot(name); };
            ContentRendered += once;
            return;
        }
        // Rendered now (layout updated first): auto mode moves to the next page right after.
        {
            var root = (FrameworkElement)Content;
            root.UpdateLayout();
            var bitmap = new System.Windows.Media.Imaging.RenderTargetBitmap((int)root.ActualWidth, (int)root.ActualHeight, 96, 96, PixelFormats.Pbgra32);
            bitmap.Render(root);
            var encoder = new System.Windows.Media.Imaging.PngBitmapEncoder();
            encoder.Frames.Add(System.Windows.Media.Imaging.BitmapFrame.Create(bitmap));
            Directory.CreateDirectory(shotDir);
            using var file = File.Create(System.IO.Path.Combine(shotDir, name + ".png"));
            encoder.Save(file);
        }
    }

    // --- Pages and the sidebar -------------------------------------------------------------------

    void ShowPage(int index)
    {
        page = index;
        for (var i = 0; i < pages.Length; ++i)
            pages[i].Visibility = i == index ? Visibility.Visible : Visibility.Collapsed;
        StepList.Children.Clear();
        for (var i = 0; i < StepNames.Length; ++i)
            StepList.Children.Add(SideStep(i, index));
        SideNote.Text = index == 4 ? $"Version {AppVersion} · built on this PC" : "Everything made from your disc stays on this PC.";
        if (index == 1)
            _ = CheckTools();
        if (index == 2)
        {
            ShowHdPack();
            ShowJpVoices();
            if (CardBox.Text.Length == 0)
            {
                // PCSX2's default card; ticked only when it is there.
                var pcsx2 = System.IO.Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments), @"PCSX2\memcards\Mcd001.ps2");
                CardBox.Text = pcsx2;
                ImportSaves.IsChecked = File.Exists(pcsx2);
            }
            _ = OptionsShown();
        }
        if (index == 4)
        {
            ReadyIso.Text = isoPath;
            ReadyHd.Text = HdText();
            ShowVoices();
            Shot("5-ready");
            // Test switch: FALENA_SETUP_AUTO_VOICES=<Japanese iso> builds the voices from this page,
            // saves 6-voices.png and closes.
            if (Environment.GetEnvironmentVariable("FALENA_SETUP_AUTO_VOICES") is { Length: > 0 } jpIso)
                Dispatcher.BeginInvoke(System.Windows.Threading.DispatcherPriority.ContextIdle, async () =>
                {
                    await BuildVoices(jpIso);
                    Shot("6-voices");
                    await Task.Delay(500);
                    Close();
                });
            if (auto != null && Environment.GetEnvironmentVariable("FALENA_SETUP_AUTO_EXIT") == "1")
                Dispatcher.BeginInvoke(System.Windows.Threading.DispatcherPriority.ContextIdle, Close);
        }
    }

    // The version CI stamps from the release tag (FalenaSetup.csproj <Version>), e.g. "0.1.0".
    static string AppVersion => typeof(MainWindow).Assembly.GetName().Version is { } v ? $"{v.Major}.{v.Minor}.{v.Build}" : "?";

    UIElement SideStep(int i, int active)
    {
        var row = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 0, 0, 6) };
        var box = new Border { Padding = new Thickness(12, 10, 12, 10), CornerRadius = new CornerRadius(6), Child = row };
        UIElement badge;
        if (i < active)
            badge = Tick(22, (Brush)FindResource("Good"));
        else
        {
            var circle = new Border
            {
                Width = 22, Height = 22, CornerRadius = new CornerRadius(11),
                Background = i == active ? (Brush)FindResource("Gold") : Brushes.Transparent,
                BorderBrush = i == active ? Brushes.Transparent : (Brush)FindResource("Field"),
                BorderThickness = new Thickness(1),
                Child = new TextBlock
                {
                    Text = (i + 1).ToString(), FontSize = 12, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center,
                    Foreground = i == active ? (Brush)FindResource("Ground") : (Brush)FindResource("Faint"),
                },
            };
            badge = circle;
        }
        row.Children.Add(badge);
        row.Children.Add(new TextBlock
        {
            Text = StepNames[i], Margin = new Thickness(10, 0, 0, 0), VerticalAlignment = VerticalAlignment.Center,
            FontWeight = i == active ? FontWeights.SemiBold : FontWeights.Normal,
            Foreground = i == active ? (Brush)FindResource("Bright") : i < active ? (Brush)FindResource("Muted") : (Brush)FindResource("Faint"),
        });
        if (i == active)
            box.Background = new SolidColorBrush(Color.FromRgb(0x1C, 0x25, 0x2D));
        box.Margin = new Thickness(0, 0, 0, 2);
        row.Margin = new Thickness(0);
        return box;
    }

    static UIElement Tick(double size, Brush brush) => new System.Windows.Shapes.Path
    {
        Data = Geometry.Parse("M5,12.5 L9.5,17 L19,7.5"), Stroke = brush, StrokeThickness = 2.4,
        StrokeStartLineCap = PenLineCap.Round, StrokeEndLineCap = PenLineCap.Round, StrokeLineJoin = PenLineJoin.Round,
        Width = size, Height = size, Stretch = Stretch.None, VerticalAlignment = VerticalAlignment.Center,
        RenderTransform = new ScaleTransform(size / 24, size / 24),
    };

    void Back_Click(object sender, RoutedEventArgs e) => ShowPage(Math.Max(0, page - 1));

    // --- 1. Disc ---------------------------------------------------------------------------------

    void Browse_Click(object sender, RoutedEventArgs e)
    {
        var dialog = new OpenFileDialog { Filter = "Disc image (*.iso)|*.iso|All files|*.*", Title = "Your Suikoden V disc image" };
        if (dialog.ShowDialog(this) == true)
            IsoBox.Text = dialog.FileName;
    }

    int checkSerial;
    async void IsoBox_TextChanged(object sender, TextChangedEventArgs e)
    {
        var path = IsoBox.Text.Trim().Trim('"');
        var serial = ++checkSerial;
        DiscContinue.IsEnabled = false;
        if (path.Length == 0)
        {
            DiscPanel.Visibility = Visibility.Collapsed;
            return;
        }
        ShowDisc(null, "Checking…", "");
        var result = await Task.Run(() => IsoCheck.Check(path));
        if (serial != checkSerial)
            return; // (the path changed meanwhile)
        ShowDisc(result.Ok, result.Headline, result.Ok ? $"{result.Size / 1e9:0.0} GB · {result.Detail}" : result.Detail);
        if (result.Ok)
        {
            isoPath = path;
            checkedDisc = result.Disc;
            if (page == 4)
            {
                ReadyHd.Text = HdText();
                ShowVoices();
            }
        }
        DiscContinue.IsEnabled = result.Ok;
        Shot(result.Ok ? "1-disc" : "1-disc-refused");
        if (auto != null && result.Ok)
            ShowPage(1);
    }

    void ShowDisc(bool? ok, string headline, string detail)
    {
        DiscPanel.Visibility = Visibility.Visible;
        DiscPanel.Background = new SolidColorBrush(ok == true ? Color.FromRgb(0x12, 0x20, 0x1A) : ok == false ? Color.FromRgb(0x24, 0x15, 0x13) : Color.FromRgb(0x16, 0x1D, 0x24));
        DiscPanel.BorderBrush = new SolidColorBrush(ok == true ? Color.FromRgb(0x2E, 0x4A, 0x3A) : ok == false ? Color.FromRgb(0x5A, 0x30, 0x2A) : Color.FromRgb(0x25, 0x30, 0x39));
        DiscHeadline.Text = headline;
        DiscHeadline.Foreground = new SolidColorBrush(ok == true ? Color.FromRgb(0xCD, 0xEB, 0xD8) : ok == false ? Color.FromRgb(0xF2, 0xC4, 0xBC) : Color.FromRgb(0xE8, 0xE4, 0xD8));
        DiscDetail.Text = detail;
        DiscDetail.Foreground = new SolidColorBrush(ok == true ? Color.FromRgb(0xA9, 0xC2, 0xB3) : ok == false ? Color.FromRgb(0xD9, 0xA9, 0xA1) : Color.FromRgb(0x9A, 0xA5, 0xAE));
    }

    void DiscContinue_Click(object sender, RoutedEventArgs e) => ShowPage(1);

    // --- 2. Build tools ----------------------------------------------------------------------------

    static readonly (string Name, string Detail)[] Tools =
    {
        // (winget: listed only when missing; setup.ps1 installs it first, DEVLOG "Clean-PC install test")
        ("Windows Package Manager", "winget: installs Visual Studio"),
        ("Git", ""), ("Python", "portable copy in the game's folder"), ("Visual Studio", "Build Tools: C++ compiler, CMake tools, Windows SDK"),
    };

    const string WingetName = "Windows Package Manager";
    List<string> missingTools = new();

    // Rough install times in seconds (Windows Sandbox, 2026-11-28: winget 0:11, Git 0:19; Python is
    // a portable copy like Git since 2026-11-30; Visual Studio Build Tools is the long one). Used for the estimate and
    // the bar while the tools install (DEVLOG "Clean-PC install test").
    static double InstallSeconds(string tool) =>
        tool.StartsWith(WingetName, StringComparison.OrdinalIgnoreCase) ? 30
        : tool.StartsWith("Git", StringComparison.OrdinalIgnoreCase) ? 60
        : tool.StartsWith("Python", StringComparison.OrdinalIgnoreCase) ? 60
        : tool.StartsWith("Visual Studio", StringComparison.OrdinalIgnoreCase) ? 1800 : 120;

    void CheckTools_Click(object sender, RoutedEventArgs e) => _ = CheckTools();

    async Task CheckTools()
    {
        ToolsContinue.IsEnabled = false;
        _ = ToolsNoteText; // (keep the XAML note before an error can replace it)
        if (!await EnsureSource())
            return;
        ToolRows.Children.Clear();
        ToolRows.Children.Add(ToolRow("Tool", "Status", "Download", header: true, missing: null));
        foreach (var tool in Tools.Where(t => t.Name != WingetName))
            ToolRows.Children.Add(ToolRow(tool.Name, "Checking…", "", false, null, tool.Detail));
        var missing = new Dictionary<string, string>();
        // Every line of the check also goes to logs\tools-check-<date>.log ("Collect logs"): a check
        // that stopped with an error used to leave nothing to report (GitHub issue #6).
        Directory.CreateDirectory(LogCollector.LogsFolder);
        var output = new List<string>();
        string? failure = null;
        int code;
        using (var logFile = new StreamWriter(System.IO.Path.Combine(LogCollector.LogsFolder, $"tools-check-{DateTime.Now:yyyy-MM-dd_HH-mm-ss}.log")))
        {
            logFile.WriteLine("Falena Reborn Setup: -CheckOnly");
            (code, _) = await RunScript(new[] { "-CheckOnly" }, line =>
            {
                logFile.WriteLine(line);
                if (line.StartsWith("@@MISSING ", StringComparison.Ordinal))
                {
                    var parts = line[10..].Split('|');
                    missing[parts[0]] = parts.Length > 1 ? parts[1] : "";
                }
                else if (line.StartsWith("@@FAIL ", StringComparison.Ordinal))
                    failure ??= line[7..].Trim();
                else if (!line.StartsWith("@@", StringComparison.Ordinal) && !Regex.IsMatch(line, @"^\[\d+:\d+\] ") && line.Trim().Length > 0)
                    output.Add(line.Trim());
            });
            logFile.WriteLine($"exit code {code}");
        }
        // 0: all there, 2: some missing (installed during the build); anything else: the check
        // itself failed, and what it printed says nothing about the tools.
        var checkFailed = code != 0 && code != 2;
        ToolRows.Children.Clear();
        ToolRows.Children.Add(ToolRow("Tool", "Status", "Download", header: true, missing: null));
        double totalMb = 0;
        foreach (var tool in Tools)
        {
            var hit = missing.FirstOrDefault(m => m.Key.StartsWith(tool.Name, StringComparison.OrdinalIgnoreCase));
            var isMissing = hit.Key != null;
            if (!isMissing && tool.Name == WingetName)
                continue;
            if (checkFailed && !isMissing)
            {
                ToolRows.Children.Add(ToolRow(tool.Name, "Not checked", "—", false, true, tool.Detail));
                continue;
            }
            ToolRows.Children.Add(ToolRow(isMissing ? hit.Key! : tool.Name, isMissing ? "Missing" : "Installed", isMissing ? hit.Value : "—", false, isMissing, tool.Detail));
            if (isMissing)
                totalMb += SizeMb(hit.Value);
        }
        needsInstall = missing.Count > 0;
        missingTools = missing.Keys.ToList();
        DownloadTotal.Text = checkFailed ? "?" : needsInstall ? (totalMb >= 1000 ? $"about {totalMb / 1000:0.0} GB" : $"about {totalMb:0} MB") : "nothing";
        var drive = new DriveInfo(System.IO.Path.GetPathRoot(Paths.Root) ?? "C:\\");
        FreeLabel.Text = $"Free on {drive.Name.TrimEnd('\\')}";
        FreeSpace.Text = drive.IsReady ? $"{drive.AvailableFreeSpace / 1e9:0} GB" : "?";
        ToolsContinue.Content = needsInstall ? "Install and continue" : "Continue";
        if (checkFailed)
        {
            ToolsNote.Text = $"The check of the build tools stopped with an error (exit code {code}), so setup cannot go on: "
                + (failure ?? output.FirstOrDefault() ?? "no message.")
                + " Click \u201cCheck again\u201d, and if it stays, \u201cReport a problem\u201d: its zip has the whole message.";
            ToolsNote.Foreground = new SolidColorBrush(Color.FromRgb(0xF0, 0xC9, 0x87));
        }
        else
        {
            ToolsNote.Text = ToolsNoteText;
            ToolsNote.Foreground = (Brush)FindResource("Faint");
        }
        ToolsNote.Visibility = needsInstall || checkFailed ? Visibility.Visible : Visibility.Collapsed;
        ToolsReport.Visibility = checkFailed ? Visibility.Visible : Visibility.Collapsed;
        ToolsContinue.IsEnabled = !checkFailed;
        Shot("2-tools");
        if (auto != null && Environment.GetEnvironmentVariable("FALENA_SETUP_AUTO_EXIT") == "tools")
            Dispatcher.BeginInvoke(System.Windows.Threading.DispatcherPriority.ContextIdle, Close);
        else if (auto != null && ToolsContinue.IsEnabled && (!needsInstall || Environment.GetEnvironmentVariable("FALENA_SETUP_AUTO_INSTALL") == "1"))
            ShowPage(2); // (FALENA_SETUP_AUTO_INSTALL=1: also "Install and continue", clean-PC tests)
    }

    // The released exe downloads the project's build scripts first (SourceDownload; DEVLOG "Setup window").
    async Task<bool> EnsureSource()
    {
        if (SourceDownload.UpToDate())
            return true;
        const string detail = "Build scripts and address lists, from GitHub (no game data)";
        ToolRows.Children.Clear();
        ToolRows.Children.Add(ToolRow("Tool", "Status", "Download", header: true, missing: null));
        var row = new ContentControl { Content = ToolRow("Falena Reborn files", "Downloading…", "", false, null, detail) };
        ToolRows.Children.Add(row);
        var progress = new Progress<(long Bytes, long Total)>(p => row.Content = ToolRow("Falena Reborn files",
            p.Total > 0 ? $"Downloading… {100 * p.Bytes / p.Total}%" : $"Downloading… {p.Bytes / 1e6:0.0} MB", "", false, null, detail));
        try
        {
            await SourceDownload.Fetch(progress);
            return true;
        }
        catch (Exception ex)
        {
            row.Content = ToolRow("Falena Reborn files", "Download failed", "", false, true, detail);
            ToolRows.Children.Add(new TextBlock
            {
                Text = ex.Message + " Check the internet connection, then Check again.", TextWrapping = TextWrapping.Wrap,
                Margin = new Thickness(18, 0, 18, 14), FontSize = 13, Foreground = (Brush)FindResource("Muted"),
            });
            Shot("2-tools-download-failed");
            return false;
        }
    }

    static double SizeMb(string text)
    {
        var m = Regex.Match(text, @"([\d.]+)\s*(MB|GB)", RegexOptions.IgnoreCase);
        if (!m.Success)
            return 0;
        var v = double.Parse(m.Groups[1].Value, System.Globalization.CultureInfo.InvariantCulture);
        return m.Groups[2].Value.Equals("GB", StringComparison.OrdinalIgnoreCase) ? v * 1000 : v;
    }

    // The tools page's note when nothing went wrong (the XAML text; an error replaces it).
    string? toolsNoteText;
    string ToolsNoteText => toolsNoteText ??= ToolsNote.Text;

    UIElement ToolRow(string name, string status, string size, bool header, bool? missing, string detail = "")
    {
        var grid = new Grid { Margin = new Thickness(18, header ? 12 : 14, 18, header ? 12 : 14) };
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1.6, GridUnitType.Star) });
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        var nameBlock = new StackPanel();
        nameBlock.Children.Add(new TextBlock { Text = name, FontSize = header ? 12 : 14, FontWeight = header ? FontWeights.SemiBold : FontWeights.Normal, Foreground = header ? (Brush)FindResource("Faint") : (Brush)FindResource("Text") });
        if (detail.Length > 0)
            nameBlock.Children.Add(new TextBlock { Text = detail, FontSize = 12, Foreground = (Brush)FindResource("Faint") });
        grid.Children.Add(nameBlock);
        var statusBlock = new TextBlock
        {
            Text = status, FontSize = header ? 12 : 14, FontWeight = header ? FontWeights.SemiBold : FontWeights.Normal,
            Foreground = header ? (Brush)FindResource("Faint") : missing == true ? new SolidColorBrush(Color.FromRgb(0xF0, 0xC9, 0x87)) : missing == false ? new SolidColorBrush(Color.FromRgb(0x8F, 0xD4, 0xAE)) : (Brush)FindResource("Muted"),
        };
        Grid.SetColumn(statusBlock, 1);
        grid.Children.Add(statusBlock);
        var sizeBlock = new TextBlock { Text = size, FontSize = header ? 12 : 14, FontWeight = header ? FontWeights.SemiBold : FontWeights.Normal, Foreground = header ? (Brush)FindResource("Faint") : (Brush)FindResource("Muted") };
        Grid.SetColumn(sizeBlock, 2);
        grid.Children.Add(sizeBlock);
        return new Border
        {
            Child = grid, Background = header ? (Brush)FindResource("Panel") : Brushes.Transparent,
            BorderBrush = (Brush)FindResource("Line"), BorderThickness = new Thickness(0, header ? 0 : 1, 0, 0),
        };
    }

    void ToolsContinue_Click(object sender, RoutedEventArgs e) => ShowPage(2);

    // --- 3. Options --------------------------------------------------------------------------------

    void Preset_Checked(object sender, RoutedEventArgs e) => UpdatePresetCards();

    void UpdatePresetCards()
    {
        // (Checked fires while the window loads, before every card exists)
        if (PresetOriginalCard == null || PresetEnhancedCard == null || PresetSmoothCard == null ||
            PresetOriginal == null || PresetEnhanced == null || PresetSmooth == null)
            return;
        foreach (var (card, radio) in new[] { (PresetOriginalCard, PresetOriginal), (PresetEnhancedCard, PresetEnhanced), (PresetSmoothCard, PresetSmooth) })
        {
            var on = radio.IsChecked == true;
            card.BorderBrush = on ? (Brush)FindResource("Gold") : (Brush)FindResource("Field");
            card.Background = new SolidColorBrush(on ? Color.FromRgb(0x1F, 0x1A, 0x10) : Color.FromRgb(0x16, 0x1D, 0x24));
        }
    }

    // (the screenshot and auto mode wait for the graphics check's answer)
    async Task OptionsShown()
    {
        await ShowGpu();
        Shot("3-options");
        if (auto != null && Environment.GetEnvironmentVariable("FALENA_SETUP_AUTO_EXIT") == "options")
            _ = Dispatcher.BeginInvoke(System.Windows.Threading.DispatcherPriority.ContextIdle, Close);
        else if (auto != null)
            _ = Dispatcher.BeginInvoke(System.Windows.Threading.DispatcherPriority.ContextIdle, () => Build_Click(this, new RoutedEventArgs()));
    }

    // The graphics check (VulkanCheck, in a child process): green when paraLLEl-GS can run, amber
    // otherwise (the game then uses its CPU renderer). Checked once; it takes about a second.
    VulkanCheck.Result? gpu;
    bool gpuChecked;
    async Task ShowGpu()
    {
        if (!gpuChecked)
        {
            gpuChecked = true;
            GpuText.Text = "Checking the graphics card…";
            gpu = await VulkanCheck.CheckIsolated();
        }
        GpuText.Text = gpu != null ? VulkanCheck.Describe(gpu)
            : "The graphics card could not be checked (its driver stopped while asked). The game will try it when it starts; if it cannot use it, it uses its CPU renderer (much slower).";
        if (OnlyIntegratedGpu)
            GpuText.Text += "\nIntegrated graphics: Picture quality will be set to Medium (PC Settings > Graphics; Low if it is still slow).";
        var ok = gpu?.Best != null;
        GpuPanel.Background = new SolidColorBrush(ok ? Color.FromRgb(0x12, 0x20, 0x1A) : Color.FromRgb(0x24, 0x1D, 0x10));
        GpuPanel.BorderBrush = new SolidColorBrush(ok ? Color.FromRgb(0x2E, 0x4A, 0x3A) : Color.FromRgb(0x5A, 0x4A, 0x26));
        GpuText.Foreground = new SolidColorBrush(ok ? Color.FromRgb(0xA9, 0xC2, 0xB3) : Color.FromRgb(0xF0, 0xC9, 0x87));
    }

    // The renderer would run on integrated graphics (no usable dedicated card): the default x16
    // supersampling is too slow there (DEVLOG "Low picture setting").
    bool OnlyIntegratedGpu => gpu?.Best is { Discrete: false };

    static bool HdInstalled => Directory.Exists(Paths.HdTextures) && Directory.EnumerateFileSystemEntries(Paths.HdTextures).Any();
    string HdText() => !UsDisc ? UsOnly
        : HdInstalled ? "Installed: used by Enhanced and Smooth."
        : "Not installed: the game shows its original textures.";

    // The HD texture pack and the Japanese voices are made for the US disc: setup.ps1 skips them and
    // the runtime does not load them with another disc, so they are not offered then. Before a disc
    // is checked, the prepared one counts (Paths.BootElf).
    bool UsDisc => (checkedDisc?.Boot ?? System.IO.Path.GetFileName(Paths.BootElf)) == "SLUS_212.91";
    const string UsOnly = "Made for the US disc (SLUS-21291), so not available with the European disc.";

    // --- HD texture pack (tools/hd_pack.py, setup.ps1 -HdPack; DEVLOG "HD texture pack install") ---
    // The pack is not re-hosted: it comes from its author's link (hd-pack.json) or from an archive
    // the player already downloaded.
    string hdPackFile = "";

    void ShowHdPack()
    {
        HdInstall.IsEnabled = UsDisc;
        if (!UsDisc)
        {
            HdInstall.IsChecked = false;
            HdInstall.Visibility = Visibility.Visible;
            HdHeading.Visibility = Visibility.Collapsed;
            HdSourceRow.Visibility = Visibility.Collapsed;
            HdStatus.Margin = new Thickness(26, 6, 0, 0);
            HdStatus.Text = UsOnly;
            return;
        }
        var pack = HdPack.Read();
        if (HdInstalled)
        {
            HdInstall.Visibility = Visibility.Collapsed;
            HdHeading.Visibility = Visibility.Visible;
            HdSourceRow.Visibility = Visibility.Collapsed;
            HdStatus.Margin = new Thickness(0, 4, 0, 0);
            HdStatus.Text = HdText();
            return;
        }
        HdInstall.Visibility = Visibility.Visible;
        HdHeading.Visibility = Visibility.Collapsed;
        HdSourceRow.Visibility = Visibility.Visible;
        HdStatus.Margin = new Thickness(26, 6, 0, 0);
        if (hdPackFile.Length > 0)
        {
            HdSourceBox.Text = hdPackFile;
            HdStatus.Text = "Unpacked from this archive during the build.";
        }
        else if (pack?.Url is { Length: > 0 })
        {
            HdSourceBox.Text = pack.Author.Length > 0 ? $"Download from {pack.Author}'s link ({pack.Size / 1e6:0} MB)" : $"Download from its author's link ({pack.Size / 1e6:0} MB)";
            HdStatus.Text = $"Version {pack.Version}, {pack.UnpackedSize / 1e9:0.0} GB once installed. Or Browse for the archive if you already have it.";
        }
        else
        {
            HdSourceBox.Text = "Choose the pack archive (.7z or .zip) with Browse";
            HdStatus.Text = $"Download {pack?.File ?? "the pack"} from its author's page first: {pack?.Page ?? ""}";
        }
        if (!hdDefaultSet)
        {
            // Ticked by default when it can be downloaded; otherwise ticked by choosing an archive.
            HdInstall.IsChecked = pack?.Url is { Length: > 0 };
            hdDefaultSet = true;
        }
    }

    bool hdDefaultSet;

    void HdInstall_Changed(object sender, RoutedEventArgs e) { }

    void BrowsePack_Click(object sender, RoutedEventArgs e)
    {
        var dialog = new OpenFileDialog { Filter = "Texture pack archive (*.7z;*.zip)|*.7z;*.zip|All files|*.*", Title = "The Suikoden V HD texture pack" };
        if (dialog.ShowDialog(this) == true)
        {
            hdPackFile = dialog.FileName;
            HdInstall.IsChecked = true;
            ShowHdPack();
        }
    }

    // The -HdPack argument for setup.ps1, or null.
    string? HdPackArgument()
    {
        if (!UsDisc || HdInstalled || HdInstall.IsChecked != true)
            return null;
        if (hdPackFile.Length > 0)
            return hdPackFile;
        return HdPack.Read()?.Url is { Length: > 0 } ? "default" : null;
    }

    // --- Japanese voices (tools/jp_voices.py, setup.ps1 -JapaneseIso; DEVLOG "Japanese voices") ---

    void BrowseJpIso_Click(object sender, RoutedEventArgs e)
    {
        var dialog = new OpenFileDialog { Filter = "Disc image (*.iso)|*.iso|All files|*.*", Title = "Your Gensou Suikoden V (Japanese) disc image" };
        if (dialog.ShowDialog(this) == true)
        {
            JpIsoBox.Text = dialog.FileName;
            JpVoices.IsChecked = true;
        }
    }

    string jpNoteText = "";

    void ShowJpVoices()
    {
        JpVoices.IsEnabled = JpIsoBox.IsEnabled = JpBrowse.IsEnabled = UsDisc;
        if (!UsDisc)
            JpVoices.IsChecked = false;
        JpNote.Text = UsDisc ? jpNoteText : UsOnly;
    }

    // The -JapaneseIso argument for setup.ps1, or null.
    string? JapaneseIsoArgument()
    {
        var iso = JpIsoBox.Text.Trim().Trim('"');
        return UsDisc && JpVoices.IsChecked == true && iso.Length > 0 ? iso : null;
    }

    // --- 4. Build ----------------------------------------------------------------------------------

    void Build_Click(object sender, RoutedEventArgs e)
    {
        SettingsIni.Preset? preset = PresetOriginal.IsChecked == true ? SettingsIni.Preset.Original
            : PresetSmooth.IsChecked == true ? SettingsIni.Preset.Smooth
            : PresetEnhanced.IsChecked == true ? SettingsIni.Preset.Enhanced : null;
        try
        {
            if (preset is { } chosen)
                SettingsIni.Apply(chosen);
            if (JapaneseIsoArgument() != null)
                SettingsIni.Set(new Dictionary<string, string> { ["SUIKODEN_VOICES"] = "ja" });
            if (OnlyIntegratedGpu)
                SettingsIni.ApplyIntegratedGpuQuality();
        }
        catch (Exception ex)
        {
            MessageBox.Show(this, "The picture settings could not be saved: " + ex.Message, "Falena Reborn Setup");
        }
        ShowPage(3);
        _ = RunBuild();
    }

    async Task RunBuild()
    {
        var gentle = Gentle.IsChecked == true;
        var jobs = Math.Max(1, (Environment.ProcessorCount - 2) / (gentle ? 2 : 1));
        var buildFactor = gentle ? 2.0 : 1.0;
        phases = new List<Phase>
        {
            new() { Label = needsInstall ? "Installing the build tools" : "Checking the build tools", Ids = new[] { "tools-check", "install", "venv" }, Seconds = needsInstall ? missingTools.Sum(InstallSeconds) : 10 },
            new() { Label = "Fetching the recompiler and the GPU renderer", Ids = new[] { "fetch" }, Seconds = 160 },
            new() { Label = "Building the recompiler", Ids = new[] { "recompiler" }, Seconds = 80 * buildFactor },
            new() { Label = "Checking and reading your disc", Ids = new[] { "disc", "saves", "overlays" }, Seconds = 62 },
            new() { Label = "Recompiling the game's code", Ids = new[] { "recompile", "overlay", "cddriver" }, Seconds = 108 },
            new() { Label = "Compiling the game", Ids = new[] { "build" }, Seconds = 1300 * buildFactor },
        };
        // (setup.ps1 installs the pack just before the game build; downloading ~460 MB takes a few minutes)
        if (HdPackArgument() is { } hdSource)
            phases.Insert(phases.Count - 1, new() { Label = "Installing the HD texture pack", Ids = new[] { "hdpack" }, Seconds = hdSource == "default" ? 180 : 60 });
        if (JapaneseIsoArgument() != null)
            phases.Insert(phases.Count - 1, new() { Label = "Building the Japanese voices", Ids = new[] { "voices" }, Seconds = 90 });
        BuildSteps.Children.Clear();
        foreach (var phase in phases)
            BuildSteps.Children.Add(PhaseRow(phase));
        BuildLog.Clear();
        BuildError.Text = "";
        BuildRetry.Visibility = Visibility.Collapsed;
        BuildStop.Visibility = Visibility.Visible;
        BuildBar.Value = 0;
        current = null;
        currentFraction = 0;
        stopping = false;
        buildStarted = DateTime.Now;
        clock.Start();
        var args = new List<string> { "-Iso", isoPath, "-Jobs", jobs.ToString() };
        var card = CardBox.Text.Trim().Trim('"');
        if (ImportSaves.IsChecked == true && card.Length > 0)
            args.AddRange(new[] { "-ImportCard", card });
        if (needsInstall)
            args.Add("-InstallPrerequisites");
        if (HdPackArgument() is { } hd)
            args.AddRange(new[] { "-HdPack", hd });
        if (JapaneseIsoArgument() is { } jp)
            args.AddRange(new[] { "-JapaneseIso", jp });
        string? failure = null;
        // Every line of this run also goes to logs\setup-<date>.log ("Collect logs").
        Directory.CreateDirectory(LogCollector.LogsFolder);
        using var logFile = new StreamWriter(System.IO.Path.Combine(LogCollector.LogsFolder, $"setup-{DateTime.Now:yyyy-MM-dd_HH-mm-ss}.log"));
        logFile.WriteLine($"Falena Reborn Setup: -Iso \"{isoPath}\" -Jobs {jobs}{(needsInstall ? " -InstallPrerequisites" : "")}");
        var (code, _) = await RunScript(args, line =>
        {
            logFile.WriteLine(line);
            if (line.StartsWith("@@STEP ", StringComparison.Ordinal))
                StartPhase(line[7..].Trim());
            else if (line.StartsWith("@@FAIL ", StringComparison.Ordinal))
                failure = line[7..].Trim();
            else
            {
                var m = Regex.Match(line, @"^\[(\d+)/(\d+)\]");
                if (m.Success && current != null)
                    currentFraction = double.Parse(m.Groups[1].Value) / Math.Max(1, double.Parse(m.Groups[2].Value));
                // "[mm:ss] Installing <tool>": the tools before it are done
                var tool = Regex.Match(line, @"^\[\d+:\d+\] Installing (.+)$");
                if (tool.Success && current?.Ids.Contains("install") == true && missingTools.IndexOf(tool.Groups[1].Value.Trim()) is var i and >= 0)
                    currentFraction = missingTools.Take(i).Sum(InstallSeconds) / Math.Max(1, missingTools.Sum(InstallSeconds));
                AppendLog(line);
            }
            UpdateProgress();
        });
        clock.Stop();
        setup = null;
        logFile.WriteLine($"exit code {code}");
        if (code == 0 && current?.Ids.Contains("build") == true)
        {
            foreach (var phase in phases)
                MarkDone(phase);
            ReadyNote.Text = $"Built in {Elapsed(DateTime.Now - buildStarted)}. Full screen and the other PC settings: R1 on the game's Options screen.";
            ShowPage(4);
            return;
        }
        BuildStop.Visibility = Visibility.Collapsed;
        BuildRetry.Visibility = Visibility.Visible;
        BuildLeft.Text = ""; // (no countdown once stopped)
        BuildError.Text = stopping ? "Stopped. Setup carries on where it stopped next time."
            : failure ?? $"Setup stopped with an error (exit code {code}). The details are above.";
        Shot("4-build-error");
    }

    UIElement PhaseRow(Phase phase)
    {
        var grid = new Grid { Margin = new Thickness(0, 5, 0, 5) };
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(28) });
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        phase.Icon = new Border { Width = 16, Height = 16, CornerRadius = new CornerRadius(8), BorderThickness = new Thickness(2), BorderBrush = (Brush)FindResource("Field"), HorizontalAlignment = HorizontalAlignment.Left };
        grid.Children.Add(phase.Icon);
        phase.Text = new TextBlock { Text = phase.Label, Foreground = (Brush)FindResource("Faint") };
        Grid.SetColumn(phase.Text, 1);
        grid.Children.Add(phase.Text);
        phase.Time = new TextBlock { Text = "waiting", FontSize = 12, Foreground = new SolidColorBrush(Color.FromRgb(0x8D, 0x98, 0xA1)) };
        Grid.SetColumn(phase.Time, 2);
        grid.Children.Add(phase.Time);
        return grid;
    }

    void StartPhase(string id)
    {
        var next = phases.FirstOrDefault(p => p.Ids.Contains(id));
        if (next == null)
            return;
        if (next == current)
            return; // (an overlay after another one: same phase)
        // Steps before it are done (setup.ps1 skips finished ones without a line).
        foreach (var phase in phases.TakeWhile(p => p != next))
            MarkDone(phase);
        current = next;
        currentFraction = 0;
        next.Started = DateTime.Now;
        next.Icon!.BorderBrush = (Brush)FindResource("Gold");
        next.Text!.Foreground = (Brush)FindResource("Bright");
        next.Text.FontWeight = FontWeights.SemiBold;
        BuildCurrent.Text = next.Label;
        if (id == "done")
            return;
    }

    void MarkDone(Phase phase)
    {
        if (phase.Done)
            return;
        phase.Done = true;
        var grid = (Grid)phase.Icon!.Parent;
        grid.Children.Remove(phase.Icon);
        var tick = Tick(18, (Brush)FindResource("Good"));
        grid.Children.Add(tick);
        phase.Text!.Foreground = (Brush)FindResource("Muted");
        phase.Text.FontWeight = FontWeights.Normal;
        phase.Time!.Text = phase.Started is { } s ? Elapsed(DateTime.Now - s) : "already done";
    }

    void UpdateProgress()
    {
        if (current == null)
            return;
        double total = phases.Sum(p => p.Seconds), done = 0;
        foreach (var phase in phases)
        {
            if (phase == current)
            {
                done += phase.Seconds * Math.Clamp(currentFraction, 0, 1);
                break;
            }
            done += phase.Seconds;
        }
        BuildBar.Value = 100 * done / total;
        var left = Math.Max(1, (total - done) / 60);
        BuildLeft.Text = $"about {left:0} minute{(left >= 1.5 ? "s" : "")} left";
    }

    // m:ss, or h:mm:ss past an hour (installing Visual Studio can take that long)
    static string Elapsed(TimeSpan t) => t.TotalHours >= 1 ? $"{(int)t.TotalHours}:{t:mm\\:ss}" : $"{t:m\\:ss}";

    void UpdateBuildTimes()
    {
        if (current is { Started: { } started, Done: false })
            current.Time!.Text = Elapsed(DateTime.Now - started);
    }

    readonly Queue<string> logLines = new();
    void AppendLog(string line)
    {
        if (string.IsNullOrWhiteSpace(line) || line.StartsWith("@@", StringComparison.Ordinal))
            return; // (setup.ps1's lines for this window)
        logLines.Enqueue(line);
        while (logLines.Count > 200)
            logLines.Dequeue();
        BuildLog.Text = string.Join(Environment.NewLine, logLines);
        BuildLog.ScrollToEnd();
    }

    void Stop_Click(object sender, RoutedEventArgs e)
    {
        stopping = true;
        try
        {
            setup?.Kill(entireProcessTree: true);
        }
        catch (Exception)
        {
        }
    }

    protected override void OnClosing(System.ComponentModel.CancelEventArgs e)
    {
        if (setup is { HasExited: false })
        {
            if (MessageBox.Show(this, "Stop the build? Setup carries on where it stopped next time.", "Falena Reborn Setup",
                                MessageBoxButton.YesNo) != MessageBoxResult.Yes)
            {
                e.Cancel = true;
                return;
            }
            Stop_Click(this, new RoutedEventArgs());
        }
        base.OnClosing(e);
    }

    // setup.ps1 with FALENA_SETUP_MACHINE=1; every output line goes to onLine on the UI thread.
    async Task<(int Code, string Output)> RunScript(IEnumerable<string> args, Action<string> onLine)
    {
        var info = new ProcessStartInfo("powershell.exe")
        {
            UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true,
            WorkingDirectory = Paths.Root,
        };
        foreach (var a in new[] { "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", Paths.SetupScript }.Concat(args))
            info.ArgumentList.Add(a);
        info.Environment["FALENA_SETUP_MACHINE"] = "1";
        var process = new Process { StartInfo = info, EnableRaisingEvents = true };
        void Forward(string? text)
        {
            if (text != null)
                Dispatcher.Invoke(() => onLine(text));
        }
        try
        {
            process.Start();
        }
        catch (Exception ex)
        {
            onLine("@@FAIL Windows PowerShell could not be started: " + ex.Message);
            return (-1, "");
        }
        if (args.Contains("-Iso"))
            setup = process;
        var pumps = Task.WhenAll(PumpLines(process.StandardOutput.BaseStream, Forward), PumpLines(process.StandardError.BaseStream, Forward));
        await process.WaitForExitAsync();
        await pumps;
        return (process.ExitCode, "");
    }

    // The script's output mixes encodings: winget and Python write UTF-8, Windows PowerShell and
    // MSVC the console's OEM code page (French "Remarque : inclusion..."). The console stays OEM
    // (a UTF-8 console made CMake write a wrong /showIncludes prefix, so Ninja lost header
    // dependencies; DEVLOG "Clean-PC install test"), and each line is decoded as UTF-8 when
    // valid, else with the OEM code page.
    static readonly System.Text.Encoding StrictUtf8 = new System.Text.UTF8Encoding(false, throwOnInvalidBytes: true);
    static System.Text.Encoding? oem;
    static string DecodeLine(byte[] bytes, int count)
    {
        try
        {
            return StrictUtf8.GetString(bytes, 0, count);
        }
        catch (System.Text.DecoderFallbackException)
        {
            if (oem == null)
            {
                System.Text.Encoding.RegisterProvider(System.Text.CodePagesEncodingProvider.Instance);
                oem = System.Text.Encoding.GetEncoding(System.Globalization.CultureInfo.CurrentCulture.TextInfo.OEMCodePage);
            }
            return oem.GetString(bytes, 0, count);
        }
    }
    internal static async Task PumpLines(Stream stream, Action<string?> onLine)
    {
        // Lines end at \n, \r\n or a lone \r (winget's progress), like StreamReader.ReadLine.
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
                    onLine(DecodeLine(line.GetBuffer(), (int)line.Length));
                    line.SetLength(0);
                }
                else
                    line.WriteByte(b);
            }
        }
        if (line.Length > 0)
            onLine(DecodeLine(line.GetBuffer(), (int)line.Length));
    }

    // --- 5. Ready ----------------------------------------------------------------------------------

    void Play_Click(object sender, RoutedEventArgs e)
    {
        var info = new ProcessStartInfo("powershell.exe") { UseShellExecute = false, CreateNoWindow = true, WorkingDirectory = Paths.Root };
        foreach (var a in new[] { "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", Paths.PlayScript })
            info.ArgumentList.Add(a);
        Process.Start(info);
        WindowState = WindowState.Minimized;
    }

    void Saves_Click(object sender, RoutedEventArgs e)
    {
        Directory.CreateDirectory(Paths.SavesFolder);
        Process.Start(new ProcessStartInfo("explorer.exe", $"\"{Paths.SavesFolder}\"") { UseShellExecute = true });
    }

    void BrowseCard_Click(object sender, RoutedEventArgs e)
    {
        var dialog = new OpenFileDialog { Filter = "PCSX2 memory card (*.ps2)|*.ps2|All files|*.*", Title = "Your PCSX2 memory card" };
        if (dialog.ShowDialog(this) == true)
        {
            CardBox.Text = dialog.FileName;
            ImportSaves.IsChecked = true;
        }
    }

    void ChangeDisc_Click(object sender, RoutedEventArgs e) => ShowPage(0);

    void CollectLogs_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            var zip = LogCollector.Collect();
            LogsNote.Text = $"Saved: {System.IO.Path.GetFileName(zip)} on your Desktop. Attach it to your bug report.";
            Process.Start(new ProcessStartInfo("explorer.exe", $"/select,\"{zip}\"") { UseShellExecute = true });
        }
        catch (Exception ex)
        {
            LogsNote.Text = "The logs could not be collected: " + ex.Message;
        }
    }

    // "Report a problem": the logs zip (as Collect logs), then GitHub's bug report form
    // (.github/ISSUE_TEMPLATE/bug_report.yml) with its version and PC fields filled in.
    async void ReportProblem_Click(object sender, RoutedEventArgs e)
    {
        if (!gpuChecked)
            await ShowGpu(); // (the graphics card for the PC field; the Ready page alone skips the check)
        string? zip = null;
        try { zip = LogCollector.Collect(); }
        catch (Exception ex) { LogsNote.Text = "The logs could not be collected: " + ex.Message; }
        var url = $"{SourceDownload.Repo}/issues/new?template=bug_report.yml"
                  + "&version=" + Uri.EscapeDataString(VersionText())
                  + "&pc=" + Uri.EscapeDataString(PcText());
        try
        {
            Process.Start(new ProcessStartInfo(url) { UseShellExecute = true });
            if (zip != null)
            {
                LogsNote.Text = $"Saved: {System.IO.Path.GetFileName(zip)} on your Desktop. Drag it into the report's Logs box in your browser.";
                Process.Start(new ProcessStartInfo("explorer.exe", $"/select,\"{zip}\"") { UseShellExecute = true });
            }
        }
        catch (Exception ex)
        {
            LogsNote.Text = $"The browser could not be opened ({ex.Message}). Report at {SourceDownload.Repo}/issues";
        }
    }

    static string VersionText()
    {
        var source = SourceDownload.Ref;
        return source == "v" + AppVersion ? AppVersion : $"{AppVersion} (source {(source.Length == 40 ? source[..10] : source)})";
    }

    // Windows version, graphics card and processor, read without WMI (the form's "PC" field).
    string PcText()
    {
        string windows = "Windows", cpu = "";
        try
        {
            using var nt = Registry.LocalMachine.OpenSubKey(@"SOFTWARE\Microsoft\Windows NT\CurrentVersion");
            int.TryParse(nt?.GetValue("CurrentBuild") as string, out var build);
            windows = $"Windows {(build >= 22000 ? "11" : "10")} {nt?.GetValue("DisplayVersion")} (build {build})";
            using var p0 = Registry.LocalMachine.OpenSubKey(@"HARDWARE\DESCRIPTION\System\CentralProcessor\0");
            cpu = (p0?.GetValue("ProcessorNameString") as string ?? "").Trim();
        }
        catch { }
        var card = gpu?.Best?.Name ?? gpu?.Gpus.FirstOrDefault()?.Name ?? "";
        return string.Join(", ", new[] { windows, card, cpu }.Where(t => t.Length > 0));
    }

    void Notices_Click(object sender, RoutedEventArgs e)
    {
        var notices = System.IO.Path.Combine(Paths.Root, "THIRD_PARTY_NOTICES.md");
        if (File.Exists(notices))
            Process.Start(new ProcessStartInfo("notepad.exe", $"\"{notices}\"") { UseShellExecute = true });
    }

    void Rebuild_Click(object sender, RoutedEventArgs e) => ShowPage(1);

    // --- Japanese voices on the Ready page (tools/jp_voices.py; DEVLOG "Japanese voices") ---------
    // Built from the player's own Japanese disc in about 10 s; no rebuild of the game needed.

    static string VoicesArchive => System.IO.Path.Combine(Paths.LocalData, @"voices\ja\GEN5_ADX.AFS");
    static bool VoicesBuilt => File.Exists(System.IO.Path.ChangeExtension(VoicesArchive, ".json")) && File.Exists(VoicesArchive);
    static bool VoicesOn => SettingsIni.Get("SUIKODEN_VOICES") == "ja";
    bool voicesBusy;

    void ShowVoices(string? message = null)
    {
        if (!UsDisc)
        {
            VoicesBuild.Visibility = VoicesSwitch.Visibility = Visibility.Collapsed;
            ReadyVoices.Text = UsOnly;
            return;
        }
        VoicesBuild.Visibility = VoicesBuilt ? Visibility.Collapsed : Visibility.Visible;
        VoicesSwitch.Visibility = VoicesBuilt ? Visibility.Visible : Visibility.Collapsed;
        VoicesBuild.IsEnabled = VoicesSwitch.IsEnabled = !voicesBusy;
        VoicesSwitch.Content = VoicesOn ? "Switch to English voices" : "Switch to Japanese voices";
        ReadyVoices.Text = message ?? (!VoicesBuilt
            ? "From your own Gensou Suikoden V disc image (SLPM-66286): dialogue and movies, about 1.4 GB. The text stays English."
            : VoicesOn ? "Installed and on, movies included."
                       : "Installed, off: the game speaks English.");
    }

    async void VoicesBuild_Click(object sender, RoutedEventArgs e)
    {
        var dialog = new OpenFileDialog { Filter = "Disc image (*.iso)|*.iso|All files|*.*", Title = "Your Gensou Suikoden V (Japanese) disc image" };
        if (dialog.ShowDialog(this) != true)
            return;
        await BuildVoices(dialog.FileName);
    }

    async Task BuildVoices(string iso)
    {
        // (setup's portable Python; .venv from builds before 2026-11-30)
        var python = System.IO.Path.Combine(Paths.Root, @".tools\python\python.exe");
        if (!File.Exists(python))
            python = System.IO.Path.Combine(Paths.Root, @".venv\Scripts\python.exe");
        if (!File.Exists(python))
        {
            ShowVoices("Build the game first (its Python environment is missing).");
            return;
        }
        voicesBusy = true;
        ShowVoices("Reading the Japanese disc…");
        var info = new ProcessStartInfo(python)
        {
            UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true,
            WorkingDirectory = Paths.Root,
        };
        foreach (var a in new[] { "-I", System.IO.Path.Combine(Paths.Root, @"tools\jp_voices.py"), "build", "--jp-iso", iso, "--out", VoicesArchive })
            info.ArgumentList.Add(a);
        var last = "";
        try
        {
            using var process = new Process { StartInfo = info };
            void Line(string? text)
            {
                if (string.IsNullOrWhiteSpace(text))
                    return;
                last = text.Trim();
                var progress = System.Text.RegularExpressions.Regex.Match(last, @"^\[(\d+)/(\d+)\]");
                // "[n/total] what": the movies first, then the dialogue archive.
                if (progress.Success)
                    Dispatcher.Invoke(() => ReadyVoices.Text = $"{last[progress.Length..].Trim()} ({100 * int.Parse(progress.Groups[1].Value) / Math.Max(1, int.Parse(progress.Groups[2].Value))}%)");
            }
            process.OutputDataReceived += (_, ev) => Line(ev.Data);
            process.ErrorDataReceived += (_, ev) => Line(ev.Data);
            process.Start();
            process.BeginOutputReadLine();
            process.BeginErrorReadLine();
            await process.WaitForExitAsync();
            voicesBusy = false;
            if (process.ExitCode != 0)
            {
                ShowVoices(last.Length > 0 ? last : "The voices could not be built.");
                return;
            }
            SettingsIni.Set(new Dictionary<string, string> { ["SUIKODEN_VOICES"] = "ja" });
            ShowVoices();
        }
        catch (Exception ex)
        {
            voicesBusy = false;
            ShowVoices("The voices could not be built: " + ex.Message);
        }
    }

    void VoicesSwitch_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            SettingsIni.Set(new Dictionary<string, string> { ["SUIKODEN_VOICES"] = VoicesOn ? "" : "ja" });
            ShowVoices();
        }
        catch (Exception ex)
        {
            ShowVoices("The setting could not be saved: " + ex.Message);
        }
    }
}
