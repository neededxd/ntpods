// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 han-um
// Derived from librepods (https://github.com/librepods-org/librepods), GPL-3.0.
//
// AACP (Apple Accessory Protocol) channel — the AirPods hi-res mic transport.
//
// Opens an outgoing L2CAP channel on PSM 0x1001 over the existing ACL link,
// runs the fixed init sequence (handshake / SET_FEATURE_FLAGS /
// REQUEST_NOTIFICATIONS), then drives the microphone stream: a START opcode
// makes the AirPods push type-0x58 SDUs carrying AAC-ELD access units, which
// are demuxed here and handed to the decoder (aacp_mic_dec.c).
//
// All byte sequences and the 0x58 demux layout are ports of librepods
// (linux-rust branch, GPL-3.0) — see that project's aacp_audio.rs.
//
// LOGGING RULE: these handlers run in the BTstack run loop, where a burst of
// blocking log output has caused A2DP underruns. No per-packet logging on the
// audio path; telemetry is aggregated and printed at most once per second.
//

#include <stdio.h>
#include <string.h>

#include "btstack.h"
#include "btstack_aacp.h"
#include "aacp_mic_dec.h"
#include "../heart_rate.h"
#include "../external_control.h"
#include "../att_bridge.h"

#define AACP_PSM              0x1001
// Requested local MTU. BTstack clamps this to l2cap_max_mtu() =
// HCI_ACL_PAYLOAD_SIZE - 4 (currently 1691), which is what actually gets
// advertised. Measured audio SDUs top out around 354 bytes, well under that;
// if larger SDUs ever get dropped, raise HCI_ACL_PAYLOAD_SIZE in
// btstack_config.h rather than this constant.
#define AACP_LOCAL_MTU        4096
#define AACP_CONNECT_DELAY_MS 1500   // let A2DP settle before opening the channel
#define AACP_RETRY_DELAY_MS   3000   // delay between connect retries
#define AACP_MAX_ATTEMPTS     3      // initial attempt + retries per A2DP session
#define AACP_INIT_STEP_MS     300    // upstream spaces handshake/features/notifs
#define AACP_NOTIFY_RETRIES   4

// Capture demand controls local delivery. Once requested, retain the remote
// uplink across automatic capture closes while USB playback is open: sending
// STOP on that shared link can interrupt one ear's stereo playback. Explicit
// disable or the end of playback still stops an unused uplink. No START is
// permitted without demand, including after an AACP reconnect.

// --- Fixed init byte sequences (verbatim from librepods) ---

// 1) Handshake: 16 bytes sent raw (the 04 00 04 00 data header is part of it).
static const uint8_t aacp_handshake[] = {
    0x00, 0x00, 0x04, 0x00, 0x01, 0x00, 0x02, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};

// 2) SET_FEATURE_FLAGS (opcode 0x004D): 04 00 04 00 | 4D 00 | FF 00 00 00 00 00 00 00
static const uint8_t aacp_set_feature_flags[] = {
    0x04, 0x00, 0x04, 0x00, 0x4D, 0x00,
    0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};

// 3) REQUEST_NOTIFICATIONS (opcode 0x000F): 04 00 04 00 | 0F 00 | FF FF FF FF
static const uint8_t aacp_request_notifications[] = {
    0x04, 0x00, 0x04, 0x00, 0x0F, 0x00,
    0xFF, 0xFF, 0xFF, 0xFF
};

// --- Mic stream control byte sequences (verbatim from librepods) ---

static const uint8_t aacp_mic_start_bytes[] = {
    0x04, 0x00, 0x04, 0x00, 0x58, 0x00, 0x00, 0x00,
    0x09, 0x00, 0x00, 0x01, 0x82, 0x00, 0x00, 0x00,
    0x04, 0x96, 0x00
};

static const uint8_t aacp_mic_stop_bytes[] = {
    0x04, 0x00, 0x04, 0x00, 0x58, 0x00, 0x00, 0x00,
    0x02, 0x00, 0x03, 0x01
};

// --- TX queue (ordered; one packet sent per CAN_SEND_NOW event) ---
// Copy small control packets so queued ANC commands never reference stack data.
typedef enum { MIC_COMMAND_NONE, MIC_COMMAND_START, MIC_COMMAND_STOP } mic_command;

typedef struct {
    uint8_t        data[NTPODS_CONTROL_MAX];
    uint16_t       len;
    mic_command    mic;
} aacp_pkt_t;

#define AACP_TX_QUEUE_LEN 8
static aacp_pkt_t aacp_tx_queue[AACP_TX_QUEUE_LEN];
static uint8_t    aacp_tx_head = 0;   // next slot to send
static uint8_t    aacp_tx_count = 0;  // pending packets

static uint16_t   aacp_cid       = 0;
static bool       aacp_connected = false;
static uint16_t   aacp_remote_mtu;
static bd_addr_t  aacp_addr;
static uint8_t    aacp_attempts  = 0;      // connect attempts this A2DP session
static bool       aacp_got_control = false; // first valid AACP control packet seen
static ntpods_telemetry telemetry;

static btstack_timer_source_t aacp_connect_timer;
static btstack_timer_source_t aacp_init_timer;
static btstack_timer_source_t aacp_telemetry_timer;
static btstack_timer_source_t aacp_tx_retry_timer;
static bool aacp_tx_retry_pending;
static uint32_t aacp_tx_error_log_at;
enum { AACP_INIT_NONE, AACP_INIT_HANDSHAKE, AACP_INIT_FEATURES,
       AACP_INIT_NOTIFICATIONS, AACP_INIT_SETTLING, AACP_INIT_READY };
