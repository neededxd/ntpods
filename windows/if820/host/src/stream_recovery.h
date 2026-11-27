// SPDX-License-Identifier: GPL-3.0-only
#ifndef NTPODS_STREAM_RECOVERY_H
#define NTPODS_STREAM_RECOVERY_H

#include <stdbool.h>

// A signaling connection alone does not authorize sending media. In particular,
// a peer SUSPEND (case close or multipoint switch) must not trigger a new START.
typedef struct {
    bool start_accepted;
    bool suspend_pending;
} stream_recovery_t;

static inline void stream_recovery_reset(stream_recovery_t *recovery) {
    recovery->start_accepted = false;
    recovery->suspend_pending = false;
}

static inline void stream_recovery_begin(stream_recovery_t *recovery) {
    recovery->start_accepted = false;
    recovery->suspend_pending = true;
}

static inline bool stream_recovery_suspend_accepted(stream_recovery_t *recovery,
                                                   bool locally_initiated) {
    bool restart = recovery->suspend_pending && locally_initiated;
    stream_recovery_reset(recovery);
    return restart;
}

static inline void stream_recovery_start_accepted(stream_recovery_t *recovery,
                                                 bool endpoint_streaming) {
    recovery->suspend_pending = false;
    recovery->start_accepted = endpoint_streaming;
}

static inline bool stream_recovery_can_send(const stream_recovery_t *recovery,
                                           bool endpoint_streaming) {
    return recovery->start_accepted && endpoint_streaming;
}

#endif
