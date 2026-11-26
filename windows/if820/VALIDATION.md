# Validation record

This document summarizes local hardware validation. Referenced raw logs were retained privately and are intentionally excluded from the source repository because they may contain device identifiers or health samples. They are not downloadable artifacts of this fork.

Date: 26 November 2026. Target: Ezurio 450-00185, RP2040 + CYW20820; AirPods Pro 3.

## Completed

- Factory RP2040 flash identified as Winbond EF4015, 2 MiB. Two independent complete reads matched, with each chunk also verified by CRC32. Device settings and stock probe firmware were preserved in the backup directory.
- Ezurio HCI firmware 1.0.0, integrated antenna variant, programmed successfully by the vendor tool.
- Custom bridge built for RP2040 and installed through its USB mass-storage bootloader. No additional Windows driver package was installed.
- Windows enumerated `Headphones (NTPods IF820 Audio)`, `Microphone (NTPods IF820 Audio)`, and both serial interfaces successfully. Audio service `usbaudio2`, provider Microsoft, INF `usbaudio2.inf`.
- `UEFISecureBootEnabled` remained 1 after installation.
- The custom RP2040 bridge returned valid HCI Reset and Read Local Version responses at 3,000,000 baud. The full Windows companion reached `hci_ready` and repeatedly discovered nearby Bluetooth devices.
- Radio reset now occurs at bridge boot. Removing reset from USB CDC DTR transitions resolved the Windows serial-enumeration startup failure. The boot sequence preserves the required radio reset and UART pin states.
- Actual AirPods Pro 3 pairing succeeded. Restarting the companion reconnected automatically using the saved bond. Evidence: `logs/live-host3.log` and `logs/live-host4.log`.
- The host negotiated stereo AAC-ELD, opened AACP and received real battery/listening-mode telemetry. One recorded snapshot was left 100%, right 100%, case 52%, mode 4 (adaptive). Case telemetry can return to unknown when the case is unavailable.
- An ANC command (mode 2) changed the actual reported listening mode when the earbuds were worn. The earlier command with the earbuds still in the case did not change telemetry; a queued-command acknowledgement alone was not counted as success.
- Pairing required handling BTstack's user-confirmation event: the current stack defaults to no automatic confirmation. The host now accepts confirmation only for the selected AirPods peer and rejects unrelated peer requests.
- Physical simultaneous USB playback/capture test passed: 48 kHz stereo playback returned through CDC with measured 659.75 Hz for the 660 Hz fixture; 64 kHz mono capture returned 192,000 frames in three seconds and measured 438.8 Hz for the 440 Hz injected fixture. No serial parser errors. This test did not use the Bluetooth radio or AirPods.
- Final real AirPods duplex run passed: six seconds of stereo tone playback overlapped eight seconds of actual microphone capture. Playback counters reported zero drops, underruns and send errors; all firmware error counters remained zero. The microphone delivered 1,048 AAC access units with zero decode errors. The user confirmed sound was "clear and continuous" in both earbuds. Evidence: `logs/live-host8.log`.
- Throughput fixes used 512-byte CDC transfer buffers (USB packets remain 64 bytes), 512-byte PCM reads, a 64-byte HCI transmit budget per firmware loop, overlapped Windows PCM I/O, and 40 ms of jitter-buffer prefill paced with the high-resolution performance counter. The physical result above was measured with those changes.
- Native host tests passed real AAC-ELD stereo encode/decode and an exact AirPods microphone ASC fixture. The latter reports nominal 48 kHz decoding; the proprietary transport's upstream 64 kHz delivery clock is preserved.
- Firmware parser tests passed fragmentation, malformed headers, payload bounds, timeout recovery and 20,000 randomized input batches.
- Panel self-test, rendered UI smoke test and fake-child-process integration test passed.
- The experimental heart-rate panel passes command/status schema checks, confidence/range filtering, five-second expiry, disconnect/reset clearing, and normal/minimized UI smoke tests. Diagnostics expand and collapse successfully and are hidden by default. These tests use explicit synthetic samples; they do not establish physical sensor operation.
- The integrated host build and self-tests pass with paced AACP initialization, notification retries, heart-rate protocol handling and the live-panel status fields. A channel-open status is not counted as battery or sensor success; physical telemetry must follow.
- The normal panel processes status JSON in memory without writing BPM history to disk. Explicit companion debug/test captures can contain samples, so captured logs are not covered by that normal-use behavior.
- Physical heart-rate operation passed with both AirPods Pro 3 worn. Fresh, confidence-filtered streaming readings arrived at approximately 1 Hz. Disabling monitoring immediately cleared the reading and status; re-enabling restored fresh readings. Actual earbud battery updates and mode 4 telemetry were received during this run; the unavailable case remained unknown. Evidence: `logs/heart-host1.log`. Measured BPM values are intentionally omitted from this record.
- With heart-rate monitoring active, a four-second silent render overlapped five seconds of microphone capture successfully. Microphone decode errors remained zero, and USB counters did not increase during that overlap: `mic_underruns=3`, `playback_drops=0`, `uart_overruns=0`, `mic_drops=4`. The nonzero counts were already present at the start of the check. Evidence: `logs/heart-duplex1.json` and `logs/heart-host1.log`.
- Later in the same roughly two-minute session, with the microphone still running and no playback, `mic_underruns` rose from 3 to 5; other USB counters were unchanged. The final microphone total was 17,756 decoded AAC access units and zero decode errors. The session exited cleanly, but these two additional USB microphone underruns mean the full session was not error-free and do not establish endurance stability.
- Final physical live-panel handoff passed: the user confirmed, "Yes, batteries and BPM are showing." The updated panel was visible and responsive, and its companion owned COM10/COM11. The current-user startup shortcut verified successfully and Secure Boot still reported enabled. No measured BPM values are reproduced here.
- Panel startup can be minimized, and the minimized UI smoke test passed. The current-user Startup shortcut verified against the expected absolute script path and hidden/minimized launch arguments; a new Windows sign-in was not tested.
- Thirty flash-helper fixture checks passed. Real target selection and custom firmware loading succeeded; a Windows volume-mount race discovered during testing was fixed.
- The finished control panel was launched and its child companion opened COM10/COM11. A current-user Startup shortcut was installed and verified, configured to start the panel minimized at sign-in. A future sign-in itself was not exercised.

## Remaining coverage

- Long calls and extended stability; the accepted physical duplex run was short.
- Additional listening-mode combinations beyond the confirmed ANC command.
- Extended heart-rate/workout sessions.

The hardware validation above establishes short simultaneous AirPods playback/capture, pairing/reconnect, battery and ANC control, live heart-rate sensor operation, and Secure Boot compatibility on the selected hardware. It is not a long-call or endurance result.