static uint8_t aacp_init_phase;
static uint8_t aacp_notification_attempts;
static uint8_t aacp_control_logs;
static uint32_t aacp_notification_deadline;

// --- Mic stream state ---

// type-0x58 audio SDU layout: 22-byte header, then N x [ts:u32 LE][len:u8][au].
#define TYPE58_HEADER_LEN 22

typedef struct {
    bool want;         // local capture/manual demand; survives channel loss
    bool playback;     // USB stereo alt setting
    bool armed;        // START successfully submitted, no successful STOP
    bool force_stop;   // explicit disable, unless another demand remains
    bool restart;      // watchdog request; STOP is prohibited during playback
} mic_lifecycle;
static mic_lifecycle mic_state;
static bool aacp_mic_running; // local delivery/watchdog, not retained uplink
static uint32_t aacp_mic_retry_at;
static btstack_timer_source_t aacp_mic_stats_timer;    // 1 Hz report

static void mic_update_demand(mic_lifecycle *state, bool want, bool playback, bool disable){
    state->want = want;
    state->playback = playback;
    if (want) state->force_stop = false;
    else {
        state->restart = false;
        if (disable) state->force_stop = true;
    }
}

static mic_command mic_next_command(const mic_lifecycle *state, bool ready){
    if (!ready) return MIC_COMMAND_NONE;
    if (!state->want) return state->armed && (!state->playback || state->force_stop)
        ? MIC_COMMAND_STOP : MIC_COMMAND_NONE;
    if (state->restart && state->armed && !state->playback) return MIC_COMMAND_STOP;
    return !state->armed || state->restart ? MIC_COMMAND_START : MIC_COMMAND_NONE;
}

static bool mic_deliver(const mic_lifecycle *state, bool ready){
    return ready && state->want && state->armed;
}

static void mic_command_submitted(mic_lifecycle *state, mic_command command){
    state->armed = command == MIC_COMMAND_START;
    state->restart = false;
    state->force_stop = false;
}

static void mic_channel_closed(mic_lifecycle *state){
    state->armed = false;
    state->restart = false;
    state->force_stop = false;
}

static void aacp_mic_update_delivery(void);
static void aacp_mic_teardown(void);
static void aacp_handle_audio_sdu(const uint8_t *sdu, uint16_t size);

// RX statistics — cumulative since START, plus per-interval rates.
static struct {
    uint32_t sdu_total;     // audio SDUs seen
    uint32_t au_total;      // AUs demuxed
    uint32_t sdu_interval;  // audio SDUs this report interval
    uint32_t au_interval;   // AUs this report interval
    uint32_t au_bytes_interval;
    uint16_t au_min, au_max;        // AU size bounds (cumulative)
    uint16_t sdu_max;               // largest audio SDU seen (cumulative)
    uint16_t demux_short;           // SDUs whose trailer didn't parse cleanly
    uint32_t last_sdu_ms;           // for stall observation in the report
} mic_stats;

static void aacp_packet_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size);
static void aacp_schedule_retry(void);
static void aacp_init_timer_handler(btstack_timer_source_t *timer);
static void aacp_telemetry_timer_handler(btstack_timer_source_t *timer);

static void aacp_cancel_session_timers(void){
    btstack_run_loop_remove_timer(&aacp_init_timer);
    btstack_run_loop_remove_timer(&aacp_telemetry_timer);
    btstack_run_loop_remove_timer(&aacp_tx_retry_timer);
    aacp_tx_retry_pending = false;
    aacp_init_phase = AACP_INIT_NONE;
    heart_rate_set_connected(false, btstack_run_loop_get_time_ms());
}

static void aacp_arm_init_timer(uint32_t delay){
    btstack_run_loop_remove_timer(&aacp_init_timer);
    btstack_run_loop_set_timer_handler(&aacp_init_timer, aacp_init_timer_handler);
    btstack_run_loop_set_timer(&aacp_init_timer, delay);
    btstack_run_loop_add_timer(&aacp_init_timer);
}

static void aacp_arm_telemetry_timer(uint32_t delay){
    btstack_run_loop_remove_timer(&aacp_telemetry_timer);
    btstack_run_loop_set_timer_handler(&aacp_telemetry_timer, aacp_telemetry_timer_handler);
    btstack_run_loop_set_timer(&aacp_telemetry_timer, delay);
    btstack_run_loop_add_timer(&aacp_telemetry_timer);
}

// ------------------------------------------------------------------

void aacp_init(void) {
    aacp_cancel_session_timers();
    ntpods_reset_telemetry(&telemetry);
    aacp_cid         = 0;
    aacp_connected   = false;
    aacp_tx_head     = 0;
    aacp_tx_count    = 0;
    aacp_mic_running = false;
    memset(&mic_state, 0, sizeof(mic_state));
    aacp_mic_retry_at = 0;
}

static void aacp_do_connect(btstack_timer_source_t *ts) {
    UNUSED(ts);
    if (aacp_cid != 0) return;  // already connecting/connected
    aacp_attempts++;
    printf("[AACP] connecting to %s PSM 0x%04x (attempt %u/%u, local mtu %u) ...\n",
           bd_addr_to_str(aacp_addr), AACP_PSM, aacp_attempts, AACP_MAX_ATTEMPTS,
           btstack_min(AACP_LOCAL_MTU, l2cap_max_mtu()));
    uint8_t status = l2cap_create_channel(aacp_packet_handler, aacp_addr, AACP_PSM,
                                          AACP_LOCAL_MTU, &aacp_cid);
    if (status != ERROR_CODE_SUCCESS) {
        printf("[AACP] l2cap_create_channel failed: 0x%02x\n", status);
        aacp_cid = 0;
        aacp_schedule_retry();
    }
}

