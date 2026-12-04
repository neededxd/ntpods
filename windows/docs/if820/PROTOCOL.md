# Main app to IF820 companion protocol

The WinUI app still uses the existing NTPods named-pipe protocol. The Rust daemon can now route its existing feature handlers to the IF820 child through bounded newline-delimited JSON. The child owns the Bluetooth radio and audio codecs; audio PCM and microphone access units are never forwarded through this JSON control interface.

## Processes and ownership

The app launches `ntpodsd.exe --transport auto|if820|windows --auto-connect true|false`, using its saved settings. The daemon preserves `Local\NTPodsDaemonSingleton` and the existing `NTPods-events`, `NTPods-cmds`, `NTPods-l2cap-rx` and `NTPods-l2cap-tx` pipe names. The integrated app is an alternative owner of these resources, not a second independent legacy-daemon session.

For the integrated daemon's entire lifetime, including Windows mode, it holds `Local\NTPodsIF820.Integrated`. The updated standalone panel detects this ownership signal and yields its child until the daemon exits. In IF820 mode the daemon discovers present `CAFE:4012` USB serial interfaces, joins MI_00 (HCI) and MI_02 (audio) by their actual USB parent, and requires exactly one complete pair.

The hidden child command line is:

```text
NTPods-IF820.exe --external-controls --idle --hci-port COMx --audio-port COMy
```

In external mode, standard output contains machine-readable `@NTPODS ` records. Unstructured BTstack output is suppressed so it cannot interleave with a JSON line; selected diagnostics use a separate bounded structured queue. `--idle` starts the controller without making an automatic connection, so the daemon applies current Connect/Pair/Stop intent first. The child's stdin must remain open; EOF requests shutdown. The daemon requests graceful quit before its bounded shutdown fallback.

## Commands

Each command is one ASCII JSON object followed by a newline. Optional `id` is an unsigned 32-bit integer and is echoed in acknowledgements. Strings do not accept JSON escapes; raw packet bytes are hexadecimal instead. Unknown or duplicate fields, invalid booleans, trailing data, invalid channels, odd-length hex, empty payloads and oversized packets are rejected.

| Command | Required fields | Meaning |
| --- | --- | --- |
| `status` | `cmd` | Request a current status record; no separate acknowledgement. |
| `raw_send` | `cmd`, `channel`, `data` | Queue a raw AACP or ATT control packet; external mode only. |
| `mic_mode` | `cmd`, `auto`, `manual` | Set microphone policy. Effective intent is `manual || (auto && WindowsCaptureActive)`. |
| `mic_effects` | `cmd`, `low_cut_hz`, `compressor`, `threshold_db`, `ratio`, `isolation` | Apply all five microphone settings together. Low cut accepts 0 (off) through 300 Hz, threshold −40 through 0 dBFS, and integer ratio 1 through 10. The two switches are booleans. Host status reports the accepted values in `mic_effects`. |
| `volume_sync` | `cmd`, `enabled`; optional `volume` when enabled | Enable ownership with a raw AVRCP level 0..127, or renew existing ownership without `volume`. When disabled, omit `volume`. |
| `volume` | `cmd`, `volume` | Queue a raw AVRCP level 0..127 while integrated volume ownership is available. This is not a Windows percentage. |
| `anc` | `cmd`, `mode` | Queue listening mode 1=off, 2=ANC, 3=transparency, 4=adaptive. |
| `repair_pairing` | `cmd` | Keep the selected peer, refresh its saved dongle key and pair directly with it, with a 120-second deadline. Falls back to discovery if no valid peer is saved. |
| `pair` | `cmd` | Disconnect and discover a different pair of AirPods, with a 120-second deadline. Replace the selected peer when a candidate is found. |
| `reconnect` | `cmd` | Request connection to the saved peer. |
| `disconnect` | `cmd` | Disconnect the peer and stop automatic reconnect until requested again. |
| `heart_rate` | `cmd`, `enabled` | Standalone only; rejected in external mode because the main daemon owns RTBuddy activation/decoding/history. |

