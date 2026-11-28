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
    CHECK(guard.damage_count == 1 && guard.window_dropped == 9600 && guard.window_clipped == 9600);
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
    CHECK(playback_recovery_observe(&guard, epoch + 500001u, true, 120, 9601, 9600, 48000) == PLAYBACK_RECOVERY_NONE);
    return 0;
}

int main(void) {
    if (test_recorded_loss() || test_short_wait_and_warmup() || test_window_and_both_counters() ||
        test_cooldown_and_cancel() || test_resets_rates_and_wrap() || test_dense_history() ||
        test_rate_thresholds_and_huge_deltas() || test_cooldown_wrap_and_healthy_interruptions()) return 1;
    puts("Playback recovery: recorded cumulative loss, short waits, warmup, rolling window, cooldown/commit, stop/reset/rates and clock wrap: PASS");
    return 0;
}
