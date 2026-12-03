// Execute the production PCM path with mocked USB transport; no device access.
#include <assert.h>
#include <stdio.h>
#include "../firmware/audio.c"

static const int16_t test_pcm[]={16000,-16000,32767,-32768};
static uint8_t output[768];
static uint16_t output_length;
static bool bridge_writable=true;
bool tud_cdc_n_connected(uint8_t itf) { return itf==1; }
uint16_t tud_audio_read(void *data,uint16_t len) {
    assert(len==sizeof(test_pcm));memcpy(data,test_pcm,len);return len;
}
uint16_t tud_audio_write(const void *data,uint16_t len) { (void)data;return len; }
bool tud_audio_buffer_and_schedule_control_xfer(uint8_t port,const tusb_control_request_t *req,const void *data,uint16_t len) {
    (void)port;(void)req;(void)data;(void)len;return true;
}
void bridge_state_changed(void) {}
bool bridge_send(uint8_t type,const void *data,uint16_t len) {
    assert(type==FRAME_PLAYBACK && len<=sizeof(output));
    if(!bridge_writable)return false;
    memcpy(output,data,len);output_length=len;return true;
}
static void receive_pcm(void) {
    assert(tud_audio_rx_done_post_read_cb(0,sizeof(test_pcm),0,0,1));
}
static void set_volume(int16_t db) {
    audio_control_request_t req={.bRequest=AUDIO_CS_REQ_CUR,.bControlSelector=AUDIO_FU_CTRL_VOLUME,
        .bEntityID=UAC2_ENTITY_SPK_FEATURE_UNIT,.wLength=2};
    assert(tud_audio_set_req_entity_cb(0,(const tusb_control_request_t *)&req,(uint8_t *)&db));
}
static void assert_output(bool unity,bool silence) {
    assert(output_length==sizeof(test_pcm));
    for(unsigned i=0;i<sizeof(test_pcm)/sizeof(test_pcm[0]);i++) {
        int16_t sample;memcpy(&sample,output+2*i,2);
        int16_t expected=silence?0:unity?test_pcm[i]:(int16_t)(((int32_t)test_pcm[i]*gain_q15)>>15);
        assert(sample==expected);
    }
}
int main(void) {
    assert(!gain_bypass);
    set_volume(-6*256);assert(gain_q15>16000 && gain_q15<17000);
    receive_pcm();audio_send_pending();assert_output(false,false);
    // Ownership changes discard pending old-mode playback but preserve a live
    // microphone ring and its priming state; no microphone restart is needed.
    mic_open=true;mic_primed=true;uint8_t mic_samples[4096]={1};
    audio_receive_mic(mic_samples,sizeof(mic_samples));
    receive_pcm();assert(play_write!=play_read);
    uint32_t saved_mic_read=mic_read,saved_mic_write=mic_write;
    audio_set_gain_bypass(true);
    assert(play_write==play_read && mic_read==saved_mic_read && mic_write==saved_mic_write && mic_primed);
    receive_pcm();uint32_t queued=play_write-play_read;
    audio_set_gain_bypass(true);assert(play_write-play_read==queued); // Heartbeat is not a transition.
    audio_send_pending();assert_output(true,false);
    // Windows mute remains a hard zero even when remote gain owns the level.
    audio_control_request_t mute_req={.bRequest=AUDIO_CS_REQ_CUR,.bControlSelector=AUDIO_FU_CTRL_MUTE,
        .bEntityID=UAC2_ENTITY_SPK_FEATURE_UNIT,.wLength=1};
    uint8_t mute_value=1;
    assert(tud_audio_set_req_entity_cb(0,(const tusb_control_request_t *)&mute_req,&mute_value));
    receive_pcm();audio_send_pending();assert_output(true,true);
    mute_value=0;
    assert(tud_audio_set_req_entity_cb(0,(const tusb_control_request_t *)&mute_req,&mute_value));
    // USB volume still updates its cache during bypass, so lease expiry uses
    // the current Windows level rather than an obsolete pre-bypass value.
    set_volume(-20*256);receive_pcm();audio_send_pending();assert_output(true,false);
    receive_pcm();audio_set_gain_bypass(false);assert(play_write==play_read);
    receive_pcm();bridge_writable=false;audio_send_pending();assert(play_write!=play_read);
    bridge_writable=true;audio_send_pending();assert_output(false,false);assert(play_write==play_read);
    assert(mic_read==saved_mic_read && mic_write==saved_mic_write && mic_primed);
    speaker_open=true;mic_open=true;
    audio_reset();assert(speaker_open&&mic_open); // an ordinary CDC boundary
    audio_reset_configuration();
    uint8_t state[4];audio_state(state);
    assert(!state[0]&&!state[1]&&!mic_primed&&mic_read==mic_write&&play_read==play_write);
    puts("Firmware PCM gain tests passed: legacy scaling, leased bypass, hard mute, boundary discard, live volume cache and microphone preservation.");
    return 0;
}
