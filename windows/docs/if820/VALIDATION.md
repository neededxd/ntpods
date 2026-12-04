# Integrated app validation

Date: **26 November 2026**, Europe/Bucharest. Target: **Ezurio Vela IF820 450-00185** and the user's **AirPods Pro 3**. This record distinguishes integrated-app evidence from the earlier standalone tests.

The log paths below refer to local validation records from development. Raw device logs, installation receipts, recordings and health-history databases are intentionally excluded from this source repository.

## Builds and automated checks

- The user-mode host build and self-tests pass, including strict raw-command JSON parsing, packet bounds, microphone control fields and the existing audio codec/parser checks.
- The Rust daemon's release build and eight tests pass. Transport tests cover framing, acknowledgement correlation and decoding; metadata regression coverage includes valid UTF-8 device text, and history tests cover session closing/flushing. Evidence: `logs/daemon-history-tests.log` and `logs/daemon-history-build.log`.
- The WinUI build passes, including the connection-mode settings, live/stale heart-rate display and single-instance handoff guard. Isolated contract tests cover the new fields and the owner/duplicate/show/reacquire lifecycle without connecting to hardware.
- The Classic ATT bridge passes MSVC `/W4 /WX /RTC1` mocked lifecycle tests: selected-peer inbound restriction, LEVEL_2 encryption, lazy outgoing open, copied/bounded queue, local/remote MTU enforcement, stale cancelled CIDs, incoming/outgoing collision, delayed bounded retries, connection timeout and queue clearing on disconnect. These are transport simulations, not hearing-assistance device validation.
- FFmpeg's source archive matches the upstream pinned SHA256. Staging verifies runtime DLLs against that archive and records the actual final file hashes. The WinUI SQLite maintenance update removes the baseline vulnerable native dependency warning.

## Physical integrated-app results

- The main app's **Automatic** mode selected the connected IF820 and used its user-mode companion. The app received current AirPods telemetry through this route. Evidence: `logs/app-final-connection.json`.
- Actual left/right battery levels appeared (one snapshot: left 80%, right 94%). The case level was unavailable and correctly remained unknown. Device metadata reported model `A3064`; the UTF-8 metadata parsing correction was rebuilt and validated on the real connection.
- Fresh live heart-rate readings arrived in the main app. A read-only query confirmed **271 samples** in the latest SQLite session. Disabling monitoring cleared the live value and closed that session. BPM values are not reproduced in this document. Evidence: `logs/app-heart-rate.json`, `logs/app-final-heart-anc.json` and `logs/app-heart-off.json`; debug captures can contain readings.
- During the final live verification, a fresh heart-rate graph was visibly observed in the main app. A read-only SQLite integrity check returned `ok`. These checks confirm the observed graph and database integrity at that time; they do not establish extended monitoring stability or every history-view interaction.
- A noise-cancellation command was confirmed by actual mode-2 telemetry. The original mode was restored to mode 4 and observed. Command acknowledgement alone was not counted as confirmation.
- The app's **Allow Off** toggle was exercised and returned to its previous false setting. No separate physical telemetry assertion was recorded for that feature, so it is not counted as independently confirmed device behavior.
- Manual microphone-off was observed as false, then automatic microphone mode was restored. Evidence: `logs/app-manual-mic-off.json`.
- A six-second 48 kHz stereo tone overlapped eight seconds of 64 kHz mono microphone capture. Windows completed both buffers, returned all **512,000 microphone frames**, and observed nonzero microphone signal. The user confirmed: **"Yes, clear in both AirPods."** Evidence: `logs/app-duplex-transition.json`. This verifies a short real audio run; it does not establish long-call stability or error-free operation for an extended session.
- The new integrated host is staged in `windows/dist` and is included in the main app's per-user installation. The standalone host executable remains the separately validated version; the panel source gains cooperative ownership behavior without replacing that stable audio binary.
- Quitting the main app stopped its daemon and new host; the standalone panel automatically resumed its original stable host executable. A two-second silent render overlapped three seconds of capture, completed all buffers, returned **192,000 microphone frames**, and observed microphone energy. Evidence: `logs/standalone-handoff-audio.json`.
- The final return from the standalone panel to the main app also passed after the last daemon build. The main app regained the IF820 connection, with current battery/device telemetry and microphone availability. Evidence: `logs/app-final-handoff.json`. Together these checks confirm ownership handoff in both directions.
- Secure Boot remained enabled during the integration work. The new IF820 path did not install a custom kernel driver or change test-signing settings.

## Installed app replacement

The integrated build replaced the current user's installed NTPods on 26 November 2026. All **571** manifest payload files were hash-verified before staging and after installation. The app, daemon and IF820 host were observed running exclusively from `%LOCALAPPDATA%\NTPods`; Automatic mode reconnected through IF820 with current earbud batteries and an active microphone. Evidence: `logs/installed-app-connection.json` and `logs/installation-receipt.json`.

The existing settings file matched its backup byte for byte. The preserved heart-rate database passed `PRAGMA integrity_check` with `ok`, and its latest session was closed with 540 samples. The standalone host hash remained unchanged. Secure Boot remained enabled. Current-user shortcuts point to the installed main app, and the previous two Run entries were consolidated into the main app's `--tray` entry. A timestamped backup of the replaced binaries and user data was retained beneath the installation's `backups` directory.

## Fork source-layout verification

On 26 November 2026, the app and hardware projects were moved into this upstream-based fork without changing the installed app or flashing hardware. From the new paths, the release daemon build and eight tests, WinUI build and contract tests, IF820 host build/self-tests and strict ATT mock tests passed. BTstack was fetched from its pinned commit by the new dependency bootstrap. App build tools and NuGet packages reused existing local caches; no cache or generated binary is committed.

The relocated IF820 helper checks passed (30 flash-helper checks, panel self-test, native framing/fuzz and heart-rate parser/lifecycle tests), as did the Pico checks (32 flash-helper checks, panel self-test and native protocol fuzz tests). The complete Pico firmware was not rebuilt during source migration. The physical results earlier in this document apply to the previously installed build; these source-layout checks do not replace a new hardware validation run.

## Recovery update: 27 November 2026

The reported regression affected both heart rate and audio. During diagnosis, the audio host repeatedly restarted its media timer after a rejected START, then attempted SUSPEND while the endpoint was not streaming. The update gates sends on accepted START/current endpoint state and stops the invalid recovery loop. It also fixes heart-rate retry handoff across reconnects, preserves monitoring intent during a disconnect, and adds bounded recovery after live readings stop.

Before installation, fresh heart-rate reports returned after the user disconnected a second device and monitoring was restarted. This is an observed multipoint interaction, not proof that the update can take sensor ownership from another device. Keep that distinction when evaluating recovery reports.

- Release daemon build and **13 tests** passed, including generation cancellation, retry handoff and clock-driven stale/recovery behavior. WinUI build and contract tests passed. The host build, existing self-tests and new MSVC `/W4 /WX /RTC1` stream-recovery sequence tests passed.
- The updated app was installed per user with **575 payload files** hash-verified. Settings/history and the separate standalone executable were preserved; a timestamped installation backup was retained. GUI, daemon and host were observed running from the installed directory.
- The installed main app reconnected through IF820, reported current earbud batteries, a ready AACP channel, `bt_streaming=true` and fresh decoded heart-rate samples. Evidence: local `hr-installed-recovery.json`.
- A deliberate sensor-stop command left monitoring enabled. Readings became stale, the watchdog logged a recovery after twelve seconds, and real readings resumed through the same daemon/host processes without an audio reconnect. Evidence: local `hr-installed-watchdog.json` and the installed daemon log. This verifies recovery from this injected sensor stop, not every firmware or multipoint failure.
- A quiet three-second stereo tone overlapped five seconds of microphone capture. All Windows buffers completed, **320,000 microphone frames** arrived, and microphone signal was observed. No recording was saved. The user confirmed **"Yes—clear audio and live BPM."** Evidence: local `recovery-installed-duplex.json`.
- The preserved heart-rate database passed a read-only integrity check with `ok`; its active session contained new samples. Secure Boot remained enabled.

