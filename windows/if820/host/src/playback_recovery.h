// SPDX-License-Identifier: GPL-3.0-only
#ifndef NTPODS_PLAYBACK_RECOVERY_H
#define NTPODS_PLAYBACK_RECOVERY_H

#include <stdbool.h>
#include <stdint.h>

#define PLAYBACK_RECOVERY_WINDOW_MS 2000u
#define PLAYBACK_RECOVERY_DRAIN_MS 3000u
#define PLAYBACK_RECOVERY_WARMUP_MS 3000u
#define PLAYBACK_RECOVERY_LONG_WAIT_MS 1000u
#define PLAYBACK_RECOVERY_RECENT_WAIT_MS 100u
#define PLAYBACK_RECOVERY_HOST_GAP_MS 200u
#define PLAYBACK_RECOVERY_HEALTHY_MS 120000u
#define PLAYBACK_RECOVERY_HISTORY (PLAYBACK_RECOVERY_WINDOW_MS + 1u)

typedef enum {
    PLAYBACK_RECOVERY_NONE = 0,
    PLAYBACK_RECOVERY_LONG_WAIT,
    PLAYBACK_RECOVERY_LOSS,
    PLAYBACK_RECOVERY_HOST_LOSS,
    PLAYBACK_RECOVERY_QUEUE_COLLAPSE
} playback_recovery_reason_t;

typedef struct {
    uint32_t at, dropped, clipped;
} playback_recovery_damage_t;

// Zero-initialize before first use. Times use one wrapping monotonic ms clock;
// dropped/clipped are separate cumulative stereo-frame counters, never bytes.
// One bucket per millisecond makes the inclusive 2 s window exact and bounded
// regardless of polling cadence. Only ticks with damage allocate a bucket.
typedef struct {
    playback_recovery_damage_t damage[PLAYBACK_RECOVERY_HISTORY];
    uint64_t last_dropped, last_clipped, window_dropped, window_clipped;
    uint32_t stream_started_at, last_wait_at, last_host_at, healthy_since, sample_rate;
    uint32_t cooldown_started_at, cooldown_ms, collapse_loss_at;
    unsigned damage_head, damage_count, backoff_step;
    bool initialized, armed, recent_wait, recent_host, cooldown_active;
    bool collapse_armed;
    playback_recovery_reason_t pending_reason;
} playback_recovery_t;

static inline void playback_recovery_clear_damage(playback_recovery_t *guard) {
    guard->damage_head = guard->damage_count = 0;
    guard->window_dropped = guard->window_clipped = 0;
    guard->collapse_armed = false;
}

// A real START, gain boundary, peer SUSPEND or USB stop cancels stale evidence
// and pending requests, while preserving the cooldown/backoff across streams.
// Explicit reset establishes warmup now; its next armed observe does not move
// that origin. An intervening disarmed observe establishes a later rearm edge.
static inline void playback_recovery_reset_stream(playback_recovery_t *guard,
                                                  uint32_t now, uint64_t dropped,
                                                  uint64_t clipped) {
    playback_recovery_clear_damage(guard);
    guard->last_dropped = dropped;
    guard->last_clipped = clipped;
    guard->stream_started_at = guard->healthy_since = now;
    guard->last_wait_at = 0;
    guard->last_host_at = 0;
    guard->sample_rate = 0;
    guard->recent_wait = false;
    guard->recent_host = false;
    guard->pending_reason = PLAYBACK_RECOVERY_NONE;
    guard->initialized = guard->armed = true;
}

static inline bool playback_recovery_cooldown_ready(playback_recovery_t *guard,
                                                    uint32_t now) {
    if (guard->cooldown_active &&
        (uint32_t)(now - guard->cooldown_started_at) >= guard->cooldown_ms)
        guard->cooldown_active = false;
    return !guard->cooldown_active;
}

static inline void playback_recovery_expire_damage(playback_recovery_t *guard,
                                                  uint32_t now) {
    // Amortized O(expired entries), not a scan of the history on every poll.
    while (guard->damage_count) {
        const playback_recovery_damage_t *entry = &guard->damage[guard->damage_head];
        if ((uint32_t)(now - entry->at) <= PLAYBACK_RECOVERY_WINDOW_MS) break;
        guard->window_dropped -= entry->dropped;
        guard->window_clipped -= entry->clipped;
        guard->damage_head = (guard->damage_head + 1u) % PLAYBACK_RECOVERY_HISTORY;
        guard->damage_count--;
    }
}

