/*
 * Copyright (C) 2016 BlueKitchen GmbH
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. Neither the name of the copyright holders nor the names of
 *    contributors may be used to endorse or promote products derived
 *    from this software without specific prior written permission.
 * 4. Any redistribution, use, or modification is done solely for
 *    personal benefit and not for any commercial purpose or for
 *    monetary gain.
 *
 * THIS SOFTWARE IS PROVIDED BY BLUEKITCHEN GMBH AND CONTRIBUTORS
 * ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS
 * FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL MATTHIAS
 * RINGWALD OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING,
 * BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS
 * OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED
 * AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
 * OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF
 * THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 *
 * Please inquire about commercial licensing options at 
 * contact@bluekitchen-gmbh.com
 *
 */


/*
 * 
*/

#include <stdint.h>
#include <stdio.h>
#include <malloc.h>
#include <math.h>
#include <string.h>
#include "btstack.h"
#include "btstack_avdtp_source.h"
#include "pico/multicore.h"
#include "pico/util/queue.h"

#include "btstack_hci.h"
#include "btstack_aacp.h"
#include "../att_bridge.h"
#include "../stream_recovery.h"
#include "../media_send_wait.h"
#include "../playback_recovery.h"
#include "../playback_clock.h"
#include "../playback_probe.h"
#include "../aaceld_packetizer.h"
#include "../volume_sync.h"
#include "../external_control.h"
#include "../audio_bridge.h"
#include "classic/device_id_server.h"

#include "../pico_w_led.h"

#define HAVE_AAC_FDK

#define HAVE_LDAC_ENCODER
#include <ldacBT.h>

#define A2DP_CODEC_VENDOR_ID_SONY 0x12d
#define A2DP_SONY_CODEC_LDAC 0xaa

#define A2DP_CODEC_VENDOR_ID_APPLE 0x004C
#define A2DP_APPLE_CODEC_AAC_ELD 0x8001


#include <aacenc_lib.h>
#include <aacdecoder_lib.h>


#define A2DP_CODEC_VENDOR_ID_FRAUNHOFER 0x08A9
#define A2DP_FRAUNHOFER_CODEC_LC3PLUS 0x0001

#define AVDTP_MAX_SEP_NUM 10
#define AVDTP_MAX_MEDIA_CODEC_CONFIG_LEN 16
#define AVDTP_MAX_MEDIA_CODEC_CAPABILITES_EVENT_LEN 100

#define VOLUME_REDUCTION 2

typedef struct {
    // bitmaps
    uint8_t sampling_frequency_bitmap;
    uint8_t channel_mode_bitmap;
    uint8_t block_length_bitmap;
    uint8_t subbands_bitmap;
    uint8_t allocation_method_bitmap;
    uint8_t min_bitpool_value;
    uint8_t max_bitpool_value;
} media_codec_information_sbc_t;

typedef struct {
    int reconfigure;
    int num_channels;
    int sampling_frequency;
    int block_length;
    int subbands;
    int min_bitpool_value;
    int max_bitpool_value;

    int channel_mode;
    int allocation_method;
} avdtp_media_codec_configuration_sbc_t;


typedef struct {
    int reconfigure;
    int channel_mode;
    int num_channels;
    int num_samples;
    int sampling_frequency;
} avdtp_media_codec_configuration_ldac_t;


#ifdef HAVE_BTSTACK_STDIN

#endif

typedef struct {
    uint16_t avdtp_cid;
    uint8_t  local_seid;
    uint8_t  remote_seid;
    uint16_t avrcp_cid;

    uint32_t time_audio_data_sent; // ms
    uint32_t acc_num_missed_samples;
    uint32_t samples_ready;
    btstack_timer_source_t audio_timer;
    uint8_t  streaming;
    int      max_media_payload_size;

    uint32_t rtp_timestamp;


    uint8_t  codec_storage[1500];  // 3 AAC-ELD frames: 3*~400 = 1200 + margin
    uint16_t codec_storage_count;
    uint8_t  codec_ready_to_send;
    uint16_t codec_num_frames;
    uint8_t volume;
}  a2dp_media_sending_context_t;


#ifdef HAVE_LDAC_ENCODER
HANDLE_LDAC_BT handleLDAC;
#endif


#ifdef HAVE_AAC_FDK
static HANDLE_AACENCODER handleAAC;
static AACENC_InfoStruct aacinf;
#endif

static a2dp_media_sending_context_t media_tracker;

static int current_sample_rate = 48000;

static uint8_t sdp_avdtp_source_service_buffer[150];

static uint16_t     num_remote_seps;
static uint16_t     cur_num_remote_seps;

static uint8_t cur_capability = 0;
static bool is_streaming = false;
static uint8_t cur_codec = 0;

static void avrcp_packet_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size);
static void avrcp_target_packet_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size);
static void avrcp_controller_packet_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size);

typedef struct {
    uint8_t track_id[8];
    uint32_t song_length_ms;
    avrcp_playback_status_t status;
    uint32_t song_position_ms; // 0xFFFFFFFF if not supported
} avrcp_play_status_info_t;


avrcp_track_t tracks[] = {
    {{0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02}, 2, "USB Audio", "Pico", "wasdwasd0105", "vivid", 12345},
};

avrcp_play_status_info_t play_info;

static uint8_t sdp_avrcp_target_service_buffer[200];
static uint8_t sdp_avrcp_controller_service_buffer[200];


static uint16_t                  media_codec_config_len;
static uint8_t                   media_codec_config_data[AVDTP_MAX_MEDIA_CODEC_CONFIG_LEN];

// Per-report-window levels of the interleaved stereo PCM handed to AAC-ELD.
// These describe encoder input, not playback measured inside either earbud.
typedef struct {
    uint64_t frames, real_frames, squares[2];
    unsigned peak[2];
} playback_signal_t;

static void playback_signal_observe(playback_signal_t *signal, const int16_t *pcm,
                                    unsigned frames, unsigned real_frames) {
    signal->frames += frames;
    signal->real_frames += real_frames;
    for (unsigned i = 0; i < frames; ++i) {
        int left = pcm[i * 2], right = pcm[i * 2 + 1];
        unsigned left_peak = (unsigned)(left < 0 ? -left : left);
        unsigned right_peak = (unsigned)(right < 0 ? -right : right);
        signal->squares[0] += (uint32_t)(left * left);
        signal->squares[1] += (uint32_t)(right * right);
        if (left_peak > signal->peak[0]) signal->peak[0] = left_peak;
        if (right_peak > signal->peak[1]) signal->peak[1] = right_peak;
    }
}

static unsigned playback_signal_rms(const playback_signal_t *signal, unsigned channel) {
    return signal->frames ? (unsigned)sqrt((double)signal->squares[channel] / (double)signal->frames) : 0;
}

static struct {
    avdtp_sep_t  sep;
    bool have_media_codec_apabilities;
    uint8_t                  media_codec_event[AVDTP_MAX_MEDIA_CODEC_CAPABILITES_EVENT_LEN];
    uint32_t                 vendor_id;
    uint32_t                 codec_id;
} remote_seps[AVDTP_MAX_SEP_NUM];
static uint8_t selected_remote_sep_index;

static struct {
    avdtp_stream_endpoint_t * local_stream_endpoint;
    uint32_t sampling_frequency;
}  sc;


// setup stream endpoints

avdtp_stream_endpoint_t * stream_endpoint_sbc;
avdtp_stream_endpoint_t * stream_endpoint_ldac;
avdtp_stream_endpoint_t * stream_endpoint_aac;
avdtp_stream_endpoint_t * stream_endpoint_aaceld;


static btstack_sbc_encoder_state_t sbc_encoder_state;
static uint8_t is_cmd_triggered_localy = 0;

static bool a2dp_is_connected_flag = false;

static bool finish_scan_avdtp_codec = false;

static uint8_t audio_timer_interval = 5;

// on pico 2w the max stable aac bit rate under 512 simples without vbr is around 220000
static uint8_t aac_audio_timer_interval = 12;
static uint16_t acc_num_simples = 1024;
static int max_aac_bit_rate = 220000;
static int aac_bit_rate = 192000;


static const uint8_t media_sbc_codec_capabilities[] = {
    0xFF,//(AVDTP_SBC_44100 << 4) | AVDTP_SBC_STEREO,
    0xFF,//(AVDTP_SBC_BLOCK_LENGTH_16 << 4) | (AVDTP_SBC_SUBBANDS_8 << 2) | AVDTP_SBC_ALLOCATION_METHOD_LOUDNESS,
    2, 53
};


static uint8_t media_ldac_codec_capabilities[] = {
        0x2D, 0x1, 0x0, 0x0,
        0xAA, 0,
        0x30,  // 0x20 (44100) | 0x10 (48000)
        0x01,
        0x1
};

#ifdef HAVE_AAC_FDK
static uint8_t media_aac_codec_capabilities[] = {
        0xF0,
        0xFF,
        0xFC,
        0x80,
        0,
        0
};

typedef struct {
    int reconfigure;
    int sampling_frequency_bitmap;
    int object_type_bitmap;
    int bit_rate;
    int channels_bitmap;
    int vbr;
} avdtp_media_codec_capabilities_aac_t;

#endif

// Apple AAC-ELD vendor codec capabilities (vendor_id=0x004C, codec_id=0x8001)
// Format: vendor_id(4 LE) + codec_id(2 LE) + obj_type(2) + freq+ch(2) + rsvd(1) + vbr+bitrate(3)
static uint8_t media_aaceld_codec_capabilities[] = {
        0x4C, 0x00, 0x00, 0x00,   // vendor_id = 0x004C (Apple)
        0x01, 0x80,                // codec_id  = 0x8001
        0x00, 0x80,                // object_type = 0x0080 (AAC-ELD)
        0x00, 0x8C,                // freq bitmap 0x008 (48kHz) + channels 0xC (mono+stereo)
        0x00,                      // reserved
        0x83, 0xE8, 0x00           // VBR=1, bitrate=256000
};

// configurations for local stream endpoints
static uint8_t local_stream_endpoint_sbc_media_codec_configuration[4];
static uint8_t local_stream_endpoint_ldac_media_codec_configuration[9];
static uint8_t local_stream_endpoint_aaceld_media_codec_configuration[14];
static avdtp_media_codec_configuration_ldac_t ldac_configuration;

#ifdef HAVE_AAC_FDK
static uint8_t local_stream_endpoint_aac_media_codec_configuration[6];
#endif

bool get_a2dp_connected_flag(){
    return a2dp_is_connected_flag;
}

static int a2dp_sample_rate(void){
    return current_sample_rate;
}

static void configure_sample_rate(int sampling_frequency){
    switch (sampling_frequency){
        case AVDTP_SBC_48000:
            current_sample_rate = 48000;
            break;
        case AVDTP_SBC_44100:
            current_sample_rate = 44100;
            break;
        case AVDTP_SBC_32000:
            current_sample_rate = 32000;
            break;
        case AVDTP_SBC_16000:
            current_sample_rate = 16000;
            break;
        default:
            break;
    }

    media_tracker.codec_storage_count = 0;
    media_tracker.samples_ready = 0;
}

static const char * codec_name_for_type(avdtp_media_codec_type_t codec_type){
    switch (codec_type){
        case AVDTP_CODEC_SBC:            return "SBC";
        case AVDTP_CODEC_MPEG_1_2_AUDIO: return "MPEG_1_2_AUDIO";
        case AVDTP_CODEC_MPEG_2_4_AAC:   return "MPEG_2_4_AAC";
        case AVDTP_CODEC_ATRAC_FAMILY:   return "ATRAC_FAMILY";
        case AVDTP_CODEC_NON_A2DP:       return "NON_A2DP/Vendor";
        default:                         return "Unknown";
    }
}

static struct {
    uint64_t received, consumed, dropped, underrun, priming;
    uint64_t paused_discarded, start_discarded, bridge_start_discarded;
    uint32_t sent, send_errors, timer_gap_max, report_at, report_until;
    uint32_t send_wait_max, debt_peak_frames;
    playback_signal_t signal;
} playback_stats;
static media_send_wait_t media_send_wait;
// Recovery backoff survives queue resets and Bluetooth reconnection.
static playback_recovery_t automatic_recovery;
static bool automatic_recovery_boundary = true;
static bool automatic_disconnect_pending;
static hci_con_handle_t automatic_disconnect_handle;
static uint32_t automatic_disconnect_at;
static uint32_t automatic_host_gap_ms;
typedef struct {
    uint64_t local_dropped, bridge_dropped, underrun;
    uint32_t generation;
    bool initialized;
} automatic_recovery_input_t;
static automatic_recovery_input_t automatic_input;
// Indirection allows the same send-completion path to be exercised without
// Bluetooth hardware by --self-test; normal operation uses BTstack directly.
static uint32_t (*media_clock_ms)(void) = btstack_run_loop_get_time_ms;
static uint8_t (*media_send_rtp)(uint16_t, uint8_t, uint8_t, uint32_t, uint8_t *, uint16_t) =
    a2dp_source_stream_send_media_payload_rtp;
// FDK reports a maximum of 1536 bytes for a stereo AAC-ELD access unit. Encode
// separately from the RTP payload: a guessed average size is not an MTU bound.
static uint8_t aaceld_pending_unit[1536];
static uint16_t aaceld_pending_size;
static unsigned aaceld_frames_per_packet = 1;
static uint8_t media_last_send_status;
static bool media_send_failure_reported;
static void aaceld_pending_reset(void) { aaceld_pending_size = 0; }

static bool send_media_payload(uint8_t *payload, uint16_t length){
    uint8_t status = media_send_rtp(media_tracker.avdtp_cid,
        media_tracker.local_seid, 0, media_tracker.rtp_timestamp, payload, length);
    if (status != ERROR_CODE_SUCCESS){
        playback_stats.send_errors++;
        if (!media_send_failure_reported || media_last_send_status != status) {
            external_control_diagnostic("Media send failed: status=0x%02x payload=%u limit=%d", status,
                length, avdtp_max_media_payload_size(media_tracker.avdtp_cid, media_tracker.local_seid));
        }
        media_last_send_status = status;
        media_send_failure_reported = true;
        return false;
    }
    if (media_send_wait.reported) {
        external_control_diagnostic("Media send resumed after %ums; queued packet preserved",
            (uint32_t)(media_clock_ms() - media_send_wait.started_at));
    }
    media_send_wait_reset(&media_send_wait);
    media_last_send_status = ERROR_CODE_SUCCESS;
    media_send_failure_reported = false;
    playback_stats.sent++;
    return true;
}

static void a2dp_demo_send_media_packet_sbc(void){
    int num_bytes_in_frame = btstack_sbc_encoder_sbc_buffer_length();
    int bytes_in_storage = media_tracker.codec_storage_count;
    uint8_t num_sbc_frames = bytes_in_storage / num_bytes_in_frame;
    // Prepend SBC Header
    media_tracker.codec_storage[0] = num_sbc_frames;  // (fragmentation << 7) | (starting_packet << 6) | (last_packet << 5) | num_frames;
    if (!send_media_payload(media_tracker.codec_storage, bytes_in_storage + 1)) return;



    // update rtp_timestamp
    unsigned int num_audio_samples_per_sbc_buffer = btstack_sbc_encoder_num_audio_frames();

    media_tracker.rtp_timestamp += num_sbc_frames * num_audio_samples_per_sbc_buffer;

    media_tracker.codec_storage_count = 0;
    media_tracker.codec_ready_to_send = 0;
}


static void a2dp_demo_send_media_packet_aac(void) {
    uint8_t num_frames = 1;

    if (!send_media_payload(media_tracker.codec_storage, media_tracker.codec_storage_count)) return;

    //media_tracker.rtp_timestamp += aacinf.frameLength;
    media_tracker.rtp_timestamp += acc_num_simples;

    media_tracker.codec_storage_count = 0;
    media_tracker.codec_ready_to_send = 0;
    media_tracker.codec_num_frames = 0;

}

static uint8_t aaceld_debug_count = 0;

static void a2dp_demo_send_media_packet_aaceld(void) {
    // Debug: print first few packets
    // if (aaceld_debug_count < 5) {
    //     printf("AAC-ELD TX: %d bytes, %d frames, ts=%u, first 8: ",
    //            media_tracker.codec_storage_count, media_tracker.codec_num_frames,
    //            (unsigned)media_tracker.rtp_timestamp);
    //     for (int k = 0; k < 8 && k < media_tracker.codec_storage_count; k++) {
    //         printf("%02x ", media_tracker.codec_storage[k]);
    //     }
    //     printf("\n");
    //     aaceld_debug_count++;
    // }

    if (!send_media_payload(media_tracker.codec_storage, media_tracker.codec_storage_count)) return;

    // RTP timestamp: sample-count based (same as standard A2DP)
    uint16_t frames_sent = (media_tracker.codec_num_frames > 0) ? media_tracker.codec_num_frames : 1;
    media_tracker.rtp_timestamp += frames_sent * acc_num_simples;

    media_tracker.codec_storage_count = 0;
    media_tracker.codec_ready_to_send = 0;
    media_tracker.codec_num_frames = 0;
}

static void a2dp_demo_send_media_packet_ldac(void) {

    uint8_t num_frames = media_tracker.codec_num_frames;
    media_tracker.codec_storage[0] = num_frames; // frames in first byte

    if (!send_media_payload(media_tracker.codec_storage, media_tracker.codec_storage_count)) return;
    media_tracker.rtp_timestamp += num_frames * LDACBT_ENC_LSU;

    media_tracker.codec_storage_count = 0;
    media_tracker.codec_ready_to_send = 0;
    media_tracker.codec_num_frames = 0;
}


static uint32_t get_vendor_id(const uint8_t *codec_info) {
    uint32_t vendor_id = 0;
    vendor_id |= codec_info[0];
    vendor_id |= codec_info[1] << 8;
    vendor_id |= codec_info[2] << 16;
    vendor_id |= codec_info[3] << 24;
    return vendor_id;
}

static uint16_t get_codec_id(const uint8_t *codec_info) {
    uint16_t codec_id = 0;
    codec_id |= codec_info[4];
    codec_id |= codec_info[5] << 8;
    return codec_id;
}

static void a2dp_demo_send_media_packet(void) {
    adtvp_media_codec_capabilities_t local_cap;
    switch (remote_seps[selected_remote_sep_index].sep.capabilities.media_codec.media_codec_type){
        case AVDTP_CODEC_SBC:
            a2dp_demo_send_media_packet_sbc();
            break;

        case AVDTP_CODEC_MPEG_2_4_AAC:
            a2dp_demo_send_media_packet_aac();
            break;

        case AVDTP_CODEC_NON_A2DP:
            local_cap = sc.local_stream_endpoint->sep.capabilities.media_codec;
            uint32_t local_vendor_id = get_vendor_id(local_cap.media_codec_information);
            uint16_t local_codec_id = get_codec_id(local_cap.media_codec_information);
            if (local_vendor_id == A2DP_CODEC_VENDOR_ID_SONY && local_codec_id == A2DP_SONY_CODEC_LDAC)
                a2dp_demo_send_media_packet_ldac();
            else if (local_vendor_id == A2DP_CODEC_VENDOR_ID_APPLE && local_codec_id == A2DP_APPLE_CODEC_AAC_ELD)
                a2dp_demo_send_media_packet_aaceld();
            break;
        default:
            // TODO:
            printf("Send media payload for %s not implemented yet\n", codec_name_for_type(sc.local_stream_endpoint->media_codec_type));
            break;
    }
}



// --- Slot queue audio buffer ---
typedef struct {
    int16_t data[AUDIO_SLOT_MAX_INT16];
    uint64_t input_frame_start;
    uint16_t input_frames;
} audio_slot_t;

static audio_slot_t slot_pool[AUDIO_SLOT_COUNT_MAX];
static queue_t free_queue;
static queue_t ready_queue;
static uint8_t active_slot_count = AUDIO_SLOT_COUNT_SBC; // current queue depth

// USB-side filling state (written only from Core 0)
static uint8_t  filling_slot_idx;
static uint16_t filling_offset    = 0;
static bool     filling_slot_valid = false;
static uint16_t slot_frame_int16  = AUDIO_SLOT_MAX_INT16; // set per codec

static bool is_usb_streaming = false;
static bool playback_priming = true;
static playback_clock_t playback_clock;
static audio_bridge_playback_stats_t playback_bridge_stats;
static bool playback_clock_initialized;
static bool playback_clock_rebase;
static bool playback_clock_frozen;
static uint32_t playback_clock_freeze_until;
static uint64_t playback_clipped_frames;
static uint64_t playback_input_position;
static unsigned playback_target_ms = AUDIO_PLAYBACK_PREFILL_MS;
static uint32_t playback_usb_drops;
static bool playback_usb_drops_seen;
static bool have_ldac_codec_capabilities = false;
static bool have_aaceld_codec_capabilities = false;
bd_addr_t cur_active_device;

// --- AAC-ELD Core 1 encoder infrastructure ---
#define ENCODED_FRAME_MAX_SIZE 500
#define ENCODED_FRAME_QUEUE_DEPTH 8

typedef struct {
    uint8_t  data[ENCODED_FRAME_MAX_SIZE];  // Apple header + raw AU
    uint16_t length;
} encoded_frame_t;

static encoded_frame_t encoded_frame_pool[ENCODED_FRAME_QUEUE_DEPTH];
static queue_t encoded_free_queue;   // Core 1 gets empty frames from here
static queue_t encoded_ready_queue;  // Core 1 pushes encoded frames here, Core 0 pops

static volatile bool core1_encoder_active = false;
static volatile uint32_t core1_encode_count = 0;  // debug: frames encoded by Core 1
static volatile uint32_t core1_state = 0;          // debug: 0=idle, 1=active, 2=got_raw, 3=got_enc, 4=encoding, 5=encoded
static uint16_t aaceld_frame_sequence = 1;  // used by Core 1 only
bool finish_setup_aac = false;
bool allow_switch_slot = true;

// Media may only run after an accepted START on the current endpoint.
static stream_recovery_t stream_recovery;

static void a2dp_demo_timer_start(a2dp_media_sending_context_t * context);

static bool media_endpoint_is_streaming(const a2dp_media_sending_context_t *context) {
    avdtp_stream_endpoint_t *endpoint = avdtp_get_stream_endpoint_for_seid(context->local_seid);
    return endpoint != NULL && endpoint == sc.local_stream_endpoint &&
        endpoint->connection != NULL && endpoint->connection->avdtp_cid == context->avdtp_cid &&
        endpoint->l2cap_media_cid != 0 && endpoint->state == AVDTP_STREAM_ENDPOINT_STREAMING;
}

static bool media_event_is_current(uint16_t avdtp_cid, uint8_t local_seid) {
    return avdtp_cid == media_tracker.avdtp_cid && local_seid == media_tracker.local_seid;
}

static uint32_t playback_queued_frames(void) {
    return queue_get_level(&ready_queue) * (slot_frame_int16 / 2)
        + (filling_slot_valid ? filling_offset / 2 : 0);
}

// This can run before the BTstack clock is initialized in offline tests.
static void playback_timeline_reset(void) {
    automatic_recovery_boundary = true;
    automatic_host_gap_ms = 0;
    playback_clock_initialized = false;
    playback_clock_rebase = false;
    playback_input_position = 0;
    playback_clock_freeze_until = 0;
    playback_clock_frozen = false;
    memset(&playback_bridge_stats, 0, sizeof(playback_bridge_stats));
    playback_probe_reset();
}

void audio_playback_usb_loss_counter(uint32_t drops) {
    if (playback_usb_drops_seen && drops != playback_usb_drops) playback_clock_rebase = true;
    playback_usb_drops = drops;
    playback_usb_drops_seen = true;
}

