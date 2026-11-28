# NTPods for the Ezurio Vela IF820 USB dongle

This project targets the **Ezurio 450-00185 Vela IF820 USB-A dongle** and **AirPods Pro 3**. **Simultaneous AirPods playback and microphone capture passed a short physical test**, together with pairing, saved-bond reconnection, ANC control and battery telemetry. Windows uses its built-in USB Audio 2.0 and USB serial drivers. **Secure Boot remained enabled; no NTPods kernel driver or Windows test-signing mode is required.**

The companion must remain running while using audio. Minimizing the control panel is fine; closing it stops the audio companion.

## Hardware validation

Verified on the connected dongle on 2026-11-26:

- Windows loaded Microsoft's `usbaudio2.inf` driver for the USB speaker and microphone, together with the two USB serial interfaces.
- Simultaneous USB playback and capture were exercised successfully.
- Windows reported Secure Boot enabled during validation.
- The custom bridge answered HCI Reset and Read Local Version at 3,000,000 baud.
- The full Windows companion reached `hci_ready` and repeatedly discovered nearby Bluetooth devices.
- AirPods Pro 3 paired successfully and reconnected automatically using the saved Bluetooth bond after the companion restarted.
- The AirPods negotiated stereo AAC-ELD and opened the AACP control channel. Left, right and case battery telemetry and the current listening-mode value were received.
- With the earbuds worn, a noise-cancellation command changed the reported mode to ANC (mode 2).
- A six-second tone played while capturing the real AirPods microphone for eight seconds. Playback recorded no drops, underruns or send errors; 1,048 microphone AAC access units decoded with no errors. The user confirmed playback was clear and continuous in both earbuds.
- With both earbuds worn, the heart-rate sensor delivered fresh, confidence-filtered readings at approximately one-second intervals. Disabling monitoring immediately cleared the reading. A short simultaneous audio render/capture check also passed with monitoring enabled.
- The user confirmed that batteries and live BPM were visible in the updated control panel. The per-user startup shortcut verified successfully, and Secure Boot remained enabled.

This establishes short simultaneous playback/capture runs on the selected hardware. In the later heart-rate session, two additional USB microphone underruns occurred over roughly two minutes with the microphone running and no playback; microphone decoding still reported zero errors. Long calls and extended stability have not been established. See [VALIDATION.md](VALIDATION.md) for the recorded checks.

The application serial and RP2040 bootloader serial are different identifiers. Supply the values for your own dongle explicitly; no flash target is selected by default. The flash helper checks the bootloader's physical USB disk serial rather than trusting a drive letter or volume label alone.

## First pairing and daily audio use

1. Plug the IF820 into a USB port and run **OPEN-CONTROLS.cmd**.
2. The panel detects both serial interfaces of the NTPods firmware and starts the companion. Previously paired AirPods reconnect automatically; continue at step 5 when connected. With no saved AirPods, discovery starts automatically and repeats. If multiple NTPods dongles are connected, select the intended one and click **Start audio**.
3. Put both **AirPods Pro 3** in their case, leave the lid open, and hold the case near the dongle. **Double-tap the front of the case until its light flashes white.** Leave the lid open while pairing. This is Apple's procedure for AirPods Pro 3. [Apple pairing instructions](https://support.apple.com/guide/airpods/pair-airpods-with-a-non-apple-device-dev499c9718b/27/web/27)
4. The companion attempts to connect when it discovers the AirPods. **Pair AirPods** explicitly starts a fresh search; use it when changing the saved device or restarting pairing. The connection status shows progress; **Show diagnostics** expands the detailed log. Pair with this companion, rather than Windows Bluetooth settings.
5. After connection, in Windows Settings > System > Sound, select **NTPods IF820 Audio** for both output and input. Select those devices inside conferencing applications if they have independent device choices.
6. Keep the companion running. The panel shows the current Bluetooth/control connection, microphone state, batteries and listening mode. Unknown battery values appear as `--`, with a hint while waiting for telemetry. The case level appears only when reported by the AirPods.

An accepted control command means it was queued; the displayed listening mode follows AirPods telemetry. If another phone or computer takes the AirPods connection, disconnect them there while testing.

An open control channel can precede the first battery or listening-mode update. The companion now spaces its initialization messages and retries the notification request when telemetry is missing. The panel leaves values unknown until an actual update arrives; a closed or unavailable case can remain `--` even while both earbud levels are known.

Wear both earbuds when testing noise cancellation. A command sent with the earbuds still in the case did not change the mode; the same command was confirmed after they were worn.

Current discovery matches an advertised audio-device name containing `AirPods` (case-insensitive). A fully custom name without that word is not selected automatically. A name seen in a separate Find My/Bluetooth LE popup does not establish the name broadcast during this Bluetooth audio discovery.

## Experimental live heart rate

After the AirPods controls connect, wear the earbuds and check **Enable heart rate**. The card shows the sensor state while waiting for a stable reading. This feature is off each time the companion starts and can be disabled without stopping audio.

