# Sources and licenses

This local firmware adaptation and its new control code are distributed under GPL-3.0-only, consistent with the microphone implementation. Original copyright notices and component licenses remain in the source tree.

- **USBPods two-way audio**, han-um: <https://github.com/han-um/USBPods-Pico2W-2-way-audio-implement>, commit `d18d083bc52de3143d8d922c4abaae865cc0dc28`. GPL-3.0; inherited USBPods code retains Apache-2.0 notices. Matching base source and local changes are in `firmware/`, with the unchanged codec sources shared in `../../third-party/`. The unchanged upstream release can be downloaded separately as recovery firmware with `scripts/Download-RecoveryFirmware.ps1`; its published digest is pinned in `dependencies.lock.json`.
- **USBPods**, wasdwasd0105: <https://github.com/wasdwasd0105/USBPods-Pico2W>. Foundation for the USB audio and Bluetooth playback path; see the upstream notices retained in `firmware/`.
- **NTPods**, arctumn: <https://github.com/arctumn/ntpods>, commit `188e45df20259b616ce155be812086259d1a2488`. ANC and battery layouts were adapted from `windows/daemon/src/aap.rs`; this fork retains that upstream source, history and license.
- **LibrePods**: <https://github.com/librepods-org/librepods>. GPL-3.0; proprietary microphone protocol underlying the upstream implementation.
- **FDK AAC**, Fraunhofer: license and notices in `../../third-party/fdk-aac/NOTICE`.
- **LDAC / ldacBT**, Sony and Huang-Huang Bao: original licenses in `../../third-party/ldacBT/`.
- **Pico SDK**, Raspberry Pi: downloaded through `scripts/Setup-Build.ps1` into the shared `../../toolchains/pico/deps/pico-sdk/`. The SDK includes BTstack, CYW43 firmware/driver, TinyUSB, lwIP and mbedTLS with their respective licenses. Dependencies are pinned in `../../toolchains/pico/dependencies.lock.json`. BTstack has its own noncommercial/commercial licensing terms; the project-level GPL notice does not replace dependency licenses.

New Windows helper scripts, tests and documentation in this project are GPL-3.0-only. This is a local experimental project, not an official Raspberry Pi, Apple or Microsoft product. No upstream authors have reviewed or endorsed the local changes.
