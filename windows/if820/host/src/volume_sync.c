// SPDX-License-Identifier: GPL-3.0-only
#include "volume_sync.h"
#include <string.h>
#include <stdio.h>

enum phase { LEGACY, PROBING, SETTING, ENABLING, ACTIVE, DISABLING, UNSUPPORTED, ERROR };
static const char *const phases[]={"legacy","probing","setting","enabling","active","disabling","unsupported","error"};
enum { HEARTBEAT_MS=500, PROFILE_TIMEOUT_MS=2000, ACK_TIMEOUT_MS=1500,
       OWNER_LEASE_MS=6000, RESPONSE_TIMEOUT_MS=3000, RETRY_MS=250, MAX_ATTEMPTS=12 };
static struct {
    volume_sync_ops ops;
    enum phase phase, after_disable;
    bool requested, connected, paused, awaiting, poisoned, pending;
    bool profile_waiting, profile_running, bypass_possible, bypass_active;
    bool setting_confirmed, ever_bypass;
    uint8_t desired, target, profile_mode;
    int confirmed;
    unsigned attempts;
    uint32_t epoch, sequence, nonce, owner_time, send_time, retry_time;
    uint32_t profile_start, profile_send, profile_ack;
} v;
static bool elapsed(uint32_t now,uint32_t then,uint32_t ms){return (uint32_t)(now-then)>=ms;}
static void event(const char *origin,uint8_t value);
static void snapshot(void){event("snapshot",(uint8_t)(v.confirmed<0?v.desired:v.confirmed));}
static void phase(enum phase value){if(v.phase==value)return;v.phase=value;snapshot();if(v.ops.phase_changed)v.ops.phase_changed();}
static void event(const char *origin,uint8_t value){
    ++v.sequence;
    if(v.ops.event)v.ops.event(origin,value,v.epoch,v.sequence,phases[v.phase],v.paused);
}
static void boundary(bool active){
    if(v.bypass_active==active)return;
    v.bypass_active=active;
    if(v.ops.pcm_boundary)v.ops.pcm_boundary();
}
static void profile(uint8_t mode,uint32_t now){
    ++v.nonce;if(!v.nonce)++v.nonce;
    v.profile_mode=mode;v.profile_waiting=true;v.profile_running=true;
    v.profile_start=now;v.profile_send=now-HEARTBEAT_MS;
    if(mode){v.bypass_possible=true;v.ever_bypass=true;}
}
static void queue(uint32_t now){v.pending=true;v.attempts=0;v.retry_time=now;}
static void stop(enum phase next,uint32_t now){
    v.pending=false;v.setting_confirmed=false;v.after_disable=next;
    // Even if the ACK was lost, a queued mode1 command may have reached the
    // dongle. Revoke bypass, then retain remote attenuation: audio already
    // queued in the radio/AirPods can still contain unattenuated PCM.
    if(v.bypass_possible||v.bypass_active){phase(DISABLING);profile(0,now);}
    else {v.profile_running=v.profile_waiting=false;phase(next);}
}
static void fail(const char *reason,uint32_t now){
    printf("[VOLUME] %s\n",reason);stop(ERROR,now);
}
static void begin(uint32_t now){
    v.pending=false;v.setting_confirmed=false;phase(PROBING);profile(0,now);
}
void volume_sync_init(const volume_sync_ops *ops){
    memset(&v,0,sizeof(v));v.ops=*ops;v.desired=127;v.confirmed=-1;
}
bool volume_sync_request(bool enabled,uint8_t volume,uint32_t now){
    if(volume>127)return false;
    if(!enabled){v.requested=false;stop(LEGACY,now);return true;}
    if(v.poisoned)return false;
    bool first=!v.requested;v.requested=true;v.owner_time=now;
    if(v.desired!=volume){v.desired=volume;if(!v.paused&&v.phase!=ERROR&&v.phase!=UNSUPPORTED&&v.phase!=DISABLING){v.setting_confirmed=false;queue(now);}}
    if(first)begin(now);
    return true;
}
bool volume_sync_renew(uint32_t now){
    if(!v.requested)return false;
    v.owner_time=now;return true;
}
bool volume_sync_playback_allowed(void){return v.phase!=ENABLING;}
bool volume_sync_set(uint8_t volume,uint32_t now){
    if(volume>127||!v.requested||v.phase==ERROR||v.phase==UNSUPPORTED||v.phase==DISABLING)return false;
    if(v.desired!=volume){v.desired=volume;if(!v.paused){v.setting_confirmed=false;queue(now);}}
    return true;
}
void volume_sync_local_set(uint8_t volume,uint32_t now){
    if(volume>127)return;
    v.desired=volume;if(!v.paused)queue(now);
}
void volume_sync_connected(uint32_t now){
    v.connected=true;v.confirmed=-1;v.awaiting=v.poisoned=false;v.paused=false;
    ++v.epoch;
    if(v.requested)begin(now);
    else if(v.bypass_possible){v.after_disable=LEGACY;phase(DISABLING);profile(0,now);}
    else {phase(LEGACY);if(!v.ever_bypass){v.desired=127;queue(now);v.retry_time=now+RETRY_MS;}}
    snapshot();
}
void volume_sync_disconnected(uint32_t now){
    v.connected=false;v.confirmed=-1;v.awaiting=v.pending=false;v.setting_confirmed=false;
    if(v.requested)begin(now);
    else if(v.bypass_possible){v.after_disable=LEGACY;phase(DISABLING);profile(0,now);}
    snapshot();
}
void volume_sync_pause(bool paused,uint32_t now){
    v.paused=paused;v.setting_confirmed=false;queue(now);
}
void volume_sync_notification(uint8_t volume,bool changed,uint32_t now){
    (void)now;
    if(!v.connected||volume>127)return;
    v.confirmed=volume;
    // AVRCP 1.6.3 section 6.13.3 excludes SetAbsoluteVolume from CHANGED
    // notifications. INTERIM is a snapshot; CHANGED is peer-local intent.
    // Artificial pause is tracked separately so its zero cannot move the UI.
    if(changed&&!v.paused&&(v.phase==ACTIVE||v.phase==LEGACY)){
        v.desired=volume;
        if(!v.awaiting)v.pending=false;
        event("remote",volume);
    }else event("snapshot",volume);
}
void volume_sync_response(bool accepted,uint8_t volume,uint32_t now){
    if(!v.connected||!v.awaiting||v.poisoned)return;
    v.awaiting=false;
    if(!accepted||volume>127||volume!=v.target){fail("remote volume rejected or mismatched",now);return;}
    v.confirmed=volume;
    event("confirmed",volume);
    // Revocation cancels coalesced writes. A response to a SET already sent
    // before revocation is telemetry, not permission to send the next target.
    if(v.phase==DISABLING||v.phase==ERROR||v.phase==PROBING||(!v.requested&&v.ever_bypass))return;
    uint8_t desired=v.paused?0:(v.phase==UNSUPPORTED?127:v.desired);
    if(volume!=desired){queue(now);return;}
    v.pending=false;v.setting_confirmed=true;
    if(v.phase==SETTING){phase(ENABLING);profile(1,now);}
    else if(v.phase==ENABLING&&!v.profile_waiting&&v.bypass_active)phase(ACTIVE);
}
void volume_sync_profile_status(const uint8_t *data,size_t size,uint32_t now){
    if(size!=8||data[0]!=1||data[1]>1||data[2]!=1||data[3])return;
    uint32_t nonce=(uint32_t)data[4]|(uint32_t)data[5]<<8|(uint32_t)data[6]<<16|(uint32_t)data[7]<<24;
    if(!v.profile_running||nonce!=v.nonce)return;
    if(data[1]!=v.profile_mode){
        if(!data[1]&&v.profile_mode){boundary(false);fail("dongle volume lease ended",now);}
        return;
    }
    v.profile_ack=now;v.profile_waiting=false;boundary(data[1]!=0);
    if(!data[1]){
        v.bypass_possible=false;v.profile_running=false;
        if(v.phase==PROBING){phase(SETTING);v.setting_confirmed=false;queue(now);}
        else if(v.phase==DISABLING){phase(v.after_disable);v.pending=false;}
    }else if(v.phase==ENABLING&&v.setting_confirmed&&!v.awaiting&&!v.pending){phase(ACTIVE);}
}
void volume_sync_poll(uint32_t now){
    if(v.requested&&elapsed(now,v.owner_time,OWNER_LEASE_MS)){
        v.requested=false;printf("[VOLUME] owner lease ended\n");stop(ERROR,now);
    }
    if(v.awaiting&&elapsed(now,v.send_time,RESPONSE_TIMEOUT_MS)){
        // No transaction label is exposed by BTstack. A late response cannot
        // safely be assigned to another command; reconnect is required.
        v.awaiting=false;v.poisoned=true;fail("remote volume response timed out; reconnect required",now);
    }
    if(v.phase==ACTIVE&&elapsed(now,v.profile_ack,ACK_TIMEOUT_MS))fail("dongle volume heartbeat timed out",now);
    if(v.profile_running&&v.profile_waiting&&elapsed(now,v.profile_start,PROFILE_TIMEOUT_MS)){
        v.profile_running=v.profile_waiting=false;
        if(v.phase==PROBING&&!v.bypass_possible){phase(UNSUPPORTED);if(v.connected&&!v.poisoned&&!v.ever_bypass)queue(now);}
        else {phase(ERROR);printf("[VOLUME] dongle profile transition timed out; retaining remote attenuation\n");}
    }
    if(v.profile_running&&elapsed(now,v.profile_send,HEARTBEAT_MS)){
        v.profile_send=now;
        if(v.ops.set_profile)v.ops.set_profile(v.profile_mode,v.nonce);
    }
    bool allowed=v.phase==LEGACY||v.phase==UNSUPPORTED||v.phase==SETTING||v.phase==ENABLING||v.phase==ACTIVE;
    if(!allowed||!v.connected||!v.pending||v.awaiting||v.poisoned||(int32_t)(now-v.retry_time)<0)return;
    if(++v.attempts>MAX_ATTEMPTS){fail("remote volume controller remained busy",now);return;}
    uint8_t target=v.paused?0:(v.phase==UNSUPPORTED?127:v.desired);
    uint8_t result=v.ops.set_remote?v.ops.set_remote(target):1;
    if(!result){
        v.target=target;v.send_time=now;v.awaiting=true;v.pending=false;
    }else if(result==12){v.retry_time=now+RETRY_MS;}
    else fail("remote volume command could not be queued",now);
}
const char *volume_sync_phase(void){return phases[v.phase];}
uint32_t volume_sync_epoch(void){return v.epoch;}
uint32_t volume_sync_sequence(void){return v.sequence;}
int volume_sync_confirmed(void){return v.confirmed;}
uint8_t volume_sync_desired(void){return v.desired;}
bool volume_sync_muted(void){return v.paused;}
