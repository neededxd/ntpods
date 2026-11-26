// SPDX-License-Identifier: GPL-3.0-only
#ifndef NTPODS_HEART_RATE_H
#define NTPODS_HEART_RATE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef bool (*heart_rate_send_fn)(const uint8_t *data, uint16_t size);
typedef struct {
    bool enabled;
    int bpm, confidence, age_ms;
    const char *state;
} heart_rate_status;

// All calls belong to the BTstack run-loop thread. No sample is persisted.
void heart_rate_init(heart_rate_send_fn send);
void heart_rate_set_enabled(bool enabled);
void heart_rate_set_connected(bool connected, uint32_t now);
void heart_rate_poll(uint32_t now);
void heart_rate_receive(const uint8_t *data, size_t size, uint32_t now);
heart_rate_status heart_rate_get_status(uint32_t now);
int heart_rate_self_test(void);
#endif
