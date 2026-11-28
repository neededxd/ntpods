// SPDX-License-Identifier: GPL-3.0-only
#ifndef NTPODS_PLAYBACK_CLOCK_H
#define NTPODS_PLAYBACK_CLOCK_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

// Source-clock-slaved pacing only: PCM and the negotiated codec sample rate do
// not change. Times are wrapping monotonic milliseconds in one shared epoch.
#define PLAYBACK_CLOCK_MAX_PPB 200000 // 200 ppm, including queue correction
#define PLAYBACK_CLOCK_QUEUE_MAX_PPB 100000
#define PLAYBACK_CLOCK_HISTORY 61u
#define PLAYBACK_CLOCK_WINDOW_MIN_MS 30000u
#define PLAYBACK_CLOCK_INPUT_STALE_MS 250u
#define PLAYBACK_CLOCK_LEARNING_GAP_MS 100u

typedef struct { uint32_t at; uint64_t frames; } playback_clock_observation_t;
typedef struct {
    uint32_t nominal_rate, target_frames, last_tick_at, last_input_at;
    uint64_t input_frames, fractional_budget;
    playback_clock_observation_t history[PLAYBACK_CLOCK_HISTORY];
    unsigned history_count, history_next;
    bool input_seen, learning, input_stale, queue_filter_valid, rate_valid;
    double input_rate_ppb, filtered_queue_frames, commanded_ppb;
    int32_t applied_ppb;
    uint32_t qualified_windows, learning_restarts, long_gaps;
} playback_clock_t;

static inline double playback_clock_bound(double value, double limit) {
    return value > limit ? limit : (value < -limit ? -limit : value);
}

static inline void playback_clock_reset(playback_clock_t *clock, uint32_t now,
                                        uint32_t nominal_rate, uint32_t target_frames) {
    memset(clock, 0, sizeof(*clock));
    clock->nominal_rate = nominal_rate;
    clock->target_frames = target_frames;
    clock->last_tick_at = now;
}

static inline void playback_clock_set_target(playback_clock_t *clock, uint32_t target_frames) {
    clock->target_frames = target_frames;
}

// Feed reader arrivals, not encoder-consumption or main-loop drain counts.
// now is the timestamp of the latest sample in this arrival batch. The first
// observed batch becomes a baseline and is never included without its time.
static inline void playback_clock_observe_input(playback_clock_t *clock, uint32_t now,
                                                uint64_t stereo_frames) {
    if (!stereo_frames) return;
    clock->input_frames += stereo_frames;
    clock->last_input_at = now;
    clock->input_seen = true;
}

// Rebase after loss, a counted pacing-budget clamp, or a lifecycle boundary.
// Preserve learned feed-forward after a transient; clear it for a new clock
// domain. Fractional allowance is retained: this hook must not lose samples.
// Full reset above is appropriate when the whole stream timeline is discarded.
static inline void playback_clock_discontinuity(playback_clock_t *clock, uint32_t now,
                                                 bool preserve_rate) {
    clock->history_count = clock->history_next = 0;
    clock->learning = clock->queue_filter_valid = false;
    clock->last_tick_at = now;
    clock->learning_restarts++;
    if (!preserve_rate) {
        clock->input_rate_ppb = 0;
        clock->rate_valid = false;
    }
    clock->commanded_ppb = clock->input_rate_ppb;
    clock->applied_ppb = (int32_t)clock->commanded_ppb;
}

static inline void playback_clock_sample_rate(playback_clock_t *clock) {
    if (clock->history_count) {
        unsigned latest = (clock->history_next + PLAYBACK_CLOCK_HISTORY - 1) % PLAYBACK_CLOCK_HISTORY;
        if ((uint32_t)(clock->last_input_at - clock->history[latest].at) < 1000u) return;
    }
    clock->history[clock->history_next].at = clock->last_input_at;
    clock->history[clock->history_next].frames = clock->input_frames;
    clock->history_next = (clock->history_next + 1) % PLAYBACK_CLOCK_HISTORY;
    if (clock->history_count < PLAYBACK_CLOCK_HISTORY) clock->history_count++;
    unsigned first = (clock->history_next + PLAYBACK_CLOCK_HISTORY - clock->history_count) % PLAYBACK_CLOCK_HISTORY;
    const playback_clock_observation_t *origin = &clock->history[first];
    if ((uint32_t)(clock->last_input_at - origin->at) < PLAYBACK_CLOCK_WINDOW_MIN_MS) return;

    // Regress cumulative input against actual arrival time. Subtract nominal
    // samples first to keep the ordinate small; 30-60 s windows average packet
    // and millisecond timestamp quantization rather than learning each burst.
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (unsigned i = 0; i < clock->history_count; i++) {
        const playback_clock_observation_t *p = &clock->history[(first + i) % PLAYBACK_CLOCK_HISTORY];
        double x = (double)(uint32_t)(p->at - origin->at) / 1000.0;
        double y = (double)(p->frames - origin->frames) - x * clock->nominal_rate;
        sx += x; sy += y; sxx += x*x; sxy += x*y;
    }
    double count = (double)clock->history_count;
    double denominator = count*sxx - sx*sx;
    if (denominator <= 0 || !clock->nominal_rate) return;
    double estimated = ((count*sxy - sx*sy) / denominator) * 1000000000.0 / clock->nominal_rate;
    // A large apparent clock jump is a lost/buffered-arrival interval, not a
    // command to pin the servo at its limit for the next minute.
    if (estimated > 2000000.0 || estimated < -2000000.0) return;
    estimated = playback_clock_bound(estimated, PLAYBACK_CLOCK_MAX_PPB);
    if (!clock->rate_valid) clock->input_rate_ppb = estimated;
    else clock->input_rate_ppb += (estimated - clock->input_rate_ppb) / 30.0;
    clock->rate_valid = true;
    clock->qualified_windows++;
}

