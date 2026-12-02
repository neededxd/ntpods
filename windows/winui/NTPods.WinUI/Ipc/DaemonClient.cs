using System.Diagnostics;
using System.IO;
using System.IO.Pipes;
using System.Text;
using System.Threading.Channels;
using NTPods.WinUI.Services;

namespace NTPods.WinUI.Ipc;

/// IPC client to `ntpodsd` over the two one-directional named pipes:
///   * read State/Overlay/ConnectPrompt events from "NTPods-events" (In)
///   * write commands to "NTPods-cmds" (Out)
///
/// A single duplex pipe deadlocks a Windows sync handle, so the daemon keeps the
/// directions on separate pipes; we mirror that. Both directions run on their own
/// background task and reconnect (spawning the daemon if it isn't running), so a
/// stalled pipe never freezes the UI thread. Events are raised on a background
/// thread — subscribers must marshal to the UI via DispatcherQueue.
public sealed class DaemonClient : IDisposable
{
    private const string EventsPipe = "NTPods-events";
    private const string CommandsPipe = "NTPods-cmds";
    private const string DaemonExe = "ntpodsd.exe";

    // Raised on a background thread.
    public event Action<Snapshot>? SnapshotReceived;
    public event Action<string, string>? OverlayReceived;
    public event Action<string>? ConnectPromptReceived;
    public event Action<bool>? ConnectionChanged; // true = events pipe connected

    private readonly Channel<byte[]> _outgoing =
        Channel.CreateUnbounded<byte[]>(new UnboundedChannelOptions
        {
            SingleReader = false, // restart also drains stale commands
            SingleWriter = false,
        });

    private readonly CancellationTokenSource _cts = new();
    private bool _started;
    private volatile bool _restarting;
    private readonly SemaphoreSlim _restartGate = new(1, 1);
    private string _transport = AppSettings.ConnectionTransport;
    private string? _lastLaunchError;
    private int _flashBusy;
    public bool OwnsDongleFlashLease => Volatile.Read(ref _flashBusy) != 0;
    public bool DongleFlashInProgress => Volatile.Read(ref _flashBusy) != 0 || LatestSnapshot?.DongleFlashActive == true;
    public Snapshot? LatestSnapshot { get; private set; }
    public event Action? DongleFlashChanged;

    public string TransportPreference => _transport;

    /// Change transport without leaving commands queued for the previous device.
    /// Never kill a daemon holding driver handles: failure leaves the old choice intact.
    public async Task<bool> SetTransportAsync(string transport)
    {
        if (DongleFlashInProgress) return false;
        transport = ConnectionPreferences.Normalize(transport);
        await _restartGate.WaitAsync().ConfigureAwait(false);
        try
        {
            if (_transport == transport) return true;
            _restarting = true;
            while (_outgoing.Reader.TryRead(out _)) { }
            bool stopped = await Task.Run(ShutdownExistingDaemonCore).ConfigureAwait(false);
            if (!stopped) return false;
            _transport = transport;
            AppSettings.SetConnectionTransport(transport);
            _lastLaunchError = null;
            return true;
        }
        finally
        {
            while (_outgoing.Reader.TryRead(out _)) { }
            _restarting = false;
            _restartGate.Release();
        }
    }

    /// Start the two async pipe loops. They are launched directly (no Task.Run):
    /// each hits its first `await` at ConnectAsync almost immediately and then
    /// runs entirely on the thread pool via ConfigureAwait(false), so nothing
    /// blocks the caller or the UI thread. Both loops swallow their own
    /// exceptions, so the discarded tasks never fault unobserved.
    public void Start()
    {
        if (_started) return;
        _started = true;
        _ = ReadLoopAsync(_cts.Token);
        _ = WriteLoopAsync(_cts.Token);
    }

    // ---- Command helpers ---------------------------------------------------

    public void Send(object command)
    {
        if (_restarting) return;
        if (DongleFlashInProgress && command is not (BeginDongleFlashCmd or EndDongleFlashCmd or HelloCmd or GetStateCmd)) return;
        var bytes = Encoding.UTF8.GetBytes(Wire.ToLine(command));
        _outgoing.Writer.TryWrite(bytes);
    }