static inline void playback_recovery_add_damage(playback_recovery_t *guard,
                                               uint32_t now, uint64_t dropped,
                                               uint64_t clipped, uint32_t threshold) {
    if (!dropped && !clipped) return;
    unsigned index;
    if (guard->damage_count &&
        guard->damage[(guard->damage_head + guard->damage_count - 1u) % PLAYBACK_RECOVERY_HISTORY].at == now) {
        index = (guard->damage_head + guard->damage_count - 1u) % PLAYBACK_RECOVERY_HISTORY;
    } else {
        // Expiration has run first: at most 2001 distinct ms can be retained.
        index = (guard->damage_head + guard->damage_count) % PLAYBACK_RECOVERY_HISTORY;
        guard->damage[index].at = now;
        guard->damage[index].dropped = guard->damage[index].clipped = 0;
        guard->damage_count++;
    }
    playback_recovery_damage_t *entry = &guard->damage[index];
    guard->window_dropped -= entry->dropped;
    guard->window_clipped -= entry->clipped;
    // Per-ms values need not exceed the threshold. Saturating before addition
    // also handles huge cumulative-counter deltas without arithmetic overflow.
    uint32_t drop_room = threshold - entry->dropped;
    uint32_t clip_room = threshold - entry->clipped;
    entry->dropped += dropped >= drop_room ? drop_room : (uint32_t)dropped;
    entry->clipped += clipped >= clip_room ? clip_room : (uint32_t)clipped;
    guard->window_dropped += entry->dropped;
    guard->window_clipped += entry->clipped;
}

// Observe never commits a recovery. It latches a reason through cooldown and
// transiently restored sends, returning it once cooldown permits. The caller
// must still verify the stream and ability to recover, then commit only when
// actually initiating its disconnect. Ordinary short CAN_SEND waits are safe.
// host_gap_ms is the current measured scheduling interval, NOT a lifetime high
// water mark; new_bridge_pcm_loss likewise reports newly measured PCM loss.
// Combined dropped counts genuine lost stereo frames (bridge + local queue),
// excluding silence inserted for underruns, packet counts and HCI UART loss.
// new_underrun reports a fresh transition from consuming queued PCM to
// inserting silence. Startup prefill and earlier underruns do not qualify.
static inline playback_recovery_reason_t playback_recovery_observe_output(
        playback_recovery_t *guard, uint32_t now, bool armed, uint32_t pending_wait_ms,
        uint64_t dropped, uint64_t clipped, uint32_t sample_rate,
        uint32_t host_gap_ms, bool new_bridge_pcm_loss, bool new_underrun) {
    if (!guard->initialized || !armed || !guard->armed ||
        dropped < guard->last_dropped || clipped < guard->last_clipped ||
        (guard->sample_rate && guard->sample_rate != sample_rate)) {
        playback_recovery_reset_stream(guard, now, dropped, clipped);
    }
    guard->armed = armed;
    playback_recovery_cooldown_ready(guard, now);
    if (!armed) return PLAYBACK_RECOVERY_NONE;
    guard->sample_rate = sample_rate;

    uint64_t new_dropped = dropped - guard->last_dropped;
    uint64_t new_clipped = clipped - guard->last_clipped;
    guard->last_dropped = dropped;
    guard->last_clipped = clipped;
    playback_recovery_expire_damage(guard, now);
    if (guard->collapse_armed && (uint32_t)(now - guard->collapse_loss_at) > PLAYBACK_RECOVERY_DRAIN_MS)
        guard->collapse_armed = false;
    if (guard->recent_wait &&
        (uint32_t)(now - guard->last_wait_at) > PLAYBACK_RECOVERY_WINDOW_MS)
        guard->recent_wait = false;
    if (pending_wait_ms >= PLAYBACK_RECOVERY_RECENT_WAIT_MS) {
        guard->last_wait_at = now;
        guard->recent_wait = true;
    }
    if (guard->recent_host &&
        (uint32_t)(now - guard->last_host_at) > PLAYBACK_RECOVERY_WINDOW_MS)
        guard->recent_host = false;
    bool host_interruption = host_gap_ms >= PLAYBACK_RECOVERY_HOST_GAP_MS || new_bridge_pcm_loss;
    if (host_interruption) {
        guard->last_host_at = now;
        guard->recent_host = true;
    }

    if (pending_wait_ms >= PLAYBACK_RECOVERY_RECENT_WAIT_MS || host_interruption || new_dropped || new_clipped)
        guard->healthy_since = now;
    else if ((uint32_t)(now - guard->healthy_since) >= PLAYBACK_RECOVERY_HEALTHY_MS)
        guard->backoff_step = 0;

    // A lost current send is actionable even during startup. Ordinary startup
    // excludes the first 3 s of loss. After a committed recovery, however, a
    // second transport burst during that grace period can strand the receiver
    // again even when sends subsequently resume. Retain that damage once a
    // recent send wait corroborates it, and latch through the existing cooldown.
    // backoff_step survives stream resets and clears after 120 healthy seconds;
    // it also covers a reconnect that takes longer than the cooldown itself.
    // Host-only startup loss keeps its exclusion; no new wait means no exception.
    if (pending_wait_ms >= PLAYBACK_RECOVERY_LONG_WAIT_MS)
        guard->pending_reason = PLAYBACK_RECOVERY_LONG_WAIT;
    uint32_t stream_age = now - guard->stream_started_at;
    bool warmed_up = stream_age >= PLAYBACK_RECOVERY_WARMUP_MS;
    bool recovering_transport = guard->backoff_step != 0 && guard->recent_wait;
    if (sample_rate && (warmed_up || recovering_transport)) {
        uint32_t threshold = (uint32_t)(((uint64_t)sample_rate + 4u) / 5u); // ceil(200 ms)
        uint32_t collapse_threshold = (uint32_t)(((uint64_t)sample_rate * 3u + 9u) / 10u); // ceil(300 ms)
        playback_recovery_add_damage(guard, now, new_dropped, new_clipped, collapse_threshold);
        if (guard->pending_reason == PLAYBACK_RECOVERY_NONE && guard->recent_wait &&
            guard->window_dropped >= threshold && guard->window_clipped >= threshold)
            guard->pending_reason = PLAYBACK_RECOVERY_LOSS;
        uint32_t host_drop_threshold = (uint32_t)(((uint64_t)sample_rate + 9u) / 10u); // ceil(100 ms)
        if (warmed_up && guard->pending_reason == PLAYBACK_RECOVERY_NONE && guard->recent_host &&
            guard->window_dropped >= host_drop_threshold && guard->window_clipped >= threshold)
            guard->pending_reason = PLAYBACK_RECOVERY_HOST_LOSS;
        // Repeated short stalls can fill the queue without a single long
        // wait. If it then runs empty, the receiver can stay silent even
        // as RTP submissions resume. Require both recent losses before
        // acting on the underrun, which is otherwise handled by refill.
        // Allow a full observation window after startup grace so that this
        // rule cannot inherit loss collected during a reconnect's warmup.
        if (stream_age >= PLAYBACK_RECOVERY_WARMUP_MS + PLAYBACK_RECOVERY_WINDOW_MS &&
            guard->window_dropped >= collapse_threshold && guard->window_clipped >= collapse_threshold) {
            // Severe loss and the subsequent empty queue can fall in different
            // windows while buffered PCM drains. Date the episode from the
            // last contributing sample so polling flat counters cannot renew it.
            unsigned latest = (guard->damage_head + guard->damage_count - 1u) % PLAYBACK_RECOVERY_HISTORY;
            guard->collapse_loss_at = guard->damage[latest].at;
            guard->collapse_armed = true;
        }
        if (new_underrun && guard->collapse_armed && guard->pending_reason == PLAYBACK_RECOVERY_NONE)
            guard->pending_reason = PLAYBACK_RECOVERY_QUEUE_COLLAPSE;
    }
    return guard->cooldown_active ? PLAYBACK_RECOVERY_NONE : guard->pending_reason;
}

