using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using NTPods.WinUI.Services;
using Windows.ApplicationModel.DataTransfer;
using Windows.Graphics;

namespace NTPods.WinUI;

/// One local diagnostics viewer shared by the header, settings and tray menu.
public sealed class DebugWindow : Window
{
    private static DebugWindow? _current;
    private readonly CancellationTokenSource _stop = new();
    private readonly DiagnosticLogBuffer _buffer = new();
    private readonly TextBox _log = new() { IsReadOnly = true, AcceptsReturn = true, TextWrapping = TextWrapping.NoWrap,
        FontFamily = new FontFamily("Consolas"), FontSize = 12, HorizontalAlignment = HorizontalAlignment.Stretch,
        VerticalAlignment = VerticalAlignment.Stretch };
    private readonly Button _pause = new();
    private readonly Button _clear = new();
    private readonly Button _copy = new();
    private readonly CheckBox _autoScroll = new() { IsChecked = true };
    private readonly TextBlock _status = new() { TextWrapping = TextWrapping.Wrap };
    private readonly TextBlock _hint = new() { TextWrapping = TextWrapping.Wrap, FontSize = 12 };
    private volatile bool _paused;
    private volatile bool _closed;
    private int _clearEpoch;

    public static void ShowCurrent()
    {
        _current ??= new DebugWindow();
        _current.AppWindow.Show();
        if (_current.AppWindow.Presenter is OverlappedPresenter presenter) presenter.Restore();
        _current.Activate();
    }

    private DebugWindow()
    {
        AppWindow.Resize(new SizeInt32(950, 620));
        AppWindow.Changed += (window, args) =>
        {
            if (args.DidSizeChange && (window.Size.Width < 520 || window.Size.Height < 350))
                window.Resize(new SizeInt32(Math.Max(520, window.Size.Width), Math.Max(350, window.Size.Height)));
        };
        var root = new Grid { Padding = new Thickness(16), RowSpacing = 10, RequestedTheme = AppSettings.Theme,
            Background = (Brush)Application.Current.Resources["ApplicationPageBackgroundThemeBrush"] };
        root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        root.RowDefinitions.Add(new RowDefinition { Height = new GridLength(1, GridUnitType.Star) });
        root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        var toolbar = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
        toolbar.Children.Add(_pause); toolbar.Children.Add(_clear); toolbar.Children.Add(_copy); toolbar.Children.Add(_autoScroll);
        root.Children.Add(toolbar);
        Grid.SetRow(_hint, 1); root.Children.Add(_hint);
        Grid.SetRow(_log, 2); root.Children.Add(_log);
        Grid.SetRow(_status, 3); root.Children.Add(_status);
        ScrollViewer.SetVerticalScrollBarVisibility(_log, ScrollBarVisibility.Auto);
        ScrollViewer.SetHorizontalScrollBarVisibility(_log, ScrollBarVisibility.Auto);
        Content = root;
        Localize();
        Loc.Instance.PropertyChanged += LocaleChanged;
        _pause.Click += (_, _) => { _paused = !_paused; Localize(); };
        _clear.Click += (_, _) => { Interlocked.Increment(ref _clearEpoch); _buffer.Clear(); _log.Text = ""; UpdateStatus(); };
        _copy.Click += (_, _) =>
        {
            try { var data = new DataPackage(); data.SetText(_log.Text); Clipboard.SetContent(data); _status.Text = LocalizeGet("Debug_Copied"); }
            catch { _status.Text = LocalizeGet("Debug_CopyFailed"); }
        };
        Closed += (_, _) =>
        {
            _closed = true;
            _stop.Cancel();
            Loc.Instance.PropertyChanged -= LocaleChanged;
            if (ReferenceEquals(_current, this)) _current = null;
        };
        _ = Task.Run(ReadLoopAsync);
    }

    private static string LocalizeGet(string key) => Services.Localize.Get(key);
    private void LocaleChanged(object? sender, System.ComponentModel.PropertyChangedEventArgs e)
        => DispatcherQueue.TryEnqueue(() => { if (!_closed) Localize(); });
    private void Localize()
    {
        Title = "NTPods — " + LocalizeGet("Debug_Title");
        _pause.Content = LocalizeGet(_paused ? "Debug_Resume" : "Debug_Pause");
        _clear.Content = LocalizeGet("Debug_Clear");
        _copy.Content = LocalizeGet("Debug_Copy");
        _autoScroll.Content = LocalizeGet("Debug_AutoScroll");
        _hint.Text = LocalizeGet("Debug_Hint");
        UpdateStatus();
    }
    private void UpdateStatus() => _status.Text = Services.Localize.Get(_paused ? "Debug_PausedStatus" : "Debug_LiveStatus", _buffer.Count);

    private async Task ReadLoopAsync()
    {
        string directory = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "NTPods");
        var sources = new[] { (Name: "daemon", Tail: new DiagnosticLogTail(Path.Combine(directory, "daemon.log"))),
            (Name: "IF820", Tail: new DiagnosticLogTail(Path.Combine(directory, "if820.log"))) };
        var errors = new string[sources.Length];
        int clearEpoch = 0;
        try
        {
            while (!_stop.IsCancellationRequested)
            {
                int epoch = Volatile.Read(ref _clearEpoch);
                bool clear = epoch != clearEpoch;
                for (int i = 0; i < sources.Length; ++i)
                {
                    var source = sources[i];
                    IReadOnlyList<string> lines = [];
                    try
                    {
                        if (clear) await source.Tail.SkipExistingAsync(_stop.Token).ConfigureAwait(false);
                        else if (!_paused) lines = await source.Tail.ReadAsync(_stop.Token).ConfigureAwait(false);
                        errors[i] = "";
                    }
                    catch (IOException ex)
                    {
                        if (errors[i] != ex.Message) { errors[i] = ex.Message; lines = [ex.Message]; }
                    }
                    catch (UnauthorizedAccessException ex)
                    {
                        if (errors[i] != ex.Message) { errors[i] = ex.Message; lines = [ex.Message]; }
                    }
                    if (lines.Count > 0)
                    {
                        var batch = lines;
                        var applied = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
                        if (!DispatcherQueue.TryEnqueue(() =>
                        {
                            try
                            {
                                if (_closed || epoch != Volatile.Read(ref _clearEpoch)) return;
                                _buffer.Add(source.Name, batch);
                                _log.Text = _buffer.ToString();
                                if (_autoScroll.IsChecked == true)
                                {
                                    _log.Select(_log.Text.Length, 0);
                                    FindScroll(_log)?.ChangeView(null, double.MaxValue, null, true);
                                }
                                UpdateStatus();
                            }
                            finally { applied.TrySetResult(); }
                        })) return;
                        // At most one pending UI batch; a stalled window cannot
                        // build an unbounded dispatcher queue of log contents.
                        await applied.Task.WaitAsync(_stop.Token).ConfigureAwait(false);
                    }
                }
                clearEpoch = epoch;
                await Task.Delay(1000, _stop.Token).ConfigureAwait(false);
            }
        }
        catch (OperationCanceledException) { }
        finally { _stop.Dispose(); }
    }

    private static ScrollViewer? FindScroll(DependencyObject parent)
    {
        for (int i = 0; i < VisualTreeHelper.GetChildrenCount(parent); ++i)
        {
            var child = VisualTreeHelper.GetChild(parent, i);
            if (child is ScrollViewer viewer) return viewer;
            if (FindScroll(child) is { } found) return found;
        }
        return null;
    }
}
