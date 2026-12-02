// SPDX-License-Identifier: GPL-3.0-only
#include "microphone_effects.h"
#include <rnnoise.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

#define FIR_TAPS 48u
#define DENOISE_FRAME 480u
#define ISOLATION_DELAY 640u
#define OUTPUT_CAPACITY 1280u
#define PI_F 3.14159265358979323846f

typedef struct {
    unsigned up, down;
    uint64_t inputs, next_output;
    float history[FIR_TAPS], coefficients[4][FIR_TAPS];
} resampler;

struct microphone_effects {
    microphone_effects_settings settings;
    DenoiseState *denoiser;
    resampler to_48k, to_64k;
    float noise_frame[DENOISE_FRAME], output[OUTPUT_CAPACITY];
    unsigned noise_count, output_read, output_count;
    // Double precision is needed for useful 1 Hz coefficients at 64 kHz.
    double b0, b1, b2, a1, a2, x1, x2, y1, y2;
    float low_cut_mix;
    float detector, compression_gain, attack, release, threshold;
};

static void resampler_init(resampler *r, unsigned up, unsigned down) {
    memset(r, 0, sizeof(*r));
    r->up = up; r->down = down;
    // Causal, windowed-sinc polyphase FIR. The downsampler limits bandwidth
    // before decimation; the upsampler removes spectral images. Each phase
    // has unity DC gain. Both clocks are exact rational ratios, with no drift.
    float cutoff = 0.47f * (up < down ? (float)up / down : 1.0f);
    for (unsigned phase = 0; phase < up; ++phase) {
        float sum = 0;
        for (unsigned j = 0; j < FIR_TAPS; ++j) {
            float t = (float)j + (float)phase / up - (FIR_TAPS - 1) * 0.5f;
            float x = 2 * cutoff * t;
            float sinc = fabsf(x) < 1e-6f ? 1 : sinf(PI_F * x) / (PI_F * x);
            float window = 0.42f - 0.5f * cosf(2 * PI_F * j / (FIR_TAPS - 1))
                + 0.08f * cosf(4 * PI_F * j / (FIR_TAPS - 1));
            r->coefficients[phase][j] = 2 * cutoff * sinc * window;
            sum += r->coefficients[phase][j];
        }
        for (unsigned j = 0; j < FIR_TAPS; ++j) r->coefficients[phase][j] /= sum;
    }
}

static void resampler_reset(resampler *r) {
    memset(r->history, 0, sizeof(r->history)); r->inputs = r->next_output = 0;
}

static unsigned resampler_push(resampler *r, float input, float out[2]) {
    r->history[r->inputs % FIR_TAPS] = input;
    ++r->inputs;
    unsigned count = 0;
    while (r->next_output / r->up < r->inputs) {
        uint64_t index = r->next_output / r->up;
        unsigned phase = (unsigned)(r->next_output % r->up);
        float sample = 0;
        for (unsigned j = 0; j < FIR_TAPS && j <= index; ++j)
            sample += r->history[(index - j) % FIR_TAPS] * r->coefficients[phase][j];
        assert(count < 2);
        out[count++] = sample;
        r->next_output += r->down;
    }
    return count;
}

static void isolation_reset(microphone_effects *e) {
    rnnoise_reset(e->denoiser);
    resampler_reset(&e->to_48k); resampler_reset(&e->to_64k);
    e->noise_count = e->output_read = 0;
    // Accumulate one real 10 ms frame without shortening the USB stream.
    // RNNoise adds its own 10 ms analysis delay; FIR delay is below 1 ms.
    memset(e->output, 0, sizeof(e->output)); e->output_count = ISOLATION_DELAY;
}

static void filter_configure(microphone_effects *e) {
    if (!e->settings.low_cut_hz) return; // retain filter during bypass fade
    double w = 6.28318530717958647692 * e->settings.low_cut_hz / MICROPHONE_SAMPLE_RATE;
    double c = cos(w), alpha = sin(w) * 0.7071067811865475;
    double reciprocal = 1 / (1 + alpha);
    e->b0 = (1 + c) * 0.5 * reciprocal; e->b1 = -(1 + c) * reciprocal;
    e->b2 = e->b0; e->a1 = -2 * c * reciprocal; e->a2 = (1 - alpha) * reciprocal;
}

microphone_effects *microphone_effects_create(void) {
    microphone_effects *e = calloc(1, sizeof(*e));
    if (!e) return NULL;
    e->denoiser = rnnoise_create(NULL);
    if (!e->denoiser) { free(e); return NULL; }
    e->settings = (microphone_effects_settings)MICROPHONE_EFFECTS_DEFAULTS;
    resampler_init(&e->to_48k, 3, 4); resampler_init(&e->to_64k, 4, 3);
    e->attack = expf(-1.0f / (0.005f * MICROPHONE_SAMPLE_RATE));
    e->release = expf(-1.0f / (0.100f * MICROPHONE_SAMPLE_RATE));
    e->threshold = powf(10, e->settings.threshold_db / 20.0f) * 32768;
    microphone_effects_reset(e);
    return e;
}

void microphone_effects_destroy(microphone_effects *e) {
    if (e) { rnnoise_destroy(e->denoiser); free(e); }
}

void microphone_effects_reset(microphone_effects *e) {
    if (!e) return;
    isolation_reset(e); filter_configure(e);
    e->x1 = e->x2 = e->y1 = e->y2 = 0;
    e->low_cut_mix = e->settings.low_cut_hz ? 1 : 0;
    e->detector = 0; e->compression_gain = 1;
}

