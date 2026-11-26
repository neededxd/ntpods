using System.Security.Principal;
using System.Runtime.Versioning;

namespace NTPods.WinUI.Services;

/// One integrated tray app per user session. A second launch can ask the owner to
/// show its window without starting another daemon or touching its connection.
[SupportedOSPlatform("windows")]
internal sealed class AppInstanceGuard : IDisposable
{
    private readonly Mutex _mutex;
    private readonly EventWaitHandle _show;
    private RegisteredWaitHandle? _wait;
    private bool _owns;

    public AppInstanceGuard(string? testScope = null)
    {
        using var identity = WindowsIdentity.GetCurrent();
        string sid = identity.User?.Value ?? Environment.UserName;
        string name = @"Local\NTPods.WinUI.Integrated." + sid + (testScope is null ? "" : ".Test." + testScope);
        // Create the event first so a duplicate's request remains signaled while
        // the first window is still being constructed.
        _show = new EventWaitHandle(false, EventResetMode.AutoReset, name + ".Show");
        _mutex = new Mutex(false, name);
    }

    public bool TryOwn()
    {
        try { _owns = _mutex.WaitOne(0); }
        catch (AbandonedMutexException) { _owns = true; }
        return _owns;
    }

    public void RequestShow() => _show.Set();

    public void WatchShow(Action show)
    {
        _wait = ThreadPool.RegisterWaitForSingleObject(_show, (_, _) => show(), null,
            Timeout.Infinite, executeOnlyOnce: false);
    }

    public void Dispose()
    {
        _wait?.Unregister(null);
        if (_owns) { _mutex.ReleaseMutex(); _owns = false; }
        _mutex.Dispose();
        _show.Dispose();
    }
}