Peer SUSPEND now waits for an accepted peer START or an explicit Reconnect instead of immediately reclaiming playback. Automatic resume after reopening the case with an existing AVDTP connection was not physically validated in this update; AVRCP PLAY alone currently only unmutes. The separately retained standalone binary was not replaced by this recovery update.

## Volume correction: 27 November 2026

The user reported lower maximum loudness than their phone while Windows volume was 100%. Source review found an independent AVRCP startup request for 64/127, in addition to the USB firmware's existing Windows-controlled PCM attenuation. The old request ignored a busy return from BTstack, so its actual applied value was not known. The update requests full Bluetooth scale once per AVRCP connection, retries only local busy results with a bound, and reports confirmed remote volume separately from the requested value. It does not add PCM amplification or change the dongle firmware. Later remote volume changes are respected.

- Focused MSVC `/W4 /WX /RTC1` tests passed for initial/interim telemetry, busy retry exhaustion, accepted/rejected responses, timeout, user-action cancellation and reconnect. The complete host build/self-tests and daemon release build passed. A separate source review found no blocking issue.
- Windows volume was verified at 25% before installation to avoid a sudden level increase. All 575 installed payload files were verified; the separate standalone executable was preserved.
- On the real connection, confirmed AVRCP volume changed from **82/127 to 127/127**. This is live telemetry from the new build, not a measurement of the old startup request. Bluetooth playback remained active, current battery telemetry arrived, and fresh heart-rate readings resumed. Evidence: installed daemon log and local `volume-installed-connection.json`.
- After adjusting their listening level, the user confirmed **"Yes, loudness is good now."** No additional test tone or microphone recording was needed. These checks confirm this user's corrected listening level; they are not a calibrated acoustic comparison with a phone.

The existing direct AVRCP PLAY/PAUSE commands still do not retry a locally busy result, so a gesture can occasionally need repeating. This update does not implement two-way synchronization of earbud volume gestures with the Windows slider.

## Conversation Awareness restoration: 27 November 2026

A later report described music staying quieter after voices were heard. AVRCP remained at 127/127, and a read-only mixer snapshot showed no reduced application-session slider. No contemporaneous CA-event trace established the cause of that particular drop. The user subsequently clarified that their work meeting was on another laptop's speakers. The defects below were found by source review; fixing them does not establish that CA caused the earlier observed drop.

The daemon previously retained a stale pre-conversation volume after manual adjustments, and microphone activation or link teardown could leave a pending reduction. The update preserves manual/external changes, checks endpoint identity before restoring, serializes microphone activation with CA events, and clears pending cycles when CA is disabled or the link ends.

- The release build and **19 daemon tests** passed, including six deterministic CA ownership tests covering normal restoration, repeated events, manual/external changes, quiet or unreadable endpoints and cycle clearing. Separate source review checked endpoint identity and lock ordering. These are regression tests, not a physical speech-triggered reproduction.
- After the user authorized installation, all **575 payload files** were verified and the installed daemon hash matched the build. The standalone installation and history were preserved.
- The installed main app reconnected through IF820 with current batteries, confirmed Bluetooth volume 127/127, active playback/microphone transport and fresh heart-rate readings. Its new diagnostics showed CA events ignored while the microphone was active. Evidence: local `ca-installed-connection.json` and the installed daemon log.
- No feature preference or Windows volume was changed by the installation checks; the user continued adjusting those controls during validation.
- In a subsequent speaking test, the user confirmed Adaptive mode at 55% changed to Transparency with reduced media volume while speaking, then returned to Adaptive at 55% afterward. Several logged cycles show START/REDUCE/partial recovery followed by an end event and successful restoration. The final partial-to-end interval was approximately 2–3 seconds; the daemon applies restoration in the end-event handler without a release timer. This confirms ordinary speech/end behavior, not physical testing of manual-slider overrides during a conversation.

The user requested faster recovery only if existing behavior could be preserved. No timing change was made: an earlier automatic return would require overriding the AirPods' conversation-end decision, and no documented release-duration control was identified. Both automatic feature preferences remain supported.

If the selected output changes during a conversation, the cycle is discarded without altering the new device; the former output may retain its reduced level. There is no arbitrary timeout that raises audio during ongoing speech.

## Synchronized volume and hardware viewer: 27 November 2026

The dongle previously applied Windows USB gain while AirPods swipes separately
changed AVRCP gain. The new opt-in mode makes the AirPods the only master gain
stage; the daemon mirrors the Windows percentage and confirmed AirPods level.
The read-only hardware-volume viewer shows the confirmed 0..127 level beneath
the existing slider. It does not create a second control or gain stage.

- The real IF820 endpoint reported hardware volume and mute support (`0x3`).
  The daemon also checks hardware volume support before requesting bypass.
- Native firmware parser/lease/PCM tests, host volume lifecycle and stream
  recovery tests, host self-tests, **27 daemon tests**, and WinUI contract tests
  passed. Release firmware, host, daemon and WinUI builds passed. Tests cover
  legacy defaults, mute during bypass, leases, malformed frames, nonces,
  activation boundaries, queued changes, late responses, failed Windows mirrors,
  phase/epoch barriers, CA ownership and raw-volume rounding preservation.
- The RP2040 bridge was flashed with validated firmware **0.2.0** and returned
  with the expected USB identity. All **575 app payload files** were verified
  during installation; installed daemon, companion and WinUI hashes matched the
  builds. A timestamped app backup was retained. No custom driver or Secure Boot
  configuration was changed. The original standalone executable hash was unchanged.
- The installed host reached `volume_sync=active` and continued Bluetooth audio
  playback with zero reported control drops. Actual down/up swipes produced
  confirmed levels throughout the range, including the maximum and raw 63
  (displayed as 50%), with the Windows percentage following. The user confirmed
  both indicators followed and sound was clear in both earbuds.
- A speech test recorded Windows volume **81 -> 25 -> 15 -> 25 -> 81**, with
  accepted AVRCP values **103 -> 32 -> 19 -> 32 -> 103**. No command confirmation
  was misclassified as a manual gesture during this cycle. The user confirmed
  normal reduction and restoration. CA timing was not changed.
- Visual inspection showed the hardware-volume bar beneath the main slider,
  matching percentages and the synchronized status. Allow Off was enabled through
  the app control, and the Off button became available without changing
  the selected listening mode. Previously enabled heart-rate monitoring was
  restored after installation and fresh readings resumed.

Local evidence is in ignored `windows/logs/unified-volume-*.json` and build logs,
plus the installed daemon log. Firmware UF2 SHA256:
`161f03a4781f59ed97354ce9366bb1777d25cd716b36d7dd268f2a64972b87f6`.