static inline playback_recovery_reason_t playback_recovery_observe_host(
        playback_recovery_t *guard, uint32_t now, bool armed, uint32_t pending_wait_ms,
        uint64_t dropped, uint64_t clipped, uint32_t sample_rate,
        uint32_t host_gap_ms, bool new_bridge_pcm_loss) {
    return playback_recovery_observe_output(guard, now, armed, pending_wait_ms, dropped, clipped,
                                           sample_rate, host_gap_ms, new_bridge_pcm_loss, false);
}

// Legacy callers/tests keep the existing Bluetooth-only policy.
static inline playback_recovery_reason_t playback_recovery_observe(
        playback_recovery_t *guard, uint32_t now, bool armed, uint32_t pending_wait_ms,
        uint64_t dropped, uint64_t clipped, uint32_t sample_rate) {
    return playback_recovery_observe_host(guard, now, armed, pending_wait_ms,
                                          dropped, clipped, sample_rate, 0, false);
}

// Call before resetting the stream boundary, and only after the recovery action
// was accepted. Merely returning a reason or a failed callback never backs off.
static inline void playback_recovery_commit(playback_recovery_t *guard, uint32_t now) {
    if (!guard->armed || guard->pending_reason == PLAYBACK_RECOVERY_NONE ||
        !playback_recovery_cooldown_ready(guard, now)) return;
    guard->cooldown_ms = guard->backoff_step == 0 ? 15000u :
        (guard->backoff_step == 1 ? 30000u : 60000u);
    if (guard->backoff_step < 2) guard->backoff_step++;
    guard->cooldown_started_at = now;
    guard->cooldown_active = true;
    guard->pending_reason = PLAYBACK_RECOVERY_NONE;
    guard->recent_wait = false;
    guard->recent_host = false;
    guard->healthy_since = now;
    playback_recovery_clear_damage(guard);
}

#endif
