// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 han-um
//
// AAC-ELD decoder for the AirPods hi-res mic stream.
//
// Wraps fdk-aac's aacDecoder_* API: TT_MP4_RAW transport, mono, configured
// with the fixed 4-byte AudioSpecificConfig from librepods. Decoded PCM
// is amplified on the host and sent over the bridge to the USB mic endpoint.
//

#ifndef AACP_MIC_DEC_H
#define AACP_MIC_DEC_H

#include <stdint.h>
#include <stdbool.h>
#include "../microphone_effects.h"

// Open + configure the decoder. MUST be called from plain thread context at
// boot (main()) — never from a BTstack/async callback; the bulk mallocs hang
// there (see aacp_mic_dec.c). Idempotent; the instance persists forever.
bool aacp_mic_dec_init(void);

// True if the decoder was successfully opened at boot.
bool aacp_mic_dec_ready(void);

// Software microphone boost, 0..24 dB. The requested target persists across
// microphone sessions and changes smoothly over 10 ms during live capture.
// Called on the BTstack thread, including before connecting to the AirPods.
bool aacp_mic_set_gain_db(unsigned db);
unsigned aacp_mic_gain_db(void);
bool aacp_mic_set_effects(const microphone_effects_settings *settings);
microphone_effects_settings aacp_mic_effects(void);

// Decode one AAC-ELD access unit. Updates internal statistics.
// Returns true on a successfully decoded frame.
bool aacp_mic_dec_decode(const uint8_t *au, uint16_t len);

// Emit cumulative decode/clipping counters and interval PCM peaks. Peaks are
// cleared after reporting. Called from the mic stats timer in btstack_aacp.c.
void aacp_mic_dec_report(void);

// Reset cumulative statistics (called on mic START).
void aacp_mic_dec_reset_stats(void);

// Retained compatibility stub; host delivery uses audio_bridge_send directly.
uint32_t aacp_mic_pcm_read(int16_t *dst, uint32_t n);

// Drop any buffered samples (called on mic START for a clean session).
void aacp_mic_pcm_reset(void);

#endif // AACP_MIC_DEC_H