Physical lease expiry, malformed/late hardware replies, pause/mute and repeated
reconnect stress were not injected during this run. Standalone compatibility
with the new firmware was verified by its legacy-default code/tests, not by a
new physical standalone handoff. Accepted AVRCP replies with a different level
currently fail safely; device-specific quantization/limits beyond the observed
AirPods firmware remain to be tested.

## Native Windows volume flyout: 27 November 2026

Successfully mirrored earbud gestures now request the native Windows volume
OSD, including while the app is minimized or hidden in the tray. A dedicated
STA worker uses the shell's show-only COM service; it never sends volume keys
or writes gain/mute. Only the default console output is eligible. Original
gesture timestamps expire after 750 ms, requests coalesce, and shell errors
have a five-second retry cooldown without blocking synchronization or audio.

- A standalone show-only probe on Windows 11 25H2 build 26200.9974 returned
  success with identical master-volume and mute readings before and after.
- The release daemon build and **29 tests** passed, including burst coalescing
  and stale-request expiry. Independent source review checked the COM ABI,
  reference lifetime, queue behavior and the gesture-only call site.
- The update was installed with all **575 payload files** hash-verified and a
  timestamped backup. The installed daemon matched the build. No firmware,
  host companion, custom driver or Secure Boot changes were needed.
- Real earbud swipes reached Windows and logged successful shell display.
  The user confirmed that the native flyout appeared near the bottom of the
  desktop while NTPods was minimized and followed up/down swipes correctly.

The shell interface is undocumented and may become unavailable on another
Windows version; volume synchronization remains independent of its success.
Default-output switches and Explorer failure recovery have source checks but
were not physically induced during this live test. Local evidence is in
ignored `windows/logs/flyout-*.json` and the installed daemon log.

The later app restart also exposed an existing Allow Off initialization gap:
the snapshot defaults to false until an explicit command or feature status is
received, and the app does not persist a per-device feature preference. The
previous validation wording that called it a saved preference was inaccurate.
No startup disable command was found; the UI value alone does not establish
the earbuds' actual setting. Allow Off was re-enabled after this installation.

## VRChat heart-rate OSC chatbox: 27 November 2026

The main app now has a separate **Share heart rate in VRChat** toggle under
heart-rate monitoring. It starts off each daemon session. A dedicated Windows
worker sends fresh readings as `112 bpm` (synthetic example) to the local
VRChat OSC chatbox every two seconds, with notification sounds disabled.

- The release daemon build and **33 tests** passed. New tests check exact OSC
  bytes, a real UDP round trip on an isolated ephemeral loopback port, disabled
  monitoring/sharing, disconnected/stale/warm-up/invalid readings, stalled
  receiver freshness, latest-sample coalescing, unchanged-value refresh, no
  catch-up bursts, send failures and pacing across toggle cycles.
- WinUI contract tests and release build passed. Tests cover command JSON,
  backward-compatible default-off snapshots, sending/error/waiting states and
  expiry when UI events stall. The new UI text is localized in all four existing
  languages. Independent review found no protocol or lock-order defects.
- Installation hash-verified all **575 payload files**, retained a timestamped
  backup and preserved the standalone binary. Installed daemon and WinUI hashes
  matched the builds. No firmware, companion, driver or Secure Boot changes
  were needed.
- The installed app reconnected through IF820 with active volume synchronization,
  current batteries and fresh heart-rate readings after restoring the previously
  enabled monitoring intent. The prior Allow Off setting was restored too.
  Visual inspection confirmed the new toggle beneath monitoring, off, with
  readable explanation/status text and the existing live graph intact.

No real heart-rate reading was sent to VRChat during validation. All network
tests used synthetic data on an ephemeral local port, not VRChat's port 9000.
Live in-game rendering remains for the user's opt-in check. UDP submission
cannot prove reception or chatbox visibility. Local installation checks are
in ignored `windows/logs/osc-installed-*.json`.

The subsequent heart-prefix update changes the message to `♥ 112 bpm` using
UTF-8 U+2665. The exact-packet/loopback test and all 33 daemon tests passed,
including correct OSC padding for the multibyte character. The rebuilt daemon
was installed with all 575 payload files verified. Previously active monitoring
and user-enabled sharing were restored; fresh readings and local sending resumed.
In-game glyph rendering was not independently observed.

## Pairing recovery and obsolete repair requests: 27 November 2026

A later connection failure reproduced with healthy USB interfaces and a working
Bluetooth radio. The standalone diagnostic observed successful ACL connection,
authentication error `0x17` (repeated attempts), then AVDTP security refusal
`0x66`. After stopping retries and a case cooldown, one attempt instead returned
authentication failure `0x05`. The saved peer and bond files had not been erased;
why the existing bond stopped being accepted was not established.

The old bond was backed up locally, the selected peer address preserved, and
the same AirPods paired again while the case flashed white. Pairing and
authentication both returned success, followed by audio and AACP connection.
No factory reset, firmware change, driver or Secure Boot change was needed.
The user confirmed normal sound in both earbuds without repeated chimes.

Recovery also exposed an independent daemon bug: a Repair Connection command
queued during unsuccessful attempts survived until a later successful session,
then immediately tore that session down. Fresh transport attempts now consume
older repair requests before opening; explicit Disconnect cancels them too.
A genuinely newer repair requested during an attempt remains pending.

The release build and existing 33 daemon tests passed. Installation verified all
575 payload files and preserved the standalone companion. A new app launch
reused the repaired bond successfully with battery telemetry, streaming audio,
active volume synchronization and zero reported control drops. The queued-flag
change was source-reviewed; the exact failed-attempt/repair race was not induced
again on the user's hardware. Automatic authentication-failure backoff is not
part of this fix. Pairing backups and diagnostic logs remain local and excluded
from Git.

## Main-app pairing, connection controls and diagnostics: 27 November 2026

The main app now owns the remaining routine IF820 management controls: direct
re-pairing of the selected AirPods, discovery of another pair, Connect,
Disconnect/Stop retries, Restore audio, a saved auto-connect preference, and a
live Debug log window. The standalone executable is retained separately.

- The release daemon build and all **38 tests** passed, including serialized
  lifecycle intent, cancellation, readable failure precedence, bounded logging,
  rotation and existing audio/volume/heart-rate/OSC checks. Host self-tests and
  native connection-guard, pairing-policy and diagnostic-queue tests passed.
  WinUI IPC/file-tail tests and the release build passed.
- Installation verified all **575 payload files**, backed up the prior app and
  retained the standalone. The installed host starts idle and receives explicit
  connection intent from the daemon; no dongle firmware, driver or Secure Boot
  changes were made.
- Live startup reconnected with batteries, device metadata and active hardware
  volume synchronization. Visual inspection confirmed the device toolbar,
  pairing explanation, connection setting, and a separate Debug log window with
  current USB/Bluetooth/audio messages. Pause and Resume worked in that window.
- Turning auto-connect off in Settings persisted the preference while current
  audio stayed connected. Restarting with that preference initialized the USB
  bridge but remained stopped. Manual Connect then restored AACP, batteries and
  synchronized volume while auto-connect remained off.
- The initial live discovery-based re-pair test found no matching result. A
  direct attempt after pairing mode expired returned SSP error `0x18` followed
  by authentication error `0x05`; the host paused retries and retained its
  process. Renewing white-flashing pairing mode and connecting to the known
  address succeeded through the main app. This exposed and motivated separate
  direct re-pair/discovery actions, preservation of the selected address, and
  retention of the first authentication refusal rather than its generic sequel.
