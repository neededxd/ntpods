# NTPods app with IF820 dongle support

This is a separate build of the main NTPods Windows app, with an additional user-mode transport for the **Ezurio Vela IF820 USB-A dongle (450-00185)**. The original app files and the standalone **NTPods-IF820** panel remain available.

Development is in [neededxd/ntpods](https://github.com/neededxd/ntpods), on branch `feature/if820-user-mode`. The upstream project remains [arctumn/ntpods](https://github.com/arctumn/ntpods).

The IF820 path uses the existing USB audio/serial bridge and Windows' built-in drivers. It does not need the NTPods kernel driver, Windows test-signing mode, or a Secure Boot change. The original Windows Bluetooth path remains available and retains its existing driver requirements.

AAC-ELD playback now uses source-clock pacing and a 30 ms initial host buffer.
See [playback latency and the software timing probe](CLOCK-SYNCHRONIZATION.md)
for measured results, testing instructions, and what can be measured without a microphone.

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

## Connection and pairing in the main app

The main app now provides the connection controls previously available in the standalone panel. The device header includes **Pair / re-pair AirPods**, **Debug log**, and **Windows sound settings**; at narrower window sizes, some actions move into the **…** menu. These actions remain available while the IF820 is disconnected. Pairing is enabled when a compatible dongle is available.

- **Connect** uses the dongle's saved pairing. **Restore audio** restarts its companion connection without removing that pairing.
- **Disconnect** ends the current connection. While disconnected or still connecting, the same action appears as **Stop retries** and cancels pending connection or pairing work. The app stays disconnected until an explicit connection request or a later app session allows automatic connection.
- In **Settings**, **Connect automatically when the IF820 is attached** controls automatic connection and is saved across app launches. Turning it off leaves current audio playing; subsequent connections start through Connect or Pair. Turning it back on while disconnected also requests a connection.
- **Windows sound settings** opens the system page for selecting the dongle's output and input. The main app selects one complete IF820 automatically and does not provide a manual COM-port picker.

To replace a rejected or stale dongle pairing:

1. Choose **Pair / re-pair AirPods** in the device header. Opening the dialog pauses the connection and automatic attempts before you prepare the case.
2. Put both AirPods Pro 3 in the open case. Double-tap the front until the light flashes white, and leave the lid open.
3. Read the confirmation and choose **Re-pair current**. This retains the selected AirPods and refreshes their saved pairing with the dongle. It does not reset pairings with a phone or other computer.
4. Wait for the connection status to complete before taking the earbuds out.

For a different pair of AirPods, use **Pair different** in that same dialog. This searches for another pair and replaces the dongle's selected device when one is found. If no device is saved yet, **Re-pair current** also starts discovery for first use. **Cancel** is the dialog's default action; it reconnects only if a connection was active before opening the dialog. An already-disconnected session stays stopped.

Pairing stops after 120 seconds if it cannot complete. A rejected authentication or pairing handshake also pauses automatic retries, with a readable status in the app, instead of repeatedly making the AirPods reconnect. Correct the cause, then choose **Connect** to try the saved pairing or **Pair / re-pair AirPods** to replace it. **Stop retries** cancels the attempt at any point; automatic recovery does not delete saved bonds.

## Reconnect after Windows sleep

For automatic reconnection after sleep, use the updated NTPods app and bridge
firmware **0.2.1**. Existing dongles can be updated in **Settings → Flash USB
dongle**. Leave **Connect automatically when the IF820 is attached** enabled.
Wake the PC and take the AirPods out of the case. The bridge can briefly
disappear from Windows as it reconnects USB. NTPods then opens the two serial
ports again and connects using the saved pairing. An explicit **Stop retries**
still applies after wake.

If an older bridge is already stuck and the updater cannot reach it, unplug
the dongle for five seconds and plug it back in before opening the updater.

## Debug log

Open **Debug log** from the device header, Settings, or the tray menu, including while the app is minimized or disconnected. It follows these local files in one window:

- `%LOCALAPPDATA%\NTPods\daemon.log`: the existing daemon log.
- `%LOCALAPPDATA%\NTPods\if820.log`: structured companion diagnostics and IF820 transport transitions. This file rotates at 2 MiB with one backup, `if820.log.1`; the viewer follows the active file.

The viewer reads asynchronously and keeps at most 2,000 lines / 262,144 characters. It initially reads only the recent tail of each file, handles file replacement/truncation, and stops reading when closed. **Pause**, **Resume**, **Clear view**, **Copy visible log**, and **Auto-scroll** control the display. Clear view does not delete either file; pausing the viewer does not stop logging or audio.

Logs stay local and are never uploaded automatically. The existing daemon log can contain device names, Bluetooth addresses, raw feature packets or sensor-related diagnostics; review copied text before sharing it. The viewer's display limit does not limit the existing `daemon.log` file. New IF820 diagnostic output is bounded separately and excludes audio payloads and pairing keys.

## AirPods and Windows volume

The synchronized-volume path requires bridge firmware **0.2.0 or later** and the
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

## Adjust your microphone by ear

Select **Microphone (NTPods IF820 Audio)** in your call or recording app.
In NTPods, go to **Volume** and turn on **Listen to microphone** below
microphone gain. Speak normally while moving the controls. The level meter
shows the processed mic, and the preview plays through the IF820 headphones
with some Bluetooth delay. If listening is unavailable, enable automatic
microphone use or start the mic in NTPods. Switch the preview off when you finish.

For a boomy voice, start with **Low cut** at **100 Hz**. Raise it gradually
until the bass sounds right, or lower it if your voice loses body. To even
out loud words, turn on **Compressor** and try **−18 dB** and **3:1**.
Use **Noise suppression** for steady background sounds such as a fan.
Nearby speakers can still come through. NTPods saves these adjustments
for future sessions. Listening is optional and starts off each session.

## Replace the installed app

After building and staging the app, run this command from `windows` in PowerShell:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Install-User.ps1
```

The installer validates the staged manifest and installs the complete app under `%LOCALAPPDATA%\NTPods`, saving a timestamped backup there before replacing existing binaries. It preserves settings, heart-rate history and the separate standalone companion, and updates current-user shortcuts. If NTPods startup was already enabled, it migrates that entry to the installed app alone; the app starts its own companion with the saved connection mode. The installer does not install a custom driver or change Secure Boot settings. Open **NTPods** from the updated shortcut after installation.

## Keep using the standalone panel

The standalone panel is optional: ordinary connection, re-pairing, retry cancellation, automatic connection preferences and log viewing are now available directly in NTPods. It remains available for comparison and recovery.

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

The main app includes **Settings → Flash USB dongle** for factory setup and
bridge updates, with offline firmware/programming tools embedded in the WinUI
assembly. See [Firmware setup](FIRMWARE-SETUP.md) for supported hardware, recovery,
backups, build inputs and the complete portable app package.

Prerequisites: Windows x64, Visual Studio C++ build tools and desktop MSBuild, .NET 10 SDK, CMake, and the included `windows/if820`, `windows/third-party` and `windows/toolchains/pico` folders. The archived Pico 2 W project is not a build dependency. Dependency downloads require network access. Rust, Cargo and NuGet caches stay under this project's `tools` folder; setup does not change the global PATH.

Run these commands from `windows` in PowerShell:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Prepare-BuildTools.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File toolchains\pico\Setup-Build.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File if820\scripts\Setup-HostDependencies.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Build-Host.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Build-Daemon.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Build-WinUI.ps1 -Stage
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Stage-App.ps1
```

`Build-Host.ps1` writes the new host into this project's `dist` folder, leaving the standalone executable untouched. `Build-WinUI.ps1` uses Visual Studio MSBuild because WinUI PRI generation needs its .NET Framework task host. `Stage-App.ps1` verifies the pinned FFmpeg archive and runtime DLLs, checks the complete staged WinUI file set, copies the final daemon, and writes `dist/app-manifest.json` and `dist/SHA256SUMS.txt` from the actual outputs.

Release builds enable link-time optimization (LTO) for the audio host, BTstack,
FDK AAC, LDAC, and both RP2040 firmware images. The firmware retains `-O3`;
the host retains `/O2` and precise floating-point arithmetic. Use
`Build-Daemon.ps1` for the daemon's complete release build: it enables MSVC
LTO for the native C shim and bundled SQLite alongside Cargo's Rust LTO.
Direct Cargo commands still use the Rust release profile, but do not enable
those additional native C flags. See [Rust optimization measurements](RUST-OPTIMIZATION.md)
for the selected optimization level and a reproducible comparison.
WinUI remains an optimized .NET Release build. Prebuilt vendor radio firmware
and runtime DLLs are not recompiled, and Debug builds keep their existing settings.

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
