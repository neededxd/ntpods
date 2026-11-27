# NTPods app with IF820 dongle support

This is a separate build of the main NTPods Windows app, with an additional user-mode transport for the **Ezurio Vela IF820 USB-A dongle (450-00185)**. The original app files and the standalone **NTPods-IF820** panel remain available.

The IF820 path uses the existing USB audio/serial bridge and Windows' built-in drivers. It does not need the NTPods kernel driver, Windows test-signing mode, or a Secure Boot change. The original Windows Bluetooth path remains available and retains its existing driver requirements.

## Open the app

1. Connect the already-flashed IF820 dongle and keep the paired AirPods nearby.
2. Run **windows/OPEN-NTPODS.cmd**. A second launch shows the existing app window.
3. In **Settings**, choose a connection mode. **Automatic** is the default.
4. Select **NTPods IF820 Audio** for Windows sound output and input, and inside calling applications where necessary.
5. Keep the app running in the tray for dongle audio. Closing its window hides it; **Quit** ends its companion session.

| Setting | Daemon value | Behavior |
| --- | --- | --- |
| Automatic | `auto` | Uses the IF820 while a compatible dongle is present; otherwise uses the existing Windows Bluetooth path. |
| IF820 USB dongle | `if820` | Waits for the IF820 and uses only the dongle path. |
| Windows Bluetooth | `windows` | Uses the original Windows Bluetooth/driver path. |

Changing mode restarts the companion connection, so audio reconnects briefly. The integrated path currently requires exactly one compatible IF820 dongle; it reports an error instead of choosing between multiple dongles.

The main app reuses its existing feature handlers over raw AACP and Classic ATT channels carried by the dongle companion. This includes device telemetry, listening-mode and feature controls, heart rate/history, and the hearing-assistance message path. Implementing a transport does not establish that every AirPods firmware feature behaves correctly on the physical device; see validation status below.

## AirPods and Windows volume

The new synchronized-volume path requires bridge firmware **0.2.0** and the
matching companion/daemon. It connects AirPods volume gestures to the Windows
and NTPods percentage, and sends Windows slider changes back to the AirPods.
Conversation Awareness reductions use that same control path; a successfully
mirrored manual gesture takes ownership of the current conversation cycle.
Below the existing volume slider, a read-only **AirPods hardware volume**
indicator shows the confirmed earbud level as a percentage and raw value
(for example, `55% · 70/127`). It shows `--` when unavailable and appears only
for the IF820 transport.

Earbud volume gestures also request Windows' native volume flyout, including
while NTPods is minimized or hidden in the tray. This is a display-only request
after the Windows volume has synchronized; it does not inject volume keys or
apply another adjustment. The dongle must be the default Windows output because
the native flyout displays that output. Shell failures leave audio unaffected.

The daemon checks that Windows delegates volume to the dongle's hardware
control before enabling this mode. After the AirPods accept the requested
level, the firmware bypasses its PCM volume gain so the same adjustment is
not applied twice. USB mute always remains effective. Short renewable leases
return the bridge to its original gain mode if its owner stops responding.
Older firmware and the separate standalone panel keep their existing volume
behavior. The firmware update is separate from installing the app.

