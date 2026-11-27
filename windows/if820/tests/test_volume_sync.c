// SPDX-License-Identifier: GPL-3.0-only
#include "volume_sync.h"
#include "ntpods_protocol.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static unsigned sends, profiles, boundaries, events, phases;
static uint8_t sent, mode, result;
static uint32_t nonce;
static char origin[16], last_phase[16];
static bool muted;
static uint8_t send_remote(uint8_t value){++sends;sent=value;return result;}
static bool send_profile(uint8_t value,uint32_t id){++profiles;mode=value;nonce=id;return true;}
static void phase_changed(void){++phases;}
static void emit(const char *source,uint8_t value,uint32_t epoch,uint32_t seq,const char *phase,bool mute){
    (void)value;(void)epoch;assert(seq>events);events=seq;
    snprintf(origin,sizeof(origin),"%s",source);snprintf(last_phase,sizeof(last_phase),"%s",phase);muted=mute;
}
static void boundary(void){++boundaries;}
static void init(void){
    const volume_sync_ops ops={send_remote,send_profile,phase_changed,emit,boundary};
    sends=profiles=boundaries=events=phases=0;sent=mode=result=0;nonce=0;
    origin[0]=last_phase[0]=0;muted=false;volume_sync_init(&ops);
}
static void ack_profile(uint8_t active,uint32_t id,uint32_t now){
    uint8_t data[8]={1,active,1,0};
    for(unsigned i=0;i<4;i++)data[4+i]=(uint8_t)(id>>(8*i));
    volume_sync_profile_status(data,sizeof(data),now);
}
static void active(uint8_t value){
    init();assert(volume_sync_request(true,value,0));volume_sync_connected(0);
    volume_sync_poll(0);assert(!sends&&mode==0);
    ack_profile(0,nonce,1);assert(!strcmp(volume_sync_phase(),"setting"));
    volume_sync_poll(1);assert(sends==1&&sent==value);
    volume_sync_response(true,value,2);volume_sync_poll(2);
    assert(mode==1&&!strcmp(volume_sync_phase(),"enabling"));
    ack_profile(1,nonce,3);assert(!strcmp(volume_sync_phase(),"active"));
    assert(boundaries==1&&volume_sync_confirmed()==value);
}
static void handshake_and_coalescing(void){
    init();volume_sync_request(true,40,0);volume_sync_connected(0);volume_sync_poll(0);
    uint32_t probe=nonce;ack_profile(0,probe-1,1);assert(!strcmp(volume_sync_phase(),"probing"));
    ack_profile(0,probe,2);result=12;volume_sync_poll(2);assert(sends==1);
    volume_sync_set(50,3);result=0;volume_sync_poll(3);assert(sent==50&&sends==2);
    volume_sync_set(60,4);volume_sync_set(70,5);volume_sync_poll(5);assert(sends==2);
    volume_sync_response(true,50,6);volume_sync_poll(6);assert(sent==70&&sends==3&&mode==0);
    volume_sync_response(true,70,7);volume_sync_poll(7);assert(mode==1);
    volume_sync_set(80,8);ack_profile(1,nonce,8);assert(!strcmp(volume_sync_phase(),"enabling")&&!volume_sync_playback_allowed());
    volume_sync_poll(8);volume_sync_response(true,80,9);assert(!strcmp(volume_sync_phase(),"active")&&volume_sync_playback_allowed());
}
static void provenance_and_pause(void){
    active(50);
    volume_sync_notification(20,false,4);assert(!strcmp(origin,"snapshot")&&volume_sync_desired()==50);
    volume_sync_notification(50,true,5);assert(!strcmp(origin,"remote"));
    volume_sync_notification(55,true,6);assert(!strcmp(origin,"remote")&&volume_sync_desired()==55);
    assert(volume_sync_renew(6)&&volume_sync_desired()==55);
    volume_sync_pause(true,7);volume_sync_poll(7);assert(sent==0);
    volume_sync_set(60,8);volume_sync_response(true,0,9);volume_sync_notification(0,true,10);
    assert(muted&&strcmp(origin,"remote")&&volume_sync_desired()==60);
    unsigned count=sends;volume_sync_poll(11);assert(sends==count);
    volume_sync_pause(false,12);volume_sync_poll(12);assert(sent==60);
    volume_sync_response(true,60,13);assert(!strcmp(origin,"confirmed"));
    volume_sync_notification(60,false,14);assert(!strcmp(origin,"snapshot"));
    volume_sync_notification(60,true,15);assert(!strcmp(origin,"remote"));
}
static void timeouts_and_legacy(void){
    init();volume_sync_connected(0);volume_sync_notification(50,true,1);
    volume_sync_poll(300);assert(!sends&&volume_sync_desired()==50);
    init();volume_sync_connected(0);volume_sync_poll(249);assert(!sends);
    volume_sync_poll(250);assert(sent==127&&sends==1);volume_sync_response(true,127,251);
    volume_sync_notification(80,true,252);volume_sync_poll(500);assert(sends==1&&volume_sync_desired()==80);
    init();volume_sync_request(true,40,0);volume_sync_connected(0);volume_sync_poll(0);
    volume_sync_poll(2000);assert(!strcmp(volume_sync_phase(),"unsupported")&&sent==127);
    volume_sync_response(true,127,2001);volume_sync_request(true,40,2002);volume_sync_poll(2002);assert(sends==1);
    active(40);volume_sync_set(60,4);volume_sync_poll(4);
    volume_sync_request(true,60,3005);volume_sync_poll(3005);assert(!strcmp(volume_sync_phase(),"disabling"));
    unsigned count=sends;ack_profile(0,nonce,3006);assert(!strcmp(volume_sync_phase(),"error"));
    volume_sync_response(true,60,3007);volume_sync_set(70,3008);volume_sync_poll(3008);assert(sends==count);
    assert(!volume_sync_request(true,70,3009));
    volume_sync_disconnected(3010);volume_sync_connected(3011);volume_sync_poll(3011);
    ack_profile(0,nonce,3012);volume_sync_poll(3012);assert(sent==60&&sends==count+1);
}
static void disable_and_lease(void){
    active(40);unsigned count=sends;
    volume_sync_request(false,0,4);volume_sync_poll(4);assert(mode==0&&!strcmp(volume_sync_phase(),"disabling"));
    ack_profile(0,nonce,5);volume_sync_poll(5);assert(!strcmp(volume_sync_phase(),"legacy")&&sends==count&&boundaries==2);
    // A radio reconnection alone does not drain the media stream. Never
    // normalize127 after a bypass attempt within this child process.
    volume_sync_disconnected(6);volume_sync_connected(7);volume_sync_poll(1000);assert(sends==count);
    active(40);count=sends;
    for(uint32_t now=500;now<6000;now+=500){volume_sync_poll(now);ack_profile(1,nonce,now);}
    volume_sync_poll(6000);assert(mode==0&&!strcmp(volume_sync_phase(),"disabling"));
    ack_profile(0,nonce,6001);volume_sync_poll(6001);assert(sends==count&&!strcmp(volume_sync_phase(),"error"));
    active(40);count=sends;volume_sync_poll(1600);assert(mode==0&&!strcmp(volume_sync_phase(),"disabling"));
    volume_sync_poll(3600);assert(!strcmp(volume_sync_phase(),"error")&&sends==count);
    volume_sync_request(true,40,3601);volume_sync_poll(3601);assert(sends==count);
}
static void reject_reconnect_and_wrap(void){
    active(40);volume_sync_set(60,4);volume_sync_poll(4);volume_sync_response(false,3,5);volume_sync_poll(5);
    assert(!strcmp(volume_sync_phase(),"disabling")&&mode==0);
    ack_profile(0,nonce,6);unsigned count=sends;volume_sync_poll(7);assert(sends==count);
    uint32_t epoch=volume_sync_epoch();volume_sync_disconnected(8);volume_sync_connected(9);
    assert(volume_sync_epoch()==epoch+1&&!strcmp(last_phase,"probing"));volume_sync_poll(9);
    ack_profile(0,nonce,10);volume_sync_poll(10);assert(sent==60);
    init();volume_sync_request(true,40,UINT32_MAX-1000);volume_sync_connected(UINT32_MAX-1000);
    volume_sync_poll(UINT32_MAX-1000);volume_sync_poll(998);assert(!strcmp(volume_sync_phase(),"probing"));
    volume_sync_poll(999);assert(!strcmp(volume_sync_phase(),"unsupported"));
}
static void remote_wins_and_bounded_busy(void){
    active(50);volume_sync_set(60,4);volume_sync_poll(4);assert(sent==60);
    volume_sync_notification(30,true,5);assert(!strcmp(origin,"remote")&&volume_sync_desired()==30);
    volume_sync_response(true,60,6);assert(!strcmp(origin,"confirmed")&&volume_sync_desired()==30);
    volume_sync_poll(6);assert(sent==30);volume_sync_response(true,30,7);
    unsigned count=sends;assert(volume_sync_renew(8));volume_sync_poll(8);assert(sends==count);
    init();volume_sync_connected(0);result=12;
    for(uint32_t now=250;now<=3250;now+=250)volume_sync_poll(now);
    assert(sends==12&&!strcmp(volume_sync_phase(),"error"));
    active(50);count=sends;ack_profile(0,nonce,4);volume_sync_poll(4);
    assert(!strcmp(volume_sync_phase(),"disabling")&&mode==0);
    ack_profile(0,nonce,5);volume_sync_poll(5);assert(sends==count&&!strcmp(volume_sync_phase(),"error"));
    active(50);volume_sync_set(60,4);volume_sync_poll(4);volume_sync_set(70,5);
    volume_sync_request(false,0,6);volume_sync_poll(6);ack_profile(0,nonce,7);
    count=sends;volume_sync_response(true,60,8);volume_sync_poll(8);assert(sends==count);
}
static void parser(void){
    ntpods_command c;
    assert(ntpods_parse_command("{\"cmd\":\"volume_sync\",\"enabled\":true,\"volume\":127,\"id\":42}",&c)&&c.kind==NTPODS_VOLUME_SYNC&&c.volume==127&&c.id==42);
    assert(ntpods_parse_command("{\"cmd\":\"volume_sync\",\"enabled\":false}",&c));
    assert(ntpods_parse_command("{\"cmd\":\"volume\",\"volume\":0}",&c)&&c.kind==NTPODS_VOLUME&&c.volume==0);
    assert(ntpods_parse_command("{\"cmd\":\"volume_sync\",\"enabled\":true}",&c)&&!c.have_volume);
    init();assert(!volume_sync_renew(0));
    const char *bad[]={"{\"cmd\":\"volume\",\"volume\":128}","{\"cmd\":\"volume\",\"volume\":-1}","{\"cmd\":\"volume\",\"volume\":1.2}","{\"cmd\":\"volume\",\"volume\":01}","{\"cmd\":\"volume\",\"volume\":true}","{\"cmd\":\"volume_sync\",\"enabled\":false,\"volume\":10}"};
    for(unsigned i=0;i<sizeof(bad)/sizeof(bad[0]);i++)assert(!ntpods_parse_command(bad[i],&c));
}
int main(void){
    handshake_and_coalescing();provenance_and_pause();timeouts_and_legacy();disable_and_lease();reject_reconnect_and_wrap();remote_wins_and_bounded_busy();parser();
    puts("Volume sync: handshake, coalescing, provenance, pause, legacy, leases, timeout, rejection, reconnect and parser PASS");return 0;
}
