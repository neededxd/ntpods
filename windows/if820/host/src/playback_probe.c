// SPDX-License-Identifier: GPL-3.0-only
#include "playback_probe.h"
#include "external_control.h"
#include <Windows.h>
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define ENCODE_HISTORY 16u
#define SAMPLE_HISTORY (PLAYBACK_PROBE_MARKER_FRAMES + 4u * PLAYBACK_PROBE_SYMBOL_FRAMES)
#define MARKER_COUNT 8u
#define MIN_MEAN_SAMPLE 4
#define MATCH_MASK ((UINT64_C(1) << PLAYBACK_PROBE_MATCH_SYMBOLS) - 1)
typedef struct { uint64_t start, end, qpc; } encoded_range;
typedef struct { uint64_t index, qpc; } sample_time;
typedef struct { uint64_t bits; unsigned valid; } phase_state;
typedef struct {
    uint64_t sample, low, high, received, receive_low, receive_high;
    unsigned id;
    bool active;
} marker;
static struct {
    uint64_t next_sample, run_start, last_reported_start;
    unsigned window_count, window_next, range_next, marker_next, next_id;
    bool contiguous, have_reported;
    int32_t left_sum, right_sum;
    int16_t window[PLAYBACK_PROBE_SYMBOL_FRAMES][2];
    phase_state phase[PLAYBACK_PROBE_SYMBOL_FRAMES];
    sample_time arrivals[SAMPLE_HISTORY];
    encoded_range ranges[ENCODE_HISTORY];
    marker markers[MARKER_COUNT];
    struct { bool active; uint64_t low, high, until; } cluster;
} probe;

static uint64_t clock_now(void) { LARGE_INTEGER v; QueryPerformanceCounter(&v); return (uint64_t)v.QuadPart; }
static uint64_t clock_frequency(void) { LARGE_INTEGER v; QueryPerformanceFrequency(&v); return (uint64_t)v.QuadPart; }
static uint64_t (*read_clock)(void) = clock_now;
static void report_marker(const marker *m, uint64_t encoded, uint64_t encode_low, uint64_t encode_high) {
    external_control_diagnostic("LATENCY marker id=%u sample=%llu receive_qpc=%llu encode_qpc=%llu qpc_hz=%llu marker_frames=%u symbol_frames=%u matched_symbols=%u sample_min=%llu sample_max=%llu receive_min_qpc=%llu receive_max_qpc=%llu encode_min_qpc=%llu encode_max_qpc=%llu",
        m->id, (unsigned long long)m->sample, (unsigned long long)m->received,
        (unsigned long long)encoded, (unsigned long long)clock_frequency(),
        PLAYBACK_PROBE_MARKER_FRAMES, PLAYBACK_PROBE_SYMBOL_FRAMES, PLAYBACK_PROBE_MATCH_SYMBOLS,
        (unsigned long long)m->low, (unsigned long long)m->high,
        (unsigned long long)m->receive_low, (unsigned long long)m->receive_high,
        (unsigned long long)encode_low, (unsigned long long)encode_high);
}
static void (*report)(const marker *, uint64_t, uint64_t, uint64_t) = report_marker;

void playback_probe_reset(void) { memset(&probe, 0, sizeof(probe)); }

static uint64_t encoded_at(uint64_t sample) {
    for (unsigned i = 0; i < ENCODE_HISTORY; i++) {
        const encoded_range *range = &probe.ranges[i];
        if (range->qpc && sample >= range->start && sample < range->end) return range->qpc;
    }
    return 0;
}

static void match_ranges(void) {
    for (unsigned i = 0; i < MARKER_COUNT; i++) {
        marker *m = &probe.markers[i];
        if (!m->active) continue;
        uint64_t encoded = encoded_at(m->sample), low = encoded_at(m->low), high = encoded_at(m->high);
        // The phase estimate may straddle an encoder slot. Report both bounds
        // instead of disguising a one-slot uncertainty as a precise latency.
        if (encoded && low && high) {
            if (low >= m->receive_low && encoded >= m->received && high >= m->receive_high)
                report(m, encoded, low, high);
            m->active = false;
        }
    }
}

