//
// Created by Sean on 8/10/23.
//

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include <ctype.h>

#include "btstack_hci.h"
#include "btstack_avdtp_source.h"
#include "../pico_w_led.h"


#define A2DP_SOURCE_DEMO_INQUIRY_DURATION_1280MS 12

static btstack_packet_callback_registration_t hci_event_callback_registration;

static char device_addr_string[] = "00:00:00:00:00:00";
static bd_addr_t device_addr;
static bd_addr_t device_addr_list[2];

static bool scan_active = true;
static bool controller_ready = false;
static bool connection_allowed = true;
static btstack_timer_source_t reconnect_timer;
static bool slot_mac_valid(const uint8_t mac[6]);

// The upstream release requires a button press to reconnect a saved headset.
// Retry the saved peer on boot and after link loss for normal plug-and-play use.
// This timer runs in BTstack context; do not sleep or rescan for other peers.
static void reconnect_saved_peer(btstack_timer_source_t *timer) {
    if (!connection_allowed || !controller_ready || scan_active || !slot_mac_valid(device_addr)) return;
    if (!get_a2dp_connected_flag()) avdtp_source_establish_stream();
    btstack_run_loop_set_timer(timer, 10000);
    btstack_run_loop_add_timer(timer);
}

static void schedule_saved_peer_reconnect(uint32_t delay_ms) {
    if (!connection_allowed) return;
    btstack_run_loop_remove_timer(&reconnect_timer);
    btstack_run_loop_set_timer_handler(&reconnect_timer, reconnect_saved_peer);
    btstack_run_loop_set_timer(&reconnect_timer, delay_ms);
    btstack_run_loop_add_timer(&reconnect_timer);
}


const char * get_device_addr_string(){
    return device_addr_string;
}

bd_addr_t * get_device_addr(){
    return &device_addr;
}

bd_addr_t * get_device_addr_from_list(uint8_t i){
    return &device_addr_list[i];
}

void gap_start_scanning(void){
    connection_allowed = true;
    btstack_run_loop_remove_timer(&reconnect_timer);
    printf("Start scanning...\n");
    gap_inquiry_start(A2DP_SOURCE_DEMO_INQUIRY_DURATION_1280MS);
    scan_active = true;
    set_led_mode_off();
    set_led_mode_pairing();
}

void host_peer_connection_enabled(bool enabled) {
    connection_allowed=enabled;
    btstack_run_loop_remove_timer(&reconnect_timer);
    if (!enabled) { scan_active=false; gap_inquiry_stop(); }
    else if (slot_mac_valid(device_addr)) { scan_active=false; schedule_saved_peer_reconnect(10); }
    else gap_start_scanning();
}