    public void SendHello() => Send(new HelloCmd());
    public void RequestState() => Send(new GetStateCmd());
    public void SetAnc(byte mode) => Send(new SetAncCmd { Mode = mode });
    public void SetMicMode(bool auto, bool manual) => Send(new SetMicModeCmd { Auto = auto, Manual = manual });
    public void SetFeature(byte feature, bool on) => Send(new SetFeatureCmd { Feature = feature, On = on });
    public void SetControl(byte id, byte value) => Send(new SetControlCmd { Id = id, Value = value });
    public void SetHearingAid(SetHearingAidCmd cmd) => Send(cmd);
    public void StepVolume(int delta) => Send(new StepVolumeCmd { Delta = delta });
    public void SetVolume(byte percent) => Send(new SetVolumeCmd { Percent = percent });
    public void SetMicGain(int db)
    {
        if (db is >= MicrophoneGain.MinimumDb and <= MicrophoneGain.MaximumDb)
            Send(new SetMicGainCmd { Db = db });
    }
    public void SetMicEffects(MicrophoneEffectsSettings settings)
    {
        if (MicrophoneEffects.IsValid(settings))
            Send(new SetMicEffectsCmd { MicEffects = settings });
    }
    public void ToggleMute() => Send(new ToggleMuteCmd());
    public void SetHeartRate(bool on) => Send(new SetHeartRateCmd { On = on });
    public void SetHeartRateOsc(bool on) => Send(new SetHeartRateOscCmd { On = on });
    public void PairAirPods(bool newDevice = false) => Send(new PairAirPodsCmd { NewDevice = newDevice });
    public void SetAutoConnect(bool on)
    {
        AppSettings.SetAutoConnect(on);
        Send(new SetAutoConnectCmd { On = on });
    }
    public void Connect() => Send(new ConnectCmd());
    public void Disconnect() => Send(new DisconnectCmd());
    public void RepairConnection() => Send(new RepairConnectionCmd());
    public void RebuildAudio() => Send(new RebuildAudioCmd());
    public void SetName(string name) => Send(new SetNameCmd { Name = name });
    public void Shutdown() => Send(new ShutdownCmd());

    public async Task BeginDongleFlashAsync()
    {
        if (_restarting || LatestSnapshot?.DongleFlashActive == true || Interlocked.CompareExchange(ref _flashBusy, 1, 0) != 0)
            throw new InvalidOperationException("Another connection operation is in progress.");
        DongleFlashChanged?.Invoke();
        var ready = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        void OnState(Snapshot state) { if (state.DongleFlashReady) ready.TrySetResult(); }
        SnapshotReceived += OnState;
        try
        {
            Send(new BeginDongleFlashCmd());
            await ready.Task.WaitAsync(TimeSpan.FromSeconds(15)).ConfigureAwait(false);
        }
        finally { SnapshotReceived -= OnState; }
    }

    public void EndDongleFlash(bool resume)
    {
        if (!OwnsDongleFlashLease) return;
        Send(new EndDongleFlashCmd { Resume = resume });
        Interlocked.Exchange(ref _flashBusy, 0);
        DongleFlashChanged?.Invoke();
    }

    // ---- Reader ------------------------------------------------------------

    private async Task ReadLoopAsync(CancellationToken ct)
    {
        while (!ct.IsCancellationRequested)
        {
            NamedPipeClientStream? pipe = null;
            try
            {
                if (_restarting) { await Task.Delay(100, ct).ConfigureAwait(false); continue; }
                pipe = new NamedPipeClientStream(".", EventsPipe, PipeDirection.In,
                    PipeOptions.Asynchronous);
                try
                {
                    await pipe.ConnectAsync(500, ct).ConfigureAwait(false);
                }
                catch (TimeoutException)
                {
                    // Daemon not up yet — launch it (it's a sibling exe) and retry.
                    if (!_restarting) TrySpawnDaemon();
                    await Task.Delay(500, ct).ConfigureAwait(false);
                    continue;
                }

                ConnectionChanged?.Invoke(true);

                // On (re)connect, announce ourselves and pull a fresh snapshot.
                SendHello();
                RequestState();

                using var reader = new StreamReader(pipe, Encoding.UTF8,
                    detectEncodingFromByteOrderMarks: false);
                string? line;
                while ((line = await reader.ReadLineAsync(ct).ConfigureAwait(false)) is not null)
                {
                    Dispatch(Wire.ParseEvent(line));
                }
            }
            catch (OperationCanceledException)
            {
                break;
            }
            catch (IOException)
            {
                // Pipe closed / daemon exited — fall through to reconnect.
            }
            catch (Exception)
            {
                // Never let the loop die; back off and retry.
            }
            finally
            {
                pipe?.Dispose();
                LatestSnapshot = null;
                ConnectionChanged?.Invoke(false);
                SnapshotReceived?.Invoke(new Snapshot
                {
                    ConnectionTransport = _transport == "auto" ? "" : _transport,
                    TransportStatus = _lastLaunchError ?? "Connecting to NTPods…",
                    HeartRateEnabled = false,
                    HeartRateState = "disabled",
                });
            }

            try { await Task.Delay(500, ct).ConfigureAwait(false); }
            catch (OperationCanceledException) { break; }
        }
    }

    private void Dispatch(DaemonEvent? ev)
    {
        switch (ev)
        {
            case DaemonEvent.State s:
                LatestSnapshot = s.Snapshot;
                SnapshotReceived?.Invoke(s.Snapshot);
                break;
            case DaemonEvent.Overlay o:
                OverlayReceived?.Invoke(o.Title, NTPods.WinUI.Services.OverlayText.Resolve(o.Body));
                break;
            case DaemonEvent.ConnectPrompt p:
                ConnectPromptReceived?.Invoke(p.Name);
                break;
        }
    }

    // ---- Writer ------------------------------------------------------------

