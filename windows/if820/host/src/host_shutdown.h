// SPDX-License-Identifier: GPL-3.0-only
#ifndef NTPODS_HOST_SHUTDOWN_H
#define NTPODS_HOST_SHUTDOWN_H

#include <stdbool.h>
#include <stdint.h>

// BTstack allows its HALTING sequence 1000 ms. Keep servicing it, with a
// separate bound below the daemon's 3000 ms forced termination deadline.
#define HOST_SHUTDOWN_TIMEOUT_MS 1500u

typedef struct {
    bool started;
    bool finished;
    uint32_t started_at;
} host_shutdown_t;

typedef struct {
    void (*stop_work)(void);
    void (*power_off)(void);
    void (*finish)(bool timed_out);
} host_shutdown_ops_t;

static inline void host_shutdown_begin(host_shutdown_t *shutdown, uint32_t now,
                                       const host_shutdown_ops_t *ops) {
    if (shutdown->started) return;
    // Commit before callbacks: power_off can synchronously emit OFF when
    // startup failed or the controller has not reached WORKING yet.
    shutdown->started = true;
    shutdown->started_at = now;
    ops->stop_work();
    ops->power_off();
}

static inline void host_shutdown_poll(host_shutdown_t *shutdown, uint32_t now,
                                      bool controller_off,
                                      const host_shutdown_ops_t *ops) {
    if (!shutdown->started || shutdown->finished) return;
    bool timed_out = (uint32_t)(now - shutdown->started_at) >= HOST_SHUTDOWN_TIMEOUT_MS;
    if (!controller_off && !timed_out) return;
    shutdown->finished = true;
    ops->finish(!controller_off);
}

#endif
