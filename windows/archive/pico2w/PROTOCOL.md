# USB control protocol v1

Transport: the composite USB CDC-ACM port, 115200 baud, DTR enabled. Baud does not control USB speed. Audio uses independent USB Audio Class interfaces. No raw microphone frames cross this protocol.

Host requests are ASCII JSON objects terminated by LF (CRLF is accepted):

```json
{"cmd":"status"}
{"cmd":"anc","mode":2}
{"cmd":"pair"}
{"cmd":"reconnect"}
```

ANC modes: 1 Off, 2 Noise cancellation, 3 Transparency, 4 Adaptive. Pair forgets the current pairing slot and starts discovery. Reconnect attempts the remembered peer. Poll status once a second; do not flood the serial interface.

Firmware responses start with the literal `@NTPODS `, followed by JSON and CRLF. Other lines are human-readable diagnostic output and must not be parsed as events.

```text
@NTPODS {"event":"status","protocol":1,"firmware":"ntpods-pico2w-0.1.0","connected":true,"aacp":true,"mic":false,"anc":2,"left":85,"right":82,"case":-1}
@NTPODS {"event":"ack","cmd":"anc","ok":true,"error":""}
@NTPODS {"event":"ack","cmd":"anc","ok":false,"error":"channel_not_ready_or_busy"}
```

`connected` describes A2DP, `aacp` an open proprietary channel, and `mic` the requested running microphone session (not a measurement of audible signal). `anc=0` means unknown; battery `-1` means unknown/absent. Battery and mode values are updated from AirPods notifications, reset on link changes, and are not invented from commands. An acknowledgement is acceptance into the firmware's bounded command queue, not confirmation from the AirPods.

Input lines have at most 95 bytes before newline; printable ASCII is accepted. Keys may occur in either order. Unknown/duplicate keys, unsupported commands, escaped strings, extra fields, invalid numbers and trailing data are rejected. Partial/oversized input is discarded through its newline. The queue holds three pending commands and consumes at most one per main-loop iteration. RX reads at most 64 bytes per USB tick; Bluetooth calls occur in the main loop under the BTstack async-context lock. No heap allocation is added by the protocol.

TX logging is best-effort through the inherited bounded CDC ring. Consumers must tolerate dropped diagnostic lines and recover on the next complete status line. The desktop panel disables controls after eight seconds without valid status.