Only a fresh streaming sample with sufficient reported confidence is displayed as BPM. A reading older than five seconds clears to `-- BPM`; connecting, warm-up, unavailable and error states do not display a stale value. Normal panel use keeps the current reading in memory and writes no BPM history to disk. Explicit debug/test captures of the companion's output can contain heart-rate samples.

The physical sensor path has been validated on this dongle with both AirPods Pro 3 worn, including fresh readings, immediate clearing when disabled, and successful re-enabling. The user confirmed live BPM and batteries in the updated panel. Protocol and UI tests also pass, including malformed samples and stale-value handling. Extended workout sessions have not been tested.

## Start automatically at sign-in

Run **ENABLE-AUTOSTART.cmd** to start the panel minimized when you sign in to Windows. It waits for the dongle and starts its audio companion when connected. Restore the panel from the taskbar for controls. A second panel launch does not start a competing companion.

Run **DISABLE-AUTOSTART.cmd** to remove automatic startup. This changes only the current user's `NTPods IF820.lnk` Startup shortcut; no administrator rights are needed. Disable startup before moving this project folder, then enable it again from the new location. Closing the panel still stops audio for the current session.

To inspect the setup or preview installation without changing it:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Set-Autostart.ps1 -Action Verify
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Set-Autostart.ps1 -Action Install -WhatIf
```

## Initial setup and firmware updates

The dongle contains two programmable chips. Its Bluetooth controller must run Ezurio's **HCI firmware**, and its RP2040 must run the **NTPods USB bridge**. The radio HCI setup is required before replacing the factory RP2040 probe firmware.

For a factory dongle, obtain its factory-probe serial from the USB device properties and substitute it for `YOUR_APPLICATION_SERIAL` below. The preparation tools are:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Setup-DongleTools.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Manage-Dongle.ps1 -Action inspect -Serial YOUR_APPLICATION_SERIAL
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Manage-Dongle.ps1 -Action backup -Serial YOUR_APPLICATION_SERIAL
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Manage-Dongle.ps1 -Action flash-hci -Serial YOUR_APPLICATION_SERIAL
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Manage-Dongle.ps1 -Action bootsel -Serial YOUR_APPLICATION_SERIAL
```

Retain the verified stock backup under `backups/`. Do not repeat initial radio programming once the NTPods bridge is running. The factory probe provides the vendor programmer's reset/control interface; it is not present in the custom USB bridge.

With the selected dongle in BOOTSEL mode, obtain its bootloader serial from the `bootsel` result or the matching backup manifest, then run `FLASH-DONGLE.cmd -ExpectedSerial YOUR_APPLICATION_SERIAL -BootloaderSerial YOUR_BOOTLOADER_SERIAL`. It verifies the UF2 structure and any supplied manifest hash, checks the exact removable USB disk serial, `RPI-RP2` label and RP2040 bootloader information, then copies the firmware. It does not install drivers or change boot settings.

For later bridge updates, quit the main app and close the standalone panel, then run the same command with both serial arguments. If the custom firmware is running, the helper can request BOOTSEL through its PCM serial interface. A physical fallback is to hold the dongle's BOOTSEL pinhole while inserting it.

Read-only checks:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Flash-Bridge.ps1 -VerifyOnly
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Flash-Bridge.ps1 -EnterBootloader -ExpectedSerial YOUR_APPLICATION_SERIAL -BootloaderSerial YOUR_BOOTLOADER_SERIAL -WhatIf
```

`-WhatIf` never restarts or flashes the dongle. In normal firmware mode it describes the bootloader transition; run it again while already in BOOTSEL to review the exact destination.

To restore the saved RP2040 factory image from BOOTSEL, supply its image and matching manifest:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Flash-Bridge.ps1 `
  -ExpectedSerial YOUR_APPLICATION_SERIAL -BootloaderSerial YOUR_BOOTLOADER_SERIAL `
  -Image backups\<your-backup-folder>\rp2040-stock-full.uf2 `
  -Manifest backups\<your-backup-folder>\backup-manifest.json
