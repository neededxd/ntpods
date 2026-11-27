# Source and third-party notices

This project is derived from the Pico 2 W work retained under `../archive/pico2w/`. Shared codecs now live under `../third-party/`, and shared firmware tools under `../toolchains/pico/`; the IF820 build does not depend on the archived board project. Preserve source notices and the licenses of each component.

- AirPods AACP and AAC-ELD integration: `han-um/USBPods-Pico2W-2-way-audio-implement`, base commit `d18d083bc52de3143d8d922c4abaae865cc0dc28`, GPL-3.0-only, with earlier USBPods and librepods attribution in the copied source.
- Heart-rate RTBuddy decoding, start/stop frames and confidence checks: ported from `arctumn/ntpods` Windows daemon (`aap.rs`, `hr.rs`, `main.rs`), base commit `188e45df20259b616ce155be812086259d1a2488`, including its LibrePods attribution. Original source notices and GPL licensing apply.
- Bluetooth stack: BlueKitchen BTstack, commit `9edb5d82ea6ec4466a393415d65030929330acdf`. Its license permits personal noncommercial use and has separate commercial licensing terms. See `deps/btstack/LICENSE` and individual source headers.
- USB Audio descriptor template: TinyUSB/Ha Thach/Jerzy Kasenberg, MIT, with notices retained in `firmware/usb_descriptors.h`.
- Raspberry Pi Pico SDK 2.1.1 and its bundled TinyUSB: respective upstream licenses, retained in `../toolchains/pico/deps/pico-sdk/` after dependency setup. RAM flash-reader routines are adapted from Raspberry Pi's BSD-3-Clause SDK source.
- Fraunhofer FDK-AAC and Sony LDAC: respective upstream licenses retained in `../third-party/fdk-aac/` and `../third-party/ldacBT/`, statically linked into the Windows companion. See `../third-party/README.md` for source provenance.
- Ezurio radio firmware and flasher: unmodified, pinned vendor releases packaged by `scripts/Build-FirmwareBundle.ps1` for the supported Ezurio USB dongle. The tagged redistribution notices are retained in `licenses/Ezurio-IF820-Firmware-LICENSE.txt` and `licenses/Ezurio-Common-Library-LICENSE.txt` and copied into the setup payload. Vendor binaries remain excluded from the source checkout and are distinct from this project's source license. See `VENDOR-INPUTS.md`.
- Offline setup helper: Python, pyOCD, pyserial, IntelHex, PyUSB, libusb and their dependencies retain their respective notices. PyInstaller's licensing exception permits distributing the frozen application; its notice and dependency notices are collected beside the embedded helper. Build requirements are listed in `scripts/setup-helper-requirements.txt`.

The locally built USB firmware and companion are for the user's development setup. USB VID `CAFE` is a development identifier, not an assigned commercial product identity.
