# Shared audio codec sources

These codec sources are shared by the active IF820 Windows host and the archived
Pico 2 W firmware. They were moved without changes from
`windows/pico2w/firmware/3rd-party/`; the IF820 build no longer depends on that
historical project layout.

Both trees came from the vendored
[USBPods two-way-audio source](https://github.com/han-um/USBPods-Pico2W-2-way-audio-implement/tree/d18d083bc52de3143d8d922c4abaae865cc0dc28/3rd-party)
at commit `d18d083bc52de3143d8d922c4abaae865cc0dc28` (`v1.0.0`). The enclosing
NTPods Git history preserves the exact source imported and its relocation.

- `fdk-aac/`: Fraunhofer FDK-AAC encoder/decoder. Preserve `NOTICE` and all source
  notices; this component has its own license.
- `ldacBT/`: LDAC wrapper and Sony codec source. Preserve both `LICENSE` and
  `libldac/LICENSE`. Its inclusion in the host does not mean AirPods support LDAC.

The host links these libraries statically. End users do not need this source
folder. Distribution scripts include the applicable notices with the app.

SDKs and compiler downloads are separate under
[`../toolchains/pico`](../toolchains/pico/README.md); board-specific source is in
`../if820` and `../archive/pico2w`.