In automatic microphone mode, closing the Windows capture stream ends local mic
delivery immediately. If the USB playback stream is still open, the host keeps
an already-started AirPods mic uplink armed and discards incoming mic packets
before decoding. Sending the AirPods mic STOP command during stereo playback
can silence one earbud. Reopening capture during the same playback session
resumes delivery on that uplink. Closing playback with no mic demand, explicitly
turning the microphone off, or disconnecting releases the uplink. An application
that keeps playback open can therefore extend radio use and earbud battery drain.

Examples:

```json
{"cmd":"raw_send","channel":"aacp","data":"0400040009000d02000000","id":1}
{"cmd":"raw_send","channel":"att","data":"0a2a00","id":2}
{"cmd":"mic_mode","auto":true,"manual":false,"id":3}
{"cmd":"volume_sync","enabled":true,"volume":70,"id":4}
{"cmd":"volume_sync","enabled":true,"id":7}
{"cmd":"volume","volume":64,"id":5}
{"cmd":"volume_sync","enabled":false,"id":6}
{"cmd":"status"}
```

The shutdown request is the exact special line `{"cmd":"quit"}` followed by a newline, without an ID or additional whitespace. It is handled before the general command parser.

Maximum raw payload: **4,092 bytes**, additionally constrained by the negotiated remote MTU. `data` is case-insensitive hex with two characters per byte. The stdin command buffer is 8,448 bytes; overflowing a line or the 32-command queue ends the session instead of silently losing commands. The Bluetooth loop handles at most four commands per iteration so control bursts do not monopolize audio work.

## Child events

Every record is prefixed with `@NTPODS `, for example:

```text
@NTPODS {"event":"ack","cmd":"raw_send","ok":true,"error":"","channel":"aacp","id":1}
@NTPODS {"event":"packet","channel":"att","data":"0b..."}
```

The ellipsis above is descriptive, not valid wire hex. A successful acknowledgement means the packet was **accepted for asynchronous transmission**. It does not confirm that the AirPods applied a setting. The daemon matches both command name and ID, discards unrelated acknowledgements, serializes transactions, and uses a three-second acknowledgement timeout.

- `packet`: `channel` is `aacp` or `att`; `data` contains a complete received L2CAP control payload as lowercase hex. AACP microphone audio is consumed by the host and excluded. The daemon's existing parsers handle protocol-level framing and fragmented RTBuddy messages.
- `status`: existing fields include `connected`, `aacp`, `mic`, `anc`, `left`, `right`, `case`, `hci_ready`, `playback` and `audio_bridge`. Battery `-1` and ANC `0` mean unknown. `aacp` becomes true after paced initialization settles, not merely when the channel opens.
- `bt_streaming` reports an accepted AVDTP START, a current media endpoint in STREAMING state and an active media timer. `playback` continues to mean USB playback input is active; it does not establish Bluetooth playback. Neither field confirms audible sound. The daemon logs status transitions without addresses or sensor readings.
- `bt_volume` is the AirPods' confirmed AVRCP absolute volume (0..127), or -1 when unknown. `volume_sync` reports the synchronization phase, and `volume_epoch`/`volume_seq` identify its latest event position. Legacy operation applies Windows USB gain and requests full Bluetooth scale at startup. Integrated synchronization instead negotiates firmware gain bypass before mirroring AirPods and Windows volume; see below.
- Additional status fields: `external_controls`, `mic_auto`, `mic_manual`, `peer_address`, `local_address`, `device_name`, `att_ready`, `att_registered`, `att_incoming`, `att_error` and `control_drops`. `device_name` is a generic host fallback; the daemon obtains actual device metadata from AACP.
- Connection status adds `auth_error`, `retry_blocked`, `pairing` and `pairing_timed_out`. `auth_error` is the Bluetooth status code, or zero when no authentication error is recorded. `diagnostic_drops` counts discarded diagnostic messages separately from control-packet loss.
- Host `heart_rate_*` fields remain for standalone compatibility. In external mode, the main daemon owns heart rate, so its app-facing readings come from received AACP/RTBuddy packets rather than those host fields.
- `error`: includes a readable `error` string. The daemon reports connection failures instead of treating an open serial port as a working AirPods session.
- `diagnostic`: includes a bounded `message` string for local logging. These messages contain selected lifecycle, authentication and audio-health diagnostics, not raw audio, pairing keys or AACP packet dumps.