static uint64_t playback_sample_allowance(uint32_t now, uint32_t elapsed) {
    audio_bridge_playback_stats_t observed = {0};
    bool bridge_ready = audio_bridge_get_playback_stats(&observed);
    if (!playback_clock_initialized) {
        playback_clock_reset(&playback_clock, now - elapsed, a2dp_sample_rate(),
            a2dp_sample_rate() * playback_target_ms / 1000);
        playback_bridge_stats = observed;
        playback_clock_initialized = true;
    }
    bool loss = bridge_ready && (observed.generation != playback_bridge_stats.generation ||
        observed.received_frames < playback_bridge_stats.received_frames ||
        observed.rx_evictions != playback_bridge_stats.rx_evictions ||
        observed.playback_discarded_frames != playback_bridge_stats.playback_discarded_frames ||
        observed.sequence_gap_events != playback_bridge_stats.sequence_gap_events);
    if (loss || playback_clock_rebase) {
        // Exclude the damaged interval. Keep accumulated fractional pacing;
        // ordinary packet jitter must not repeatedly erase the rate window.
        playback_clock_discontinuity(&playback_clock, now - elapsed, !loss);
        playback_clock_freeze_until = now + 1000;
        playback_clock_frozen = true;
        playback_clock_rebase = false;
    } else if (bridge_ready && observed.received_frames > playback_bridge_stats.received_frames &&
               observed.qpc_frequency && observed.now_qpc >= observed.received_qpc) {
        uint64_t age_ticks = observed.now_qpc - observed.received_qpc;
        uint64_t age_ms = age_ticks / observed.qpc_frequency * 1000u +
            age_ticks % observed.qpc_frequency * 1000u / observed.qpc_frequency;
        if (age_ms < 1000) {
            playback_clock_observe_input(&playback_clock, now - (uint32_t)age_ms,
                observed.received_frames - playback_bridge_stats.received_frames);
        }
    }
    playback_bridge_stats = observed;
    playback_clock_set_target(&playback_clock, a2dp_sample_rate() * playback_target_ms / 1000);
    if (playback_clock_frozen && (int32_t)(now - playback_clock_freeze_until) >= 0) playback_clock_frozen = false;
    bool congested = media_send_wait.active && now - media_send_wait.started_at >= 100;
    bool learning = bridge_ready && is_usb_streaming && !playback_priming && !congested &&
        !playback_clock_frozen;
    return playback_clock_tick(&playback_clock, now,
        playback_queued_frames() + observed.queued_frames, learning);
}

void audio_slot_queue_init(void) {
    playback_timeline_reset();
    playback_target_ms = cur_codec == 4 ? AUDIO_PLAYBACK_PREFILL_MS : 60u;
    active_slot_count = AUDIO_SLOT_COUNT_SBC;  // default
    queue_init(&free_queue,  sizeof(uint8_t), AUDIO_SLOT_COUNT_MAX);
    queue_init(&ready_queue, sizeof(uint8_t), AUDIO_SLOT_COUNT_MAX);
    for (uint8_t i = 0; i < active_slot_count; i++) {
        queue_try_add(&free_queue, &i);
    }
    filling_slot_valid = false;
    filling_offset = 0;
}

void audio_slot_queue_configure_with_count(uint16_t samples_per_slot, uint8_t slot_count) {
    // Drain both queues
    uint8_t idx;
    while (queue_try_remove(&ready_queue, &idx)) {}
    while (queue_try_remove(&free_queue, &idx)) {}
    // Return filling slot if any
    if (filling_slot_valid) {
        filling_slot_valid = false;
    }
    filling_offset = 0;
    slot_frame_int16 = samples_per_slot * 2; // stereo
    active_slot_count = (slot_count <= AUDIO_SLOT_COUNT_MAX) ? slot_count : AUDIO_SLOT_COUNT_MAX;
    // Repopulate free queue with new count
    for (uint8_t i = 0; i < active_slot_count; i++) {
        queue_try_add(&free_queue, &i);
    }
    printf("Slot queue: %d slots x %d samples\n", active_slot_count, samples_per_slot);
}

void audio_slot_queue_configure(uint16_t samples_per_slot) {
    audio_slot_queue_configure_with_count(samples_per_slot, active_slot_count);
}

// The serial profile ACK separates PCM from the old and new gain modes.
// Drop local buffered audio at this boundary; never reset RTP sequence/clock.
void audio_playback_gain_boundary(void){
    audio_slot_queue_configure(slot_frame_int16/2);
    media_tracker.samples_ready=0;
    media_tracker.codec_num_frames=0;
    media_tracker.codec_storage_count=0;
    media_tracker.codec_ready_to_send=0;
    media_send_wait_reset(&media_send_wait);
    aaceld_pending_reset();
    playback_priming=true;
    playback_timeline_reset();
}

// A new accepted Bluetooth START must begin with current PCM. Buffering while
// negotiation or recovery is paused otherwise fills all 240 ms and leaves that
// delay in place indefinitely. Repeated START notifications are not boundaries.
static bool audio_playback_prepare_start(bool already_streaming){
    if (already_streaming) return false;
    playback_target_ms = cur_codec == 4 ? AUDIO_PLAYBACK_PREFILL_MS : 60u;
    playback_timeline_reset();
    uint32_t buffered = queue_get_level(&ready_queue) * (slot_frame_int16 / 2)
                      + (filling_slot_valid ? filling_offset / 2 : 0);
    uint32_t bridge_buffered = audio_bridge_discard_playback();
    playback_stats.start_discarded += buffered;
    playback_stats.bridge_start_discarded += bridge_buffered;
    printf("[PLAY] start boundary: queued_discard=%u bridge_discard=%u prefill=%ums\n", buffered, bridge_buffered, playback_target_ms);
    external_control_diagnostic("PLAY start boundary: queued_discard=%u bridge_discard=%u prefill=%ums", buffered, bridge_buffered, playback_target_ms);
    audio_slot_queue_configure(slot_frame_int16 / 2);
    playback_priming = true;
    aaceld_pending_reset();
    media_send_wait_reset(&media_send_wait);
    return true;
}

void audio_slot_push_samples(const int16_t *src, uint16_t stereo_pair_count) {
    playback_stats.received += stereo_pair_count;
    if (!is_streaming){
        playback_stats.paused_discarded += stereo_pair_count;
        return;
    }
    uint16_t remaining = stereo_pair_count * 2; // total int16_t values
    uint16_t src_offset = 0;

    while (remaining > 0) {
        // Acquire a filling slot if we don't have one
        if (!filling_slot_valid) {
            if (!queue_try_remove(&free_queue, &filling_slot_idx)) {
                playback_stats.dropped += remaining / 2;
                playback_clock_rebase = true;
                playback_input_position += remaining / 2;
                return; // no free slots, drop samples
            }
            filling_slot_valid = true;
            filling_offset = 0;
            slot_pool[filling_slot_idx].input_frame_start = playback_input_position;
            slot_pool[filling_slot_idx].input_frames = 0;
        }

        // Copy as much as fits into the current slot
        uint16_t space = slot_frame_int16 - filling_offset;
        uint16_t to_copy = (remaining < space) ? remaining : space;
        memcpy(&slot_pool[filling_slot_idx].data[filling_offset],
               &src[src_offset], to_copy * sizeof(int16_t));
        playback_probe_receive(&src[src_offset], to_copy / 2, playback_input_position);
        playback_input_position += to_copy / 2;
        slot_pool[filling_slot_idx].input_frames += to_copy / 2;
        filling_offset += to_copy;
        src_offset += to_copy;
        remaining -= to_copy;

        // If slot is full, push to ready queue
        if (filling_offset >= slot_frame_int16) {
            if (!queue_try_add(&ready_queue, &filling_slot_idx)) {
                playback_stats.dropped += slot_frame_int16 / 2;
                playback_clock_rebase = true;
                // Ready queue full, return slot to free (drop data)
                queue_try_add(&free_queue, &filling_slot_idx);
            }
            filling_slot_valid = false;
            filling_offset = 0;
        }
    }
}

// BT-side helpers: pop a ready slot or get a silence slot
static bool audio_slot_pop(uint8_t *slot_idx) {
    unsigned frame_samples = slot_frame_int16 / 2;
    unsigned target_slots = ((unsigned)a2dp_sample_rate() * playback_target_ms / 1000 + frame_samples - 1) / frame_samples;
    if (target_slots >= active_slot_count) target_slots = active_slot_count - 1;
    if (!is_usb_streaming || queue_get_level(&ready_queue) >= target_slots) playback_priming = false;
    if (!playback_priming && queue_try_remove(&ready_queue, slot_idx)) {
        playback_stats.consumed += frame_samples;
        return true;
    }
    if (is_usb_streaming){
        if (playback_priming) playback_stats.priming += frame_samples;
        else {
            playback_stats.underrun += frame_samples;
            playback_priming = true;
            playback_clock_rebase = true;
            if (playback_target_ms < 60) {
                playback_target_ms += 10;
                external_control_diagnostic("PLAY jitter fallback: target_ms=%u after underrun", playback_target_ms);
            }
        }
    }
    // No data ready — produce silence
    if (queue_try_remove(&free_queue, slot_idx)) {
        memset(slot_pool[*slot_idx].data, 0, slot_frame_int16 * sizeof(int16_t));
        slot_pool[*slot_idx].input_frame_start = UINT64_MAX;
        slot_pool[*slot_idx].input_frames = 0;
        return true;
    }
    return false;
}

// Check if real audio data is available (not silence)
static bool audio_slot_has_data(void) {
    return queue_get_level(&ready_queue) > 0;
}

static void audio_slot_release(uint8_t slot_idx) {
    queue_try_add(&free_queue, &slot_idx);
}

int audio_slot_buffer_self_test(void){
    // Independent channels, signed full scale, fragmented input and synthetic
    // silence must produce unambiguous per-window encoder input measurements.
    const int16_t levels[] = {32767,0, -32768,0, 0,1000, 0,-1000};
    playback_signal_t signal = {0}, fragmented = {0};
    playback_signal_observe(&signal, levels, 4, 3);
    playback_signal_observe(&fragmented, levels, 2, 2);
    playback_signal_observe(&fragmented, levels + 4, 2, 1);
    btstack_assert(signal.frames == 4 && signal.real_frames == 3);
    btstack_assert(signal.squares[0] == UINT64_C(2147418113) && signal.squares[1] == 2000000);
    btstack_assert(signal.peak[0] == 32768 && signal.peak[1] == 1000);
    btstack_assert(playback_signal_rms(&signal, 0) == 23170 && playback_signal_rms(&signal, 1) == 707);
    btstack_assert(memcmp(&signal, &fragmented, sizeof(signal)) == 0);
    const int16_t silence[960] = {0};
    playback_signal_observe(&signal, silence, 480, 0);
    btstack_assert(signal.frames == 484 && signal.real_frames == 3 && signal.peak[0] == 32768);
    memset(&signal, 0, sizeof(signal));
    btstack_assert(playback_signal_rms(&signal, 0) == 0 && playback_signal_rms(&signal, 1) == 0);
    int16_t pcm[960];
    uint8_t slot;
    const unsigned prefill_frames = AUDIO_PLAYBACK_PREFILL_MS / 10;
    bool was_streaming = is_streaming, was_usb_streaming = is_usb_streaming;
    bool was_priming = playback_priming;
    int saved_codec = cur_codec;
    cur_codec = 4;
    audio_slot_queue_init();
    audio_slot_queue_configure_with_count(480, AUDIO_SLOT_COUNT_ELD);
    memset(&playback_stats, 0, sizeof(playback_stats));
    is_usb_streaming = true;
    is_streaming = false;
    memset(pcm, 0, sizeof(pcm));
    // USB may be playing throughout Bluetooth negotiation. Do not acquire the
    // complete 240 ms queue before the first accepted START.
    for(unsigned frame=0;frame<AUDIO_SLOT_COUNT_ELD+1;frame++) audio_slot_push_samples(pcm,480);
    btstack_assert(queue_get_level(&ready_queue)==0 && !filling_slot_valid);
    btstack_assert(playback_stats.received==(AUDIO_SLOT_COUNT_ELD+1)*480);
    btstack_assert(playback_stats.paused_discarded==playback_stats.received);
    btstack_assert(audio_playback_prepare_start(false) && playback_priming);
    is_streaming = true;
    memset(&playback_stats, 0, sizeof(playback_stats));
    // Prefill is an explicit threshold, independent of the 240 ms capacity.
    btstack_assert(prefill_frames >= 2 && prefill_frames <= 6);
    for (unsigned frame=1; frame<prefill_frames; frame++){
        for (unsigned i=0;i<960;i++) pcm[i]=(int16_t)frame;
        audio_slot_push_samples(pcm,480);
        btstack_assert(audio_slot_pop(&slot));
        btstack_assert(slot_pool[slot].data[0]==0 && queue_get_level(&ready_queue)==frame);
        audio_slot_release(slot);
    }
    for (unsigned i=0;i<960;i++) pcm[i]=(int16_t)prefill_frames;
    audio_slot_push_samples(pcm,480);
    // Burst arrival followed by paced removal preserves every stereo sample.
    for (unsigned frame=1;frame<=prefill_frames;frame++){
        btstack_assert(audio_slot_pop(&slot));
        for (unsigned i=0;i<960;i++) btstack_assert(slot_pool[slot].data[i]==frame);
        audio_slot_release(slot);
    }
    btstack_assert(playback_stats.received==prefill_frames*480 && playback_stats.consumed==prefill_frames*480);
    btstack_assert(playback_stats.dropped==0 && playback_stats.underrun==0);
    // A real underrun is counted once, then returns to the prefill state.
    btstack_assert(audio_slot_pop(&slot)); audio_slot_release(slot);
    btstack_assert(playback_stats.underrun==480 && playback_priming);
    btstack_assert(playback_target_ms == AUDIO_PLAYBACK_PREFILL_MS + 10);
    // Capacity remains bounded and reports discarded input explicitly.
    for(unsigned frame=0;frame<AUDIO_SLOT_COUNT_ELD+1;frame++) audio_slot_push_samples(pcm,480);
    btstack_assert(queue_get_level(&ready_queue)==AUDIO_SLOT_COUNT_ELD);
    btstack_assert(playback_stats.dropped==480);
    // An already-active START cannot erase buffered audio or re-prime it.
    playback_priming=false;
    btstack_assert(!audio_playback_prepare_start(true));
    btstack_assert(queue_get_level(&ready_queue)==AUDIO_SLOT_COUNT_ELD && !playback_priming);
    // Recovery discards the old full queue, then restores the same prefill and
    // capacity. The discard is separate from input overflow and underruns.
    is_streaming=false;
    btstack_assert(audio_playback_prepare_start(false));
    btstack_assert(queue_get_level(&ready_queue)==0 && !filling_slot_valid && playback_priming);
    btstack_assert(playback_stats.start_discarded==AUDIO_SLOT_COUNT_ELD*480);
    btstack_assert(playback_stats.dropped==480 && playback_stats.underrun==480);
    btstack_assert(active_slot_count==AUDIO_SLOT_COUNT_ELD);
    // A partial last frame must not leak across the same boundary.
    is_streaming=true;
    audio_slot_push_samples(pcm,240);
    btstack_assert(filling_slot_valid && filling_offset==480);
    is_streaming=false;
    btstack_assert(audio_playback_prepare_start(false));
    btstack_assert(!filling_slot_valid && filling_offset==0);
    btstack_assert(playback_stats.start_discarded==AUDIO_SLOT_COUNT_ELD*480+240);
    // The fresh stream keeps the same prefill and preserves the first new data.
    is_streaming=true;
    for(unsigned frame=1;frame<=prefill_frames;frame++){
        for(unsigned i=0;i<960;i++)pcm[i]=(int16_t)(frame+10);
        audio_slot_push_samples(pcm,480);
        btstack_assert(audio_slot_pop(&slot));
        btstack_assert(slot_pool[slot].data[0]==(frame<prefill_frames?0:11));
        audio_slot_release(slot);
    }
    is_usb_streaming=was_usb_streaming;
    is_streaming=was_streaming;
    playback_priming=was_priming;
    cur_codec=saved_codec;
    memset(&playback_stats,0,sizeof(playback_stats));
    audio_slot_queue_init();
    puts("Windows playback START boundaries, prefill, ordered PCM and bounded overflow: PASS");
    return 0;
}

// --- Core 1 AAC-ELD encoder ---

static void encoded_frame_queue_init(void) {
    queue_init(&encoded_free_queue,  sizeof(uint8_t), ENCODED_FRAME_QUEUE_DEPTH);
    queue_init(&encoded_ready_queue, sizeof(uint8_t), ENCODED_FRAME_QUEUE_DEPTH);
    for (uint8_t i = 0; i < ENCODED_FRAME_QUEUE_DEPTH; i++) {
        queue_try_add(&encoded_free_queue, &i);
    }
}

void core1_aaceld_encoder_loop(void) {
    // FDK-AAC encoder buffers
    AACENC_BufDesc in_buf = {0}, out_buf = {0};
    AACENC_InArgs  in_args = {0};
    AACENC_OutArgs out_args = {0};
    int in_identifier = IN_AUDIO_DATA;
    int in_size, in_elem_size = 2;
    int out_identifier = OUT_BITSTREAM_DATA;
    int out_size, out_elem_size = 1;
    void *in_ptr, *out_ptr;

    in_buf.numBufs           = 1;
    in_buf.bufs              = &in_ptr;
    in_buf.bufferIdentifiers = &in_identifier;
    in_buf.bufSizes          = &in_size;
    in_buf.bufElSizes        = &in_elem_size;

    out_buf.numBufs           = 1;
    out_buf.bufs              = &out_ptr;
    out_buf.bufferIdentifiers = &out_identifier;
    out_buf.bufSizes          = &out_size;
    out_buf.bufElSizes        = &out_elem_size;

    while (true) {
        if (!core1_encoder_active) {
            core1_state = 0;
            sleep_ms(1);
            continue;
        }
        core1_state = 1;

        // Get a raw audio slot (real data or silence)
        uint8_t raw_slot_idx;
        if (!audio_slot_pop(&raw_slot_idx)) {
            sleep_us(500);
            continue;
        }
        core1_state = 2;

        // Get an encoded frame slot
        uint8_t enc_idx;
        if (!queue_try_remove(&encoded_free_queue, &enc_idx)) {
            // No free encoded slots — drop raw data
            audio_slot_release(raw_slot_idx);
            sleep_us(500);
            continue;
        }
        core1_state = 3;

        // Encode with FDK-AAC
        unsigned int num_samples = acc_num_simples * aacinf.inputChannels;
        in_ptr               = slot_pool[raw_slot_idx].data;
        in_size              = num_samples * sizeof(int16_t);
        in_args.numInSamples = num_samples;

        // Leave 4 bytes at start for Apple header
        out_ptr  = &encoded_frame_pool[enc_idx].data[4];
        out_size = ENCODED_FRAME_MAX_SIZE - 4;

        core1_state = 4;
        AACENC_ERROR err = aacEncEncode(handleAAC, &in_buf, &out_buf, &in_args, &out_args);
        core1_state = 5;

        // Release raw slot immediately
        audio_slot_release(raw_slot_idx);

        if (err != AACENC_OK || out_args.numOutBytes == 0) {
            queue_try_add(&encoded_free_queue, &enc_idx);
            continue;
        }

        core1_encode_count++;

        // Prepend Apple AAC-ELD Size Header
        uint16_t seq = aaceld_frame_sequence;
        aaceld_frame_sequence = (aaceld_frame_sequence + 1) & 0x0FFF;
        uint16_t au_size = out_args.numOutBytes;
        encoded_frame_pool[enc_idx].data[0] = 0xB0 | ((seq >> 8) & 0x0F);
        encoded_frame_pool[enc_idx].data[1] = seq & 0xFF;
        encoded_frame_pool[enc_idx].data[2] = 0x10 | ((au_size >> 8) & 0x0F);
        encoded_frame_pool[enc_idx].data[3] = au_size & 0xFF;
        encoded_frame_pool[enc_idx].length = 4 + out_args.numOutBytes;

        // Push to ready queue for Core 0
        if (!queue_try_add(&encoded_ready_queue, &enc_idx)) {
            queue_try_add(&encoded_free_queue, &enc_idx);
        }
    }
}

bool check_is_streaming(){
    return is_streaming && stream_recovery_can_send(&stream_recovery, media_endpoint_is_streaming(&media_tracker));
}

void set_usb_streaming(bool flag){
    if (flag == is_usb_streaming) return;
    automatic_recovery_boundary = true;
    playback_clock_initialized = false;
    playback_probe_reset();
    if (flag){
        memset(&playback_stats, 0, sizeof(playback_stats));
        playback_stats.report_at = btstack_run_loop_get_time_ms();
        playback_priming = true;
    } else {
        playback_stats.report_until = btstack_run_loop_get_time_ms() + 1200;
        // Return the last partial codec frame so closing an app does not cut
        // the buffered tail off. Only the unused portion is padded with zero.
        if (filling_slot_valid){
            memset(slot_pool[filling_slot_idx].data + filling_offset, 0,
                   (slot_frame_int16 - filling_offset) * sizeof(int16_t));
            if (!queue_try_add(&ready_queue, &filling_slot_idx)) queue_try_add(&free_queue, &filling_slot_idx);
            filling_slot_valid = false;
            filling_offset = 0;
        }
    }
    is_usb_streaming = flag;
}

static void report_playback_statistics(uint32_t now){
    if (now - playback_stats.report_at < 1000) return;
    if (!is_usb_streaming && (int32_t)(playback_stats.report_until - now) <= 0) return;
    playback_stats.report_at = now;
    unsigned queued_ms = (unsigned)((queue_get_level(&ready_queue) * (slot_frame_int16 / 2)
                           + (filling_slot_valid ? filling_offset / 2 : 0)) * 1000u / a2dp_sample_rate());
    unsigned left_rms = playback_signal_rms(&playback_stats.signal, 0);
    unsigned right_rms = playback_signal_rms(&playback_stats.signal, 1);
    printf("[PLAY] input=%llu consumed=%llu drop=%llu underrun=%llu prefill=%llu queue=%u RTP=%u send_errors=%u timer_gap_max=%ums queued_ms=%u pcm_frames=%llu pcm_real=%llu rms=%u/%u peak=%u/%u\n",
           (unsigned long long)playback_stats.received, (unsigned long long)playback_stats.consumed,
           (unsigned long long)playback_stats.dropped, (unsigned long long)playback_stats.underrun,
           (unsigned long long)playback_stats.priming, queue_get_level(&ready_queue),
           playback_stats.sent, playback_stats.send_errors, playback_stats.timer_gap_max, queued_ms,
           (unsigned long long)playback_stats.signal.frames, (unsigned long long)playback_stats.signal.real_frames,
           left_rms, right_rms, playback_stats.signal.peak[0], playback_stats.signal.peak[1]);
    external_control_diagnostic("PLAY input=%llu consumed=%llu drop=%llu underrun=%llu queue=%u RTP=%u send_errors=%u timer_gap_max=%ums queued_ms=%u pcm_frames=%llu pcm_real=%llu rms=%u/%u peak=%u/%u",
           (unsigned long long)playback_stats.received,(unsigned long long)playback_stats.consumed,
           (unsigned long long)playback_stats.dropped,(unsigned long long)playback_stats.underrun,
           queue_get_level(&ready_queue),playback_stats.sent,playback_stats.send_errors,playback_stats.timer_gap_max,queued_ms,
           (unsigned long long)playback_stats.signal.frames, (unsigned long long)playback_stats.signal.real_frames,
           left_rms, right_rms, playback_stats.signal.peak[0], playback_stats.signal.peak[1]);
    memset(&playback_stats.signal, 0, sizeof(playback_stats.signal));
    // Separate intentional paused/start-boundary discards from overflow loss.
    // Bridge frames are discarded before received is incremented above.
    external_control_diagnostic("PLAY boundaries paused_drop=%llu start_drop=%llu bridge_start_drop=%llu",
        (unsigned long long)playback_stats.paused_discarded,
        (unsigned long long)playback_stats.start_discarded,
        (unsigned long long)playback_stats.bridge_start_discarded);
    if (cur_codec == 4 && playback_clock_initialized) {
        external_control_diagnostic("CLOCK input_ppm=%.2f applied_ppm=%.2f target_ms=%u bridge_ms=%u bridge_age_ms=%u rx_evictions=%llu bridge_lost_frames=%llu seq_gaps=%llu debt_clipped=%llu windows=%u learning=%u send_wait_max_ms=%u debt_peak_ms=%u",
            playback_clock.input_rate_ppb / 1000.0, playback_clock.applied_ppb / 1000.0,
            playback_target_ms, playback_bridge_stats.queued_frames / 48,
            playback_bridge_stats.oldest_queued_age_ms,
            (unsigned long long)playback_bridge_stats.rx_evictions,
            (unsigned long long)playback_bridge_stats.playback_evicted_frames,
            (unsigned long long)playback_bridge_stats.sequence_gap_events,
            (unsigned long long)playback_clipped_frames, playback_clock.qualified_windows, playback_clock.learning,
            playback_stats.send_wait_max, playback_stats.debt_peak_frames / 48);
    }
}

