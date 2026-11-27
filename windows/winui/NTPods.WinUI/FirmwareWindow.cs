using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using NTPods.WinUI.Ipc;
using NTPods.WinUI.Services;
using Windows.Graphics;

namespace NTPods.WinUI;

/// The wizard stays read-only until Flash. Only the helper may decide whether
/// the selected physical target is safe and whether programming succeeded.
public sealed class FirmwareWindow : Window
{
    private static FirmwareWindow? _current;
    private readonly DaemonClient _client;
    private PreparedFirmwareBundle? _bundle;
    private readonly TextBlock _heading = Text(24);
    private readonly TextBlock _intro = Text();
    private readonly TextBlock _version = Text();
    private readonly TextBlock _details = Text(12);
    private readonly Expander _detailsExpander = new() { HorizontalAlignment = HorizontalAlignment.Stretch };
    private readonly ComboBox _targets = new() { HorizontalAlignment = HorizontalAlignment.Stretch };
    private readonly TextBlock _review = Text();
    private readonly CheckBox _confirmSku = new();
    private readonly TextBlock _confirmSkuLabel = Text();
    private readonly TextBlock _help = Text(13);
    private readonly TextBlock _status = Text();
    private readonly TextBlock _busyHint = Text(13);
    private readonly ProgressBar _progress = new() { Minimum = 0, Maximum = 100, Visibility = Visibility.Collapsed };
    private readonly Button _refresh = new();
    private readonly Button _flash = new();
    private readonly Button _close = new();
    private readonly InfoBar _result = new() { IsClosable = false };
    private bool _working, _flashing, _closed;
    private DongleSetupProgress? _latestProgress;
    private int _progressQueued;

