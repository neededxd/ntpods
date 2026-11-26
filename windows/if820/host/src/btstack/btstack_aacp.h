// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 han-um
// Derived from librepods (https://github.com/librepods-org/librepods), GPL-3.0.
//
// AACP (Apple Accessory Protocol) channel for the AirPods hi-res mic:
// establishes L2CAP PSM 0x1001, runs the init handshake, START/STOPs the
// mic stream, and demuxes type-0x58 audio SDUs into AAC-ELD access units.
//
// Ported from librepods (linux-rust branch) aacp.rs / aacp_audio.rs.
//

#ifndef BTSTACK_AACP_H
#define BTSTACK_AACP_H

#include <stdint.h>
#include <stdbool.h>
#include "btstack.h"
#include "../ntpods_protocol.h"

// One-time setup. Call once from btstack_main() after l2cap_init().
void aacp_init(void);

// Initiate the AACP L2CAP connection (PSM 0x1001) to the given AirPods address.
// Call once the A2DP signaling connection to the same device is established.
// A short settle delay is applied internally before the outgoing connect.
void aacp_connect(bd_addr_t addr);

// Tear down the AACP channel if open.
void aacp_disconnect(void);

// True once the channel is open (handshake may still be in flight).
bool aacp_is_connected(void);
// True after the paced handshake/features/notification initialization settles.
bool aacp_session_ready(void);
// Copy up to NTPODS_CONTROL_MAX bytes, respecting the peer MTU and reserving
// queue space for mic/init. Used by the standalone controls and app backend.
bool aacp_send_control(const uint8_t *data, uint16_t len);
int aacp_self_test(void);

// Call with the BTstack async-context lock held. Success means queued;
// the actual listening mode is updated only from an AirPods notification.
bool aacp_set_anc(uint8_t mode);
void aacp_get_telemetry(ntpods_telemetry *state);

// --- Hi-res mic stream ---

// Send the mic START / STOP byte sequences. If the channel is not open yet,
// START is remembered and fired once it is. START also arms the per-second
// RX statistics report; STOP stops it.
void aacp_mic_start(void);
void aacp_mic_stop(void);

// True between aacp_mic_start() and aacp_mic_stop()/channel close.
bool aacp_mic_active(void);

#endif // BTSTACK_AACP_H
