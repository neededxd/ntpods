// SPDX-License-Identifier: GPL-3.0-only
// NTPods Pico: bounded control protocol and AirPods telemetry parsing.
#ifndef NTPODS_PROTOCOL_H
#define NTPODS_PROTOCOL_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "microphone_effects.h"

typedef enum {
    NTPODS_INVALID, NTPODS_STATUS, NTPODS_ANC, NTPODS_PAIR, NTPODS_RECONNECT, NTPODS_HEART_RATE,
    NTPODS_RAW_SEND, NTPODS_MIC_MODE, NTPODS_DISCONNECT, NTPODS_VOLUME_SYNC, NTPODS_VOLUME,
    NTPODS_REPAIR_PAIRING, NTPODS_MIC_GAIN, NTPODS_MIC_EFFECTS
} ntpods_command_kind;
#define NTPODS_CONTROL_MAX 4092
#define NTPODS_COMMAND_MAX 8448
typedef struct {
    ntpods_command_kind kind;
    uint8_t mode, volume, mic_gain_db;
    microphone_effects_settings mic_effects;
    bool enabled, automatic, manual, att, have_id, have_volume;
    uint32_t id;
    uint16_t size;
    uint8_t data[NTPODS_CONTROL_MAX];
} ntpods_command;
typedef struct { int left, right, case_level, anc; } ntpods_telemetry;

// Deliberately accepts a small JSON command schema, not arbitrary JSON values.
// Unknown/duplicate keys, escaped strings, invalid modes and trailing data fail.
bool ntpods_parse_command(const char *line, ntpods_command *command);
void ntpods_reset_telemetry(ntpods_telemetry *state);
void ntpods_update_telemetry(ntpods_telemetry *state, const uint8_t *data, size_t size);
#endif