- The corrected direct re-pair action subsequently passed on the physical
  AirPods: SSP and authentication both returned `0x00`, AVDTP and AACP opened,
  batteries and volume synchronization returned, and the selected-peer file
  remained valid. Pausing the old connection before white-light preparation was
  necessary in this test. The pairing dialog now requests Disconnect before
  showing those instructions; Cancel restores only a connection that was active
  when the dialog opened. The final first-error latch also displayed the useful
  `0x18` explanation without losing it to the following `0x05` event.
- A later installed-app restart reused the new bond successfully with automatic
  connection enabled. The final dialog was visually checked with readable button
  labels; opening it stopped the link, and Cancel reconnected without replacing
  the bond. The user confirmed clear normal audio in both earbuds and working
  battery/hardware-volume indicators. Heart-rate monitoring and VRChat sharing
  were off before and after this update; no health data was sent during these
  checks.

Debug logging is asynchronous and bounded: the new IF820 log rotates at 2 MiB
with one backup, and the viewer retains at most 2,000 lines/256 KiB. Existing
daemon logs can contain device details. Logs remain local unless the user
copies or shares them. Private logs, bond files and health data are excluded
from this commit. New-device discovery with a second physical pair, physical
USB unplug/replug, and the full 120-second timeout remain unverified on hardware;
deadline and cancellation behavior have native tests.

## Embedded firmware setup: 27 November 2026

The Settings firmware wizard embeds an offline payload with bridge 0.2.0,
RAM-only factory backup firmware, a frozen Python setup helper, the unmodified
Ezurio HCI 1.0.0 image and programmer, and their notices. The main app requires
its complete runtime folder but no additional firmware/SDK/Python installation.

- Rebuilding the bridge from source reproduced the previously validated UF2
  SHA256 `161f03a4781f59ed97354ce9366bb1777d25cd716b36d7dd268f2a64972b87f6`.
  The newly built RAM backup reader is
  `e7826f7fc22cf05e57b0a6896d95b182c564ffb432001b746dbfa5a42f4d8cc6`;
  its RAM-only structure and manifest checksum passed validation. This new
  compiled backup image has not been exercised on a factory dongle.
- All **41 daemon tests** passed, including setup readiness, helper ownership,
  abandoned-request timeout and existing audio/volume/HR checks. The host-owned
  USB handles are closed before the ready acknowledgement, while the integrated
  ownership mutex remains held. A review caught and corrected an unsafe attempt
  to use the Windows driver's process-exit handle closer during maintenance.
- **59 updater checks**, **30 legacy flash-helper checks** and **7 Python setup
  tests** passed. They cover target identity/physical location, missing or
  ambiguous bootloaders, firmware bounds/checksums, stale target revalidation,
  factory preparation ordering, backup failure, and recovery selection. The
  frozen helper's dependency self-test passed without opening hardware.
- WinUI IPC, parser and extraction tests passed against the actual **111-file**
  bundle, including unsafe paths, collisions, corrupted/missing/extra entries,
  malformed output and cache tampering. A test exposed Windows backslashes in
  ZIP names; normalization now precedes strict path checks. That failed test
  originally raised a Windows exception dialog. The test entrypoint now catches
  failures, writes their details to stderr and returns a failing exit code.
- The installed payload verified **577 files**. Read-only inspection from the
  frozen helper and the actual WinUI wizard found the selected NTPods dongle,
  exact serial and nonempty physical USB location paths. The displayed bundled
  version, target mode and review text were visually checked. No firmware is
  written by opening the Settings page or wizard.
- With the user's approval, **Flash selected dongle** updated the connected
  IF820 through the installed wizard using the bundled 0.2.0 bridge image. The
  helper reported successful programming and verified the returned USB identity.
  Maintenance released automatically, the existing AirPods bond reconnected,
  batteries and synchronized volume returned, and heart rate resumed with fresh
  samples. The user confirmed normal clear audio in both earbuds. No new pairing
  was required and VRChat heart-rate sharing remained disabled.
- The original Windows installer build now also includes the IF820 host and
  component notices. PowerShell/YAML/XML checks and a mocked shutdown test
  verified payload declarations and isolation from a separately running
  standalone app. The full legacy driver installer was not built or installed
  during this change; the tested local release is the user-mode portable build.

Factory conversion and its new RAM backup build are implemented and covered by
mocked orchestration tests, but have not been physically tested on a stock
dongle. Cold BOOTSEL recovery is limited to identities verified by a previous
controlled transition; unrelated or unidentified RP2040 disks are blocked. CI
workflow and clean-machine packaging checks are separate from the local results.

## Shared dependency layout: 27 November 2026

The former `windows/pico2w` project is retained under
`windows/archive/pico2w`. Its shared FDK-AAC/LDAC sources and notices moved to
`windows/third-party`, and the pinned Pico SDK/tool bootstrap and TinyUSB patch
moved to `windows/toolchains/pico`. The active IF820 build and release paths now
use those shared locations without depending on the archived board project.
The Pico SDK remains necessary for building the IF820's RP2040 USB bridge.

Validation from the new locations:

- All **492** relocated codec files match their original Git blob hashes.
- The shared bootstrap prepared the pinned SDK and tools and applied the existing
  TinyUSB patch. A fresh IF820 host build and all included self-tests passed.
- Fresh bridge and RAM backup builds passed. Their UF2 SHA256 values remain
  `161f03a4781f59ed97354ce9366bb1777d25cd716b36d7dd268f2a64972b87f6`
  and `e7826f7fc22cf05e57b0a6896d95b182c564ffb432001b746dbfa5a42f4d8cc6`,
  respectively, identical to the pre-relocation images.
- The WinUI build and contract tests passed, including extraction and validation
  of the actual **111-file** embedded setup bundle. Complete app packaging staged
  and hashed **577 files**, including notices from the shared codec directory.
- The archived project's **32** mocked flash-helper checks and panel self-test
  passed without opening device ports. Its complete firmware was not rebuilt.
- Active build, packaging and CI references were checked for dependencies on the
  archived project; none remain. Both CI workflows use the shared bootstrap.

Local logs are `logs/neutral-toolchain-setup.log`, `logs/neutral-host-build.log`,
`logs/neutral-firmware-bundle.log`, `logs/neutral-winui-build.log`,
`logs/neutral-contract-tests.log` and `logs/neutral-package.log`. The local WinUI
build retained existing nullable/platform warnings and could not query NuGet's
vulnerability service; compilation and tests succeeded. Clean-run CI evidence is
recorded by the workflow on the relocation commit.

Earlier physical validation entries describe the binaries used at the time.
This source relocation did not flash hardware or replace the installed app.

## Intermittent playback and queued latency: 27 November 2026

A 12-minute user-provided log contained two new bursts of twelve failed media
sends, followed by stream recovery. The reported false-to-true streaming
intervals were approximately 262 ms and 994 ms. USB drop/overrun counters and
the host underrun counter remained zero. The bursts were 193 seconds apart;
two observations do not establish a fixed periodic fault.

An offline reproduction using the production 265 kbit/s, 48 kHz stereo,
480-sample AAC-ELD configuration produced **29 oversized packets** in 120,000
access units (20 minutes of deterministic test audio). The old 400-byte estimate
allowed packets of 987–997 bytes despite a 986-byte payload budget. The host's
existing failure path retries an unsuccessful packet before suspend/restart
recovery. The historical logs omitted failed-send status and packet size, so
the exact cause of those failures remains unconfirmed. In particular, the live
updated connection reports a **1011-byte negotiated payload limit**: the
fixture's largest packet would fit that Bluetooth limit despite violating the
host's intended 986-byte budget. Do not present this first fixture as a
reproduction of the historical Bluetooth rejection.

