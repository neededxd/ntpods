// SPDX-License-Identifier: GPL-3.0-only
#include "microphone_effects.h"
#include "ntpods_protocol.h"
#include <Windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "Microphone effects regression failed at line %d: %s\n", __LINE__, #condition); \
    return 1; } } while (0)

static double tone_rms(microphone_effects *e, double hz, unsigned duration) {
    microphone_gain_t gain = MICROPHONE_GAIN_INITIALIZER;
    double energy = 0;
    microphone_effects_reset(e);
    for (unsigned base = 0; base < duration; base += 480) {
        int16_t pcm[480]; unsigned count = duration - base < 480 ? duration - base : 480;
        for (unsigned j = 0; j < count; ++j)
            pcm[j] = (int16_t)(10000 * sin(6.283185307179586 * hz * (base + j) / MICROPHONE_SAMPLE_RATE));
        microphone_effects_apply(e, &gain, pcm, count);
        for (unsigned j = 0; j < count; ++j)
            if (base + j >= duration / 2) energy += (double)pcm[j] * pcm[j];
    }
    return sqrt(energy / (duration / 2));
}

static bool same_settings(microphone_effects_settings a, microphone_effects_settings b) {
    return a.low_cut_hz == b.low_cut_hz && a.compressor == b.compressor &&
        a.threshold_db == b.threshold_db && a.ratio == b.ratio && a.isolation == b.isolation;
}

