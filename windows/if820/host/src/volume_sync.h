// SPDX-License-Identifier: GPL-3.0-only
#ifndef NTPODS_VOLUME_SYNC_H
#define NTPODS_VOLUME_SYNC_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// All entry points run on the Bluetooth run loop. SET responses carry no
// transaction label, so the module permits only one outstanding transaction.
typedef struct {
    uint8_t (*set_remote)(uint8_t volume);
    bool (*set_profile)(uint8_t mode, uint32_t nonce);
    void (*phase_changed)(void);
    void (*event)(const char *origin, uint8_t volume, uint32_t epoch,
                  uint32_t sequence, const char *phase, bool muted);
    void (*pcm_boundary)(void);
} volume_sync_ops;
void volume_sync_init(const volume_sync_ops *ops);
bool volume_sync_request(bool enabled, uint8_t volume, uint32_t now);
bool volume_sync_set(uint8_t volume, uint32_t now);
bool volume_sync_renew(uint32_t now);
bool volume_sync_playback_allowed(void);
void volume_sync_local_set(uint8_t volume, uint32_t now);
void volume_sync_connected(uint32_t now);
void volume_sync_disconnected(uint32_t now);
void volume_sync_pause(bool paused, uint32_t now);
void volume_sync_response(bool accepted, uint8_t volume, uint32_t now);
void volume_sync_notification(uint8_t volume, bool changed, uint32_t now);
void volume_sync_profile_status(const uint8_t *data, size_t size, uint32_t now);
void volume_sync_poll(uint32_t now);
const char *volume_sync_phase(void);
uint32_t volume_sync_epoch(void);
uint32_t volume_sync_sequence(void);
int volume_sync_confirmed(void);
uint8_t volume_sync_desired(void);
bool volume_sync_muted(void);
#endif
