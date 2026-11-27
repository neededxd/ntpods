# Firmware setup inside NTPods

Download the complete **NTPods-IF820-Windows-x64** portable release, extract it,
and run `START-NTPods.cmd`. Keep the extracted app files together. The WinUI
assembly embeds the setup helper, USB bridge firmware, Bluetooth HCI firmware,
vendor programmer and their notices; users do not install Python or download
firmware separately. The release is a complete app folder, not a lone EXE.

## Set up or update a dongle

1. Connect an **Ezurio 450-00185 Vela IF820 USB-A dongle**. Other Pico/RP2040
   boards and IF820 development kits are not supported by this wizard.
2. Open **Settings → Flash USB dongle**. Inspection is read-only. Review the
   selected device, its serial, setup mode and bundled firmware version.
3. For a factory device, confirm that the physical product is the supported USB-A
   dongle. Its USB probe identity alone cannot distinguish every development kit.
4. Choose **Flash selected dongle** in the wizard. Audio pauses while setup runs.
   Keep the dongle connected; closing/cancelling is disabled during programming.
5. Wait for the verified success result. NTPods reconnects its audio engine.
   For a new device, choose **Pair / re-pair AirPods**, then select NTPods IF820
   Audio as the Windows output and input.

An already-prepared dongle receives only the USB bridge update. Its host-side
AirPods pairing files and Bluetooth radio firmware are retained.

A factory dongle needs both processors prepared. Setup first reads the probe's
settings, runs a temporary RAM-only backup reader, and verifies two complete
reads of the RP2040 flash. It saves the device-specific backup under
`%LOCALAPPDATA%\NTPods\DongleBackups`. It then installs the integrated-antenna HCI
image on the CYW20820, reboots and verifies HCI responses, and finally installs
the NTPods RP2040 USB audio bridge. The factory probe remains available if radio
verification fails before the bridge stage. Backups and device identifiers stay
local; do not substitute another dongle's backup.

## Device identity and recovery

Normal updates enter BOOTSEL through the selected dongle's PCM interface. The
updater correlates the returning ROM device using the same physical USB location
and its own bootloader serial, then checks the disk, volume, image hash and UF2
address ranges again before copying. It reports success only after the selected
NTPods USB identity returns. The bridge version displayed is the **bundled**
version; the current USB descriptor does not report an installed semantic version.

Previously observed application-to-bootloader identities are stored locally for
recovery. A generic `RPI-RP2` disk with no verified mapping is not a safe automatic
target and is blocked. If the dongle is still running factory or NTPods firmware,
reconnect it normally without holding BOOTSEL and refresh the device list. A
previously verified dongle can use the physical BOOTSEL pinhole as a recovery
fallback. Do not select an unrelated RP2040 board or removable disk.

The daemon keeps the standalone ownership signal active while releasing its USB
handles. The helper also holds a setup mutex through programming, preventing
reconnection if the UI or daemon restarts. An abandoned preparation request with
no running helper expires after 60 seconds and leaves audio stopped. Existing
debug logs remain available. A failed operation shows its reason and requires a
fresh inspection before retrying.

## Build and packaging

After the normal Windows build-tool setup, prepare the pinned Pico toolchain:

```powershell
powershell -ExecutionPolicy Bypass -File windows\toolchains\pico\Setup-Build.ps1
powershell -ExecutionPolicy Bypass -File windows\scripts\Build-WinUI.ps1 -Stage
powershell -ExecutionPolicy Bypass -File windows\scripts\Package-UserApp.ps1
```

`Build-WinUI.ps1` builds the firmware bundle by default. The underlying
`if820/scripts/Build-FirmwareBundle.ps1` builds the bridge, RAM backup reader and
frozen setup helper, obtains the pinned vendor inputs, validates the firmware,
and generates the ZIP and manifest embedded by WinUI. Compilation never accesses
USB devices. Existing local toolchains/vendor files can be supplied with
`-ToolchainRoot` and `-VendorSource`. The default toolchain root is
`windows/toolchains/pico`; it is independent of the archived Pico 2 W project.
`-SkipFirmwareBundleBuild` is for UI-only
iteration after a verified bundle has already been generated.

`Package-UserApp.ps1` creates a complete portable ZIP including the daemon,
audio companion, Windows runtimes, launcher and licenses. The separate
`ci-if820.yml` workflow builds this user-mode package without the kernel-driver
installer used by the original Windows Bluetooth distribution. The original
frontend build also prepares the embedded setup resources before compiling WinUI.

Vendor binaries remain unmodified and separately licensed for supported
Ezurio/Laird hardware. The tagged vendor notices and Python/USB dependency
licenses accompany the embedded bundle; they are not relicensed as NTPods source.
See `windows/if820/licenses` and [VENDOR-INPUTS.md](../../if820/VENDOR-INPUTS.md).