    public static void ShowCurrent(DaemonClient client)
    {
        _current ??= new FirmwareWindow(client);
        _current.AppWindow.Show();
        if (_current.AppWindow.Presenter is OverlappedPresenter presenter) presenter.Restore();
        _current.Activate();
    }
    private FirmwareWindow(DaemonClient client)
    {
        _client = client;
        AppWindow.Resize(new SizeInt32(760, 760));
        AppWindow.Changed += (window, args) =>
        {
            if (args.DidSizeChange && (window.Size.Width < 470 || window.Size.Height < 500))
                window.Resize(new SizeInt32(Math.Max(470, window.Size.Width), Math.Max(500, window.Size.Height)));
        };
        var panel = new StackPanel { Spacing = 16, Padding = new Thickness(24), RequestedTheme = AppSettings.Theme };
        panel.Children.Add(_heading); panel.Children.Add(_intro); panel.Children.Add(_version);
        _details.IsTextSelectionEnabled = true;
        _detailsExpander.Content = _details; panel.Children.Add(_detailsExpander);
        panel.Children.Add(_targets); panel.Children.Add(_review);
        _confirmSku.Content = _confirmSkuLabel; panel.Children.Add(_confirmSku); panel.Children.Add(_help);
        panel.Children.Add(_status); panel.Children.Add(_progress); panel.Children.Add(_busyHint); panel.Children.Add(_result);
        var buttons = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
        buttons.Children.Add(_refresh); buttons.Children.Add(_flash); buttons.Children.Add(_close); panel.Children.Add(buttons);
        Content = new ScrollViewer { Content = panel, HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled,
            Background = (Brush)Application.Current.Resources["ApplicationPageBackgroundThemeBrush"] };
        _targets.SelectionChanged += (_, _) => { _confirmSku.IsChecked = false; UpdateSelection(); };
        _confirmSku.Checked += (_, _) => UpdateSelection();
        _confirmSku.Unchecked += (_, _) => UpdateSelection();
        _refresh.Click += async (_, _) => await InspectAsync();
        _flash.Click += async (_, _) => await FlashAsync();
        _close.Click += (_, _) => { if (!_flashing) Close(); };
        AppWindow.Closing += (_, args) => { if (_flashing) { args.Cancel = true; _busyHint.Text = L("Firmware_Busy"); } };
        Closed += (_, _) =>
        {
            _closed = true;
            Loc.Instance.PropertyChanged -= LanguageChanged;
            if (ReferenceEquals(_current, this)) _current = null;
        };
        Loc.Instance.PropertyChanged += LanguageChanged;
        Localize();
        _ = InspectAsync();
    }
    private static TextBlock Text(double size = 14) => new() { TextWrapping = TextWrapping.Wrap, FontSize = size };
    private static string L(string key, params object[] args) => Services.Localize.Get(key, args);
    private void LanguageChanged(object? sender, System.ComponentModel.PropertyChangedEventArgs args)
        => DispatcherQueue.TryEnqueue(() => { if (!_closed) Localize(); });
    private void Localize()
    {
        Title = "NTPods — " + L("Firmware_Open");
        _heading.Text = L("Firmware_Open"); _intro.Text = L("Firmware_Intro");
        _detailsExpander.Header = L("Firmware_Details"); _targets.Header = L("Firmware_Target");
        _help.Text = L("Firmware_Help");
        _confirmSkuLabel.Text = L("Firmware_ConfirmSku");
        _refresh.Content = L("Firmware_Refresh"); _flash.Content = L("Firmware_Flash"); _close.Content = L("Firmware_Close");
        if (_bundle is { } bundle)
        {
            _version.Text = L("Firmware_Bundled", bundle.Manifest.Version);
            _details.Text = $"{bundle.Manifest.Board}\nSHA-256: {bundle.Manifest.Firmware.Sha256}\n{bundle.Manifest.Firmware.Bytes:N0} bytes";
        }
        _busyHint.Text = _flashing ? L("Firmware_Busy") : "";
        UpdateSelection();
    }
    private void UpdateSelection()
    {
        var target = _targets.SelectedItem as DongleSetupTarget;
        bool needsSku = target?.Mode == "factory";
        _confirmSku.Visibility = needsSku ? Visibility.Visible : Visibility.Collapsed;
        _confirmSku.IsEnabled = !_working && !_flashing;
        _flash.IsEnabled = !_working && !_flashing && !_client.DongleFlashInProgress
            && target?.CanFlash == true && _bundle is not null && (!needsSku || _confirmSku.IsChecked == true);
        _refresh.IsEnabled = !_working && !_flashing;
        _targets.IsEnabled = !_working && !_flashing;
        _close.IsEnabled = !_flashing;
        _review.Text = target is null ? L("Firmware_SelectHint")
            : target.CanFlash ? L("Firmware_Review", target.Serial, L(target.Mode switch { "factory" => "Firmware_Factory", "bootloader" => "Firmware_Recovery", _ => "Firmware_Existing" }), _bundle?.Manifest.Version ?? "—")
            : target.Reason;
    }
    private async Task InspectAsync()
    {
        if (_working || _flashing) return;
        _working = true; _result.IsOpen = false; _targets.Items.Clear(); UpdateSelection();
        _progress.Visibility = Visibility.Visible; _progress.IsIndeterminate = true;
        _status.Text = L("Firmware_Inspecting");
        try
        {
            var bundle = await FirmwareBundle.PrepareEmbeddedAsync();
            var inspection = await DongleSetupHelper.InspectAsync(bundle);
            if (_closed) return;
            _bundle = bundle;
            foreach (var target in inspection.Targets) _targets.Items.Add(target);
            if (inspection.Targets.Count == 1) _targets.SelectedIndex = 0;
            _status.Text = inspection.Targets.Count == 0 ? L("Firmware_NoTarget") : inspection.Message;
            Localize();
        }
        catch (Exception ex) { if (!_closed) ShowError(ex.Message); }
        finally
        {
            _working = false;
            if (!_closed) { _progress.Visibility = Visibility.Collapsed; UpdateSelection(); }
        }
    }
    private async Task FlashAsync()
    {
        if (_working || _flashing || _client.DongleFlashInProgress || _bundle is not { } bundle
            || _targets.SelectedItem is not DongleSetupTarget { CanFlash: true } target
            || (target.Mode == "factory" && _confirmSku.IsChecked != true)) return;
        _flashing = true; _result.IsOpen = false;
        _progress.Visibility = Visibility.Visible; _progress.IsIndeterminate = true;
        _busyHint.Text = L("Firmware_Busy"); _status.Text = L("Firmware_Preparing"); UpdateSelection();
        bool wasConnected = _client.LatestSnapshot?.Connected == true;
        bool success = false, leaseAttempted = false;
        try
        {
            // Expensive integrity checks precede the backend maintenance lease.
            await Task.Run(() => FirmwareBundle.ValidateCache(bundle.Directory, bundle.Manifest));
            leaseAttempted = true;
            await _client.BeginDongleFlashAsync();
            var result = await DongleSetupHelper.FlashAsync(bundle, target, ReportProgress);
            success = result.Success;
            _result.Title = L(success ? "Firmware_Success" : "Firmware_Error");
            _result.Message = result.Message + (string.IsNullOrWhiteSpace(result.BackupPath) ? "" : "\n" + L("Firmware_Backup", result.BackupPath));
            _result.Severity = success ? InfoBarSeverity.Success : InfoBarSeverity.Error;
            _result.IsOpen = true;
            _progress.IsIndeterminate = false; _progress.Value = success ? 100 : 0;
            _status.Text = L(success ? "Firmware_Done" : "Firmware_RetryHint");
        }
        catch (Exception ex) { ShowError(ex.Message); _progress.IsIndeterminate = false; }
        finally
        {
            // FlashAsync only returns after the helper exits, including protocol
            // failure. Releasing the lease while it is alive would race hardware.
            if (leaseAttempted) _client.EndDongleFlash(success || wasConnected);
            _flashing = false; _busyHint.Text = "";
            _targets.Items.Clear(); // require fresh physical inspection for retry
            UpdateSelection();
        }
    }
    private void ShowError(string message)
    {
        _result.Title = L("Firmware_Error"); _result.Message = message;
        _result.Severity = InfoBarSeverity.Error; _result.IsOpen = true;
        _status.Text = L("Firmware_RetryHint");
    }
    private void ReportProgress(DongleSetupProgress progress)
    {
        Volatile.Write(ref _latestProgress, progress);
        if (Interlocked.Exchange(ref _progressQueued, 1) != 0) return;
        if (!DispatcherQueue.TryEnqueue(() =>
        {
            Interlocked.Exchange(ref _progressQueued, 0);
            if (_closed || !_flashing || Volatile.Read(ref _latestProgress) is not { } update) return;
            _status.Text = update.Message;
            _progress.IsIndeterminate = update.TotalBytes == 0;
            if (update.TotalBytes > 0) _progress.Value = Math.Clamp(100.0 * update.CompletedBytes / update.TotalBytes, 0, 99);
        })) Interlocked.Exchange(ref _progressQueued, 0);
    }
}