// Re-arm the connect timer for a retry, if attempts remain.
static void aacp_schedule_retry(void) {
    if (aacp_attempts >= AACP_MAX_ATTEMPTS) {
        printf("[AACP] giving up after %u attempts. If this persists: re-pair "
               "(BOOTSEL long press) so the AirPods pick up our DID record.\n", aacp_attempts);
        return;
    }
    printf("[AACP] retrying in %d ms\n", AACP_RETRY_DELAY_MS);
    btstack_run_loop_remove_timer(&aacp_connect_timer);
    btstack_run_loop_set_timer_handler(&aacp_connect_timer, aacp_do_connect);
    btstack_run_loop_set_timer(&aacp_connect_timer, AACP_RETRY_DELAY_MS);
    btstack_run_loop_add_timer(&aacp_connect_timer);
}

void aacp_connect(bd_addr_t addr) {
    if (aacp_cid != 0) {
        printf("[AACP] connect ignored, channel already active (cid 0x%04x)\n", aacp_cid);
        return;
    }
    memcpy(aacp_addr, addr, sizeof(bd_addr_t));
    aacp_cancel_session_timers();
    ntpods_reset_telemetry(&telemetry);
    aacp_attempts    = 0;
    aacp_got_control = false;
    printf("[AACP] scheduling connect in %d ms\n", AACP_CONNECT_DELAY_MS);
    btstack_run_loop_remove_timer(&aacp_connect_timer);
    btstack_run_loop_set_timer_handler(&aacp_connect_timer, aacp_do_connect);
    btstack_run_loop_set_timer(&aacp_connect_timer, AACP_CONNECT_DELAY_MS);
    btstack_run_loop_add_timer(&aacp_connect_timer);
}

void aacp_disconnect(void) {
    att_bridge_set_peer(aacp_addr, false);
    aacp_cancel_session_timers();
    ntpods_reset_telemetry(&telemetry);
    aacp_got_control = false;
    btstack_run_loop_remove_timer(&aacp_connect_timer);
    aacp_mic_teardown();
    if (aacp_cid != 0) {
        l2cap_disconnect(aacp_cid);
    }
    aacp_cid       = 0;
    aacp_connected = false;
    aacp_tx_head   = 0;
    aacp_tx_count  = 0;
}

bool aacp_is_connected(void) {
    return aacp_connected;
}

bool aacp_session_ready(void){
    return aacp_connected && aacp_init_phase == AACP_INIT_READY;
}

// ------------------------------------------------------------------
// TX queue

static bool aacp_tx_enqueue_kind(const uint8_t *data, uint16_t len, mic_command mic) {
    if (!data || !len || len > sizeof(aacp_tx_queue[0].data) || (aacp_remote_mtu && len>aacp_remote_mtu)) return false;
    if (aacp_tx_count >= AACP_TX_QUEUE_LEN) {
        printf("[AACP] TX queue full, dropping %u-byte packet\n", len);
        return false;
    }
    uint8_t slot = (uint8_t)((aacp_tx_head + aacp_tx_count) % AACP_TX_QUEUE_LEN);
    memcpy(aacp_tx_queue[slot].data, data, len);
    aacp_tx_queue[slot].len  = len;
    aacp_tx_queue[slot].mic = mic;
    aacp_tx_count++;
    if (aacp_cid != 0 && !aacp_tx_retry_pending) l2cap_request_can_send_now_event(aacp_cid);
    return true;
}

static bool aacp_tx_enqueue(const uint8_t *data, uint16_t len){
    return aacp_tx_enqueue_kind(data, len, MIC_COMMAND_NONE);
}

bool aacp_set_anc(uint8_t mode) {
    // Leave queue space for mic STOP/START and initialization traffic.
    if (!aacp_session_ready() || mode < 1 || mode > 4 ||
        aacp_tx_count >= AACP_TX_QUEUE_LEN - 3) return false;
    const uint8_t frame[] = {4, 0, 4, 0, 9, 0, 0x0d, mode, 0, 0, 0};
    return aacp_tx_enqueue(frame, sizeof(frame));
}

void aacp_get_telemetry(ntpods_telemetry *state) {
    *state = telemetry;
}

bool aacp_send_control(const uint8_t *data, uint16_t len){
    if (!aacp_session_ready() || aacp_tx_count >= AACP_TX_QUEUE_LEN - 3) return false;
    return aacp_tx_enqueue(data, len);
}

static uint8_t aacp_next_init_phase(uint8_t phase, const uint8_t *data, uint16_t len){
    if (phase == AACP_INIT_HANDSHAKE && len == sizeof(aacp_handshake) &&
        memcmp(data, aacp_handshake, len) == 0) return AACP_INIT_FEATURES;
    if (phase == AACP_INIT_FEATURES && len == sizeof(aacp_set_feature_flags) &&
        memcmp(data, aacp_set_feature_flags, len) == 0) return AACP_INIT_NOTIFICATIONS;
    if (phase == AACP_INIT_NOTIFICATIONS && len == sizeof(aacp_request_notifications) &&
        memcmp(data, aacp_request_notifications, len) == 0) return AACP_INIT_SETTLING;
    return phase;
}

static bool aacp_telemetry_missing(const ntpods_telemetry *state){
    return state->left < 0 || state->right < 0 || state->anc < 1 || state->anc > 4;
}

static bool aacp_notification_retry_available(uint32_t now, uint32_t deadline, uint8_t attempts){
    return attempts < AACP_NOTIFY_RETRIES && (int32_t)(now - deadline) < 0;
}

