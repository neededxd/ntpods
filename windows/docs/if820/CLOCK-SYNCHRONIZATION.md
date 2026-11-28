# IF820 clock matching and playback latency

Updated **28 November 2026**. Source-clock pacing is implemented in the Windows host. The selected AAC-ELD configuration uses a **30 ms initial PCM target, a 2 ms timer and one access unit per packet**. A live software probe measured render submission to encoder ingestion at **64.966-70.847 ms** across three trials. This is not acoustic or end-to-end latency.

The installed implementation also retains up to **240 ms of earned media allowance** through short scheduling/transport stalls and while queued PCM drains after USB playback stops. The final build was installed at **14:10:59 UTC**, with playback starting at **14:11:19.435 UTC**. A 10-minute streaming check recorded no playback drops, underruns, send errors or clipped allowance, including a measured 73 ms send wait; see [validation](VALIDATION.md) for the interval and limitations. The timing measurements below came from the earlier 30 ms build, before the final stop/tail safeguard; they do not independently measure final-build acoustic latency.

Installed host SHA-256: `CE9C4F4E24CB59DBB8F4C18CE570618781474ABF043783A189FE2D2AD6AE86EA`.

## What runs where

```mermaid
flowchart LR
    W[Windows application and audio engine] --> U[Dongle USB speaker endpoint]
    U --> C[Dongle PCM ring and USB CDC]
    C --> H[Host receive queue and PCM queue]
    H --> E[Host AAC-ELD encoder and RTP]
    E --> B[USB HCI and IF820 Bluetooth radio]
    B --> A[AirPods buffer, decoder and DAC]
    Q[Host monotonic QPC clock] --> E
```

Windows sends PCM to the dongle's USB sound card. The dongle returns that PCM to the host for AAC-ELD encoding, then carries the encoded Bluetooth traffic to the IF820 radio. These changes are in the host executable; they require no firmware flash, custom Windows audio driver or Secure Boot change. Microphone timing remains a separate path.

The controller follows the observed USB source rate relative to the host clock. It changes **when** complete PCM frames are encoded, without resampling, dropping or repeating samples for routine rate correction. The negotiated 48 kHz codec rate and successful-send RTP accounting remain intact. It does not synchronize the AirPods' DAC oscillator to Windows.

## Implemented configuration and recovery

| Item | Configuration / behavior |
| --- | --- |
| Playback format | 48 kHz, stereo, 16-bit PCM; 480 frames per AAC-ELD access unit (10 ms) |
| Initial target | 30 ms / three codec frames; each underrun increases the target by 10 ms, up to 60 ms, and re-primes once |
| PCM capacity | 24 slots / 240 ms; this is headroom, not a fixed playback delay |
| Timer and packetization | Nominal 2 ms timer; at most one AAC-ELD access unit per tick and per packet; actual sends still require CAN_SEND credits |
| Source observation | Reader-side cumulative PCM counts and QPC arrival timestamps, independently of main-loop queue draining |
| Rate estimate | Regression over approximately 30-60 seconds of qualified observations |
| Correction | Total limit +/-200 ppm; slow queue correction limited to +/-100 ppm; 2-second queue filter and 10 ppm/second command slew |
| Learning exclusions | Startup/reprime, stale input, counted loss, long scheduling gaps and substantial backpressure; ordinary short CAN_SEND waits do not repeatedly reset learning |
| Lifecycle | Fresh START and stream/gain boundaries reset or rebase timing. Duplicate START preserves active playback; peer SUSPEND remains authoritative |
| Stall recovery | Retain earned allowance up to PCM capacity, including a queued PCM tail after USB stops; drain it under existing send credits and one-unit-per-tick limits |

The original four-frame **40 ms allowance cap** was independent of the prefill. A scheduling stall could discard elapsed encoding allowance while leaving the corresponding PCM queued. A slow ppm correction cannot quickly remove that extra delay: even 200 ppm removes only 0.2 ms of excess queue per second. The implementation raises this bounded allowance to 240 ms while real playback or its queued tail exists. This preserves elapsed work without borrowing from future time or resetting the codec/RTP stream. Larger discarded allowance is still counted as `debt_clipped`; no finite buffer covers arbitrary stalls.

