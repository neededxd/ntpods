#ifndef NTPODS_AUDIO_BRIDGE_H
#define NTPODS_AUDIO_BRIDGE_H
#include <stdint.h>
#include <stdbool.h>
#define NTPODS_FRAME_MAX 4096
typedef struct {uint8_t type, flags; uint16_t size; uint32_t sequence; uint8_t data[NTPODS_FRAME_MAX];} bridge_frame;
bool audio_bridge_open(const char *port);
void audio_bridge_close(void);
bool audio_bridge_pop(bridge_frame *frame);
bool audio_bridge_send(uint8_t type, const void *data, uint16_t size);
bool audio_bridge_alive(void);
void audio_bridge_reset_mic(void);
uint32_t audio_bridge_discard_playback(void);
int audio_bridge_self_test(void);
#endif
