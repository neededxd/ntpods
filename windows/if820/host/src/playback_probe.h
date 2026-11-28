// SPDX-License-Identifier: GPL-3.0-only
#ifndef NTPODS_PLAYBACK_PROBE_H
#define NTPODS_PLAYBACK_PROBE_H
#include <stdint.h>

// Diagnostic marker: 63 maximal-length signs, bit 62 first, identical stereo.
// Each sign lasts 16 frames so Windows mixing/filtering cannot erase a bit.
// The Python probe emits +/-512; detection tolerates gain and edge smoothing.
#define PLAYBACK_PROBE_SYMBOLS 63u
#define PLAYBACK_PROBE_MATCH_SYMBOLS 57u
#define PLAYBACK_PROBE_SYMBOL_FRAMES 16u
#define PLAYBACK_PROBE_MARKER_FRAMES (PLAYBACK_PROBE_SYMBOLS * PLAYBACK_PROBE_SYMBOL_FRAMES)
#define PLAYBACK_PROBE_MARKER_BITS UINT64_C(0x7e08629e8e4b766a)

// Call on one audio-processing thread, never from the USB reader. Indices must
// describe the admitted PCM in the same domain at receive and encoder ingestion.
// Reset on discontinuities; synthetic/silence slots use UINT64_MAX.
void playback_probe_reset(void);
void playback_probe_receive(const int16_t *interleaved, uint32_t frames, uint64_t start_sample);
void playback_probe_encode(uint64_t start_sample, uint32_t frames);
int playback_probe_self_test(void);
#endif