static uint64_t received_at(uint64_t sample) {
    const sample_time *t = &probe.arrivals[sample % SAMPLE_HISTORY];
    return t->index == sample ? t->qpc : 0;
}

static void finish_cluster(void) {
    marker *m = &probe.markers[probe.marker_next];
    memset(m, 0, sizeof(*m));
    m->sample = probe.cluster.low + (probe.cluster.high - probe.cluster.low) / 2;
    // One symbol on either side covers majority-window phase and filter edges.
    // This is a diagnostic matching interval, not a calibrated acoustic bound.
    m->low = probe.cluster.low >= PLAYBACK_PROBE_SYMBOL_FRAMES
        ? probe.cluster.low - PLAYBACK_PROBE_SYMBOL_FRAMES : 0;
    if (m->low < probe.run_start) m->low = probe.run_start;
    m->high = probe.cluster.high + PLAYBACK_PROBE_SYMBOL_FRAMES;
    m->received = received_at(m->sample);
    m->receive_low = received_at(m->low);
    m->receive_high = received_at(m->high);
    m->id = ++probe.next_id;
    m->active = m->received && m->receive_low && m->receive_high;
    probe.marker_next = (probe.marker_next + 1) % MARKER_COUNT;
    probe.last_reported_start = m->sample;
    probe.have_reported = true;
    probe.cluster.active = false;
    match_ranges();
}

static void candidate(uint64_t start, uint64_t end) {
    // Several of the 16 sliding phases can identify the same stretched marker.
    // Merge the whole cluster before emitting exactly one diagnostic event.
    if (probe.have_reported && start <= probe.last_reported_start + PLAYBACK_PROBE_MARKER_FRAMES / 2) return;
    if (!probe.cluster.active) {
        probe.cluster.active = true;
        probe.cluster.low = probe.cluster.high = start;
        probe.cluster.until = end + 2 * PLAYBACK_PROBE_SYMBOL_FRAMES;
    } else {
        if (start < probe.cluster.low) probe.cluster.low = start;
        if (start > probe.cluster.high) probe.cluster.high = start;
    }
}

void playback_probe_receive(const int16_t *pcm, uint32_t frames, uint64_t start) {
    if (!pcm || !frames || start == UINT64_MAX || start > UINT64_MAX - frames) return;
    uint64_t now = read_clock();
    if (!probe.contiguous || probe.next_sample != start) {
        memset(probe.phase, 0, sizeof(probe.phase));
        memset(probe.window, 0, sizeof(probe.window));
        probe.window_count = probe.window_next = 0;
        probe.left_sum = probe.right_sum = 0;
        probe.cluster.active = false;
        probe.run_start = start;
    }
    probe.contiguous = true;
    probe.next_sample = start + frames;
    for (uint32_t i = 0; i < frames; i++) {
        uint64_t index = start + i;
        sample_time *arrival = &probe.arrivals[index % SAMPLE_HISTORY];
        arrival->index = index; arrival->qpc = now;
        probe.left_sum -= probe.window[probe.window_next][0];
        probe.right_sum -= probe.window[probe.window_next][1];
        probe.window[probe.window_next][0] = pcm[i * 2];
        probe.window[probe.window_next][1] = pcm[i * 2 + 1];
        probe.left_sum += pcm[i * 2]; probe.right_sum += pcm[i * 2 + 1];
        probe.window_next = (probe.window_next + 1) % PLAYBACK_PROBE_SYMBOL_FRAMES;
        if (probe.window_count < PLAYBACK_PROBE_SYMBOL_FRAMES) probe.window_count++;
        if (probe.window_count == PLAYBACK_PROBE_SYMBOL_FRAMES) {
            phase_state *phase = &probe.phase[index % PLAYBACK_PROBE_SYMBOL_FRAMES];
            const int threshold = MIN_MEAN_SAMPLE * PLAYBACK_PROBE_SYMBOL_FRAMES;
            bool positive = probe.left_sum >= threshold && probe.right_sum >= threshold;
            bool negative = probe.left_sum <= -threshold && probe.right_sum <= -threshold;
            if (!positive && !negative) { phase->bits = 0; phase->valid = 0; }
            else {
                phase->bits = ((phase->bits << 1) | (positive ? 1u : 0u)) & UINT64_C(0x7fffffffffffffff);
                if (phase->valid < PLAYBACK_PROBE_SYMBOLS) phase->valid++;
                // The leading six positive symbols can be hidden by Windows'
                // startup gain ramp. Match the distinctive remaining 57 signs
                // and infer the original start using the known waveform length.
                // This is PCM positioning, never detection of acoustic onset.
                if (phase->valid >= PLAYBACK_PROBE_MATCH_SYMBOLS && index + 1 >= PLAYBACK_PROBE_MARKER_FRAMES &&
                    index + 1 - PLAYBACK_PROBE_MARKER_FRAMES >= probe.run_start &&
                    (phase->bits & MATCH_MASK) == (PLAYBACK_PROBE_MARKER_BITS & MATCH_MASK))
                    candidate(index + 1 - PLAYBACK_PROBE_MARKER_FRAMES, index);
            }
        }
        if (probe.cluster.active && index >= probe.cluster.until) finish_cluster();
    }
}