static void aacp_tx_retry_handler(btstack_timer_source_t *timer){
    UNUSED(timer);
    aacp_tx_retry_pending = false;
    if (aacp_connected && aacp_cid && aacp_tx_count) l2cap_request_can_send_now_event(aacp_cid);
}

static void aacp_handle_can_send_now(void) {
    if (aacp_tx_count == 0 || aacp_tx_retry_pending) return;
    aacp_pkt_t *p = &aacp_tx_queue[aacp_tx_head];
    // Demand may have changed while waiting for controller credits. Discard a
    // stale lifecycle command before it touches the shared AirPods link.
    if (p->mic != MIC_COMMAND_NONE && p->mic != mic_next_command(&mic_state, aacp_session_ready())){
        aacp_tx_head = (uint8_t)((aacp_tx_head + 1) % AACP_TX_QUEUE_LEN);
        aacp_tx_count--;
        if (aacp_tx_count) l2cap_request_can_send_now_event(aacp_cid);
        return;
    }
    uint8_t status = l2cap_send(aacp_cid, (uint8_t *) p->data, p->len);
    if (status != ERROR_CODE_SUCCESS) {
        uint32_t now = btstack_run_loop_get_time_ms();
        if (!aacp_tx_error_log_at || now - aacp_tx_error_log_at >= 1000){
            printf("[AACP] l2cap_send failed: 0x%02x (retrying after 50 ms)\n", status);
            aacp_tx_error_log_at = now;
        }
        aacp_tx_retry_pending = true;
        btstack_run_loop_set_timer_handler(&aacp_tx_retry_timer, aacp_tx_retry_handler);
        btstack_run_loop_set_timer(&aacp_tx_retry_timer, 50);
        btstack_run_loop_add_timer(&aacp_tx_retry_timer);
        return;
    }
    printf("[AACP] sent %u bytes (%u queued)\n", p->len, (unsigned)(aacp_tx_count - 1));
    // Timestamp the actual submission, including watchdog retries. The USB mic
    // state alone only tells us when capture was requested or released.
    if (p->len == sizeof(aacp_mic_start_bytes) && memcmp(p->data, aacp_mic_start_bytes, p->len) == 0) {
        external_control_diagnostic("MIC command submitted: START");
    } else if (p->len == sizeof(aacp_mic_stop_bytes) && memcmp(p->data, aacp_mic_stop_bytes, p->len) == 0) {
        external_control_diagnostic("MIC command submitted: STOP");
    }
    if (p->mic != MIC_COMMAND_NONE){
        mic_command_submitted(&mic_state, p->mic);
        aacp_mic_update_delivery();
    }
    // Delays start only after the preceding packet actually leaves the queue.
    uint8_t next_phase = aacp_next_init_phase(aacp_init_phase, p->data, p->len);
    if (next_phase != aacp_init_phase){
        aacp_init_phase = next_phase;
        aacp_arm_init_timer(AACP_INIT_STEP_MS);
    }
    aacp_tx_head = (uint8_t)((aacp_tx_head + 1) % AACP_TX_QUEUE_LEN);
    aacp_tx_count--;
    if (aacp_tx_count > 0) l2cap_request_can_send_now_event(aacp_cid);
}

static void aacp_queue_init_sequence(void) {
    aacp_cancel_session_timers();
    aacp_notification_attempts = 0;
    aacp_control_logs = 0;
    aacp_init_phase = AACP_INIT_HANDSHAKE;
    aacp_tx_enqueue(aacp_handshake,             sizeof(aacp_handshake));
}

static void aacp_init_timer_handler(btstack_timer_source_t *timer){
    UNUSED(timer);
    if (!aacp_connected || !aacp_cid) return;
    bool queued = true;
    switch (aacp_init_phase){
        case AACP_INIT_FEATURES:
            queued = aacp_tx_enqueue(aacp_set_feature_flags, sizeof(aacp_set_feature_flags));
            break;
        case AACP_INIT_NOTIFICATIONS:
            queued = aacp_tx_enqueue(aacp_request_notifications, sizeof(aacp_request_notifications));
            break;
        case AACP_INIT_SETTLING:
            aacp_init_phase = AACP_INIT_READY;
            aacp_mic_retry_at = btstack_run_loop_get_time_ms();
            printf("[AACP] initialization settled; notifications subscribed\n");
            external_control_diagnostic("AACP initialization settled; notifications subscribed");
            aacp_notification_deadline = btstack_run_loop_get_time_ms() + 30000;
            aacp_arm_telemetry_timer(2000);
            heart_rate_set_connected(true, btstack_run_loop_get_time_ms());
            aacp_mic_poll(btstack_run_loop_get_time_ms());
            break;
        default:
            break;
    }
    if (!queued) aacp_arm_init_timer(100);
}

static void aacp_telemetry_timer_handler(btstack_timer_source_t *timer){
    UNUSED(timer);
    if (!aacp_session_ready()) return;
    if (!aacp_telemetry_missing(&telemetry)) return;
    uint32_t now = btstack_run_loop_get_time_ms();
    if (!aacp_notification_retry_available(now, aacp_notification_deadline, aacp_notification_attempts)){
        printf("[AACP] notification retries finished: left=%d right=%d ANC=%u; still listening for updates\n",
               telemetry.left, telemetry.right, telemetry.anc);
        return;
    }
    if (aacp_send_control(aacp_request_notifications, sizeof(aacp_request_notifications))){
        aacp_notification_attempts++;
        printf("[AACP] refreshing notifications %u/%u: left=%d right=%d ANC=%u\n",
               aacp_notification_attempts, AACP_NOTIFY_RETRIES, telemetry.left, telemetry.right, telemetry.anc);
        aacp_arm_telemetry_timer(3000);
    } else {
        aacp_arm_telemetry_timer(500);
    }
}

