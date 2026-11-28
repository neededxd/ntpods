#ifndef NTPODS_AUDIO_BRIDGE_H
#define NTPODS_AUDIO_BRIDGE_H
#include <stdint.h>
#include <stdbool.h>
#define NTPODS_FRAME_MAX 4096
typedef struct {uint8_t type, flags; uint16_t size; uint32_t sequence; uint8_t data[NTPODS_FRAME_MAX];} bridge_frame;
// Reader-side PCM observations, independent of how often the Bluetooth thread
// drains the queue. A frame means one stereo pair (four wire bytes). Counters
// reset on open; generation distinguishes consecutive opens in this process.
typedef struct {
    uint64_t received_frames, received_qpc, now_qpc, qpc_frequency;
    uint64_t rx_evictions, playback_evicted_frames, playback_discarded_frames;
    // Sequence numbers cover all valid incoming wire frames, including controls.
    // Missing packets counts forward gaps only; duplicate/backward values are
    // counted as gap events without guessing how much PCM was lost.
    uint64_t sequence_gap_events, missing_packets;
    uint32_t generation, queued_frames, queued_high_water_frames;
    uint32_t oldest_queued_age_ms;
} audio_bridge_playback_stats_t;
bool audio_bridge_open(const char *port);
void audio_bridge_close(void);
bool audio_bridge_pop(bridge_frame *frame);
bool audio_bridge_send(uint8_t type, const void *data, uint16_t size);
bool audio_bridge_alive(void);
void audio_bridge_reset_mic(void);
uint32_t audio_bridge_discard_playback(void);
// Returns a coherent snapshot while initialized, even before the first PCM.
// received_qpc and oldest_queued_age_ms are zero if no corresponding PCM exists.
bool audio_bridge_get_playback_stats(audio_bridge_playback_stats_t *stats);
int audio_bridge_self_test(void);
#endif
