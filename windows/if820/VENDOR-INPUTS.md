# Inputs for initial radio setup and recovery

Everyday use of an already-prepared dongle needs the built companion and USB bridge. Initial factory conversion additionally uses Ezurio's radio firmware and programmer. These binaries and device-specific backups are not included in the source repository. The main app's offline setup bundle includes the pinned HCI image and programmer at build time, preserving their vendor notices. End users of that package need no separate SDK/Python setup; use Settings → Flash USB dongle. The manual scripts below remain available for development and recovery.

`scripts/Setup-DongleTools.ps1` creates a local Python environment with pinned pyOCD, pyserial and IntelHex versions. It does not download the following vendor files. Obtain the matching releases from Ezurio's IF820 support downloads and place their contents at these paths beneath `tools/ezurio`. `scripts/dongle_admin.py` verifies each digest before use:

| Input | Relative path | SHA256 |
|---|---|---|
| HCI firmware, integrated antenna, 1.0.0 | `hci-v1.0.0/IF820_INT_ANT_HCI_download_v1.0.0.hex` | `54dee38eecdf13456016d5d52782ab335b307d154067b7d54fad4c228b13a27b` |
| Factory EzSerial, integrated antenna/internal LPO, 1.4.18.18 | `stock-ezserial-v1.4.18.18-int-ant-int-lpo.hex` | `37336148851bcb0dfbeaa03a73645e10bee6078bed32788cab5258991e7ebb66` |
| Factory RP2040 probe, 2.0.0 | `probe-v2.0.0/picoprobe.uf2` | `2319e3eb845f91d8f3e39266b7b454934a34f668cbb5ef167fd4786b886aa023` |
| IF820 programmer, 2.1.0 | `flasher-v2.1.0/if820_flasher_cli.exe` | `004c0f5fac718911c45989d26054adf8fa0f4aada93d36dac6d6514a8f8a7d92` |

The Windows factory-backup operation uses `dist/IF820-RAM-Backup.uf2`, built from `firmware-backup/` by `scripts/Build-BackupFirmware.ps1`. The legacy manual helper accepts the previously validated image hash `0599de321406448bec4368977220332e81e96ac6bdd2fc9d22d0ee4f1ed42476`. The embedded setup helper instead validates the freshly built RAM-only UF2 against its immutable bundle manifest, including its checksum and RAM-only address ranges. A new compiled image is not evidence of a completed physical backup test. Non-Windows recovery paths additionally expect picotool at `tools/picotool/picotool.exe`.

Specify the intended application/probe serial for every device operation and the distinct RP2040 bootloader serial for bridge flashing. A serial must come from your own device or its verified backup manifest. Keep factory settings and complete backup images locally under `backups/`; never publish them or substitute another device's backup.
