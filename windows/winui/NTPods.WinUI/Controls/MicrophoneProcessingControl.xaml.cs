using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using NTPods.WinUI.Ipc;
using NTPods.WinUI.Services;

namespace NTPods.WinUI.Controls;

public sealed partial class MicrophoneProcessingControl : UserControl
{
    public DaemonClient? Client { get; set; }
    private bool _applying = true;
    private bool _editable;
    private MicrophoneEffectsSettings? _displayed, _remote, _awaiting;
    private bool _pendingEdit;
    private long _sendAfter, _ackUntil;
    private readonly DispatcherTimer _settingsTimer = new() { Interval = TimeSpan.FromMilliseconds(50) };
    private readonly DispatcherTimer _meterTimer = new() { Interval = TimeSpan.FromMilliseconds(50) };
    private bool _monitorAllowed, _monitorRequested;
    private bool _pageActive = true;
    private MicrophoneMonitor? _monitor;
    private bool _monitorStarted;
    private Task _monitorWork = Task.CompletedTask;
    private long _monitorGeneration;
    private double _latestPeak;
    private long _latestPeakAt;
    private string? _monitorError;
    private string _monitorUnavailableKey = "MicEffects_MonitorUnavailable";

    public MicrophoneProcessingControl()
    {
        InitializeComponent();
        _applying = false;
        _settingsTimer.Tick += (_, _) => CheckSettings();
        _meterTimer.Tick += (_, _) => MonitorMeter.Value = Environment.TickCount64 - Volatile.Read(ref _latestPeakAt) > 250
            ? 0 : Math.Clamp(Interlocked.CompareExchange(ref _latestPeak, 0, 0), 0, 1) * 100;
        Loaded += (_, _) => { if (_pendingEdit || _awaiting is not null) _settingsTimer.Start(); };
        Unloaded += async (_, _) =>
        {
            FlushSettings();
            _settingsTimer.Stop();
            await StopMonitoringAsync();
        };
    }

    public void Update(Snapshot snapshot)
    {
        _remote = MicrophoneEffects.Value(snapshot);
        _editable = MicrophoneEffects.Editable(snapshot) && Client?.DongleFlashInProgress != true;
        EffectsSection.Visibility = MicrophoneEffects.Visible(snapshot) ? Visibility.Visible : Visibility.Collapsed;
        MonitorSection.Visibility = MicrophoneGain.Visible(snapshot) ? Visibility.Visible : Visibility.Collapsed;
        bool connectionReady = MicrophoneGain.Editable(snapshot) && snapshot.Connected && snapshot.MicAvailable
            && !snapshot.LinkStale && Client?.DongleFlashInProgress != true;
        bool microphoneEnabled = snapshot.AutoMode || snapshot.MicRecording;
        _monitorAllowed = connectionReady && microphoneEnabled;
        _monitorUnavailableKey = connectionReady && !microphoneEnabled
            ? "MicEffects_MonitorEnableMic" : "MicEffects_MonitorUnavailable";
        if (!_editable)
        {
            _pendingEdit = false;
            _awaiting = null;
            _settingsTimer.Stop();
            SettingsStatus.Visibility = Visibility.Collapsed;
        }
        // Keep the latest local edit visible until the host acknowledges that
        // exact atomic settings record. Older status frames cannot move sliders.
        if (!_pendingEdit && _awaiting is not null && _remote == _awaiting)
        {
            _awaiting = null;
            _settingsTimer.Stop();
            SettingsStatus.Visibility = Visibility.Collapsed;
        }
        if (!_pendingEdit && _awaiting is null) _displayed = _remote;
        RenderSettings();
        CheckSettings();
        if (!_monitorAllowed)
        {
            _monitorError = null;
            _ = StopMonitoringAsync();
        }
        RenderMonitor();
    }

    public void SetPageActive(bool active)
    {
        _pageActive = active;
        if (!active)
        {
            FlushSettings();
            _ = StopMonitoringAsync();
        }
        RenderMonitor();
    }

    public void DaemonDisconnected()
    {
        _editable = _monitorAllowed = false;
        _monitorUnavailableKey = "MicEffects_MonitorUnavailable";
        _monitorError = null;
        _pendingEdit = false;
        _awaiting = null;
        _settingsTimer.Stop();
        RenderSettings();
        _ = StopMonitoringAsync();
    }

    private void RenderSettings()
    {
        _applying = true;
        try
        {
            var value = _displayed ?? new MicrophoneEffectsSettings();
            LowCutSlider.Value = value.LowCutHz;
            LowCutText.Text = _displayed is null ? "--" : value.LowCutHz == 0 ? Localize.Get("MicEffects_Off") : $"{value.LowCutHz} Hz";
            CompressorToggle.IsOn = value.Compressor;
            ThresholdSlider.Value = value.ThresholdDb;
            ThresholdText.Text = _displayed is null ? "--" : $"{value.ThresholdDb} dB";
            RatioSlider.Value = value.Ratio;
            RatioText.Text = _displayed is null ? "--" : $"{value.Ratio}:1";
            IsolationToggle.IsOn = value.Isolation;
            LowCutSlider.IsEnabled = CompressorToggle.IsEnabled = IsolationToggle.IsEnabled = _editable;
            ThresholdSlider.IsEnabled = RatioSlider.IsEnabled = _editable && value.Compressor;
        }
        finally { _applying = false; }
    }