static void hci_packet_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size){
    UNUSED(channel);
    UNUSED(size);
    if (packet_type != HCI_EVENT_PACKET) return;
    uint8_t status;
    UNUSED(status);

    bd_addr_t address;
    uint32_t cod;
    bool is_airpods;

    // Service Class: Rendering | Audio, Major Device Class: Audio
    const uint32_t bluetooth_speaker_cod = 0x200000 | 0x040000 | 0x000400;

    switch (hci_event_packet_get_type(packet)){
        case  BTSTACK_EVENT_STATE:
            if (btstack_event_state_get_state(packet) != HCI_STATE_WORKING) return;
            controller_ready = true;
            if (!slot_mac_valid(device_addr)) {
                gap_start_scanning();
            } else {
                scan_active = false;
                schedule_saved_peer_reconnect(500);
            }
            break;

        case HCI_EVENT_DISCONNECTION_COMPLETE:
            if (!scan_active && slot_mac_valid(device_addr)) schedule_saved_peer_reconnect(3000);
            break;

        case HCI_EVENT_USER_CONFIRMATION_REQUEST:
            if (size < 12) break;
            hci_event_user_confirmation_request_get_bd_addr(packet, address);
            // This dedicated audio dongle has no display/keyboard. Confirm the
            // Just Works exchange only for the AirPods selected by discovery
            // or restored from this application's saved peer, never a stranger.
            if (slot_mac_valid(device_addr) && bd_addr_cmp(address, device_addr) == 0) {
                status = gap_ssp_confirmation_response(address);
                printf("[PAIR] confirmed selected AirPods %s, status=0x%02x\n",
                       bd_addr_to_str(address), status);
            } else {
                status = gap_ssp_confirmation_negative(address);
                printf("[PAIR] rejected unexpected peer %s, status=0x%02x\n",
                       bd_addr_to_str(address), status);
            }
            break;

        case HCI_EVENT_PIN_CODE_REQUEST:
            printf("Pin code request - using '0000'\n");
            hci_event_pin_code_request_get_bd_addr(packet, address);
            gap_pin_code_response(address, "0000");
            break;
        case GAP_EVENT_INQUIRY_RESULT:
            if (!connection_allowed) break;
            is_airpods = false;
            gap_event_inquiry_result_get_bd_addr(packet, address);
            // print info
            printf("Device found: %s ",  bd_addr_to_str(address));
            cod = gap_event_inquiry_result_get_class_of_device(packet);
            printf("with COD: %06" PRIx32, cod);
            if (gap_event_inquiry_result_get_rssi_available(packet)){
                printf(", rssi %d dBm", (int8_t) gap_event_inquiry_result_get_rssi(packet));
            }
            if (gap_event_inquiry_result_get_name_available(packet)){
                char name_buffer[240];
                int name_len = gap_event_inquiry_result_get_name_len(packet);
                if (name_len > (int)sizeof(name_buffer)-1) name_len = sizeof(name_buffer)-1;
                memcpy(name_buffer, gap_event_inquiry_result_get_name(packet), name_len);
                name_buffer[name_len] = 0;
                printf(", name '%s'", name_buffer);
                for (int i=0;i<name_len;i++) name_buffer[i]=(char)tolower((unsigned char)name_buffer[i]);
                is_airpods = strstr(name_buffer,"airpods") != NULL;
            }
            printf("\n");
            if (is_airpods && (cod & bluetooth_speaker_cod) == bluetooth_speaker_cod){
                memcpy(device_addr, address, 6);
                printf("Bluetooth speaker detected, trying to connect to %s...\n", bd_addr_to_str(device_addr));
                scan_active = false;
                gap_inquiry_stop();

                uint8_t currect_slot = read_uint8_last_flash();

                if (currect_slot == 0x1){
                    write_slot1_mac(device_addr);
                }
    
                if (currect_slot == 0x2){
                    write_slot2_mac(device_addr);
                }
                avdtp_source_establish_stream();
                schedule_saved_peer_reconnect(10000);
            }
            break;
        case GAP_EVENT_INQUIRY_COMPLETE:
            if (scan_active){
                printf("No Bluetooth speakers found, scanning again...\n");
                gap_inquiry_start(A2DP_SOURCE_DEMO_INQUIRY_DURATION_1280MS);
            }
            break;
        default:
            break;
    }
}


// Erased flash (FF...) or filler patterns are not usable peer addresses.
static bool slot_mac_valid(const uint8_t mac[6]){
    if (mac[0] == 0xFF) return false;
    for (int i = 1; i < 6; i++) {
        if (mac[i] != mac[0]) return true;   // any variation -> looks real
    }
    return false;   // all six bytes identical -> garbage
}

