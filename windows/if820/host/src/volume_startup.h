// SPDX-License-Identifier: GPL-3.0-only
#ifndef NTPODS_VOLUME_STARTUP_H
#define NTPODS_VOLUME_STARTUP_H

#include <stdbool.h>

#define VOLUME_STARTUP_MAX_ATTEMPTS 12u
typedef struct {
    int confirmed;
    unsigned attempts;
    bool pending, awaiting;
} volume_startup_t;

static inline void volume_startup_reset(volume_startup_t *volume, bool connected) {
    volume->confirmed = -1;
    volume->attempts = 0;
    volume->pending = connected;
    volume->awaiting = false;
}
static inline bool volume_startup_begin(volume_startup_t *volume) {
    if (!volume->pending || volume->attempts >= VOLUME_STARTUP_MAX_ATTEMPTS) return false;
    volume->attempts++;
    return true;
}
// Only a local busy result is retried. Queuing a command is not confirmation.
static inline bool volume_startup_sent(volume_startup_t *volume, bool queued, bool busy) {
    volume->awaiting = queued;
    volume->pending = !queued && busy && volume->attempts < VOLUME_STARTUP_MAX_ATTEMPTS;
    return volume->pending;
}
static inline void volume_startup_finish(volume_startup_t *volume) {
    volume->pending = false;
    volume->awaiting = false;
}
static inline bool volume_startup_response(volume_startup_t *volume, bool accepted, unsigned value) {
    volume_startup_finish(volume);
    if (!accepted || value > 127) return false;
    volume->confirmed = (int)value;
    return true;
}
static inline bool volume_startup_notification(volume_startup_t *volume, unsigned value, bool changed) {
    if (value > 127) return false;
    volume->confirmed = (int)value;
    // An initial INTERIM reports the old value, not user intent. A later
    // CHANGED wins over our startup policy; never fight earbud volume gestures.
    if (changed || value == 127) volume_startup_finish(volume);
    return true;
}
#endif
