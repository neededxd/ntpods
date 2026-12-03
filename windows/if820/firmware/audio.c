// SPDX-License-Identifier: MIT
#include <string.h>
#include <math.h>
#include "tusb.h"
#include "pico/stdlib.h"
#include "bridge.h"
#include "usb_descriptors.h"

// All callbacks and the bridge run on core 0 in tud_task(), never in an IRQ.
#define PCM_RING_SIZE 16384u
static uint8_t playback[PCM_RING_SIZE], microphone[PCM_RING_SIZE];
static uint32_t play_read, play_write, mic_read, mic_write;
static uint32_t underruns, play_drops, mic_drops;
static bool speaker_open, mic_open, mic_primed;
static int16_t volume_db;
static uint8_t muted;
static int32_t gain_q15 = 32768;
static bool gain_bypass;

static void ring_write(uint8_t *ring, uint32_t *read, uint32_t *write,
                       const uint8_t *data, uint32_t len, uint32_t *drops) {
    if (len > PCM_RING_SIZE) { data += len-PCM_RING_SIZE; len=PCM_RING_SIZE; }
    uint32_t excess = *write - *read + len;
    if (excess > PCM_RING_SIZE) { *read += excess-PCM_RING_SIZE; (*drops)++; }
    for (uint32_t i=0;i<len;i++) ring[((*write)++) & (PCM_RING_SIZE-1)] = data[i];
}
static void ring_read(const uint8_t *ring, uint32_t *read, uint8_t *data, uint32_t len) {
    for (uint32_t i=0;i<len;i++) data[i] = ring[((*read)++) & (PCM_RING_SIZE-1)];
}
void audio_reset(void) {
    play_read=play_write=mic_read=mic_write=0;
    mic_primed=false;
}
void audio_reset_configuration(void) {
    // USB reset/SET_CONFIGURATION returns streaming interfaces to alternate 0.
    // A CDC close alone must retain the Windows audio interfaces' open flags.
    audio_reset();speaker_open=false;mic_open=false;
}
void audio_set_gain_bypass(bool enabled) {
    if (gain_bypass==enabled) return;
    gain_bypass=enabled;
    // Do not mix already-scaled PCM with the new gain mode. Microphone state
    // is independent and must survive an ordinary volume ownership change.
    play_read=play_write=0;
}
void audio_state(uint8_t state[4]) {
    state[0]=speaker_open; state[1]=mic_open; state[2]=1; state[3]=0;
}
void audio_stats(uint32_t *under, uint32_t *pd, uint32_t *md) {
    *under=underruns; *pd=play_drops; *md=mic_drops;
}
void audio_receive_mic(const uint8_t *data, uint16_t len) {
    if (mic_open && !(len&1)) ring_write(microphone,&mic_read,&mic_write,data,len,&mic_drops);
}
void audio_send_pending(void) {
    uint32_t n=play_write-play_read;
    if (n == 0) return;
    if (n > 768) n=768;
    uint8_t block[768];
    uint32_t next=play_read;
    ring_read(playback,&next,block,n);
    if (bridge_send(FRAME_PLAYBACK,block,(uint16_t)n)) play_read=next;
}
bool tud_audio_rx_done_post_read_cb(uint8_t rhport, uint16_t n, uint8_t func_id,
                                  uint8_t ep_out, uint8_t alt) {
    (void)rhport; (void)func_id; (void)ep_out; (void)alt;
    int16_t samples[128];
    while (n) {
        uint16_t want=n>sizeof(samples)?sizeof(samples):n;
        uint16_t got=tud_audio_read(samples,want);
        if (!got) break;
        n-=got;
        // Legacy hosts retain USB hardware gain. A leased opt-in lets a host
        // manage the remote gain instead; USB mute remains unconditional.
        for (uint16_t i=0;i<got/2;i++) samples[i] = muted ? 0 : gain_bypass ? samples[i] : (int16_t)(((int32_t)samples[i]*gain_q15)>>15);
        if (tud_cdc_n_connected(1) && (got%4)==0)
            ring_write(playback,&play_read,&play_write,(const uint8_t *)samples,got,&play_drops);
    }
    return true;
}
bool tud_audio_tx_done_pre_load_cb(uint8_t rhport, uint8_t itf, uint8_t ep, uint8_t alt) {
    (void)rhport; (void)itf; (void)ep; (void)alt;
    uint8_t samples[128]={0};
    // AirPods batch four 7.5 ms access units per radio packet. Hold slightly
    // more than one batch to absorb radio/USB scheduling jitter.
    if (!mic_primed && mic_write-mic_read >= 4096) mic_primed=true;
    if (mic_primed) {
        uint32_t available=mic_write-mic_read;
        uint32_t n=available>sizeof(samples)?sizeof(samples):available;
        ring_read(microphone,&mic_read,samples,n);
        if (n < sizeof(samples)) { underruns++; mic_primed=false; }
    }
    tud_audio_write(samples,sizeof(samples));
    return true;
}
static bool set_interface(const tusb_control_request_t *request) {
    uint8_t itf=(uint8_t)tu_le16toh(request->wIndex);
    uint16_t alt=tu_le16toh(request->wValue);
    if (alt>1) return false;
    if (itf==ITF_NUM_AUDIO_STREAMING_SPK) { speaker_open=alt!=0; play_read=play_write=0; }
    else if (itf==ITF_NUM_AUDIO_STREAMING_MIC) { mic_open=alt!=0; mic_read=mic_write=0; mic_primed=false; }
    else return true;
    bridge_state_changed();
    return true;
}
bool tud_audio_set_itf_cb(uint8_t rhport,const tusb_control_request_t *request) {
    (void)rhport; return set_interface(request);
}
bool tud_audio_set_itf_close_EP_cb(uint8_t rhport,const tusb_control_request_t *request) {
    (void)rhport; return set_interface(request);
}
bool tud_audio_get_req_entity_cb(uint8_t rhport,const tusb_control_request_t *req) {
    const audio_control_request_t *r=(const audio_control_request_t *)req;
    if (r->bEntityID==UAC2_ENTITY_CLOCK || r->bEntityID==UAC2_ENTITY_MIC_CLOCK) {
        uint32_t rate=r->bEntityID==UAC2_ENTITY_CLOCK ? 48000 : 64000;
        if (r->bControlSelector==AUDIO_CS_CTRL_SAM_FREQ) {
            if (r->bRequest==AUDIO_CS_REQ_CUR) {
                audio_control_cur_4_t value={.bCur=(int32_t)tu_htole32(rate)};
                return tud_audio_buffer_and_schedule_control_xfer(rhport,req,&value,sizeof(value));
            }
            if (r->bRequest==AUDIO_CS_REQ_RANGE) {
                audio_control_range_4_n_t(1) value={.wNumSubRanges=tu_htole16(1),
                    .subrange={{.bMin=(int32_t)tu_htole32(rate),.bMax=(int32_t)tu_htole32(rate),.bRes=0}}};
                return tud_audio_buffer_and_schedule_control_xfer(rhport,req,&value,sizeof(value));
            }
        }
        if (r->bControlSelector==AUDIO_CS_CTRL_CLK_VALID && r->bRequest==AUDIO_CS_REQ_CUR) {
            audio_control_cur_1_t value={.bCur=1};
            return tud_audio_buffer_and_schedule_control_xfer(rhport,req,&value,sizeof(value));
        }
    }
    if (r->bEntityID==UAC2_ENTITY_SPK_FEATURE_UNIT && r->bChannelNumber==0) {
        if (r->bControlSelector==AUDIO_FU_CTRL_MUTE && r->bRequest==AUDIO_CS_REQ_CUR) {
            audio_control_cur_1_t value={.bCur=muted};
            return tud_audio_buffer_and_schedule_control_xfer(rhport,req,&value,sizeof(value));
        }
        if (r->bControlSelector==AUDIO_FU_CTRL_VOLUME) {
            if (r->bRequest==AUDIO_CS_REQ_CUR) {
                audio_control_cur_2_t value={.bCur=(int16_t)tu_htole16((uint16_t)volume_db)};
                return tud_audio_buffer_and_schedule_control_xfer(rhport,req,&value,sizeof(value));
            }
            if (r->bRequest==AUDIO_CS_REQ_RANGE) {
                audio_control_range_2_n_t(1) value={.wNumSubRanges=tu_htole16(1),
                    .subrange={{.bMin=(int16_t)tu_htole16((uint16_t)-12800),.bMax=0,.bRes=tu_htole16(256)}}};
                return tud_audio_buffer_and_schedule_control_xfer(rhport,req,&value,sizeof(value));
            }
        }
    }
    return false;
}
bool tud_audio_set_req_entity_cb(uint8_t rhport,const tusb_control_request_t *req,uint8_t *data) {
    (void)rhport;
    const audio_control_request_t *r=(const audio_control_request_t *)req;
    if (r->bRequest!=AUDIO_CS_REQ_CUR) return false;
    uint16_t len=tu_le16toh(req->wLength);
    if (r->bEntityID==UAC2_ENTITY_CLOCK || r->bEntityID==UAC2_ENTITY_MIC_CLOCK) {
        if (r->bControlSelector!=AUDIO_CS_CTRL_SAM_FREQ || len!=4) return false;
        uint32_t value; memcpy(&value,data,4);
        return tu_le32toh(value)==(r->bEntityID==UAC2_ENTITY_CLOCK?48000u:64000u);
    }
    if (r->bEntityID!=UAC2_ENTITY_SPK_FEATURE_UNIT || r->bChannelNumber!=0) return false;
    if (r->bControlSelector==AUDIO_FU_CTRL_MUTE && len==1 && data[0]<=1) { muted=data[0]; return true; }
    if (r->bControlSelector==AUDIO_FU_CTRL_VOLUME && len==2) {
        uint16_t raw; memcpy(&raw,data,2); int16_t value=(int16_t)tu_le16toh(raw);
        if (value>0 || value < -12800) return false;
        volume_db=value;
        gain_q15=(int32_t)(32768.0f*powf(10.0f,(float)value/(256.0f*20.0f)));
        return true;
    }
    return false;
}