The child uses a 128-slot control/output queue serviced by a separate writer thread. Pipe backpressure therefore does not block the Bluetooth/audio loop. Drops increment `control_drops`; the daemon treats nonzero drops as a failed control session. Its receive queues are separately bounded (128 AACP, 64 ATT, 32 acknowledgements), and overlong or incomplete output lines fail closed at 16,384 bytes.

Diagnostics have their own 32-slot queue of at most 512 bytes per serialized line. Control output has priority. A full diagnostic queue loses only log text and increments `diagnostic_drops`; it does not consume control slots or fail the Bluetooth session.

## Pairing and connection intent

Main-app named-pipe commands add `{"cmd":"pair_air_pods","new_device":false}` and `{"cmd":"set_auto_connect","on":false}`. `new_device` defaults to false: re-pairing retains the selected peer and sends host `repair_pairing`. Explicit `new_device:true` sends host `pair` to discover a different pair. The existing Connect, Disconnect and Restore audio actions route through the same serialized IF820 lifecycle queue. Pair and Restore audio restart the companion before dispatching their next action; Restore audio keeps the saved pairing, while pairing explicitly replaces the dongle key. A newer Stop supersedes queued Pair/Connect/Restore work, including before controller initialization completes.

App snapshots add `if820_available` (default false), `auto_connect` (default true), and `pairing` (default false), alongside the readable `transport_status`. `if820_available` requires one complete, unambiguous dongle interface pair. The UI has no manual COM-port selector. Pair remains available while disconnected when that dongle is present. Opening the dialog first queues Disconnect, then waits 500 ms before showing the case-open/white-light instructions, preventing ongoing attempts from consuming the pairing window during preparation. It offers separate **Re-pair current** and **Pair different** actions; Cancel is the default and reconnects only if the session was connected before opening the dialog. Re-pairing without a valid saved peer falls back to discovery for first use, as the dialog explains. New-device discovery retains the old selected peer until a replacement candidate is found.

The UI persists `auto_connect` and passes it on each daemon launch. Changing it at runtime does not interrupt active audio. When false, a later controller instance remains idle unless an explicit Connect/Pair request is pending. Stop pauses attempts for the current session independently of that preference. Explicit Connect/Pair clears Stop and authentication blocks; turning the preference on while disconnected also queues a Connect request.

A pairing campaign ends when the host is ready, or after 120 seconds. Authentication failures `0x05`, `0x06`, `0x17` and `0x18` for the selected peer pause retries and stop incoming/outgoing reconnection attempts. A timeout also pauses retries. The daemon retains a healthy idle/rejected controller rather than restarting it on a connection timer, so failure does not create a repeating connection-chime loop. The app exposes the reason through `transport_status`; explicit Connect retries the saved bond and explicit Pair replaces it. An authentication failure alone never deletes pairing material.

The host still stores dongle bonds in `%LOCALAPPDATA%\NTPods-IF820\bonds.tlv` and the selected peer in `peer.bin`. Main-app pairing does not factory-reset the AirPods or delete their pairings with other devices. The standalone panel and its cooperative ownership behavior remain available.

## Bundled dongle setup and firmware maintenance