A broader deterministic tone/noise/chirp/pulse/transient fixture produced
**152 packets over 1011 bytes in 1,000,000 frames**, with a maximum of
**1143 bytes**. Its first offending packet combined 560- and 474-byte access
units plus eight header bytes: **1042 bytes**. BTstack's media-send bounds check
would reject that packet with status `0x07` at the observed negotiated limit.
This reproduces the suspected transport-rejection mechanism as well as the
local packet-budget defect, while the historical failures' exact status remains
unavailable. Synthetic reproduction evidence is
`logs/eld-packing-repro/search-output.txt`.

The correction encodes to a separate bounded buffer, checks each actual access
unit against the media payload limit and carries an unfitting unit into the
next packet. It preserves codec settings, access-unit order and sequence, and
advances RTP time only for frames successfully sent. New diagnostics include
failed-send status, payload size and limit. Stale send-ready events cannot send
an empty packet.

The log also showed 140–240 ms of queued PCM, averaging 171 ms. Startup and
recovery could fill the queue before streaming and retain that delay. PCM now
waits for an active stream before entering the host queue; a confirmed fresh
START discards stale queued PCM and reprimes playback. Repeated START
notifications preserve active audio. The 24-slot capacity and bitrate remain
unchanged; the final startup margin is 60 ms as explained below. No continuous
resampling or aggressive capacity reduction is introduced. Boundary discards are
reported separately from overflow loss, and `queued_ms` exposes actual host
buffer occupancy.

The codec regression decoded all **120,000 access units** in order, with an
encoded-byte hash matching the source stream, correct 12-bit sequence wrapping
and frame-based RTP accounting. The 29 previously oversized combinations were
carried without truncation. Exact-fit and smaller-payload boundary checks also
passed. The production fill function also passed an independent-encoder
comparison through 6,000 input frames, including actual deferred-frame handling,
exactly-once PCM/pacing accounting and a smaller 384-byte payload case.
A second checked-in 10,000-frame transient fixture produced two old packets
above the measured 1011-byte peer limit (maximum 1045 bytes); the corrected path
decoded all frames with intact byte order, sequence and timestamp accounting.

The complete host build/self-tests and stream-recovery tests passed. START
boundary tests cover paused input, full/partial queued audio, duplicate START,
unchanged prefill, overflow/underflow and preservation of bridge control frames.
The staged installation's **577 files** were hash-verified. Local evidence is
`logs/playback-fix-build.log` and `logs/eld-packing-repro/output.txt`.

These offline results do not measure acoustic end-to-end latency or establish
long-running wireless reliability.

After the user approved installation, all 577 installed files were verified and
the existing bond reconnected automatically after one initially rejected
connection attempt. Initial live host queue measurements were approximately
**30–45 ms**, versus 140–240 ms in the supplied log. The user confirmed
**"Clear audio, and noticeably more responsive."** No firmware was flashed.
Over the first **9m13.7s**, send errors, overflow drops and USB counters remained
zero, with no stream-recovery restart. One separate **480-frame (10 ms) host
underrun** occurred after about 5m55s, followed by reprime. Before it, the USB
input clock was approximately 27–40 ppm slower than host consumption (the
estimate varies with the observation window); the queue gradually lost roughly
10–14 ms of margin amid about 15 ms of observed scheduling variation.

The final installed refinement therefore increases startup prefill from **40 to
60 ms**, retaining the full 240 ms capacity and the stale-buffer correction.
All host tests, including six-frame prefill and both codec fixtures, passed;
all 577 files were verified during installation. This adds scheduling margin
without claiming to eliminate independent-clock drift. Continuous clock
matching/resampling remains unimplemented and longer runs may still need
occasional reprime. The original one-second restart mechanism and this short
buffer-underrun case must be distinguished when evaluating further reports.

## Playback stops while controls remain connected: 28 November 2026

The supplied seven-minute log contains no failed media sends. A separate live
log then records `Media stalled: codec=4 last_status=0x00` at 12:41:01 UTC,
followed by `bt_streaming=false`; microphone and control traffic continue.
Playback never resumes by itself. Reconnecting through the main app's
`repair_connection` command restores streaming, and the user confirms sound
in both earbuds. No pairing reset or firmware update was needed.

The host's old watchdog treats about 110 ms without a CAN_SEND callback as a
reason to discard the encoded packet, reset AAC-ELD/RTP state and stop the
playback timer before attempting SUSPEND. A failed or rejected SUSPEND, a
missing response, or a failed recovery START can then leave playback stopped.
Those outcome messages were only printed to discarded stdout, so the live log
cannot establish which recovery branch failed. Zero send errors distinguish
this incident from a packet rejected by the media-send API; the original cause
of the delayed callback remains unknown.

The correction retains the pending encoded packet and the accepted START,
re-requesting CAN_SEND at bounded intervals while the current media endpoint
remains STREAMING. Successful delivery continues the original codec and RTP
sequence. Actual peer SUSPEND, endpoint closure and disconnect still stop
playback. Wait/recovery duration and signaling diagnostics make future failures
visible in the app's Debug log. A notification retry cannot create missing
Bluetooth credits or repair a genuinely failed radio link.

The full host build/self-tests and stream authorization tests passed. The new
regression exercises the production pending-send branch with 350 ms of delayed
readiness, checks exact packet/pending-unit/encoder/sequence preservation, then
uses the real AAC-ELD send-completion path to verify exactly-once delivery and
RTP advancement. It also covers synchronous callbacks, late callbacks after
peer cancellation, bounded retry pacing and timer wrap. Existing packet-size,
codec, START-buffer, microphone and heart-rate tests remain passing.

Installed the updated host through the main app's user installer with all 577
payload files verified and settings/pairing retained. The installed host SHA-256
is `A2DC4F079E9BF4BAE49FD5358FF2440455B8ACC3C3511F3345CB009C2799394A`.
Playback, microphone and volume synchronization reconnected; the user confirmed
clear audio in both earbuds after installation. The firmware and separately
retained standalone installation were unchanged. This short live check and the
deterministic delayed-callback tests do not establish long-term radio reliability.

The earlier attachment also contains one 10 ms underrun and one 100 ms host
queue-overflow loss. These are distinct from the persistent stopped-stream
failure; this correction does not claim to eliminate scheduling delays,
wireless interference or the independent-clock drift documented above.

## Source-clock pacing and software timing (2026-11-28)

The host now learns the USB PCM arrival rate relative to its monotonic clock
and adjusts AAC-ELD packet pacing, with a slow queue correction. PCM is not
resampled; the negotiated 48 kHz stereo codec and 265 kb/s setting are unchanged.
The initial queue target is 30 ms (previously 60 ms), with a 2 ms timer and at
most one 10 ms access unit per timer tick. An actual input underrun raises the
target by 10 ms, up to 60 ms, for the current Bluetooth stream.

The first 40 ms experiment exposed a separate phase error: short stalls could
clip the old 40 ms allowance limit and permanently add buffered latency. Three
observed increments were 1,700, 1,510 and 1,791 frames. The timer maximum stayed
22 ms; there was no source loss or logged 100 ms media wait, so the exact cause
of those shorter stalls is unproven. The corrected engine retains earned
allowance up to the 240 ms PCM capacity while USB or real queued tail is active.
It catches up within existing send authorization, without resetting the codec,
skipping PCM or spending future allowance. Fully idle synthetic audio keeps a
40 ms bound. Longer outages can still exhaust buffers.