The final partial PCM slot is padded only in its unused portion when USB playback stops. Retaining the allowance limit while that tail drains prevents a stop event from reinstating the old 40 ms cap prematurely. This recovery mechanism is distinct from slow clock-rate matching and requires its own live validation.

Relevant implementation: [clock controller](../../if820/host/src/playback_clock.h), [playback and packetization](../../if820/host/src/btstack/btstack_avdtp_source.c), [queue constants](../../if820/host/src/btstack/btstack_avdtp_source.h), [reader observations](../../if820/host/src/audio_bridge.c), and [host polling](../../if820/host/src/main.c).

`PLAY queued_ms` includes ready PCM and the partial filling slot. `CLOCK bridge_ms` and `bridge_age_ms` describe host CDC backlog separately. `debt_peak_ms` records the peak earned allowance, and `send_wait_max_ms` records credit-wait observations sampled by the nominal 2 ms timer; zero does not prove that every send was instantaneous. These metrics exclude codec algorithmic delay, radio time and the AirPods' buffer. Queue capacity, occupancy and residence time are different quantities; do not add the partial-slot wait twice.

## Live software timing: 30 ms target

At **14:06:16 UTC on 28 November**, [Measure-PlaybackLatency.py](../../if820/scripts/Measure-PlaybackLatency.py) completed three trials on the connected IF820. The USB playback stream was **already active**. These are new render submissions into a running pipeline, not cold USB startup, connection setup, browser-click latency or idle-to-first-sound measurements.

| Trial | Submission to host PCM admission | Host PCM admission to encoder ingestion | Submission to encoder ingestion |
| --- | ---: | ---: | ---: |
| 1 | 38.745 ms | 29.277 ms | 68.022 ms |
| 2 | 33.895 ms | 31.071 ms | 64.966 ms |
| 3 | 45.744 ms | 25.103 ms | 70.847 ms |
| Median | 38.745 ms | 29.277 ms | 68.022 ms |

Local raw artifact: ignored `windows/logs/latency-probe-30ms.json`. The table preserves the useful results without requiring private diagnostic files in a PR. There is no equivalent successful 60 ms baseline measurement, so these results do not establish a measured before/after saving. Changing the initial target from 60 to 30 ms removes 30 ms from that nominal queue budget; it does not prove a 30 ms acoustic improvement.

The probe emits a quiet 21 ms marker: 63 signs, each repeated for 16 stereo frames, at -36.1 dBFS peak. It matches the distinctive trailing 57 symbols and infers the original marker position using the known 96-frame leading run, which may be obscured by startup gain. It records QPC immediately around `waveOutWrite`, then correlates host PCM-admission and encoder-ingestion timestamps. No microphone or serial port is opened, no audio is recorded, and no volume/default-device setting is changed.

The detector reports phase bounds rather than claiming exact sample identification. In these trials the sample interval spanned 46 frames (0.9583 ms); the possible positions were admitted in the same or adjacent processing calls and entered the same encoder slot. Consequently, some reported QPC intervals round to identical values. That does **not** imply sub-millisecond acoustic accuracy. The timestamps measure software call sites, and the phase bounds are not calibrated confidence bounds for the whole pipeline.

