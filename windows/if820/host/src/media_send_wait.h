// SPDX-License-Identifier: GPL-3.0-only
#ifndef NTPODS_MEDIA_SEND_WAIT_H
#define NTPODS_MEDIA_SEND_WAIT_H

#include <stdbool.h>
#include <stdint.h>

#define MEDIA_SEND_RETRY_MS 100u
typedef struct {
    bool active, reported;
    uint32_t started_at, requested_at;
} media_send_wait_t;

static inline void media_send_wait_reset(media_send_wait_t *wait) {
    wait->active = false;
    wait->reported = false;
    wait->started_at = wait->requested_at = 0;
}

// A CAN_SEND request can synchronously invoke the sender. Commit all state
// before the caller issues the request; successful send may reset it inline.
static inline bool media_send_wait_poll(media_send_wait_t *wait, uint32_t now,
                                       bool packet_ready, bool authorized, bool *report) {
    *report = false;
    if (!packet_ready || !authorized) {
        media_send_wait_reset(wait);
        return false;
    }
    if (!wait->active) {
        wait->active = true;
        wait->started_at = wait->requested_at = now;
        return false;
    }
    if ((uint32_t)(now - wait->requested_at) < MEDIA_SEND_RETRY_MS) return false;
    wait->requested_at = now;
    *report = !wait->reported;
    wait->reported = true;
    return true;
}

#endif