void playback_probe_encode(uint64_t start, uint32_t frames) {
    if (!frames || start == UINT64_MAX || start > UINT64_MAX - frames) return;
    encoded_range *range = &probe.ranges[probe.range_next];
    probe.range_next = (probe.range_next + 1) % ENCODE_HISTORY;
    range->start = start; range->end = start + frames; range->qpc = read_clock();
    match_ranges();
}

static uint64_t test_time, test_encoded, test_encode_low, test_encode_high;
static marker test_marker;
static unsigned test_reports;
static uint64_t test_clock(void) { return test_time; }
static void test_report(const marker *m, uint64_t encoded, uint64_t low, uint64_t high) {
    test_reports++; test_marker = *m; test_encoded = encoded; test_encode_low = low; test_encode_high = high;
}
static void test_reset(void) { playback_probe_reset(); test_reports = 0; test_time = 100; }
#define TEST_PREFIX 64u
#define TEST_FRAMES (TEST_PREFIX + PLAYBACK_PROBE_MARKER_FRAMES + 64u)
static void make_test_pcm(int16_t *pcm, int amplitude) {
    memset(pcm, 0, TEST_FRAMES * 2 * sizeof(int16_t));
    for (unsigned i = 0; i < PLAYBACK_PROBE_MARKER_FRAMES; i++) {
        int16_t value = (int16_t)(((PLAYBACK_PROBE_MARKER_BITS >> (62 - i / PLAYBACK_PROBE_SYMBOL_FRAMES)) & 1) ? amplitude : -amplitude);
        pcm[(TEST_PREFIX + i) * 2] = pcm[(TEST_PREFIX + i) * 2 + 1] = value;
    }
}
int playback_probe_self_test(void) {
    int16_t pcm[TEST_FRAMES * 2], filtered[TEST_FRAMES * 2];
    read_clock = test_clock; report = test_report;
    make_test_pcm(pcm, 512);
    for (unsigned split = 0; split <= TEST_FRAMES; split++) {
        test_reset(); playback_probe_receive(pcm, split, 0);
        test_time = 110; playback_probe_receive(pcm + split * 2, TEST_FRAMES - split, split);
        test_time = 120; playback_probe_encode(0, TEST_FRAMES);
        assert(test_reports == 1 && test_marker.low <= TEST_PREFIX && test_marker.high >= TEST_PREFIX);
        assert(test_marker.receive_low <= test_marker.received && test_marker.received <= test_marker.receive_high && test_encoded == 120);
    }
    // The real probe has no silence/warm-up prefix: sample zero must match too.
    test_reset(); playback_probe_receive(pcm + TEST_PREFIX * 2, TEST_FRAMES - TEST_PREFIX, 0);
    test_time = 120; playback_probe_encode(0, TEST_FRAMES);
    assert(test_reports == 1 && test_marker.low == 0 && test_marker.high < 2 * PLAYBACK_PROBE_SYMBOL_FRAMES);
    // The first part encodes long before detection of the complete 21ms marker.
    test_reset(); playback_probe_receive(pcm, 480, 0);
    test_time = 110; playback_probe_encode(0, 480);
    test_time = 120; playback_probe_receive(pcm + 960, TEST_FRAMES - 480, 480);
    assert(test_reports == 1 && test_marker.received == 100 && test_encoded == 110);
    // Phase uncertainty crossing a codec slot must retain both encoder times.
    test_reset(); playback_probe_receive(pcm, 480, 400);
    test_time = 110; playback_probe_encode(0, 480);
    test_time = 115; playback_probe_encode(480, 480);
    test_time = 120; playback_probe_receive(pcm + 960, TEST_FRAMES - 480, 880);
    assert(test_reports == 1 && test_encode_low == 110 && test_encode_high == 115);
    // Simulate gain, a causal 7-tap FIR, startup ramp and fractional resampling.
    for (unsigned scenario = 0; scenario < 8; scenario++) {
        make_test_pcm(pcm, scenario == 0 ? 32 : 512);
        for (unsigned i = 0; i < TEST_FRAMES; i++) {
            bool resample = scenario == 3 || scenario == 4;
            double position = resample ? i * (scenario == 3 ? 1.001 : .9985) + .3 : (double)i;
            unsigned base = (unsigned)position;
            double value = 0;
            unsigned taps = scenario == 1 ? 7 : 1;
            for (unsigned tap = 0; tap < taps; tap++) if (base >= tap && base - tap < TEST_FRAMES) {
                unsigned p = base - tap;
                double current = pcm[p * 2];
                if (resample && p + 1 < TEST_FRAMES) current += (pcm[(p + 1) * 2] - current) * (position - base);
                value += current / taps;
            }
            unsigned ramp = scenario == 2 ? 64 : scenario == 5 ? 480 : scenario == 6 ? 960 : scenario == 7 ? 4800 : 0;
            if (ramp && i < TEST_PREFIX + ramp) value *= i > TEST_PREFIX ? (double)(i - TEST_PREFIX) / ramp : 0;
            filtered[i * 2] = filtered[i * 2 + 1] = (int16_t)value;
        }
        test_reset();
        for (unsigned offset = 0; offset < TEST_FRAMES;) {
            unsigned count = TEST_FRAMES - offset < 47 ? TEST_FRAMES - offset : 47;
            playback_probe_receive(filtered + offset * 2, count, offset); offset += count; test_time++;
        }
        test_time += 10; playback_probe_encode(0, TEST_FRAMES);
        assert(test_reports == 1 && test_marker.low <= TEST_PREFIX && test_marker.high >= TEST_PREFIX);
    }
    // One-channel signal, below-threshold samples, gaps and synthetic encoder
    // input must not produce a measurement. No acoustic samples are recorded.
    make_test_pcm(pcm, 512); for (unsigned i = 0; i < TEST_FRAMES; i++) pcm[i * 2 + 1] = 0;
    test_reset(); playback_probe_receive(pcm, TEST_FRAMES, 0); playback_probe_encode(0, TEST_FRAMES); assert(!test_reports);
    make_test_pcm(pcm, 1); test_reset(); playback_probe_receive(pcm, TEST_FRAMES, 0); playback_probe_encode(0, TEST_FRAMES); assert(!test_reports);
    make_test_pcm(pcm, 512); test_reset(); playback_probe_receive(pcm, 400, 0); playback_probe_receive(pcm + 800, TEST_FRAMES - 400, 401); playback_probe_encode(0, TEST_FRAMES + 1); assert(!test_reports);
    test_reset(); playback_probe_receive(pcm, TEST_FRAMES, 0); playback_probe_encode(UINT64_MAX, 480); assert(!test_reports);
    read_clock = clock_now; report = report_marker; playback_probe_reset();
    puts("Playback probe stretched marker, phase bounds, chunk splits, FIR/rate/gain and encode lookback: PASS");
    return 0;
}