Validation passed:

- Full host build/self-tests, including real FDK access-unit byte/order checks,
  payload limits, START/underrun behavior, bridge arrival/loss accounting and
  delayed CAN_SEND packet/RTP preservation.
- 94 simulated hours across clock offsets up to +/-200 ppm, clock reversals,
  input/timer jitter, fractional accounting and timer wrap. At the experimental
  20 ms target, the worst remaining queue margin was only 1.875 ms; 30 ms remains
  the default rather than treating that experimental result as hardware proof.
- Separate scheduling stalls and blocked CAN_SEND with continuing 2 ms ticks,
  exact PCM/allowance conservation, bounded catch-up, and USB stop during a
  stalled tail followed by quick restart. The old cap reproduces excess latency.
- Quiet-marker recognition across chunk/codec boundaries, filtering, gain,
  startup fades and fractional rate changes; bounded JSON diagnostics; Python
  correlation and endpoint-selection tests.

Three live software probes on the 30 ms build completed at 14:06:16 UTC:

| Measured interval | Minimum | Median | Maximum |
| --- | ---: | ---: | ---: |
| Render submission to host PCM admission | 33.895 ms | 38.745 ms | 45.744 ms |
| Host PCM admission to encoder ingestion | 25.103 ms | 29.277 ms | 31.071 ms |
| Render submission to encoder ingestion | 64.966 ms | 68.022 ms | 70.847 ms |

These use a common Windows QPC clock and an inferred first marker sample, with
reported symbol-phase bounds. USB/Bluetooth streaming was already running;
this was not a cold connection/startup measurement. The user confirmed clear
tones in both earbuds and noticed the expected short noise marker before them.
No microphone was opened or audio recorded. Application click handling,
encoder output delay, Bluetooth delivery and AirPods playout are excluded;
**these numbers are not acoustic or click-to-sound latency**. There is no
comparable pre-change acoustic measurement from which to claim a measured
end-to-end improvement. The nominal host prefill reduction is 30 ms.

The final pause/resume safeguard and additional wait/debt diagnostics were
installed at 14:10:59 UTC through the main app installer, with all 577 payload
files verified and pairing/settings retained. Installed host SHA-256:
`CE9C4F4E24CB59DBB8F4C18CE570618781474ABF043783A189FE2D2AD6AE86EA`.
Firmware and the retained standalone installation were unchanged.

From START at 14:11:19.435 through 14:21:28.841 UTC (609.4 seconds), 610
playback reports recorded zero drops, underruns and send errors. The raw PCM
queue averaged 30.46 ms, with a maximum sampled occupancy of 48 ms; there was
no disconnect, new bridge RX eviction, sequence gap or clipped allowance.
The timer maximum reached 33 ms. At 14:20:00.787, the sampled send-wait maximum
reached 73 ms and retained allowance peaked at 77 ms. The surrounding one-second
reports showed 19, 25 and 28 ms queued and 100 packets sent per interval,
demonstrating recovery without the earlier persistent backlog. These sampled
counters do not establish what the AirPods' DAC did during the wait.

The user confirmed normal audio was clear and responsive in both earbuds,
including pause/resume. Microphone decoding errors stayed zero and its packet
drop counter did not increase. The separate USB microphone underrun counter
rose from 26 to 29; this playback change does not establish glitch-free capture
or resolve that independently paced path. Longer playback/calls under varying
system and radio load remain unverified.

