// SPDX-License-Identifier: GPL-3.0-only
#ifndef NTPODS_MICROPHONE_EFFECTS_H
#define NTPODS_MICROPHONE_EFFECTS_H
#include "microphone_gain.h"

typedef struct {
    unsigned low_cut_hz;
    bool compressor;
    int threshold_db;
    unsigned ratio;
    bool isolation;
} microphone_effects_settings;

#define MICROPHONE_EFFECTS_DEFAULTS { 0, false, -18, 4, false }
#define MICROPHONE_SAMPLE_RATE 64000u

typedef struct microphone_effects microphone_effects;
static inline bool microphone_effects_valid(const microphone_effects_settings *s) {
    return s && s->low_cut_hz <= 300 && s->threshold_db >= -40 &&
        s->threshold_db <= 0 && s->ratio >= 1 && s->ratio <= 10;
}
microphone_effects *microphone_effects_create(void);
void microphone_effects_destroy(microphone_effects *effects);
bool microphone_effects_set(microphone_effects *effects, const microphone_effects_settings *settings);
microphone_effects_settings microphone_effects_get(const microphone_effects *effects);
// Clear signal history while retaining the user's selection. No callback allocations.
void microphone_effects_reset(microphone_effects *effects);
// Same number of samples in/out. All-off delegates to the original gain path,
// including its exact unity bypass. Processing uses the real 64 kHz mic clock.
void microphone_effects_apply(microphone_effects *effects, microphone_gain_t *gain,
                              int16_t *pcm, unsigned count);
int microphone_effects_self_test(void);
int microphone_effects_resampler_self_test(void);
#endif