bool get_allow_switch_slot(){
    return allow_switch_slot;
}


static int fill_sbc_audio_buffer(a2dp_media_sending_context_t * context){
    int total_num_bytes_read = 0;
    unsigned int num_audio_samples_per_sbc_buffer = btstack_sbc_encoder_num_audio_frames();

    while (context->samples_ready >= num_audio_samples_per_sbc_buffer &&
           (context->max_media_payload_size - context->codec_storage_count) >= btstack_sbc_encoder_sbc_buffer_length()){

        uint8_t slot_idx;
        if (!audio_slot_pop(&slot_idx)) break;

        btstack_sbc_encoder_process_data(slot_pool[slot_idx].data);

        uint16_t sbc_frame_size = btstack_sbc_encoder_sbc_buffer_length();
        uint8_t * sbc_frame = btstack_sbc_encoder_sbc_buffer();

        total_num_bytes_read += num_audio_samples_per_sbc_buffer;

        memcpy(&context->codec_storage[1 + context->codec_storage_count], sbc_frame, sbc_frame_size);
        context->codec_storage_count += sbc_frame_size;
        context->samples_ready -= num_audio_samples_per_sbc_buffer;

        audio_slot_release(slot_idx);
    }

    return total_num_bytes_read;
}

static int a2dp_demo_fill_ldac_audio_buffer(a2dp_media_sending_context_t *context) {
    int          total_samples_read                = 0;
    unsigned int num_audio_samples_per_ldac_buffer = LDACBT_ENC_LSU;
    int          consumed;
    int          encoded = 0;
    int          frames;

    // reserve first byte for number of frames
    if (context->codec_storage_count == 0)
        context->codec_storage_count = 1;

    while (context->samples_ready >= num_audio_samples_per_ldac_buffer && encoded == 0) {

        uint8_t slot_idx;
        if (!audio_slot_pop(&slot_idx)) break;

        if (ldacBT_encode(handleLDAC, slot_pool[slot_idx].data, &consumed, &context->codec_storage[context->codec_storage_count], &encoded, &frames) != 0) {
            printf("LDAC encoding error: %d\n", ldacBT_get_error_code(handleLDAC));
        }
        consumed = consumed / (2 * ldac_configuration.num_channels);
        total_samples_read += consumed;
        context->codec_storage_count += encoded;
        context->codec_num_frames += frames;
        context->samples_ready -= consumed;

        audio_slot_release(slot_idx);
    }

    return total_samples_read;
}


#ifdef HAVE_AAC_FDK

static int fill_aac_audio_buffer(a2dp_media_sending_context_t *context) {
    int          total_samples_read               = 0;

    unsigned int num_audio_samples_per_aac_buffer = acc_num_simples;

    btstack_assert(num_audio_samples_per_aac_buffer <= AUDIO_SLOT_MAX_SAMPLES);

    unsigned required_samples = num_audio_samples_per_aac_buffer * aacinf.inputChannels;

    AACENC_BufDesc in_buf   = { 0 }, out_buf = { 0 };
    AACENC_InArgs  in_args  = { 0 };
    AACENC_OutArgs out_args = { 0 };
    int in_identifier = IN_AUDIO_DATA;
    int in_size, in_elem_size;
    int out_identifier = OUT_BITSTREAM_DATA;
    int out_size, out_elem_size;
    void *in_ptr, *out_ptr;

    in_elem_size             = 2;
    in_buf.numBufs           = 1;
    in_buf.bufs              = &in_ptr;
    in_buf.bufferIdentifiers = &in_identifier;
    in_buf.bufSizes          = &in_size;
    in_buf.bufElSizes        = &in_elem_size;

    out_elem_size             = 1;
    out_buf.numBufs           = 1;
    out_buf.bufs              = &out_ptr;
    out_buf.bufferIdentifiers = &out_identifier;
    out_buf.bufSizes          = &out_size;
    out_buf.bufElSizes        = &out_elem_size;

    // Append a previously encoded unit first. It was consumed from PCM exactly
    // once; carrying it must not encode it again or advance its sequence twice.
    if (cur_codec == 4 && aaceld_pending_size) {
        int appended = aaceld_append_access_unit(context->codec_storage, sizeof(context->codec_storage),
            &context->codec_storage_count, &context->codec_num_frames, &aaceld_frame_sequence,
            aaceld_pending_unit, aaceld_pending_size, (uint16_t)context->max_media_payload_size);
        if (appended == AACELD_APPEND_FULL) return 0;
        if (appended == AACELD_APPEND_INVALID) {
            external_control_diagnostic("AAC-ELD access unit too large: bytes=%u payload_limit=%d; reconnect required",
                aaceld_pending_size, context->max_media_payload_size);
            aaceld_pending_reset();
            return -1;
        }
        aaceld_pending_reset();
    }

    // AAC-ELD: Apple per-frame header (BTAudioHALPlugin adds "AAC-ELD Size Header")
    int aaceld_hdr_size = (cur_codec == 4) ? 4 : 0;

    // This threshold controls batching only. Actual access-unit bounds are
    // checked after encoding, and an unfitting unit is carried intact.
    int min_space = (cur_codec == 4) ? 400 : (aaceld_hdr_size + 50);
    while (context->samples_ready >= num_audio_samples_per_aac_buffer &&
           (cur_codec != 4 || context->codec_num_frames < aaceld_frames_per_packet) &&
           ((cur_codec == 4 && context->codec_storage_count == 0) ||
            (context->max_media_payload_size - context->codec_storage_count) > min_space)) {

        uint8_t slot_idx;
        if (!audio_slot_pop(&slot_idx)) break;

        int hdr_offset = context->codec_storage_count + aaceld_hdr_size;

        in_ptr               = slot_pool[slot_idx].data;
        in_size              = required_samples * sizeof(int16_t);
        in_args.numInSamples = required_samples;
        out_ptr              = cur_codec == 4 ? aaceld_pending_unit : &context->codec_storage[hdr_offset];
        out_size             = cur_codec == 4 ? sizeof(aaceld_pending_unit) : sizeof(context->codec_storage) - hdr_offset;
        out_buf.bufs         = &out_ptr;
        out_buf.bufSizes     = &out_size;
        AACENC_ERROR err;

        if (cur_codec == 4) {
            playback_probe_encode(slot_pool[slot_idx].input_frame_start, slot_pool[slot_idx].input_frames);
            playback_signal_observe(&playback_stats.signal, slot_pool[slot_idx].data,
                num_audio_samples_per_aac_buffer, slot_pool[slot_idx].input_frames);
        }
        if ((err = aacEncEncode(handleAAC, &in_buf, &out_buf, &in_args, &out_args)) != AACENC_OK) {
            printf("Error in AAC encoding %d, storage=%d/%d, out_size=%d\n",
                   err, context->codec_storage_count, (int)sizeof(context->codec_storage), out_size);
            audio_slot_release(slot_idx);
            if (cur_codec == 4) {
                external_control_diagnostic("AAC-ELD encode failed: status=0x%x; reconnect required", err);
                return -1;
            }
            break;
        }

        if (cur_codec != 4) {
            context->codec_storage_count += out_args.numOutBytes;
            context->codec_num_frames++;
        }

        total_samples_read += num_audio_samples_per_aac_buffer;
        context->samples_ready -= num_audio_samples_per_aac_buffer;

        audio_slot_release(slot_idx);

        if (cur_codec == 4 && out_args.numOutBytes > 0) {
            aaceld_pending_size = (uint16_t)out_args.numOutBytes;
            int appended = aaceld_append_access_unit(context->codec_storage, sizeof(context->codec_storage),
                &context->codec_storage_count, &context->codec_num_frames, &aaceld_frame_sequence,
                aaceld_pending_unit, aaceld_pending_size, (uint16_t)context->max_media_payload_size);
            if (appended == AACELD_APPEND_FULL) break;
            if (appended == AACELD_APPEND_INVALID) {
                external_control_diagnostic("AAC-ELD access unit too large: bytes=%u payload_limit=%d; reconnect required",
                    aaceld_pending_size, context->max_media_payload_size);
                aaceld_pending_reset();
                return -1;
            }
            aaceld_pending_reset();
        }

        // Send each encoded access unit promptly; keep codec quality unchanged.
        if (cur_codec == 4 && context->codec_num_frames >= aaceld_frames_per_packet) break;
    }
    return total_samples_read;
}

// Exercise the production fill/carry/pacing path against an independent FDK
// encoder, without starting Bluetooth or opening any device. The separate
// packetizer regression decodes the same class of deterministic access units.
void aaceld_test_make_pcm(unsigned n, uint32_t *random, int16_t pcm[960]);

typedef struct {
    double total[3][2], tone_1000[3][2], tone_3000[3][2];
    unsigned frames[3];
} stereo_fixture_energy_t;

static void stereo_fixture_pcm(unsigned frame, int16_t pcm[960]) {
    unsigned phase = frame / 100;
    for (unsigned i = 0; i < 480; ++i) {
        pcm[i * 2] = phase == 1 ? 0 : (int16_t)(12000 * sin(i * 6.283185307179586 / 48));
        pcm[i * 2 + 1] = phase == 0 ? 0 : (int16_t)(8000 * sin(i * 6.283185307179586 / 16));
    }
}

// Analyze the decoded production packet bytes. Phase-independent tone energy
// accommodates codec delay without accepting a channel swap, downmix or mute.
static bool stereo_fixture_receive(HANDLE_AACDECODER decoder, UCHAR *bytes, UINT size,
                                    unsigned frame, stereo_fixture_energy_t *energy) {
    UCHAR *data[] = {bytes}; UINT sizes[] = {size}, remaining = size;
    int16_t pcm[960];
    if (aacDecoder_Fill(decoder, data, sizes, &remaining) != AAC_DEC_OK || remaining ||
        aacDecoder_DecodeFrame(decoder, pcm, 960, 0) != AAC_DEC_OK) return false;
    CStreamInfo *info = aacDecoder_GetStreamInfo(decoder);
    if (!info || info->numChannels != 2 || info->sampleRate != 48000 || info->frameSize != 480) return false;
    unsigned phase = frame / 100;
    if (phase >= 3) return false;
    if (frame % 100 < 12) return true; // Exclude startup and phase-transition transients.
    double re[2][2] = {{0}}, im[2][2] = {{0}};
    for (unsigned i = 0; i < 480; ++i) {
        double angles[] = {i * 6.283185307179586 / 48, i * 6.283185307179586 / 16};
        for (unsigned channel = 0; channel < 2; ++channel) {
            double sample = pcm[i * 2 + channel];
            energy->total[phase][channel] += sample * sample;
            for (unsigned tone = 0; tone < 2; ++tone) {
                re[channel][tone] += sample * cos(angles[tone]);
                im[channel][tone] += sample * sin(angles[tone]);
            }
        }
    }
    for (unsigned channel = 0; channel < 2; ++channel) {
        energy->tone_1000[phase][channel] += (re[channel][0] * re[channel][0] + im[channel][0] * im[channel][0]) / 240;
        energy->tone_3000[phase][channel] += (re[channel][1] * re[channel][1] + im[channel][1] * im[channel][1]) / 240;
    }
    energy->frames[phase]++;
    return true;
}

int aaceld_production_fill_self_test(void) {
    int result = 0;
    HANDLE_AACENCODER reference = NULL;
    HANDLE_AACDECODER stereo_decoder = NULL;
    stereo_fixture_energy_t stereo_energy = {0};
    uint8_t expected[16][1536]; uint16_t expected_size[16];
    int16_t pcm[960];
    uint8_t reference_bytes[1536];
    unsigned carries = 0;
    int saved_codec = cur_codec;
    unsigned saved_packet_frames = aaceld_frames_per_packet;
    bool saved_streaming = is_streaming, saved_usb_streaming = is_usb_streaming, saved_priming = playback_priming;
    int saved_sample_rate = current_sample_rate;
    uint16_t saved_frame_samples = acc_num_simples;
    AACENC_InfoStruct saved_info = aacinf;
    a2dp_media_sending_context_t context = {0};
#define FILL_CHECK(test) do { if (!(test)) { fprintf(stderr, "AAC-ELD production fill failed at line %d: %s\n", __LINE__, #test); result = 1; goto fill_done; } } while (0)
    FILL_CHECK(handleAAC == NULL);
    struct { AACENC_PARAM key; UINT value; } params[] = {
        {AACENC_AOT,39}, {AACENC_BITRATE,265000}, {AACENC_SAMPLERATE,48000},
        {AACENC_CHANNELMODE,MODE_2}, {AACENC_GRANULE_LENGTH,480}, {AACENC_SBR_MODE,0},
        {AACENC_BITRATEMODE,0}, {AACENC_AFTERBURNER,0}, {AACENC_TRANSMUX,TT_MP4_RAW}
    };
    for (unsigned pass = 0; pass < 4; ++pass) {
        aaceld_frames_per_packet = pass >= 2 ? 1 : 3;
        FILL_CHECK(aacEncOpen(&handleAAC, 0x01, 2) == AACENC_OK);
        FILL_CHECK(aacEncOpen(&reference, 0x01, 2) == AACENC_OK);
        for (unsigned p = 0; p < sizeof(params)/sizeof(params[0]); ++p) {
            FILL_CHECK(aacEncoder_SetParam(handleAAC, params[p].key, params[p].value) == AACENC_OK);
            FILL_CHECK(aacEncoder_SetParam(reference, params[p].key, params[p].value) == AACENC_OK);
        }
        FILL_CHECK(aacEncEncode(handleAAC, NULL, NULL, NULL, NULL) == AACENC_OK);
        FILL_CHECK(aacEncEncode(reference, NULL, NULL, NULL, NULL) == AACENC_OK);
        FILL_CHECK(aacEncInfo(handleAAC, &aacinf) == AACENC_OK);
        if (pass == 3) {
            stereo_decoder = aacDecoder_Open(TT_MP4_RAW, 1);
            FILL_CHECK(stereo_decoder != NULL);
            UCHAR *asc[] = {aacinf.confBuf}; UINT asc_size[] = {aacinf.confSize};
            FILL_CHECK(aacDecoder_ConfigRaw(stereo_decoder, asc, asc_size) == AAC_DEC_OK);
        }
        cur_codec = 4; current_sample_rate = 48000; acc_num_simples = 480;
        audio_slot_queue_init(); audio_slot_queue_configure_with_count(480, AUDIO_SLOT_COUNT_ELD);
        playback_priming = false; is_usb_streaming = true; is_streaming = true;
        memset(&playback_stats, 0, sizeof(playback_stats));
        memset(&context, 0, sizeof(context));
        context.max_media_payload_size = pass == 1 ? 384 : 986;
        aaceld_pending_reset(); aaceld_frame_sequence = 1;
        uint32_t random = 0x12345678;
        unsigned produced = 0, received = 0, count = pass == 1 ? 10 : pass == 3 ? 300 : 6000;
        for (unsigned n = 0; n < count + 8; ++n) {
            if (n < count) {
                if (pass == 3) stereo_fixture_pcm(n, pcm);
                else aaceld_test_make_pcm(n, &random, pcm);
                if (pass == 1) memset(pcm, 0, sizeof(pcm));
                void *input = pcm, *output = reference_bytes;
                int in_id = IN_AUDIO_DATA, out_id = OUT_BITSTREAM_DATA, in_size = sizeof(pcm), out_size = sizeof(reference_bytes), in_element = 2, out_element = 1;
                AACENC_BufDesc in = {1,&input,&in_id,&in_size,&in_element}, out = {1,&output,&out_id,&out_size,&out_element};
                AACENC_InArgs in_args = {960,0}; AACENC_OutArgs out_args = {0};
                FILL_CHECK(aacEncEncode(reference, &in, &out, &in_args, &out_args) == AACENC_OK);
                if (out_args.numOutBytes) {
                    FILL_CHECK(produced - received < 16 && out_args.numOutBytes <= sizeof(reference_bytes));
                    expected_size[produced % 16] = (uint16_t)out_args.numOutBytes;
                    memcpy(expected[produced % 16], reference_bytes, out_args.numOutBytes);
                    produced++;
                }
                audio_slot_push_samples(pcm, 480);
                context.samples_ready += 480;
            }
            FILL_CHECK(fill_aac_audio_buffer(&context) >= 0);
            if (aaceld_pending_size) carries++;
            if (context.codec_num_frames && (aaceld_pending_size || context.codec_num_frames >= aaceld_frames_per_packet ||
                context.max_media_payload_size - context.codec_storage_count <= 400 || n >= count)) {
                FILL_CHECK(context.codec_storage_count <= context.max_media_payload_size);
                unsigned offset = 0, packet_frames = 0;
                while (offset < context.codec_storage_count) {
                    uint8_t *header = context.codec_storage + offset;
                    FILL_CHECK(context.codec_storage_count - offset >= 4);
                    uint16_t sequence = (uint16_t)(((header[0] & 0x0f) << 8) | header[1]);
                    uint16_t size = (uint16_t)(((header[2] & 0x0f) << 8) | header[3]);
                    offset += 4;
                    FILL_CHECK((header[0] & 0xf0) == 0xb0 && (header[2] & 0xf0) == 0x10);
                    FILL_CHECK(sequence == ((received + 1) & 0x0fff) && received < produced);
                    FILL_CHECK(size == expected_size[received % 16] && size <= context.codec_storage_count - offset);
                    FILL_CHECK(memcmp(context.codec_storage + offset, expected[received % 16], size) == 0);
                    if (pass == 3) FILL_CHECK(stereo_fixture_receive(stereo_decoder,
                        context.codec_storage + offset, size, received, &stereo_energy));
                    received++; packet_frames++; offset += size;
                }
                FILL_CHECK(packet_frames == context.codec_num_frames);
                FILL_CHECK(packet_frames <= aaceld_frames_per_packet);
                context.rtp_timestamp += context.codec_num_frames * acc_num_simples;
                context.codec_storage_count = context.codec_num_frames = 0;
            }
        }
        FILL_CHECK(received == produced && !aaceld_pending_size && !context.samples_ready);
        FILL_CHECK(playback_stats.consumed == count * 480 && !playback_stats.dropped && !playback_stats.underrun);
        FILL_CHECK(playback_stats.signal.frames == count * 480 && playback_stats.signal.real_frames == count * 480);
        FILL_CHECK(context.rtp_timestamp == received * 480 && queue_get_level(&ready_queue) == 0);
        if (stereo_decoder) { aacDecoder_Close(stereo_decoder); stereo_decoder = NULL; }
        aacEncClose(&reference); aacEncClose(&handleAAC);
    }
    for (unsigned phase = 0; phase < 3; ++phase) {
        FILL_CHECK(stereo_energy.frames[phase] >= 80);
        if (phase != 1) {
            FILL_CHECK(stereo_energy.total[phase][0] > 1e11);
            FILL_CHECK(stereo_energy.tone_1000[phase][0] > stereo_energy.total[phase][0] * .9);
            FILL_CHECK(stereo_energy.tone_3000[phase][0] < stereo_energy.total[phase][0] * .01);
        }
        if (phase != 0) {
            FILL_CHECK(stereo_energy.total[phase][1] > 1e11);
            FILL_CHECK(stereo_energy.tone_3000[phase][1] > stereo_energy.total[phase][1] * .9);
            FILL_CHECK(stereo_energy.tone_1000[phase][1] < stereo_energy.total[phase][1] * .01);
        }
    }
    FILL_CHECK(stereo_energy.total[0][1] < stereo_energy.total[0][0] * .001);
    FILL_CHECK(stereo_energy.total[1][0] < stereo_energy.total[1][1] * .001);
    FILL_CHECK(stereo_energy.total[2][1] > stereo_energy.total[2][0] * .25 &&
               stereo_energy.total[2][1] < stereo_energy.total[2][0] * .7);
    puts("AAC-ELD production stereo: left-only 1kHz, right-only 3kHz, distinct dual-channel PCM/packet decode: PASS");
    FILL_CHECK(carries > 0);
    puts("AAC-ELD production fill: deferred AU/pacing/PCM order and small negotiated payload: PASS");
fill_done:
    if (stereo_decoder) aacDecoder_Close(stereo_decoder);
    if (reference) aacEncClose(&reference);
    if (handleAAC) aacEncClose(&handleAAC);
    aaceld_pending_reset(); cur_codec = saved_codec;
    aaceld_frames_per_packet = saved_packet_frames;
    is_streaming = saved_streaming; is_usb_streaming = saved_usb_streaming; playback_priming = saved_priming;
    current_sample_rate = saved_sample_rate; acc_num_simples = saved_frame_samples; aacinf = saved_info;
    memset(&playback_stats, 0, sizeof(playback_stats));
#undef FILL_CHECK
    return result;
}

#endif

static void a2dp_demo_timer_pause(a2dp_media_sending_context_t * context);
static void a2dp_demo_timer_stop(a2dp_media_sending_context_t * context);

static bool wait_for_pending_media(a2dp_media_sending_context_t *context, uint32_t now,
        bool authorized, void (*request)(uint16_t, uint8_t)) {
    bool report;
    bool retry = media_send_wait_poll(&media_send_wait, now,
        context->codec_ready_to_send != 0, authorized, &report);
    if (media_send_wait.active) {
        uint32_t waited = now - media_send_wait.started_at;
        if (waited > playback_stats.send_wait_max) playback_stats.send_wait_max = waited;
    }
    if (report) {
        external_control_diagnostic("Media send waiting %ums: status=0x%02x payload=%u; re-requesting readiness",
            (uint32_t)(now - media_send_wait.started_at), media_last_send_status, context->codec_storage_count);
    }
    if (retry) {
        // BTstack coalesces requests and may send synchronously here. Do not
        // write wait state afterwards: successful send clears it in that call.
        request(context->avdtp_cid, context->local_seid);
    }
    return context->codec_ready_to_send != 0 || retry;
}

