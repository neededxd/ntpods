// SPDX-License-Identifier: GPL-3.0-only
#include <stdio.h>
#include "playback_recovery.h"

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); return 1; \
} } while (0)

static int test_recorded_loss(void) {
    playback_recovery_t guard = {0};
    playback_recovery_reset_stream(&guard, 0, 0, 0);
    CHECK(playback_recovery_observe(&guard, 3000, true, 0, 0, 0, 48000) == PLAYBACK_RECOVERY_NONE);
    // 28 Nov 18:34:02/03: neither individual wait was remotely one second.
    CHECK(playback_recovery_observe(&guard, 4000, true, 155, 6624, 5618, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, 5000, true, 217, 22032, 21073, 48000) == PLAYBACK_RECOVERY_LOSS);
    CHECK(!guard.cooldown_active && guard.backoff_step == 0);
    // An unaccepted recovery remains pending even when sends briefly recover.
    CHECK(playback_recovery_observe(&guard, 5004, true, 0, 22032, 21073, 48000) == PLAYBACK_RECOVERY_LOSS);
    playback_recovery_commit(&guard, 5004);
    CHECK(guard.cooldown_ms == 15000 && guard.backoff_step == 1 && guard.cooldown_active);
    playback_recovery_reset_stream(&guard, 5005, 22032, 21073);
    CHECK(playback_recovery_observe(&guard, 20004, true, 0, 22032, 21073, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(!guard.cooldown_active); // old cumulative losses cannot retrigger
    return 0;
}

static int test_short_wait_and_warmup(void) {
    playback_recovery_t guard = {0};
    playback_recovery_reset_stream(&guard, 0, 0, 0);
    CHECK(playback_recovery_observe(&guard, 100, true, 120, 0, 0, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, 200, true, 0, 0, 0, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, 2999, true, 155, 22032, 21073, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, 3000, true, 0, 22032, 21073, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(!guard.window_dropped && !guard.window_clipped);
    CHECK(playback_recovery_observe(&guard, 3500, true, 0, 31632, 30673, 48000) == PLAYBACK_RECOVERY_LOSS);
    playback_recovery_reset_stream(&guard, 4000, 31632, 30673);
    CHECK(playback_recovery_observe(&guard, 4001, true, 999, 31632, 30673, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, 4002, true, 1000, 31632, 30673, 48000) == PLAYBACK_RECOVERY_LONG_WAIT);
    return 0;
}

static int test_recorded_reconnect_loss(void) {
    playback_recovery_t guard = {0};
    // 29 Nov 19:52 capture, with times relative to 19:52:00. The bridge's
    // lifetime loss counter was already 114720 and did not increase here.
    const uint64_t bridge_lost = 114720;
    playback_recovery_reset_stream(&guard, 0, bridge_lost + 6960, 13677);
    CHECK(playback_recovery_observe(&guard, 12770, true, 100, bridge_lost + 15600, 20106, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, 13032, true, 30, bridge_lost + 19632, 23322, 48000) == PLAYBACK_RECOVERY_LOSS);
    playback_recovery_commit(&guard, 13032);
    CHECK(guard.cooldown_ms == 15000 && guard.backoff_step == 1);

    // The replacement stream accepted START at 20.823, then suffered 206 ms
    // and 120 ms waits. Keep the last known counters at those wait events;
    // the following one-second reports provide the measured loss totals.
    playback_recovery_reset_stream(&guard, 20823, bridge_lost + 19632, 23322);
    CHECK(playback_recovery_observe(&guard, 21250, true, 206, bridge_lost + 19632, 23322, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, 21585, true, 120, bridge_lost + 19632, 23322, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, 21824, true, 0, bridge_lost + 30096, 32826, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(guard.pending_reason == PLAYBACK_RECOVERY_NONE); // clipped: 9504 < 9600
    CHECK(playback_recovery_observe(&guard, 22825, true, 0, bridge_lost + 36720, 39114, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(guard.pending_reason == PLAYBACK_RECOVERY_LOSS);
    CHECK(playback_recovery_observe(&guard, 23825, true, 0, bridge_lost + 37248, 39738, 48000) == PLAYBACK_RECOVERY_NONE);
    // Successful sends and expiration of the short evidence window do not
    // erase severe damage to the replacement stream while cooldown runs.
    CHECK(playback_recovery_observe(&guard, 28031, true, 0, bridge_lost + 37248, 39738, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, 28032, true, 0, bridge_lost + 37248, 39738, 48000) == PLAYBACK_RECOVERY_LOSS);
    playback_recovery_commit(&guard, 28032);
    CHECK(guard.cooldown_ms == 30000 && guard.backoff_step == 2);
    playback_recovery_reset_stream(&guard, 28033, bridge_lost + 37248, 39738);
    CHECK(playback_recovery_observe(&guard, 58032, true, 0, bridge_lost + 37248, 39738, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(guard.pending_reason == PLAYBACK_RECOVERY_NONE); // no lifetime replay
    return 0;
}

static int commit_first_recovery(playback_recovery_t *guard) {
    playback_recovery_reset_stream(guard, 0, 0, 0);
    CHECK(playback_recovery_observe(guard, 0, true, 1000, 0, 0, 48000) == PLAYBACK_RECOVERY_LONG_WAIT);
    playback_recovery_commit(guard, 0);
    CHECK(guard->backoff_step == 1 && guard->cooldown_ms == 15000);
    return 0;
}

static int test_reconnect_warmup_exclusions(void) {
    playback_recovery_t guard = {0};
    // Initial startup retains its existing warmup even for a large radio
    // episode: only a committed automatic recovery enables probation.
    playback_recovery_reset_stream(&guard, 0, 114720, 23322);
    CHECK(playback_recovery_observe(&guard, 2999, true, 206, 132336, 39738, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, 3000, true, 0, 132336, 39738, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(guard.pending_reason == PLAYBACK_RECOVERY_NONE && !guard.window_dropped && !guard.window_clipped);

    guard = (playback_recovery_t){0};
    CHECK(commit_first_recovery(&guard) == 0);
    playback_recovery_reset_stream(&guard, 5000, 114720, 23322);
    // Host-only damage remains excluded throughout warmup, even immediately
    // before its end. It must not leak into the regular host-loss detector.
    CHECK(playback_recovery_observe_host(&guard, 7999, true, 99, 132336, 39738, 48000, 234, true) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_host(&guard, 8000, true, 0, 132336, 39738, 48000, 4, false) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_host(&guard, 15000, true, 0, 132336, 39738, 48000, 4, false) == PLAYBACK_RECOVERY_NONE);
    CHECK(guard.pending_reason == PLAYBACK_RECOVERY_NONE);

    playback_recovery_reset_stream(&guard, 16000, 132336, 39738);
    CHECK(playback_recovery_observe(&guard, 16001, true, 100, 132336, 39738, 48000) == PLAYBACK_RECOVERY_NONE);
    // A wait older than two seconds cannot authorize fresh warmup damage.
    CHECK(playback_recovery_observe(&guard, 18002, true, 0, 141936, 49338, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(!guard.recent_wait && guard.pending_reason == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, 19000, true, 0, 141936, 49338, 48000) == PLAYBACK_RECOVERY_NONE);
    return 0;
}

static int test_reconnect_warmup_cancellation(void) {
    for (unsigned disarm = 0; disarm < 2; disarm++) {
        playback_recovery_t guard = {0};
        CHECK(commit_first_recovery(&guard) == 0);
        playback_recovery_reset_stream(&guard, 5000, 0, 0);
        CHECK(playback_recovery_observe(&guard, 5100, true, 120, 9600, 9600, 48000) == PLAYBACK_RECOVERY_NONE);
        CHECK(guard.pending_reason == PLAYBACK_RECOVERY_LOSS);
        if (disarm) {
            // Stop / peer SUSPEND / no current USB playback wins over pending.
            CHECK(playback_recovery_observe(&guard, 5200, false, 120, 9600, 9600, 48000) == PLAYBACK_RECOVERY_NONE);
        } else {
            // An explicit START/gain boundary cancels stale stream evidence.
            playback_recovery_reset_stream(&guard, 5200, 9600, 9600);
        }
        CHECK(guard.pending_reason == PLAYBACK_RECOVERY_NONE && guard.backoff_step == 1);
        CHECK(playback_recovery_observe(&guard, 15000, true, 0, 9600, 9600, 48000) == PLAYBACK_RECOVERY_NONE);
        CHECK(playback_recovery_observe(&guard, 18000, true, 0, 9600, 9600, 48000) == PLAYBACK_RECOVERY_NONE);
    }
    return 0;
}

static int test_reconnect_delayed_start_and_backoff(void) {
    playback_recovery_t guard = {0};
    CHECK(commit_first_recovery(&guard) == 0);
    // A slow reconnect can finish after the first cooldown. Probation belongs
    // to recent recovery history, not solely to an active cooldown timer.
    playback_recovery_reset_stream(&guard, 16000, 0, 0);
    CHECK(playback_recovery_observe(&guard, 16001, true, 120, 9600, 9600, 48000) == PLAYBACK_RECOVERY_LOSS);
    playback_recovery_commit(&guard, 16001);
    CHECK(guard.cooldown_ms == 30000 && guard.backoff_step == 2);
    playback_recovery_reset_stream(&guard, 16002, 9600, 9600);
    CHECK(playback_recovery_observe(&guard, 16003, true, 120, 19200, 19200, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(guard.pending_reason == PLAYBACK_RECOVERY_LOSS);
    CHECK(playback_recovery_observe(&guard, 46000, true, 0, 19200, 19200, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, 46001, true, 0, 19200, 19200, 48000) == PLAYBACK_RECOVERY_LOSS);
    playback_recovery_commit(&guard, 46001);
    CHECK(guard.cooldown_ms == 60000 && guard.backoff_step == 2);
    playback_recovery_reset_stream(&guard, 46002, 19200, 19200);
    CHECK(playback_recovery_observe(&guard, 46003, true, 120, 28800, 28800, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, 106000, true, 0, 28800, 28800, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, 106001, true, 0, 28800, 28800, 48000) == PLAYBACK_RECOVERY_LOSS);
    playback_recovery_commit(&guard, 106001);
    CHECK(guard.cooldown_ms == 60000 && guard.backoff_step == 2); // capped

    playback_recovery_reset_stream(&guard, 106002, 28800, 28800);
    CHECK(playback_recovery_observe(&guard, 226001, true, 0, 28800, 28800, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(guard.backoff_step == 2);
    CHECK(playback_recovery_observe(&guard, 226002, true, 0, 28800, 28800, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(guard.backoff_step == 0);
    playback_recovery_reset_stream(&guard, 226003, 28800, 28800);
    CHECK(playback_recovery_observe(&guard, 226004, true, 120, 38400, 38400, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(guard.pending_reason == PLAYBACK_RECOVERY_NONE); // ordinary warmup again
    return 0;
}

static int test_window_and_both_counters(void) {
    playback_recovery_t guard = {0};
    playback_recovery_reset_stream(&guard, 0, 0, 0);
    CHECK(playback_recovery_observe(&guard, 3000, true, 100, 9600, 9599, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, 5000, true, 0, 9600, 9600, 48000) == PLAYBACK_RECOVERY_LOSS);
    // The 2 s window is inclusive, but expires at 2001 ms, with no fixed bins.
    playback_recovery_reset_stream(&guard, 6000, 0, 0);
    CHECK(playback_recovery_observe(&guard, 9000, true, 100, 9600, 9599, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, 11001, true, 0, 9600, 9600, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(guard.window_dropped == 0 && guard.window_clipped == 1 && !guard.recent_wait);
    CHECK(playback_recovery_observe(&guard, 11002, true, 0, 19200, 19200, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, 11003, true, 100, 19200, 19200, 48000) == PLAYBACK_RECOVERY_LOSS);
    return 0;
}

static int test_cooldown_and_cancel(void) {
    playback_recovery_t guard = {0};
    playback_recovery_reset_stream(&guard, 0, 0, 0);
    CHECK(playback_recovery_observe(&guard, 1, true, 1000, 0, 0, 48000) == PLAYBACK_RECOVERY_LONG_WAIT);
    playback_recovery_commit(&guard, 1);
    playback_recovery_reset_stream(&guard, 2, 0, 0);
    CHECK(playback_recovery_observe(&guard, 4000, true, 120, 9600, 9600, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(guard.pending_reason == PLAYBACK_RECOVERY_LOSS);
    // Pending survives a short burst and its evidence aging out in cooldown.
    CHECK(playback_recovery_observe(&guard, 15000, true, 0, 9600, 9600, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, 15001, true, 0, 9600, 9600, 48000) == PLAYBACK_RECOVERY_LOSS);
    playback_recovery_commit(&guard, 15001);
    CHECK(guard.cooldown_ms == 30000 && guard.backoff_step == 2);
    playback_recovery_reset_stream(&guard, 15002, 9600, 9600);
    CHECK(playback_recovery_observe(&guard, 19000, true, 1000, 9600, 9600, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, 45001, true, 0, 9600, 9600, 48000) == PLAYBACK_RECOVERY_LONG_WAIT);
    playback_recovery_commit(&guard, 45001);
    CHECK(guard.cooldown_ms == 60000);
    playback_recovery_reset_stream(&guard, 45002, 9600, 9600);
    CHECK(playback_recovery_observe(&guard, 49000, true, 1000, 9600, 9600, 48000) == PLAYBACK_RECOVERY_NONE);
    // Peer SUSPEND / USB stop cancels pending, even before cooldown expires.
    CHECK(playback_recovery_observe(&guard, 50000, false, 1000, 9600, 9600, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(guard.pending_reason == PLAYBACK_RECOVERY_NONE && guard.backoff_step == 2);
    CHECK(playback_recovery_observe(&guard, 105001, true, 0, 9600, 9600, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, 105002, true, 1000, 9600, 9600, 48000) == PLAYBACK_RECOVERY_LONG_WAIT);
    playback_recovery_commit(&guard, 105002);
    CHECK(guard.cooldown_ms == 60000); // capped escalation
    playback_recovery_reset_stream(&guard, 105003, 9600, 9600);
    CHECK(playback_recovery_observe(&guard, 225002, true, 0, 9600, 9600, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(guard.backoff_step == 2);
    CHECK(playback_recovery_observe(&guard, 225003, true, 0, 9600, 9600, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(guard.backoff_step == 0);
    CHECK(playback_recovery_observe(&guard, 225004, true, 1000, 9600, 9600, 48000) == PLAYBACK_RECOVERY_LONG_WAIT);
    playback_recovery_commit(&guard, 225004);
    CHECK(guard.cooldown_ms == 15000);
    return 0;
}

static int test_resets_rates_and_wrap(void) {
    playback_recovery_t guard = {0};
    const uint32_t epoch = UINT32_MAX - 2000u;
    playback_recovery_reset_stream(&guard, epoch, 10000, 10000);
    CHECK(playback_recovery_observe(&guard, epoch + 3000u, true, 120, 18820, 18819, 44100) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, epoch + 3001u, true, 0, 18820, 18820, 44100) == PLAYBACK_RECOVERY_LOSS);
    playback_recovery_commit(&guard, epoch + 3001u);
    CHECK(guard.cooldown_ms == 15000);
    // Counter reset invalidates pending and begins warmup, but keeps cooldown.
    CHECK(playback_recovery_observe(&guard, epoch + 3002u, true, 0, 0, 0, 44100) == PLAYBACK_RECOVERY_NONE);
    CHECK(guard.stream_started_at == epoch + 3002u && guard.cooldown_active);
    CHECK(playback_recovery_observe(&guard, epoch + 6002u, true, 120, 8820, 8820, 44100) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, epoch + 18001u, true, 0, 8820, 8820, 44100) == PLAYBACK_RECOVERY_LOSS);
    playback_recovery_reset_stream(&guard, epoch + 18002u, 8820, 8820);
    CHECK(playback_recovery_observe(&guard, epoch + 21002u, true, 120, 8820, 8820, 0) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, epoch + 21003u, true, 120, UINT64_MAX, UINT64_MAX, 0) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, epoch + 21004u, true, 1000, UINT64_MAX, UINT64_MAX, 0) == PLAYBACK_RECOVERY_LONG_WAIT);
    // Normal sample-rate changes are fresh loss-detector domains.
    playback_recovery_reset_stream(&guard, 0, 0, 0);
    CHECK(playback_recovery_observe(&guard, 3000, true, 120, 8000, 8000, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, 3001, true, 120, 16000, 16000, 8000) == PLAYBACK_RECOVERY_NONE);
    CHECK(!guard.window_dropped && !guard.window_clipped && guard.stream_started_at == 3001);
    return 0;
}

static int test_dense_history(void) {
    playback_recovery_t guard = {0};
    playback_recovery_reset_stream(&guard, 0, 0, 0);
    uint64_t dropped = 0, clipped = 0;
    // One damage sample each ms, even with multiple polls in the same ms.
    // No qualifying wait means it must never falsely trigger recovery.
    for (uint32_t now = 3000; now < 13000; now++) {
        for (unsigned poll = 0; poll < 4; poll++) {
            dropped++; clipped++;
            CHECK(playback_recovery_observe(&guard, now, true, 0, dropped, clipped, 48000) == PLAYBACK_RECOVERY_NONE);
        }
        CHECK(guard.damage_count <= PLAYBACK_RECOVERY_HISTORY);
    }
    CHECK(guard.damage_count == PLAYBACK_RECOVERY_HISTORY);
    CHECK(guard.window_dropped == 8004 && guard.window_clipped == 8004);
    CHECK(playback_recovery_observe(&guard, 13000, true, 100, dropped + 1600, clipped + 1600, 48000) == PLAYBACK_RECOVERY_LOSS);
    return 0;
}

static int test_rate_thresholds_and_huge_deltas(void) {
    const uint32_t rates[] = {8000, 11025, 16000, 44100, 48000, 96000, 192000, UINT32_MAX};
    for (unsigned i = 0; i < sizeof(rates) / sizeof(rates[0]); i++) {
        playback_recovery_t guard = {0};
        uint64_t threshold = ((uint64_t)rates[i] + 4u) / 5u;
        playback_recovery_reset_stream(&guard, 0, 0, 0);
        CHECK(playback_recovery_observe(&guard, 3000, true, 100, threshold, threshold - 1, rates[i]) == PLAYBACK_RECOVERY_NONE);
        CHECK(playback_recovery_observe(&guard, 3001, true, 0, threshold, threshold, rates[i]) == PLAYBACK_RECOVERY_LOSS);
    }
    playback_recovery_t guard = {0};
    playback_recovery_reset_stream(&guard, 0, 0, 0);
    CHECK(playback_recovery_observe(&guard, 3000, true, 100, UINT64_MAX - 1, UINT64_MAX - 1, 48000) == PLAYBACK_RECOVERY_LOSS);
    CHECK(playback_recovery_observe(&guard, 3000, true, 0, UINT64_MAX, UINT64_MAX, 48000) == PLAYBACK_RECOVERY_LOSS);
    CHECK(guard.damage_count == 1 && guard.window_dropped == 14400 && guard.window_clipped == 14400);
    // A counter restarting while a request is pending is a new loss domain.
    CHECK(playback_recovery_observe(&guard, 3001, true, 0, 0, 0, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(!guard.damage_count && guard.pending_reason == PLAYBACK_RECOVERY_NONE);
    return 0;
}

static int test_cooldown_wrap_and_healthy_interruptions(void) {
    playback_recovery_t guard = {0};
    const uint32_t epoch = UINT32_MAX - 1000u;
    playback_recovery_reset_stream(&guard, epoch, 0, 0);
    CHECK(playback_recovery_observe(&guard, epoch, true, 1000, 0, 0, 48000) == PLAYBACK_RECOVERY_LONG_WAIT);
    playback_recovery_commit(&guard, epoch);
    playback_recovery_reset_stream(&guard, epoch + 1u, 0, 0);
    CHECK(playback_recovery_observe(&guard, epoch + 4000u, true, 1000, 0, 0, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, epoch + 14999u, true, 0, 0, 0, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, epoch + 15000u, true, 0, 0, 0, 48000) == PLAYBACK_RECOVERY_LONG_WAIT);
    playback_recovery_commit(&guard, epoch + 15000u);
    CHECK(guard.cooldown_ms == 30000 && guard.backoff_step == 2);
    playback_recovery_reset_stream(&guard, epoch + 15001u, 0, 0);
    // Even small damage and a 100 ms wait restart the 120 s healthy interval.
    CHECK(playback_recovery_observe(&guard, epoch + 100000u, true, 0, 1, 0, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, epoch + 200000u, true, 100, 1, 0, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, epoch + 319999u, true, 99, 1, 0, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(guard.backoff_step == 2);
    CHECK(playback_recovery_observe(&guard, epoch + 320000u, true, 0, 1, 0, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(guard.backoff_step == 0);
    // An unarmed interval is not evidence of healthy media delivery.
    guard.backoff_step = 2;
    CHECK(playback_recovery_observe(&guard, epoch + 330000u, false, 0, 1, 0, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe(&guard, epoch + 500000u, true, 0, 1, 0, 48000) == PLAYBACK_RECOVERY_NONE);
    CHECK(guard.backoff_step == 2 && guard.stream_started_at == epoch + 500000u);
    // The unarmed period did not earn 120 s of healthy media, so another
    // transport-backed failure is still actionable during the new warmup.
    CHECK(playback_recovery_observe(&guard, epoch + 500001u, true, 120, 9601, 9600, 48000) == PLAYBACK_RECOVERY_LOSS);
    return 0;
}

static int test_recorded_host_loss(void) {
    playback_recovery_t guard = {0};
    playback_recovery_reset_stream(&guard, 0, 0, 0);
    CHECK(playback_recovery_observe_host(&guard, 3000, true, 0, 0, 0, 48000, 4, false) == PLAYBACK_RECOVERY_NONE);
    // Captured failure: 234 ms host gap, 5760 genuinely lost PCM frames (120
    // ms) and 13844 clipped frames (288 ms). No 100 ms Bluetooth credit wait.
    CHECK(playback_recovery_observe_host(&guard, 4000, true, 92, 5760, 13844, 48000, 234, false) == PLAYBACK_RECOVERY_HOST_LOSS);
    CHECK(!guard.recent_wait && guard.recent_host && !guard.cooldown_active);
    CHECK(playback_recovery_observe_host(&guard, 4004, true, 0, 5760, 13844, 48000, 4, false) == PLAYBACK_RECOVERY_HOST_LOSS);
    playback_recovery_commit(&guard, 4004);
    CHECK(guard.cooldown_ms == 15000 && guard.backoff_step == 1 && !guard.recent_host);
    playback_recovery_reset_stream(&guard, 4005, 5760, 13844);
    // Old lifetime counters and an old scheduler high-water mark are not new
    // evidence; only the current observation's gap is supplied on each poll.
    CHECK(playback_recovery_observe_host(&guard, 19004, true, 0, 5760, 13844, 48000, 4, false) == PLAYBACK_RECOVERY_NONE);
    CHECK(!guard.recent_host && !guard.cooldown_active);

    playback_recovery_reset_stream(&guard, 20000, 0, 0);
    CHECK(playback_recovery_observe_host(&guard, 23000, true, 0, 5760, 13844, 48000, 4, true) == PLAYBACK_RECOVERY_HOST_LOSS);
    // Measured bridge PCM loss is sufficient evidence even with no host gap.
    CHECK(guard.recent_host && !guard.recent_wait);
    return 0;
}

static int test_host_benign_gaps_and_thresholds(void) {
    playback_recovery_t guard = {0};
    playback_recovery_reset_stream(&guard, 0, 0, 0);
    CHECK(playback_recovery_observe_host(&guard, 3000, true, 0, 0, 0, 48000, 234, false) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_host(&guard, 3001, true, 0, 0, 0, 48000, 4, true) == PLAYBACK_RECOVERY_NONE);
    // A stall or bridge notification alone cannot recover without both loss
    // counters. Small underrun/clip episodes must remain harmless too.
    CHECK(playback_recovery_observe_host(&guard, 3002, true, 0, 0, 9600, 48000, 4, false) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_host(&guard, 3003, true, 0, 96, 9600, 48000, 4, false) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_host(&guard, 3004, true, 0, 4799, 9600, 48000, 4, false) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_host(&guard, 3005, true, 0, 4800, 9600, 48000, 4, false) == PLAYBACK_RECOVERY_HOST_LOSS);

    playback_recovery_reset_stream(&guard, 4000, 0, 0);
    CHECK(playback_recovery_observe_host(&guard, 7000, true, 0, 4800, 9599, 48000, 200, false) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_host(&guard, 7001, true, 0, 4800, 9600, 48000, 4, false) == PLAYBACK_RECOVERY_HOST_LOSS);

    playback_recovery_reset_stream(&guard, 8000, 0, 0);
    CHECK(playback_recovery_observe_host(&guard, 11000, true, 99, 9600, 9600, 48000, 199, false) == PLAYBACK_RECOVERY_NONE);
    CHECK(!guard.recent_wait && !guard.recent_host);
    // Existing Bluetooth evidence still identifies the original recovery
    // reason if both policies could fire in the same observation.
    CHECK(playback_recovery_observe_host(&guard, 11001, true, 100, 9600, 9600, 48000, 200, false) == PLAYBACK_RECOVERY_LOSS);
    return 0;
}

static int test_host_window_warmup_and_reset(void) {
    playback_recovery_t guard = {0};
    playback_recovery_reset_stream(&guard, 0, 0, 0);
    CHECK(playback_recovery_observe_host(&guard, 2999, true, 0, 5760, 13844, 48000, 234, true) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_host(&guard, 3000, true, 0, 5760, 13844, 48000, 4, false) == PLAYBACK_RECOVERY_NONE);
    CHECK(!guard.window_dropped && !guard.window_clipped);
    // The qualifying host interruption expires at 2001 ms even if later PCM
    // damage is large; a lifetime timer-gap maximum must not be reused.
    CHECK(playback_recovery_observe_host(&guard, 5000, true, 0, 11520, 27688, 48000, 4, false) == PLAYBACK_RECOVERY_NONE);
    CHECK(!guard.recent_host);
    CHECK(playback_recovery_observe_host(&guard, 5001, true, 0, 11520, 27688, 48000, 4, true) == PLAYBACK_RECOVERY_HOST_LOSS);

    playback_recovery_reset_stream(&guard, 6000, 0, 0);
    CHECK(!guard.recent_host && guard.pending_reason == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_host(&guard, 9000, true, 0, 0, 0, 48000, 234, false) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_host(&guard, 11000, true, 0, 4800, 9600, 48000, 4, false) == PLAYBACK_RECOVERY_HOST_LOSS);

    // Counter rollover/reset clears both the latched reason and its host
    // qualifier. Fresh loss after the new warmup needs fresh host evidence.
    CHECK(playback_recovery_observe_host(&guard, 11001, true, 0, 0, 0, 48000, 4, false) == PLAYBACK_RECOVERY_NONE);
    CHECK(!guard.recent_host && guard.pending_reason == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_host(&guard, 14001, true, 0, 4800, 9600, 48000, 4, false) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_host(&guard, 14002, false, 0, 4800, 9600, 48000, 234, true) == PLAYBACK_RECOVERY_NONE);
    CHECK(!guard.recent_host);
    return 0;
}

static int test_host_rates_wrap_and_cooldown(void) {
    const uint32_t rates[] = {1, 8000, 11025, 44100, 48000, 96000, UINT32_MAX};
    for (unsigned i = 0; i < sizeof(rates) / sizeof(rates[0]); i++) {
        playback_recovery_t guard = {0};
        uint64_t drop_threshold = ((uint64_t)rates[i] + 9u) / 10u;
        uint64_t clip_threshold = ((uint64_t)rates[i] + 4u) / 5u;
        playback_recovery_reset_stream(&guard, 0, 0, 0);
        CHECK(playback_recovery_observe_host(&guard, 3000, true, 0, drop_threshold - 1, clip_threshold, rates[i], 200, false) == PLAYBACK_RECOVERY_NONE);
        CHECK(playback_recovery_observe_host(&guard, 3001, true, 0, drop_threshold, clip_threshold, rates[i], 4, false) == PLAYBACK_RECOVERY_HOST_LOSS);
    }
    playback_recovery_t guard = {0};
    const uint32_t epoch = UINT32_MAX - 1000u;
    playback_recovery_reset_stream(&guard, epoch, 0, 0);
    CHECK(playback_recovery_observe_host(&guard, epoch + 3000u, true, 0, UINT64_MAX, UINT64_MAX, 48000, 234, false) == PLAYBACK_RECOVERY_HOST_LOSS);
    CHECK(guard.window_dropped == 14400 && guard.window_clipped == 14400);
    playback_recovery_commit(&guard, epoch + 3000u);
    playback_recovery_reset_stream(&guard, epoch + 3001u, 0, 0);
    CHECK(playback_recovery_observe_host(&guard, epoch + 6001u, true, 0, 5760, 13844, 48000, 4, true) == PLAYBACK_RECOVERY_NONE);
    CHECK(guard.pending_reason == PLAYBACK_RECOVERY_HOST_LOSS);
    CHECK(playback_recovery_observe_host(&guard, epoch + 17999u, true, 0, 5760, 13844, 48000, 4, false) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_host(&guard, epoch + 18000u, true, 0, 5760, 13844, 48000, 4, false) == PLAYBACK_RECOVERY_HOST_LOSS);
    playback_recovery_commit(&guard, epoch + 18000u);
    CHECK(guard.cooldown_ms == 30000 && guard.backoff_step == 2);
    playback_recovery_reset_stream(&guard, epoch + 18001u, 5760, 13844);
    // A recent host stall interrupts the existing continuous-health interval,
    // but with no measured audio loss it does not request another recovery.
    CHECK(playback_recovery_observe_host(&guard, epoch + 100000u, true, 0, 5760, 13844, 48000, 234, false) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_host(&guard, epoch + 219999u, true, 0, 5760, 13844, 48000, 4, false) == PLAYBACK_RECOVERY_NONE);
    CHECK(guard.backoff_step == 2);
    CHECK(playback_recovery_observe_host(&guard, epoch + 220000u, true, 0, 5760, 13844, 48000, 4, false) == PLAYBACK_RECOVERY_NONE);
    CHECK(guard.backoff_step == 0);
    return 0;
}

static int test_recorded_queue_collapse(void) {
    playback_recovery_t guard = {0};
    const uint64_t baseline_drop = 259584 + 6528; // bridge + local lifetime losses
    const uint64_t baseline_clip = 13395;
    playback_recovery_reset_stream(&guard, 0, baseline_drop, baseline_clip);
    CHECK(playback_recovery_observe_output(&guard, 3000, true, 0, baseline_drop, baseline_clip, 48000, 2, false, false) == PLAYBACK_RECOVERY_NONE);
    // 30 Nov 18:14:52/53: queue fills across repeated short waits, without a
    // new long wait, host scheduling interruption or bridge PCM eviction.
    CHECK(playback_recovery_observe_output(&guard, 4001, true, 0, baseline_drop + 1680, baseline_clip, 48000, 2, false, false) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_output(&guard, 5001, true, 0, baseline_drop + 21120, baseline_clip + 19105, 48000, 2, false, false) == PLAYBACK_RECOVERY_NONE);
    CHECK(!guard.recent_wait && !guard.recent_host && guard.pending_reason == PLAYBACK_RECOVERY_NONE);
    // At 18:14:53.591 the queue runs empty after the damage. Last reported
    // counters already suffice; the following report contains additional loss.
    CHECK(playback_recovery_observe_output(&guard, 5207, true, 0, baseline_drop + 21120, baseline_clip + 19105, 48000, 2, false, true) == PLAYBACK_RECOVERY_QUEUE_COLLAPSE);
    CHECK(playback_recovery_observe_output(&guard, 6003, true, 0, baseline_drop + 24048, baseline_clip + 21601, 48000, 2, false, false) == PLAYBACK_RECOVERY_QUEUE_COLLAPSE);
    CHECK(!guard.cooldown_active); // caller has not accepted a recovery yet
    playback_recovery_commit(&guard, 6003);
    CHECK(guard.cooldown_ms == 15000 && guard.backoff_step == 1);
    return 0;
}

static int test_queue_collapse_requires_fresh_underrun_and_both_losses(void) {
    playback_recovery_t guard = {0};
    playback_recovery_reset_stream(&guard, 0, 0, 0);
    // Ordinary underflow and an old underflow do not authorize later damage.
    CHECK(playback_recovery_observe_output(&guard, 5000, true, 0, 0, 0, 48000, 4, false, true) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_output(&guard, 5001, true, 0, 14400, 14400, 48000, 4, false, false) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_output(&guard, 5002, true, 0, 14400, 14400, 48000, 4, false, false) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_output(&guard, 5003, true, 0, 14400, 14400, 48000, 4, false, true) == PLAYBACK_RECOVERY_QUEUE_COLLAPSE);
    // Each counter independently needs 300 ms. Neither is a substitute for
    // the other, and a one-frame shortfall must remain below the threshold.
    for (unsigned missing_drop = 0; missing_drop < 2; missing_drop++) {
        playback_recovery_reset_stream(&guard, 4000, 0, 0);
        uint64_t dropped = missing_drop ? 14399u : 14400u;
        uint64_t clipped = missing_drop ? 14400u : 14399u;
        CHECK(playback_recovery_observe_output(&guard, 9000, true, 0, dropped, clipped, 48000, 4, false, true) == PLAYBACK_RECOVERY_NONE);
        CHECK(playback_recovery_observe_output(&guard, 9001, true, 0, 14400, 14400, 48000, 4, false, false) == PLAYBACK_RECOVERY_NONE);
        CHECK(playback_recovery_observe_output(&guard, 9002, true, 0, 14400, 14400, 48000, 4, false, true) == PLAYBACK_RECOVERY_QUEUE_COLLAPSE);
    }
    return 0;
}

static int test_queue_collapse_window_and_cancellation(void) {
    for (unsigned expires = 0; expires < 2; expires++) {
        playback_recovery_t guard = {0};
        playback_recovery_reset_stream(&guard, 0, 0, 0);
        CHECK(playback_recovery_observe_output(&guard, 5000, true, 0, 14400, 14400, 48000, 4, false, false) == PLAYBACK_RECOVERY_NONE);
        // Loss qualifies in a 2 s window; the following empty queue can take
        // up to another 3 s from the last contributing damage observation.
        CHECK(playback_recovery_observe_output(&guard, 8000 + expires, true, 0, 14400, 14400, 48000, 4, false, true) ==
            (expires ? PLAYBACK_RECOVERY_NONE : PLAYBACK_RECOVERY_QUEUE_COLLAPSE));
    }
    for (unsigned disarm = 0; disarm < 2; disarm++) {
        playback_recovery_t guard = {0};
        CHECK(commit_first_recovery(&guard) == 0);
        playback_recovery_reset_stream(&guard, 5000, 0, 0);
        CHECK(playback_recovery_observe_output(&guard, 10000, true, 0, 14400, 14400, 48000, 4, false, true) == PLAYBACK_RECOVERY_NONE);
        CHECK(guard.pending_reason == PLAYBACK_RECOVERY_QUEUE_COLLAPSE); // cooldown
        if (disarm)
            CHECK(playback_recovery_observe_output(&guard, 10001, false, 0, 14400, 14400, 48000, 4, false, true) == PLAYBACK_RECOVERY_NONE);
        else
            playback_recovery_reset_stream(&guard, 10001, 14400, 14400);
        CHECK(guard.pending_reason == PLAYBACK_RECOVERY_NONE);
        CHECK(playback_recovery_observe_output(&guard, 15000, true, 0, 14400, 14400, 48000, 4, false, true) == PLAYBACK_RECOVERY_NONE);
    }
    return 0;
}

static int test_queue_collapse_warmup_and_probation(void) {
    playback_recovery_t guard = {0};
    playback_recovery_reset_stream(&guard, 0, 0, 0);
    CHECK(playback_recovery_observe_output(&guard, 2999, true, 0, 14400, 14400, 48000, 4, false, true) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_output(&guard, 3000, true, 0, 14400, 14400, 48000, 4, false, true) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_output(&guard, 3001, true, 0, 28800, 28800, 48000, 4, false, true) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_output(&guard, 4999, true, 0, 28800, 28800, 48000, 4, false, true) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_output(&guard, 5000, true, 0, 28800, 28800, 48000, 4, false, true) == PLAYBACK_RECOVERY_QUEUE_COLLAPSE);

    guard = (playback_recovery_t){0};
    CHECK(commit_first_recovery(&guard) == 0);
    playback_recovery_reset_stream(&guard, 5000, 0, 0);
    CHECK(playback_recovery_observe_output(&guard, 6000, true, 100, 0, 0, 48000, 4, false, false) == PLAYBACK_RECOVERY_NONE);
    // Transport probation retains 150 ms during warmup, below its own 200 ms
    // threshold. The wait expires before the next loss, but that ring entry
    // remains recent. It must not count toward warmed-up collapse evidence.
    CHECK(playback_recovery_observe_output(&guard, 7999, true, 0, 7200, 7200, 48000, 4, false, true) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_output(&guard, 8001, true, 0, 14400, 14400, 48000, 4, false, true) == PLAYBACK_RECOVERY_NONE);
    CHECK(!guard.recent_wait && guard.pending_reason == PLAYBACK_RECOVERY_NONE);
    // Another fresh 150 ms completes 300 ms entirely after warmup. Collapse
    // still waits for a complete 2 s window beyond the startup grace period.
    CHECK(playback_recovery_observe_output(&guard, 8002, true, 0, 21600, 21600, 48000, 4, false, true) == PLAYBACK_RECOVERY_NONE);
    CHECK(guard.pending_reason == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_output(&guard, 9999, true, 0, 21600, 21600, 48000, 4, false, true) == PLAYBACK_RECOVERY_NONE);
    CHECK(guard.pending_reason == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_output(&guard, 10000, true, 0, 21600, 21600, 48000, 4, false, true) == PLAYBACK_RECOVERY_NONE);
    CHECK(guard.pending_reason == PLAYBACK_RECOVERY_QUEUE_COLLAPSE);
    // The latched reason survives successful sends until cooldown expires.
    CHECK(playback_recovery_observe_output(&guard, 14999, true, 0, 21600, 21600, 48000, 4, false, false) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_output(&guard, 15000, true, 0, 21600, 21600, 48000, 4, false, false) == PLAYBACK_RECOVERY_QUEUE_COLLAPSE);
    playback_recovery_commit(&guard, 15000);
    CHECK(guard.cooldown_ms == 30000);
    return 0;
}

static int test_queue_collapse_rates_and_wrap(void) {
    const uint32_t rates[] = {1, 8000, 11025, 44100, 48000, 96000, UINT32_MAX};
    for (unsigned i = 0; i < sizeof(rates) / sizeof(rates[0]); i++) {
        playback_recovery_t guard = {0};
        const uint32_t epoch = UINT32_MAX - 2000u;
        uint64_t threshold = ((uint64_t)rates[i] * 3u + 9u) / 10u;
        playback_recovery_reset_stream(&guard, epoch, 0, 0);
        CHECK(playback_recovery_observe_output(&guard, epoch + 5000u, true, 0, threshold, threshold - 1, rates[i], 4, false, true) == PLAYBACK_RECOVERY_NONE);
        CHECK(playback_recovery_observe_output(&guard, epoch + 5001u, true, 0, threshold, threshold, rates[i], 4, false, true) == PLAYBACK_RECOVERY_QUEUE_COLLAPSE);
    }
    return 0;
}

static int test_december2_delayed_underrun_bucket_timings(void) {
    // At 11:59:17.884 the lifetime loss counters were unchanged. The next
    // report contained +16224 dropped / +15427 clipped stereo frames, then
    // the actual underrun was logged at 11:59:20.574. One-second reports do
    // not locate that loss precisely: cover every ms in the full 1 s bucket.
    // Test both a normal epoch and one where the episode crosses timer wrap.
    for (unsigned wrap = 0; wrap < 2; wrap++) {
        uint32_t epoch = wrap ? UINT32_MAX - 9000u : 0u;
        for (uint32_t gap = 1690; gap <= 2690; gap++) {
            playback_recovery_t guard = {0};
            const uint64_t bridge_baseline = 185280;
            uint32_t loss_at = epoch + 10000u - gap;
            playback_recovery_reset_stream(&guard, epoch, bridge_baseline, 0);
            CHECK(playback_recovery_observe_output(&guard, loss_at, true, 0,
                bridge_baseline + 16224, 15427, 48000, 4, false, false) == PLAYBACK_RECOVERY_NONE);
            CHECK(guard.collapse_armed && guard.pending_reason == PLAYBACK_RECOVERY_NONE);
            // Normal ~4 ms polling and successful sends cannot erase the
            // episode when its 2 s loss history expires during queue drain.
            for (uint32_t elapsed = 4; elapsed < gap; elapsed += 4)
                CHECK(playback_recovery_observe_output(&guard, loss_at + elapsed, true, 0,
                    bridge_baseline + 16224, 15427, 48000, 4, false, false) == PLAYBACK_RECOVERY_NONE);
            CHECK(playback_recovery_observe_output(&guard, epoch + 10000u, true, 0,
                bridge_baseline + 16224, 15427, 48000, 4, false, true) == PLAYBACK_RECOVERY_QUEUE_COLLAPSE);
        }
    }
    return 0;
}

static int test_collapse_episode_qualification_and_refresh(void) {
    playback_recovery_t guard = {0};
    playback_recovery_reset_stream(&guard, 0, 0, 0);
    // Two individually subthreshold bursts more than 2 s apart cannot be
    // combined merely because the later drain grace period would cover them.
    CHECK(playback_recovery_observe_output(&guard, 6000, true, 0, 9000, 9000, 48000, 4, false, false) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_output(&guard, 8001, true, 0, 18000, 18000, 48000, 4, false, false) == PLAYBACK_RECOVERY_NONE);
    CHECK(!guard.collapse_armed);
    CHECK(playback_recovery_observe_output(&guard, 8002, true, 0, 18000, 18000, 48000, 4, false, true) == PLAYBACK_RECOVERY_NONE);

    playback_recovery_reset_stream(&guard, 10000, 0, 0);
    CHECK(playback_recovery_observe_output(&guard, 16000, true, 0, 14400, 14400, 48000, 4, false, false) == PLAYBACK_RECOVERY_NONE);
    // Refresh only for new damage that contributes to an already qualifying
    // current overlap. A changed dropped counter is sufficient; clipped may
    // stay flat while its original evidence is still in the 2 s window.
    CHECK(playback_recovery_observe_output(&guard, 17000, true, 0, 14401, 14400, 48000, 4, false, false) == PLAYBACK_RECOVERY_NONE);
    CHECK(guard.collapse_loss_at == 17000);
    CHECK(playback_recovery_observe_output(&guard, 20000, true, 0, 14401, 14400, 48000, 4, false, true) == PLAYBACK_RECOVERY_QUEUE_COLLAPSE);

    playback_recovery_reset_stream(&guard, 21000, 0, 0);
    CHECK(playback_recovery_observe_output(&guard, 27000, true, 0, 14400, 14400, 48000, 4, false, false) == PLAYBACK_RECOVERY_NONE);
    for (uint32_t now = 27004; now <= 29000; now += 4) {
        CHECK(playback_recovery_observe_output(&guard, now, true, 0, 14400, 14400, 48000, 4, false, false) == PLAYBACK_RECOVERY_NONE);
        CHECK(guard.collapse_loss_at == 27000);
    }
    // A later tiny unrelated loss, after the qualifying overlap expired,
    // must not renew the old severe episode either.
    CHECK(playback_recovery_observe_output(&guard, 29001, true, 0, 14401, 14400, 48000, 4, false, false) == PLAYBACK_RECOVERY_NONE);
    CHECK(guard.collapse_loss_at == 27000);
    CHECK(playback_recovery_observe_output(&guard, 30001, true, 0, 14401, 14400, 48000, 4, false, true) == PLAYBACK_RECOVERY_NONE);
    CHECK(!guard.collapse_armed);
    return 0;
}

static int test_collapse_episode_boundary_and_commit(void) {
    for (unsigned boundary = 0; boundary < 3; boundary++) {
        playback_recovery_t guard = {0};
        playback_recovery_reset_stream(&guard, 0, 0, 0);
        CHECK(playback_recovery_observe_output(&guard, 6000, true, 0, 14400, 14400, 48000, 4, false, false) == PLAYBACK_RECOVERY_NONE);
        CHECK(guard.collapse_armed && guard.pending_reason == PLAYBACK_RECOVERY_NONE);
        if (boundary == 0)
            playback_recovery_reset_stream(&guard, 6001, 14400, 14400);
        else if (boundary == 1)
            CHECK(playback_recovery_observe_output(&guard, 6001, false, 0, 14400, 14400, 48000, 4, false, false) == PLAYBACK_RECOVERY_NONE);
        else
            CHECK(playback_recovery_observe_output(&guard, 6001, true, 0, 0, 0, 48000, 4, false, false) == PLAYBACK_RECOVERY_NONE);
        CHECK(!guard.collapse_armed && guard.pending_reason == PLAYBACK_RECOVERY_NONE);
        uint64_t frames = boundary == 2 ? 0u : 14400u;
        CHECK(playback_recovery_observe_output(&guard, 6002, true, 0, frames, frames, 48000, 4, false, true) == PLAYBACK_RECOVERY_NONE);
    }
    playback_recovery_t guard = {0};
    playback_recovery_reset_stream(&guard, 0, 0, 0);
    CHECK(playback_recovery_observe_output(&guard, 6000, true, 0, 14400, 14400, 48000, 4, false, false) == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_output(&guard, 8690, true, 0, 14400, 14400, 48000, 4, false, true) == PLAYBACK_RECOVERY_QUEUE_COLLAPSE);
    playback_recovery_commit(&guard, 8690);
    CHECK(!guard.collapse_armed && guard.pending_reason == PLAYBACK_RECOVERY_NONE);
    CHECK(playback_recovery_observe_output(&guard, 8691, true, 0, 14400, 14400, 48000, 4, false, true) == PLAYBACK_RECOVERY_NONE);
    CHECK(guard.pending_reason == PLAYBACK_RECOVERY_NONE); // cooldown cannot relatch old damage
    return 0;
}

int main(void) {
    if (test_recorded_reconnect_loss() || test_reconnect_warmup_exclusions() ||
        test_reconnect_warmup_cancellation() || test_reconnect_delayed_start_and_backoff() ||
        test_recorded_loss() || test_short_wait_and_warmup() || test_window_and_both_counters() ||
        test_cooldown_and_cancel() || test_resets_rates_and_wrap() || test_dense_history() ||
        test_rate_thresholds_and_huge_deltas() || test_cooldown_wrap_and_healthy_interruptions() ||
        test_recorded_host_loss() || test_host_benign_gaps_and_thresholds() ||
        test_host_window_warmup_and_reset() || test_host_rates_wrap_and_cooldown() ||
        test_recorded_queue_collapse() || test_queue_collapse_requires_fresh_underrun_and_both_losses() ||
        test_queue_collapse_window_and_cancellation() || test_queue_collapse_warmup_and_probation() ||
        test_queue_collapse_rates_and_wrap() || test_december2_delayed_underrun_bucket_timings() ||
        test_collapse_episode_qualification_and_refresh() || test_collapse_episode_boundary_and_commit()) return 1;
    puts("Playback recovery: Bluetooth/host/collapse recordings, delayed drain across Dec2 timing bucket, fresh underruns, episode expiry/cancellation, reconnect probation, bounded cooldown and clock wrap: PASS");
    return 0;
}
