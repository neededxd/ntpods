using System.Runtime.InteropServices;
using System.Runtime.InteropServices.WindowsRuntime;
using Windows.Devices.Enumeration;
using Windows.Media;
using Windows.Media.Audio;
using Windows.Media.Capture;
using Windows.Media.Devices;
using Windows.Media.Render;

namespace NTPods.WinUI.Services;

/// Routes the same processed USB microphone that other Windows apps capture
/// back to the paired IF820 render endpoint for a live preview.
public sealed class MicrophoneMonitor
{
    private const string EndpointAssociation = "{B3F8FA53-0004-438E-9003-51A46E139BFC} 2";
    private const string Container = "System.Devices.ContainerId";
    private readonly SemaphoreSlim _lifecycle = new(1, 1);
    private readonly object _frameLock = new();
    private AudioGraph? _graph;
    private AudioFrameOutputNode? _meter;
    private readonly float[] _samples = new float[8192];
    private long _nextMeterTick;
    private int _failureReported;

    public event Action<double>? PeakChanged;
    public event Action<string>? Failed;

    private static async Task<DeviceInformation[]> EndpointsAsync(string selector)
    {
        var devices = await DeviceInformation.FindAllAsync(selector, new[] { EndpointAssociation, Container });
        return devices.Where(d => d.IsEnabled && d.Properties.TryGetValue(EndpointAssociation, out var value)
            && value is string association
            && association.Contains(@"USB\VID_CAFE&PID_4012&MI_04\", StringComparison.OrdinalIgnoreCase)).ToArray();
    }

    public async Task StartAsync()
    {
        await _lifecycle.WaitAsync();
        try
        {
            if (_graph is not null) return;
            var captures = await EndpointsAsync(MediaDevice.GetAudioCaptureSelector());
            var renders = await EndpointsAsync(MediaDevice.GetAudioRenderSelector());
            if (captures.Length != 1 || !captures[0].Properties.TryGetValue(Container, out var container) ||
                container is not Guid id || id == Guid.Empty)
                throw new InvalidOperationException("Connect one NTPods IF820 microphone to start monitoring.");
            var paired = renders.Where(d => d.Properties.TryGetValue(Container, out var c) && Equals(c, id)).ToArray();
            if (paired.Length != 1)
                throw new InvalidOperationException("The headphones for this IF820 microphone are unavailable.");

            var settings = new AudioGraphSettings(AudioRenderCategory.Media)
            {
                PrimaryRenderDevice = paired[0],
                QuantumSizeSelectionMode = QuantumSizeSelectionMode.LowestLatency
            };
            var result = await AudioGraph.CreateAsync(settings);
            if (result.Status != AudioGraphCreationStatus.Success)
                throw new InvalidOperationException($"Could not open the IF820 audio monitor ({result.Status}).");
            _graph = result.Graph;
            var output = await _graph.CreateDeviceOutputNodeAsync();
            if (output.Status != AudioDeviceNodeCreationStatus.Success)
                throw new InvalidOperationException($"Could not open the IF820 headphones ({output.Status}).");
            var input = await _graph.CreateDeviceInputNodeAsync(MediaCategory.Other, _graph.EncodingProperties, captures[0]);
            if (input.Status != AudioDeviceNodeCreationStatus.Success)
                throw new InvalidOperationException($"Could not open the IF820 microphone ({input.Status}).");
            _meter = _graph.CreateFrameOutputNode();
            input.DeviceInputNode.AddOutgoingConnection(_meter);
            input.DeviceInputNode.AddOutgoingConnection(output.DeviceOutputNode, 0.5);
            _nextMeterTick = 0;
            _failureReported = 0;
            _graph.QuantumStarted += OnQuantum;
            _graph.UnrecoverableErrorOccurred += OnDeviceError;
            _graph.Start();
        }
        catch
        {
            CloseGraph();
            throw;
        }
        finally { _lifecycle.Release(); }
    }

    public async Task StopAsync()
    {
        await _lifecycle.WaitAsync();
        try { CloseGraph(); }
        finally { _lifecycle.Release(); }
    }

    private void CloseGraph()
    {
        AudioGraph? graph;
        lock (_frameLock)
        {
            graph = _graph;
            _graph = null;
            _meter = null;
        }
        if (graph is null) return;
        graph.QuantumStarted -= OnQuantum;
        graph.UnrecoverableErrorOccurred -= OnDeviceError;
        graph.Dispose(); // The graph owns all three nodes.
    }

    private void OnDeviceError(AudioGraph sender, AudioGraphUnrecoverableErrorOccurredEventArgs args)
    {
        ReportFailure(sender, $"Microphone monitor stopped ({args.Error}).");
    }

    private void ReportFailure(AudioGraph sender, string message)
    {
        if (sender == _graph && Interlocked.Exchange(ref _failureReported, 1) == 0)
            Failed?.Invoke(message);
    }

    private void OnQuantum(AudioGraph sender, object args)
    {
        try
        {
            float peak = 0;
            lock (_frameLock)
            {
                long now = Environment.TickCount64;
                if (sender != _graph || _meter is null || now < _nextMeterTick) return;
                _nextMeterTick = now + 50;
                using var frame = _meter.GetFrame();
                using var buffer = frame.LockBuffer(AudioBufferAccessMode.Read);
                using var reference = buffer.CreateReference();
                if (WindowsRuntimeMarshal.TryGetDataUnsafe(reference, out var data, out var capacity))
                {
                    // AudioGraph exposes interleaved Float32. Use the allocated
                    // scratch space in chunks when several quanta accumulated.
                    int count = checked((int)(Math.Min(capacity, buffer.Length) / sizeof(float)));
                    for (int offset = 0; offset < count;)
                    {
                        int size = Math.Min(count - offset, _samples.Length);
                        Marshal.Copy(data + offset * sizeof(float), _samples, 0, size);
                        for (int i = 0; i < size; i++) peak = Math.Max(peak, Math.Abs(_samples[i]));
                        offset += size;
                    }
                }
            }
            PeakChanged?.Invoke(Math.Clamp(peak, 0, 1));
        }
        catch (Exception ex) { ReportFailure(sender, $"Could not read the microphone monitor ({ex.Message})."); }
    }
}
