// SPDX-License-Identifier: GPL-3.0-only
#ifndef NTPODS_CONNECTION_GUARD_H
#define NTPODS_CONNECTION_GUARD_H
#include <stdbool.h>
#include <stdint.h>
#define NTPODS_PAIRING_TIMEOUT_MS 120000u
typedef struct {
    bool allowed, pairing, pairing_timed_out, retry_blocked;
    uint8_t auth_error;
    uint32_t pairing_started;
} connection_guard;
static void connection_guard_start(connection_guard *g, bool pairing, uint32_t now) {
    *g=(connection_guard){.allowed=true,.pairing=pairing,.pairing_started=now};
}
static void connection_guard_stop(connection_guard *g) {
    g->allowed=false;g->pairing=false;
}
static bool connection_guard_auth(connection_guard *g, uint8_t error) {
    // A later generic authentication error must not hide the original SSP
    // refusal (for example 0x18 followed by 0x05), or revive a stopped attempt.
    if(!g->allowed||g->auth_error)return false;
    if(error!=0x05&&error!=0x06&&error!=0x17&&error!=0x18)return false;
    g->auth_error=error;g->retry_blocked=true;connection_guard_stop(g);return true;
}
// Unsigned subtraction preserves the deadline across the 32-bit run-loop wrap.
static bool connection_guard_poll(connection_guard *g, uint32_t now, bool ready) {
    if(!g->pairing)return false;
    if(ready){g->pairing=false;return false;}
    if((uint32_t)(now-g->pairing_started)<NTPODS_PAIRING_TIMEOUT_MS)return false;
    g->pairing_timed_out=true;g->retry_blocked=true;connection_guard_stop(g);return true;
}
#endif
