using System;
using NTPods.WinUI.Ipc;
using NTPods.WinUI.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace NTPods.WinUI.Pages;

/// The settings view: theme picker, default front-end switch, refresh, and About.
/// Theme changes are surfaced to the host (which owns the themed root) via the
/// ThemeChanged event; everything else is self-contained.
public sealed partial class SettingsPage : UserControl
{
    /// The daemon client, used by "Refresh state".
    public DaemonClient? Client { get; set; }

    /// Raised when the user picks a theme. The host applies it to the window root.
    public event Action<ElementTheme>? ThemeChanged;

    /// Raised when the experimental opt-in changes, so the host can refresh the
    /// DevicePage experimental-card visibility live.
    public event Action? ExperimentalVisibilityChanged;

    private bool _applyingLang;
    private bool _applyingStartup;
    private bool _applyingTransport = true;
    private bool _applyingAutoConnect = true;
    private string? _bundledFirmwareVersion;

    public SettingsPage()
    {
        InitializeComponent();

        // Reflect the current "run at Windows login" state without firing the toggle.
        _applyingStartup = true;
        StartupSetting.IsOn = StartupService.IsEnabled();
        _applyingStartup = false;

        // App version in the About card (for bug reports).
        try
        {
            var v = System.Reflection.Assembly.GetExecutingAssembly().GetName().Version;
            if (v is not null) VersionText.Text = $"v{v.Major}.{v.Minor}.{v.Build}";
        }
        catch { }

        InitLanguageCombo();
        SelectTransport(AppSettings.ConnectionTransport);
        AutoConnectSetting.IsOn = AppSettings.AutoConnect;
        _applyingAutoConnect = false;
        _applyingTransport = false;
        try { _bundledFirmwareVersion = FirmwareBundle.ReadEmbeddedManifest().Version; BundledFirmwareText.Text = Localize.Get("Firmware_Bundled", _bundledFirmwareVersion); }
        catch { BundledFirmwareText.Text = Localize.Get("Firmware_Unavailable"); }
    }

    private void SelectTransport(string transport)
    {
        foreach (var entry in TransportCombo.Items)
            if (entry is ComboBoxItem item && (string?)item.Tag == transport)
            {
                TransportCombo.SelectedItem = item;
                return;
            }
    }

    private void AutoConnect_Toggled(object sender, RoutedEventArgs e)
    {
        if (_applyingAutoConnect) return;
        Client?.SetAutoConnect(AutoConnectSetting.IsOn);
    }

    private void Debug_Click(object sender, RoutedEventArgs e) => DebugWindow.ShowCurrent();
    private void Firmware_Click(object sender, RoutedEventArgs e) { if (Client is { } client) FirmwareWindow.ShowCurrent(client); }
    public void SetFirmwareBusy(bool busy)
    {
        TransportCombo.IsEnabled = !busy;
        AutoConnectSetting.IsEnabled = !busy;
    }

    private async void Transport_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_applyingTransport || Client is null) return;
        var transport = (TransportCombo.SelectedItem as ComboBoxItem)?.Tag as string ?? "auto";
        TransportCombo.IsEnabled = false;
        try
        {
            TransportStatusText.Text = "Reconnecting…";
            if (!await Client.SetTransportAsync(transport))
            {
                SettingsInfoBar.Title = "Connection was not changed";
                SettingsInfoBar.Message = "The current companion did not exit cleanly. Quit NTPods, then reopen it and try again.";
                SettingsInfoBar.Severity = InfoBarSeverity.Warning;
                SettingsInfoBar.IsOpen = true;
            }
        }
        catch (Exception ex)
        {
            SettingsInfoBar.Title = "Could not change connection";
            SettingsInfoBar.Message = ex.Message;
            SettingsInfoBar.Severity = InfoBarSeverity.Error;
            SettingsInfoBar.IsOpen = true;
        }
        finally
        {
            _applyingTransport = true;
            SelectTransport(Client.TransportPreference);
            _applyingTransport = false;
            TransportCombo.IsEnabled = true;
        }
    }

    /// Select the persisted UI language on load, without firing the restart hint.
    private void InitLanguageCombo()
    {
        _applyingLang = true;
        try
        {
            var tag = AppSettings.LanguageTag;
            foreach (var obj in LanguageCombo.Items)
                if (obj is ComboBoxItem item && (string)(item.Tag ?? "") == tag)
                {
                    LanguageCombo.SelectedItem = item;
                    break;
                }
            if (LanguageCombo.SelectedItem is null) LanguageCombo.SelectedIndex = 0; // System
        }
        finally { _applyingLang = false; }
    }

    private void Language_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_applyingLang) return;
        var tag = (LanguageCombo.SelectedItem as ComboBoxItem)?.Tag as string ?? "";
        AppSettings.SetLanguageTag(tag);
        Loc.Instance.SetCulture(tag); // live — every {StaticResource Loc} binding re-fetches
    }

    /// Set the theme radio to the persisted choice on startup, without re-firing
    /// ThemeChanged (the host applies the saved theme itself).
    public void InitThemeSelector(int index)
    {
        if (index >= 0 && index <= 2) ThemeButtons.SelectedIndex = index;
    }

    /// Set the experimental toggle to the persisted value on startup (without
    /// re-firing the change event).
    public void InitExperimentalSetting() => ExperimentalSetting.IsOn = AppSettings.EnableExperimental;

    private void ExperimentalSetting_Toggled(object sender, RoutedEventArgs e)
    {
        AppSettings.SetEnableExperimental(ExperimentalSetting.IsOn); // persist across restarts
        ExperimentalVisibilityChanged?.Invoke();
    }

    private void StartupSetting_Toggled(object sender, RoutedEventArgs e)
    {
        if (_applyingStartup) return;
        StartupService.SetEnabled(StartupSetting.IsOn);
    }

    private void Theme_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        var index = ThemeButtons.SelectedIndex;
        AppSettings.SetThemeIndex(index); // persist across restarts
        ThemeChanged?.Invoke(index switch
        {
            1 => ElementTheme.Light,
            2 => ElementTheme.Dark,
            _ => ElementTheme.Default,
        });
    }

    /// Fill the (hidden-by-default) device-info card from the 0x1D metadata.
    public void UpdateDeviceInfo(Snapshot s)
    {
        BundledFirmwareText.Text = _bundledFirmwareVersion is { } version ? Localize.Get("Firmware_Bundled", version) : Localize.Get("Firmware_Unavailable");
        _applyingAutoConnect = true;
        AutoConnectSetting.IsOn = s.AutoConnect;
        _applyingAutoConnect = false;
        TransportStatusText.Text = s.TransportStatus;
        ModelText.Text = FriendlyModel(s.Model);
        FirmwareText.Text = string.IsNullOrWhiteSpace(s.Firmware) ? "—" : s.Firmware;
        SerialText.Text = string.IsNullOrWhiteSpace(s.Serial) ? "—" : s.Serial;
    }

    /// Map a known model number to a friendly name, else show the raw number.
    private static string FriendlyModel(string model) => model switch
    {
        "" => "—",
        "A3064" => "AirPods Pro 3 (A3064)",
        "A2968" or "A2931" or "A2699" => $"AirPods Pro 2 ({model})",
        "A2084" or "A2083" => $"AirPods Pro ({model})",
        _ => model,
    };

    // The device info (incl. serial) is covered by a frosted blur; the eye toggles it.
    private void RevealInfo_Toggled(object sender, RoutedEventArgs e)
    {
        if (InfoBlur is not null)
            InfoBlur.Visibility = RevealInfo.IsChecked == true ? Visibility.Collapsed : Visibility.Visible;
    }

}
