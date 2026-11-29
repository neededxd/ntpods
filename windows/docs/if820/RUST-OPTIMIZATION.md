# Daemon release optimization

The daemon uses `opt-level = 3`, `lto = true`, and `strip = true`. The change
from `s` to `3` was selected from measured production protocol functions, not
from the elapsed time of the unit-test suite. No `codegen-units` override was
introduced.

## Measurement, 2026-11-29

Windows x64, AMD Ryzen 9 9950X3D, rustc 1.100.0
(`0ef1bc386`, LLVM 23.1.5), MSVC linker 14.50.35717. Both variants used Rust
LTO, static CRT, and native C `/GL` plus `/LTCG`; only the Cargo release
optimization level changed. The bundled C compiler also maps Cargo's level
to `/O1` for `s` or `/O2` for `3`, but the measured functions do not call C.

Each workload ran an untimed warmup followed by 11 timed samples per process.
Eight separate process trials used the order `s, 3, 3, s, s, 3, 3, s`, giving
44 samples per workload and profile. Inputs and outputs cross
`std::hint::black_box`; fixture setup, process startup, compilation, and test
harness startup are outside the measured intervals. All samples are retained.
Other task builds were paused during timing; normal Windows background activity
and CPU scheduling were not controlled.

| Workload (one iteration) | Iterations/sample | `s` median ns | `3` median ns | Median time reduction |
| --- | ---: | ---: | ---: | ---: |
| AAP battery + multipoint parsing, control construction/parsing, L2CAP framing | 1,000,000 | 57.14 | 51.39 | 10.1% |
| IF820 status JSON parsing, readable connection status, peer address parsing | 200,000 | 717.40 | 617.43 | 13.9% |
| IPC state-event serialization + incoming command parsing | 100,000 | 1124.65 | 621.09 | 44.8% |

| Workload | `s` sample min-max ns | `3` sample min-max ns | `s` process-median min-max ns | `3` process-median min-max ns |
| --- | ---: | ---: | ---: | ---: |
| AAP | 56.34-66.12 | 49.65-53.00 | 56.98-57.77 | 50.03-51.90 |
| IF820 status | 701.88-1149.75 | 600.93-654.79 | 710.00-1058.38 | 614.80-622.28 |
| IPC | 1092.30-1203.68 | 592.63-1218.83 | 1119.26-1134.13 | 608.84-1114.13 |

In particular, the first `3` process's IPC median was 1114.13 ns versus about
609-621 ns in the other three processes; the first `s` status trial was also
slower than its other three trials. These outliers remain in the results. Each
of the three workloads still improved consistently at the process-median level.
The numbers support choosing `3` for these CPU paths; they do not establish an
end-to-end latency, audio quality, battery life, SQLite, or whole-daemon speedup.
The workload uses synthetic valid packets/statuses and four common commands;
it opens no device handles or named pipes.

The stripped production executable grew from **2,195,456 bytes** (`s`) to
**2,993,152 bytes** (`3`): **797,696 bytes / 36.3%** larger. This is the measured
speed/size tradeoff, with the same LTO configuration in both builds.

## Release LTO coverage

`Build-Daemon.ps1` always builds Release. Cargo's `lto = true` optimizes the Rust
daemon and its Rust dependencies, including `ntpods-ipc`. The script additionally
sets target-specific `CFLAGS_x86_64_pc_windows_msvc=/GL` for the FFmpeg C shim
and bundled SQLite, and passes `/LTCG` to the MSVC linker. These are separate
Rust and native MSVC optimization passes, not cross-language LLVM LTO.
The script restores its process environment after success or failure, so native
release flags do not leak into a later Debug build.

MSVC `/GL` SQLite objects lose their native symbol-index entries when packaged
inside `libsqlite3_sys.rlib`. A first link attempt consequently failed with
unresolved `sqlite3_*` symbols. The original `sqlite3.lib` retains those entries.
For Release/MSVC only, `build.rs` also links that original static archive using
the library search path supplied by `libsqlite3-sys`. This fixes the observed
failure without hardcoded generated paths or vendored dependency patches.

Use `Build-Daemon.ps1` (also used by IF820 CI) for the complete release build.
A plain `cargo build --release` retains Rust LTO but does not set the script's
native `/GL` flags. Prebuilt FFmpeg DLLs remain their vendor builds.

## Reproduce

From the repository root, after preparing the local Windows build tools:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File windows/scripts/Measure-DaemonOptimization.ps1
```

The script builds both profiles with the locked offline dependency cache, copies
their test and production executables into `windows/build-rust-optimization`,
then runs the benchmark in balanced order. To separate build load from timing:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File windows/scripts/Measure-DaemonOptimization.ps1 -BuildOnly
# Wait for other builds and CPU-heavy work to finish.
powershell -NoProfile -ExecutionPolicy Bypass -File windows/scripts/Measure-DaemonOptimization.ps1 -RunOnly
```

Raw `run-*.txt` output, `samples.csv`, `summary.csv`, `environment.json`, build
messages, and executable sizes stay in that ignored build directory. Each
summary group must contain 44 samples, with 264 samples overall. The benchmark
is an explicitly ignored unit test in `daemon/src/optimization_bench.rs`; normal
tests do not make timing assertions. Windows GUI-subsystem test executables are
launched hidden with an explicit wait and redirected output.

After a comparison, build the selected Cargo profile through the usual script:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File windows/scripts/Build-Daemon.ps1 -Test
powershell -NoProfile -ExecutionPolicy Bypass -File windows/scripts/Build-Daemon.ps1
```

Validation with the selected profile: **45 tests passed, 1 manual benchmark
ignored**, and the production release build succeeded. Seven existing Rust
warnings remain (unused variables/assignments and a private interface).