int aacp_self_test(void){
    btstack_assert(aacp_next_init_phase(AACP_INIT_HANDSHAKE, aacp_handshake, sizeof(aacp_handshake)) == AACP_INIT_FEATURES);
    btstack_assert(aacp_next_init_phase(AACP_INIT_FEATURES, aacp_set_feature_flags, sizeof(aacp_set_feature_flags)) == AACP_INIT_NOTIFICATIONS);
    btstack_assert(aacp_next_init_phase(AACP_INIT_NOTIFICATIONS, aacp_request_notifications, sizeof(aacp_request_notifications)) == AACP_INIT_SETTLING);
    btstack_assert(aacp_next_init_phase(AACP_INIT_HANDSHAKE, aacp_request_notifications, sizeof(aacp_request_notifications)) == AACP_INIT_HANDSHAKE);
    btstack_assert(aacp_next_init_phase(AACP_INIT_HANDSHAKE, aacp_handshake, sizeof(aacp_handshake)-1) == AACP_INIT_HANDSHAKE);
    uint8_t altered[sizeof(aacp_handshake)]; memcpy(altered,aacp_handshake,sizeof(altered)); altered[6]^=1;
    btstack_assert(aacp_next_init_phase(AACP_INIT_HANDSHAKE,altered,sizeof(altered)) == AACP_INIT_HANDSHAKE);
    ntpods_telemetry state; ntpods_reset_telemetry(&state);
    btstack_assert(aacp_telemetry_missing(&state));
    state.left=84; state.right=79; state.anc=4;
    btstack_assert(!aacp_telemetry_missing(&state)); // Case absent is normal.
    state.anc=0; btstack_assert(aacp_telemetry_missing(&state));
    btstack_assert(aacp_notification_retry_available(1000,30000,3));
    btstack_assert(!aacp_notification_retry_available(1000,30000,4));
    btstack_assert(!aacp_notification_retry_available(30000,30000,0));
    btstack_assert(aacp_notification_retry_available(UINT32_MAX-20,40,0));
    puts("AACP ordered init progression and bounded notification retries: PASS");

    mic_lifecycle mic = {0};
    // Playback alone must never start capture, even across a reconnect.
    mic_update_demand(&mic, false, true, false);
    btstack_assert(mic_next_command(&mic, true) == MIC_COMMAND_NONE);
    btstack_assert(!mic_deliver(&mic, true));
    // Early alt-setting flaps cancel a queued/deferred START before submission.
    mic_update_demand(&mic, true, true, false);
    btstack_assert(mic_next_command(&mic, false) == MIC_COMMAND_NONE);
    btstack_assert(mic_next_command(&mic, true) == MIC_COMMAND_START);
    btstack_assert(!mic.armed && !mic_deliver(&mic, true));
    mic_update_demand(&mic, false, true, false);
    btstack_assert(mic_next_command(&mic, true) == MIC_COMMAND_NONE);
    // A real START permits delivery; release/reopen during stereo must not
    // submit STOP/START, including repeated true/false/true USB transitions.
    mic_update_demand(&mic, true, true, false);
    mic_command_submitted(&mic, MIC_COMMAND_START);
    btstack_assert(mic_deliver(&mic, true));
    for (unsigned i = 0; i < 3; ++i){
        mic_update_demand(&mic, false, true, false);
        btstack_assert(mic.armed && !mic_deliver(&mic, true));
        btstack_assert(mic_next_command(&mic, true) == MIC_COMMAND_NONE);
        mic_update_demand(&mic, true, true, false);
        btstack_assert(mic_deliver(&mic, true));
        btstack_assert(mic_next_command(&mic, true) == MIC_COMMAND_NONE);
    }
    // Playback closure releases a retained uplink exactly once. Failed enqueue
    // or send cannot commit STOP: state changes only after successful submit.
    mic_update_demand(&mic, false, true, false);
    mic_update_demand(&mic, false, false, false);
    btstack_assert(mic_next_command(&mic, true) == MIC_COMMAND_STOP);
    btstack_assert(mic.armed && mic_next_command(&mic, true) == MIC_COMMAND_STOP);
    mic_command_submitted(&mic, MIC_COMMAND_STOP);
    btstack_assert(!mic.armed && mic_next_command(&mic, true) == MIC_COMMAND_NONE);
    // Explicit disable during playback stops retained capture; another real
    // manual/automatic request takes precedence over that disable transition.
    mic_update_demand(&mic, true, true, false);
    mic_command_submitted(&mic, MIC_COMMAND_START);
    mic_update_demand(&mic, false, true, true);
    btstack_assert(!mic_deliver(&mic, true));
    btstack_assert(mic_next_command(&mic, true) == MIC_COMMAND_STOP);
    mic_update_demand(&mic, true, true, true);
    btstack_assert(mic_next_command(&mic, true) == MIC_COMMAND_NONE);
    // Watchdog retries START alone in playback, but retains STOP/START recovery
    // when stereo is closed. A playback open cancels an unsent watchdog STOP.
    mic.restart = true;
    btstack_assert(mic_next_command(&mic, true) == MIC_COMMAND_START);
    mic_update_demand(&mic, true, false, false);
    btstack_assert(mic_next_command(&mic, true) == MIC_COMMAND_STOP);
    mic_update_demand(&mic, true, true, false);
    btstack_assert(mic_next_command(&mic, true) == MIC_COMMAND_START);
    mic_command_submitted(&mic, MIC_COMMAND_START);
    btstack_assert(!mic.restart && mic_next_command(&mic, true) == MIC_COMMAND_NONE);
    mic_update_demand(&mic, true, false, false);
    mic.restart = true;
    mic_command_submitted(&mic, MIC_COMMAND_STOP);
    btstack_assert(!mic_deliver(&mic, true));
    btstack_assert(mic_next_command(&mic, true) == MIC_COMMAND_START);
    // Channel loss preserves current demand but discards remote armed state.
    mic_command_submitted(&mic, MIC_COMMAND_START);
    mic_channel_closed(&mic);
    btstack_assert(mic.want && !mic.armed && !mic_deliver(&mic, true));
    btstack_assert(mic_next_command(&mic, false) == MIC_COMMAND_NONE);
    btstack_assert(mic_next_command(&mic, true) == MIC_COMMAND_START);
    mic_update_demand(&mic, false, true, false);
    mic_channel_closed(&mic);
    btstack_assert(mic_next_command(&mic, true) == MIC_COMMAND_NONE);
    // Exercise the real demux entry point: both retained and unsolicited audio
    // must return before RX accounting/decoding/USB forwarding, even with an
    // otherwise ready control channel. This test never opens hardware.
    mic_lifecycle saved_mic = mic_state;
    bool saved_connected = aacp_connected;
    uint8_t saved_phase = aacp_init_phase;
    uint32_t saved_sdu = mic_stats.sdu_total, saved_au = mic_stats.au_total;
    uint8_t ignored_sdu[28] = {4, 0, 4, 0, 0x58, 0, 1, 0};
    ignored_sdu[26] = 1;
    aacp_connected = true;
    aacp_init_phase = AACP_INIT_READY;
    mic_state = mic;
    mic_state.armed = true;
    aacp_handle_audio_sdu(ignored_sdu, sizeof(ignored_sdu));
    btstack_assert(mic_stats.sdu_total == saved_sdu && mic_stats.au_total == saved_au);
    mic_state.want = true;
    mic_state.armed = false;
    aacp_handle_audio_sdu(ignored_sdu, sizeof(ignored_sdu));
    btstack_assert(mic_stats.sdu_total == saved_sdu && mic_stats.au_total == saved_au);
    // Real queue-full/retry and cancellation paths, with no CID (therefore no
    // transport callback). Failed admission never marks the uplink armed.
    aacp_pkt_t saved_queue[AACP_TX_QUEUE_LEN];
    memcpy(saved_queue, aacp_tx_queue, sizeof(saved_queue));
    uint8_t saved_head = aacp_tx_head, saved_count = aacp_tx_count;
    uint16_t saved_cid = aacp_cid, saved_mtu = aacp_remote_mtu;
    uint32_t saved_retry_at = aacp_mic_retry_at;
    bool saved_retry_pending = aacp_tx_retry_pending;
    aacp_cid = 0;
    aacp_remote_mtu = 0;
    aacp_tx_head = 0;
    aacp_tx_count = AACP_TX_QUEUE_LEN;
    aacp_mic_retry_at = 1000;
    aacp_tx_retry_pending = false;
    memset(aacp_tx_queue, 0, sizeof(aacp_tx_queue));
    aacp_mic_poll(1000);
    btstack_assert(!mic_state.armed && aacp_tx_count == AACP_TX_QUEUE_LEN);
    aacp_tx_count = 0;
    aacp_mic_poll(1099);
    btstack_assert(aacp_tx_count == 0);
    aacp_mic_poll(1100);
    btstack_assert(aacp_tx_count == 1 && !mic_state.armed);
    mic_update_demand(&mic_state, false, true, false);
    aacp_handle_can_send_now(); // stale START discarded before l2cap_send()
    btstack_assert(aacp_tx_count == 0 && !mic_state.armed);
    mic_state.armed = true;
    mic_update_demand(&mic_state, false, false, false);
    aacp_mic_poll(1200);
    btstack_assert(aacp_tx_count == 1 && mic_state.armed);
    mic_update_demand(&mic_state, false, true, false);
    aacp_handle_can_send_now(); // playback reopened before queued STOP
    btstack_assert(aacp_tx_count == 0 && mic_state.armed);
    memcpy(aacp_tx_queue, saved_queue, sizeof(saved_queue));
    aacp_tx_head = saved_head;
    aacp_tx_count = saved_count;
    aacp_cid = saved_cid;
    aacp_remote_mtu = saved_mtu;
    aacp_mic_retry_at = saved_retry_at;
    aacp_tx_retry_pending = saved_retry_pending;
    mic_state = saved_mic;
    aacp_connected = saved_connected;
    aacp_init_phase = saved_phase;
    puts("AACP mic demand, retained uplink, stale-command cancellation and watchdog policy: PASS");
    return 0;
}