bool microphone_effects_set(microphone_effects *e, const microphone_effects_settings *s) {
    if (!e || !microphone_effects_valid(s)) return false;
    bool isolation_changed = e->settings.isolation != s->isolation;
    bool filter_changed = e->settings.low_cut_hz != s->low_cut_hz;
    bool filter_starting = !e->settings.low_cut_hz && s->low_cut_hz && e->low_cut_mix <= 0;
    bool compressor_changed = e->settings.compressor != s->compressor;
    e->settings = *s;
    if (isolation_changed) isolation_reset(e);
    if (filter_changed) filter_configure(e);
    if (filter_starting) e->x1 = e->x2 = e->y1 = e->y2 = 0;
    if (compressor_changed) { e->detector = 0; e->compression_gain = 1; }
    e->threshold = powf(10, s->threshold_db / 20.0f) * 32768;
    return true;
}

microphone_effects_settings microphone_effects_get(const microphone_effects *e) {
    return e ? e->settings : (microphone_effects_settings)MICROPHONE_EFFECTS_DEFAULTS;
}

static float isolate(microphone_effects *e, float input) {
    float down[2]; unsigned n = resampler_push(&e->to_48k, input, down);
    for (unsigned i = 0; i < n; ++i) {
        e->noise_frame[e->noise_count++] = down[i];
        if (e->noise_count == DENOISE_FRAME) {
            rnnoise_process_frame(e->denoiser, e->noise_frame, e->noise_frame);
            e->noise_count = 0;
            for (unsigned j = 0; j < DENOISE_FRAME; ++j) {
                float up[2]; unsigned produced = resampler_push(&e->to_64k, e->noise_frame[j], up);
                for (unsigned k = 0; k < produced; ++k) {
                    assert(e->output_count < OUTPUT_CAPACITY);
                    e->output[(e->output_read + e->output_count) % OUTPUT_CAPACITY] = up[k];
                    ++e->output_count;
                }
            }
        }
    }
    assert(e->output_count > 0);
    float output = e->output[e->output_read];
    e->output_read = (e->output_read + 1) % OUTPUT_CAPACITY; --e->output_count;
    return output;
}

int microphone_effects_resampler_self_test(void) {
    // Test the production resamplers independently of the neural model: clock
    // ratio, high-band preservation, and rejection of content above 24 kHz
    // which would otherwise alias into RNNoise's 48 kHz input.
    for (unsigned test = 0; test < 2; ++test) {
        resampler down, up; resampler_init(&down, 3, 4); resampler_init(&up, 4, 3);
        unsigned down_count = 0, up_count = 0; double energy = 0;
        double hz = test ? 28000 : 10000;
        for (unsigned i = 0; i < 64000; ++i) {
            float samples[2];
            unsigned n = resampler_push(&down, (float)sin(6.283185307179586 * hz * i / 64000), samples);
            for (unsigned j = 0; j < n; ++j) {
                ++down_count;
                if (down_count > 24000) energy += (double)samples[j] * samples[j];
                float output[2]; up_count += resampler_push(&up, samples[j], output);
            }
        }
        double rms = sqrt(energy / 24000);
        if (down_count != 48000 || up_count != 64000) return 1;
        if (test ? rms > 0.007 : (rms < 0.70 || rms > 0.72)) return 1;
    }
    return 0;
}

void microphone_effects_apply(microphone_effects *e, microphone_gain_t *gain, int16_t *pcm, unsigned count) {
    if (!e || (!e->settings.isolation && !e->settings.low_cut_hz && !e->settings.compressor && e->low_cut_mix <= 0)) {
        microphone_gain_apply(gain, pcm, count); return;
    }
    for (unsigned i = 0; i < count; ++i) {
        int32_t raw = pcm[i];
        uint32_t magnitude = raw < 0 ? (uint32_t)-raw : (uint32_t)raw;
        if (magnitude > gain->peak_input) gain->peak_input = magnitude;
        float sample = (float)raw;
        if (e->settings.isolation) sample = isolate(e, sample);
        if (e->settings.low_cut_hz || e->low_cut_mix > 0) {
            double filtered = e->b0 * sample + e->b1 * e->x1 + e->b2 * e->x2
                - e->a1 * e->y1 - e->a2 * e->y2;
            e->x2 = e->x1; e->x1 = sample; e->y2 = e->y1; e->y1 = filtered;
            float target = e->settings.low_cut_hz ? 1.0f : 0.0f;
            float step = 1.0f / MICROPHONE_GAIN_RAMP_SAMPLES;
            if (e->low_cut_mix < target) e->low_cut_mix = fminf(target, e->low_cut_mix + step);
            else if (e->low_cut_mix > target) e->low_cut_mix = fmaxf(target, e->low_cut_mix - step);
            sample += e->low_cut_mix * ((float)filtered - sample);
        }
        // Boost stays floating point until after compression, so clipping is
        // not irreversibly introduced before the compressor can act.
        sample *= microphone_gain_next(gain);
        if (e->settings.compressor) {
            float level = fabsf(sample);
            float coefficient = level > e->detector ? e->attack : e->release;
            e->detector = coefficient * e->detector + (1 - coefficient) * level;
            float target = e->detector > e->threshold ?
                powf(e->threshold / e->detector, 1 - 1.0f / e->settings.ratio) : 1;
            coefficient = target < e->compression_gain ? e->attack : e->release;
            e->compression_gain = coefficient * e->compression_gain + (1 - coefficient) * target;
            sample *= e->compression_gain;
        }
        pcm[i] = microphone_gain_store(gain, sample);
    }
}
