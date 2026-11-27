//
// Created by  on 8/10/23.
//

#include <stdint.h>
#include "btstack.h"


#ifndef PICOW_USB_BT_AUDIO_BTSTACK_HCI_H
#define PICOW_USB_BT_AUDIO_BTSTACK_HCI_H

static void hci_packet_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size);
void bt_hci_init(void);

const char * get_device_addr_string();
bd_addr_t * get_device_addr();
bd_addr_t * get_device_addr_from_list(uint8_t i);
void get_link_keys();
void host_peer_connection_enabled(bool enabled);
void host_peer_repair_pairing(void);
void host_peer_set_startup_enabled(bool enabled);
void host_peer_poll(uint32_t now, bool ready);
uint8_t host_peer_auth_error(void);
bool host_peer_retry_blocked(void);
bool host_peer_pairing(void);
bool host_peer_pairing_timed_out(void);
bool host_peer_connection_allowed(void);


#endif //PICOW_USB_BT_AUDIO_BTSTACK_HCI_H