// ------------------------------------------------------------------
// Mic stream

// 1 Hz statistics report. Two short lines per second — safe log volume.
// Doubles as the stream stall watchdog: no audio SDU for >2000ms while
// capture is active. During playback recovery uses START alone: STOP can
// disrupt the shared stereo link. No watchdog runs while delivery is paused.
static void aacp_mic_stats_report(btstack_timer_source_t *ts) {
    if (!aacp_mic_running || !mic_deliver(&mic_state, aacp_session_ready())) return;
    uint32_t now = btstack_run_loop_get_time_ms();
    // Covers BOTH stall cases: stream died mid-capture AND "START ignored"
    // (no SDU ever arrived — happens when START lands too soon after the
    // AACP handshake, e.g. host opened the mic before/during BT connect;
    // last_sdu_ms is initialized to the START time so the retry kicks in
    // 2s later either way).
    bool stalled = (now - mic_stats.last_sdu_ms) > 2000;
    uint32_t avg = mic_stats.au_interval ? (mic_stats.au_bytes_interval / mic_stats.au_interval) : 0;
    printf("[MIC] sdu/s=%lu au/s=%lu au min/avg/max=%u/%lu/%u sdu_max=%u total_au=%lu%s%s\n",
           (unsigned long) mic_stats.sdu_interval,
           (unsigned long) mic_stats.au_interval,
           mic_stats.au_min == 0xFFFF ? 0 : mic_stats.au_min,
           (unsigned long) avg,
           mic_stats.au_max,
           mic_stats.sdu_max,
           (unsigned long) mic_stats.au_total,
           mic_stats.demux_short ? " DEMUX_SHORT!" : "",
           stalled ? " STALLED>2s" : "");
    aacp_mic_dec_report();
    mic_stats.sdu_interval = 0;
    mic_stats.au_interval = 0;
    mic_stats.au_bytes_interval = 0;

    if (stalled && !mic_state.restart) {
        mic_state.restart = true;
        external_control_diagnostic(mic_state.playback
            ? "MIC watchdog requests START retry during USB playback (no STOP)"
            : "MIC watchdog requests STOP/START recovery without USB playback");
        mic_stats.last_sdu_ms = now;   // give the restart a fresh 2s window
    }

    if (aacp_mic_running){
        btstack_run_loop_set_timer(ts, 1000);
        btstack_run_loop_add_timer(ts);
    }
}

