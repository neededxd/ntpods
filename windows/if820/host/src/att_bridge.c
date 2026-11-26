// SPDX-License-Identifier: GPL-3.0-only
// Classic ATT for the AirPods hearing-assistance service. No BLE or audio path.
#include "att_bridge.h"
#include "btstack.h"
#include <string.h>

#define ATT_MTU 4092u
#define ATT_QUEUE 8u
#define ATT_CONNECT_ATTEMPTS 3u
#define ATT_SEND_ATTEMPTS 20u
enum { ATT_NO_PEER = 0x10001u, ATT_BAD_PACKET, ATT_QUEUE_FULL,
       ATT_OVER_MTU, ATT_OPEN_TIMEOUT, ATT_RETRIES_EXHAUSTED };
enum { WORK_NONE, WORK_CONNECT, WORK_OPEN_TIMEOUT, WORK_SEND };
typedef struct { uint16_t size; uint8_t data[ATT_MTU]; } att_packet;
static att_packet queue[ATT_QUEUE];
static unsigned head, count, connect_attempts, send_attempts;
static bool initialized, registered, peer_connected, opened, send_requested;
static uint16_t cid, remote_mtu;
static bd_addr_t peer;
static uint32_t incoming, last_error;
static uint8_t work_kind;
static btstack_timer_source_t work_timer;
extern void external_control_packet(bool att, const uint8_t *packet, uint16_t size);
static void packet_handler(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size);
static void work_handler(btstack_timer_source_t *timer);

static void cancel_work(void) {
    btstack_run_loop_remove_timer(&work_timer);
    work_kind = WORK_NONE;
}
static void schedule(uint8_t kind, uint32_t delay) {
    cancel_work();
    work_kind = kind;
    btstack_run_loop_set_timer_handler(&work_timer, work_handler);
    btstack_run_loop_set_timer(&work_timer, delay);
    btstack_run_loop_add_timer(&work_timer);
}
static void clear_queue(void) { head = count = send_attempts = 0; }
static void retire_channel(void) {
    // Clear ownership BEFORE disconnect: a late OPENED/CLOSED belongs to the
    // retired CID and cannot attach to a new peer or overwrite its channel.
    uint16_t old = cid;
    cid = remote_mtu = 0;
    opened = send_requested = false;
    cancel_work();
    if (old) (void)l2cap_disconnect(old);
}
static void retry_connect(void) {
    if (!peer_connected || !count) return;
    if (connect_attempts >= ATT_CONNECT_ATTEMPTS) {
        // Do not keep retrying a dormant ATT service and disturb shared audio.
        clear_queue();
        if (!last_error) last_error = ATT_RETRIES_EXHAUSTED;
        return;
    }
    schedule(WORK_CONNECT, 750u);
}
static void request_send(void) {
    if (!opened || !cid || !count || send_requested) return;
    send_requested = true;
    uint8_t status = l2cap_request_can_send_now_event(cid);
    if (status != ERROR_CODE_SUCCESS) {
        send_requested = false;
        last_error = status;
        if (++send_attempts >= ATT_SEND_ATTEMPTS) clear_queue();
        else schedule(WORK_SEND, 50u);
    }
}
static void send_one(void) {
    send_requested = false;
    if (!opened || !cid || !count) return;
    att_packet *packet = &queue[head];
    if (packet->size > remote_mtu || packet->size > l2cap_max_mtu()) {
        last_error = ATT_OVER_MTU;
        clear_queue(); // Preserve transaction ordering: do not skip one PDU.
        return;
    }
    uint8_t status = l2cap_send(cid, packet->data, packet->size);
    if (status != ERROR_CODE_SUCCESS) {
        last_error = status;
        if (++send_attempts >= ATT_SEND_ATTEMPTS) clear_queue();
        else schedule(WORK_SEND, 50u);
        return;
    }
    last_error = 0;
    send_attempts = 0;
    head = (head + 1u) % ATT_QUEUE;
    --count;
    // Avoid recursive CAN_SEND_NOW delivery and leave time for audio events.
    if (count) schedule(WORK_SEND, 1u);
}
static void work_handler(btstack_timer_source_t *timer) {
    (void)timer;
    uint8_t kind = work_kind;
    work_kind = WORK_NONE;
    if (!peer_connected) return;
    if (kind == WORK_OPEN_TIMEOUT) {
        if (!cid || opened) return;
        last_error = ATT_OPEN_TIMEOUT;
        retire_channel();
        retry_connect();
    } else if (kind == WORK_CONNECT) {
        if (cid || !count) return;
        ++connect_attempts;
        schedule(WORK_OPEN_TIMEOUT, 10000u);
        uint8_t status = l2cap_create_channel(packet_handler, peer, PSM_ATT,
                                            ATT_MTU, &cid);
        if (status != ERROR_CODE_SUCCESS) {
            cid = 0;
            cancel_work();
            last_error = status;
            retry_connect();
        }
    } else if (kind == WORK_SEND) {
        request_send();
    }
}

