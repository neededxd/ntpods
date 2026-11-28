// SPDX-License-Identifier: GPL-3.0-only
#include <stdio.h>
#include "stream_recovery.h"
#include "media_send_wait.h"

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); return 1; \
} } while (0)

int main(void) {
    stream_recovery_t recovery = {0};

    // A connected signaling/media channel is insufficient, including stale
    // can-send callbacks before the initial START has been accepted.
    CHECK(!stream_recovery_can_send(&recovery, true));
    stream_recovery_start_accepted(&recovery, true);
    CHECK(stream_recovery_can_send(&recovery, true));
    CHECK(!stream_recovery_can_send(&recovery, false));

    // Captured failure: peer SUSPEND, then rejected START while still connected.
    // Do not request START on peer suspend and never resume the media timer in
    // OPEN, regardless of how many delayed can-send/timer callbacks arrive.
    CHECK(!stream_recovery_suspend_accepted(&recovery, false));
    stream_recovery_reset(&recovery); // rejected START
    for (int tick = 0; tick < 1000; ++tick) {
        CHECK(!stream_recovery_can_send(&recovery, false));
    }
    CHECK(!recovery.suspend_pending);
    // A real peer resume (or the initial START after reconnect) is still valid.
    stream_recovery_start_accepted(&recovery, true);
    CHECK(stream_recovery_can_send(&recovery, true));

    // Legacy explicit recovery helper: media still needs an accepted START.
    // The production playback watchdog no longer requests SUSPEND on congestion.
    stream_recovery_begin(&recovery);
    CHECK(!stream_recovery_can_send(&recovery, true));
    CHECK(stream_recovery_suspend_accepted(&recovery, true));
    CHECK(!stream_recovery_can_send(&recovery, false));
    CHECK(!stream_recovery_can_send(&recovery, true));
    stream_recovery_start_accepted(&recovery, true);
    CHECK(stream_recovery_can_send(&recovery, true));

    // A peer suspend racing local recovery wins; a subsequent late local ACK
    // must not reclaim playback from the peer/multipoint owner.
    stream_recovery_begin(&recovery);
    CHECK(!stream_recovery_suspend_accepted(&recovery, false));
    CHECK(!stream_recovery_suspend_accepted(&recovery, true));
    CHECK(!stream_recovery_can_send(&recovery, true));

    // Missing/rejected suspend and disconnect all cancel the single recovery
    // attempt. A late ACK cannot start another loop or authorize media.
    stream_recovery_begin(&recovery);
    stream_recovery_reset(&recovery); // timeout/reject/disconnect
    CHECK(!stream_recovery_suspend_accepted(&recovery, true));
    CHECK(!stream_recovery_can_send(&recovery, true));
    stream_recovery_start_accepted(&recovery, false); // stale START, endpoint OPEN
    CHECK(!stream_recovery_can_send(&recovery, false));
    CHECK(!stream_recovery_can_send(&recovery, true));
    stream_recovery_start_accepted(&recovery, true); // current endpoint resumed
    CHECK(stream_recovery_can_send(&recovery, true));

    // Readiness retries survive clock wrap and cancellation without resetting
    // the accepted stream. Request timestamps are committed before callbacks.
    media_send_wait_t wait = {0}; bool report;
    CHECK(!media_send_wait_poll(&wait, UINT32_MAX - 50, true, true, &report));
    CHECK(!media_send_wait_poll(&wait, 48, true, true, &report));
    CHECK(media_send_wait_poll(&wait, 49, true, true, &report) && report);
    CHECK(!media_send_wait_poll(&wait, 148, true, true, &report));
    CHECK(media_send_wait_poll(&wait, 149, true, true, &report) && !report);
    CHECK(!media_send_wait_poll(&wait, 249, true, false, &report) && !wait.active);
    CHECK(!media_send_wait_poll(&wait, 250, true, true, &report));
    CHECK(!media_send_wait_poll(&wait, 350, false, true, &report) && !wait.active);
    CHECK(!media_send_wait_poll(&wait, 351, true, true, &report));
    CHECK(media_send_wait_poll(&wait, 451, true, true, &report) && report);
    media_send_wait_reset(&wait); // synchronous callback completes before return
    CHECK(!wait.active && !wait.reported);
    puts("Stream authorization and bounded media readiness tests: PASS");
    return 0;
}