Settings **Flash USB dongle** opens a separate setup window. The WinUI assembly
embeds the bridge UF2, a frozen setup helper, PowerShell identity checks, a RAM-only
factory-backup reader, pinned Ezurio radio firmware/programmer and their notices.
The end-user workflow requires no Python installation, SDK or runtime download.
The supported board is **Ezurio 450-00185**, identified in both manifests as
`ezurio-450-00185-rp2040-cyw20820`. A factory target also requires the user's SKU
confirmation because a generic probe or RP2040 identifier does not establish the
board's wiring.

The embedded manifest records the archive SHA-256 and every payload file's
relative path, byte length and SHA-256. Extraction rejects traversal, duplicate
or unexpected entries, links and incomplete payloads. The cache at
`%LOCALAPPDATA%\NTPods\firmware\<archive-sha256>` is revalidated before use;
modified caches are retained separately and never executed. Runtime selection
files live under `firmware\runs` and are removed afterward. Setup does not write
into the immutable payload directory.

Firmware setup has its own named-pipe maintenance commands; these are not child
Bluetooth commands:

| App command | Meaning |
| --- | --- |
| `{"cmd":"begin_dongle_flash"}` | Clear pending connection work, pause reconnection and release the IF820 child while retaining main-app ownership. |
| `{"cmd":"end_dongle_flash","resume":true}` | End maintenance after the helper exits and optionally queue Connect. `resume:false` leaves audio stopped. |

Snapshots add `dongle_flash_active` and `dongle_flash_ready`, both defaulting to
false. The UI waits up to 15 seconds for a new ready snapshot before launching
the programmer. Readiness is published only after the receiver has stopped the
IF820 child and released its serial ports. Ordinary device commands, transport
changes and app shutdown are held off during setup. The helper retains
`Local\NTPodsIF820.Flashing` and `Local\NTPodsIF820.Integrated`, so a daemon/UI
restart cannot let another companion take the dongle. End is rejected while that
helper remains alive. An abandoned ready request expires after 60 seconds
without a live helper, leaving audio stopped. Successful setup requests Connect;
after a failure the UI requests it only if audio was connected before setup.

The hidden helper accepts `inspect` and `flash --target-json <selection-file>
--sha256 <reviewed-bridge-hash>`. Inspection enumerates USB identity without
opening a serial port or changing firmware. Its newline-delimited JSON events
are `inspection` (firmware and candidate targets), `progress` (phase, message and
optional byte counts), and `result` (success, message and optional backup path).
Targets carry the application serial, USB parent instance and physical location
paths, plus mode `ntpods`, `factory` or `bootloader`, `can_flash` and a refusal
reason. The UI preserves the full selected identity and verifies helper firmware
metadata against its embedded manifest. Output is drained with bounded lines
and error text; even a protocol error does not kill a running programmer.

For an existing NTPods bridge (`CAFE:4012`), setup rechecks the exact USB parent
and PCM interface, then requests BOOTSEL by opening only PCM MI_02 at 1,200 baud.
The RP2040 ROM (`2E8A:0003`) must appear at the same physical USB location within
20 seconds. Its serial differs from the application serial. The helper verifies
that serial's removable `RPI-RP2` disk and RP2040 `INFO_UF2.TXT`, then rechecks the
firmware hash, USB identity, disk number and volume identity immediately before
copying. The UF2 must contain ordered, nonoverlapping RP2040 flash blocks within
the board's 2 MiB flash. Completion requires the original application serial and
physical location to return with the NTPods PCM interface within 30 seconds.
This confirms USB return, not audible playback or an independent flash readback.

Factory setup (`3016:0008`) first saves and verifies a full RP2040 backup using
two reads through temporary RAM firmware. It checks probe settings after reboot,
programs the pinned radio HCI image through Ezurio's stock probe, then verifies
normal HCI startup and controller identity. Only after those steps succeed does
it replace the RP2040 probe with the bridge. Backups and radio-programming logs
remain under `%LOCALAPPDATA%\NTPods\DongleBackups`. Later bridge updates do not
repeat radio programming or alter the host's saved AirPods bonds.