static uint32_t wait_test_now;
static unsigned wait_test_requests, wait_test_sends;
static bool wait_test_complete, wait_test_bad_payload;
static uint8_t wait_test_packet[20];
static uint32_t wait_test_clock(void) { return wait_test_now; }
static uint8_t wait_test_send(uint16_t cid, uint8_t seid, uint8_t marker, uint32_t timestamp,
        uint8_t *payload, uint16_t size) {
    (void)cid; (void)seid; (void)marker; (void)timestamp;
    wait_test_sends++;
    if (size != sizeof(wait_test_packet) || memcmp(payload, wait_test_packet, sizeof(wait_test_packet))) wait_test_bad_payload = true;
    return ERROR_CODE_SUCCESS;
}
static void wait_test_can_send(void) {
    if (wait_test_complete && stream_recovery_can_send(&stream_recovery, is_streaming) &&
        media_tracker.codec_ready_to_send && media_tracker.codec_storage_count)
        a2dp_demo_send_media_packet_aaceld();
}
static void wait_test_request(uint16_t cid, uint8_t seid) {
    (void)cid; (void)seid;
    wait_test_requests++;
    wait_test_can_send();
}
int audio_media_send_wait_self_test(void) {
    int result = 0;
    a2dp_media_sending_context_t saved_tracker = media_tracker;
    stream_recovery_t saved_recovery = stream_recovery;
    media_send_wait_t saved_wait = media_send_wait;
    bool saved_streaming = is_streaming, saved_failure_reported = media_send_failure_reported;
    uint16_t saved_frame_size = acc_num_simples, saved_pending = aaceld_pending_size, saved_sequence = aaceld_frame_sequence;
    uint8_t saved_status = media_last_send_status;
    uint32_t saved_sent = playback_stats.sent;
    HANDLE_AACENCODER saved_encoder = handleAAC;
    uint32_t (*saved_clock)(void) = media_clock_ms;
    uint8_t (*saved_send)(uint16_t, uint8_t, uint8_t, uint32_t, uint8_t *, uint16_t) = media_send_rtp;
#define WAIT_CHECK(test) do { if (!(test)) { fprintf(stderr, "Media wait regression failed at line %d: %s\n", __LINE__, #test); result = 1; goto wait_done; } } while (0)
    media_clock_ms = wait_test_clock; media_send_rtp = wait_test_send;
    wait_test_requests = wait_test_sends = 0;
    wait_test_complete = wait_test_bad_payload = false;
    memset(wait_test_packet, 0x6d, sizeof(wait_test_packet));
    memset(&media_tracker, 0, sizeof(media_tracker));
    memcpy(media_tracker.codec_storage, wait_test_packet, sizeof(wait_test_packet));
    media_tracker.codec_storage_count = sizeof(wait_test_packet);
    media_tracker.codec_num_frames = 2; media_tracker.codec_ready_to_send = 1;
    media_tracker.rtp_timestamp = 9000; media_tracker.samples_ready = 1440;
    acc_num_simples = 480; aaceld_pending_size = 10; aaceld_frame_sequence = 321;
    is_streaming = true; stream_recovery_start_accepted(&stream_recovery, true);
    media_send_wait_reset(&media_send_wait);
    // The production timer branch must retain the exact packet beyond the old
    // 110 ms cutoff, with only one CAN_SEND re-request per 100 ms.
    for (wait_test_now = 0; wait_test_now <= 350; wait_test_now += 10) {
        WAIT_CHECK(wait_for_pending_media(&media_tracker, wait_test_now, true, wait_test_request));
        WAIT_CHECK(wait_test_requests == wait_test_now / 100 && wait_test_sends == 0);
        WAIT_CHECK(media_tracker.codec_storage_count == sizeof(wait_test_packet) && media_tracker.codec_num_frames == 2);
        WAIT_CHECK(memcmp(media_tracker.codec_storage, wait_test_packet, sizeof(wait_test_packet)) == 0);
        WAIT_CHECK(media_tracker.rtp_timestamp == 9000 && media_tracker.samples_ready == 1440);
        WAIT_CHECK(handleAAC == saved_encoder && aaceld_frame_sequence == 321 && aaceld_pending_size == 10);
        WAIT_CHECK(stream_recovery_can_send(&stream_recovery, true) && is_streaming);
    }
    wait_test_now = 350; wait_test_complete = true;
    wait_test_can_send(); // delayed callback uses the actual AAC-ELD send path
    WAIT_CHECK(wait_test_sends == 1 && !wait_test_bad_payload && !media_send_wait.active);
    WAIT_CHECK(!media_tracker.codec_ready_to_send && media_tracker.rtp_timestamp == 9960 && aaceld_pending_size == 10);
    WAIT_CHECK(!wait_for_pending_media(&media_tracker, 400, true, wait_test_request));
    WAIT_CHECK(wait_test_requests == 3 && wait_test_sends == 1);
    // A re-request may complete synchronously. Its completion reset must win.
    media_tracker.codec_storage_count = sizeof(wait_test_packet);
    media_tracker.codec_num_frames = 2; media_tracker.codec_ready_to_send = 1;
    WAIT_CHECK(wait_for_pending_media(&media_tracker, 500, true, wait_test_request));
    wait_test_now = 600;
    WAIT_CHECK(wait_for_pending_media(&media_tracker, wait_test_now, true, wait_test_request));
    WAIT_CHECK(wait_test_sends == 2 && !media_send_wait.active && !media_tracker.codec_ready_to_send);
    WAIT_CHECK(media_tracker.rtp_timestamp == 10920 && !wait_test_bad_payload);
    // A real peer SUSPEND/disconnect revokes authorization, including a callback
    // that arrives after the cancellation. It must not reclaim the stream.
    media_tracker.codec_storage_count = sizeof(wait_test_packet);
    media_tracker.codec_num_frames = 2; media_tracker.codec_ready_to_send = 1;
    wait_test_complete = false;
    WAIT_CHECK(wait_for_pending_media(&media_tracker, 700, true, wait_test_request));
    stream_recovery_reset(&stream_recovery); is_streaming = false;
    WAIT_CHECK(wait_for_pending_media(&media_tracker, 900, false, wait_test_request));
    wait_test_complete = true; wait_test_can_send();
    WAIT_CHECK(!media_send_wait.active && wait_test_requests == 4 && wait_test_sends == 2);
    WAIT_CHECK(media_tracker.rtp_timestamp == 10920);
    puts("Media wait: delayed/synchronous CAN_SEND, packet/codec/RTP preservation and peer cancellation: PASS");
wait_done:
    media_clock_ms = saved_clock; media_send_rtp = saved_send;
    media_tracker = saved_tracker; stream_recovery = saved_recovery; media_send_wait = saved_wait;
    is_streaming = saved_streaming; media_send_failure_reported = saved_failure_reported; media_last_send_status = saved_status;
    acc_num_simples = saved_frame_size; aaceld_pending_size = saved_pending; aaceld_frame_sequence = saved_sequence;
    playback_stats.sent = saved_sent;
#undef WAIT_CHECK
    return result;
}

static void avdtp_audio_timeout_handler(btstack_timer_source_t * timer){

    adtvp_media_codec_capabilities_t local_cap;
    a2dp_media_sending_context_t * context = (a2dp_media_sending_context_t *) btstack_run_loop_get_timer_context(timer);
    if (!stream_recovery_can_send(&stream_recovery, media_endpoint_is_streaming(context))) {
        a2dp_demo_timer_pause(context);
        return;
    }
    btstack_run_loop_set_timer(&context->audio_timer, audio_timer_interval);
    btstack_run_loop_add_timer(&context->audio_timer);
    uint32_t now = btstack_run_loop_get_time_ms();

    uint32_t update_period_ms = audio_timer_interval;
    if (context->time_audio_data_sent > 0){
        update_period_ms = now - context->time_audio_data_sent;
    }
    if (update_period_ms > playback_stats.timer_gap_max) playback_stats.timer_gap_max = update_period_ms;
    // Consume this event once in the recovery poll; the lifetime maximum must
    // never corroborate unrelated damage minutes after the original stall.
    if (update_period_ms >= PLAYBACK_RECOVERY_HOST_GAP_MS && update_period_ms > automatic_host_gap_ms)
        automatic_host_gap_ms = update_period_ms;
    report_playback_statistics(now);

    //printf("update_period_ms is %d\n", update_period_ms);
    //printf("a2dp_sample_rate() is %d\n", a2dp_sample_rate());


    uint64_t num_samples;
    if (cur_codec == 4) num_samples = playback_sample_allowance(now, update_period_ms);
    else {
        uint64_t scaled = (uint64_t)update_period_ms * a2dp_sample_rate() + context->acc_num_missed_samples;
        num_samples = scaled / 1000;
        context->acc_num_missed_samples = (uint32_t)(scaled % 1000);
    }
    context->time_audio_data_sent = now;
    uint64_t outstanding = context->samples_ready + num_samples;

    // Preserve elapsed media time through short scheduler/credit stalls. A
    // 40 ms cap during active playback permanently left the clipped interval
    // queued as extra latency; ppm-scale clock correction cannot remove that
    // phase error promptly. Bound debt by PCM capacity instead. Catch-up still
    // emits at most one AAC-ELD access unit per timer tick, obeys CAN_SEND and
    // never spends allowance from the future. Idle/other codecs keep their cap.
    uint32_t max_ready = (cur_codec == 4 && (is_usb_streaming || playback_queued_frames() > 0) ? active_slot_count : 4u)
        * acc_num_simples;
    if (outstanding > max_ready) {
        playback_clipped_frames += outstanding - max_ready;
        context->samples_ready = max_ready;
        if (cur_codec == 4) {
            playback_clock_discontinuity(&playback_clock, now, true);
            playback_clock_freeze_until = now + 1000;
            playback_clock_frozen = true;
        }
    } else {
        context->samples_ready = (uint32_t)outstanding;
    }
    if (context->samples_ready > playback_stats.debt_peak_frames)
        playback_stats.debt_peak_frames = context->samples_ready;

    //printf("num_samples is %d\n", num_samples);
    //printf("samples_ready is %d\n", context->samples_ready);

    // Missing CAN_SEND/ACL credits are backpressure, not permission to stop the
    // peer's stream. Keep the encoded packet, overlap state and RTP clock intact.
    if (wait_for_pending_media(context, now, true, a2dp_source_stream_endpoint_request_can_send_now)) return;

    avdtp_media_codec_type_t codec_type = sc.local_stream_endpoint->remote_configuration.media_codec.media_codec_type;

    switch (codec_type){

        case AVDTP_CODEC_SBC:
            fill_sbc_audio_buffer(context);
            if ((context->codec_storage_count + btstack_sbc_encoder_sbc_buffer_length()) > context->max_media_payload_size){
                // schedule sending
                context->codec_ready_to_send = 1;
                a2dp_source_stream_endpoint_request_can_send_now(context->avdtp_cid, context->local_seid);
            }
            break;
        case AVDTP_CODEC_MPEG_1_2_AUDIO:
            break;
        case AVDTP_CODEC_ATRAC_FAMILY:
            break;
#ifdef HAVE_AAC_FDK
        case AVDTP_CODEC_MPEG_2_4_AAC:
            if (context->codec_storage_count == 0){
                fill_aac_audio_buffer(context);
            }

            if (context->codec_storage_count > 0) {
                // schedule sending
                context->codec_ready_to_send = 1;
                a2dp_source_stream_endpoint_request_can_send_now(context->avdtp_cid, context->local_seid);
            }
            break;
#endif
        case AVDTP_CODEC_NON_A2DP:
            local_cap = sc.local_stream_endpoint->sep.capabilities.media_codec;
            uint32_t local_vendor_id = get_vendor_id(local_cap.media_codec_information);
            uint16_t local_codec_id = get_codec_id(local_cap.media_codec_information);

            // LDAC
            if (local_vendor_id == A2DP_CODEC_VENDOR_ID_SONY && local_codec_id == A2DP_SONY_CODEC_LDAC) {
                if (context->codec_ready_to_send)
                    return;
                a2dp_demo_fill_ldac_audio_buffer(context);

                if (context->codec_storage_count > 1) {
                    context->codec_ready_to_send = 1;
                    a2dp_source_stream_endpoint_request_can_send_now(context->avdtp_cid, context->local_seid);
                }
            }
            // Apple AAC-ELD: encode on Core 0 (FDK-AAC not safe for Core 1)
            else if (local_vendor_id == A2DP_CODEC_VENDOR_ID_APPLE && local_codec_id == A2DP_APPLE_CODEC_AAC_ELD) {
                if (fill_aac_audio_buffer(context) < 0) {
                    a2dp_demo_timer_pause(context);
                    return;
                }

                if (aaceld_pending_size || context->codec_num_frames >= aaceld_frames_per_packet ||
                    (context->codec_num_frames > 0 &&
                     (context->max_media_payload_size - context->codec_storage_count) <= 400)) {
                    context->codec_ready_to_send = 1;
                    a2dp_source_stream_endpoint_request_can_send_now(context->avdtp_cid, context->local_seid);
                }
            }
            break;
        default:
            break;
    }
}


static void a2dp_demo_timer_start(a2dp_media_sending_context_t * context){
    if (!host_peer_connection_allowed() || automatic_disconnect_pending) return;
    if (!stream_recovery_can_send(&stream_recovery, media_endpoint_is_streaming(context))) return;

    // Respect the actual media channel as well as the codec packet limit.
    // AAC-LC/SBC/LDAC: 656 bytes
    int negotiated = avdtp_max_media_payload_size(context->avdtp_cid, context->local_seid);
    int codec_limit = cur_codec == 4 ? 986 : 0x290;
    if (negotiated <= 4) {
        external_control_diagnostic("PLAY start blocked: invalid media payload limit %d", negotiated);
        return;
    }
    if (!audio_playback_prepare_start(context->streaming != 0)) return;
    context->max_media_payload_size = negotiated < codec_limit ? negotiated : codec_limit;
    external_control_diagnostic("PLAY started: codec=%d payload_limit=%d negotiated_limit=%d prefill_ms=%u",
        cur_codec, context->max_media_payload_size, negotiated, playback_target_ms);
    if (cur_codec == 4) external_control_diagnostic("PLAY pacing: adaptive=1 timer_ms=%u packet_frames=%u codec_delay_samples=%u",
        audio_timer_interval, aaceld_frames_per_packet, aacinf.nDelay);
    context->samples_ready = 0;
    context->time_audio_data_sent = 0;
    context->acc_num_missed_samples = 0;
    context->codec_num_frames = 0;
    context->codec_storage_count = 0;
    context->codec_ready_to_send = 0;
    context->streaming = 1;
    is_streaming = true;
    btstack_run_loop_remove_timer(&context->audio_timer);
    btstack_run_loop_set_timer_handler(&context->audio_timer, avdtp_audio_timeout_handler);
    btstack_run_loop_set_timer_context(&context->audio_timer, context);
    btstack_run_loop_set_timer(&context->audio_timer, audio_timer_interval);
    btstack_run_loop_add_timer(&context->audio_timer);
}

static void a2dp_demo_timer_stop(a2dp_media_sending_context_t * context){
    core1_encoder_active = false;  // stop Core 1 encoder
    a2dp_demo_timer_pause(context);
}

static void a2dp_demo_timer_pause(a2dp_media_sending_context_t * context){
    is_streaming = false;
    stream_recovery_reset(&stream_recovery);
    media_send_wait_reset(&media_send_wait);
    aaceld_pending_reset();
    playback_timeline_reset();
    context->time_audio_data_sent = 0;
    context->acc_num_missed_samples = 0;
    context->samples_ready = 0;
    context->streaming = 0;
    context->codec_num_frames = 0;
    context->codec_storage_count = 0;
    context->codec_ready_to_send = 0;
    btstack_run_loop_remove_timer(&context->audio_timer);
} 

// Rebuild the actual Bluetooth link after severe transport damage. A successful
// enqueue alone cannot tell us whether the AirPods resumed audible playback.
// Keep the existing bond, connection intent and authentication refusal guard.
static bool automatic_disconnect_peer(uint32_t now) {
    if (!host_peer_connection_allowed() || host_peer_retry_blocked() || host_peer_pairing() ||
        !is_streaming || !stream_recovery_can_send(&stream_recovery, media_endpoint_is_streaming(&media_tracker)))
        return false;
    hci_connection_t *peer = hci_connection_for_bd_addr_and_type(*get_device_addr(), BD_ADDR_TYPE_ACL);
    if (!peer || peer->state != OPEN) return false;
    automatic_disconnect_pending = true;
    automatic_disconnect_handle = peer->con_handle;
    automatic_disconnect_at = now;
    a2dp_demo_timer_stop(&media_tracker);
    aacp_disconnect();
    // The existing disconnection handler retries this saved peer after 3 s.
    // Do not call the user Disconnect/Connect pair: that resets auth policy.
    gap_disconnect(automatic_disconnect_handle);
    return true;
}

static bool (*automatic_recovery_disconnect)(uint32_t) = automatic_disconnect_peer;

static const char *automatic_recovery_reason(playback_recovery_reason_t reason) {
    return reason == PLAYBACK_RECOVERY_LONG_WAIT ? "prolonged media send stall" :
        reason == PLAYBACK_RECOVERY_HOST_LOSS ? "host playback backlog and clock disruption" :
        reason == PLAYBACK_RECOVERY_QUEUE_COLLAPSE ? "severe playback queue loss followed by underrun" :
        "audio queue exhausted after transport stalls";
}

static bool automatic_recovery_step(uint32_t now, bool armed, uint32_t wait_ms,
                                    uint64_t dropped, uint64_t clipped, uint32_t rate,
                                    uint32_t host_gap_ms, bool new_bridge_pcm_loss, bool new_underrun) {
    bool was_pending = automatic_recovery.pending_reason != PLAYBACK_RECOVERY_NONE;
    bool was_collapse_armed = automatic_recovery.collapse_armed;
    playback_recovery_reason_t reason = playback_recovery_observe_output(&automatic_recovery,
        now, armed, wait_ms, dropped, clipped, rate, host_gap_ms, new_bridge_pcm_loss, new_underrun);
    // Report the episode once when damage qualifies ahead of the underrun.
    // A simultaneous underrun already has an action/pending diagnostic below.
    if (!was_collapse_armed && automatic_recovery.collapse_armed &&
        automatic_recovery.pending_reason == PLAYBACK_RECOVERY_NONE) {
        external_control_diagnostic("Automatic playback recovery: severe queue damage observed; dropped_frames=%llu clipped_frames=%llu window_drop=%llu window_clip=%llu; awaiting fresh underrun",
            (unsigned long long)dropped, (unsigned long long)clipped,
            (unsigned long long)automatic_recovery.window_dropped,
            (unsigned long long)automatic_recovery.window_clipped);
    }
    if (!was_pending && automatic_recovery.pending_reason != PLAYBACK_RECOVERY_NONE &&
        automatic_recovery.cooldown_active) {
        external_control_diagnostic("Automatic playback recovery: retry pending (%s); stream_age=%ums retry_in=%ums window_drop=%llu window_clip=%llu",
            automatic_recovery_reason(automatic_recovery.pending_reason),
            now - automatic_recovery.stream_started_at,
            automatic_recovery.cooldown_ms - (now - automatic_recovery.cooldown_started_at),
            (unsigned long long)automatic_recovery.window_dropped,
            (unsigned long long)automatic_recovery.window_clipped);
    }
    if (reason == PLAYBACK_RECOVERY_NONE || !automatic_recovery_disconnect(now)) return false;
    uint64_t window_dropped = automatic_recovery.window_dropped;
    uint64_t window_clipped = automatic_recovery.window_clipped;
    playback_recovery_commit(&automatic_recovery, now);
    external_control_diagnostic("Automatic playback recovery: %s; wait=%ums dropped_frames=%llu clipped_frames=%llu window_drop=%llu window_clip=%llu host_gap=%ums; reconnecting saved AirPods",
        automatic_recovery_reason(reason),
        wait_ms, (unsigned long long)dropped, (unsigned long long)clipped,
        (unsigned long long)window_dropped, (unsigned long long)window_clipped, host_gap_ms);
    return true;
}

// Coherent reader-side evidence distinguishes genuine lost PCM from evicted
// control packets and deliberate START/gain discards. Either counter rolling
// back invalidates the baseline even if their sum would still have increased.
static bool automatic_recovery_observe_bridge(uint32_t now, bool armed, bool boundary,
        uint32_t wait_ms, uint64_t local_dropped, uint64_t clipped, uint64_t underrun, uint32_t rate,
        uint32_t host_gap_ms, const audio_bridge_playback_stats_t *bridge) {
    // Keep the detector armed through a short scheduling interruption/reprime.
    // Use actual reader arrivals, not delayed admission of old queued samples.
    // Explicit Stop, USB stop, SUSPEND and gain/START boundaries still win.
    bool fresh_input = bridge->received_frames && bridge->received_qpc && bridge->qpc_frequency &&
        bridge->now_qpc >= bridge->received_qpc &&
        bridge->now_qpc - bridge->received_qpc < bridge->qpc_frequency * 3u / 4u;
    bool current_input = armed && fresh_input;
    uint64_t dropped = local_dropped + bridge->playback_evicted_frames;
    bool reset = boundary || !automatic_input.initialized ||
        bridge->generation != automatic_input.generation ||
        local_dropped < automatic_input.local_dropped ||
        bridge->playback_evicted_frames < automatic_input.bridge_dropped ||
        clipped < automatic_recovery.last_clipped || underrun < automatic_input.underrun;
    bool new_bridge_loss = !reset && bridge->playback_evicted_frames > automatic_input.bridge_dropped;
    // Count only a newly observed real queue underrun in the current stream.
    // Priming silence has a separate counter. Updating this baseline even when
    // disarmed prevents an old underrun from replaying on the next START.
    bool new_underrun = !reset && current_input && automatic_recovery.armed &&
        underrun > automatic_input.underrun;
    automatic_input.local_dropped = local_dropped;
    automatic_input.bridge_dropped = bridge->playback_evicted_frames;
    automatic_input.underrun = underrun;
    automatic_input.generation = bridge->generation;
    automatic_input.initialized = true;
    if (reset) {
        playback_recovery_reset_stream(&automatic_recovery, now, dropped, clipped);
        host_gap_ms = 0;
    }
    return automatic_recovery_step(now, current_input, wait_ms, dropped, clipped,
        rate, host_gap_ms, new_bridge_loss, new_underrun);
}

bool audio_auto_recovery_poll(uint32_t now, bool usb_playback) {
    bool allowed = host_peer_connection_allowed() && !host_peer_retry_blocked() && !host_peer_pairing();
    if (!allowed) automatic_disconnect_pending = false;
    if (automatic_disconnect_pending) {
        hci_connection_t *peer = hci_connection_for_handle(automatic_disconnect_handle);
        if (!peer || bd_addr_cmp(peer->address, *get_device_addr()) != 0) {
            automatic_disconnect_pending = false;
            external_control_diagnostic("Automatic playback recovery: Bluetooth link closed; waiting for saved-peer reconnect");
        } else if ((uint32_t)(now - automatic_disconnect_at) >= 60000u) {
            // A restarted process loses its in-memory cooldown. Requiring a
            // full minute here also bounds repeated broken-controller restarts.
            automatic_disconnect_pending = false;
            external_control_diagnostic("Automatic playback recovery: Bluetooth disconnect timed out; restarting audio host");
            return true;
        }
    }
    bool armed = allowed && !automatic_disconnect_pending && usb_playback && is_usb_streaming &&
        cur_codec == 4 && is_streaming &&
        stream_recovery_can_send(&stream_recovery, media_endpoint_is_streaming(&media_tracker));
    uint32_t wait_ms = media_send_wait.active ? now - media_send_wait.started_at : 0;
    uint32_t host_gap_ms = automatic_host_gap_ms;
    automatic_host_gap_ms = 0;
    audio_bridge_playback_stats_t bridge = {0};
    if (audio_bridge_get_playback_stats(&bridge)) {
        bool boundary = automatic_recovery_boundary;
        automatic_recovery_boundary = false;
        automatic_recovery_observe_bridge(now, armed, boundary, wait_ms, playback_stats.dropped,
            playback_clipped_frames, playback_stats.underrun, a2dp_sample_rate(), host_gap_ms, &bridge);
    } else {
        automatic_input.initialized = false;
        playback_recovery_observe(&automatic_recovery, now, false, 0, 0, playback_clipped_frames, a2dp_sample_rate());
    }
    return false;
}

static unsigned automatic_test_disconnects;
static bool automatic_test_allow;
static bool automatic_test_disconnect(uint32_t now) {
    (void)now;
    if (!automatic_test_allow) return false;
    automatic_test_disconnects++;
    return true;
}