// Return new sample allowance; the caller owns the outstanding-debt cap and
// must count any clipped allowance separately. A uint64 result also accounts
// accurately for long stalls without overflowing or hiding lost time here.
// learning_allowed must stay true across NORMAL short CAN_SEND waits. Freeze
// only at startup/reprime, known loss or substantial transport backpressure.
static inline uint64_t playback_clock_tick(playback_clock_t *clock, uint32_t now,
                                           uint32_t queued_frames, bool learning_allowed) {
    uint32_t elapsed = now - clock->last_tick_at;
    clock->last_tick_at = now;
    int32_t previous_ppb = clock->applied_ppb;
    bool gap = elapsed > PLAYBACK_CLOCK_LEARNING_GAP_MS;
    if (gap) clock->long_gaps++;
    clock->input_stale = !clock->input_seen ||
        (uint32_t)(now - clock->last_input_at) > PLAYBACK_CLOCK_INPUT_STALE_MS;
    bool learn = learning_allowed && !clock->input_stale && !gap;
    if (!learn) {
        if (clock->learning) playback_clock_discontinuity(clock, now, true);
        // With no current source clock, pace synthetic idle audio nominally.
        if (clock->input_stale) clock->commanded_ppb = clock->applied_ppb = 0;
    } else {
        if (!clock->learning) {
            clock->history_count = clock->history_next = 0;
            clock->filtered_queue_frames = queued_frames;
            clock->queue_filter_valid = true;
            clock->learning = true;
        }
        playback_clock_sample_rate(clock);
        // A 2 s queue filter and 5 ppm/ms proportional correction give a slow
        // ~200 s phase recovery. Do not use this servo to hide congestion.
        double alpha = (double)elapsed / (2000.0 + elapsed);
        clock->filtered_queue_frames += alpha * (queued_frames - clock->filtered_queue_frames);
        double error_ms = clock->nominal_rate ?
            (clock->filtered_queue_frames - clock->target_frames) * 1000.0 / clock->nominal_rate : 0;
        double queue_ppb = playback_clock_bound(error_ms * 5000.0, PLAYBACK_CLOCK_QUEUE_MAX_PPB);
        double desired = playback_clock_bound(clock->input_rate_ppb + queue_ppb, PLAYBACK_CLOCK_MAX_PPB);
        // Limit command slew to 10 ppm/s; preserve fractions in double rather
        // than truncating a <1 ppb command every small tick.
        double max_step = (double)elapsed * 10.0;
        double change = playback_clock_bound(desired - clock->commanded_ppb, max_step);
        clock->commanded_ppb += change;
        clock->applied_ppb = (int32_t)clock->commanded_ppb;
    }

    // Integrate the rate which applied during the elapsed interval, then apply
    // the newly learned command to the next one. Remainder units are 1e-12 of
    // one sample; split seconds to stay in uint64 even for a full timer wrap.
    uint64_t scaled_rate = (uint64_t)clock->nominal_rate * (uint64_t)(1000000000LL + previous_ppb);
    uint64_t seconds = elapsed / 1000u;
    uint64_t frames = (scaled_rate / 1000000000u) * seconds;
    uint64_t fraction = clock->fractional_budget +
        (scaled_rate % 1000000000u) * seconds * 1000u + scaled_rate * (elapsed % 1000u);
    frames += fraction / 1000000000000ULL;
    clock->fractional_budget = fraction % 1000000000000ULL;
    return frames;
}

#endif
