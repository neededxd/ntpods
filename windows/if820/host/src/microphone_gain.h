// SPDX-License-Identifier: GPL-3.0-only
#ifndef NTPODS_MICROPHONE_GAIN_H
#define NTPODS_MICROPHONE_GAIN_H

#include <stdbool.h>
#include <stdint.h>
#include <math.h>

#define MICROPHONE_GAIN_MAX_DB 24u
// The AirPods microphone delivery clock is 64 kHz, despite its AAC ASC.
#define MICROPHONE_GAIN_RAMP_SAMPLES 640u

typedef struct {
    float current, target, step;
    uint32_t ramp_remaining, peak_input, peak_output;
    uint64_t clipped_samples;
    uint8_t db;
} microphone_gain_t;

#define MICROPHONE_GAIN_INITIALIZER { .current = 1.0f, .target = 1.0f }

static inline bool microphone_gain_set_db(microphone_gain_t *gain, unsigned db) {
    if (db > MICROPHONE_GAIN_MAX_DB) return false;
    if (gain->db == db) return true; // repeated snapshots must not restart a ramp
    gain->db = (uint8_t)db;
    gain->target = powf(10.0f, (float)db / 20.0f);
    gain->ramp_remaining = MICROPHONE_GAIN_RAMP_SAMPLES;
    gain->step = (gain->target - gain->current) / MICROPHONE_GAIN_RAMP_SAMPLES;
    return true;
}

static inline void microphone_gain_reset_stream(microphone_gain_t *gain) {
    // Keep the user's selection across mic stop/start and Bluetooth reconnect.
    gain->current = gain->target;
    gain->ramp_remaining = 0;
    gain->step = 0;
}

static inline void microphone_gain_reset_statistics(microphone_gain_t *gain) {
    gain->peak_input = gain->peak_output = 0;
    gain->clipped_samples = 0;
}

static inline void microphone_gain_apply(microphone_gain_t *gain, int16_t *pcm, unsigned count) {
    for (unsigned i = 0; i < count; ++i) {
        int32_t input = pcm[i];
        uint32_t input_magnitude = input < 0 ? (uint32_t)-input : (uint32_t)input;
        if (input_magnitude > gain->peak_input) gain->peak_input = input_magnitude;
        if (gain->ramp_remaining) {
            gain->current += gain->step;
            if (!--gain->ramp_remaining) gain->current = gain->target;
        }
        float scaled = input * gain->current;
        int32_t output;
        // Saturation is essential: a boosted int16 conversion must never wrap
        // polarity. No AGC, gate, compressor or additional buffering is used.
        if (scaled > 32767.0f) { output = 32767; gain->clipped_samples++; }
        else if (scaled < -32768.0f) { output = -32768; gain->clipped_samples++; }
        else output = (int32_t)(scaled + (scaled >= 0 ? 0.5f : -0.5f));
        pcm[i] = (int16_t)output;
        uint32_t output_magnitude = output < 0 ? (uint32_t)-output : (uint32_t)output;
        if (output_magnitude > gain->peak_output) gain->peak_output = output_magnitude;
    }
}

int microphone_gain_self_test(void);
#endif