A verified application-to-ROM serial mapping is recorded in
`%LOCALAPPDATA%\NTPods\if820-firmware-devices.json` before the bridge write, so a
later physical BOOTSEL recovery can identify that dongle. An unknown cold
BOOTSEL device remains visible but cannot be flashed from the wizard; the user
must restore its normal mode for identification. No arbitrary drive letter or
generic Pico bootloader is accepted. Setup uses Windows' existing USB drivers
and does not alter Secure Boot or test-signing settings.

The installed wizard completed a user-approved bridge 0.2.0 update and verified
the returning dongle on 27 November 2026. The new wizard's complete factory
conversion and interrupted-write recovery have automated coverage but have not
been physically exercised. See [the validation record](VALIDATION.md) for the
separate audio and connection checks.

## Local diagnostic viewer

For a one-ear dropout, note the time and look at the existing `PLAY` lines. Each
reports one window of AAC-ELD encoder input. `rms=L/R` and `peak=L/R` give
left and right levels in 16-bit PCM units (peak full scale is 32768).
`pcm_frames` counts all stereo frames passed to the encoder, including padding.
`pcm_real` counts frames supplied from the playback queue. With known stereo
content, a sustained zero on one side helps locate silence before encoding.
The host cannot measure the sound produced by either earbud. When available,
the daemon also logs changes in the earbuds' reported wear states. Their
primary and secondary roles can switch between left and right.

The main app's single-instance Debug log window follows `%LOCALAPPDATA%\NTPods\daemon.log` and `%LOCALAPPDATA%\NTPods\if820.log`, with source labels. It is accessible from the device header, Settings and tray menu even without a connected peer. It reads on a background task, starting with at most the latest 64 KiB of each file and consuming at most 64 KiB per source per poll. Files are opened with read/write/delete sharing, and the reader detects truncation and replacement. UTF-8 and incomplete lines are carried across reads; displayed lines are bounded. The UI retains at most 2,000 lines and 262,144 characters and waits for each dispatched update, preventing an unbounded UI backlog. Closing the window cancels its reader.

Pause/resume and auto-scroll affect viewing only. Clear view advances to the current file ends without deleting logs. Copy visible log uses the local clipboard. There is no automatic upload. Existing `daemon.log` contents can include identifiers, raw feature packets and sensor-related diagnostics, and that existing file is not bounded by the viewer.

The daemon writes structured companion diagnostics and transport transitions to `if820.log` through a separate, nonblocking 256-entry queue, with UTF-8 messages capped at 1,024 bytes and UTC timestamps. It rotates at 2 MiB and retains one 2 MiB backup, `if820.log.1`. The viewer follows only the active file. Queue saturation, writer failure and disk errors may lose diagnostic text but do not retry controls or interrupt audio. This bounded IF820 log excludes audio payloads and pairing keys; it does not change the contents or retention of the existing daemon log.

## Synchronized volume

The daemon negotiates this mode only for a uniquely selected IF820 endpoint
whose Core Audio `QueryHardwareSupport` includes
`ENDPOINT_HARDWARE_SUPPORT_VOLUME`. Otherwise Windows could apply software gain
in addition to AirPods gain. The daemon maps Windows/NTPods percent to raw
AVRCP using `round(percent * 127 / 100)` and mirrors remote levels with
`round(raw * 100 / 127)`. It preserves the exact raw value across renewals, so
display rounding does not send a different level back to the earbuds. These
are control positions, not a calibrated loudness or dB conversion.

`volume_sync` acknowledgements confirm that the request was queued, not that
the mode is active or the remote volume was applied. Repeating an enabled
request without `volume` renews existing ownership without changing the
desired level; the daemon sends this heartbeat at least once per second.
Initial negotiation and local volume changes include an explicit raw level;
a lease-only request without an existing owner is rejected.
Omitting the level during renewal prevents a delayed heartbeat from undoing
a newer earbud gesture. The lease expires after six seconds without renewal.
The `volume` command changes the desired level but does not renew ownership
by itself.