int audio_auto_recovery_self_test(void) {
    playback_recovery_t saved = automatic_recovery;
    automatic_recovery_input_t saved_input = automatic_input;
    bool (*saved_disconnect)(uint32_t) = automatic_recovery_disconnect;
    audio_bridge_playback_stats_t bridge = {0};
    int result = 1;
#define RECOVERY_CHECK(x) do { if (!(x)) { fprintf(stderr, "Automatic recovery integration failed at %d: %s\n", __LINE__, #x); goto done; } } while (0)
    memset(&automatic_recovery, 0, sizeof(automatic_recovery));
    automatic_recovery_disconnect = automatic_test_disconnect;
    automatic_test_disconnects = 0; automatic_test_allow = true;
    playback_recovery_reset_stream(&automatic_recovery, 0, 0, 0);
    RECOVERY_CHECK(!automatic_recovery_step(3000, true, 0, 0, 0, 48000, 0, false, false));
    RECOVERY_CHECK(!automatic_recovery_step(4000, true, 155, 6624, 5618, 48000, 0, false, false));
    RECOVERY_CHECK(automatic_recovery_step(5000, true, 217, 22032, 21073, 48000, 0, false, false));
    RECOVERY_CHECK(automatic_test_disconnects == 1);
    // A new stream preserves the cooldown, and old lifetime counters are inert.
    playback_recovery_reset_stream(&automatic_recovery, 6000, 22032, 21073);
    for (uint32_t now = 6000; now < 25000; now += 4)
        RECOVERY_CHECK(!automatic_recovery_step(now, true, 0, 22032, 21073, 48000, 0, false, false));
    RECOVERY_CHECK(automatic_test_disconnects == 1);
    automatic_test_allow = false;
    RECOVERY_CHECK(!automatic_recovery_step(25000, true, 1000, 22032, 21073, 48000, 0, false, false));
    // Stop/SUSPEND wins over a pending recovery, even if the helper was refused.
    RECOVERY_CHECK(!automatic_recovery_step(25004, false, 1004, 22032, 21073, 48000, 0, false, false));
    automatic_test_allow = true;
    RECOVERY_CHECK(!automatic_recovery_step(25008, true, 0, 22032, 21073, 48000, 0, false, false));
    RECOVERY_CHECK(automatic_recovery_step(27000, true, 1000, 22032, 21073, 48000, 0, false, false));
    RECOVERY_CHECK(automatic_test_disconnects == 2);

    // Replay the later 19:56 host interruption through the production bridge
    // observer/dispatch, including the gap arriving before the loss counters.
    memset(&automatic_recovery, 0, sizeof(automatic_recovery));
    memset(&automatic_input, 0, sizeof(automatic_input));
    automatic_test_disconnects = 0;
    bridge.generation = 1; bridge.received_frames = 48000;
    bridge.received_qpc = bridge.now_qpc = bridge.qpc_frequency = 1000000;
    bridge.playback_evicted_frames = 100000; // historical startup loss is inert
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(0, true, true, 0, 0, 0, 0, 48000, 0, &bridge));
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(3000, true, false, 0, 0, 0, 0, 48000, 0, &bridge));
    bridge.now_qpc += 234000; // reader freshness tolerates this scheduling gap
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(4000, true, false, 0, 0, 0, 0, 48000, 234, &bridge));
    bridge.received_qpc = bridge.now_qpc;
    RECOVERY_CHECK(automatic_recovery_observe_bridge(5000, true, false, 0, 5760, 13844, 0, 48000, 0, &bridge));
    RECOVERY_CHECK(automatic_test_disconnects == 1);
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(6000, true, true, 0, 5760, 13844, 0, 48000, 234, &bridge));
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(25000, true, false, 0, 5760, 13844, 0, 48000, 0, &bridge));
    RECOVERY_CHECK(automatic_test_disconnects == 1);

    // Control evictions and deliberate discards do not count as PCM loss.
    bridge.rx_evictions += 200; bridge.playback_discarded_frames += 96000;
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(25004, true, false, 0, 5760, 23444, 0, 48000, 0, &bridge));
    // Exact lost PCM at the reader qualifies without a Bluetooth send wait.
    bridge.playback_evicted_frames += 4800;
    RECOVERY_CHECK(automatic_recovery_observe_bridge(25008, true, false, 0, 5760, 23444, 0, 48000, 0, &bridge));
    RECOVERY_CHECK(automatic_test_disconnects == 2);

    // Independent counter regression must reset even when their sum rises.
    bridge.playback_evicted_frames += 10000;
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(60000, true, false, 0, 0, 40000, 0, 48000, 234, &bridge));
    RECOVERY_CHECK(automatic_recovery.stream_started_at == 60000 && !automatic_recovery.recent_host);
    bridge.generation++;
    bridge.playback_evicted_frames += 10000;
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(64000, true, false, 0, 5000, 50000, 0, 48000, 234, &bridge));
    RECOVERY_CHECK(automatic_recovery.stream_started_at == 64000 && !automatic_recovery.recent_host);
    bridge.playback_evicted_frames = 0;
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(68000, true, false, 0, 5000, 60000, 0, 48000, 234, &bridge));
    RECOVERY_CHECK(automatic_recovery.stream_started_at == 68000);
    // No fresh USB source, Stop or a real boundary cancels damaged-stream work.
    bridge.now_qpc += 750000;
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(72000, true, false, 1000, 15000, 80000, 0, 48000, 234, &bridge));
    RECOVERY_CHECK(!automatic_recovery.armed);
    bridge.received_qpc = bridge.now_qpc;
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(76000, false, false, 1000, 25000, 100000, 0, 48000, 234, &bridge));
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(80000, true, true, 0, 35000, 120000, 0, 48000, 234, &bridge));
    RECOVERY_CHECK(automatic_test_disconnects == 2 && automatic_recovery.pending_reason == PLAYBACK_RECOVERY_NONE);
    // 29 Nov 19:52: recovery succeeds, then the newly accepted stream suffers
    // another damaging transport burst entirely inside its first three seconds.
    // Real reader arrivals remain fresh; historical bridge loss is not damage.
    memset(&automatic_recovery, 0, sizeof(automatic_recovery));
    memset(&automatic_input, 0, sizeof(automatic_input));
    automatic_test_disconnects = 0;
    bridge.playback_evicted_frames = 114720;
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(0, true, true, 0, 6960, 13677, 0, 48000, 0, &bridge));
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(12000, true, false, 100, 6960, 13677, 0, 48000, 0, &bridge));
    RECOVERY_CHECK(automatic_recovery_observe_bridge(13032, true, false, 30, 19632, 23322, 0, 48000, 0, &bridge));
    RECOVERY_CHECK(automatic_test_disconnects == 1);
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(13415, false, true, 0, 19632, 23322, 0, 48000, 0, &bridge));
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(20823, true, true, 0, 19632, 23322, 0, 48000, 0, &bridge));
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(21146, true, false, 102, 19632, 23322, 0, 48000, 0, &bridge));
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(21824, true, false, 0, 30096, 32826, 0, 48000, 0, &bridge));
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(22825, true, false, 0, 36720, 39114, 0, 48000, 0, &bridge));
    RECOVERY_CHECK(automatic_recovery.pending_reason == PLAYBACK_RECOVERY_LOSS);
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(23825, true, false, 0, 37248, 39738, 0, 48000, 0, &bridge));
    for (uint32_t now = 23829; now < 28032; now += 4)
        RECOVERY_CHECK(!automatic_recovery_observe_bridge(now, true, false, 0, 37248, 39738, 0, 48000, 0, &bridge));
    RECOVERY_CHECK(automatic_recovery_observe_bridge(28032, true, false, 0, 37248, 39738, 0, 48000, 0, &bridge));
    RECOVERY_CHECK(automatic_test_disconnects == 2 && automatic_recovery.cooldown_ms == 30000);
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(30000, true, true, 0, 37248, 39738, 0, 48000, 0, &bridge));
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(90000, true, false, 0, 37248, 39738, 0, 48000, 0, &bridge));
    RECOVERY_CHECK(automatic_test_disconnects == 2);

    // 30 Nov 18:14: this mature stream collapses without a fresh 100 ms send
    // wait, host timer gap or reader eviction. Both loss counters rise, then
    // the real output queue underruns. Historical reader loss is unchanged.
    memset(&automatic_recovery, 0, sizeof(automatic_recovery));
    memset(&automatic_input, 0, sizeof(automatic_input));
    automatic_test_disconnects = 0;
    bridge.playback_evicted_frames = 259584;
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(0, true, true, 0, 6528, 13395, 960, 48000, 0, &bridge));
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(51384, true, false, 0, 6528, 13395, 960, 48000, 0, &bridge));
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(52385, true, false, 0, 8208, 13395, 960, 48000, 0, &bridge));
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(53385, true, false, 0, 27648, 32500, 960, 48000, 0, &bridge));
    RECOVERY_CHECK(!automatic_recovery.recent_wait && !automatic_recovery.recent_host);
    // The 53.591 jitter-fallback event proves a new underrun. Reuse the last
    // measured loss totals rather than inventing counters between reports.
    RECOVERY_CHECK(automatic_recovery_observe_bridge(53591, true, false, 0, 27648, 32500, 1440, 48000, 0, &bridge));
    RECOVERY_CHECK(automatic_test_disconnects == 1 && automatic_recovery.cooldown_ms == 15000);
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(54387, true, false, 0, 30576, 34996, 1440, 48000, 0, &bridge));
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(57000, true, true, 0, 30576, 34996, 1440, 48000, 0, &bridge));
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(68591, true, false, 0, 30576, 34996, 1440, 48000, 0, &bridge));
    RECOVERY_CHECK(automatic_test_disconnects == 1); // old underrun is consumed

    // 2 Dec 11:59: all measured loss occurs between the 17.884 and 18.884
    // reports, but the queue does not underrun until 20.574. Conservatively
    // place that loss immediately after the earlier report: this is a replay
    // bound, not a claim that the one-second logs identify the exact loss time.
    // By the underrun the rolling history is empty; qualified episode evidence
    // must survive for the bounded drain interval without any invented wait.
    memset(&automatic_recovery, 0, sizeof(automatic_recovery));
    memset(&automatic_input, 0, sizeof(automatic_input));
    automatic_test_disconnects = 0;
    bridge.playback_evicted_frames = 185280;
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(0, true, true, 0, 0, 0, 0, 48000, 0, &bridge));
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(17884, true, false, 0, 0, 0, 0, 48000, 0, &bridge));
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(17885, true, false, 0, 16224, 15427, 0, 48000, 0, &bridge));
    RECOVERY_CHECK(automatic_recovery.collapse_armed && automatic_test_disconnects == 0);
    RECOVERY_CHECK(!automatic_recovery.recent_wait && !automatic_recovery.recent_host);
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(18884, true, false, 0, 16224, 15427, 0, 48000, 0, &bridge));
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(19884, true, false, 0, 16224, 15427, 0, 48000, 0, &bridge));
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(20573, true, false, 0, 16224, 15427, 0, 48000, 0, &bridge));
    RECOVERY_CHECK(automatic_recovery.collapse_armed && !automatic_recovery.window_dropped && !automatic_recovery.window_clipped);
    RECOVERY_CHECK(automatic_recovery_observe_bridge(20574, true, false, 0, 16224, 15427, 480, 48000, 0, &bridge));
    RECOVERY_CHECK(automatic_test_disconnects == 1 && automatic_recovery.cooldown_ms == 15000);
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(20885, true, false, 0, 16224, 15427, 480, 48000, 0, &bridge));
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(23000, true, true, 0, 16224, 15427, 480, 48000, 0, &bridge));
    RECOVERY_CHECK(!automatic_recovery_observe_bridge(35574, true, false, 0, 16224, 15427, 480, 48000, 0, &bridge));
    RECOVERY_CHECK(automatic_test_disconnects == 1 && !automatic_recovery.collapse_armed);

    // Boundaries, intentional disarm, stale input and counter resets suppress
    // the contemporaneous underrun and advance its baseline. None can replay
    // that event as new evidence after the stream becomes active again.
    for (unsigned scenario = 0; scenario < 5; scenario++) {
        memset(&automatic_recovery, 0, sizeof(automatic_recovery));
        memset(&automatic_input, 0, sizeof(automatic_input));
        automatic_test_disconnects = 0;
        bridge.received_qpc = bridge.now_qpc;
        RECOVERY_CHECK(!automatic_recovery_observe_bridge(0, true, true, 0, 0, 0, 960, 48000, 0, &bridge));
        RECOVERY_CHECK(!automatic_recovery_observe_bridge(6000, true, false, 0, 19200, 19200, 960, 48000, 0, &bridge));
        uint64_t underrun = scenario == 3 ? 0 : 1440;
        uint64_t clipped = scenario == 4 ? 0 : 19200;
        if (scenario == 2) bridge.now_qpc += 750000;
        RECOVERY_CHECK(!automatic_recovery_observe_bridge(6001, scenario != 1, scenario == 0,
            0, 19200, clipped, underrun, 48000, 0, &bridge));
        RECOVERY_CHECK(automatic_recovery.pending_reason == PLAYBACK_RECOVERY_NONE);
        bridge.received_qpc = bridge.now_qpc;
        RECOVERY_CHECK(!automatic_recovery_observe_bridge(6002, true, false, 0, 19200, clipped, underrun, 48000, 0, &bridge));
        RECOVERY_CHECK(!automatic_recovery_observe_bridge(12000, true, false, 0, 19200, clipped, underrun, 48000, 0, &bridge));
        RECOVERY_CHECK(!automatic_recovery_observe_bridge(12001, true, false, 0, 38400, clipped + 19200, underrun, 48000, 0, &bridge));
        RECOVERY_CHECK(automatic_test_disconnects == 0);
        RECOVERY_CHECK(automatic_recovery_observe_bridge(12002, true, false, 0, 38400, clipped + 19200, underrun + 480, 48000, 0, &bridge));
        RECOVERY_CHECK(automatic_test_disconnects == 1);
    }
    puts("Automatic playback recovery production dispatch: radio/host captures, damaged reconnect, queue collapse, delayed underrun, exact bridge loss, resets, cooldown, Stop: PASS");
    result = 0;
done:
    automatic_recovery = saved;
    automatic_input = saved_input;
    automatic_recovery_disconnect = saved_disconnect;
#undef RECOVERY_CHECK
    return result;
}


static void dump_sbc_capability(media_codec_information_sbc_t media_codec_sbc){
    printf("    - sampling_frequency: 0x%02x\n", media_codec_sbc.sampling_frequency_bitmap);
    printf("    - channel_mode: 0x%02x\n", media_codec_sbc.channel_mode_bitmap);
    printf("    - block_length: 0x%02x\n", media_codec_sbc.block_length_bitmap);
    printf("    - subbands: 0x%02x\n", media_codec_sbc.subbands_bitmap);
    printf("    - allocation_method: 0x%02x\n", media_codec_sbc.allocation_method_bitmap);
    printf("    - bitpool_value [%d, %d] \n", media_codec_sbc.min_bitpool_value, media_codec_sbc.max_bitpool_value);
}

static void dump_sbc_configuration(avdtp_media_codec_configuration_sbc_t configuration){
    printf("Received media codec configuration:\n");
    printf("    - num_channels: %d\n", configuration.num_channels);
    printf("    - sampling_frequency: %d\n", configuration.sampling_frequency);
    printf("    - channel_mode: %d\n", configuration.channel_mode);
    printf("    - block_length: %d\n", configuration.block_length);
    printf("    - subbands: %d\n", configuration.subbands);
    printf("    - allocation_method: %d\n", configuration.allocation_method);
    printf("    - bitpool_value [%d, %d] \n", configuration.min_bitpool_value, configuration.max_bitpool_value);
}

static void dump_remote_sink_endpoints(void){
    printf("Remote Endpoints:\n");
    int i;
    for (i=0;i<num_remote_seps;i++) {
        printf("- %u. remote seid %u\n", i, remote_seps[i].sep.seid);
    }
}

static int find_remote_seid(uint8_t remote_seid){
    int i;
    for (i=0;i<num_remote_seps;i++){
        if (remote_seps[i].sep.seid == remote_seid){
            return i;
        }
    }
    return -1;
}



#ifdef HAVE_AAC_FDK
static int convert_aac_object_type(int bitmap) {
    switch (bitmap) {
        case AVDTP_AAC_MPEG4_SCALABLE:
            return AOT_AAC_SCAL;
        case AVDTP_AAC_MPEG4_LTP:
            return AOT_AAC_LTP;
        case AVDTP_AAC_MPEG4_LC:
            return AOT_AAC_LC;
        case AVDTP_AAC_MPEG2_LC:
            // https://lists.freedesktop.org/archives/gstreamer-commits/2016-September/096332.html
            return AOT_AAC_LC;
        default:
            printf("invalid aac aot config %d\n", bitmap);
            return 0;
    }
}

static int convert_aac_vbr(int vbr) {
    if (vbr)
        return 4;
    else
        return 0;
}
#endif

static int convert_ldac_sampling_frequency(uint8_t frequency_bitmap) {
    switch (frequency_bitmap) {
    case 1 << 0:
        return 192000;
    case 1 << 1:
        return 176400;
    case 1 << 2:
        return 96000;
    case 1 << 3:
        return 88200;
    case 1 << 4:
        return 48000;
    case 1 << 5:
        return 44100;
    default:
        printf("invalid ldac sampling frequency %d\n", frequency_bitmap);
        return 0;
    }
}

static int convert_ldac_num_channels(uint8_t channel_mode) {
    switch (channel_mode) {
    case 1 << 0: // stereo
    case 1 << 1: // dual channel
        return 2;
    case 1 << 2:
        return 1;
    default:
        printf("error ldac channel mode\n");
        return 0;
    }
}

