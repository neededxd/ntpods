// SPDX-License-Identifier: MIT
#ifndef NTPODS_BRIDGE_H
#define NTPODS_BRIDGE_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
enum { FRAME_PLAYBACK=1, FRAME_MIC=2, FRAME_STATE=3, FRAME_GET_STATE=4, FRAME_STATS=6,
       FRAME_GAIN_CONTROL=7, FRAME_GAIN_STATUS=8 };
#define FRAME_MAX_PAYLOAD 4096
bool bridge_send(uint8_t type, const void *payload, uint16_t length);
void bridge_state_changed(void);
void audio_send_pending(void);
void audio_receive_mic(const uint8_t *data, uint16_t length);
void audio_reset(void);
void audio_reset_configuration(void);
void audio_set_gain_bypass(bool enabled);
void audio_state(uint8_t state[4]);
void audio_stats(uint32_t *underrun, uint32_t *playback_drop, uint32_t *mic_drop);
#endif