int microphone_effects_self_test(void) {
    CHECK(microphone_effects_resampler_self_test() == 0);
    ntpods_command command;
    const char *valid = "{\"cmd\":\"mic_effects\",\"low_cut_hz\":120,\"compressor\":true,\"threshold_db\":-18,\"ratio\":4,\"isolation\":true,\"id\":4294967295}";
    CHECK(ntpods_parse_command(valid, &command) && command.kind == NTPODS_MIC_EFFECTS &&
        command.mic_effects.low_cut_hz == 120 && command.mic_effects.compressor &&
        command.mic_effects.threshold_db == -18 && command.mic_effects.ratio == 4 &&
        command.mic_effects.isolation && command.have_id && command.id == UINT32_MAX);
    const char *invalid[] = {
        "{\"cmd\":\"mic_effects\"}",
        "{\"cmd\":\"mic_effects\",\"low_cut_hz\":0,\"compressor\":false,\"threshold_db\":-18,\"ratio\":4}",
        "{\"cmd\":\"mic_effects\",\"low_cut_hz\":0,\"compressor\":false,\"threshold_db\":-18,\"ratio\":4,\"isolation\":false,\"db\":6}",
        "{\"cmd\":\"mic_effects\",\"low_cut_hz\":0,\"compressor\":false,\"threshold_db\":-18,\"ratio\":4,\"isolation\":false,\"ratio\":4}",
        "{\"cmd\":\"status\",\"low_cut_hz\":0,\"compressor\":false,\"threshold_db\":-18,\"ratio\":4,\"isolation\":false}"
    };
    for (unsigned i = 0; i < sizeof(invalid)/sizeof(invalid[0]); ++i)
        CHECK(!ntpods_parse_command(invalid[i], &command));
    const char *bad_values[][5] = {
        {"-1","false","-18","4","false"}, {"301","false","-18","4","false"},
        {"01","false","-18","4","false"}, {"0","1","-18","4","false"},
        {"0","false","-41","4","false"}, {"0","false","1","4","false"},
        {"0","false","-18.0","4","false"}, {"0","false","-18e0","4","false"},
        {"0","false","-18","0","false"}, {"0","false","-18","11","false"},
        {"0","false","-18","-1","false"}, {"0","false","-18","4","0"},
        {"0","false","-18446744073709551616","4","false"}
    };
    for (unsigned i = 0; i < sizeof(bad_values)/sizeof(bad_values[0]); ++i) {
        char json[512];
        snprintf(json, sizeof(json), "{\"cmd\":\"mic_effects\",\"low_cut_hz\":%s,\"compressor\":%s,\"threshold_db\":%s,\"ratio\":%s,\"isolation\":%s}",
            bad_values[i][0],bad_values[i][1],bad_values[i][2],bad_values[i][3],bad_values[i][4]);
        CHECK(!ntpods_parse_command(json, &command));
    }

    microphone_effects *e = microphone_effects_create(), *split = microphone_effects_create();
    CHECK(e && split);
    microphone_effects_settings s = MICROPHONE_EFFECTS_DEFAULTS;
    CHECK(same_settings(microphone_effects_get(e), s));
    microphone_gain_t gain = MICROPHONE_GAIN_INITIALIZER;
    // Every int16 value must remain bit-exact with default settings.
    for (int32_t sample = -32768; sample <= 32767; ++sample) {
        int16_t pcm = (int16_t)sample;
        microphone_effects_apply(e, &gain, &pcm, 1);
        CHECK(pcm == sample);
    }
    CHECK(!gain.clipped_samples);
    s.low_cut_hz = 301;
    CHECK(!microphone_effects_set(e, &s)); s.low_cut_hz = 0;
    CHECK(same_settings(microphone_effects_get(e), s));
    s.threshold_db = -41; CHECK(!microphone_effects_set(e, &s)); s.threshold_db = -18;
    s.ratio = 0; CHECK(!microphone_effects_set(e, &s)); s.ratio = 4;
    CHECK(same_settings(microphone_effects_get(e), s));

    // 12 dB/octave low-cut at the real USB clock, with a transparent voice band.
    s.low_cut_hz = 120; CHECK(microphone_effects_set(e, &s));
    double bass = tone_rms(e, 30, 128000), voice = tone_rms(e, 1000, 128000);
    CHECK(bass < 500 && voice > 7000 && voice < 7100);
    s.low_cut_hz = 1; CHECK(microphone_effects_set(e, &s)); microphone_effects_reset(e);
    int16_t block[640];
    for (unsigned frame = 0; frame < 300; ++frame) {
        for (unsigned j = 0; j < 640; ++j) block[j] = 10000;
        microphone_effects_apply(e, &gain, block, 640);
    }
    CHECK(abs(block[639]) < 2); // 1 Hz cutoff must really reject DC in three seconds.
    s.low_cut_hz = 0; CHECK(microphone_effects_set(e, &s));
    for (unsigned frame = 0; frame < 2; ++frame) {
        for (unsigned j = 0; j < 640; ++j) block[j] = 10000;
        microphone_effects_apply(e, &gain, block, 640);
    }
    CHECK(block[639] == 10000); // bypass transition returns to exact original samples

    // Compressor acts on boosted floats before saturation. Its steady state
    // transfer is threshold + (input dB - threshold)/ratio, no auto makeup gain.
    s.compressor = true; CHECK(microphone_effects_set(e, &s)); microphone_effects_reset(e);
    gain = (microphone_gain_t)MICROPHONE_GAIN_INITIALIZER;
    CHECK(microphone_gain_set_db(&gain, 24)); microphone_gain_reset_stream(&gain);
    for (unsigned frame = 0; frame < 200; ++frame) {
        for (unsigned j = 0; j < 640; ++j) block[j] = 10000;
        microphone_effects_apply(e, &gain, block, 640);
    }
    double threshold = 32768 * pow(10, -18.0/20);
    double expected = threshold * pow(10000 * pow(10, 24.0/20) / threshold, 0.25);
    CHECK(fabs(block[639] - expected) < expected * 0.01 && block[639] < 12000);
    s.ratio = 1; CHECK(microphone_effects_set(e, &s)); microphone_effects_reset(e);
    gain = (microphone_gain_t)MICROPHONE_GAIN_INITIALIZER;
    for (int32_t sample = -32768; sample <= 32767; ++sample) {
        int16_t pcm = (int16_t)sample; microphone_effects_apply(e, &gain, &pcm, 1); CHECK(pcm == sample);
    }

    // Real RNNoise model: three seconds of deterministic broadband noise.
    // Compare 480-sample AAC deliveries with arbitrary chunking, including
    // one-sample and non-frame-aligned calls and repeated configuration replay.
    enum { SAMPLES = 192000 };
    int16_t *whole = malloc(SAMPLES * sizeof(*whole)), *chunks = malloc(SAMPLES * sizeof(*chunks));
    CHECK(whole && chunks);
    uint32_t random = 0x13579bdf; double input_energy = 0, output_energy = 0;
    for (unsigned i = 0; i < SAMPLES; ++i) {
        random = random * 1664525u + 1013904223u;
        whole[i] = chunks[i] = (int16_t)(((int)(random >> 16) - 32768) / 8);
        if (i >= 64000) input_energy += (double)whole[i] * whole[i];
    }
    s = (microphone_effects_settings)MICROPHONE_EFFECTS_DEFAULTS; s.isolation = true;
    CHECK(microphone_effects_set(e, &s) && microphone_effects_set(split, &s));
    microphone_effects_reset(e); microphone_effects_reset(split);
    gain = (microphone_gain_t)MICROPHONE_GAIN_INITIALIZER;
    microphone_gain_t split_gain = MICROPHONE_GAIN_INITIALIZER;
    LARGE_INTEGER start, end, frequency; QueryPerformanceFrequency(&frequency); QueryPerformanceCounter(&start);
    for (unsigned i = 0; i < SAMPLES; i += 480) microphone_effects_apply(e, &gain, whole + i, 480);
    QueryPerformanceCounter(&end);
    double processing_ms = 1000.0 * (end.QuadPart - start.QuadPart) / frequency.QuadPart;
    const unsigned sizes[] = {1, 17, 641, 480, 333};
    for (unsigned i = 0, chunk = 0; i < SAMPLES; ++chunk) {
        unsigned count = sizes[chunk % 5]; if (count > SAMPLES - i) count = SAMPLES - i;
        CHECK(microphone_effects_set(split, &s));
        microphone_effects_apply(split, &split_gain, chunks + i, count); i += count;
    }
    CHECK(!memcmp(whole, chunks, SAMPLES * sizeof(*whole)));
    for (unsigned i = 64000; i < SAMPLES; ++i) output_energy += (double)whole[i] * whole[i];
    double reduction_db = 10 * log10(output_energy / input_energy);
    CHECK(reduction_db < -6 && !gain.clipped_samples && !split_gain.clipped_samples);
    // Time the complete enabled pipeline in the actual 480-sample AAC callback
    // size. Report timing rather than imposing a flaky scheduler deadline.
    s.low_cut_hz = 120; s.compressor = true;
    CHECK(microphone_effects_set(e, &s)); microphone_effects_reset(e);
    CHECK(microphone_gain_set_db(&gain, 12)); microphone_gain_reset_stream(&gain);
    for (unsigned i = 0; i < SAMPLES; ++i) {
        double phase = 6.283185307179586 * 200 * i / MICROPHONE_SAMPLE_RATE;
        random = random * 1664525u + 1013904223u;
        chunks[i] = (int16_t)(7000 * (sin(phase) + 0.4 * sin(phase * 2) + 0.25 * sin(phase * 5))
            + ((int)(random >> 16) - 32768) / 32);
    }
    double maximum_ms = 0;
    QueryPerformanceCounter(&start);
    for (unsigned i = 0; i < SAMPLES; i += 480) {
        LARGE_INTEGER before, after; QueryPerformanceCounter(&before);
        microphone_effects_apply(e, &gain, chunks + i, 480);
        QueryPerformanceCounter(&after);
        double elapsed = 1000.0 * (after.QuadPart - before.QuadPart) / frequency.QuadPart;
        if (elapsed > maximum_ms) maximum_ms = elapsed;
    }
    QueryPerformanceCounter(&end);
    double complete_ms = 1000.0 * (end.QuadPart - start.QuadPart) / frequency.QuadPart;
    // Restore unity/isolation-only for the lifecycle checks below.
    gain = (microphone_gain_t)MICROPHONE_GAIN_INITIALIZER;
    s.low_cut_hz = 0; s.compressor = false; CHECK(microphone_effects_set(e, &s));
    // Stream reset discards denoiser/resampler histories but retains selection.
    for (unsigned repeat = 0; repeat < 100; ++repeat) microphone_effects_reset(e);
    CHECK(same_settings(microphone_effects_get(e), s));
    memset(whole, 0, 6400 * sizeof(*whole)); microphone_effects_apply(e, &gain, whole, 6400);
    for (unsigned i = 0; i < 6400; ++i) CHECK(whole[i] == 0);
    s.isolation = false; CHECK(microphone_effects_set(e, &s));
    for (unsigned i = 0; i < 6400; ++i) whole[i] = chunks[i] = (int16_t)(i - 3200);
    microphone_effects_apply(e, &gain, whole, 6400);
    CHECK(!memcmp(whole, chunks, 6400 * sizeof(*whole)));
    printf("Microphone effects: bypass/filter/compressor/RNNoise/reset/chunking PASS; noise %.1f dB; 3 s processed in %.1f ms (%.2f ms/10 ms frame)\n",
        reduction_db, processing_ms, processing_ms / 300);
    printf("Microphone complete pipeline: 3 s in %.1f ms; %.3f ms average / %.3f ms maximum per 7.5 ms AAC callback; resampler clocks/anti-alias PASS\n",
        complete_ms, complete_ms / (SAMPLES / 480), maximum_ms);
    free(whole); free(chunks); microphone_effects_destroy(e); microphone_effects_destroy(split);
    return 0;
}
