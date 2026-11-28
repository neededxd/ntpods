// SPDX-License-Identifier: GPL-3.0-only
#include "microphone_gain.h"
#include "ntpods_protocol.h"
#include <stdio.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "Microphone gain regression failed at line %d: %s\n", __LINE__, #condition); \
    return 1; } } while (0)

int microphone_gain_self_test(void) {
    ntpods_command command;
    CHECK(ntpods_parse_command("{\"cmd\":\"mic_gain\",\"db\":0}", &command) && command.kind == NTPODS_MIC_GAIN && command.mic_gain_db == 0);
    CHECK(ntpods_parse_command("{\"db\":24,\"cmd\":\"mic_gain\",\"id\":4294967295}", &command) && command.kind == NTPODS_MIC_GAIN && command.mic_gain_db == 24 && command.id == UINT32_MAX);
    const char *invalid[] = {
        "{\"cmd\":\"mic_gain\",\"db\":25}", "{\"cmd\":\"mic_gain\",\"db\":-1}",
        "{\"cmd\":\"mic_gain\",\"db\":6.5}", "{\"cmd\":\"mic_gain\",\"db\":6e0}",
        "{\"cmd\":\"mic_gain\",\"db\":\"6\"}", "{\"cmd\":\"mic_gain\",\"db\":06}",
        "{\"cmd\":\"mic_gain\",\"db\":true}", "{\"cmd\":\"mic_gain\"}",
        "{\"cmd\":\"mic_gain\",\"db\":6,\"db\":12}", "{\"cmd\":\"volume\",\"db\":6}",
        "{\"cmd\":\"mic_gain\",\"volume\":6}", "{\"cmd\":\"mic_gain\",\"db\":6,\"enabled\":true}"
    };
    for (unsigned i = 0; i < sizeof(invalid)/sizeof(invalid[0]); ++i) CHECK(!ntpods_parse_command(invalid[i], &command));
    microphone_gain_t gain = MICROPHONE_GAIN_INITIALIZER;
    // Unity must preserve every possible 16-bit microphone sample exactly.
    for (int32_t sample = -32768; sample <= 32767; ++sample) {
        int16_t pcm = (int16_t)sample;
        microphone_gain_apply(&gain, &pcm, 1);
        CHECK(pcm == sample);
    }
    CHECK(gain.clipped_samples == 0 && gain.peak_input == 32768 && gain.peak_output == 32768);
    const unsigned levels[] = { 6, 12, 24 };
    const int16_t expected[] = { 1995, 3981, 15849 };
    for (unsigned i = 0; i < 3; ++i) {
        CHECK(microphone_gain_set_db(&gain, levels[i]));
        microphone_gain_reset_stream(&gain);
        microphone_gain_reset_statistics(&gain);
        int16_t pcm[] = { 1000, -1000, 0 };
        microphone_gain_apply(&gain, pcm, 3);
        CHECK(pcm[0] == expected[i] && pcm[1] == -expected[i] && pcm[2] == 0);
        CHECK(gain.peak_input == 1000 && gain.peak_output == (uint32_t)expected[i] && !gain.clipped_samples);
    }
    int16_t extremes[] = { 32767, -32768, 3000, -3000, 0 };
    microphone_gain_apply(&gain, extremes, 5);
    CHECK(extremes[0] == 32767 && extremes[1] == -32768 && extremes[2] == 32767 && extremes[3] == -32768 && !extremes[4]);
    CHECK(gain.clipped_samples == 4);
    microphone_gain_t before_invalid = gain;
    CHECK(!microphone_gain_set_db(&gain, 25) && !microphone_gain_set_db(&gain, UINT32_MAX));
    CHECK(memcmp(&gain, &before_invalid, sizeof(gain)) == 0);

    gain = (microphone_gain_t)MICROPHONE_GAIN_INITIALIZER;
    CHECK(microphone_gain_set_db(&gain, 24));
    microphone_gain_t split = gain;
    int16_t whole[640], chunks[640];
    for (unsigned i = 0; i < 640; ++i) whole[i] = chunks[i] = 1000;
    microphone_gain_apply(&gain, whole, 640);
    microphone_gain_apply(&split, chunks, 480);
    CHECK(split.ramp_remaining == 160);
    CHECK(microphone_gain_set_db(&split, 24) && split.ramp_remaining == 160);
    microphone_gain_apply(&split, chunks + 480, 160);
    CHECK(memcmp(whole, chunks, sizeof(whole)) == 0 && !gain.ramp_remaining && !split.ramp_remaining);
    CHECK(whole[0] > 1000 && whole[0] < 1030 && whole[639] == 15849);
    for (unsigned i = 1; i < 640; ++i) CHECK(whole[i] >= whole[i-1] && whole[i] - whole[i-1] <= 24);
    CHECK(microphone_gain_set_db(&gain, 0));
    int16_t down[640]; for (unsigned i = 0; i < 640; ++i) down[i] = 1000;
    microphone_gain_apply(&gain, down, 640);
    CHECK(down[0] < 15849 && down[0] > 15800 && down[639] == 1000);
    for (unsigned i = 1; i < 640; ++i) CHECK(down[i] <= down[i-1] && down[i-1] - down[i] <= 24);

    // A command arriving mid-ramp continues from the present gain. Resetting
    // microphone transport restores the selected target, not the unity default.
    CHECK(microphone_gain_set_db(&gain, 24));
    int16_t small[80] = {0}; microphone_gain_apply(&gain, small, 80);
    float current = gain.current;
    CHECK(microphone_gain_set_db(&gain, 6) && gain.current == current);
    microphone_gain_reset_stream(&gain);
    CHECK(gain.db == 6 && gain.current == gain.target && !gain.ramp_remaining);
    microphone_gain_reset_statistics(&gain);
    int16_t silence[960] = {0}; microphone_gain_apply(&gain, silence, 960);
    for (unsigned i = 0; i < 960; ++i) CHECK(silence[i] == 0);
    CHECK(!gain.peak_input && !gain.peak_output && !gain.clipped_samples);
    puts("Microphone gain: exact unity, dB scaling, saturation, 10 ms ramps/chunking, persistence and invalid limits: PASS");
    return 0;
}
