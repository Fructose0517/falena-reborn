using System.Diagnostics;
using System.Text.RegularExpressions;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input.Platform;
using Avalonia.Interactivity;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Media.Imaging;
using Avalonia.Platform.Storage;
using Avalonia.Threading;

namespace FalenaSetup;

/// <summary>
/// The setup window on every system: the former WPF window's pages in Avalonia (DEVLOG
/// "Setup window in Avalonia"). What differs between systems comes from Platform (FalenaSetup.Core):
/// on Linux the build tools come from the distribution, so the tools page shows its package command
/// instead of installing them.
/// </summary>
public partial class MainWindow : Window
{
    static readonly string[] StepNames = { "Your disc", "Build tools", "Options", "Build", "Play" };
    static Platform P => Platform.Current;
    Grid[] pages = Array.Empty<Grid>();
    int page;
    string isoPath = "";
    bool needsInstall;
    Process? setup;
    bool stopping;

    // Build progress: the build script's steps (@@STEP ids) with their weight in seconds, measured
    // on a fresh setup (DEVLOG "Setup for players"); the long compiles report "[n/total]" lines.
    sealed class Phase
    {
        public string Label = "";
        public string[] Ids = Array.Empty<string>();
        public double Seconds;
        public TextBlock? Time;
        public Control? Icon;
        public TextBlock? Text;
        public DateTime? Started;
        public bool Done;
    }
    List<Phase> phases = new();
    Phase? current;
    double currentFraction;
    DateTime buildStarted;
    readonly DispatcherTimer clock = new() { Interval = TimeSpan.FromSeconds(1) };

    public MainWindow()
    {
        InitializeComponent();
        pages = new[] { PageDisc, PageTools, PageOptions, PageBuild, PageReady };
        clock.Tick += (_, _) => UpdateBuildTimes();
        isoPath = Paths.SavedIso() ?? "";
        SystemNote.Text = OperatingSystem.IsWindows()
            ? "The game is built on this PC and unsigned, so Windows' Smart App Control may block it on first start."
            : "The game is built on this PC from your disc; nothing made from it leaves this PC.";
        ToolsNote.Text = ToolsNoteText;
        // Start on the player's current preset; with their own mix, no card is selected and the
        // build leaves the picture settings as they are unless a card is chosen (DEVLOG "Setup
        // window: the picture preset is kept").
        var current = SettingsIni.Current();
        PresetOriginal.IsChecked = current == SettingsIni.Preset.Original;
        PresetEnhanced.IsChecked = current == SettingsIni.Preset.Enhanced;
        PresetSmooth.IsChecked = current == SettingsIni.Preset.Smooth;
        UpdatePresetCards();
        ShowPage(Paths.GameBuilt && File.Exists(isoPath) && auto == null ? 4 : 0);
        IsoBox.Text = auto ?? isoPath;
        if (shotDir != null)
            new DispatcherTimer(TimeSpan.FromSeconds(60), DispatcherPriority.Background,
                (_, _) => { if (page == 3) Shot($"4-build-{(int)(DateTime.Now - buildStarted).TotalMinutes:00}min"); }).Start();
    }

    // Test switches (DEVLOG "Setup window"): FALENA_SETUP_SHOT=<dir> saves a PNG
    // of the window at each page and every minute of the build; FALENA_SETUP_AUTO=<iso> goes through
    // the pages by itself (disc, tools, options with their defaults, build); FALENA_SETUP_AUTO_EXIT=1
    // closes it on the Ready page, =tools after the tools check, =options on the Options page.
    // FALENA_SETUP_INSTALL_DIR and FALENA_SETUP_SOURCE_URL (a .zip path) test the released program's
    // download (SourceDownload). FALENA_SETUP_AUTO_VOICES=<Japanese iso> builds the Japanese voices
    // from the Ready page. FALENA_SETUP_AUTO_INSTALL=1 lets auto mode install missing build tools.
    // FALENA_SETUP_AUTO_PAGE=<0-4> (new) opens that page without doing anything (screenshots).
    readonly string? shotDir = Environment.GetEnvironmentVariable("FALENA_SETUP_SHOT") is { Length: > 0 } d ? d : null;
    readonly string? auto = Environment.GetEnvironmentVariable("FALENA_SETUP_AUTO") is { Length: > 0 } a ? a : null;
    static string? AutoExit => Environment.GetEnvironmentVariable("FALENA_SETUP_AUTO_EXIT");

    bool opened;
    readonly List<string> pendingShots = new();

    protected override void OnOpened(EventArgs e)
    {
        base.OnOpened(e);
        opened = true;
        // (before the window is shown it has no size: the shots asked for meanwhile are taken now)
        foreach (var name in pendingShots)
            Shot(name);
        pendingShots.Clear();
        if (Environment.GetEnvironmentVariable("FALENA_SETUP_AUTO_PAGE") is { Length: 1 } p && p[0] is >= '0' and <= '4')
            Dispatcher.UIThread.Post(() =>
            {
                ShowPage(p[0] - '0');
                Shot($"page-{p}");
            }, DispatcherPriority.Background);
    }

    void Shot(string name)
    {
        if (shotDir == null)
            return;
        if (!opened)
        {
            pendingShots.Add(name);
            return;
        }
        // Rendered now (layout updated first): auto mode moves to the next page right after.
        if (Content is not Control root)
            return;
        root.UpdateLayout();
        var size = new PixelSize(Math.Max(1, (int)root.Bounds.Width), Math.Max(1, (int)root.Bounds.Height));
        using var bitmap = new RenderTargetBitmap(size);
        bitmap.Render(root);
        Directory.CreateDirectory(shotDir);
        bitmap.Save(System.IO.Path.Combine(shotDir, name + ".png"), PngBitmapEncoderOptions.Default);
    }