static void aacp_mic_update_delivery(void){
    bool deliver = mic_deliver(&mic_state, aacp_session_ready());
    if (deliver == aacp_mic_running) return;
    aacp_mic_running = deliver;
    btstack_run_loop_remove_timer(&aacp_mic_stats_timer);
    // Drop queued host PCM and decoder/effects history at BOTH boundaries.
    // Late SDUs are gated before decoding; they cannot refill this queue.
    aacp_mic_pcm_reset();
    memset(&mic_stats, 0, sizeof(mic_stats));
    if (!deliver){
        external_control_diagnostic(mic_state.armed && mic_state.playback && !mic_state.force_stop
            ? "MIC delivery paused; uplink retained during USB playback"
            : "MIC delivery paused; PCM cleared and watchdog stopped");
        return;
    }

    mic_stats.au_min = 0xFFFF;
    mic_stats.last_sdu_ms = btstack_run_loop_get_time_ms();

    // The decoder was opened at boot (thread context — opening it here, in
    // the BTstack callback, hung the system). Stats-only if boot init failed.
    if (!aacp_mic_dec_ready()) {
        printf("[MIC] WARNING: decoder unavailable, continuing stats-only\n");
    }
    aacp_mic_dec_reset_stats();
    external_control_diagnostic("MIC delivery resumed on armed uplink; fresh PCM session");

    btstack_run_loop_set_timer_handler(&aacp_mic_stats_timer, aacp_mic_stats_report);
    btstack_run_loop_set_timer(&aacp_mic_stats_timer, 1000);
    btstack_run_loop_add_timer(&aacp_mic_stats_timer);
}

void aacp_mic_update(bool requested, bool playback, bool explicit_disable){
    bool changed = mic_state.want != requested || mic_state.playback != playback;
    mic_update_demand(&mic_state, requested, playback, explicit_disable);
    aacp_mic_update_delivery();
    if (changed || explicit_disable) aacp_mic_retry_at = btstack_run_loop_get_time_ms();
    aacp_mic_poll(btstack_run_loop_get_time_ms());
}

void aacp_mic_poll(uint32_t now){
    aacp_mic_update_delivery();
    mic_command command = mic_next_command(&mic_state, aacp_session_ready());
    if (command == MIC_COMMAND_NONE || (int32_t)(now - aacp_mic_retry_at) < 0) return;
    // At most one lifecycle packet waits for transmission. The send callback
    // validates it against current demand, and only successful l2cap_send()
    // changes armed state. Full queues are retried by main's bounded poll.
    for (uint8_t i = 0; i < aacp_tx_count; ++i){
        if (aacp_tx_queue[(aacp_tx_head + i) % AACP_TX_QUEUE_LEN].mic != MIC_COMMAND_NONE) return;
    }
    aacp_mic_retry_at = now + 100;
    (void)(command == MIC_COMMAND_START
        ? aacp_tx_enqueue_kind(aacp_mic_start_bytes, sizeof(aacp_mic_start_bytes), command)
        : aacp_tx_enqueue_kind(aacp_mic_stop_bytes, sizeof(aacp_mic_stop_bytes), command));
}

bool aacp_mic_active(void) {
    return aacp_mic_running;
}

// Stop timers / clear state without sending anything (channel may be gone).
static void aacp_mic_teardown(void) {
    mic_channel_closed(&mic_state);
    aacp_mic_update_delivery();
    btstack_run_loop_remove_timer(&aacp_mic_stats_timer);
    memset(&mic_stats, 0, sizeof(mic_stats));
    aacp_mic_retry_at = btstack_run_loop_get_time_ms();
}

// --- type-0x58 audio SDU handling (port of librepods aacp_audio.rs) ---

// Predicate for 0x58 *audio* frames (subtype 0x0001).
static bool aacp_is_audio_sdu(const uint8_t *sdu, uint16_t size) {
    return size >= 8
        && sdu[0] == 0x04
        && sdu[2] == 0x04
        && little_endian_read_16(sdu, 4) == 0x0058
        && little_endian_read_16(sdu, 6) == 0x0001;
}