static void packet_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size){
    if (packet_type != HCI_EVENT_PACKET) return;
    if (hci_event_packet_get_type(packet) != HCI_EVENT_AVDTP_META) return;
    UNUSED(channel);
    UNUSED(size);

    uint8_t signal_identifier;
    uint8_t status;
    avdtp_sep_t sep;
    uint16_t avdtp_cid;
    uint8_t remote_seid;
    int local_remote_seid_index;
    uint32_t vendor_id;
    uint16_t codec_id;
    bd_addr_t address;


    //printf("Current packet event is 0x%02x\n", packet[2]);

    switch (packet[2]){
        case AVDTP_SUBEVENT_SIGNALING_CONNECTION_ESTABLISHED:
            avdtp_subevent_signaling_connection_established_get_bd_addr(packet, address);
            // print info
            printf("Current Device found: %s \n",  bd_addr_to_str(address));
            memcpy(cur_active_device, address, sizeof(bd_addr_t));

            avdtp_cid = avdtp_subevent_signaling_connection_established_get_avdtp_cid(packet);
            status = avdtp_subevent_signaling_connection_established_get_status(packet);
            if (status != 0){
                printf("AVDTP source signaling connection failed: status %d\n", status);
                external_control_diagnostic("AVDTP signaling connection failed: status 0x%02x",status);
                break;
            }
            if(!host_peer_connection_allowed()) {
                avdtp_source_disconnect(avdtp_cid);
                external_control_diagnostic("Discarded late AVDTP signaling connection after Stop");
                break;
            }
            media_tracker.avdtp_cid = avdtp_subevent_signaling_connection_established_get_avdtp_cid(packet);
            printf("AVDTP source signaling connection established: avdtp_cid 0x%02x\n", avdtp_cid);
            external_control_diagnostic("AVDTP signaling connection established");

            allow_switch_slot = false;
            set_led_mode_off();
            // seid selected per argv
            num_remote_seps = 0;
            memset(remote_seps, 0, sizeof(remote_seps));
            selected_remote_sep_index = 0;
            have_ldac_codec_capabilities = false;
            have_aaceld_codec_capabilities = false;
            finish_setup_aac = false;
            status = avdtp_source_discover_stream_endpoints(media_tracker.avdtp_cid);
            a2dp_is_connected_flag = true;

            // Open the AACP channel (PSM 0x1001) to the same AirPods once
            // A2DP signaling is up. Runs after a short settle delay.
            aacp_connect(cur_active_device);

            break;
        
        case AVDTP_SUBEVENT_STREAMING_CONNECTION_ESTABLISHED:
            status = avdtp_subevent_streaming_connection_established_get_status(packet);
            if (status != 0){
                printf("Streaming connection failed: status %d\n", status);
                external_control_diagnostic("AVDTP streaming connection failed: status 0x%02x",status);
                break;
            }
            avdtp_cid = avdtp_subevent_streaming_connection_established_get_avdtp_cid(packet);
            if(!host_peer_connection_allowed()) {
                avdtp_source_disconnect(avdtp_cid);
                external_control_diagnostic("Discarded late AVDTP stream connection after Stop");
                break;
            }
            media_tracker.local_seid = avdtp_subevent_streaming_connection_established_get_local_seid(packet);
            media_tracker.remote_seid = avdtp_subevent_streaming_connection_established_get_remote_seid(packet);
            a2dp_is_connected_flag = true;

            printf("Streaming connection established, avdtp_cid 0x%02x\n", avdtp_cid);
            external_control_diagnostic("AVDTP streaming connection established");

            avdtp_source_start_stream(media_tracker.avdtp_cid, media_tracker.local_seid);
            avrcp_connect((uint8_t *) cur_active_device, &media_tracker.avrcp_cid);
            break;

        case AVDTP_SUBEVENT_SIGNALING_SEP_FOUND:
            memset(&sep, 0, sizeof(avdtp_sep_t));
            sep.seid = avdtp_subevent_signaling_sep_found_get_remote_seid(packet);;
            sep.in_use = avdtp_subevent_signaling_sep_found_get_in_use(packet);
            sep.media_type = avdtp_subevent_signaling_sep_found_get_media_type(packet);
            sep.type = avdtp_subevent_signaling_sep_found_get_sep_type(packet);
            printf("Found sep: seid %u, in_use %d, media type %d, sep type %d (1-SNK)\n", sep.seid, sep.in_use, sep.media_type, sep.type);
            if (sep.type == AVDTP_SINK && num_remote_seps < AVDTP_MAX_SEP_NUM) {
                remote_seps[num_remote_seps].sep = sep;
                num_remote_seps++;
            }
            break;

        case AVDTP_SUBEVENT_SIGNALING_SEP_DICOVERY_DONE:
            if (!num_remote_seps) { printf("No audio sink endpoints found\n"); break; }
            // select remote if there's only a single remote
            if (num_remote_seps == 1){
                media_tracker.remote_seid = remote_seps[0].sep.seid;
                printf("Only one remote Stream Endpoint with SEID %u, select it for initiator commands\n", media_tracker.remote_seid);
            }


            cur_num_remote_seps = 0;
            // find 1st capabilities; should be sbc
            avdtp_source_get_all_capabilities(media_tracker.avdtp_cid, remote_seps[0].sep.seid);

            break;

        case AVDTP_SUBEVENT_SIGNALING_CAPABILITIES_DONE:
            cur_num_remote_seps ++;
            if (cur_num_remote_seps < num_remote_seps){
                printf("\n\n Getting next CAPABILITY \n\n");
                avdtp_source_get_all_capabilities(media_tracker.avdtp_cid, remote_seps[cur_num_remote_seps].sep.seid);
            }else{
                printf("finish scaning CAPABILITIES codecs\n");
                set_next_capablity_and_start_stream();
            }
            break;


        case AVDTP_SUBEVENT_SIGNALING_MEDIA_TRANSPORT_CAPABILITY:
            printf("CAPABILITY - MEDIA_TRANSPORT supported on remote.\n");
            break;
        case AVDTP_SUBEVENT_SIGNALING_REPORTING_CAPABILITY:
            printf("CAPABILITY - REPORTING supported on remote.\n");
            break;
        case AVDTP_SUBEVENT_SIGNALING_RECOVERY_CAPABILITY:
            printf("CAPABILITY - RECOVERY supported on remote: \n");
            printf("    - recovery_type                %d\n", avdtp_subevent_signaling_recovery_capability_get_recovery_type(packet));
            printf("    - maximum_recovery_window_size %d\n", avdtp_subevent_signaling_recovery_capability_get_maximum_recovery_window_size(packet));
            printf("    - maximum_number_media_packets %d\n", avdtp_subevent_signaling_recovery_capability_get_maximum_number_media_packets(packet));
            break;
        case AVDTP_SUBEVENT_SIGNALING_CONTENT_PROTECTION_CAPABILITY:
            printf("CAPABILITY - CONTENT_PROTECTION supported on remote: \n");
            printf("    - cp_type           %d\n", avdtp_subevent_signaling_content_protection_capability_get_cp_type(packet));
            printf("    - cp_type_value_len %d\n", avdtp_subevent_signaling_content_protection_capability_get_cp_type_value_len(packet));
            printf("    - cp_type_value     \'%s\'\n", avdtp_subevent_signaling_content_protection_capability_get_cp_type_value(packet));
            break;
        case AVDTP_SUBEVENT_SIGNALING_MULTIPLEXING_CAPABILITY:
            printf("CAPABILITY - MULTIPLEXING supported on remote: \n");
            printf("    - fragmentation                  %d\n", avdtp_subevent_signaling_multiplexing_capability_get_fragmentation(packet));
            printf("    - transport_identifiers_num      %d\n", avdtp_subevent_signaling_multiplexing_capability_get_transport_identifiers_num(packet));
            printf("    - transport_session_identifier_1 %d\n", avdtp_subevent_signaling_multiplexing_capability_get_transport_session_identifier_1(packet));
            printf("    - transport_session_identifier_2 %d\n", avdtp_subevent_signaling_multiplexing_capability_get_transport_session_identifier_2(packet));
            printf("    - transport_session_identifier_3 %d\n", avdtp_subevent_signaling_multiplexing_capability_get_transport_session_identifier_3(packet));
            printf("    - tcid_1                         %d\n", avdtp_subevent_signaling_multiplexing_capability_get_tcid_1(packet));
            printf("    - tcid_2                         %d\n", avdtp_subevent_signaling_multiplexing_capability_get_tcid_2(packet));
            printf("    - tcid_3                         %d\n", avdtp_subevent_signaling_multiplexing_capability_get_tcid_3(packet));
            break;
        case AVDTP_SUBEVENT_SIGNALING_DELAY_REPORTING_CAPABILITY:
            printf("CAPABILITY - DELAY_REPORTING supported on remote.\n");
            break;
        case AVDTP_SUBEVENT_SIGNALING_DELAY_REPORT:
            printf("DELAY_REPORT received: %d.%0d ms, local seid %d\n", 
                avdtp_subevent_signaling_delay_report_get_delay_100us(packet)/10, avdtp_subevent_signaling_delay_report_get_delay_100us(packet)%10,
                avdtp_subevent_signaling_delay_report_get_local_seid(packet));
            if (media_event_is_current(avdtp_subevent_signaling_delay_report_get_avdtp_cid(packet),
                    avdtp_subevent_signaling_delay_report_get_local_seid(packet))) {
                external_control_diagnostic("Media sink delay report: delay_100us=%u (peer-reported, not measured acoustic latency)",
                    avdtp_subevent_signaling_delay_report_get_delay_100us(packet));
            }
            break;
        case AVDTP_SUBEVENT_SIGNALING_HEADER_COMPRESSION_CAPABILITY:
            printf("CAPABILITY - HEADER_COMPRESSION supported on remote: \n");
            printf("    - back_ch   %d\n", avdtp_subevent_signaling_header_compression_capability_get_back_ch(packet));
            printf("    - media     %d\n", avdtp_subevent_signaling_header_compression_capability_get_media(packet));
            printf("    - recovery  %d\n", avdtp_subevent_signaling_header_compression_capability_get_recovery(packet));
            break;

        case AVDTP_SUBEVENT_SIGNALING_MEDIA_CODEC_SBC_CAPABILITY:{
            // cache
            remote_seid = avdtp_subevent_signaling_media_codec_sbc_capability_get_remote_seid(packet);
            local_remote_seid_index = find_remote_seid(remote_seid);
            if (local_remote_seid_index < 0 || size > sizeof(remote_seps[0].media_codec_event)) break;
            (void) memcpy(remote_seps[local_remote_seid_index].media_codec_event, packet, size);
            remote_seps[local_remote_seid_index].sep.capabilities.media_codec.media_codec_type = AVDTP_CODEC_SBC;
            remote_seps[local_remote_seid_index].have_media_codec_apabilities = true;

            printf("CAPABILITY - MEDIA_CODEC: SBC, remote seid %u: \n", remote_seid);

            media_codec_information_sbc_t   sbc_capability;
            sbc_capability.sampling_frequency_bitmap = avdtp_subevent_signaling_media_codec_sbc_capability_get_sampling_frequency_bitmap(packet);
            sbc_capability.channel_mode_bitmap = avdtp_subevent_signaling_media_codec_sbc_capability_get_channel_mode_bitmap(packet);
            sbc_capability.block_length_bitmap = avdtp_subevent_signaling_media_codec_sbc_capability_get_block_length_bitmap(packet);
            sbc_capability.subbands_bitmap = avdtp_subevent_signaling_media_codec_sbc_capability_get_subbands_bitmap(packet);
            sbc_capability.allocation_method_bitmap = avdtp_subevent_signaling_media_codec_sbc_capability_get_allocation_method_bitmap(packet);
            sbc_capability.min_bitpool_value = avdtp_subevent_signaling_media_codec_sbc_capability_get_min_bitpool_value(packet);
            sbc_capability.max_bitpool_value = avdtp_subevent_signaling_media_codec_sbc_capability_get_max_bitpool_value(packet);
            dump_sbc_capability(sbc_capability);

            break;
        }

        case AVDTP_SUBEVENT_SIGNALING_MEDIA_CODEC_MPEG_AUDIO_CAPABILITY:
            // cache
            remote_seid = avdtp_subevent_signaling_media_codec_sbc_capability_get_remote_seid(packet);
            local_remote_seid_index = find_remote_seid(remote_seid);
            if (local_remote_seid_index < 0 || size > sizeof(remote_seps[0].media_codec_event)) break;
            (void) memcpy(remote_seps[local_remote_seid_index].media_codec_event, packet, size);
            remote_seps[local_remote_seid_index].sep.capabilities.media_codec.media_codec_type = AVDTP_CODEC_MPEG_1_2_AUDIO;
            remote_seps[local_remote_seid_index].have_media_codec_apabilities = true;
            printf("CAPABILITY - MEDIA_CODEC: MPEG AUDIO, remote seid %u: \n", remote_seid);

            break;

        case AVDTP_SUBEVENT_SIGNALING_MEDIA_CODEC_MPEG_AAC_CAPABILITY: {
            // cache
            remote_seid = avdtp_subevent_signaling_media_codec_sbc_capability_get_remote_seid(packet);
            local_remote_seid_index = find_remote_seid(remote_seid);
            if (local_remote_seid_index < 0 || size > sizeof(remote_seps[0].media_codec_event)) break;
            (void) memcpy(remote_seps[local_remote_seid_index].media_codec_event, packet, size);
            remote_seps[local_remote_seid_index].sep.capabilities.media_codec.media_codec_type = AVDTP_CODEC_MPEG_2_4_AAC;
            remote_seps[local_remote_seid_index].have_media_codec_apabilities = true;
            printf("CAPABILITY - MEDIA_CODEC: MPEG AAC, remote seid %u: \n", remote_seid);

            avdtp_media_codec_capabilities_aac_t aac_capabilities;
            aac_capabilities.sampling_frequency_bitmap = a2dp_subevent_signaling_media_codec_mpeg_aac_capability_get_sampling_frequency_bitmap(packet);
            aac_capabilities.object_type_bitmap = a2dp_subevent_signaling_media_codec_mpeg_aac_capability_get_object_type_bitmap(packet);
            aac_capabilities.channels_bitmap = a2dp_subevent_signaling_media_codec_mpeg_aac_capability_get_channels_bitmap(packet);
            aac_capabilities.bit_rate = a2dp_subevent_signaling_media_codec_mpeg_aac_capability_get_bit_rate(packet);
            aac_capabilities.vbr = a2dp_subevent_signaling_media_codec_mpeg_aac_capability_get_vbr(packet);
            printf("A2DP Source: Received AAC capabilities! Sampling frequency bitmap: 0x%04x, object type %u, channel mode %u, bitrate %u, vbr: %u\n",
                   aac_capabilities.sampling_frequency_bitmap, aac_capabilities.object_type_bitmap, aac_capabilities.channels_bitmap,
                   aac_capabilities.bit_rate, aac_capabilities.vbr);
            aac_bit_rate = aac_capabilities.bit_rate;
            break;
        }

        case AVDTP_SUBEVENT_SIGNALING_MEDIA_CODEC_ATRAC_CAPABILITY:
            // cache
            remote_seid = avdtp_subevent_signaling_media_codec_sbc_capability_get_remote_seid(packet);
            local_remote_seid_index = find_remote_seid(remote_seid);
            if (local_remote_seid_index < 0 || size > sizeof(remote_seps[0].media_codec_event)) break;
            (void) memcpy(remote_seps[local_remote_seid_index].media_codec_event, packet, size);
            remote_seps[local_remote_seid_index].sep.capabilities.media_codec.media_codec_type = AVDTP_CODEC_ATRAC_FAMILY;
            remote_seps[local_remote_seid_index].have_media_codec_apabilities = true;
            printf("CAPABILITY - MEDIA_CODEC: ATRAC, remote seid %u: \n", remote_seid);

            break;

        case AVDTP_SUBEVENT_SIGNALING_MEDIA_CODEC_OTHER_CAPABILITY:
            // cache
            remote_seid = avdtp_subevent_signaling_media_codec_sbc_capability_get_remote_seid(packet);
            local_remote_seid_index = find_remote_seid(remote_seid);
            if (local_remote_seid_index < 0 || size > sizeof(remote_seps[0].media_codec_event)) break;
            (void) memcpy(remote_seps[local_remote_seid_index].media_codec_event, packet, size);
            remote_seps[local_remote_seid_index].sep.capabilities.media_codec.media_codec_type  = AVDTP_CODEC_NON_A2DP;
            remote_seps[local_remote_seid_index].have_media_codec_apabilities = true;
            const uint8_t *media_info = avdtp_subevent_signaling_media_codec_other_capability_get_media_codec_information(packet);
            vendor_id = get_vendor_id(media_info);
            codec_id = get_codec_id(media_info);

            remote_seps[local_remote_seid_index].vendor_id = vendor_id;
            remote_seps[local_remote_seid_index].codec_id = codec_id;

            if (vendor_id == A2DP_CODEC_VENDOR_ID_SONY && codec_id == A2DP_SONY_CODEC_LDAC)
            {
                have_ldac_codec_capabilities = true;
                printf("CAPABILITY - LDAC, remote seid %u\n", remote_seid);
            }
            else if (vendor_id == A2DP_CODEC_VENDOR_ID_APPLE && codec_id == A2DP_APPLE_CODEC_AAC_ELD)
            {
                have_aaceld_codec_capabilities = true;
                printf("CAPABILITY - Apple AAC-ELD, remote seid %u\n", remote_seid);
                uint16_t info_len = avdtp_subevent_signaling_media_codec_other_capability_get_media_codec_information_len(packet);
                printf("  raw bytes (%u): ", info_len);
                for (int k = 0; k < info_len; k++) {
                    printf("%02x ", media_info[k]);
                }
                printf("\n");
            }
            else {
                printf("CAPABILITY - MEDIA_CODEC: OTHER, remote seid %u: \n", remote_seid);
                printf("vendor_id 0x%04x: \n", vendor_id);
                printf("codec_id: 0x%04x: \n", codec_id);
            }

            break;

        case AVDTP_SUBEVENT_SIGNALING_MEDIA_CODEC_SBC_CONFIGURATION:{
            printf("Set configuration and init encoder\n");
            avdtp_media_codec_configuration_sbc_t sbc_configuration;
            sbc_configuration.reconfigure = avdtp_subevent_signaling_media_codec_sbc_configuration_get_reconfigure(packet);
            sbc_configuration.num_channels = avdtp_subevent_signaling_media_codec_sbc_configuration_get_num_channels(packet);
            sbc_configuration.sampling_frequency = avdtp_subevent_signaling_media_codec_sbc_configuration_get_sampling_frequency(packet);
            sbc_configuration.block_length = avdtp_subevent_signaling_media_codec_sbc_configuration_get_block_length(packet);
            sbc_configuration.subbands = avdtp_subevent_signaling_media_codec_sbc_configuration_get_subbands(packet);
            sbc_configuration.min_bitpool_value = avdtp_subevent_signaling_media_codec_sbc_configuration_get_min_bitpool_value(packet);
            sbc_configuration.max_bitpool_value = avdtp_subevent_signaling_media_codec_sbc_configuration_get_max_bitpool_value(packet);
            
            avdtp_channel_mode_t channel_mode = (avdtp_channel_mode_t) avdtp_subevent_signaling_media_codec_sbc_configuration_get_channel_mode(packet);
            avdtp_sbc_allocation_method_t allocation_method = (avdtp_sbc_allocation_method_t) avdtp_subevent_signaling_media_codec_sbc_configuration_get_allocation_method(packet);
            
            // Map Bluetooth spec definition to SBC Encoder expected input
            sbc_configuration.allocation_method = (btstack_sbc_allocation_method_t)(((uint8_t) allocation_method) - 1);
            switch (channel_mode){
                case AVDTP_CHANNEL_MODE_JOINT_STEREO:
                    sbc_configuration.channel_mode = SBC_CHANNEL_MODE_JOINT_STEREO;
                    sbc_configuration.num_channels = 2;
                    break;
                case AVDTP_CHANNEL_MODE_STEREO:
                    sbc_configuration.channel_mode = SBC_CHANNEL_MODE_STEREO;
                    sbc_configuration.num_channels = 2;
                    break;
                case AVDTP_CHANNEL_MODE_DUAL_CHANNEL:
                    sbc_configuration.channel_mode = SBC_CHANNEL_MODE_DUAL_CHANNEL;
                    sbc_configuration.num_channels = 2;
                    break;
                case AVDTP_CHANNEL_MODE_MONO:
                    sbc_configuration.channel_mode = SBC_CHANNEL_MODE_MONO;
                    sbc_configuration.num_channels = 1;
                    break;
                default:
                    btstack_assert(false);
                    break;
            }
            dump_sbc_configuration(sbc_configuration);

            configure_sample_rate(sc.sampling_frequency);
            btstack_sbc_encoder_init(&sbc_encoder_state, SBC_MODE_STANDARD, 
                sbc_configuration.block_length, sbc_configuration.subbands, 
                sbc_configuration.allocation_method, sbc_configuration.sampling_frequency, 
                sbc_configuration.max_bitpool_value,
                sbc_configuration.channel_mode);

            audio_timer_interval = 10;

            audio_slot_queue_configure_with_count(btstack_sbc_encoder_num_audio_frames(), AUDIO_SLOT_COUNT_SBC);

            cur_codec = 1;

            avdtp_source_open_stream(media_tracker.avdtp_cid, media_tracker.local_seid, media_tracker.remote_seid);
            break;
        }

        case AVDTP_SUBEVENT_SIGNALING_MEDIA_CODEC_MPEG_AAC_CONFIGURATION: {
            printf("Set configuration and init encoder\n");

            if(!finish_setup_aac){
                break;
            }
            avdtp_configuration_mpeg_aac_t aac_configuration;
            // avdtp_media_codec_configuration_aac_t aac_configuration;
            aac_configuration.sampling_frequency = a2dp_subevent_signaling_media_codec_mpeg_aac_configuration_get_sampling_frequency(
                    packet);
            aac_configuration.object_type = a2dp_subevent_signaling_media_codec_mpeg_aac_configuration_get_object_type(
                    packet);
            aac_configuration.channels = a2dp_subevent_signaling_media_codec_mpeg_aac_configuration_get_num_channels(
                    packet);
            aac_configuration.bit_rate = a2dp_subevent_signaling_media_codec_mpeg_aac_configuration_get_bit_rate(
                    packet);
            aac_configuration.vbr = a2dp_subevent_signaling_media_codec_mpeg_aac_configuration_get_vbr(packet);

            printf("A2DP Source: Received AAC configuration! Sampling frequency: %u, object type %u, channel mode %u, bitrate %u, vbr: %u\n",
                   aac_configuration.sampling_frequency, aac_configuration.object_type, aac_configuration.channels,
                   aac_configuration.bit_rate, aac_configuration.vbr);

           int aot = convert_aac_object_type(aac_configuration.object_type);

           int vbr = convert_aac_vbr(aac_configuration.vbr);

           //aac_configuration.bit_rate = aac_bit_rate;

            if (aac_bit_rate > max_aac_bit_rate){
                aac_configuration.bit_rate = max_aac_bit_rate;
            } else {
                aac_configuration.bit_rate = aac_bit_rate;
            }


            //init encoder
            AACENC_ERROR err;
            if ((err = aacEncOpen(&handleAAC, 0x01, aac_configuration.channels)) != AACENC_OK) {
                printf("Couldn't open AAC encoder: %d\n", err);
                break;
            }
            if ((err = aacEncoder_SetParam(handleAAC, AACENC_AOT, 2)) != AACENC_OK) {
                printf("Couldn't set audio object type: %d\n", err);
                break;
            }
            if ((err = aacEncoder_SetParam(handleAAC, AACENC_BITRATE, aac_configuration.bit_rate)) != AACENC_OK) {
                printf("Couldn't set bitrate: %d\n", err);
                break;
            }
            if ((err = aacEncoder_SetParam(handleAAC, AACENC_SAMPLERATE, aac_configuration.sampling_frequency)) !=
                AACENC_OK) {
                printf("Couldn't set sampling rate: %d\n", err);
                break;
            }
            if ((err = aacEncoder_SetParam(handleAAC, AACENC_CHANNELMODE, aac_configuration.channels)) != AACENC_OK) {
                printf("Couldn't set channel mode: %d\n", err);
                break;
            }
            if (aac_configuration.vbr) {
                if ((err = aacEncoder_SetParam(handleAAC, AACENC_BITRATEMODE, vbr)) != AACENC_OK) {
                    printf("Couldn't set VBR bitrate mode %u: %d\n", aac_configuration.vbr, err);
                    break;
                }
            }
            if ((err = aacEncoder_SetParam(handleAAC, AACENC_AFTERBURNER, false)) != AACENC_OK) {
                printf("Couldn't enable afterburner: %d\n", err);
                break;
            }
            if ((err = aacEncoder_SetParam(handleAAC, AACENC_TRANSMUX, TT_MP4_LATM_MCP1)) != AACENC_OK) {
                printf("Couldn't enable LATM transport type: %d\n", err);
                break;
            }
            if ((err = aacEncoder_SetParam(handleAAC, AACENC_HEADER_PERIOD, 1)) != AACENC_OK) {
                printf("Couldn't set LATM header period: %d\n", err);
                break;
            }
            if ((err = aacEncoder_SetParam(handleAAC, AACENC_AUDIOMUXVER, 1)) != AACENC_OK) {
                printf("Couldn't set LATM version: %d\n", err);
                break;
            }
            if ((err = aacEncEncode(handleAAC, NULL, NULL, NULL, NULL)) != AACENC_OK) {
                printf("Couldn't initialize AAC encoder: %d\n", err);
                break;
            }
            if ((err = aacEncInfo(handleAAC, &aacinf)) != AACENC_OK) {
                printf("Couldn't get encoder info: %d\n", err);
                break;
            }
            current_sample_rate = aac_configuration.sampling_frequency;
            printf("AAC setup complete\n", err);

            audio_timer_interval = aac_audio_timer_interval;

            audio_slot_queue_configure_with_count(acc_num_simples, AUDIO_SLOT_COUNT_AAC);

            cur_codec = 2;

            avdtp_source_open_stream(media_tracker.avdtp_cid, media_tracker.local_seid, media_tracker.remote_seid);

            break;
        }

        case AVDTP_SUBEVENT_SIGNALING_MEDIA_CODEC_MPEG_AUDIO_CONFIGURATION:
        case AVDTP_SUBEVENT_SIGNALING_MEDIA_CODEC_ATRAC_CONFIGURATION:
            // TODO: handle other configuration event
            printf("Config not handled for %s\n", codec_name_for_type(remote_seps[selected_remote_sep_index].sep.capabilities.media_codec.media_codec_type));
            break;
        case AVDTP_SUBEVENT_SIGNALING_MEDIA_CODEC_OTHER_CONFIGURATION:
            printf("Received other configuration\n");
            uint8_t *codec_info = (uint8_t *) a2dp_subevent_signaling_media_codec_other_configuration_get_media_codec_information(packet);

            vendor_id = get_vendor_id(codec_info);
            codec_id = get_codec_id(codec_info);

            // LDAC
            if (vendor_id == A2DP_CODEC_VENDOR_ID_SONY && codec_id == A2DP_SONY_CODEC_LDAC) {

                ldac_configuration.reconfigure = a2dp_subevent_signaling_media_codec_other_configuration_get_reconfigure(packet);
                ldac_configuration.sampling_frequency = codec_info[6];
                ldac_configuration.channel_mode = codec_info[7];
                //ldac_configuration.sampling_frequency = 44100;
                ldac_configuration.sampling_frequency = convert_ldac_sampling_frequency(ldac_configuration.sampling_frequency);
                //ldac_configuration.num_channels = convert_ldac_num_channels(ldac_configuration.channel_mode);
                ldac_configuration.num_channels = 2;

                printf("A2DP Source: Received LDAC configuration! Sampling frequency: %d, channel mode: %d channels: %d\n",
                        ldac_configuration.sampling_frequency, ldac_configuration.channel_mode, ldac_configuration.num_channels);

                handleLDAC = ldacBT_get_handle();
                if (handleLDAC == NULL) {
                    printf("Failed to get LDAC handle\n");
                    break;
                }

                // init ldac encoder
                int mtu = 1536; // minimal required mtu
                if (ldacBT_init_handle_encode(handleLDAC, mtu, LDACBT_EQMID_SQ, ldac_configuration.channel_mode,
                            LDACBT_SMPL_FMT_S16, ldac_configuration.sampling_frequency) == -1) {
                    printf("Couldn't initialize LDAC encoder: %d\n", ldacBT_get_error_code(handleLDAC));
                    break;
                }
                // HQ -> audio_timer_interval = 1
                // SQ -> audio_timer_interval <= 5
                // MQ -> audio_timer_interval <= 10
                audio_timer_interval = 1;
                current_sample_rate = ldac_configuration.sampling_frequency;
                printf("current LDAC sampling rate is %d \n", current_sample_rate);

                audio_slot_queue_configure_with_count(LDACBT_ENC_LSU, AUDIO_SLOT_COUNT_LDAC);

                cur_codec = 3;

                avdtp_source_open_stream(media_tracker.avdtp_cid, media_tracker.local_seid, media_tracker.remote_seid);

            }
            // Apple AAC-ELD
            else if (vendor_id == A2DP_CODEC_VENDOR_ID_APPLE && codec_id == A2DP_APPLE_CODEC_AAC_ELD) {
                printf("A2DP Source: Received Apple AAC-ELD configuration!\n");
                printf("  raw config bytes: ");
                uint16_t config_info_len = a2dp_subevent_signaling_media_codec_other_configuration_get_media_codec_information_len(packet);
                for (int k = 0; k < config_info_len; k++) {
                    printf("%02x ", codec_info[k]);
                }
                printf("\n");

                // Init FDK-AAC encoder for AAC-ELD (AOT 39)
                AACENC_ERROR err;
                // Close previous encoder if reconnecting
                if (handleAAC != NULL) {
                    aacEncClose(&handleAAC);
                    handleAAC = NULL;
                }
                if ((err = aacEncOpen(&handleAAC, 0x01, 2)) != AACENC_OK) {
                    printf("Couldn't open AAC-ELD encoder: %d\n", err);
                    break;
                }
                if ((err = aacEncoder_SetParam(handleAAC, AACENC_AOT, 39)) != AACENC_OK) {
                    printf("Couldn't set AAC-ELD AOT: %d\n", err);
                    break;
                }
                // 265kbps CBR, ~240 bytes/frame at 480 samples
                // 3*(4+240) = 732 < 986 MTU, with BT overhead ~220kbps < 256kbps link
                if ((err = aacEncoder_SetParam(handleAAC, AACENC_BITRATE, 265000)) != AACENC_OK) {
                    printf("Couldn't set AAC-ELD bitrate: %d\n", err);
                    break;
                }
                if ((err = aacEncoder_SetParam(handleAAC, AACENC_SAMPLERATE, 48000)) != AACENC_OK) {
                    printf("Couldn't set AAC-ELD sample rate: %d\n", err);
                    break;
                }
                if ((err = aacEncoder_SetParam(handleAAC, AACENC_CHANNELMODE, 2)) != AACENC_OK) {
                    printf("Couldn't set AAC-ELD channel mode: %d\n", err);
                    break;
                }
                // 480 samples = 10ms at 48kHz (AAC-ELD-Stereo48K-10ms mode 130)
                if ((err = aacEncoder_SetParam(handleAAC, AACENC_GRANULE_LENGTH, 480)) != AACENC_OK) {
                    printf("Couldn't set AAC-ELD frame size: %d\n", err);
                    break;
                }
                if ((err = aacEncoder_SetParam(handleAAC, AACENC_SBR_MODE, 0)) != AACENC_OK) {
                    printf("Couldn't set AAC-ELD SBR mode: %d\n", err);
                    break;
                }
                if ((err = aacEncoder_SetParam(handleAAC, AACENC_BITRATEMODE, 0)) != AACENC_OK) {
                    printf("Couldn't set AAC-ELD VBR mode: %d\n", err);
                    break;
                }
                if ((err = aacEncoder_SetParam(handleAAC, AACENC_AFTERBURNER, 0)) != AACENC_OK) {
                    printf("Couldn't disable AAC-ELD afterburner: %d\n", err);
                    break;
                }
                // Raw access units with Apple 4-byte per-frame header
                if ((err = aacEncoder_SetParam(handleAAC, AACENC_TRANSMUX, TT_MP4_RAW)) != AACENC_OK) {
                    printf("Couldn't set AAC-ELD transport: %d\n", err);
                    break;
                }
                if ((err = aacEncEncode(handleAAC, NULL, NULL, NULL, NULL)) != AACENC_OK) {
                    printf("Couldn't initialize AAC-ELD encoder: %d\n", err);
                    break;
                }
                if ((err = aacEncInfo(handleAAC, &aacinf)) != AACENC_OK) {
                    printf("Couldn't get AAC-ELD encoder info: %d\n", err);
                    break;
                }

                printf("AAC-ELD setup complete! frameLength=%d, inputChannels=%d\n",
                       aacinf.frameLength, aacinf.inputChannels);

                current_sample_rate = 48000;
                acc_num_simples = aacinf.frameLength;  // use actual frame size from encoder
                audio_timer_interval = 2;

                printf("AAC-ELD acc_num_simples=%d\n", acc_num_simples);

                audio_slot_queue_configure_with_count(acc_num_simples, AUDIO_SLOT_COUNT_ELD);

                // Core 1 path exists, but FDK-AAC is currently encoded on Core 0.
                aaceld_frame_sequence = 1;
                core1_encoder_active = false;
                printf("AAC-ELD Core 0 encoder active\n");

                cur_codec = 4;  // new codec ID for AAC-ELD

                avdtp_source_open_stream(media_tracker.avdtp_cid, media_tracker.local_seid, media_tracker.remote_seid);
            }
            else
            {
                printf("Config not handled for %s\n", codec_name_for_type(remote_seps[selected_remote_sep_index].sep.capabilities.media_codec.media_codec_type));
            }
            break;

        case AVDTP_SUBEVENT_STREAMING_CAN_SEND_MEDIA_PACKET_NOW:
            if (media_event_is_current(
                    avdtp_subevent_streaming_can_send_media_packet_now_get_avdtp_cid(packet),
                    avdtp_subevent_streaming_can_send_media_packet_now_get_local_seid(packet)) &&
                stream_recovery_can_send(&stream_recovery, media_endpoint_is_streaming(&media_tracker)) &&
                media_tracker.codec_ready_to_send && media_tracker.codec_storage_count > 0) {
                a2dp_demo_send_media_packet();
            }
            break;  


        case AVDTP_SUBEVENT_SIGNALING_ACCEPT:
            if (!media_event_is_current(avdtp_subevent_signaling_accept_get_avdtp_cid(packet),
                                        avdtp_subevent_signaling_accept_get_local_seid(packet))) break;
            signal_identifier = avdtp_subevent_signaling_accept_get_signal_identifier(packet);
            if (is_cmd_triggered_localy){
                is_cmd_triggered_localy = 0;
                printf("AVDTP Source command accepted\n");
            }
            
            switch (signal_identifier){
                case AVDTP_SI_OPEN:
                    break;
                case AVDTP_SI_SET_CONFIGURATION:
                    break;
                case  AVDTP_SI_START:
                    printf("Stream started.\n");
                    external_control_diagnostic("Media START accepted: initiator=%u endpoint_streaming=%u",
                        avdtp_subevent_signaling_accept_get_is_initiator(packet), media_endpoint_is_streaming(&media_tracker));
                    stream_recovery_start_accepted(&stream_recovery, media_endpoint_is_streaming(&media_tracker));
                    if (finish_scan_avdtp_codec){
                        a2dp_demo_timer_start(&media_tracker);
                        if (is_streaming) start_led_blink();
                    }
                    break;
                case AVDTP_SI_SUSPEND: {
                    printf("Stream paused.\n");
                    external_control_diagnostic("Media SUSPEND accepted: initiator=%u; waiting for accepted START",
                        avdtp_subevent_signaling_accept_get_is_initiator(packet));
                    a2dp_demo_timer_pause(&media_tracker);
                    break;
                }
                case AVDTP_SI_ABORT:
                case AVDTP_SI_CLOSE:
                    printf("Stream released.\n");
                    a2dp_demo_timer_stop(&media_tracker);
                    break;
                default:
                    break;
            }
            break;

        case AVDTP_SUBEVENT_SIGNALING_REJECT:
            if (!media_event_is_current(avdtp_subevent_signaling_reject_get_avdtp_cid(packet),
                                        avdtp_subevent_signaling_reject_get_local_seid(packet)) ||
                !avdtp_subevent_signaling_reject_get_is_initiator(packet)) break;
            signal_identifier = avdtp_subevent_signaling_reject_get_signal_identifier(packet);
            printf("Rejected %s\n", avdtp_si2str(signal_identifier));
            external_control_diagnostic("Media signaling rejected: signal=%u", signal_identifier);
            // A rejected START leaves the endpoint OPEN, even with signaling connected.
            if (signal_identifier == AVDTP_SI_SUSPEND || signal_identifier == AVDTP_SI_START) {
                a2dp_demo_timer_pause(&media_tracker);
            }
            break;
        case AVDTP_SUBEVENT_SIGNALING_GENERAL_REJECT:
            if (!media_event_is_current(avdtp_subevent_signaling_general_reject_get_avdtp_cid(packet),
                                        avdtp_subevent_signaling_general_reject_get_local_seid(packet)) ||
                !avdtp_subevent_signaling_general_reject_get_is_initiator(packet)) break;
            signal_identifier = avdtp_subevent_signaling_general_reject_get_signal_identifier(packet);
            printf("Rejected %s\n", avdtp_si2str(signal_identifier));
            external_control_diagnostic("Media signaling general reject: signal=%u", signal_identifier);
            if (signal_identifier == AVDTP_SI_SUSPEND || signal_identifier == AVDTP_SI_START) {
                a2dp_demo_timer_pause(&media_tracker);
            }
            break;
        case AVDTP_SUBEVENT_STREAMING_CONNECTION_RELEASED:
            a2dp_demo_timer_stop(&media_tracker);
            printf("Streaming connection released.\n");
            set_led_mode_off();
            is_streaming = false;
            break;
        case AVDTP_SUBEVENT_SIGNALING_CONNECTION_RELEASED:
            aacp_disconnect();
            a2dp_demo_timer_stop(&media_tracker);
            finish_scan_avdtp_codec = false;
            a2dp_is_connected_flag = false;
            cur_capability = 0;
            set_led_mode_off();
            have_ldac_codec_capabilities = false;
            have_aaceld_codec_capabilities = false;
            finish_setup_aac = false;
            printf("Signaling connection released.\n");
            break;
        default:
            break;
    }
}