    static IBrush R(string key) => (IBrush)Application.Current!.Resources[key]!;
    static IBrush Rgb(byte r, byte g, byte b) => new SolidColorBrush(Color.FromRgb(r, g, b));

    // --- Pages and the sidebar -------------------------------------------------------------------

    void ShowPage(int index)
    {
        page = index;
        for (var i = 0; i < pages.Length; ++i)
            pages[i].IsVisible = i == index;
        StepList.Children.Clear();
        for (var i = 0; i < StepNames.Length; ++i)
            StepList.Children.Add(SideStep(i, index));
        SideNote.Text = index == 4 ? $"Version {AppInfo.ShortVersion} · built on this PC" : "Everything made from your disc stays on this PC.";
        if (index == 1)
            _ = CheckTools();
        if (index == 2)
        {
            ShowHdPack();
            HdTestArchive();
            if (string.IsNullOrEmpty(CardBox.Text))
            {
                // PCSX2's default card; ticked only when it is there.
                var pcsx2 = P.Pcsx2Card();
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
                Dispatcher.UIThread.Post(async () =>
                {
                    await BuildVoices(jpIso);
                    Shot("6-voices");
                    await Task.Delay(500);
                    Close();
                }, DispatcherPriority.Background);
            if (auto != null && AutoExit == "1")
                CloseSoon();
        }
    }

    // (after the pending screenshot)
    void CloseSoon() => Dispatcher.UIThread.Post(async () => { await Task.Delay(500); Close(); }, DispatcherPriority.Background);

    Control SideStep(int i, int active)
    {
        var row = new StackPanel { Orientation = Orientation.Horizontal };
        var box = new Border { Padding = new Thickness(12, 10, 12, 10), CornerRadius = new CornerRadius(6), Child = row, Margin = new Thickness(0, 0, 0, 2) };
        Control badge;
        if (i < active)
            badge = Tick(22, R("Good"));
        else
            badge = new Border
            {
                Width = 22, Height = 22, CornerRadius = new CornerRadius(11),
                Background = i == active ? R("Gold") : Brushes.Transparent,
                BorderBrush = i == active ? Brushes.Transparent : R("Field"),
                BorderThickness = new Thickness(1),
                Child = new TextBlock
                {
                    Text = (i + 1).ToString(), FontSize = 12, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center,
                    Foreground = i == active ? R("Ground") : R("Faint"),
                },
            };
        row.Children.Add(badge);
        row.Children.Add(new TextBlock
        {
            Text = StepNames[i], Margin = new Thickness(10, 0, 0, 0), VerticalAlignment = VerticalAlignment.Center,
            FontWeight = i == active ? FontWeight.SemiBold : FontWeight.Normal,
            Foreground = i == active ? R("Bright") : i < active ? R("Muted") : R("Faint"),
        });
        if (i == active)
            box.Background = Rgb(0x1C, 0x25, 0x2D);
        return box;
    }

    static Control Tick(double size, IBrush brush) => new Avalonia.Controls.Shapes.Path
    {
        Data = Geometry.Parse("M5,12.5 L9.5,17 L19,7.5"), Stroke = brush, StrokeThickness = 2.4,
        StrokeLineCap = PenLineCap.Round, StrokeJoin = PenLineJoin.Round,
        Width = size, Height = size, Stretch = Stretch.None, VerticalAlignment = VerticalAlignment.Center,
        RenderTransform = new ScaleTransform(size / 24, size / 24), RenderTransformOrigin = RelativePoint.TopLeft,
    };

    void Back_Click(object? sender, RoutedEventArgs e) => ShowPage(Math.Max(0, page - 1));

    // --- File choosers ---------------------------------------------------------------------------

    async Task<string?> PickFile(string title, string typeName, params string[] patterns)
    {
        var files = await StorageProvider.OpenFilePickerAsync(new FilePickerOpenOptions
        {
            Title = title,
            AllowMultiple = false,
            FileTypeFilter = new[] { new FilePickerFileType(typeName) { Patterns = patterns }, FilePickerFileTypes.All },
        });
        return files.Count > 0 ? files[0].TryGetLocalPath() : null;
    }

    // --- 1. Disc ---------------------------------------------------------------------------------

    async void Browse_Click(object? sender, RoutedEventArgs e)
    {
        if (await PickFile("Your Suikoden V disc image", "Disc image (*.iso)", "*.iso", "*.ISO") is { } file)
            IsoBox.Text = file;
    }

    int checkSerial;
    async void IsoBox_TextChanged(object? sender, TextChangedEventArgs e)
    {
        var path = (IsoBox.Text ?? "").Trim().Trim('"');
        var serial = ++checkSerial;
        DiscContinue.IsEnabled = false;
        if (path.Length == 0)
        {
            DiscPanel.IsVisible = false;
            return;
        }
        ShowDisc(null, "Checking…", "");
        var result = await Task.Run(() => IsoCheck.Check(path));
        if (serial != checkSerial)
            return; // (the path changed meanwhile)
        ShowDisc(result.Ok, result.Headline, result.Ok ? $"{result.Size / 1e9:0.0} GB · {result.Detail}" : result.Detail);
        if (result.Ok)
            isoPath = path;
        DiscContinue.IsEnabled = result.Ok;
        Shot(result.Ok ? "1-disc" : "1-disc-refused");
        if (auto != null && result.Ok)
            ShowPage(1);
    }

    void ShowDisc(bool? ok, string headline, string detail)
    {
        DiscPanel.IsVisible = true;
        DiscPanel.Background = ok == true ? Rgb(0x12, 0x20, 0x1A) : ok == false ? Rgb(0x24, 0x15, 0x13) : Rgb(0x16, 0x1D, 0x24);
        DiscPanel.BorderBrush = ok == true ? Rgb(0x2E, 0x4A, 0x3A) : ok == false ? Rgb(0x5A, 0x30, 0x2A) : Rgb(0x25, 0x30, 0x39);
        DiscHeadline.Text = headline;
        DiscHeadline.Foreground = ok == true ? Rgb(0xCD, 0xEB, 0xD8) : ok == false ? Rgb(0xF2, 0xC4, 0xBC) : Rgb(0xE8, 0xE4, 0xD8);
        DiscDetail.Text = detail;
        DiscDetail.Foreground = ok == true ? Rgb(0xA9, 0xC2, 0xB3) : ok == false ? Rgb(0xD9, 0xA9, 0xA1) : Rgb(0x9A, 0xA5, 0xAE);
    }

    void DiscContinue_Click(object? sender, RoutedEventArgs e) => ShowPage(1);

    // --- 2. Build tools ----------------------------------------------------------------------------

    List<string> missingTools = new();
    string? installCommand;

    // Rough install times in seconds (Windows Sandbox, 2026-11-28: winget 0:11, Git 0:19; Python is
    // a portable copy like Git since 2026-11-30; Visual Studio Build Tools is the long one). Used for
    // the estimate and the bar while the tools install (DEVLOG "Clean-PC install test").
    static double InstallSeconds(string tool) =>
        tool.StartsWith("Windows Package Manager", StringComparison.OrdinalIgnoreCase) ? 30
        : tool.StartsWith("Git", StringComparison.OrdinalIgnoreCase) ? 60
        : tool.StartsWith("Python", StringComparison.OrdinalIgnoreCase) ? 60
        : tool.StartsWith("Visual Studio", StringComparison.OrdinalIgnoreCase) ? 1800 : 120;

    // The tools page's note when nothing went wrong (an error replaces it).
    static string ToolsNoteText => P.CanInstallPrerequisites
        ? "Git and Python are portable copies kept in the game's folder, used only by the build (Git only when Windows has none). Visual Studio is installed with Windows' winget from the official source (winget itself from Microsoft's GitHub page when Windows lacks it). Visual Studio's installer may ask for administrator rights."
        : "Setup installs nothing itself: install what is missing with your distribution's package manager (the command below needs your password), then Check again.";

    void CheckTools_Click(object? sender, RoutedEventArgs e) => _ = CheckTools();

    async Task CheckTools()
    {
        ToolsContinue.IsEnabled = false;
        CommandRow.IsVisible = false;
        if (!await EnsureSource())
            return;
        ToolRows.Children.Clear();
        ToolRows.Children.Add(ToolRow("Tool", "Status", P.CanInstallPrerequisites ? "Download" : "", header: true, missing: null));
        foreach (var tool in P.BuildTools.Where(t => !t.OnlyWhenMissing))
            ToolRows.Children.Add(ToolRow(tool.Name, "Checking…", "", false, null, tool.Detail));
        var missing = new Dictionary<string, string>();
        // Every line of the check also goes to logs/tools-check-<date>.log ("Collect logs"): a check
        // that stopped with an error used to leave nothing to report (GitHub issue #6).
        Directory.CreateDirectory(LogCollector.LogsFolder);
        var output = new List<string>();
        string? failure = null;
        installCommand = null;
        int code;
        using (var logFile = new StreamWriter(System.IO.Path.Combine(LogCollector.LogsFolder, $"tools-check-{DateTime.Now:yyyy-MM-dd_HH-mm-ss}.log")))
        {
            logFile.WriteLine("Falena Reborn Setup: check only");
            (code, _) = await RunScript(new SetupOptions { CheckOnly = true }, line =>
            {
                logFile.WriteLine(line);
                if (line.StartsWith("@@MISSING ", StringComparison.Ordinal))
                {
                    var parts = line[10..].Split('|');
                    missing[parts[0]] = parts.Length > 1 ? parts[1] : "";
                }
                else if (line.StartsWith("@@INSTALL-COMMAND ", StringComparison.Ordinal))
                    installCommand = line[18..].Trim();
                else if (line.StartsWith("@@FAIL ", StringComparison.Ordinal))
                    failure ??= line[7..].Trim();
                else if (!line.StartsWith("@@", StringComparison.Ordinal) && !Regex.IsMatch(line, @"^\[\d+:\d+\] ") && line.Trim().Length > 0)
                    output.Add(line.Trim());
            });
            logFile.WriteLine($"exit code {code}");
        }
        // 0: all there, 2: some missing (installed during the build on Windows); anything else: the
        // check itself failed, and what it printed says nothing about the tools.
        var checkFailed = code != 0 && code != 2;
        ToolRows.Children.Clear();
        ToolRows.Children.Add(ToolRow("Tool", "Status", P.CanInstallPrerequisites ? "Download" : "", header: true, missing: null));
        double totalMb = 0;
        foreach (var tool in P.BuildTools)
        {
            var hits = missing.Where(m => tool.Matches(m.Key)).ToList();
            var isMissing = hits.Count > 0;
            if (!isMissing && tool.OnlyWhenMissing)
                continue;
            if (checkFailed && !isMissing)
            {
                ToolRows.Children.Add(ToolRow(tool.Name, "Not checked", "—", false, true, tool.Detail));
                continue;
            }
            // (Windows names the missing tool itself, with its size; Linux keeps the row's name and
            // lists what is missing under it)
            var name = isMissing && P.CanInstallPrerequisites ? hits[0].Key : tool.Name;
            var detail = isMissing && !P.CanInstallPrerequisites ? "Missing: " + string.Join(", ", hits.Select(h => h.Key.Replace(" (development files)", ""))) : tool.Detail;
            ToolRows.Children.Add(ToolRow(name, isMissing ? "Missing" : "Installed", isMissing ? hits[0].Value : P.CanInstallPrerequisites ? "—" : "", false, isMissing, detail));
            if (isMissing)
                totalMb += hits.Sum(h => SizeMb(h.Value));
        }
        needsInstall = missing.Count > 0;
        missingTools = missing.Keys.ToList();
        if (P.CanInstallPrerequisites)
        {
            DownloadLabel.Text = "To download";
            DownloadTotal.Text = checkFailed ? "?" : needsInstall ? (totalMb >= 1000 ? $"about {totalMb / 1000:0.0} GB" : $"about {totalMb:0} MB") : "nothing";
        }
        else
        {
            DownloadLabel.Text = "Missing";
            DownloadTotal.Text = checkFailed ? "?" : needsInstall ? $"{missing.Count} package{(missing.Count == 1 ? "" : "s")}" : "nothing";
        }
        var (drive, free) = Disk.FreeFor(Paths.Root);
        FreeLabel.Text = $"Free on {drive}";
        FreeSpace.Text = free is { } bytes ? $"{bytes / 1e9:0} GB" : "?";
        // Linux: what is missing must be installed first (setup.sh cannot); Windows installs it.
        var blocked = needsInstall && !P.CanInstallPrerequisites;
        ToolsContinue.Content = needsInstall && P.CanInstallPrerequisites ? "Install and continue" : "Continue";
        if (checkFailed)
        {
            ToolsNote.Text = $"The check of the build tools stopped with an error (exit code {code}), so setup cannot go on: "
                + (failure ?? output.FirstOrDefault() ?? "no message.")
                + " Click “Check again”, and if it stays, “Report a problem”: its zip has the whole message.";
            ToolsNote.Foreground = Rgb(0xF0, 0xC9, 0x87);
        }
        else
        {
            ToolsNote.Text = ToolsNoteText;
            ToolsNote.Foreground = R("Faint");
        }
        ToolsNote.IsVisible = needsInstall || checkFailed;
        CommandBox.Text = installCommand ?? "";
        CommandRow.IsVisible = blocked && !checkFailed && installCommand != null;
        if (blocked && !checkFailed && installCommand == null)
            ToolsNote.Text = "Install what is missing with your distribution's package manager (setup.sh --check-only lists the package names for Fedora, Debian, Ubuntu and Arch), then Check again.";
        ToolsReport.IsVisible = checkFailed;
        ToolsContinue.IsEnabled = !checkFailed && !blocked;
        Shot("2-tools");
        if (auto != null && AutoExit == "tools")
            CloseSoon();
        else if (auto != null && ToolsContinue.IsEnabled && (!needsInstall || Environment.GetEnvironmentVariable("FALENA_SETUP_AUTO_INSTALL") == "1"))
            ShowPage(2); // (FALENA_SETUP_AUTO_INSTALL=1: also "Install and continue", clean-PC tests)
    }

    async void CopyCommand_Click(object? sender, RoutedEventArgs e)
    {
        if (Clipboard is { } clipboard && CommandBox.Text is { Length: > 0 } text)
            await clipboard.SetTextAsync(text);
    }

    // The released program downloads the project's build scripts first (SourceDownload; DEVLOG "Setup window").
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
                Text = ex.Message + " Check the internet connection, then Check again.",
                Margin = new Thickness(18, 0, 18, 14), FontSize = 13, Foreground = R("Muted"),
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

    Control ToolRow(string name, string status, string size, bool header, bool? missing, string detail = "")
    {
        var grid = new Grid { Margin = new Thickness(18, header ? 12 : 14, 18, header ? 12 : 14) };
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1.6, GridUnitType.Star) });
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        var nameBlock = new StackPanel();
        nameBlock.Children.Add(new TextBlock { Text = name, FontSize = header ? 12 : 14, FontWeight = header ? FontWeight.SemiBold : FontWeight.Normal, Foreground = header ? R("Faint") : R("Text") });
        if (detail.Length > 0)
            nameBlock.Children.Add(new TextBlock { Text = detail, FontSize = 12, Foreground = missing == true ? Rgb(0xF0, 0xC9, 0x87) : R("Faint") });
        grid.Children.Add(nameBlock);
        var statusBlock = new TextBlock
        {
            Text = status, FontSize = header ? 12 : 14, FontWeight = header ? FontWeight.SemiBold : FontWeight.Normal,
            Foreground = header ? R("Faint") : missing == true ? Rgb(0xF0, 0xC9, 0x87) : missing == false ? Rgb(0x8F, 0xD4, 0xAE) : R("Muted"),
        };
        Grid.SetColumn(statusBlock, 1);
        grid.Children.Add(statusBlock);
        var sizeBlock = new TextBlock { Text = size, FontSize = header ? 12 : 14, FontWeight = header ? FontWeight.SemiBold : FontWeight.Normal, Foreground = header ? R("Faint") : R("Muted") };
        Grid.SetColumn(sizeBlock, 2);
        grid.Children.Add(sizeBlock);
        return new Border
        {
            Child = grid, Background = header ? R("Panel") : Brushes.Transparent,
            BorderBrush = R("Line"), BorderThickness = new Thickness(0, header ? 0 : 1, 0, 0),
        };
    }

    void ToolsContinue_Click(object? sender, RoutedEventArgs e) => ShowPage(2);

    // --- 3. Options --------------------------------------------------------------------------------

    void Preset_Checked(object? sender, RoutedEventArgs e) => UpdatePresetCards();

    void UpdatePresetCards()
    {
        // (the event fires while the window loads, before every card exists)
        if (PresetOriginalCard == null || PresetEnhancedCard == null || PresetSmoothCard == null ||
            PresetOriginal == null || PresetEnhanced == null || PresetSmooth == null)
            return;
        foreach (var (card, radio) in new[] { (PresetOriginalCard, PresetOriginal), (PresetEnhancedCard, PresetEnhanced), (PresetSmoothCard, PresetSmooth) })
        {
            var on = radio.IsChecked == true;
            card.BorderBrush = on ? R("Gold") : R("Field");
            card.Background = on ? Rgb(0x1F, 0x1A, 0x10) : Rgb(0x16, 0x1D, 0x24);
        }
    }

    // (the screenshot and auto mode wait for the graphics check's answer)
    async Task OptionsShown()
    {
        await ShowGpu();
        Shot("3-options");
        if (auto != null && AutoExit == "options")
            CloseSoon();
        else if (auto != null)
            Dispatcher.UIThread.Post(() => Build_Click(this, new RoutedEventArgs()), DispatcherPriority.Background);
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
        GpuPanel.Background = ok ? Rgb(0x12, 0x20, 0x1A) : Rgb(0x24, 0x1D, 0x10);
        GpuPanel.BorderBrush = ok ? Rgb(0x2E, 0x4A, 0x3A) : Rgb(0x5A, 0x4A, 0x26);
        GpuText.Foreground = ok ? Rgb(0xA9, 0xC2, 0xB3) : Rgb(0xF0, 0xC9, 0x87);
    }

    // The renderer would run on integrated graphics (no usable dedicated card): the default x16
    // supersampling is too slow there (DEVLOG "Low picture setting").
    bool OnlyIntegratedGpu => gpu?.Best is { Discrete: false };

    static bool HdInstalled => Directory.Exists(Paths.HdTextures) && Directory.EnumerateFileSystemEntries(Paths.HdTextures).Any();
    static string HdText() => HdInstalled
        ? "Installed: used by Enhanced and Smooth."
        : "Not installed: the game shows its original textures.";

    // --- HD texture pack (tools/hd_pack.py; DEVLOG "HD texture pack install") ---------------------
    // The pack is not re-hosted: it comes from its author's link (hd-pack.json) or from an archive
    // the player already downloaded.
    string hdPackFile = "";
    bool hdDefaultSet;

    void ShowHdPack()
    {
        var pack = HdPack.Read();
        if (HdInstalled)
        {
            HdInstall.IsVisible = false;
            HdHeading.IsVisible = true;
            HdSourceRow.IsVisible = false;
            HdStatus.Margin = new Thickness(0, 4, 0, 0);
            HdStatus.Text = HdText();
            return;
        }
        HdInstall.IsVisible = true;
        HdHeading.IsVisible = false;
        HdSourceRow.IsVisible = true;
        HdStatus.Margin = new Thickness(26, 6, 0, 0);
        var canDownload = pack?.Url is { Length: > 0 };
        HdDownload.IsVisible = canDownload;
        // (a TextBlock: a string label would take the "_" of "Panda_Venom" for an access key)
        HdDownload.Content = new TextBlock
        {
            Text = pack is { Author.Length: > 0 }
                ? $"Download from {pack.Author}'s link ({pack.Size / 1e6:0} MB)" : $"Download from its author's link ({(pack?.Size ?? 0) / 1e6:0} MB)",
        };
        if (!hdDefaultSet)
        {
            // Ticked by default when it can be downloaded; otherwise ticked by choosing an archive.
            HdInstall.IsChecked = canDownload;
            HdDownload.IsChecked = canDownload;
            HdArchive.IsChecked = !canDownload;
            hdDefaultSet = true;
        }
        HdSourceBox.Text = hdPackFile;
        HdSourceRow.IsEnabled = HdInstall.IsChecked == true;
        HdStatus.Text = HdArchive.IsChecked == true
            ? (hdPackFile.Length > 0 ? "Unpacked from this archive during the build."
               : canDownload ? "Choose the archive with Browse." : $"Download {pack?.File ?? "the pack"} from its author's page first, then choose it with Browse: {pack?.Page ?? ""}")
            : $"Version {pack?.Version}, {(pack?.UnpackedSize ?? 0) / 1e9:0.0} GB once installed.";
    }

    // Test switch: FALENA_SETUP_HD_ARCHIVE=<file> picks an archive on the Options page as Browse does.
    void HdTestArchive()
    {
        if (Environment.GetEnvironmentVariable("FALENA_SETUP_HD_ARCHIVE") is { Length: > 0 } file && hdPackFile.Length == 0)
        {
            hdPackFile = file;
            HdArchive.IsChecked = true;
            ShowHdPack();
        }
    }

    void HdInstall_Changed(object? sender, RoutedEventArgs e)
    {
        if (hdDefaultSet)
            ShowHdPack();
    }

    void HdSource_Changed(object? sender, RoutedEventArgs e)
    {
        if (hdDefaultSet)
            ShowHdPack();
    }

    async void BrowsePack_Click(object? sender, RoutedEventArgs e)
    {
        if (await PickFile("The Suikoden V HD texture pack", "Texture pack archive (*.7z, *.zip)", "*.7z", "*.zip") is { } file)
        {
            hdPackFile = file;
            HdInstall.IsChecked = true;
            HdArchive.IsChecked = true;
            ShowHdPack();
        }
    }

    // The HD pack source for the build script, or null.
    string? HdPackArgument()
    {
        if (HdInstalled || HdInstall.IsChecked != true)
            return null;
        if (HdArchive.IsChecked == true)
            return hdPackFile.Length > 0 ? hdPackFile : null;
        return HdPack.Read()?.Url is { Length: > 0 } ? "default" : null;
    }

    // --- Japanese voices (tools/jp_voices.py; DEVLOG "Japanese voices") ---------------------------

    async void BrowseJpIso_Click(object? sender, RoutedEventArgs e)
    {
        if (await PickFile("Your Gensou Suikoden V (Japanese) disc image", "Disc image (*.iso)", "*.iso", "*.ISO") is { } file)
        {
            JpIsoBox.Text = file;
            JpVoices.IsChecked = true;
        }
    }

    // The Japanese disc for the build script, or null.
    string? JapaneseIsoArgument()
    {
        var iso = (JpIsoBox.Text ?? "").Trim().Trim('"');
        return JpVoices.IsChecked == true && iso.Length > 0 ? iso : null;
    }

    // --- 4. Build ----------------------------------------------------------------------------------

    // What would make the build stop on the way: checked here, before minutes of building.
    string? OptionsProblem()
    {
        var card = (CardBox.Text ?? "").Trim().Trim('"');
        if (ImportSaves.IsChecked == true && !File.Exists(card))
            return card.Length == 0
                ? "Choose the PCSX2 memory card to import saves from, or untick the import."
                : $"The memory card was not found: {card}. Choose it with Browse, or untick the import.";
        var jp = (JpIsoBox.Text ?? "").Trim().Trim('"');
        if (JpVoices.IsChecked == true && !File.Exists(jp))
            return jp.Length == 0
                ? "Choose your Japanese disc image for the voices, or untick them."
                : $"The Japanese disc image was not found: {jp}. Choose it with Browse, or untick the voices.";
        if (HdInstall.IsChecked == true && !HdInstalled && HdArchive.IsChecked == true)
        {
            if (hdPackFile.Length == 0)
                return "Choose the HD texture pack archive with Browse, pick the download, or untick the pack.";
            if (!File.Exists(hdPackFile))
                return $"The HD texture pack archive was not found: {hdPackFile}. Choose it with Browse, pick the download, or untick the pack.";
        }
        return null;
    }

    async void Build_Click(object? sender, RoutedEventArgs e)
    {
        if (OptionsProblem() is { } problem)
        {
            OptionsError.Text = problem;
            Shot("3-options-refused");
            return;
        }
        OptionsError.Text = "";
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
            await Dialog.Show(this, "The picture settings could not be saved: " + ex.Message);
        }
        ShowPage(3);
        _ = RunBuild();
    }

    // After a failed or stopped build: back to the options (a wrong memory card or disc can be fixed
    // there), not the same build again. Finished steps are kept, so the next build carries on.
    void Retry_Click(object? sender, RoutedEventArgs e) => ShowPage(2);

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
        // (the build script installs the pack just before the game build; downloading ~460 MB takes a few minutes)
        if (HdPackArgument() is { } hdSource)
            phases.Insert(phases.Count - 1, new() { Label = "Installing the HD texture pack", Ids = new[] { "hdpack" }, Seconds = hdSource == "default" ? 180 : 60 });
        if (JapaneseIsoArgument() != null)
            phases.Insert(phases.Count - 1, new() { Label = "Building the Japanese voices", Ids = new[] { "voices" }, Seconds = 90 });
        BuildSteps.Children.Clear();
        foreach (var phase in phases)
            BuildSteps.Children.Add(PhaseRow(phase));
        logLines.Clear();
        BuildLog.Text = "";
        BuildError.Text = "";
        BuildRetry.IsVisible = false;
        BuildStop.IsVisible = true;
        BuildBar.Value = 0;
        current = null;
        currentFraction = 0;
        stopping = false;
        buildStarted = DateTime.Now;
        clock.Start();
        var card = (CardBox.Text ?? "").Trim().Trim('"');
        var options = new SetupOptions
        {
            Iso = isoPath,
            Jobs = jobs,
            ImportCard = ImportSaves.IsChecked == true && card.Length > 0 ? card : null,
            InstallPrerequisites = needsInstall && P.CanInstallPrerequisites,
            HdPack = HdPackArgument(),
            JapaneseIso = JapaneseIsoArgument(),
        };
        string? failure = null;
        // Every line of this run also goes to logs/setup-<date>.log ("Collect logs").
        Directory.CreateDirectory(LogCollector.LogsFolder);
        using var logFile = new StreamWriter(System.IO.Path.Combine(LogCollector.LogsFolder, $"setup-{DateTime.Now:yyyy-MM-dd_HH-mm-ss}.log"));
        logFile.WriteLine($"Falena Reborn Setup: {string.Join(" ", P.SetupArguments(options))}");
        var (code, _) = await RunScript(options, line =>
        {
            logFile.WriteLine(line);
            if (line.StartsWith("@@STEP ", StringComparison.Ordinal))
                StartPhase(line[7..].Trim());
            else if (line.StartsWith("@@FAIL ", StringComparison.Ordinal))
                failure = line[7..].Trim();
            else
            {
                var m = Regex.Match(line, @"^\[(\d+)/(\d+)\]");
                // (never backwards: build-linux.sh runs ninja more than once in a step)
                if (m.Success && current != null)
                    currentFraction = Math.Max(currentFraction, double.Parse(m.Groups[1].Value) / Math.Max(1, double.Parse(m.Groups[2].Value)));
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
        BuildStop.IsVisible = false;
        BuildRetry.IsVisible = true;
        BuildLeft.Text = ""; // (no countdown once stopped)
        BuildError.Text = stopping ? "Stopped. Setup carries on where it stopped next time."
            : failure ?? $"Setup stopped with an error (exit code {code}). The details are above.";
        Shot("4-build-error");
    }

    Control PhaseRow(Phase phase)
    {
        var grid = new Grid { Margin = new Thickness(0, 5, 0, 5) };
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(28) });
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        phase.Icon = new Border { Width = 16, Height = 16, CornerRadius = new CornerRadius(8), BorderThickness = new Thickness(2), BorderBrush = R("Field"), HorizontalAlignment = HorizontalAlignment.Left };
        grid.Children.Add(phase.Icon);
        phase.Text = new TextBlock { Text = phase.Label, Foreground = R("Faint") };
        Grid.SetColumn(phase.Text, 1);
        grid.Children.Add(phase.Text);
        phase.Time = new TextBlock { Text = "waiting", FontSize = 12, Foreground = Rgb(0x8D, 0x98, 0xA1) };
        Grid.SetColumn(phase.Time, 2);
        grid.Children.Add(phase.Time);
        return grid;
    }

    void StartPhase(string id)
    {
        var next = phases.FirstOrDefault(p => p.Ids.Contains(id));
        if (next == null || next == current)
            return; // (an overlay after another one: same phase)
        // Steps before it are done (the build script skips finished ones without a line).
        foreach (var phase in phases.TakeWhile(p => p != next))
            MarkDone(phase);
        current = next;
        currentFraction = 0;
        next.Started = DateTime.Now;
        if (next.Icon is Border icon)
            icon.BorderBrush = R("Gold");
        next.Text!.Foreground = R("Bright");
        next.Text.FontWeight = FontWeight.SemiBold;
        BuildCurrent.Text = next.Label;
    }

    void MarkDone(Phase phase)
    {
        if (phase.Done)
            return;
        phase.Done = true;
        var grid = (Grid)phase.Icon!.Parent!;
        grid.Children.Remove(phase.Icon);
        grid.Children.Add(Tick(18, R("Good")));
        phase.Text!.Foreground = R("Muted");
        phase.Text.FontWeight = FontWeight.Normal;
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
            return; // (the build script's lines for this window)
        logLines.Enqueue(line);
        while (logLines.Count > 200)
            logLines.Dequeue();
        BuildLog.Text = string.Join(Environment.NewLine, logLines);
        BuildLog.CaretIndex = BuildLog.Text.Length; // (scrolls to the end)
    }

    void Stop_Click(object? sender, RoutedEventArgs e)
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

    bool closeConfirmed;
    protected override async void OnClosing(WindowClosingEventArgs e)
    {
        base.OnClosing(e);
        if (closeConfirmed || setup is not { HasExited: false })
            return;
        // (the question is asked after this event: the window closes again once answered)
        e.Cancel = true;
        if (await Dialog.Ask(this, "Stop the build? Setup carries on where it stopped next time."))
        {
            Stop_Click(this, new RoutedEventArgs());
            closeConfirmed = true;
            Close();
        }
    }

    // The build script with FALENA_SETUP_MACHINE=1; every output line goes to onLine on the UI thread.
    async Task<(int Code, string Output)> RunScript(SetupOptions options, Action<string> onLine)
    {
        var info = P.ScriptStart(Paths.SetupScript, P.SetupArguments(options));
        info.WorkingDirectory = Paths.Root;
        info.Environment["FALENA_SETUP_MACHINE"] = "1";
        var process = new Process { StartInfo = info, EnableRaisingEvents = true };
        void Forward(string? text)
        {
            if (text != null)
                Dispatcher.UIThread.Invoke(() => onLine(text));
        }
        try
        {
            process.Start();
        }
        catch (Exception ex)
        {
            onLine($"@@FAIL {P.ScriptHostName} could not be started: " + ex.Message);
            return (-1, "");
        }
        if (options.Iso != null)
            setup = process;
        var pumps = Task.WhenAll(ProcessLines.Pump(process.StandardOutput.BaseStream, Forward), ProcessLines.Pump(process.StandardError.BaseStream, Forward));
        await process.WaitForExitAsync();
        await pumps;
        return (process.ExitCode, "");
    }

    // --- 5. Ready ----------------------------------------------------------------------------------

    void Play_Click(object? sender, RoutedEventArgs e)
    {
        var info = P.ScriptStart(Paths.PlayScript, Array.Empty<string>());
        info.WorkingDirectory = Paths.Root;
        // (the play script writes the game's output to logs/ itself; nothing here reads it)
        info.RedirectStandardOutput = info.RedirectStandardError = false;
        Process.Start(info)?.Dispose();
        WindowState = WindowState.Minimized;
    }

    void Saves_Click(object? sender, RoutedEventArgs e)
    {
        Directory.CreateDirectory(Paths.SavesFolder);
        P.Open(Paths.SavesFolder);
    }

    async void BrowseCard_Click(object? sender, RoutedEventArgs e)
    {
        if (await PickFile("Your PCSX2 memory card", "PCSX2 memory card (*.ps2)", "*.ps2") is { } file)
        {
            CardBox.Text = file;
            ImportSaves.IsChecked = true;
        }
    }

    void ChangeDisc_Click(object? sender, RoutedEventArgs e) => ShowPage(0);

    // "on your Desktop", or where the zip went when there is no Desktop folder
    static string WhereSaved(string zip) =>
        System.IO.Path.GetDirectoryName(zip) == Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory)
            ? $"{System.IO.Path.GetFileName(zip)} on your Desktop" : zip;

    void CollectLogs_Click(object? sender, RoutedEventArgs e)
    {
        try
        {
            var zip = LogCollector.Collect();
            LogsNote.Text = $"Saved: {WhereSaved(zip)}. Attach it to your bug report.";
            P.Reveal(zip);
        }
        catch (Exception ex)
        {
            LogsNote.Text = "The logs could not be collected: " + ex.Message;
        }
    }

    // "Report a problem": the logs zip (as Collect logs), then GitHub's bug report form
    // (.github/ISSUE_TEMPLATE/bug_report.yml) with its version and PC fields filled in.
    async void ReportProblem_Click(object? sender, RoutedEventArgs e)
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
            P.Open(url);
            if (zip != null)
            {
                LogsNote.Text = $"Saved: {WhereSaved(zip)}. Drag it into the report's Logs box in your browser.";
                P.Reveal(zip);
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
        var version = AppInfo.ShortVersion;
        return source == "v" + version ? version : $"{version} (source {(source.Length == 40 ? source[..10] : source)})";
    }

    // The system, graphics card and processor (the form's "PC" field).
    string PcText()
    {
        var card = gpu?.Best?.Name ?? gpu?.Gpus.FirstOrDefault()?.Name ?? "";
        return string.Join(", ", new[] { P.SystemName(), card, P.CpuName() }.Where(t => t.Length > 0));
    }

    void Notices_Click(object? sender, RoutedEventArgs e)
    {
        var notices = System.IO.Path.Combine(Paths.Root, "THIRD_PARTY_NOTICES.md");
        if (File.Exists(notices))
            P.OpenText(notices);
    }

    void Rebuild_Click(object? sender, RoutedEventArgs e) => ShowPage(1);

    // --- Japanese voices on the Ready page (tools/jp_voices.py; DEVLOG "Japanese voices") ---------
    // Built from the player's own Japanese disc in about 10 s; no rebuild of the game needed.

    static string VoicesArchive => System.IO.Path.Combine(Paths.LocalData, "voices", "ja", "GEN5_ADX.AFS");
    static bool VoicesBuilt => File.Exists(System.IO.Path.ChangeExtension(VoicesArchive, ".json")) && File.Exists(VoicesArchive);
    static bool VoicesOn => SettingsIni.Get("SUIKODEN_VOICES") == "ja";
    bool voicesBusy;

    void ShowVoices(string? message = null)
    {
        VoicesBuild.IsVisible = !VoicesBuilt;
        VoicesSwitch.IsVisible = VoicesBuilt;
        VoicesBuild.IsEnabled = VoicesSwitch.IsEnabled = !voicesBusy;
        VoicesSwitch.Content = VoicesOn ? "Switch to English voices" : "Switch to Japanese voices";
        ReadyVoices.Text = message ?? (!VoicesBuilt
            ? "From your own Gensou Suikoden V disc image (SLPM-66286): dialogue and movies, about 1.4 GB. The text stays English."
            : VoicesOn ? "Installed and on, movies included."
                       : "Installed, off: the game speaks English.");
    }

    async void VoicesBuild_Click(object? sender, RoutedEventArgs e)
    {
        if (await PickFile("Your Gensou Suikoden V (Japanese) disc image", "Disc image (*.iso)", "*.iso", "*.ISO") is { } file)
            await BuildVoices(file);
    }

    async Task BuildVoices(string iso)
    {
        var python = P.BuildPythons(Paths.Root).FirstOrDefault(File.Exists);
        if (python == null)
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
        foreach (var a in new[] { "-I", System.IO.Path.Combine(Paths.Root, "tools", "jp_voices.py"), "build", "--jp-iso", iso, "--out", VoicesArchive })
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
                var progress = Regex.Match(last, @"^\[(\d+)/(\d+)\]");
                // "[n/total] what": the movies first, then the dialogue archive.
                if (progress.Success)
                {
                    var shown = $"{last[progress.Length..].Trim()} ({100 * int.Parse(progress.Groups[1].Value) / Math.Max(1, int.Parse(progress.Groups[2].Value))}%)";
                    Dispatcher.UIThread.Post(() => ReadyVoices.Text = shown);
                }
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

    void VoicesSwitch_Click(object? sender, RoutedEventArgs e)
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
