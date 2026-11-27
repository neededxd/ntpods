# IF820 user-mode transport: review notes

The existing Windows Bluetooth backend needs NTPods' kernel driver. This branch
adds an alternative transport through the Ezurio Vela IF820 USB-A dongle so the
main app can use audio, device controls and heart-rate monitoring with Secure
Boot enabled and Windows' built-in USB audio/serial drivers.

## Scope

- Keeps the upstream `windows/daemon`, `windows/ipc` and `windows/winui` layout.
- Adds Automatic / IF820 / Windows Bluetooth selection, a child-process and
  raw AACP/ATT bridge, and cooperative ownership with the standalone companion.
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
- Retains standalone IF820 and earlier Pico source, build dependencies, tests,
  recovery source and licenses under `windows/if820` and `windows/pico2w`.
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

The volume-synchronization path has native firmware/host and daemon regression
coverage. With firmware 0.2.0 installed, the user confirmed bidirectional volume
gestures, both app indicators following, clear audio in both earbuds, and normal
speech-triggered CA reduction/restoration. Physical fault/lease recovery,
mute/pause and repeated reconnect stress remain unverified. Queued acknowledgements
alone do not establish remote application; see [the volume protocol](PROTOCOL.md#synchronized-volume).

Raw logs, health-history databases, recordings, pairing stores, installed files,
device backups, downloaded vendor firmware and tool caches are excluded. The
original local workspace remains available so existing standalone shortcuts
continue to work.

Before an upstream merge or binary release, review the transport/process
lifecycle, supported hardware/USB identifiers, localization of new UI strings,
installer/release integration and third-party dependency terms. In particular,
BTstack and the audio codecs retain licenses distinct from the project-level
GPL notice. Actual license texts are included by the app staging script.