The host probes firmware support in legacy mode, waits for an accepted remote
volume response, then requests firmware bypass. Its `sync` phase is one of
`legacy`, `probing`, `setting`, `enabling`, `active`, `disabling`,
`unsupported`, or `error`. Only `active` permits earbud changes to be mirrored
into Windows. Busy retries are bounded; rejected, mismatched or timed-out
remote responses do not count as success. A timed-out AVRCP transaction
requires reconnect because late responses cannot be identified reliably.
Renewals do not restart a failed handshake; reconnect is required to retry.

Volume changes and phase barriers use this event:

```text
@NTPODS {"event":"volume","origin":"remote","volume":70,"epoch":2,"seq":17,"sync":"active","muted":false}
```

- `origin=remote` is a CHANGED notification received while the host
  is not paused. It is the gesture candidate for Windows mirroring.
- `origin=confirmed` is an accepted response matching the outstanding SET.
- `origin=snapshot` covers initial/interim state, paused notifications and
  every synchronization-phase change. It is a barrier, not a user gesture.
  Before a remote level is known, its value can be the desired level.
- `epoch` advances on an AVRCP connection; `seq` increases for each event.
  Consumers reject stale or duplicate positions and clear pending mirrors
  at a newer connection or non-active phase barrier.
- `muted` is the host's logical AVRCP pause/mute state, not the Windows USB
  mute flag. Pause-generated zero levels must not be treated as volume swipes.

The host treats accepted SET responses separately from peer CHANGED
notifications, rather than suppressing gestures that match a recently sent
value. The daemon serializes mirroring with CA changes, checks endpoint
identity, and marks a gesture as a manual override only after the Windows
write succeeds. Initial snapshots and SET confirmations must not cancel a
pending CA restoration.

Firmware **0.2.0** adds two binary CDC bridge frames, separate from the JSON
commands: frame 7 CONTROL `[1, mode, 0, 0, nonce_u32_le]` and frame 8 STATUS
`[1, active, 1, 0, nonce_u32_le]`. Each payload is exactly eight bytes; mode
zero retains USB gain and mode one bypasses it while always honoring USB
mute. The host renews bypass every 500 ms; the firmware expires it after
2500 ms. Invalid commands do not extend this lease. DTR session changes and
USB unmount restore legacy mode. Status retries under backpressure and is
also sent periodically. See the [firmware contract](../../if820/firmware/GAIN_CONTROL.md)
for nonce, coalescing and PCM ordering details.

Mode changes discard queued host playback and reset encoding at the firmware
status boundary. An acknowledgement cannot recall audio already sent to the
AirPods. On failure after bypass may have been enabled, the host requests
mode zero and retains remote attenuation; it does not immediately raise the
AirPods to 127. Older firmware reports no bypass capability, and an unchanged
standalone companion never requests it: both retain legacy USB gain.

Firmware 0.2.0 and the installed app passed physical swipe/slider synchronization
and speech-triggered CA restoration on AirPods Pro 3 on 27 November 2026. See
[the validation record](VALIDATION.md) for the tested cases and remaining limits.

## Classic ATT behavior

PSM **0x001F** is registered with security **LEVEL_2**. Only the current selected AirPods peer may open an incoming channel. An outgoing channel is opened lazily when the first ATT PDU needs sending. Peer disconnects clear queued transactions; late events from retired channels cannot attach to a new peer.

ATT queues at most eight copied packets, each no larger than 4,092 bytes and the remote/local MTU. Open attempts are bounded to three with 750 ms backoff and a 10-second open timeout. Send failures retry after 50 ms up to twenty attempts. These retries do not rebuild the shared audio link. `att_error` reports the last BTstack status or a local error in `0x10001..0x10006` (no peer, invalid packet, full queue, MTU exceeded, open timeout, exhausted retries).

This path carries the existing hearing-assistance implementation. Its physical AirPods behavior has not been validated; transport acceptance is not a hearing-assistance success result.

