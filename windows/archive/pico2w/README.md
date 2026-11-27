# NTPods Pico 2 W

This is the **archived Pico 2 W hardware project**, retained for source history
and optional development. The active dongle is the [IF820](../../if820/README.md).
Its builds do not depend on this archive. Shared codecs now live in
[`../../third-party`](../../third-party/README.md), and SDK/compiler setup lives
in [`../../toolchains/pico`](../../toolchains/pico/README.md).

USB audio and optional AirPods controls for a **Raspberry Pi Pico 2 W + AirPods Pro 3**, using Windows' built-in USB Audio and USB serial drivers. The dongle owns the Bluetooth connection. The Windows control panel is an ordinary user-mode process; audio works with it closed.

Start with [START-HERE.txt](START-HERE.txt). This fork contains source; generated images and build caches are not committed. Run **BUILD-FIRMWARE.cmd** first to produce `dist/NTPods-Pico2W.uf2` and its verification manifest. See the prerequisites below.

## First use

1. Hold **BOOTSEL** while plugging the Pico 2 W into the PC with a USB **data** cable. Release it when the `RP2350` drive appears.
2. Run **FLASH-PICO.cmd**. It validates the image hash, RP2350 family and flash bounds before copying it to the detected BOOTSEL drive. The transfer replaces the firmware on that board. Alternatively, drag `dist/NTPods-Pico2W.uf2` onto the drive.
3. Let the board reboot. Put the AirPods Pro 3 into pairing mode nearby. A fresh dongle scans automatically. To replace its current pairing, hold BOOTSEL for more than one second during normal operation, then release it; this forgets the current slot's peer and starts scanning. Keep other Bluetooth audio devices out of pairing mode during discovery.
4. Select **NTPods Pico** in Windows Settings > System > Sound for **output and input**. Select it inside applications that use their own device selection. Pair to the dongle, rather than through Windows' Bluetooth settings; if another computer/phone takes the connection, disconnect it there while testing.
5. Allow approximately ten seconds after power-on for the microphone decoder to initialize. Test playback and microphone capture together.

On subsequent use, connect the cable normally without holding BOOTSEL. Pairing is stored on the board. This build retries the saved AirPods on boot and after connection loss. The default Windows audio selection is a user choice; the firmware does not change other devices' defaults.

**No NTPods driver installation, Test Mode, administrator access or Secure Boot change is needed for this USB setup.** Do not run the original Windows driver's installer for it. This project does not uninstall existing drivers or change boot configuration.

## Optional controls

Run **OPEN-CONTROLS.cmd**, select the Pico's COM port, and click **Connect**. Look for `NTPods Pico Controls` in Device Manager if the port description is unavailable. The panel never automatically opens an unrelated COM port. Close other serial terminals using the port first.

- Left/right/case battery percentages, when the AirPods report them (`--` means unknown).
- Bluetooth/AAP connection and microphone activity.
- Off, Noise cancellation, Transparency and Adaptive listening modes.
- Pair and reconnect commands, and a bounded diagnostic log.

An accepted ANC command means it was queued; the displayed mode changes only when the AirPods report the new mode. An unsupported or disabled AirPods mode may not take effect. Closing the panel does not stop USB audio.

## Implemented scope and limits

| Feature | Included |
|---|---|
| USB playback | Stereo PCM from Windows; upstream Bluetooth codec pipeline |
| USB microphone | Mono 64 kHz / 16-bit capture; upstream proprietary AAC-ELD microphone path |
| Simultaneous playback and microphone | Implemented by the upstream firmware; local hardware test still required |
| Reconnection | Saved-peer retry on startup and after link loss |
| Listening-mode controls and battery | Added in this project over USB serial |
| Original NTPods WinUI interface | Not connected to this firmware; use the included control panel |
| Heart rate, hearing aid/ATT, device renaming, multipoint and other advanced NTPods features | Not ported in this version |

The base release's author tested **Pico 2 W, AirPods Pro 3 and Windows 11**. This local build adds USB controls and reconnection behavior; it has **not** been tested on a physical device in this session. Software checks cannot establish radio reliability, latency or audio quality.