    private void Edit(MicrophoneEffectsSettings settings)
    {
        if (_applying || !_editable || !MicrophoneEffects.IsValid(settings)) return;
        if (_displayed == settings) return;
        _displayed = settings;
        // A continuous drag still updates the live signal at most once per
        // 150 ms; edits within that interval replace the pending value.
        if (!_pendingEdit) _sendAfter = Environment.TickCount64 + 150;
        _pendingEdit = true;
        SettingsStatus.Text = Localize.Get("MicEffects_Applying");
        SettingsStatus.Visibility = Visibility.Visible;
        RenderSettings();
        _settingsTimer.Start();
    }

    private void LowCut_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    { if (!_applying && _displayed is { } settings) Edit(settings with { LowCutHz = (int)Math.Round(e.NewValue) }); }
    private void Threshold_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    { if (!_applying && _displayed is { } settings) Edit(settings with { ThresholdDb = (int)Math.Round(e.NewValue) }); }
    private void Ratio_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    { if (!_applying && _displayed is { } settings) Edit(settings with { Ratio = (int)Math.Round(e.NewValue) }); }
    private void Compressor_Toggled(object sender, RoutedEventArgs e)
    { if (!_applying && _displayed is { } settings) Edit(settings with { Compressor = CompressorToggle.IsOn }); }
    private void Isolation_Toggled(object sender, RoutedEventArgs e)
    { if (!_applying && _displayed is { } settings) Edit(settings with { Isolation = IsolationToggle.IsOn }); }

    private void FlushSettings()
    {
        if (!_pendingEdit) return;
        _pendingEdit = false;
        if (!_editable || Client is null || _displayed is null) return;
        _awaiting = _displayed;
        _ackUntil = Environment.TickCount64 + 5000;
        Client.SetMicEffects(_displayed);
    }

    private void CheckSettings()
    {
        if (_pendingEdit && Environment.TickCount64 >= _sendAfter) FlushSettings();
        if (!_pendingEdit && _awaiting is not null && Environment.TickCount64 >= _ackUntil)
        {
            _awaiting = null;
            _displayed = _remote;
            SettingsStatus.Text = Localize.Get("MicEffects_Unconfirmed");
            SettingsStatus.Visibility = Visibility.Visible;
            RenderSettings();
        }
        if (!_pendingEdit && _awaiting is null) _settingsTimer.Stop();
    }

    private void Monitor_Toggled(object sender, RoutedEventArgs e)
    {
        if (_applying) return;
        _monitorRequested = MonitorToggle.IsOn && CanMonitor;
        _monitorError = null;
        RenderMonitor();
        _ = ReconcileMonitoring();
    }

    private bool CanMonitor => _monitorAllowed && _pageActive && IsLoaded;

    public Task StopMonitoringAsync()
    {
        _monitorRequested = false;
        RenderMonitor();
        return ReconcileMonitoring();
    }

    private Task ReconcileMonitoring()
    {
        if (_monitorWork.IsCompleted) _monitorWork = ReconcileMonitoringAsync();
        return _monitorWork;
    }

    private async Task ReconcileMonitoringAsync()
    {
        while (true)
        {
            if (_monitorRequested && CanMonitor)
            {
                if (_monitor is not null) break;
                var monitor = new MicrophoneMonitor();
                long generation = Interlocked.Increment(ref _monitorGeneration);
                _monitor = monitor;
                monitor.PeakChanged += peak =>
                {
                    if (Volatile.Read(ref _monitorGeneration) == generation && double.IsFinite(peak))
                    {
                        Interlocked.Exchange(ref _latestPeak, Math.Clamp(peak, 0, 1));
                        Volatile.Write(ref _latestPeakAt, Environment.TickCount64);
                    }
                };
                monitor.Failed += message => DispatcherQueue.TryEnqueue(() =>
                {
                    if (_monitorGeneration != generation) return;
                    _monitorError = Localize.Get("MicEffects_MonitorFailed", message);
                    _ = StopMonitoringAsync();
                });
                MonitorStatus.Text = Localize.Get("MicEffects_MonitorStarting");
                try
                {
                    await monitor.StartAsync();
                    _monitorStarted = true;
                    if (_monitorRequested && CanMonitor) _meterTimer.Start();
                }
                catch (Exception error)
                {
                    _monitorError = Localize.Get("MicEffects_MonitorFailed", error.Message);
                    _monitorRequested = false;
                }
            }
            else
            {
                _monitorRequested = false;
                var monitor = _monitor;
                if (monitor is null) break;
                _monitor = null;
                _monitorStarted = false;
                Interlocked.Increment(ref _monitorGeneration);
                _meterTimer.Stop();
                Interlocked.Exchange(ref _latestPeak, 0);
                MonitorMeter.Value = 0;
                MonitorStatus.Text = Localize.Get("MicEffects_MonitorStopping");
                try { await monitor.StopAsync(); }
                catch (Exception error) { _monitorError = Localize.Get("MicEffects_MonitorFailed", error.Message); }
            }
        }
        RenderMonitor();
    }

    private void RenderMonitor()
    {
        _applying = true;
        try
        {
            MonitorToggle.IsOn = _monitorRequested;
            MonitorToggle.IsEnabled = CanMonitor;
            MonitorStatus.Text = _monitorError ?? Localize.Get(_monitorRequested
                ? (_monitorStarted ? "MicEffects_MonitorLive" : "MicEffects_MonitorStarting")
                : (_monitorAllowed ? "MicEffects_MonitorOff" : _monitorUnavailableKey));
        }
        finally { _applying = false; }
    }
}