QPC provides comparable timestamps across processes on one Windows system, so asynchronous log-writing delay is excluded from these intervals. [Microsoft QPC documentation](https://learn.microsoft.com/en-us/windows/win32/sysinfo/acquiring-high-resolution-time-stamps)

The measurement stops **before encoder output and Bluetooth delivery**. FDK's `nDelay` is reported separately; one codec frame's duration is not its complete algorithmic delay. WASAPI loopback can copy the Windows audio-engine output before the hardware, while an audio clock for this USB endpoint observes the dongle endpoint, not the remote AirPods DAC. Neither proves when sound reaches the listener. [Microsoft loopback documentation](https://learn.microsoft.com/en-us/windows/win32/coreaudio/loopback-recording), [IAudioClock::GetPosition](https://learn.microsoft.com/en-us/windows/win32/api/audioclient/nf-audioclient-iaudioclock-getposition)

`IAudioClient::GetStreamLatency` reports a constant maximum for an initialized stream, not an observed end-to-end delay. An AVDTP sink delay report is a device-reported estimate covering sink buffering, decoding and rendering in 0.1 ms units; it is not a continuous DAC sample counter. The existing handler prints those reports, but no calibrated AirPods playout feedback was established here. Avoid summing codec-delay and sink-delay figures whose scopes may overlap. [Microsoft stream-latency documentation](https://learn.microsoft.com/en-us/windows/win32/api/audioclient/nf-audioclient-iaudioclient-getstreamlatency), [official Espressif A2DP API](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/api-reference/bluetooth/esp_a2dp.html)

## How much latency can this remove?

The selected change reduces the nominal host prefill from 60 to 30 ms: **30 ms
of that budget**. Clock matching prevents gradual queue drift; retaining elapsed
allowance prevents additional latency from accumulating after short stalls.
Neither effect establishes a measured acoustic improvement without a comparable
before/after acoustic reference.

Relative to the original 60 ms target, a 20 ms target would save 40 ms and a
single-frame 10 ms target would save 50 ms. The former has little simulated
headroom; the latter has not been established as usable. Removing all 60 ms is
only a zero-queue arithmetic ceiling, not a practical configuration. From the
selected 30 ms setting, those further theoretical reductions are 10 and 20 ms.

The live probe also spent 34-46 ms between render submission and host PCM
admission. Lowering the host queue cannot remove that measured upstream path,
or the unmeasured Bluetooth/AirPods delay after the encoder. This work does not
justify promising the removal of a perceived half-second click-to-sound delay.

## Validation and remaining work

| Check | Evidence / limit |
| --- | --- |
| Fractional accounting and lifecycle | Offline tests pass for fractional budgets, timer wrap, stale input, freeze/reset and counted clipping |
| Rate matching | Two-hour simulated runs pass at +/-25, +/-50, +/-100 and +/-200 ppm, with burst arrivals and selected rate reversals; simulated time is not live hardware endurance |
| Lower targets | Fast-timer simulations pass for 40, 30 and 20 ms under their modeled envelope. The smallest 20 ms reversal margin was only 90 frames / **1.875 ms**; the corresponding 30 ms case retained 570 frames / 11.875 ms. Select **30 ms**; 20 ms is not established as reliable on hardware |
| Scheduling and credit stalls | Simulations compare the old 40 ms cap with retained 240 ms allowance for 48/75/100 ms scheduling gaps and CAN_SEND blocks, plus a 140 ms credit block. Sample accounting is conserved; retained-debt cases avoid clipping and recover under their modeled send schedule |
| Codec and packetization | Host self-tests cover ordered PCM, packet bounds, deferred access units, one-unit packets, successful-send RTP accounting and delayed/synchronous CAN_SEND behavior |
| Marker robustness | Strict C tests and Python self-tests pass for chunk/slot splits, early encoding, phase deduplication, gain, FIR smoothing, fractional resampling, 10/20/100 ms startup fades, log rotation and malformed/old events |
| 40 ms live trial | Source-rate learning operated, but the old 40 ms allowance cap accumulated latency after short stalls of unproven origin. At 13:55:35 UTC, `debt_clipped` reached 1,700 frames; queue occupancy subsequently exceeded 80 ms. The timer maximum stayed 22 ms; short credit waits were not logged. This identified a recovery defect rather than validating that cap |
| 30 ms live software probe | All three marker trials completed; numbers above apply to the pre-final recovery build and an already active USB stream |
| Final build | Offline checks and GitHub build passed. The 14:11:19.435 UTC START confirmed 30 ms prefill, 2 ms timer and one-unit packets. Through 14:21:28.841 UTC, playback counters remained clean and the queue averaged 30.46 ms; a 73 ms send wait retained its budget and recovered. User confirmed clear, responsive playback and pause/resume. This short check does not establish extended endurance or acoustic latency |

Offline entry points are [run-playback-clock-tests.cmd](../../if820/tests/run-playback-clock-tests.cmd), [connection/diagnostic tests](../../if820/tests/run-connection-diagnostics-tests.cmd), host `--self-test`, and `Measure-PlaybackLatency.py --self-test`. The probe's `--list` is read-only; `--run --render-name "Headphones (NTPods IF820 Audio)"` plays the quiet marker and requires the updated host. Pause other playback for a controlled probe; record whether USB was already streaming.

Remaining validation includes longer real playback under CPU/USB/radio load, duplex microphone and heart-rate/OSC use, idle/resume and reconnect, and comparison of cold-start versus already-running playback. Actual sound timing needs an acoustic reference/capture arrangement or equivalent calibrated instrumentation. A smaller host queue is not success if buffering merely moves into HCI or the AirPods.

## Historical investigation: baseline `d9ca967`

The initial read-only investigation on 28 November used source **`d9ca967257c43b6ae09b35e2f2147a2a592d1849`** and an installed-log snapshot ending **13:16:39 UTC**. It changed no app, firmware or installed binary. Its proposal-only status and 60 ms figures describe that historical baseline, not the implementation above.

That baseline used six-frame/60 ms prefill, a 240 ms PCM capacity, nominal QPC-paced consumption, a 10 ms AAC-ELD timer and up to three access units per packet. It had no continuous source-rate controller. The dongle playback ring had 16,384 bytes / 85.33 ms capacity and emitted blocks up to 768 bytes / 4 ms; capacity was not an imposed hold time. The host CDC receive queue could hold additional backlog outside `queued_ms`.

Intervals were split at START/disconnect/playback changes, report gaps, counter resets and new loss/discard events; ten seconds after boundaries were excluded. Regression fitted cumulative `input - consumed` against log time:

`operational mismatch in ppm = slope in stereo frames/second / 48,000 * 1,000,000`

| Historical interval, UTC | Duration | Fitted mismatch | Mean queued PCM |
| --- | ---: | ---: | ---: |
| 12:31:25-12:35:59 | 273 s | -30.67 ppm | 31.31 ms |
| 12:36:10-12:40:22 | 252 s | -44.21 ppm | 62.85 ms |
| 12:44:29-12:51:58 | 449 s | -22.66 ppm | 56.78 ms |
| 12:52:26-12:58:04 | 337 s | -36.34 ppm | 51.23 ms |
| 12:58:19-13:16:39 | 1,100 s | +5.37 ppm | 66.84 ms |

In four quieter intervals, input was approximately 47,997.95-47,998.79 stereo frames/s versus consumption around 47,999.88-48,000.07. This represented about 1.36-2.65 ms of queue-margin loss per minute. A finite prefill postpones that drift; it does not remove it. These are operational estimates from UTC log-receipt times, not calibrated oscillator measurements, and must not become a hard-coded correction.

The last interval mixed gradual drain with queue-gain steps: input was approximately 47,998.56 frames/s and consumption 47,998.30. Two-minute estimates varied roughly -72 to +222 ppm, and snapshot variation was about 6.3-9.8 ms. This motivated separate investigation of pacing-allowance clipping and rate matching. The later 40 ms live trial exposed the allowance-cap mechanism directly.

Historical artifacts remain under ignored `windows/logs/`: `clock-sync-telemetry-20261128.txt`, `clock-sync-analysis-20261128.json` and `analyze-clock-sync.py`. Adaptive pacing was selected because it preserves PCM without a new resampling filter. Host asynchronous sample-rate conversion remains an alternative if future measurements justify it; it is not part of this change.