## App-facing state and data

The existing snapshot gains `connection_transport`, `transport_status`, `heart_rate_enabled`, `heart_rate_state` and `heart_rate_age_ms`. The UI uses current state and age to clear stale BPM. The main daemon retains the upstream heart-rate database functionality; explicit debug captures of control/status events can also contain device metadata or heart-rate samples. No such values are included in this protocol document's examples.

`set_heart_rate_osc` with boolean `on` controls a separate, session-only sharing
intent. Snapshots add `heart_rate_osc_enabled` (default false) and
`heart_rate_osc_state`: `disabled`, `waiting_for_monitoring`,
`waiting_for_reading`, `sending`, or `error`. Enabling sharing does not enable
monitoring or replay history. The Windows daemon publishes only validated live
readings, checking connection, stream state, snapshot age and a monotonic
decoder-receipt timestamp. Neither UI polling nor a stalled receiver can keep
an old reading alive. A dedicated worker sends no more than once every two
seconds, including retries and rapid toggles, with no backlog/catch-up bursts.

VRChat receives UDP at `127.0.0.1:9000`: OSC address `/chatbox/input`, type tags
`,sTF`, and UTF-8 string `♥ 112 bpm` (synthetic example). `T` means immediate display;
`F` disables notification sound. Each OSC string is NUL terminated and padded
to four bytes; boolean tags carry no payload. Socket creation is lazy and
sending is nonblocking. The snapshot lock serializes each send with sharing-off
acknowledgement. No heartbeat values are written to logs by this publisher.
`sending` confirms local submission only: UDP provides no VRChat delivery ACK.

`hardware_volume` is an optional confirmed AVRCP level 0..127, independent of
the existing `volume` percentage. `hardware_volume_sync` carries the host phase
or an empty string when unavailable. The IF820-only read-only viewer beneath
the main volume slider shows percent and raw level, or `--` when unknown or
disconnected. It does not issue volume commands and is hidden for the Windows
Bluetooth transport. Missing fields from older daemons default to unknown.

After a genuine remote volume change has been mirrored successfully, the daemon
requests the native Windows volume OSD on a separate STA worker. Requests are
coalesced and expire after 750 ms. The worker verifies that the mirrored device
is still the default console render endpoint before calling ImmersiveShell's
show-only audio-flyout service. This undocumented shell interface is best-effort:
failures are rate-limited and never replaced with simulated volume/mute keys.
No call runs under the CA lock or blocks the synchronization/lease worker.
Confirmations, snapshots and CA's own volume writes do not request the OSD.

Heart-rate intent survives a temporary disconnect. A generation-aware single worker serializes activation campaigns across toggles and reconnects, and IF820 activation waits for AACP readiness. Values become stale after five seconds without a valid reading. After twelve seconds of silence following a valid reading, the daemon requests one bounded activation campaign on the existing link, preserving audio. Failed startup alone does not arm endless campaigns; an exhausted campaign requires a new request or reconnect. ACKs never count as heart-rate readings.

Audio sends require an accepted START and a current STREAMING endpoint. Local congestion recovery may request START after its own SUSPEND is accepted. A peer SUSPEND does not automatically restart playback, and rejected commands or a recovery timeout leave media paused. An accepted peer START or the app's Reconnect action can resume it. Automatic case-reopen resume on a retained AVDTP connection is not established; AVRCP PLAY alone currently only unmutes.

Conversation Awareness volume reduction tracks the output device and the last level it applied. A manual app-volume adjustment suppresses the current conversation cycle; a changed Windows volume is also preserved. Restoration writes only to the same selected endpoint while its level still matches the reduction. Microphone activation, feature-off commands/telemetry and link teardown clear a pending cycle. Delayed speech events cannot lower volume while recording or after the feature is disabled. If the selected endpoint changes or disappears, the old cycle is discarded without writing to another device; the old endpoint may remain at its last reduced level. CA diagnostics contain event status and volume actions, never speech or audio.
