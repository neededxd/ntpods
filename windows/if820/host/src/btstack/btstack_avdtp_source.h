//
// Created by Sean on 8/7/23.
//

#ifndef PICOW_USB_BT_AUDIO_SSP_COUNTER_H
#define PICOW_USB_BT_AUDIO_SSP_COUNTER_H

#include <stdint.h>
#include <stdbool.h>

// Slot queue constants
#define AUDIO_SLOT_COUNT_SBC   32   // Windows scheduling/USB burst headroom
#define AUDIO_SLOT_COUNT_AAC   8    // AAC-LC: 1024 samples/slot, 8*21.3ms = 171ms buffer
#define AUDIO_SLOT_COUNT_ELD   24   // 240ms capacity, not fixed playback latency
#define AUDIO_PLAYBACK_PREFILL_MS 30u // Initial target; increase after an underrun
#define AUDIO_SLOT_COUNT_LDAC  24
#define AUDIO_SLOT_COUNT_MAX   32
#define AUDIO_SLOT_MAX_SAMPLES 1024
#define AUDIO_SLOT_MAX_INT16   (AUDIO_SLOT_MAX_SAMPLES * 2)  // stereo

// Slot queue API (multicore-safe)
void audio_slot_queue_init(void);
void audio_slot_queue_configure(uint16_t samples_per_slot);
void audio_slot_push_samples(const int16_t *src, uint16_t stereo_pair_count);
int audio_slot_buffer_self_test(void);
int audio_media_send_wait_self_test(void);
int audio_auto_recovery_self_test(void);
// True requests a bounded host restart if an automatic ACL disconnect stalls.
bool audio_auto_recovery_poll(uint32_t now, bool usb_playback);

bool check_is_streaming();

void set_bt_volume(int16_t);

uint8_t get_bt_volume();
// Last peer-confirmed AVRCP value (0..127), or -1 while unknown/disconnected.
int get_bt_confirmed_volume(void);
uint8_t bt_volume_send_remote(uint8_t value);
void audio_playback_gain_boundary(void);
void audio_playback_usb_loss_counter(uint32_t drops);

bool get_bt_mute();

void set_usb_streaming(bool flag);

bool * get_is_bt_sink_volume_changed_ptr();

int btstack_main(int argc, const char * argv[]);

void avdtp_disconnect_and_scan(void);
void a2dp_source_repair_pairing(void);

void gap_start_scanning(void);

bool get_a2dp_connected_flag();

void a2dp_source_reconnect();
void a2dp_source_disconnect_peer(void);

void avdtp_source_establish_stream();

void set_next_capablity_and_start_stream();

void start_led_blink();

static int setup_aac_configuration();

static int setup_sbc_configuration();

static int set_ldac_configuration();

bool get_allow_switch_slot();

void core1_aaceld_encoder_loop(void);

void increase_vol_by_key();

void decrease_vol_by_key();

#endif //PICOW_USB_BT_AUDIO_SSP_COUNTER_H
