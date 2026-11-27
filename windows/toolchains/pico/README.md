# Shared RP2040/RP2350 firmware toolchain

This directory holds the pinned development tools used to compile the IF820's
RP2040 USB bridge and RAM backup reader. The archived Pico 2 W project can use the
same tools. It is not an application or a runtime dependency of NTPods.

From the repository root, prepare the environment with:

```powershell
powershell -ExecutionPolicy Bypass -File windows\toolchains\pico\Setup-Build.ps1
```

The setup script requires CMake, Ninja, Python and Git on `PATH`. It downloads and
verifies the versions and checksums in `dependencies.lock.json`, populating
`deps/pico-sdk` and `tools`. These generated directories are ignored by Git.
No administrator privileges, device access or global `PATH` changes are used.
An optional `-ToolchainRoot` places the downloaded cache elsewhere; the lock and
patch always come from this source directory.

The retained versions are Pico SDK **2.1.1**, Arm GCC **14.2.Rel1**, and
picotool/pioasm **2.1.1**. The TinyUSB RP2350 stability patch is kept in `patches`
and applied idempotently to the shared SDK, preserving the previous build inputs.
The IF820 firmware itself targets RP2040.

IF820 firmware and app-bundle scripts use this directory by default. They accept
`-ToolchainRoot` for another prepared directory with the same `deps`/`tools`
layout; the former `-PicoProject` parameter remains an alias for compatibility.
Codec source and notices are maintained separately in `windows/third-party`.

When moving an existing checkout to this layout, rename its IF820 `build-firmware`
and `build-backup` directories before rebuilding. A fresh CMake cache avoids
retaining compiler or SDK paths from the previous toolchain location.
