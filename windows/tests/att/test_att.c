#include <assert.h>
#include <stdio.h>
#include "../../if820/host/src/att_bridge.c"
static btstack_timer_source_t *scheduled;
static uint8_t create_status, send_status, register_status, request_status;
static uint16_t next_cid, last_closed, last_accepted, last_declined;
static unsigned creates, sends, registrations, forwards, requests;
static gap_security_level_t service_security, link_security;
static uint8_t last_sent[ATT_MTU];
static uint16_t last_size;
static const bd_addr_t a={1,2,3,4,5,6},b={6,5,4,3,2,1};
int btstack_run_loop_remove_timer(btstack_timer_source_t*t){if(scheduled==t)scheduled=NULL;return 0;}
void btstack_run_loop_set_timer_handler(btstack_timer_source_t*t,void(*f)(btstack_timer_source_t*)){t->callback=f;}
void btstack_run_loop_set_timer(btstack_timer_source_t*t,uint32_t d){t->delay=d;}
void btstack_run_loop_add_timer(btstack_timer_source_t*t){assert(!scheduled);scheduled=t;}
uint8_t l2cap_disconnect(uint16_t c){last_closed=c;return 0;}
uint8_t l2cap_request_can_send_now_event(uint16_t c){assert(c);requests++;return request_status;}
uint8_t l2cap_send(uint16_t c,const uint8_t*p,uint16_t n){assert(c);sends++;memcpy(last_sent,p,n);last_size=n;return send_status;}
uint16_t l2cap_max_mtu(void){return ATT_MTU;}
uint8_t l2cap_create_channel(btstack_packet_handler_t f,bd_addr_t addr,uint16_t psm,uint16_t mtu,uint16_t*out){assert(f==packet_handler&&memcmp(addr,peer,6)==0&&psm==PSM_ATT&&mtu==ATT_MTU);creates++;if(!create_status)*out=++next_cid;return create_status;}
uint8_t l2cap_register_service(btstack_packet_handler_t f,uint16_t psm,uint16_t mtu,gap_security_level_t s){assert(f==packet_handler&&psm==PSM_ATT&&mtu==ATT_MTU&&s==LEVEL_2);registrations++;return register_status;}
void l2cap_accept_connection(uint16_t c){last_accepted=c;}
void l2cap_decline_connection(uint16_t c){last_declined=c;}
gap_security_level_t gap_get_security_level(void){return service_security;}
void gap_set_security_level(gap_security_level_t s){service_security=s;}
gap_security_level_t gap_security_level(uint16_t h){(void)h;return link_security;}
void external_control_packet(bool att,const uint8_t*p,uint16_t n){assert(att&&p&&n);forwards++;}
static void put16(uint8_t*p,uint16_t n){p[0]=(uint8_t)n;p[1]=(uint8_t)(n>>8);}
static void putaddr(uint8_t*p,const uint8_t*addr){for(unsigned i=0;i<6;i++)p[i]=addr[5-i];}
static void tick(void){assert(scheduled);btstack_timer_source_t*t=scheduled;scheduled=NULL;t->callback(t);}
static void small_event(uint8_t event,uint16_t c){uint8_t p[4]={event,2,0,0};put16(p+2,c);packet_handler(HCI_EVENT_PACKET,0,p,sizeof(p));}
static void incoming_event(const uint8_t*addr,uint16_t c){uint8_t p[16]={L2CAP_EVENT_INCOMING_CONNECTION,14};putaddr(p+2,addr);put16(p+10,PSM_ATT);put16(p+12,c);packet_handler(HCI_EVENT_PACKET,0,p,sizeof(p));}
static void opened_event(const uint8_t*addr,uint16_t c,uint16_t mtu,uint8_t status){uint8_t p[26]={L2CAP_EVENT_CHANNEL_OPENED,24};p[2]=status;putaddr(p+3,addr);put16(p+11,PSM_ATT);put16(p+13,c);put16(p+19,mtu);packet_handler(HCI_EVENT_PACKET,0,p,sizeof(p));}
static void reset(void){scheduled=NULL;initialized=registered=peer_connected=opened=send_requested=false;cid=remote_mtu=0;head=count=connect_attempts=send_attempts=0;incoming=last_error=0;work_kind=WORK_NONE;create_status=send_status=register_status=request_status=0;next_cid=100;last_closed=last_accepted=last_declined=0;creates=sends=registrations=forwards=requests=0;service_security=LEVEL_0;link_security=LEVEL_2;}
int main(void){
 uint8_t p[16]={0x0a,0x2a,0};
 reset();att_bridge_init();att_bridge_init();assert(registrations==1&&att_bridge_registered()&&service_security==LEVEL_2);
 assert(!att_bridge_send(p,3));incoming_event(a,50);assert(last_declined==50&&!last_accepted);
 att_bridge_set_peer(a,true);assert(!creates&&!scheduled);incoming_event(b,51);assert(last_declined==51);
 incoming_event(a,52);assert(last_accepted==52&&att_bridge_incoming()==1);opened_event(a,52,64,0);assert(att_bridge_ready());
 packet_handler(L2CAP_DATA_PACKET,53,p,3);assert(!forwards);packet_handler(L2CAP_DATA_PACKET,52,p,3);assert(forwards==1);
 assert(att_bridge_send(p,3));p[0]=0xff;small_event(L2CAP_EVENT_CAN_SEND_NOW,52);assert(sends==1&&last_size==3&&last_sent[0]==0x0a);
 assert(!att_bridge_send(p,0)&&!att_bridge_send(NULL,3)&&!att_bridge_send(p,65));
 for(unsigned i=0;i<ATT_QUEUE;i++)assert(att_bridge_send(p,3));assert(!att_bridge_send(p,3)&&att_bridge_error()==ATT_QUEUE_FULL);
 att_bridge_set_peer(NULL,false);assert(!att_bridge_ready()&&!scheduled&&!count&&last_closed==52);
 // Retired outgoing opens, including the same peer, cannot attach to a new CID.
 reset();att_bridge_init();att_bridge_set_peer(a,true);assert(att_bridge_send(p,3));tick();uint16_t old=cid;assert(creates==1);
 att_bridge_set_peer(NULL,false);att_bridge_set_peer(b,true);assert(att_bridge_send(p,3));tick();uint16_t current=cid;
 opened_event(a,old,100,0);assert(last_closed==old&&cid==current&&!att_bridge_ready());opened_event(b,current,100,0);assert(att_bridge_ready());
 small_event(L2CAP_EVENT_CHANNEL_CLOSED,old);assert(att_bridge_ready());
 // An incoming connection supersedes an outgoing attempt without losing queued data.
 reset();att_bridge_init();att_bridge_set_peer(a,true);assert(att_bridge_send(p,3));tick();old=cid;incoming_event(a,70);assert(last_closed==old&&cid==70&&count==1);
 opened_event(a,old,100,0);assert(cid==70&&!opened);opened_event(a,70,100,0);assert(opened);small_event(L2CAP_EVENT_CAN_SEND_NOW,70);assert(sends==1&&!count);
 // Connection failures are bounded and delayed; a new user request can retry.
 reset();att_bridge_init();att_bridge_set_peer(a,true);create_status=4;assert(att_bridge_send(p,3));for(unsigned i=0;i<3;i++)tick();assert(creates==3&&!scheduled&&!count&&!opened);
 create_status=0;assert(att_bridge_send(p,3));tick();old=cid;assert(scheduled&&scheduled->delay==10000);tick();assert(last_closed==old&&scheduled&&scheduled->delay==750);
 // Remote MTU learned after queuing rejects the whole queued transaction.
 tick();opened_event(a,cid,2,0);small_event(L2CAP_EVENT_CAN_SEND_NOW,cid);assert(!sends&&!count&&last_error==ATT_OVER_MTU);
 // Send failures cannot busy-loop, and eventually discard the failed transaction.
 reset();att_bridge_init();att_bridge_set_peer(a,true);incoming_event(a,80);opened_event(a,80,100,0);send_status=0x57;assert(att_bridge_send(p,3));
 for(unsigned i=0;i<ATT_SEND_ATTEMPTS;i++){small_event(L2CAP_EVENT_CAN_SEND_NOW,80);if(i+1<ATT_SEND_ATTEMPTS){assert(scheduled&&scheduled->delay==50);tick();}}
 assert(sends==ATT_SEND_ATTEMPTS&&!count&&!scheduled);
 // Closing the channel does not replay in-flight ATT commands.
 assert(att_bridge_send(p,3));small_event(L2CAP_EVENT_CHANNEL_CLOSED,80);assert(!count&&!att_bridge_ready()&&!scheduled);
 // Refuse an unexpectedly unencrypted link even if OPENED says success.
 reset();att_bridge_init();att_bridge_set_peer(a,true);incoming_event(a,90);link_security=LEVEL_1;opened_event(a,90,100,0);assert(!att_bridge_ready()&&last_closed==90&&last_error==5);
 for(unsigned i=0;i<16;i++){uint8_t malformed[16]={L2CAP_EVENT_INCOMING_CONNECTION};packet_handler(HCI_EVENT_PACKET,0,malformed,(uint16_t)i);}assert(last_accepted==90);
 reset();register_status=0x56;att_bridge_init();assert(!att_bridge_registered()&&att_bridge_error()==0x56);
 puts("ATT bridge: peer isolation, lazy opens, stale CID rejection, MTU/queue bounds, encryption and delayed retry lifecycle PASS");return 0;
}
