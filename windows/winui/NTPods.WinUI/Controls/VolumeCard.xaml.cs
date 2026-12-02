using NTPods.WinUI.Ipc;
using NTPods.WinUI.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;

namespace NTPods.WinUI.Controls;

/// Volume slider + mute. The slider is bidirectional, so pushing a snapshot value
/// into it must not echo back to the daemon as a SetVolume — two guards prevent the
/// feedback loop (assigning Slider.Value fires ValueChanged synchronously).
public sealed partial class VolumeCard : UserControl
{
    public DaemonClient? Client { get; set; }

    // Set while a snapshot is being applied to any control in this card.
    private bool _applying;

    // Extra guard specifically for the slider: assigning Slider.Value fires
    // ValueChanged synchronously and must never be echoed back as a SetVolume.
    private bool _suppressVolume;
    private bool _micGainEditable;
    private int? _pendingMicGain;
    private int? _awaitingMicGain;
    private long _micGainAckUntil;
    private readonly DispatcherTimer _micGainTimer = new() { Interval = TimeSpan.FromMilliseconds(150) };

    public VolumeCard()
    {
        InitializeComponent();
        _micGainTimer.Tick += (_, _) => FlushMicGain();
        Unloaded += (_, _) => FlushMicGain();
    }

    /// Render the slider / mute state from a daemon Snapshot.
    public void Update(Snapshot s)
    {
        _applying = true;
        try
        {
            _suppressVolume = true;
            VolumeSlider.Value = s.Volume;
            _suppressVolume = false;
            VolumeText.Text = s.Muted ? Localize.Get("Volume_Muted") : $"{s.Volume}%";
            MuteToggle.IsChecked = s.Muted;
            VolumeSlider.IsEnabled = s.Connected;
            MuteToggle.IsEnabled = s.Connected;
            HardwareVolumeSection.Visibility = HardwareVolumeReading.Visible(s) ? Visibility.Visible : Visibility.Collapsed;
            var raw = HardwareVolumeReading.Raw(s);
            HardwareVolumeText.Text = raw is byte value ? $"{HardwareVolumeReading.Percent(value)}% · {value}/127" : "--";
            HardwareVolumeBar.Value = raw ?? 0;
            HardwareVolumeBar.Visibility = raw.HasValue ? Visibility.Visible : Visibility.Collapsed;
            HardwareVolumeStatus.Text = Localize.Get(HardwareVolumeReading.StatusKey(s));
            MicGainSection.Visibility = MicrophoneGain.Visible(s) ? Visibility.Visible : Visibility.Collapsed;
            _micGainEditable = MicrophoneGain.Editable(s) && Client?.DongleFlashInProgress != true;
            MicGainSlider.IsEnabled = _micGainEditable;
            var micGain = MicrophoneGain.Value(s);
            if (!_micGainEditable)
            {
                _micGainTimer.Stop();
                _pendingMicGain = null;
                _awaitingMicGain = null;
            }
            if (_awaitingMicGain == micGain || Environment.TickCount64 >= _micGainAckUntil)
                _awaitingMicGain = null;
            // Hold the submitted value until acknowledged, including snapshots
            // already queued before the debounce timer sent the new gain.
            if (_pendingMicGain is null && _awaitingMicGain is null)
            {
                MicGainSlider.Value = micGain ?? 0;
                MicGainText.Text = micGain is int db ? MicrophoneGain.Format(db) : "--";
            }
            MicGainHint.Text = Localize.Get(micGain.HasValue ? "MicGain_Hint" : "MicGain_Unavailable");
            MicProcessing.Client = Client;
            MicProcessing.Update(s);
        }
        finally
        {
            _applying = false;
        }
    }

    private void Volume_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_applying || _suppressVolume) return;
        Client?.SetVolume((byte)e.NewValue);
    }

    private void Mute_Click(object sender, RoutedEventArgs e) => Client?.ToggleMute();

    private void MicGain_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_applying || !_micGainEditable) return;
        int db = (int)Math.Round(e.NewValue);
        MicGainText.Text = MicrophoneGain.Format(db);
        _pendingMicGain = db;
        // Coalesce to a bounded live cadence, including continuous drags.
        if (!_micGainTimer.IsEnabled) _micGainTimer.Start();
    }

    private void FlushMicGain()
    {
        _micGainTimer.Stop();
        if (_micGainEditable && _pendingMicGain is int db && Client is not null)
        {
            _awaitingMicGain = db;
            _micGainAckUntil = Environment.TickCount64 + 5000;
            Client.SetMicGain(db);
        }
        _pendingMicGain = null;
    }

    public void SetPageActive(bool active)
    {
        if (!active) FlushMicGain();
        MicProcessing.SetPageActive(active);
    }

    public Task StopMonitoringAsync() => MicProcessing.StopMonitoringAsync();

    public void DaemonDisconnected()
    {
        _micGainEditable = false;
        _pendingMicGain = _awaitingMicGain = null;
        _micGainTimer.Stop();
        MicGainSlider.IsEnabled = false;
        MicProcessing.DaemonDisconnected();
    }
}