void increase_vol_by_key(void){
    unsigned value=volume_sync_desired()+10u;
    volume_sync_local_set((uint8_t)(value>127?127:value),btstack_run_loop_get_time_ms());
}
void decrease_vol_by_key(void){
    unsigned value=volume_sync_desired();
    volume_sync_local_set((uint8_t)(value<10?0:value-10),btstack_run_loop_get_time_ms());
}

#ifdef HAVE_BTSTACK_STDIN

static void show_usage(void){
    bd_addr_t      iut_address;
    gap_local_bd_addr(iut_address);
    printf("\n--- Bluetooth AVDTP SOURCE Test Console %s ---\n", bd_addr_to_str(iut_address));
    printf("c      - create connection to addr %s\n", get_device_addr_string());
    printf("C      - disconnect\n");
    printf("D      - Delete linked list\n");
    printf("z      - select remote endpoint\n");
    printf("g      - set_next_capablity_and_start_stream  %u\n", media_tracker.remote_seid);
    printf("a      - get all capabilities for remote seid %u\n", media_tracker.remote_seid);
    printf("s      - set configuration    for remote seid %u\n", media_tracker.remote_seid);
    printf("f      - get configuration    for remote seid %u\n", media_tracker.remote_seid);
    printf("R      - reconfigure stream   for remote seid %u\n", media_tracker.remote_seid);
    printf("o      - open stream          for remote seid %u\n", media_tracker.remote_seid);
    printf("m      - start stream         for remote seid %u\n", media_tracker.remote_seid);
    printf("A      - abort stream         for remote seid %u\n", media_tracker.remote_seid);
    printf("S      - stop stream          for remote seid %u\n", media_tracker.remote_seid);
    printf("P      - suspend stream       for remote seid %u\n", media_tracker.remote_seid);
    printf("l      - set up ladc          for remote seid %u\n", media_tracker.remote_seid);
    printf("u      - set up sbc           for remote seid %u\n", media_tracker.remote_seid);
    printf("Ctrl-c - exit\n");
    printf("---\n");
}


void set_bt_volume(int16_t val){
    int value=(val*2+100)*127/100;
    volume_sync_local_set((uint8_t)(value<0?0:value>127?127:value),btstack_run_loop_get_time_ms());
}

static void stdin_process(char cmd){
    uint8_t status = ERROR_CODE_SUCCESS;
    is_cmd_triggered_localy = 1;
    static bool enter_remote_seid_index = false;

    if (enter_remote_seid_index){
        if ((cmd < '0') || (cmd > '9')) return;
        uint8_t index = cmd - '0';
        if (index >= num_remote_seps){
            printf("Index too high, try again\n");
            return;
        }
        enter_remote_seid_index = false;
        selected_remote_sep_index = index;
        media_tracker.remote_seid = remote_seps[selected_remote_sep_index].sep.seid;
        printf("Selected Remote Stream Endpoint with SEID %u\n",  media_tracker.remote_seid);
        return;
    }

    switch (cmd){
        case 'c':
            printf("Establish AVDTP Source connection to %s\n", get_device_addr_string());
            status = avdtp_source_connect((uint8_t *) get_device_addr(), &media_tracker.avdtp_cid);
            break;
        case 'C':
            printf("Disconnect AVDTP Source\n");
            status = avdtp_source_disconnect(media_tracker.avdtp_cid);
            break;
        case 'D':
            printf("Deleting all link keys\n");
            gap_delete_all_link_keys();
            printf("Finished\n");
            break;
        case 'g':
            printf("set_next_capablity_and_start_stream with seid %d\n", media_tracker.remote_seid);
            set_next_capablity_and_start_stream();
            break;
        case 'a':
            printf("Get all capabilities of stream endpoint with seid %d\n", media_tracker.remote_seid);
            status = avdtp_source_get_all_capabilities(media_tracker.avdtp_cid, media_tracker.remote_seid);
            break;
        case 'f':
            printf("Get configuration of stream endpoint with seid %d\n", media_tracker.remote_seid);
            status = avdtp_source_get_configuration(media_tracker.avdtp_cid, media_tracker.remote_seid);
            break;
        case 'z':
            if (num_remote_seps == 0){
                printf("Remote Stream Endpoints not discovered yet, please discover stream endpoints first\n");
                break;
            }
            dump_remote_sink_endpoints();
            printf("Please enter index of remote stream endpoint:\n");
            enter_remote_seid_index = true;
            break;

        case 's':{
            //status = set_configuration();
            break;
        }
        case 'R':{
            if (num_remote_seps == 0){
                printf("Remote Stream Endpoints not discovered yet, please discover stream endpoints first\n");
                break;
            }
            if (remote_seps[selected_remote_sep_index].have_media_codec_apabilities == false){
                printf("Remote Stream Endpoints Media Codec Capabilities not received yet, please get (all) capabilities for stream endpoint with seid %u first\n",  media_tracker.remote_seid);
                break;
            }
            printf("Reconfigure stream endpoint with seid %d\n", media_tracker.remote_seid);
            avdtp_media_codec_type_t media_codec_type = remote_seps[selected_remote_sep_index].sep.capabilities.media_codec.media_codec_type;
            avdtp_capabilities_t new_configuration;
            new_configuration.media_codec.media_type = AVDTP_AUDIO;

            uint16_t new_sampling_frequency = 44100;
            switch (current_sample_rate){
                case 44100:
                    new_sampling_frequency = 48000;
                    break;
                default:
                    break;
            }

            switch (media_codec_type){
                case AVDTP_CODEC_SBC:
                    avdtp_config_sbc_set_sampling_frequency(media_codec_config_data, new_sampling_frequency);
                    break;
                case AVDTP_CODEC_MPEG_1_2_AUDIO:
                    avdtp_config_mpeg_audio_set_sampling_frequency(media_codec_config_data, new_sampling_frequency);
                    break;
                case AVDTP_CODEC_MPEG_2_4_AAC:
                    avdtp_config_mpeg_aac_set_sampling_frequency(media_codec_config_data, new_sampling_frequency);
                    break;
                case AVDTP_CODEC_ATRAC_FAMILY:
                    avdtp_config_atrac_set_sampling_frequency(media_codec_config_data, new_sampling_frequency);
                    break;
                default:
                    printf("Reconfigure not implemented for %s\n", codec_name_for_type(media_codec_type));
                    return;
            }
            new_configuration.media_codec.media_type = AVDTP_AUDIO;
            new_configuration.media_codec.media_codec_type = media_codec_type;
            new_configuration.media_codec.media_codec_information_len = media_codec_config_len;
            new_configuration.media_codec.media_codec_information = media_codec_config_data;
            status = avdtp_source_reconfigure(media_tracker.avdtp_cid, media_tracker.local_seid, media_tracker.remote_seid, 1 << AVDTP_MEDIA_CODEC, new_configuration);
            break;
        }
        case 'o':
            printf("Establish stream between local %d and remote %d seid\n", media_tracker.local_seid, media_tracker.remote_seid);
            status = avdtp_source_open_stream(media_tracker.avdtp_cid, media_tracker.local_seid, media_tracker.remote_seid);
            break;
        case 'm':
            printf("Start stream between local %d and remote %d seid, \n", media_tracker.local_seid, media_tracker.remote_seid);
            status = avdtp_source_start_stream(media_tracker.avdtp_cid, media_tracker.local_seid);
            break;
        case 'A':
            printf("Abort stream between local %d and remote %d seid\n", media_tracker.local_seid, media_tracker.remote_seid);
            status = avdtp_source_abort_stream(media_tracker.avdtp_cid, media_tracker.local_seid);
            break;
        case 'S':
            printf("Release stream between local %d and remote %d seid\n", media_tracker.local_seid, media_tracker.remote_seid);
            status = avdtp_source_stop_stream(media_tracker.avdtp_cid, media_tracker.local_seid);
            break;
        case 'P':
            printf("Susspend stream between local %d and remote %d seid\n", media_tracker.local_seid, media_tracker.remote_seid);
            status = avdtp_source_suspend(media_tracker.avdtp_cid, media_tracker.local_seid);
            break;
        case 'X':
            printf("Stop streaming\n");
            status = (media_tracker.avdtp_cid, media_tracker.local_seid);
            break;

        case 'l':
            printf("Setting Up  ldac\n");
            status = set_ldac_configuration();
            break;

        case 'v': increase_vol_by_key(); break;
        case 'V': decrease_vol_by_key(); break;

        case 'p':
            a2dp_demo_send_media_packet();
            break;

        case 'u':
            printf("Setup SBC codec\n");
            status = setup_sbc_configuration();
            break;

        case '\n':
        case '\r':
            break;
        default:
            show_usage();
            break;

    }
    if (status != ERROR_CODE_SUCCESS){
        printf("AVDTP Sink cmd \'%c\' failed, status 0x%02x\n", cmd, status);
    }
}
#endif


static int setup_sbc_configuration(){

    int sbc_num = -1;
    for (int i = 0; i < num_remote_seps; i++){
        if (remote_seps[i].have_media_codec_apabilities && remote_seps[i].sep.capabilities.media_codec.media_codec_type == AVDTP_CODEC_SBC){
            printf("found sbc!!! Remote Stream Endpoints ID is %d\n", i);
            selected_remote_sep_index = i;
            sbc_num = i;
            break;
        }
    }

    if (sbc_num < 0) return 2;
    // // - SBC (create only once)
    if (stream_endpoint_sbc == NULL) {
        stream_endpoint_sbc = a2dp_source_create_stream_endpoint(AVDTP_AUDIO, AVDTP_CODEC_SBC, (uint8_t *) media_sbc_codec_capabilities, sizeof(media_sbc_codec_capabilities), (uint8_t*) local_stream_endpoint_sbc_media_codec_configuration, sizeof(local_stream_endpoint_sbc_media_codec_configuration));
        btstack_assert(stream_endpoint_sbc != NULL);
        stream_endpoint_sbc->media_codec_configuration_info = local_stream_endpoint_sbc_media_codec_configuration;
        stream_endpoint_sbc->media_codec_configuration_len  = sizeof(local_stream_endpoint_sbc_media_codec_configuration);
    }
    avdtp_source_register_delay_reporting_category(avdtp_local_seid(stream_endpoint_sbc));
    avdtp_set_preferred_sampling_frequency(stream_endpoint_sbc, 48000);
    avdtp_set_preferred_channel_mode(stream_endpoint_sbc, AVDTP_SBC_STEREO);

    // set up local stream_endpoint; need change
    sc.local_stream_endpoint = stream_endpoint_sbc;

    // store local seid
    media_tracker.local_seid  = avdtp_local_seid(sc.local_stream_endpoint);
    media_tracker.remote_seid = remote_seps[sbc_num].sep.seid;


    // choose SBC config params
    const uint8_t * packet = remote_seps[sbc_num].media_codec_event;

    // choose SBC config params
    avdtp_configuration_sbc_t configuration;
    configuration.sampling_frequency = avdtp_choose_sbc_sampling_frequency(sc.local_stream_endpoint, avdtp_subevent_signaling_media_codec_sbc_capability_get_sampling_frequency_bitmap(packet));
    configuration.channel_mode       = avdtp_choose_sbc_channel_mode(sc.local_stream_endpoint, avdtp_subevent_signaling_media_codec_sbc_capability_get_channel_mode_bitmap(packet));
    configuration.block_length       = avdtp_choose_sbc_block_length(sc.local_stream_endpoint, avdtp_subevent_signaling_media_codec_sbc_capability_get_block_length_bitmap(packet));
    configuration.subbands           = avdtp_choose_sbc_subbands(sc.local_stream_endpoint, avdtp_subevent_signaling_media_codec_sbc_capability_get_subbands_bitmap(packet));
    configuration.allocation_method  = avdtp_choose_sbc_allocation_method(sc.local_stream_endpoint, avdtp_subevent_signaling_media_codec_sbc_capability_get_allocation_method_bitmap(packet));
    configuration.max_bitpool_value  = avdtp_choose_sbc_max_bitpool_value(sc.local_stream_endpoint, avdtp_subevent_signaling_media_codec_sbc_capability_get_max_bitpool_value(packet));
    configuration.min_bitpool_value  = avdtp_choose_sbc_min_bitpool_value(sc.local_stream_endpoint, avdtp_subevent_signaling_media_codec_sbc_capability_get_min_bitpool_value(packet));

    // setup SBC configuration
    avdtp_config_sbc_store(media_codec_config_data, &configuration);
    media_codec_config_len = 4;

    avdtp_capabilities_t new_configuration;
    new_configuration.media_codec.media_type = AVDTP_AUDIO;
    new_configuration.media_codec.media_codec_type = remote_seps[selected_remote_sep_index].sep.capabilities.media_codec.media_codec_type ;
    new_configuration.media_codec.media_codec_information_len = media_codec_config_len;
    new_configuration.media_codec.media_codec_information = media_codec_config_data;
    int status = avdtp_source_set_configuration(media_tracker.avdtp_cid, media_tracker.local_seid, media_tracker.remote_seid, 1 << AVDTP_MEDIA_CODEC, new_configuration);
    return status;
}


static int setup_aac_configuration(){

    #ifdef HAVE_AAC_FDK
    // - AAC
    if (stream_endpoint_aac == NULL) {
        stream_endpoint_aac = a2dp_source_create_stream_endpoint(AVDTP_AUDIO, AVDTP_CODEC_MPEG_2_4_AAC, (uint8_t *) media_aac_codec_capabilities, sizeof(media_aac_codec_capabilities), (uint8_t*) local_stream_endpoint_aac_media_codec_configuration, sizeof(local_stream_endpoint_aac_media_codec_configuration));
        btstack_assert(stream_endpoint_aac != NULL);
        stream_endpoint_aac->media_codec_configuration_info = local_stream_endpoint_aac_media_codec_configuration;
        stream_endpoint_aac->media_codec_configuration_len  = sizeof(local_stream_endpoint_aac_media_codec_configuration);
        avdtp_source_register_delay_reporting_category(avdtp_local_seid(stream_endpoint_aac));
    }
    #endif

    uint8_t  aac_num = 0;
    for (int i = 0; i < num_remote_seps; i++){
        if ( remote_seps[i].sep.capabilities.media_codec.media_codec_type == AVDTP_CODEC_MPEG_2_4_AAC){
            printf("found aac!!! Remote Stream Endpoints ID is %d\n", i);
            selected_remote_sep_index = i;
            aac_num = i;
            break;
        }
    }

    // set up local stream_endpoint;
    sc.local_stream_endpoint = stream_endpoint_aac;

    // store local seid
    media_tracker.local_seid  = avdtp_local_seid(sc.local_stream_endpoint);
    media_tracker.remote_seid = remote_seps[aac_num].sep.seid;

    // setup MPEG AAC configuration
    avdtp_configuration_mpeg_aac_t configuration;
    configuration.object_type = 1;
    configuration.sampling_frequency = 48000;
    configuration.channels = 2;

    // if (aac_bit_rate > max_aac_bit_rate){
    //     configuration.bit_rate = max_aac_bit_rate;
    // }else{
    //     configuration.bit_rate = aac_bit_rate;
    // }

    configuration.bit_rate = aac_bit_rate;


    configuration.vbr = 1;
    
    avdtp_config_mpeg_aac_store(media_codec_config_data, &configuration);

    media_codec_config_data[0] = 0x80;
    media_codec_config_len = 6;

    avdtp_capabilities_t new_configuration;
    new_configuration.media_codec.media_type = AVDTP_AUDIO;
    new_configuration.media_codec.media_codec_type =  2,    // Media Codec Type: A2DP_MEDIA_CT_AAC
    new_configuration.media_codec.media_codec_information_len = media_codec_config_len;
    new_configuration.media_codec.media_codec_information = media_codec_config_data;
    int status = avdtp_source_set_configuration(media_tracker.avdtp_cid, media_tracker.local_seid, media_tracker.remote_seid, 1 << AVDTP_MEDIA_CODEC, new_configuration);
    printf("Set AAC Connection Result is %d\n", status);
    finish_setup_aac = true;

    return status;
}