The clean [GitHub build and tests](https://github.com/neededxd/ntpods/actions/runs/46153625335)
passed for implementation commit `c21813f1ec22ebb8af5c01fd4c7fcc36d51bddc9`,
and produced the complete portable Windows app. The subsequent documentation
update does not change executable source or build configuration.

See [clock matching and measurement details](CLOCK-SYNCHRONIZATION.md) for the
design, reproducible probe command, and the limits of host-only timing.

## Automatic playback recovery after transport stalls (28 November 2026)

Two later user captures exposed a limit of the non-destructive media retry.
The 18:12-18:15 UTC capture contains repeated 4.77-4.84 second send waits. In
the 18:34 UTC incident, individual waits were only 155 and 217 ms, but their
cumulative service deficit exhausted the 240 ms queue: 22,032 stereo PCM
frames were dropped (459 ms) and 21,073 pacing-allowance frames were clipped
(439 ms). These are overlapping accounting measures, not additive delays.
USB loss counters and the timer maximum did not increase during that incident.
After both incidents RTP submissions resumed, but the user still heard no
audio. An ordinary saved-pairing reconnect restored both earbuds; a bond reset
was unnecessary. The logs establish transport starvation, not its RF cause or
the AirPods' internal playback state.

The host now watches current send waits and new loss within a two-second
window. It requests recovery after a one-second send wait, or after both PCM
loss and clipped allowance reach 200 ms with a recent send wait of at least
100 ms. The loss rule has a three-second startup grace period. It is enabled
only for authorized AAC-ELD streaming with fresh USB playback input. Normal
short waits retain the existing readiness retry and packet-preservation path.

Recovery tears down the selected peer's ACL and lets the existing saved-peer
retry reconnect after three seconds. It retains the bond and authentication
policy. A 15/30/60-second escalating cooldown survives stream resets; a
sustained healthy interval clears the escalation. Stop, pairing, peer SUSPEND,
and USB/gain boundaries cancel pending damage detections. An ACL disconnect
that has not completed after sixty seconds requests a bounded host restart;
this also limits repeated controller failures across process lifetimes.
These are transport-damage heuristics, not acoustic-silence detection.

Host shutdown now continues servicing BTstack's asynchronous power-off until
OFF, with a 1.5-second fallback. Previously it requested OFF and immediately
exited the run loop, potentially interrupting the controller teardown before
the next host's HCI Reset. No firmware change is required.

Validation: the full host self-test passed, including production recovery
dispatch with the recorded 155/217 ms burst, successful-send retry behavior,
packetization/decoder fixtures and Stop cancellation. The clock simulations
also passed. Dedicated recovery tests cover the exact rolling window,
cooldown/backoff, historical counters, warmup, dense polling, rate changes and
clock rollover. The shutdown test uses the real BTstack HCI implementation
and Windows run loop with a fake transport: accepted disconnect reached OFF
in 64 ms; an unresponsive controller used BTstack's 1002 ms watchdog; the
independent fallback completed in 1504 ms. These tests open no hardware ports.

Installed at 18:44:38 UTC, with all 577 payload files verified and a rollback
backup. Installed host SHA-256:
`951259A1A43BAA12CAD0DF986EA7EF04F6FF30DC1190D861CFF00AFDE6BAC998`.
The retained standalone installation and dongle firmware were unchanged.
The initial connection encountered a remote refusal, retried using the saved
bond, and reached playback/control readiness at 18:45:04 UTC.

The live kitchen/return test reproduced transport damage. At 18:45:33.736 UTC
the new guard fired on the accumulated-loss rule (10,944 dropped PCM frames,
9,679 clipped allowance frames, current send wait only 136 ms). The ACL closed
at 18:45:34.127; the saved-peer retry began at 18:45:37.128; authentication
succeeded and playback START was accepted at 18:45:38.596. Playback resumed
4.860 seconds after the trigger, without restarting the host or deleting the
bond. Controls were subscribed again at 18:45:40.725 and volume synchronization
was active. The user confirmed audio recovered automatically, without pressing
Restore audio. Through 18:46:17 UTC, loss/debt counters did not increase again,
with zero underruns/send errors and a 30 ms target. This validates this physical
failure/recovery episode; it does not establish detection of silence without
observable transport damage or reliable audio outside usable radio range.

## Recovery after host playback interruption (28 November 2026)

A later incident occurred while the user stayed in the same room. At
19:56:01.875 UTC the audio timer's recorded maximum rose from 134 to 234 ms.
At 19:56:02.870 the reader queue had evicted another 188 packets, the main PCM
queue had lost 5,760 stereo frames (120 ms), and pacing allowance clipping had
increased by 13,844 frames (288.42 ms). These loss/time-accounting measures
overlap; they must not be added into a latency estimate. Send-wait maximum
remained 92 ms and there were no media-wait warnings, new firmware playback
drops or stream/volume boundary events. This supports a host-loop/backlog
interruption, but does not identify the blocking component or Windows cause.

The original recovery rule missed this pattern: it required a recent 100 ms
Bluetooth send wait and 200 ms local PCM loss. The user selected Restore audio
at 19:56:48.437; START was accepted at 19:56:56.348 and the user confirmed sound
returned. RTP submissions had continued before repair, so send counters alone
cannot prove that the earbuds were rendering audio.

A separate host-loss rule now requires at least 100 ms of actual lost PCM
and 200 ms of clipped allowance within two seconds, corroborated by a newly
observed timer interval of at least 200 ms or new reader-side PCM eviction.
It retains the three-second startup grace, cooldown, saved-bond reconnect and
existing Bluetooth rule. It counts the reader's exact `playback_evicted_frames`
plus main-queue overflow; eviction of control packets and intentional playback
discards do not count. The debug log now includes `bridge_lost_frames` to make
that distinction visible. The original capture only records packet evictions,
so its exact reader-side PCM loss cannot be reconstructed.

The timer interval is consumed once rather than reusing a lifetime maximum.
Reader generations and either loss counter rolling back reset the baseline.
The detector survives transient reprime/underrun and up to 750 ms since the
last actual reader PCM arrival; it does not mistake draining old queued audio
for fresh USB input. Stop, pairing, SUSPEND and real USB/gain/START boundaries
still cancel recovery evidence. Codec quality and the normal 30 ms buffer
target are unchanged. This is damage-triggered recovery, not detection of
arbitrary acoustic silence, and it does not eliminate the original scheduling
interruption.

Validation: the full Windows host build and self-test passed. Production
observer/dispatch tests replay the 234 ms gap followed by 5,760 lost / 13,844
clipped frames without a qualifying Bluetooth wait. They also cover exact
reader PCM loss, control/intentional discard exclusions, independent counter
regression, generation changes, stale input, boundaries and cooldown. Pure
guard tests cover threshold edges, expired host evidence, harmless gaps,
warmup, clock wrap and escalation. Existing clock simulations, AAC-ELD
packetization/decoder fixtures and actual BTstack graceful-shutdown tests pass.
The host scheduling incident has not been deliberately reproduced on hardware.

Installed at 20:08:45 UTC with all 577 payload files verified and a rollback
backup. Installed host SHA-256:
`A2C4887E9E15F7DB4568E2D735BE6A793BC09C0D9230A5849D6D1D16910A9030`.
The saved-peer connection accepted START at 20:08:50.949 and control readiness
returned at 20:08:53.100. Through 20:10:10 UTC, live counters show zero local
PCM loss, underruns, clipped allowance and send errors, with a 30 ms target
and a maximum timer interval of 4 ms. Historical reader startup loss remained
constant and did not cause a false recovery. The user confirmed normal audio
was clear in both earbuds after installation. This verifies ordinary playback
after the change; automatic recovery from this specific host interruption is
covered by the recorded-counter regression, not a reproduced physical stall.

## Microphone gain control (29 November 2026, local time)

The main app's Volume card now includes an IF820-only microphone gain slider
from 0 to +24 dB in 1 dB steps. Default 0 dB is sample-identical to the old path.
The Windows host applies gain after AAC-ELD microphone decoding, before sending
mono PCM to the dongle's USB capture endpoint. Live changes ramp over 640
samples (10 ms at the measured 64 kHz delivery clock); there is no added audio
queue, AGC, gate or codec change. Saturation prevents signed-sample wrap, but
excessive boost can still clip loud input. Playback volume is independent.

The daemon validates the setting and saves it in the current user's
`NTPods/if820-mic-gain.json`. Each fresh idle host receives the saved setting
before the daemon requests connection. An older host remains usable with the
control unavailable. UI snapshots report fresh host-confirmed gain, not a saved
or merely requested value. Failed commands do not overwrite the saved setting;
persistence failures are reported explicitly. The installer retains the file
and includes it in subsequent user-data backups. Firmware is unchanged.

Validation passed: the WinUI build and cross-language contract tests, all 45
daemon tests (including atomic preference replacement, restore and failures),
and the full host self-test. DSP cases cover all 65,536 samples at unity, known
6/12/24 dB values, both saturation limits, zero input, ramp chunk boundaries,
mid-ramp changes and microphone reset. Protocol cases reject fractional,
negative, excessive and malformed values. Existing codec and automatic audio
recovery checks also passed.

Installed at 22:35:56 UTC on 28 November (00:35:56 local on 29 November), with
577 payload files verified. Host SHA-256:
`564637CFA70E523706DED7D8658F8A612EF5FB4CB88F6EFF4423F15ED92F5FB0`.
After reconnect, microphone reports initially showed equal input/output peaks
at 0 dB. A live `SetMicGain { db: 3 }` command arrived at 22:36:14.739 UTC.
Subsequent reports confirmed +3 dB: for example, input peak 709 became 1,001,
consistent with the expected amplitude multiplier. At 22:36:59 UTC, decoding
and clipping counters remained zero, as did playback loss and underruns.
No microphone recording was saved. Automated visual inspection was stopped
with Escape. The user continued adjusting the control afterward, and subsequent
gain changes were reflected in both host reports and the saved preference.

## Release link-time optimization (29 November 2026)

Release builds now enable CMake IPO for the IF820 host, BTstack, FDK AAC,
LDAC, the RP2040 bridge and the RAM backup utility. Actual compiler commands
confirm `/O2 /GL /fp:precise` on Windows and `-O3 -flto=auto` for firmware
C/C++ sources, including the SDK and TinyUSB. Debug flags and boot-stage
assembly are unchanged. The firmware retains SDK libc wrapper entry points
that GNU `--wrap` resolves after LTO; otherwise whole-program elimination
would remove definitions needed by non-LTO library code.

The host's full codec/control self-tests, clock simulations, recovery tests
and graceful-shutdown integration tests passed against the optimized binaries.
Both firmware build scripts passed. ELF inspection confirmed the application
audio callbacks survived optimization and there were no unresolved symbols.
The bridge UF2 targets RP2040 flash; the backup UF2 remains entirely in SRAM.
Firmware framing/gain tests, 45 daemon tests, 30 flash-helper checks, 59 mocked
firmware-transition checks and the WinUI contracts passed. The rebuilt WinUI
assembly embeds the verified 111-file setup bundle containing the LTO firmware.
The portable package was rebuilt with 577 payload files checked against the
staged manifest. Existing compiler warnings remain; the WinUI build also reported
an unavailable NuGet advisory lookup, without failing the cached-package build.

| Build output | Before LTO | After LTO |
| --- | ---: | ---: |
| Windows audio host executable | 1,862,144 bytes | 1,828,864 bytes |
| RP2040 bridge UF2 | 68,096 bytes | 95,744 bytes |
| RP2040 RAM backup UF2 | 183,296 bytes | 203,776 bytes |

LTO increases firmware size in this build; smaller code is not assumed.
These are build and software checks, not a measured firmware/codec speedup.
The daemon's separate optimization comparison is recorded in
[RUST-OPTIMIZATION.md](RUST-OPTIMIZATION.md); its selected `opt-level = 3` used
10.1-44.8% less median time in the tested protocol CPU paths, with a 36.3% larger
executable than the `s` build using the same LTO settings. No optimized firmware has been
flashed or installed during these initial build checks; the subsequent authorized
installation and physical playback check are recorded below.

### Installation and bridge update

Installed the optimized app at 01:48:13 UTC on 29 November (03:48 local), with
all 577 payload files verified and rollback backup
`%LOCALAPPDATA%/NTPods/backups/20261129-034806-ab69de84`.
Installed daemon SHA-256:
`75B48AFB4C88A298F334AC6BB1461A8EF5DFE152B5541D796DEF39343FFBEC29`.
Installed audio host SHA-256:
`949EA71A4F9071519FB2E10984F43910EC381FE7620676A4EFFF73CE4B0DB2A5`.

The app's firmware-update lease released audio before the reviewed IF820 was
matched by serial and physical USB location, switched to BOOTSEL, and updated
with bridge SHA-256
`F65F6156836F471B3D7406A54F1781E6FC3BD65EA55F02EEA71C2AD4DA5AB03B`.
USB audio/serial enumeration returned successfully. This verifies the update
transition and running device, not a separate flash byte readback. The radio
firmware and saved AirPods pairing were retained; the standalone app remains
available.

The user confirmed clear normal playback in both earbuds. At 01:51:34 UTC,
the installed app reported connected IF820 audio, both earbud batteries,
active hardware-volume synchronization, microphone availability and fresh
streaming heart-rate readings. During the observed post-reconnect playback,
USB playback drops, UART overruns, host underruns and send errors stayed zero.
Startup reader-loss counters remained constant after playback began. No test
tone or microphone recording was made; duplex capture and long-duration
recovery with this optimized firmware have not been re-tested.

## Repeated transport damage during reconnect (29 November 2026)

The supplied 19:47-19:52 UTC capture shows one automatic recovery at
19:52:13.032, followed by an accepted START at 19:52:20.823. During the new
stream's first three seconds, media waits reached 206 ms and 120 ms; local
PCM loss rose by 17,616 frames (367 ms), and clipped pacing allowance rose
by 16,416 frames (342 ms). These measures overlap and are not additive.
The old guard advanced its counter baselines but discarded this entire
burst during its three-second startup grace. Nothing remained pending when
the first recovery's 15-second cooldown expired. Later RTP submissions
continued, which cannot establish whether the AirPods were audibly playing.

After a committed automatic recovery, the guard now retains warmup damage
corroborated by a recent media send wait. It uses the existing 200 ms PCM-loss
and 200 ms clipped-allowance thresholds, with a wait of at least 100 ms in
the preceding two seconds. A qualifying burst remains pending through
cooldown even if sends resume. The existing recovery history identifies this
period even when reconnection takes longer than the cooldown; 120 seconds of
healthy streaming clears that history. Initial startup and host-only warmup
damage retain their grace period. Stop, SUSPEND, stale USB input and explicit
stream boundaries still cancel pending evidence. The 15/30/60-second retry
limits, saved bond, codec quality and normal buffer target are unchanged.
A new diagnostic reports a pending retry's cause, stream age and remaining
cooldown, once per detection.

The recorded reconnect regression failed against the original header and
passes with the fix. The production bridge observer/dispatch fixture also
replays the burst, verifies a second disconnect at cooldown expiry, and
checks that unchanged lifetime counters do not cause another retry. Tests
cover initial/host-only startup exclusions, stale wait evidence, cancellation,
slow reconnection, capped escalation and restoration of ordinary startup
protection after healthy playback. The complete Release/LTO host build,
codec/control self-tests, clock simulations and BTstack shutdown tests pass.

Installed at 20:02:47 UTC (22:02 local), with all 577 payload files verified
and a rollback backup. Installed host SHA-256:
`70583B3DDCFEAA6DB03A26871E23155F567684A0E063423B4EF93B3054163FF4`.
No firmware update was needed. At 20:03:26 UTC the app reported connected
IF820 audio, both earbud batteries and active hardware-volume synchronization.
Playback counters through 20:03:50 showed zero local drops, underruns, clipped
allowance and send errors. The user answered the range/return test request
with "Audio returned and stayed working." The observed post-install log did
not reproduce the severe reconnect burst or a second automatic retry; that
specific path is covered by the regression replay, not a claimed physical
fault injection. Microphone capture and heart-rate monitoring were inactive
during this check.

## Windows sleep and IF820 reconnection, 3 December 2026

After the overnight sleep, the old companion shut down its controller at
09:25:35 UTC. Later launches exited before sending an initial status. Windows
listed both serial interfaces as present and healthy. A probe that held the
same ports exclusively could read the cached serial configuration, but changing
line settings, toggling DTR and writing to either port all returned Win32 error
31. A physical replug restored USB communication. The existing bond then
authenticated successfully, and NTPods reported active Bluetooth playback and
both earbud batteries. No re-pair command was issued.

To repeat the end-to-end check, enable automatic connection, verify connected
audio, put the AirPods away and put Windows to sleep. After waking Windows,
take the AirPods out and play audio without pressing Connect. In **Debug log**
look for the Windows power transition, a fresh radio-ready status, successful
authentication and `Media START accepted`. Check that sound plays through both
earbuds. For a separate negative check, use **Stop retries** before sleeping
and verify that NTPods waits for **Connect** after wake.

## Stereo playback across microphone release, 4 December 2026

On an IF820 with bridge 0.2.1 and AirPods Pro 3, a 20-second test alternated a
quiet 440 Hz tone on the left with 660 Hz on the right. It opened the Windows
capture endpoint three seconds in and closed it three seconds later while the
same render stream continued. On the earlier host, the listener lost the left
tone. The test saved no microphone samples.

On the updated host, Windows briefly closed and reopened capture at startup.
The host submitted one AirPods mic START across those transitions. When
Windows released capture at six seconds, the host stopped local delivery and
kept the uplink armed during playback. During the 20-second check the host
submitted no mic STOP and reported zero playback drops, underruns or send
errors. The listener confirmed both tones stayed audible through the final
pairs.

## Pending or unverified

The physical standalone tests above used the separately retained development binary. A fresh source checkout builds the current shared host implementation for both standalone and integrated use; repeat the standalone device tests before declaring a new binary validated.

- Hearing-assistance enable/configuration on the real AirPods. The raw ATT path is implemented, but it was **not physically enabled or tested**.
- Device-by-device confirmation of every upstream feature, including behavior beyond the confirmed ANC commands and microphone modes.
- Physical USB unplug/replug during playback or a call, repeated mode changes, and multiple-dongle behavior.
- Extended calls/workouts, sleep/resume and new Windows sign-in behavior.

The results establish the main app's core IF820 route, live telemetry, heart rate and short duplex audio. They do not establish complete physical feature parity.