The inherited audio firmware runs the RP2350 at **250 MHz / 1.20 V**, above its nominal 150 MHz clock, and uses most available RAM when both codecs are active. This is experimental firmware. The original Pico W does not have enough RAM for this microphone implementation. BOOTSEL identifies the RP2350 chip family, not whether a board has the Pico 2 W's radio: use the correct board.

## Recovery and troubleshooting

- No `RP2350` drive: check that the cable carries data; unplug and reconnect while holding BOOTSEL.
- No audio device after flashing: unplug/replug normally and check Windows Sound settings. A firmware transfer is not proof of successful audio operation.
- No mic immediately after boot: wait ten seconds, reopen capture, and reconnect USB if Windows cached an old endpoint state.
- `TinyUSB BT` instead of `NTPods Pico`: that is the unchanged upstream firmware's name, or a cached Windows device name.
- No control-panel response: use the custom `NTPods-Pico2W.uf2`, select its COM port, and close other serial programs. Stock upstream firmware only emits diagnostic logs.
- If the custom build misbehaves, download the **unchanged upstream v1.0.0** image using its pinned published digest, then hold BOOTSEL during USB connection and flash it:

  ```powershell
  powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Download-RecoveryFirmware.ps1
  powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Flash-Pico.ps1 -ManifestPath dist\upstream-manifest.json
  ```

  The download script only downloads and validates; it does not flash. That image presents `TinyUSB BT` and has no NTPods control-panel protocol. Its exact published SHA-256 is pinned in `dependencies.lock.json` and copied into the generated `dist/upstream-manifest.json`.

## Source and build

- `firmware/`: board-specific USBPods two-way source, based on upstream commit `d18d083bc52de3143d8d922c4abaae865cc0dc28` / `v1.0.0`, with local changes. Its FDK-AAC and LDAC dependencies are shared in `../../third-party/`.
- `../../daemon/src/aap.rs`: NTPods protocol implementation. This adaptation was based on upstream NTPods commit `188e45df20259b616ce155be812086259d1a2488`; the fork retains that history without a duplicate reference checkout.
- `scripts/`: dependency setup, build, verification, flashing and Windows control panel.
- `dependencies.lock.json`: original firmware and recovery-image pins, with a reference to the shared toolchain lock.
- `../../toolchains/pico/dependencies.lock.json`: pinned SDK and checksummed official portable build tools. Their downloaded `deps/` and `tools/` stay in that shared folder; no global installation or permanent PATH change is made.
- `dist/firmware-manifest.json`: firmware SHA-256, source base and source-tree digest.

The build requires Git, CMake, Ninja and Python on PATH. The setup wrapper prepares the shared **Pico SDK 2.1.1**, **Arm GCC 14.2.Rel1**, **picotool 2.1.1**, and **pioasm 2.1.1**. It applies the upstream TinyUSB panic fix before compiling.

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Build-Firmware.ps1
```

The build uses `build/firmware/` and produces `dist/NTPods-Pico2W.uf2`, its ELF and the updated manifest. Once built, flashing does not require any build tools or internet access. The manifest records the pinned USBPods base commit separately from the enclosing fork revision, hashes the firmware plus shared codec sources, and records the shared toolchain lock digest.

## Verification

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Test-Firmware.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Flash-Pico.ps1 -VerifyOnly
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\Test-FlashHelpers.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Open-Controls.ps1 -SelfTest
powershell.exe -NoProfile -STA -ExecutionPolicy Bypass -File scripts\Open-Controls.ps1 -UiSmokeTest
tests\run-protocol-tests.cmd
```

The last command needs Visual Studio C++ Build Tools; it checks malformed/truncated commands and battery packets, including 100,000 deterministic malformed inputs. The flash tests use temporary fixtures and do not write to a board. See [VALIDATION.md](VALIDATION.md) for the checks actually performed and the remaining hardware acceptance steps.

The optional control protocol is documented in [PROTOCOL.md](PROTOCOL.md). Attribution and licenses are in [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md) and the original source files.
