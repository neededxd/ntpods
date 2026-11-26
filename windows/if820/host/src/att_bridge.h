// SPDX-License-Identifier: GPL-3.0-only
#ifndef NTPODS_ATT_BRIDGE_H
#define NTPODS_ATT_BRIDGE_H
#include <stdbool.h>
#include <stdint.h>

// All calls run on the BTstack thread. init follows l2cap_init, before power-on.
void att_bridge_init(void);
void att_bridge_set_peer(const uint8_t addr[6], bool connected);
// Queues a copy. true means accepted for asynchronous transmission, not delivered.
bool att_bridge_send(const uint8_t *packet, uint16_t size);
bool att_bridge_ready(void);
bool att_bridge_registered(void);
uint32_t att_bridge_incoming(void);
// Last BTstack status, or 0x10001..0x10006 for local validation/lifecycle errors.
uint32_t att_bridge_error(void);
#endif