void get_link_keys(void){
    bd_addr_t  addr;
    link_key_t link_key;
    link_key_type_t type;
    btstack_link_key_iterator_t it;
    const char * addr_str;
    bool have_key0 = false;
    bool have_key1 = false;

    int ok = gap_link_key_iterator_init(&it);
    if (!ok) {
        printf("Link key iterator not implemented\n");
        return;
    }
    printf("Stored First link key: \n");

    // NOTE: don't print the key material itself — the log is user-visible
    // over the USB CDC debug console (upstream dumped it to UART).
    if (gap_link_key_iterator_get_next(&it, addr, link_key, &type)){
        addr_str = bd_addr_to_str(addr);
        printf("%s - type %u\n", addr_str, (int) type);
        strncpy(device_addr_string, addr_str, sizeof(device_addr_string) - 1);
        sscanf_bd_addr(device_addr_string, device_addr_list[0]);
        have_key0 = true;
    }

    //sscanf_bd_addr(device_addr_string, device_addr);

    if (gap_link_key_iterator_get_next(&it, addr, link_key, &type)){
        addr_str = bd_addr_to_str(addr);
        printf("%s - type %u\n", addr_str, (int) type);
        strncpy(device_addr_string, addr_str, sizeof(device_addr_string) - 1);
        sscanf_bd_addr(device_addr_string, device_addr_list[1]);
        have_key1 = true;
    }

    printf(".\n");
    gap_link_key_iterator_done(&it);

    uint8_t currect_slot = read_uint8_last_flash();

    printf("currect slot iss %d\n", currect_slot);

    if(currect_slot == 0x1){
        set_led_mode_double_blink();
        bd_addr_t  addr_flash_slot1;
        read_slot1_mac(addr_flash_slot1);
        printf("cur slot1 flash addr is %s\n ", bd_addr_to_str(addr_flash_slot1));
        if (slot_mac_valid(addr_flash_slot1)) {
            memcpy(device_addr, addr_flash_slot1, sizeof(bd_addr_t));
        } else if (have_key0) {
            // slot MAC lost/corrupted -> fall back to the paired device's address
            printf("slot1 MAC invalid, falling back to link-key addr %s\n", bd_addr_to_str(device_addr_list[0]));
            memcpy(device_addr, device_addr_list[0], sizeof(bd_addr_t));
        }
    }

    if(currect_slot == 0x2){
        //printf("currect slot is 2\n");
        set_led_mode_triple_blink();
        bd_addr_t  addr_flash_slot2;
        read_slot2_mac(addr_flash_slot2);
        printf("cur slot2 flash addr is %s\n ", bd_addr_to_str(addr_flash_slot2));
        if (slot_mac_valid(addr_flash_slot2)) {
            memcpy(device_addr, addr_flash_slot2, sizeof(bd_addr_t));
        } else if (have_key1 || have_key0) {
            const uint8_t *fb = have_key1 ? device_addr_list[1] : device_addr_list[0];
            printf("slot2 MAC invalid, falling back to link-key addr %s\n", bd_addr_to_str(fb));
            memcpy(device_addr, fb, sizeof(bd_addr_t));
        }
    }

}


static btstack_packet_callback_registration_t hci_event_callback_registration;


static void packet_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size){
    UNUSED(size);
    UNUSED(channel);
    bd_addr_t local_addr;
    if (packet_type != HCI_EVENT_PACKET) return;
    switch(hci_event_packet_get_type(packet)){
        case BTSTACK_EVENT_STATE:
            if (btstack_event_state_get_state(packet) != HCI_STATE_WORKING) return;
            gap_local_bd_addr(local_addr);
            printf("BTstack up and running on %s.\n", bd_addr_to_str(local_addr));
            break;
        default:
            break;
    }
}


// separate registration for the state logger — reusing hci_event_callback_registration
// for both handlers means the second hci_add_event_handler() call is rejected as a
// duplicate list item and only the callback assigned last would ever run
static btstack_packet_callback_registration_t hci_state_callback_registration;

void bt_hci_init(void){

    // inform about BTstack state
    hci_state_callback_registration.callback = &packet_handler;
    hci_add_event_handler(&hci_state_callback_registration);

    // Request role change on reconnecting headset to always use them in slave mode
    hci_set_master_slave_policy(0);
    // enabled EIR
    hci_set_inquiry_mode(INQUIRY_MODE_RSSI_AND_EIR);

    // Set local name with a template Bluetooth address, that will be automatically
    // replaced with a actual address once it is available, i.e. when BTstack boots
    // up and starts talking to a Bluetooth module.
    gap_set_local_name("NTPods IF820");
    gap_discoverable_control(0);
    gap_set_class_of_device(0x200408);

    /* Register for HCI events */
    hci_event_callback_registration.callback = &hci_packet_handler;
    hci_add_event_handler(&hci_event_callback_registration);

    get_link_keys();

}