// Walk the sub-frames of one 0x58 audio SDU: 22-byte header, then
// N x [timestamp:u32 LE][au_len:u8][AU bytes]. Each AU goes to the AAC-ELD
// decoder; size statistics feed the 1 Hz report.
static void aacp_handle_audio_sdu(const uint8_t *sdu, uint16_t size) {
    // Privacy/lifecycle boundary: unsolicited or retained-uplink audio must
    // never reach the decoder, effects, USB queue, or local RX statistics.
    if (!mic_deliver(&mic_state, aacp_session_ready())) return;
    mic_stats.sdu_total++;
    mic_stats.sdu_interval++;
    if (size > mic_stats.sdu_max) mic_stats.sdu_max = size;
    mic_stats.last_sdu_ms = btstack_run_loop_get_time_ms();

    uint16_t off = TYPE58_HEADER_LEN;
    while ((uint32_t) off + 5 <= size) {
        uint8_t au_len = sdu[off + 4];
        uint16_t start = off + 5;
        uint32_t end   = (uint32_t) start + au_len;
        if (end > size) {          // truncated trailer — count and stop
            mic_stats.demux_short++;
            break;
        }
        aacp_mic_dec_decode(&sdu[start], au_len);
        mic_stats.au_total++;
        mic_stats.au_interval++;
        mic_stats.au_bytes_interval += au_len;
        if (au_len < mic_stats.au_min) mic_stats.au_min = au_len;
        if (au_len > mic_stats.au_max) mic_stats.au_max = au_len;
        off = (uint16_t) end;
    }
}

// ------------------------------------------------------------------

static void aacp_packet_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size) {
    UNUSED(channel);
    switch (packet_type) {
        case HCI_EVENT_PACKET:
            switch (hci_event_packet_get_type(packet)) {
                case L2CAP_EVENT_CHANNEL_OPENED: {
                    uint8_t  status = l2cap_event_channel_opened_get_status(packet);
                    uint16_t cid    = l2cap_event_channel_opened_get_local_cid(packet);
                    // A pairing/reset request may cancel an asynchronous open.
                    // Do not resurrect that old peer or overwrite a new CID.
                    if (cid != aacp_cid) {
                        if (status == ERROR_CODE_SUCCESS) l2cap_disconnect(cid);
                        return;
                    }
                    if (status != ERROR_CODE_SUCCESS) {
                        printf("[AACP] channel open FAILED: status 0x%02x\n", status);
                        external_control_diagnostic("AACP channel open failed: status 0x%02x",status);
                        aacp_cid       = 0;
                        aacp_connected = false;
                        aacp_schedule_retry();
                        return;
                    }
                    aacp_cid       = cid;
                    aacp_connected = true;
                    aacp_remote_mtu = l2cap_event_channel_opened_get_remote_mtu(packet);
                    att_bridge_set_peer(aacp_addr, true);
                    printf("[AACP] channel OPEN cid 0x%04x remote_mtu %u — starting handshake\n",
                           cid, l2cap_event_channel_opened_get_remote_mtu(packet));
                    external_control_diagnostic("AACP channel open, remote MTU %u; starting handshake",aacp_remote_mtu);
                    aacp_queue_init_sequence();
                    break;
                }
                case L2CAP_EVENT_CAN_SEND_NOW:
                    if (l2cap_event_can_send_now_get_local_cid(packet) != aacp_cid) return;
                    aacp_handle_can_send_now();
                    break;
                case L2CAP_EVENT_CHANNEL_CLOSED:
                    if (l2cap_event_channel_closed_get_local_cid(packet) != aacp_cid) return;
                    att_bridge_set_peer(aacp_addr, false);
                    ntpods_reset_telemetry(&telemetry);
                    aacp_cancel_session_timers();
                    aacp_got_control = false;
                    printf("[AACP] channel CLOSED\n");
                    external_control_diagnostic("AACP channel closed");
                    aacp_cid       = 0;
                    aacp_connected = false;
                    aacp_tx_head   = 0;
                    aacp_tx_count  = 0;
                    aacp_mic_teardown();
                    aacp_schedule_retry();
                    break;
                default:
                    break;
            }
            break;

        case L2CAP_DATA_PACKET:
            if (channel != aacp_cid || !aacp_connected) return;
            // Audio SDUs first (hot path once the mic runs — stats only, no logs).
            if (aacp_is_audio_sdu(packet, size)) {
                aacp_handle_audio_sdu(packet, size);
                break;
            }

            // Control packets: 04 00 04 00 data header + u16le opcode.
            external_control_packet(false, packet, size);
            heart_rate_receive(packet, size, btstack_run_loop_get_time_ms());
            // Not logged per packet — the AirPods send occasional multi-
            // hundred-byte info bursts that must not stall the run loop.
            if (size >= 6 && packet[0] == 0x04 && packet[1] == 0x00 &&
                packet[2] == 0x04 && packet[3] == 0x00) {
                if (aacp_control_logs < 12 && little_endian_read_16(packet,4) != 0x0058){
                    aacp_control_logs++;
                    printf("[AACP] control opcode=0x%04x bytes=%u\n", little_endian_read_16(packet,4), size);
                }
                ntpods_update_telemetry(&telemetry, packet, size);
                if (!aacp_got_control) {
                    aacp_got_control = true;
                    printf("[AACP] control channel confirmed (first packet)\n");
                    // Host already holds the mic open (USB alt 1)? Fire the
                    // deferred START now that the channel is confirmed.
                    aacp_mic_poll(btstack_run_loop_get_time_ms());
                }
            }
            break;

        default:
            break;
    }
}
