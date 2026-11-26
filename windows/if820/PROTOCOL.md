# NTPods IF820 bridge protocol, version 1

The USB composite device is `CAFE:4012`. Interface 0 is CDC HCI, interface 2 is CDC PCM, and interface 4 begins USB Audio 2.0. Both CDC interfaces use binary data. The Windows panel communicates with the companion through its standard input/output; it never sends JSON to the dongle.

## HCI serial interface

The HCI CDC interface carries unmodified H4 packets to the CYW20820. Its UART uses 3,000,000 baud, 8N1, with hardware CTS and bounded receive buffering/software RTS. The bridge resets the radio once before USB enumeration, with both UARTs pulled high and undriven. DTR opens or closes the UART and clears bridge buffers; it does not reset the radio. This avoids Windows serial enumeration accidentally putting the controller into its programming mode. A new companion session sends HCI Reset. Unplugging and reconnecting the dongle provides full recovery after interrupted H4 traffic.

## PCM serial interface

Each binary packet starts with this 12-byte header:

| Offset | Size | Meaning |
|---|---|---|
| 0 | 4 | ASCII `NTPD` |
| 4 | 1 | Packet type |
| 5 | 1 | Flags, currently zero |
| 6 | 2 | Payload length, unsigned little-endian, at most 4096 |
| 8 | 4 | Sequence number, unsigned little-endian |

| Type | Direction | Payload |
|---|---|---|
| 1 | Device to host | 48 kHz stereo signed 16-bit little-endian PCM; whole four-byte stereo frames |
| 2 | Host to device | 64 kHz mono signed 16-bit little-endian PCM; whole two-byte samples |
| 3 | Device to host | Four bytes: speaker open, microphone open, protocol version `01 00` |
| 4 | Host to device | Empty; request current stream state |
| 6 | Device to host | Diagnostic unsigned little-endian 32-bit counters; optional extensions may follow |

Stream state is sent when USB alternate settings change, on a request, and once per second. Microphone packets are accepted only while its USB streaming interface is open. Missing microphone samples become silence; buffering is bounded. Windows volume and mute are applied to speaker PCM on the RP2040 before it reaches the encoder.

The Windows PCM port uses overlapped reads and writes for simultaneous playback and capture. USB CDC transfers batch up to 512 bytes; firmware parses received bytes from blocks rather than invoking the USB stack per byte. The microphone starts after a 4096-byte prefill, accommodating the AirPods' batched radio packets. Windows playback uses a 40 ms prefill before encoding.

The first four diagnostic counters are microphone underruns, playback overflows, UART receive overflows, and microphone overflows. Current diagnostic extensions are radio startup phase, GPIO input levels, UART TX byte count, UART RX byte count and UART flag register. Consumers must tolerate additional counters.

The PCM port's baud setting does not limit native USB throughput. The companion sets it to 3,000,000. Setting it to **1200** explicitly requests the recovery bootloader, so normal clients must not use that setting.

## Windows companion control

Standard input accepts one JSON object per line: `{"cmd":"status"}`, `{"cmd":"pair"}`, `{"cmd":"reconnect"}`, or `{"cmd":"anc","mode":1}`. Modes 1–4 are Off, Noise cancellation, Transparency and Adaptive. The panel sends `{"cmd":"quit"}` for shutdown.

Heart-rate monitoring accepts `{"cmd":"heart_rate","enabled":true}` and the corresponding `false` command. It is off when the companion starts. The existing AACP channel carries the RTBuddy service initialization and one-second report requests; Bluetooth LE and a second radio connection are not required.

Machine-readable output lines start with `@NTPODS ` and contain JSON. Other lines are diagnostic text. Status includes `event`, `protocol`, `connected`, `aacp`, `mic`, `anc`, `left`, `right`, `case`, `hci_ready`, `playback`, and `audio_bridge`. Battery values of -1 and ANC mode 0 mean unknown. Command acknowledgement confirms queue acceptance; actual AirPods state is reported separately.

`aacp` becomes true only after the paced handshake, feature and notification sequence settles. Missing left/right battery or listening-mode telemetry triggers bounded notification retries. A missing case reading does not trigger retries because the case can be unavailable while the earbuds are worn.

Heart-rate fields are `heart_rate_enabled` (boolean), `heart_rate` (BPM or -1), `heart_rate_confidence` (128–255 or -1), `heart_rate_age_ms` (age or -1), and `heart_rate_state` (`disabled`, `connecting`, `warming_up`, `streaming`, `unavailable`, `error`). Only validated live RTBuddy samples from services 19, 20 or 84 may populate BPM. Readings require an exact 18-byte report, a recognized status trailer, BPM 30–220 and confidence at least 128. The reading expires after five seconds. This companion does not maintain a heart-rate history database.