void att_bridge_init(void) {
    if (initialized) return;
    initialized = true;
    // l2cap_create_channel uses the GAP service level for outgoing channels.
    // BTstack already defaults to LEVEL_2; preserve any stronger caller setting.
    if (gap_get_security_level() < LEVEL_2) gap_set_security_level(LEVEL_2);
    uint8_t status = l2cap_register_service(packet_handler, PSM_ATT, ATT_MTU, LEVEL_2);
    registered = status == ERROR_CODE_SUCCESS;
    last_error = status;
}
void att_bridge_set_peer(const uint8_t addr[6], bool connected) {
    if (connected && addr && peer_connected && memcmp(peer, addr, sizeof(peer)) == 0) return;
    peer_connected = false;
    retire_channel();
    clear_queue();
    connect_attempts = 0;
    last_error = 0;
    memset(peer, 0, sizeof(peer));
    if (connected && addr) {
        memcpy(peer, addr, sizeof(peer));
        peer_connected = true;
    }
}
bool att_bridge_send(const uint8_t *packet, uint16_t size) {
    if (!peer_connected) { last_error = ATT_NO_PEER; return false; }
    if (!packet || !size || size > ATT_MTU) { last_error = ATT_BAD_PACKET; return false; }
    if (size > l2cap_max_mtu() || (opened && size > remote_mtu)) { last_error = ATT_OVER_MTU; return false; }
    if (count == ATT_QUEUE) { last_error = ATT_QUEUE_FULL; return false; }
    bool was_empty = count == 0;
    att_packet *target = &queue[(head + count) % ATT_QUEUE];
    memcpy(target->data, packet, size);
    target->size = size;
    ++count;
    if (opened) {
        if (work_kind == WORK_NONE) request_send();
    } else if (!cid && work_kind == WORK_NONE) {
        if (was_empty) connect_attempts = 0;
        schedule(WORK_CONNECT, 1u); // lazy fallback only after an actual ATT send
    }
    return true;
}
bool att_bridge_ready(void) { return peer_connected && opened; }
bool att_bridge_registered(void) { return registered; }
uint32_t att_bridge_incoming(void) { return incoming; }
uint32_t att_bridge_error(void) { return last_error; }

static void packet_handler(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size) {
    if (type == L2CAP_DATA_PACKET) {
        if (peer_connected && opened && channel == cid && size && size <= ATT_MTU)
            external_control_packet(true, packet, size);
        return;
    }
    if (type != HCI_EVENT_PACKET || size < 2) return;
    switch (hci_event_packet_get_type(packet)) {
        case L2CAP_EVENT_INCOMING_CONNECTION: {
            if (size < 16) return;
            bd_addr_t address;
            l2cap_event_incoming_connection_get_address(packet, address);
            uint16_t local = l2cap_event_incoming_connection_get_local_cid(packet);
            if (!peer_connected || memcmp(address, peer, sizeof(peer)) != 0 || opened ||
                l2cap_event_incoming_connection_get_psm(packet) != PSM_ATT) {
                l2cap_decline_connection(local);
                return;
            }
            ++incoming;
            // Prefer the selected peer's incoming channel over our pending open.
            retire_channel();
            cid = local;
            schedule(WORK_OPEN_TIMEOUT, 10000u);
            l2cap_accept_connection(local);
            break;
        }
        case L2CAP_EVENT_CHANNEL_OPENED: {
            if (size < 21) return;
            uint8_t status = l2cap_event_channel_opened_get_status(packet);
            uint16_t local = l2cap_event_channel_opened_get_local_cid(packet);
            bd_addr_t address;
            l2cap_event_channel_opened_get_address(packet, address);
            if (!peer_connected || local != cid || memcmp(address, peer, sizeof(peer)) != 0 ||
                l2cap_event_channel_opened_get_psm(packet) != PSM_ATT) {
                if (!status) (void)l2cap_disconnect(local);
                return;
            }
            cancel_work();
            if (status) {
                cid = 0;
                last_error = status;
                retry_connect();
                return;
            }
            if (gap_security_level(l2cap_event_channel_opened_get_handle(packet)) < LEVEL_2) {
                last_error = ERROR_CODE_AUTHENTICATION_FAILURE;
                retire_channel();
                clear_queue();
                return;
            }
            remote_mtu = l2cap_event_channel_opened_get_remote_mtu(packet);
            opened = true;
            last_error = 0;
            connect_attempts = send_attempts = 0;
            request_send();
            break;
        }
        case L2CAP_EVENT_CHANNEL_CLOSED:
            if (size < 4 || l2cap_event_channel_closed_get_local_cid(packet) != cid) return;
            cid = remote_mtu = 0;
            opened = send_requested = false;
            cancel_work();
            // Do not resend an interrupted ATT transaction after a channel loss.
            clear_queue();
            break;
        case L2CAP_EVENT_CAN_SEND_NOW:
            if (size >= 4 && l2cap_event_can_send_now_get_local_cid(packet) == cid) send_one();
            break;
        default: break;
    }
}
