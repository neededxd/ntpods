# Optional remote volume ownership

Bridge firmware 0.2.0 retains the original USB volume gain by default. An
integrated host may bypass that gain after confirming a safe AirPods AVRCP
level. USB mute is always applied, including in bypass mode. The USB volume
control and its cached dB level continue to work, so returning to legacy mode
uses the latest Windows level.

Both messages use the existing `NTPD` frame header with flags zero and an
eight-byte payload. All integers are little endian.

| Frame | Payload |
| --- | --- |
| 7, gain control | `[1, mode, 0, 0, nonce_u32]` |
| 8, gain status | `[1, active, 1, 0, nonce_u32]` |

`mode` and `active` are zero for legacy USB gain or one for bypass. Status
byte 2 is the capability bit indicating bypass support. Invalid lengths,
versions, modes, or reserved bytes are ignored and do not renew the lease.

Every valid mode-one command renews a 2500 ms lease. The host should renew it
every 500 ms. Expiry immediately restores legacy gain and publishes inactive
status with the last valid nonce. A mode-zero command restores legacy gain
immediately and acknowledges its nonce. CDC PCM DTR disconnect/reconnect and
USB unmount reset to mode zero and nonce zero. RTS changes alone do not reset
the session.

Status is sent after each valid command, on lease expiry, and at least once
per second while CDC can accept data. If CDC is full, the latest status and
nonce remain pending; subsequent controls may coalesce into that response.
The host must use a fresh matching nonce when confirming a requested mode.

A gain-mode transition discards the firmware's pending playback ring only;
it preserves the microphone ring and priming state. The mode status is queued
before new-mode playback, and playback is held until that status fits CDC.
Old-mode PCM already queued in CDC precedes the status and cannot be recalled.
The host must discard/reset its queued playback and encoder state at this
boundary, and must not increase remote gain for legacy operation until it has
confirmed mode zero. Heartbeats that leave the mode unchanged do not clear PCM.

Run `tests/run-firmware-tests.cmd` from the IF820 project for native tests of
the actual parser, lease, status retry, PCM gain, mute, and ring transitions.
These tests do not open USB or Bluetooth devices.
