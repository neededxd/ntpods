# IF820 user-mode transport: review notes

The existing Windows Bluetooth backend needs NTPods' kernel driver. This branch
adds an alternative transport through the Ezurio Vela IF820 USB-A dongle so the
main app can use audio, device controls and heart-rate monitoring with Secure
Boot enabled and Windows' built-in USB audio/serial drivers.

The development fork is [neededxd/ntpods](https://github.com/neededxd/ntpods),
branch `feature/if820-user-mode`; upstream remains `arctumn/ntpods`.

## Scope

- Keeps the upstream `windows/daemon`, `windows/ipc` and `windows/winui` layout.
- Adds Automatic / IF820 / Windows Bluetooth selection, a child-process and
  raw AACP/ATT bridge, and cooperative ownership with the standalone companion.
- Brings Pair / re-pair, Connect, Restore audio, Disconnect / Stop retries,
  Windows sound settings and a persistent IF820 automatic-connection preference
  into the main app. Pairing requires an explicit confirmation, replaces the
  dongle bond and has a 120-second deadline. Separate dialog actions retain and
  re-pair the current device, or discover a different pair. Authentication rejection
  pauses retries instead of repeatedly restarting the companion; Stop cancels
  pending lifecycle work. Disabling automatic connection leaves active audio alone.
- Adds a single live Debug log window reachable from the device header, Settings
  and tray, with pause/resume, clear view, copy and auto-scroll. Asynchronous file
  readers handle rotation/truncation and bound the visible tail. A separate
  structured host diagnostic queue and rotating `if820.log` preserve audio/control
  priority. No logs are uploaded automatically.
- Adds **Flash USB dongle** in Settings with an embedded offline setup bundle.
  Existing NTPods dongles can update their USB bridge directly; factory setup
  backs up the stock probe, installs and verifies radio HCI firmware, then writes
  the bridge. The wizard validates the reviewed payload and physical USB identity,
  pauses the companion through an explicit daemon maintenance state, and checks
  that the selected dongle returns. Previously verified BOOTSEL devices can be
  recovered; unidentified RP2040 boards are blocked. The separate standalone
  tools remain available, and later bridge updates preserve saved AirPods bonds.
- Handles battery/device metadata, microphone control, fresh/stale heart-rate
  display, history flush on shutdown and a single main-app instance.
- Adds a separate, default-off VRChat OSC heart-rate chatbox toggle, with paced
  live-only messages, stale-reading expiry and four UI localizations. Publishing
  runs in the daemon and does not require dongle firmware changes.
- Preserves monitoring intent across reconnects, recovers boundedly from a
  stopped sensor feed and prevents media sends after a rejected audio START.
- Adds opt-in AirPods/Windows volume synchronization with firmware 0.2.0:
  confirmed remote gain, a Core Audio hardware-volume guard, leased PCM gain
  bypass, ordered volume events and gesture mirroring. USB mute remains active;
  older firmware and the separate standalone panel retain legacy gain.
- Preserves manual volume changes during Conversation Awareness and clears
  pending reductions on microphone activation, feature-off and disconnect.
- Retains standalone IF820 source under `windows/if820` and the earlier Pico
  project under `windows/archive/pico2w`. Shared codecs and their notices live
  in `windows/third-party`; the pinned firmware SDK, tools and patch are managed
  from `windows/toolchains/pico`. IF820 builds do not depend on the archive.
- Adds a per-user installer that backs up replaced files, preserves data and
  migrates existing startup to the main app. The upstream MSI remains separate.

The branch is based on upstream commit
`188e45df20259b616ce155be812086259d1a2488`. No upstream pull request is opened by
preparing this branch. The hardware projects and app integration are separate
commits to help review and later splitting.

## Validation and limits

See [the validation record](VALIDATION.md) for real AirPods Pro 3 tests and
subsequent source-layout checks. Build/test success is not evidence that every
AirPods feature was physically exercised. Hearing-assistance enablement,
extended calls/workouts, sleep/resume and repeated unplug/replug remain unverified.
Head gestures and a selectable low-latency mode are proposals only; see
[their feasibility notes](FUTURE-FEATURES.md).

The main app currently auto-selects exactly one complete IF820 USB interface pair;
multiple dongles and manual COM-port selection are unsupported. The standalone
panel remains available and yields ownership while the main daemon runs. The new
connection lifecycle and diagnostic reader have automated regression coverage;
consult the validation record for which main-app workflows were also checked live.

The installed firmware wizard completed a user-approved bridge **0.2.0** update
on 27 November 2026 and verified the returning dongle's USB identity. The saved
AirPods pairing reconnected automatically, battery/volume/heart-rate readings
recovered, and the user confirmed clear audio in both earbuds. The new
wizard's complete factory conversion and interrupted-write recovery have not
been physically tested. Automated checks cover bundle integrity and extraction,
identity substitution, ambiguous bootloaders, pre-write revalidation, bounded
USB return waits, factory sequencing and daemon maintenance. See the validation
record for the separate programming, reconnection and audio checks.

Debug log reads `%LOCALAPPDATA%\NTPods\daemon.log` and `if820.log`, retaining at
most 2,000 lines / 262,144 characters in the viewer. Clear view does not delete
files. `if820.log` rotates at 2 MiB with one backup; existing `daemon.log` retention
is unchanged and its contents can include device identifiers, raw feature packets
or sensor-related diagnostics. Review copied logs before sharing them.

The volume-synchronization path has native firmware/host and daemon regression
coverage. With firmware 0.2.0 installed, the user confirmed bidirectional volume
gestures, both app indicators following, clear audio in both earbuds, and normal
speech-triggered CA reduction/restoration. Physical fault/lease recovery,
mute/pause and repeated reconnect stress remain unverified. Queued acknowledgements
alone do not establish remote application; see [the volume protocol](PROTOCOL.md#synchronized-volume).

Raw logs, health-history databases, recordings, pairing stores, installed files,
device backups, downloaded vendor firmware and tool caches are excluded from
source control. Release builds embed the pinned setup payload and its license
notices; the build script verifies vendor inputs before packaging them. The
original local workspace remains available so existing standalone shortcuts
continue to work.

Before an upstream merge or binary release, review the transport/process
lifecycle, supported hardware/USB identifiers, localization of new UI strings,
installer/release integration and third-party dependency terms. In particular,
BTstack, the audio codecs and the bundled vendor setup assets retain licenses
distinct from the project-level GPL notice. Actual license texts are included
by the app staging script and embedded setup bundle.