static int set_ldac_configuration(){
    int ladc_num = -1;
    if (num_remote_seps == 0){
        printf("Remote Stream Endpoints not discovered yet, please discover stream endpoints first\n");
        return -1;
    }
    for (int i = 0; i < num_remote_seps; i++){
        if (remote_seps[i].vendor_id == A2DP_CODEC_VENDOR_ID_SONY && remote_seps[i].codec_id == A2DP_SONY_CODEC_LDAC){
            printf("found LDAC!!! Remote Stream Endpoints ID is %d\n", i);
            selected_remote_sep_index = i;
            ladc_num = i;
            break;
        }
    }

    if (ladc_num < 0){
        printf("not found LDAC!!!\n");
        return -1;
    }

    avdtp_media_codec_type_t codec_type = remote_seps[ladc_num].sep.capabilities.media_codec.media_codec_type;
    if (codec_type == AVDTP_CODEC_NON_A2DP) {
        const uint8_t * packet = remote_seps[ladc_num].media_codec_event;
        const uint8_t *media_info = a2dp_subevent_signaling_media_codec_other_capability_get_media_codec_information(packet);
    } else {
        printf("LDAC codec unmatch!!!\n");
        return -1;
    }

    // - LDAC endpoint
    stream_endpoint_ldac = a2dp_source_create_stream_endpoint(AVDTP_AUDIO, AVDTP_CODEC_NON_A2DP, (uint8_t *) media_ldac_codec_capabilities, sizeof(media_ldac_codec_capabilities), (uint8_t*) local_stream_endpoint_ldac_media_codec_configuration, sizeof(local_stream_endpoint_ldac_media_codec_configuration));
    btstack_assert(stream_endpoint_ldac != NULL);
    stream_endpoint_ldac->media_codec_configuration_info = local_stream_endpoint_ldac_media_codec_configuration;
    stream_endpoint_ldac->media_codec_configuration_len  = sizeof(local_stream_endpoint_ldac_media_codec_configuration);
    avdtp_source_register_delay_reporting_category(avdtp_local_seid(stream_endpoint_ldac));

    sc.local_stream_endpoint = stream_endpoint_ldac;

    // store local seid
    media_tracker.local_seid  = avdtp_local_seid(sc.local_stream_endpoint);
    media_tracker.remote_seid = remote_seps[ladc_num].sep.seid;

    // set media configuration
    sc.local_stream_endpoint->remote_configuration_bitmap = store_bit16(sc.local_stream_endpoint->remote_configuration_bitmap, AVDTP_MEDIA_CODEC, 1);
    sc.local_stream_endpoint->remote_configuration.media_codec.media_type = AVDTP_AUDIO;
    sc.local_stream_endpoint->remote_configuration.media_codec.media_codec_type = codec_type;

    media_codec_config_data[0] = 0x2D;
    media_codec_config_data[1] = 0x1;
    media_codec_config_data[2] = 0x0;
    media_codec_config_data[3] = 0x0;  // A2DP_LDAC_VENDOR_ID 0x0000012D

    media_codec_config_data[4] = 0xAA;
    media_codec_config_data[5] = 0x0;  // A2DP_LDAC_CODEC_ID 0x00AA

    media_codec_config_data[6] = 0x10; // A2DP_LDAC_SAMPLING_FREQ_48000

    media_codec_config_data[7] = 0x01; // A2DP_LDAC_CHANNEL_MODE_STEREO

    // Fixed. See 
    // https://android.googlesource.com/platform/packages/modules/Bluetooth
    // system/stack/test/a2dp/media_codec_capabilities_test.cc
    // media_codec_config_data[8] = 0x0;
    // media_codec_config_data[9] = 0x0;

    // not 10 
    media_codec_config_len = 8;

    avdtp_capabilities_t new_configuration;
    new_configuration.media_codec.media_type = AVDTP_AUDIO;
    new_configuration.media_codec.media_codec_type = remote_seps[selected_remote_sep_index].sep.capabilities.media_codec.media_codec_type ;
    new_configuration.media_codec.media_codec_information_len = media_codec_config_len;
    new_configuration.media_codec.media_codec_information = media_codec_config_data;
    int status = avdtp_source_set_configuration(media_tracker.avdtp_cid, media_tracker.local_seid, media_tracker.remote_seid, 1 << AVDTP_MEDIA_CODEC, new_configuration);

    printf("Set LADC Connection Result is %d\n", status);
    return status;
}


static int setup_aaceld_configuration(){
    int aaceld_num = -1;
    if (num_remote_seps == 0){
        printf("Remote Stream Endpoints not discovered yet\n");
        return -1;
    }
    for (int i = 0; i < num_remote_seps; i++){
        if (remote_seps[i].vendor_id == A2DP_CODEC_VENDOR_ID_APPLE && remote_seps[i].codec_id == A2DP_APPLE_CODEC_AAC_ELD){
            printf("found Apple AAC-ELD!!! Remote Stream Endpoints ID is %d\n", i);
            selected_remote_sep_index = i;
            aaceld_num = i;
            break;
        }
    }

    if (aaceld_num < 0){
        printf("not found Apple AAC-ELD!!!\n");
        return -1;
    }

    avdtp_media_codec_type_t codec_type = remote_seps[aaceld_num].sep.capabilities.media_codec.media_codec_type;
    if (codec_type != AVDTP_CODEC_NON_A2DP) {
        printf("AAC-ELD codec type mismatch!!!\n");
        return -1;
    }

    // Create AAC-ELD stream endpoint (only once)
    if (stream_endpoint_aaceld == NULL) {
        stream_endpoint_aaceld = a2dp_source_create_stream_endpoint(
            AVDTP_AUDIO, AVDTP_CODEC_NON_A2DP,
            (uint8_t *) media_aaceld_codec_capabilities, sizeof(media_aaceld_codec_capabilities),
            (uint8_t*) local_stream_endpoint_aaceld_media_codec_configuration,
            sizeof(local_stream_endpoint_aaceld_media_codec_configuration));
        btstack_assert(stream_endpoint_aaceld != NULL);
        stream_endpoint_aaceld->media_codec_configuration_info = local_stream_endpoint_aaceld_media_codec_configuration;
        stream_endpoint_aaceld->media_codec_configuration_len  = sizeof(local_stream_endpoint_aaceld_media_codec_configuration);
        avdtp_source_register_delay_reporting_category(avdtp_local_seid(stream_endpoint_aaceld));
    }

    sc.local_stream_endpoint = stream_endpoint_aaceld;

    media_tracker.local_seid  = avdtp_local_seid(sc.local_stream_endpoint);
    media_tracker.remote_seid = remote_seps[aaceld_num].sep.seid;

    sc.local_stream_endpoint->remote_configuration_bitmap = store_bit16(sc.local_stream_endpoint->remote_configuration_bitmap, AVDTP_MEDIA_CODEC, 1);
    sc.local_stream_endpoint->remote_configuration.media_codec.media_type = AVDTP_AUDIO;
    sc.local_stream_endpoint->remote_configuration.media_codec.media_codec_type = codec_type;

    // Build config: vendor_id(4 LE) + codec_id(2 LE) + params(8)
    media_codec_config_data[0]  = 0x4C;  // vendor_id LE
    media_codec_config_data[1]  = 0x00;
    media_codec_config_data[2]  = 0x00;
    media_codec_config_data[3]  = 0x00;
    media_codec_config_data[4]  = 0x01;  // codec_id LE
    media_codec_config_data[5]  = 0x80;
    media_codec_config_data[6]  = 0x00;  // object_type: AAC-ELD
    media_codec_config_data[7]  = 0x80;
    media_codec_config_data[8]  = 0x00;  // sampling_freq 48kHz (0x008) + channels stereo (0x4)
    media_codec_config_data[9]  = 0x84;
    media_codec_config_data[10] = 0x00;  // reserved
    media_codec_config_data[11] = 0x83;  // VBR=1, bitrate=256000
    media_codec_config_data[12] = 0xE8;
    media_codec_config_data[13] = 0x00;
    media_codec_config_len = 14;

    avdtp_capabilities_t new_configuration;
    new_configuration.media_codec.media_type = AVDTP_AUDIO;
    new_configuration.media_codec.media_codec_type = codec_type;
    new_configuration.media_codec.media_codec_information_len = media_codec_config_len;
    new_configuration.media_codec.media_codec_information = media_codec_config_data;
    int status = avdtp_source_set_configuration(media_tracker.avdtp_cid, media_tracker.local_seid, media_tracker.remote_seid, 1 << AVDTP_MEDIA_CODEC, new_configuration);

    printf("Set Apple AAC-ELD Connection Result is %d\n", status);
    return status;
}


void avdtp_disconnect_and_scan(){
    a2dp_source_disconnect_peer();
    gap_start_scanning();
}

void a2dp_source_repair_pairing(void) {
    a2dp_source_disconnect_peer();
    host_peer_repair_pairing();
}

void a2dp_source_reconnect(){
    host_peer_connection_enabled(true);
}

void a2dp_source_disconnect_peer(void) {
    host_peer_connection_enabled(false);
    aacp_disconnect();
    a2dp_demo_timer_stop(&media_tracker);
    if (media_tracker.avrcp_cid) avrcp_disconnect(media_tracker.avrcp_cid);
    if (media_tracker.avdtp_cid) a2dp_source_disconnect(media_tracker.avdtp_cid);
    // The selected peer is known before AVDTP completes. cur_active_device can
    // still be zero or refer to an earlier peer during authentication/Stop.
    hci_connection_t *connection=hci_connection_for_bd_addr_and_type(*get_device_addr(),BD_ADDR_TYPE_ACL);
    if (connection) gap_disconnect(connection->con_handle);
    audio_slot_queue_init();
}


void avdtp_source_establish_stream(){
    bool sdp_was_ready = sdp_client_ready();
    uint8_t status = avdtp_source_connect((uint8_t *) get_device_addr(), &media_tracker.avdtp_cid);
    printf("[A2DP] connect peer=%s cid=0x%04x status=0x%02x SDP=%s->%s\n",
           bd_addr_to_str((uint8_t *) get_device_addr()), media_tracker.avdtp_cid, status,
           sdp_was_ready ? "ready" : "busy", sdp_client_ready() ? "ready" : "busy");
    external_control_diagnostic("A2DP connect requested: status 0x%02x, SDP %s -> %s",status,
        sdp_was_ready?"ready":"busy",sdp_client_ready()?"ready":"busy");
}


int set_next_codec(uint8_t num){
    //return 0;
    //return setup_sbc_configuration();
    switch (num){
        case 0: // AAC-ELD > LDAC > AAC > SBC
            if (have_aaceld_codec_capabilities){
                return setup_aaceld_configuration();
            } else if (have_ldac_codec_capabilities){
                return set_ldac_configuration();
            } else {
                // Check if remote actually has AAC before trying
                bool have_aac = false;
                for (int i = 0; i < num_remote_seps; i++){
                    if (remote_seps[i].sep.capabilities.media_codec.media_codec_type == AVDTP_CODEC_MPEG_2_4_AAC){
                        have_aac = true;
                        break;
                    }
                }
                if (have_aac) {
                    return setup_aac_configuration();
                } else {
                    printf("No AAC support, falling back to SBC\n");
                    return setup_sbc_configuration();
                }
            }
        case 1: // sbc
            return setup_sbc_configuration();
        default:
            return 1;
    }
}


void set_next_capablity_and_start_stream(){

    avdtp_source_stop_stream(media_tracker.avdtp_cid, media_tracker.local_seid);

    if (is_streaming){
        return;
    }

    //sleep_ms(200);

    int result = set_next_codec(cur_capability);

    unsigned attempts = 0;
    while (result != 0 && attempts++ < 3){
        if (result == 1){
            cur_capability = 0;
        }else{
            cur_capability++;
        }
        result = set_next_codec(cur_capability);
        printf("result is %d\n", result);
    }

    if (result != 0) { printf("No compatible codec could be configured: %d\n", result); return; }
    cur_capability++;
    finish_scan_avdtp_codec = true;
}


void start_led_blink(){
    set_led_mode_off();
    switch ( cur_codec ) {
        case 1:
            set_led_mode_playing_sbc();
            break;
        case 2:
            set_led_mode_playing_aac();
            break;
        case 4:  // AAC-ELD
            set_led_mode_playing_ldac();
            break;
        case 3:
            set_led_mode_playing_ldac();
            break;
        default:
            break;
    }

}

static bool _bt_sink_volume_changed = false;
uint8_t bt_volume_send_remote(uint8_t value){
    if(!media_tracker.avrcp_cid)return ERROR_CODE_COMMAND_DISALLOWED;
    return avrcp_controller_set_absolute_volume(media_tracker.avrcp_cid,value);
}
int get_bt_confirmed_volume(void){return volume_sync_confirmed();}

// getter returns a pointer to that storage
bool * get_is_bt_sink_volume_changed_ptr(void){
    return &_bt_sink_volume_changed;
}

static void avrcp_packet_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size){
    UNUSED(channel);
    UNUSED(size);
    bd_addr_t event_addr;
    uint16_t local_cid;
    uint8_t  status = ERROR_CODE_SUCCESS;

    if (packet_type != HCI_EVENT_PACKET) return;
    if (hci_event_packet_get_type(packet) != HCI_EVENT_AVRCP_META) return;
    
    switch (packet[2]){
        case AVRCP_SUBEVENT_CONNECTION_ESTABLISHED: 
            local_cid = avrcp_subevent_connection_established_get_avrcp_cid(packet);
            status = avrcp_subevent_connection_established_get_status(packet);
            if (status != ERROR_CODE_SUCCESS){
                printf("AVRCP: Connection failed, local cid 0x%02x, status 0x%02x\n", local_cid, status);
                return;
            }
            media_tracker.avrcp_cid = local_cid;
            volume_sync_connected(btstack_run_loop_get_time_ms());
            avrcp_subevent_connection_established_get_bd_addr(packet, event_addr);

            printf("AVRCP: Channel to %s successfully opened, avrcp_cid 0x%02x\n", bd_addr_to_str(event_addr), media_tracker.avrcp_cid);
             
            avrcp_target_support_event(media_tracker.avrcp_cid, AVRCP_NOTIFICATION_EVENT_PLAYBACK_STATUS_CHANGED);
            avrcp_target_support_event(media_tracker.avrcp_cid, AVRCP_NOTIFICATION_EVENT_TRACK_CHANGED);
            avrcp_target_support_event(media_tracker.avrcp_cid, AVRCP_NOTIFICATION_EVENT_NOW_PLAYING_CONTENT_CHANGED);
            avrcp_target_set_now_playing_info(media_tracker.avrcp_cid, NULL, sizeof(tracks)/sizeof(avrcp_track_t));
            
            printf("Enable Volume Change notification\n");
            avrcp_controller_enable_notification(media_tracker.avrcp_cid, AVRCP_NOTIFICATION_EVENT_VOLUME_CHANGED);
            printf("Enable Battery Status Change notification\n");
            avrcp_controller_enable_notification(media_tracker.avrcp_cid, AVRCP_NOTIFICATION_EVENT_BATT_STATUS_CHANGED);
            return;
        
        case AVRCP_SUBEVENT_CONNECTION_RELEASED:
            if (avrcp_subevent_connection_released_get_avrcp_cid(packet) != media_tracker.avrcp_cid) return;
            printf("AVRCP Target: Disconnected, avrcp_cid 0x%02x\n", avrcp_subevent_connection_released_get_avrcp_cid(packet));
            volume_sync_disconnected(btstack_run_loop_get_time_ms());
            media_tracker.avrcp_cid = 0;
            return;
        default:
            break;
    }

    if (status != ERROR_CODE_SUCCESS){
        printf("Responding to event 0x%02x failed, status 0x%02x\n", packet[2], status);
    }
}


bool get_bt_mute(){
    return volume_sync_muted();
}


static void avrcp_target_packet_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size){
    UNUSED(channel);
    UNUSED(size);
    uint8_t  status = ERROR_CODE_SUCCESS;

    if (packet_type != HCI_EVENT_PACKET) return;
    if (hci_event_packet_get_type(packet) != HCI_EVENT_AVRCP_META) return;

    bool button_pressed;
    char const * button_state;
    avrcp_operation_id_t operation_id;

    switch (packet[2]){
        case AVRCP_SUBEVENT_PLAY_STATUS_QUERY:
            status = avrcp_target_play_status(media_tracker.avrcp_cid, play_info.song_length_ms, play_info.song_position_ms, play_info.status);            
            break;
        // case AVRCP_SUBEVENT_NOW_PLAYING_INFO_QUERY:
        //     status = avrcp_target_now_playing_info(avrcp_cid);
        //     break;
        case AVRCP_SUBEVENT_OPERATION:
            operation_id = avrcp_subevent_operation_get_operation_id(packet);
            button_pressed = avrcp_subevent_operation_get_button_pressed(packet) > 0;
            button_state = button_pressed ? "PRESS" : "RELEASE";

            printf("AVRCP Target: operation %s (%s)\n", avrcp_operation2str(operation_id), button_state);

            if (!button_pressed){
                break;
            }
            switch (operation_id) {
                case AVRCP_OPERATION_ID_PLAY:
                    _bt_sink_volume_changed=true;
                    volume_sync_pause(false,btstack_run_loop_get_time_ms());
                    break;
                case AVRCP_OPERATION_ID_PAUSE:
                    _bt_sink_volume_changed=true;
                    volume_sync_pause(true,btstack_run_loop_get_time_ms());
                    break;
                case AVRCP_OPERATION_ID_STOP:
                    status = avdtp_source_stop_stream(media_tracker.avdtp_cid, media_tracker.local_seid);
                    break;
                default:
                    break;
            }
            break;
        default:
            break;
    }

    if (status != ERROR_CODE_SUCCESS){
        printf("Responding to event 0x%02x failed, status 0x%02x\n", packet[2], status);
    }
}

uint8_t get_bt_volume(){
    return volume_sync_desired();
}

static void avrcp_controller_packet_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size){
    UNUSED(channel);
    UNUSED(size);
    
    if (packet_type != HCI_EVENT_PACKET) return;
    if (hci_event_packet_get_type(packet) != HCI_EVENT_AVRCP_META) return;
    if (!media_tracker.avrcp_cid) return;
    
    switch (packet[2]){
        case AVRCP_SUBEVENT_NOTIFICATION_VOLUME_CHANGED: {
            if (avrcp_subevent_notification_volume_changed_get_avrcp_cid(packet) != media_tracker.avrcp_cid) break;
            uint8_t response = avrcp_subevent_notification_volume_changed_get_command_type(packet);
            if (response != AVRCP_CTYPE_RESPONSE_INTERIM && response != AVRCP_CTYPE_RESPONSE_CHANGED_STABLE) break;
            uint8_t volume = avrcp_subevent_notification_volume_changed_get_absolute_volume(packet);
            volume_sync_notification(volume,response==AVRCP_CTYPE_RESPONSE_CHANGED_STABLE,btstack_run_loop_get_time_ms());
            _bt_sink_volume_changed=true;
            printf("AVRCP Controller: volume %u/127 (%s)\n",volume,response==AVRCP_CTYPE_RESPONSE_INTERIM?"interim":"changed");
            break;
        }
        case AVRCP_SUBEVENT_SET_ABSOLUTE_VOLUME_RESPONSE: {
            if (avrcp_subevent_set_absolute_volume_response_get_avrcp_cid(packet) != media_tracker.avrcp_cid) break;
            uint8_t response = avrcp_subevent_set_absolute_volume_response_get_command_type(packet);
            uint8_t volume = avrcp_subevent_set_absolute_volume_response_get_absolute_volume(packet);
            volume_sync_response(response==AVRCP_CTYPE_RESPONSE_ACCEPTED,volume,btstack_run_loop_get_time_ms());
            break;
        }
        case AVRCP_SUBEVENT_NOTIFICATION_EVENT_BATT_STATUS_CHANGED:
            // see avrcp_battery_status_t
            printf("AVRCP Controller: Notification Battery Status 0x%02x\n", avrcp_subevent_notification_event_batt_status_changed_get_battery_status(packet));
            break;
        case AVRCP_SUBEVENT_NOTIFICATION_STATE:
            printf("AVRCP Controller: Notification %s - %s\n", 
                avrcp_event2str(avrcp_subevent_notification_state_get_event_id(packet)), 
                avrcp_subevent_notification_state_get_enabled(packet) != 0 ? "enabled" : "disabled");
            break;
        default:
            break;
    }  
}

int btstack_main(int argc, const char * argv[]){

    l2cap_init();
    att_bridge_init();
    aacp_init();
    bt_hci_init();

    // Initialize AVDTP Sink
    avdtp_source_init();
    avdtp_source_register_packet_handler(&packet_handler);

    // Initialize AVRCP Service
    avrcp_init();
    avrcp_register_packet_handler(&avrcp_packet_handler);
    // Initialize AVRCP Target
    avrcp_target_init();
    avrcp_target_register_packet_handler(&avrcp_target_packet_handler);

    // Initialize AVRCP Controller
    avrcp_controller_init();
    avrcp_controller_register_packet_handler(&avrcp_controller_packet_handler);


    // Initialize SDP
    sdp_init();

    // Device ID (DID) record advertising Apple as the vendor (0x004C). Several
    // AACP features are gated on the host's DID VendorID being Apple.
    static uint8_t sdp_device_id_service_buffer[100];
    memset(sdp_device_id_service_buffer, 0, sizeof(sdp_device_id_service_buffer));
    device_id_create_sdp_record(sdp_device_id_service_buffer, 0x10005,
                                DEVICE_ID_VENDOR_ID_SOURCE_BLUETOOTH, 0x004C, 0x0000, 0x0000);
    sdp_register_service(sdp_device_id_service_buffer);

    memset(sdp_avdtp_source_service_buffer, 0, sizeof(sdp_avdtp_source_service_buffer));
    a2dp_source_create_sdp_record(sdp_avdtp_source_service_buffer, 0x10002, AVDTP_SOURCE_FEATURE_MASK_PLAYER, NULL, NULL);
    sdp_register_service(sdp_avdtp_source_service_buffer);



    // Create AVRCP Target service record and register it with SDP. We receive Category 1 commands from the headphone, e.g. play/pause
    memset(sdp_avrcp_target_service_buffer, 0, sizeof(sdp_avrcp_target_service_buffer));
    uint16_t supported_features = AVRCP_FEATURE_MASK_CATEGORY_PLAYER_OR_RECORDER;
#ifdef AVRCP_BROWSING_ENABLED
    supported_features |= AVRCP_FEATURE_MASK_BROWSING;
#endif
    // NOTE: handle must be unique — 0x10002 is already used by the A2DP source
    // record above; with a duplicate, sdp_register_service() rejects this record
    // (SDP_HANDLE_ALREADY_REGISTERED) and the AVRCP Target service is never advertised.
    avrcp_target_create_sdp_record(sdp_avrcp_target_service_buffer, 0x10004, supported_features, NULL, NULL);
    sdp_register_service(sdp_avrcp_target_service_buffer);

    // Create AVRCP Controller service record and register it with SDP. We send Category 2 commands to the headphone, e.g. volume up/down
    memset(sdp_avrcp_controller_service_buffer, 0, sizeof(sdp_avrcp_controller_service_buffer));
    uint16_t controller_supported_features = AVRCP_FEATURE_MASK_CATEGORY_MONITOR_OR_AMPLIFIER;
    avrcp_controller_create_sdp_record(sdp_avrcp_controller_service_buffer, 0x10003, controller_supported_features, NULL, NULL);
    sdp_register_service(sdp_avrcp_controller_service_buffer);


#ifdef HAVE_BTSTACK_STDIN
    btstack_stdin_setup(stdin_process);
#endif

    // turn on!
    hci_power_control(HCI_POWER_ON);

    return 0;

}