```

This restores the RP2040 only. After restoring the factory probe, `Manage-Dongle.ps1 -Action restore-radio` can restore the downloaded factory radio image. Do not delete the stock backup or substitute an image from a different dongle.

## Implemented behavior

In the main NTPods app, **Volume → Microphone gain** boosts the IF820 microphone
from **0 to +24 dB**. Start with **+6 dB** for quiet speech and adjust as needed;
high gain can distort loud sounds and amplify background noise. **0 dB** leaves
the decoded samples unchanged. The setting is independent of playback volume,
is saved per Windows user, and returns after app restarts and Restore audio.
It affects apps that capture from **Microphone (NTPods IF820 Audio)**.

The boost runs in the Windows audio host after microphone decoding and before
USB capture delivery. Changes ramp over 10 ms without adding a queue or changing
the codec. No dongle firmware update is needed. The control is unavailable when
the IF820 host is missing or too old to report its microphone-gain setting.

| Function | Implementation |
|---|---|
| Windows playback | USB stereo, 48 kHz / 16-bit PCM; stereo AAC-ELD playback confirmed clear and continuous in both AirPods |
| Windows microphone | USB mono, 64 kHz / 16-bit PCM; real AirPods microphone AAC-ELD capture decoded without errors during the test |
| Microphone gain | Main-app slider, 0 to +24 dB software boost, saved and restored before a fresh host connects |
| Simultaneous playback and microphone | Six-second playback / eight-second capture overlap passed; extended calls not yet tested |
| Bluetooth controller and discovery | Custom bridge HCI responses, host controller startup and repeated nearby-device discovery validated |
| Listening modes | ANC command confirmed by actual mode telemetry with earbuds worn; off, transparency and adaptive commands also implemented |
| Batteries | Actual earbud telemetry received after the subscription update; case telemetry received in earlier tests and remains unknown when unavailable |
| Pairing and reconnect | Actual AirPods paired; automatic reconnect after companion restart validated using the saved bond |
| Heart rate | Experimental opt-in live sensor; fresh physical readings, disable/re-enable behavior and live panel display validated |
| Original WinUI interface | Available through the main app's IF820 transport; this folder also retains the standalone WinForms panel |
| Hearing-aid controls, rename, multipoint and other advanced original features | Main-app feature handlers use the external-control bridge; complete physical feature parity is not established |

The USB bridge exposes standard speaker/microphone devices even before Bluetooth pairing completes. Their presence in Windows is not proof of a working radio or an active microphone stream.

## Architecture

The IF820's RP2040 has insufficient memory for the existing Pico 2 W microphone decoder. This port runs Bluetooth and codecs in the normal Windows process `NTPods-IF820.exe`, while the RP2040 provides USB Audio and two USB serial interfaces:

- **HCI interface:** raw Bluetooth-controller traffic between the companion and the CYW20820 radio.
- **PCM interface:** framed speaker samples, microphone samples and USB stream-state notifications.

Windows playback travels through the USB speaker endpoint, back to the companion for encoding, and then through HCI to the AirPods. The microphone follows the reverse path: AirPods packets are decoded on the PC, sent to the bridge and delivered through its USB microphone endpoint. This uses the Windows audio device model without a custom virtual-microphone kernel driver.

The custom USB identity is `VID_CAFE&PID_4012`; HCI is interface `MI_00`, PCM is `MI_02`. The factory device is `VID_3016&PID_0008`. The control panel deliberately excludes the factory interfaces and unrelated serial devices.

## Source and validation

- `firmware/`: RP2040 USB audio and serial bridge.
- `host/`: Windows Bluetooth stack integration, codecs, audio transport and control protocol.
- `scripts/`: build, setup, flash and Windows control-panel tools.
- `deps/btstack/`: BlueKitchen Bluetooth stack source.
- `dist/`: compiled bridge UF2 and Windows companion.
- `backups/`: device-specific factory backup and programming records.

Build commands:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File ..\toolchains\pico\Setup-Build.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Setup-HostDependencies.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Build-Firmware.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Build-Host.ps1
```

Source builds use FDK-AAC/LDAC from `../third-party/` and the pinned Pico SDK/Arm tools from `../toolchains/pico/`. The Pico SDK builds the IF820's RP2040 USB bridge; no Pico 2 W board project is required. The earlier Pico project is retained separately under `../archive/pico2w/`. `Setup-HostDependencies.ps1` fetches and verifies the pinned BTstack revision in `dependencies.lock.json`; it refuses to reset an existing checkout with a different revision or local changes. Building only the host needs the vendored codec source and BTstack, not the Arm tools. The built Windows executable links its runtime and codecs statically and does not require those development dependencies at runtime. Building the host requires Visual Studio 2022 C++ Build Tools and CMake.

This source checkout excludes release binaries, device backups and private runtime logs. Build the host and bridge before using their launchers. Initial radio setup also needs the vendor files listed in [VENDOR-INPUTS.md](VENDOR-INPUTS.md); `Setup-DongleTools.ps1` installs Python packages only. The optional RAM backup utility's source is retained in `firmware-backup/`. No dongle is programmed by any build or dependency setup script.

Software checks:

```powershell
.\dist\NTPods-IF820.exe --self-test
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\Open-Controls.ps1 -SelfTest
powershell.exe -NoProfile -STA -ExecutionPolicy Bypass -File scripts\Open-Controls.ps1 -UiSmokeTest
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\Test-PanelProcess.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\Test-FlashHelpers.ps1
.\tests\run-firmware-tests.cmd
```

The panel process test uses a fake local child process; the firmware parser and flash-helper tests use mocked hardware or temporary fixtures. These tests do not change USB devices. Codec fixtures and malformed-input tests supplement, but do not replace, physical audio testing.