    private async Task WriteLoopAsync(CancellationToken ct)
    {
        while (!ct.IsCancellationRequested)
        {
            NamedPipeClientStream? pipe = null;
            try
            {
                if (_restarting) { await Task.Delay(100, ct).ConfigureAwait(false); continue; }
                pipe = new NamedPipeClientStream(".", CommandsPipe, PipeDirection.Out,
                    PipeOptions.Asynchronous);
                try
                {
                    await pipe.ConnectAsync(500, ct).ConfigureAwait(false);
                }
                catch (TimeoutException)
                {
                    // The reader loop is responsible for spawning the daemon.
                    await Task.Delay(500, ct).ConfigureAwait(false);
                    continue;
                }

                // Drain the outgoing queue until the pipe breaks.
                while (!ct.IsCancellationRequested)
                {
                    var msg = await _outgoing.Reader.ReadAsync(ct).ConfigureAwait(false);
                    await pipe.WriteAsync(msg, ct).ConfigureAwait(false);
                    await pipe.FlushAsync(ct).ConfigureAwait(false);
                }
            }
            catch (OperationCanceledException)
            {
                break;
            }
            catch (IOException)
            {
                // Pipe broke — reconnect. (The in-flight message is lost, which
                // matches the tray's best-effort behaviour.)
            }
            catch (Exception)
            {
            }
            finally
            {
                pipe?.Dispose();
            }

            try { await Task.Delay(500, ct).ConfigureAwait(false); }
            catch (OperationCanceledException) { break; }
        }
    }

    // ---- Daemon launch -----------------------------------------------------

    /// If a `ntpodsd` is already running when this app starts (e.g. an orphan
    /// from a crashed or force-killed session), ask it to exit GRACEFULLY over the
    /// commands pipe and wait for it to go — so this app owns a single clean
    /// instance and the freshly-spawned daemon can open the driver. The daemon
    /// releases the exclusive AAP driver handle on Shutdown; we deliberately do
    /// NOT hard-kill a stuck one — a kill leaks that handle and sticks the devnode
    /// in Code 38 (CM_PROB_DRIVER_FAILED_PRIOR_UNLOAD), i.e. worse than leaving it
    /// for the single-instance mutex + a reboot to resolve. Best-effort and fully
    /// guarded: any failure just falls through to the normal connect/spawn path.
    public static void ShutdownExistingDaemon()
        => ShutdownExistingDaemonCore();

    private static bool ShutdownExistingDaemonCore()
    {
        Process[] existing;
        try { existing = Process.GetProcessesByName("ntpodsd"); }
        catch { return false; }
        if (existing.Length == 0) return true;

        try
        {
            using var pipe = new NamedPipeClientStream(".", CommandsPipe,
                PipeDirection.Out, PipeOptions.None);
            pipe.Connect(500);
            // Byte-identical to a normal command (Wire.ToLine carries the newline).
            var bytes = Encoding.UTF8.GetBytes(Wire.ToLine(new ShutdownCmd()));
            pipe.Write(bytes, 0, bytes.Length);
            pipe.Flush();
        }
        catch
        {
            // Couldn't reach it (stuck daemon) — leave it be; never hard-kill.
            foreach (var p in existing) p.Dispose();
            return false;
        }

        // Let it actually exit (releasing the driver) before we spawn a fresh one.
        bool stopped = true;
        foreach (var p in existing)
        {
            try { if (!p.WaitForExit(3000)) stopped = false; } catch { stopped = false; }
            p.Dispose();
        }
        return stopped;
    }

    private void TrySpawnDaemon()
    {
        try
        {
            var path = FindDaemon();
            if (path is null)
            {
                _lastLaunchError = "NTPods companion is missing. Run the app from its complete installation folder.";
                return;
            }
            var startInfo = new ProcessStartInfo
            {
                FileName = path,
                UseShellExecute = false,
                CreateNoWindow = true,
                WorkingDirectory = Path.GetDirectoryName(path)!,
            };
            startInfo.ArgumentList.Add("--transport");
            startInfo.ArgumentList.Add(_transport);
            startInfo.ArgumentList.Add("--auto-connect");
            startInfo.ArgumentList.Add(AppSettings.AutoConnect ? "true" : "false");
            Process.Start(startInfo)?.Dispose();
            _lastLaunchError = null;
        }
        catch (Exception ex)
        {
            _lastLaunchError = "Could not start NTPods: " + ex.Message;
        }
    }

    /// Locate ntpodsd.exe: next to us (the deployed layout has every exe in the
    /// same folder), else the standard install dir %LOCALAPPDATA%\NTPods — so a
    /// VS debug run (from bin\...) still finds and launches the installed daemon
    /// without needing the Rust tray to be up first.
    private static string? FindDaemon()
    {
        string[] candidates =
        {
            Path.Combine(AppContext.BaseDirectory, DaemonExe),
            // MSI layout: ntpodsd.exe sits one folder up, next to winui\.
            Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, "..", DaemonExe)),
            Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                "NTPods", DaemonExe),
        };
        foreach (var c in candidates)
            if (File.Exists(c)) return c;
        return null;
    }

    public void Dispose()
    {
        try { _cts.Cancel(); } catch { }
        _outgoing.Writer.TryComplete();
        _cts.Dispose();
    }
}
