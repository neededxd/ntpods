# Validation record

Prepared on **6 November 2026** for Raspberry Pi Pico 2 W and AirPods Pro 3.

## Completed software checks

- Compiled the custom firmware in Release mode using the pinned Pico SDK 2.1.1, Arm GCC 14.2.Rel1 and picotool/pioasm 2.1.1. The mandatory upstream TinyUSB panic patch is applied.
- `picotool info -a` identifies the generated image as `pico2_w`, RP2350 Arm Secure. This is the MCU image type; it does not change Windows Secure Boot.
- Verified SHA-256 and UF2 headers, family identifiers, block numbering, payload alignment, flash bounds and the recognized RP2350 E10 workaround block for both custom and upstream images.
- **32 flash-helper tests passed**, including malformed images, incorrect hashes, unsupported boards, path traversal, ordinary/nonmatching drives and ambiguous board selection. `-VerifyOnly` performs no device write.
- Native command/telemetry tests passed with MSVC `/W4 /WX /RTC1`, including invalid modes, duplicate/unknown keys, truncated JSON and battery frames, unknown battery values and **100,000 deterministic malformed inputs**.
- Windows control-panel protocol tests and UI construction/status/disconnect smoke tests passed. A render of the actual controls was visually inspected.
- Independent source review identified and corrected two integration issues: closing the previous AAP channel when pairing/releasing A2DP, and preventing diagnostic logs from splitting protocol response lines. Stale L2CAP channel events are filtered by channel ID.
- Reviewed automatic saved-peer retry against BTstack's pending-connection handling. No unrelated peers are scanned by the reconnect timer.

The original codec sources emitted compiler/CMake warnings during the initial build; the new control modules compiled without warnings. No claim is made that the inherited codecs or the firmware as a whole have been exhaustively verified.

## Original local build artifacts

These images were validated in the original local workspace. Generated binaries are not committed to this source fork; build the custom image or use `scripts/Download-RecoveryFirmware.ps1` for the pinned unchanged upstream image.

| Image | Bytes | SHA-256 |
|---|---:|---|
| `NTPods-Pico2W.uf2` | 3,188,224 | `f3303d41c18356239732d3a66699562e8e87899f483b563046c56d280af55619` |
| `USBPods-Pico2W-v1.0.0.uf2` | 3,182,080 | `b9ff47d45aed5ba31692d1c7e0e137ad8d197a4dcc5531a5c50bf01b8db58d5a` |

Rebuilding can change the binary hash; the build script updates `dist/firmware-manifest.json` and `dist/SHA256SUMS.txt`. This record describes the original local build above, not an independently rebuilt artifact from the source fork.

## Source-fork migration checks

On 26 November 2026, all **526 firmware files** copied into this source fork matched the original local source byte for byte. The relocated flash-helper suite passed all **32 checks**, the control-panel self-test passed, and the native protocol tests passed with `/W4 /WX /RTC1`, including **100,000 malformed inputs**. All eight PowerShell scripts/tests parsed successfully.

The recovery preparation script was exercised against an existing copy of the pinned upstream image and validated its SHA-256 and RP2350 UF2 structure without accessing a board. Its download URL and digest were checked against the upstream v1.0.0 GitHub release metadata; a fresh network download was not repeated. Generated test outputs and images are ignored. The whole Pico firmware was not rebuilt during migration; the earlier build evidence above applies to the matching firmware sources.

## Hardware acceptance: still pending

No Pico BOOTSEL drive was detected, and no board was flashed or audio tested in this session. The upstream author reports tests with the matching board/model/OS, but those do not validate these local changes.

1. Flash the custom UF2 and confirm a USB headset plus COM port appear.
2. Pair AirPods Pro 3 and check left/right playback.
3. Record the microphone while playing music; verify intelligible capture and sustained stereo playback.
4. Open the panel, check battery updates and switch listening modes. Confirm reported mode follows the actual AirPods mode.
5. Close the panel and verify audio continues.
6. Unplug/replug normally and verify reconnection without opening any app.
7. Put the AirPods in the case, reopen it, and verify recovery. Re-pair and confirm the microphone/control channel follows the new session.
8. Exercise a longer call and Windows sleep/wake. If a problem appears, capture the panel's diagnostic log and compare with the separately downloaded upstream firmware.
