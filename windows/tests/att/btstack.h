#ifndef TEST_BTSTACK_H
#define TEST_BTSTACK_H
#include <stdbool.h>
#include <stdint.h>
#define HCI_EVENT_PACKET 4u
#define L2CAP_DATA_PACKET 6u
#define L2CAP_EVENT_CHANNEL_OPENED 0x70u
#define L2CAP_EVENT_CHANNEL_CLOSED 0x71u
#define L2CAP_EVENT_INCOMING_CONNECTION 0x72u
#define L2CAP_EVENT_CAN_SEND_NOW 0x79u
#define ERROR_CODE_SUCCESS 0u
#define ERROR_CODE_AUTHENTICATION_FAILURE 5u
#define PSM_ATT 0x1fu
typedef uint8_t bd_addr_t[6];
typedef enum { LEVEL_0, LEVEL_1, LEVEL_2, LEVEL_3, LEVEL_4 } gap_security_level_t;
typedef struct btstack_timer_source { void (*callback)(struct btstack_timer_source*); uint32_t delay; } btstack_timer_source_t;
typedef void (*btstack_packet_handler_t)(uint8_t,uint16_t,uint8_t*,uint16_t);
int btstack_run_loop_remove_timer(btstack_timer_source_t*);
void btstack_run_loop_set_timer_handler(btstack_timer_source_t*,void (*)(btstack_timer_source_t*));
void btstack_run_loop_set_timer(btstack_timer_source_t*,uint32_t);
void btstack_run_loop_add_timer(btstack_timer_source_t*);
uint8_t l2cap_disconnect(uint16_t);
uint8_t l2cap_request_can_send_now_event(uint16_t);
uint8_t l2cap_send(uint16_t,const uint8_t*,uint16_t);
uint16_t l2cap_max_mtu(void);
uint8_t l2cap_create_channel(btstack_packet_handler_t,bd_addr_t,uint16_t,uint16_t,uint16_t*);
uint8_t l2cap_register_service(btstack_packet_handler_t,uint16_t,uint16_t,gap_security_level_t);
void l2cap_accept_connection(uint16_t);
void l2cap_decline_connection(uint16_t);
gap_security_level_t gap_get_security_level(void);
void gap_set_security_level(gap_security_level_t);
gap_security_level_t gap_security_level(uint16_t);
static inline uint16_t test_u16(const uint8_t*p) { return (uint16_t)(p[0] | ((uint16_t)p[1]<<8)); }
static inline void test_address(const uint8_t*p,bd_addr_t out) { for(unsigned i=0;i<6;i++)out[i]=p[5-i]; }
static inline uint8_t hci_event_packet_get_type(const uint8_t*p) { return p[0]; }
static inline void l2cap_event_incoming_connection_get_address(const uint8_t*p,bd_addr_t out) { test_address(p+2,out); }
static inline uint16_t l2cap_event_incoming_connection_get_local_cid(const uint8_t*p) { return test_u16(p+12); }
static inline uint16_t l2cap_event_incoming_connection_get_psm(const uint8_t*p) { return test_u16(p+10); }
static inline uint8_t l2cap_event_channel_opened_get_status(const uint8_t*p) { return p[2]; }
static inline void l2cap_event_channel_opened_get_address(const uint8_t*p,bd_addr_t out) { test_address(p+3,out); }
static inline uint16_t l2cap_event_channel_opened_get_local_cid(const uint8_t*p) { return test_u16(p+13); }
static inline uint16_t l2cap_event_channel_opened_get_psm(const uint8_t*p) { return test_u16(p+11); }
static inline uint16_t l2cap_event_channel_opened_get_handle(const uint8_t*p) { return test_u16(p+9); }
static inline uint16_t l2cap_event_channel_opened_get_remote_mtu(const uint8_t*p) { return test_u16(p+19); }
static inline uint16_t l2cap_event_channel_closed_get_local_cid(const uint8_t*p) { return test_u16(p+2); }
static inline uint16_t l2cap_event_can_send_now_get_local_cid(const uint8_t*p) { return test_u16(p+2); }
#endif
