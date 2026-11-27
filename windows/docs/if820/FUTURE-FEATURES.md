# Head gestures and audio latency

Feasibility review: **26 November 2026**. These features have not been implemented or physically validated by this fork. The existing IF820 user-mode transport is a suitable starting point; neither proposal inherently requires a new Windows kernel driver or a Secure Boot change.

## Head gestures

Head gestures interpret a nod or head shake as an action. LibrePods Android uses motion reports from the AirPods and a software classifier, then invokes Android call controls. It does not simply receive an already-decoded "answer call" event. See its pinned [gesture classifier](https://github.com/librepods-org/librepods/blob/89356c08cea3db0b6b54792d9329d09a87cc85fa/android/app/src/main/java/me/kavishdevar/librepods/utils/GestureDetector.kt) and [call handling](https://github.com/librepods-org/librepods/blob/89356c08cea3db0b6b54792d9329d09a87cc85fa/android/app/src/main/java/me/kavishdevar/librepods/services/AirPodsService.kt#L2107-L2205).

LibrePods requests sensor reports over AACP opcode `0x17`. Its preferred alternate request uses motion service `0x10`; its older request uses `0x0e`, which this fork's upstream sensor definitions identify as activity classification. A Windows implementation should use the typed motion service and verify the report layout on the target firmware, rather than copying the older request or trusting fixed byte offsets. Sources: [LibrePods sensor commands](https://github.com/librepods-org/librepods/blob/89356c08cea3db0b6b54792d9329d09a87cc85fa/android/app/src/main/java/me/kavishdevar/librepods/bluetooth/AACPManager.kt#L661-L781), local [sensor framing](../../daemon/src/aap.rs).

The existing IF820 bridge already forwards AACP control packets, and the daemon has sensor command framing. The remaining work is:

1. Add motion start/stop lifecycle and a bounds-checked, service-aware decoder. Handle reconnects, stale samples and firmware variants without disturbing microphone or heart-rate streams.
2. Add a test display and nod/shake classifier with calibration, confidence thresholds, debounce and a cooldown. Enable actions only in a clear user-selected context to limit accidental triggers.
3. Expose settings and action mappings. Media play/pause can build on the existing [Windows media-session code](../../daemon/src/media.rs). Calling actions require integration with the selected Windows calling application; LibrePods' Android Telecom calls cannot be reused directly. Do not promise universal Teams, Zoom or Discord support.
4. Verify deliberate nods/shakes, ordinary movement, walking, one-earbud use, removal, reconnects and coexistence with audio/heart rate. Record false activations and missed gestures, not just one successful demonstration.

This is a moderate feature for a motion test and media actions; dependable calling integration adds application-specific work. LibrePods may reclaim audio ownership when tracking starts, so the Windows lifecycle also needs to preserve intentional multipoint behavior. See its [tracking lifecycle](https://github.com/librepods-org/librepods/blob/89356c08cea3db0b6b54792d9329d09a87cc85fa/android/app/src/main/java/me/kavishdevar/librepods/services/AirPodsService.kt#L3143-L3175).

## What "low-latency mode" means

The upstream NTPods comparison table lists low-latency mode for **MagicPods**, not LibrePods. MagicPods documents this feature as reducing audio wake-up delay during repeated play/pause operations by preventing headphone standby. It can consume more battery. That description is different from a promise of lower continuous end-to-end audio latency. [MagicPods AirPods Pro 3 documentation](https://help.magicpods.app/headphones/apple-airpodspro3/#low-audio-latency)

The current IF820 host already continues its Bluetooth audio schedule and generates encoded silence when USB playback becomes idle. `set_usb_streaming(false)` does not itself suspend the Bluetooth stream. Thus, some anti-standby behavior already exists internally; a checkbox alone does not establish an improvement. See [audio scheduling and idle handling](../../if820/host/src/btstack/btstack_avdtp_source.c).

There are two separate possible changes:

| Goal | Work required | Evidence required |
| --- | --- | --- |
| User-selectable fast audio resume | Formalize the existing idle behavior, add a deliberate suspend/resume policy and setting, handle removal/disconnect/other-device ownership. | Compare first-sound delay after different idle periods; verify no missing beginnings/tails, unwanted playback or ownership changes; assess battery impact. |
| Lower continuous audio latency | Measure the complete Windows/USB/codec/Bluetooth/AirPods path, then tune buffering and pacing with conservative fallback. | Repeatable end-to-end measurements alongside underrun/drop counts during playback, duplex calls and host load. |

The host already supports AAC-ELD playback. Codec frame duration, queue capacity and prefill are different quantities; none is a measured end-to-end latency. Reducing buffering may reintroduce the audio breakup corrected during integration. Keep the current stable defaults until measurements demonstrate a useful improvement without unacceptable dropouts.

### Playback investigation: 27 November 2026

A user-provided 12-minute log showed two short stream interruptions while the
radio, AACP and USB playback remained connected. Each interruption added twelve
failed media sends; the USB drop/overrun counters and host underrun counter
remained zero. An offline reproduction using the configured FDK-AAC encoder
found that the old estimated-size packet assembly can exceed its 986-byte
payload budget. A packet exceeding the negotiated Bluetooth limit would be
rejected repeatedly before entering suspend/restart recovery. However, the live
updated connection negotiated a 1011-byte limit, larger than the first fixture's
997-byte maximum. A broader deterministic fixture then produced packets as
large as 1143 bytes, reproducing a rejection against that actual limit too.
The correction carries whole access units into the next packet without changing
the codec quality. This strongly supports the suspected failure mechanism, but
does not recover the missing historical status codes. New failure diagnostics
record status, packet length and negotiated limit to distinguish oversized
packets from transport congestion.

The same log contains **140–240 ms of actual queued host PCM**, averaging about
171 ms. Its queue stays elevated after recovery rather than returning to the
40 ms startup prefill. An installed-app startup log also shows a full queue
before the first media packet is sent. Preventing stale pre-start/recovery PCM
from becoming a permanent backlog is therefore a separate, conservative
latency correction; it does not require reducing the existing queue capacity or
prefill. The installed correction uses a 60 ms prefill: an extra 20 ms of margin
after a longer live test exposed one brief underrun with the original 40 ms
prefill. The USB input and host pacing clocks differ slightly, so larger prefill
alone is not a permanent clock-drift solution. Sustained low-latency operation
needs further clock-matching work and longer validation. See
[validation](VALIDATION.md) for the tests and deployment status.

Those queue durations are only one part of the path. Neither a perceived
play/pause delay nor the host queue counter establishes acoustic end-to-end
latency. A quantitative claim about total latency still needs synchronized
playback and acoustic capture; additional buffer reductions remain experimental.

Recommended sequence: first implement a motion diagnostics page and reliable gesture detection, then explicit action mappings. Independently measure idle resume and continuous latency before deciding which audio setting is useful. Keep both additions as separately reviewable changes from the existing IF820 transport.

## Reference revision

The supplied `kavishdevar/librepods` URL redirects to `librepods-org/librepods`. The implementation reviewed here is pinned to [commit `89356c08cea3db0b6b54792d9329d09a87cc85fa`](https://github.com/librepods-org/librepods/commit/89356c08cea3db0b6b54792d9329d09a87cc85fa). This document records feasibility and proposed validation, not a claim of implemented feature parity.