Physical swipe synchronization, clear audio in both earbuds and Conversation
Awareness restoration passed with firmware 0.2.0 on 27 November 2026. See
[VALIDATION.md](VALIDATION.md) for the tested cases and remaining limits, and
[PROTOCOL.md](PROTOCOL.md#synchronized-volume) for negotiation and failure behavior.

## Replace the installed app

After building and staging the app, run this command from `windows` in PowerShell:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Install-User.ps1
```

The installer validates the staged manifest and installs the complete app under `%LOCALAPPDATA%\NTPods`, saving a timestamped backup there before replacing existing binaries. It preserves settings, heart-rate history and the separate standalone companion, and updates current-user shortcuts. If NTPods startup was already enabled, it migrates that entry to the installed app alone; the app starts its own companion with the saved connection mode. The installer does not install a custom driver or change Secure Boot settings. Open **NTPods** from the updated shortcut after installation.

## Keep using the standalone panel

The standalone launcher remains at **../../if820/OPEN-CONTROLS.cmd**. The integrated daemon holds a session-local ownership signal for the main app's entire running session, including **Windows Bluetooth** mode and mode changes. The updated standalone panel yields its audio child while that signal exists, then can resume its normal automatic-start behavior when the main app quits and its daemon exits. This prevents a mode switch from letting the standalone child reclaim the dongle unexpectedly. Only one companion may own the dongle's serial ports at a time.

For predictable handoff, use **Quit** from the main app's tray before returning to the standalone panel. Closing the main window alone leaves its daemon running. This project does not remove or replace the existing standalone Startup shortcut. Original and integrated main-app daemons share the existing NTPods IPC names and are alternatives, not independent simultaneous sessions.

The main app retains its existing settings and heart-rate history location under `%LOCALAPPDATA%\NTPods`. Unlike the standalone panel's live-only heart-rate display, the main app's existing heart-rate history functionality can persist samples when monitoring is enabled.

### VRChat heart-rate chatbox

Enable **OSC** in VRChat's Action Menu, enable heart-rate monitoring in NTPods,
then turn on **Share heart rate in VRChat** beneath the monitoring toggle.
The app sends messages such as `♥ 112 bpm` every two seconds to VRChat running on
the same PC, using its default OSC input port, UDP `127.0.0.1:9000`.
These messages appear to others according to their chatbox visibility settings.

Sharing works with NTPods minimized. It starts off whenever the daemon restarts
and is separate from monitoring: disabling sharing does not stop the sensor.
Sending pauses when monitoring is off, the AirPods disconnect, or no fresh
reading arrives for five seconds. The last chat message expires according to
VRChat's display-duration setting; NTPods does not clear another tool's message.
Other OSC chatbox tools can overwrite each other's text. Custom VRChat input
ports are not configurable in this version.

The sender runs entirely in the Windows daemon and needs no dongle firmware
change. Its status describes local UDP sending, not an acknowledgement from
VRChat. See the [official OSC setup](https://docs.vrchat.com/docs/osc-overview)
and [chatbox reference](https://wiki.vrchat.com/wiki/Chatbox).

## Build and stage

Prerequisites: Windows x64, Visual Studio C++ build tools and desktop MSBuild, .NET 10 SDK, CMake, and the included `windows/if820` and `windows/pico2w` source folders. Dependency downloads require network access. Rust, Cargo and NuGet caches stay under this project's `tools` folder; setup does not change the global PATH.

Run these commands from `windows` in PowerShell:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Prepare-BuildTools.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File if820\scripts\Setup-HostDependencies.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Build-Host.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Build-Daemon.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Build-WinUI.ps1 -Stage
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Stage-App.ps1
```

`Build-Host.ps1` writes the new host into this project's `dist` folder, leaving the standalone executable untouched. `Build-WinUI.ps1` uses Visual Studio MSBuild because WinUI PRI generation needs its .NET Framework task host. `Stage-App.ps1` verifies the pinned FFmpeg archive and runtime DLLs, checks the complete staged WinUI file set, copies the final daemon, and writes `dist/app-manifest.json` and `dist/SHA256SUMS.txt` from the actual outputs.

Build output layout:

```text
dist/
  ntpodsd.exe
  NTPods-IF820.exe
  avcodec-61.dll
  avutil-59.dll
  swresample-5.dll
  winui/                  # Complete self-contained main app
  licenses/
  app-manifest.json
  SHA256SUMS.txt
```

Useful automated checks:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Build-Daemon.ps1 -Test
cmd.exe /d /c scripts\Test-AttBridge.cmd
dotnet run --project winui\tests\NTPods.Contracts.Tests.csproj -c Release
```

## Validation status

The standalone IF820 path previously passed physical pairing, battery/ANC, live heart rate, and short simultaneous playback/microphone checks. Those results are recorded separately in `../../if820/VALIDATION.md` and are not a substitute for testing this integrated app.

The integrated main app now passes physical automatic selection of the IF820, earbud battery/device telemetry, live heart-rate readings and history persistence, ANC change/restore, microphone mode control, and a short simultaneous playback/capture test. The user confirmed the six-second tone was clear in both AirPods while eight seconds of microphone capture completed. Ownership handoff passed in both directions between the main app and standalone panel. The final live verification also showed a fresh heart-rate graph, and SQLite's integrity check returned `ok`. The WinUI build, isolated UI contract tests and daemon tests pass. See [VALIDATION.md](VALIDATION.md) for evidence and limits.

The Classic ATT hearing-assistance path is implemented and passes mocked peer-isolation, encryption, queue/MTU, retry, timeout and cancelled-channel tests. **Hearing assistance was not enabled or physically tested.** The complete feature set has not been exercised on the device. Unplug/replug and extended call/workout stability are not established. An accepted command or open channel alone is not proof that the AirPods applied a feature.

Source baseline: arctumn/ntpods commit `188e45df20259b616ce155be812086259d1a2488`, retained under `windows`, plus the local IF820 integration. See `LICENSE`, the source's third-party notices, and the licenses staged with the app.
