// SPDX-License-Identifier: GPL-3.0-only
#include <Windows.h>
#include <mmsystem.h>
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <assert.h>
#include <aacenc_lib.h>
#include <aacdecoder_lib.h>
#include "btstack.h"
#include "hci_transport_h4.h"
#include "btstack_uart_block.h"
#include "btstack_run_loop_windows.h"
#include "btstack_tlv_windows.h"
#include "classic/btstack_link_key_db_tlv.h"
#include "audio_bridge.h"
#include "playback_probe.h"
#include "compat.h"
#include "if820_chipset.h"
#include "ntpods_protocol.h"
#include "volume_sync.h"
#include "heart_rate.h"
#include "host_shutdown.h"
#include "external_control.h"
#include "att_bridge.h"
#include "btstack/btstack_hci.h"
#include "btstack/btstack_avdtp_source.h"
#include "btstack/btstack_aacp.h"
#include "btstack/aacp_mic_dec.h"
#include "microphone_gain.h"
#include "serial_config.h"

int aaceld_packetizer_self_test(void);

static btstack_timer_source_t main_timer;
static btstack_packet_callback_registration_t hci_events;
static btstack_tlv_windows_t tlv;
static char tlv_path[MAX_PATH],hci_device[64];
static bool hci_ready,playback_active,mic_active,shutdown_requested;
static bool bridge_seen;
static unsigned status_ticks;
static HANDLE input_thread;
static CRITICAL_SECTION input_lock;
static char commands[32][NTPODS_COMMAND_MAX];
static bool mic_automatic=true, mic_manual;
static bool ack_has_id;
static uint32_t ack_id;
static const char *ack_channel="";
static unsigned command_head,command_count;
static volatile LONG input_quit;
static DWORD startup_time;
static bool controller_started;
static host_shutdown_t shutdown_state;
extern bool host_hci_transport_failed(void);
#define SETUP_LOG(...) do { printf(__VA_ARGS__); external_control_diagnostic(__VA_ARGS__); } while(0)
// Diagnose controller/link setup without dumping audio, link keys or payloads.
static void diagnostic_packet(uint8_t type,uint8_t incoming,uint8_t *packet,uint16_t len){
 if(type==HCI_COMMAND_DATA_PACKET && len>=3) SETUP_LOG("HCI command 0x%04x\n",little_endian_read_16(packet,0));
 if(type==HCI_EVENT_PACKET && incoming && len>=2){
  if(packet[0]==HCI_EVENT_COMMAND_STATUS && len>=6) SETUP_LOG("HCI command status 0x%04x = 0x%02x\n",little_endian_read_16(packet,4),packet[2]);
  else if(packet[0]==HCI_EVENT_CONNECTION_COMPLETE && len>=5) SETUP_LOG("HCI connection status=0x%02x handle=0x%04x\n",packet[2],little_endian_read_16(packet,3));
  else if(packet[0]==HCI_EVENT_AUTHENTICATION_COMPLETE && len>=5) SETUP_LOG("HCI authentication status=0x%02x\n",packet[2]);
  else if(packet[0]==HCI_EVENT_USER_CONFIRMATION_REQUEST) SETUP_LOG("HCI pairing confirmation requested\n");
  else if(packet[0]==HCI_EVENT_SIMPLE_PAIRING_COMPLETE && len>=3) SETUP_LOG("HCI pairing result=0x%02x\n",packet[2]);
  else if(packet[0]==HCI_EVENT_DISCONNECTION_COMPLETE && len>=6) SETUP_LOG("HCI disconnection reason=0x%02x\n",packet[5]);
 }
}
static void diagnostic_message(int level,const char *format,va_list arguments){
 if(level!=HCI_DUMP_LOG_LEVEL_ERROR)return;
 fputs("BTstack: ",stdout);vprintf(format,arguments);putchar('\n');
}
static const hci_dump_t diagnostic_dump={NULL,diagnostic_packet,diagnostic_message};

static bool valid_port(const char *port){if(!port||strlen(port)<4||strlen(port)>10)return false;if(toupper(port[0])!='C'||toupper(port[1])!='O'||toupper(port[2])!='M')return false;for(const char *p=port+3;*p;p++)if(!isdigit((unsigned char)*p))return false;return atoi(port+3)>0;}
static void status(void){
 ntpods_telemetry s;aacp_get_telemetry(&s);
 heart_rate_status hr=heart_rate_get_status(btstack_run_loop_get_time_ms());
 microphone_effects_settings effects=aacp_mic_effects();
 bd_addr_t local;gap_local_bd_addr(local);char local_text[18];snprintf(local_text,sizeof(local_text),"%s",bd_addr_to_str(local));
 external_control_printf("@NTPODS {\"event\":\"status\",\"protocol\":1,\"firmware\":\"ntpods-if820-0.1.0\",\"connected\":%s,\"aacp\":%s,\"mic\":%s,\"anc\":%d,\"left\":%d,\"right\":%d,\"case\":%d,\"hci_ready\":%s,\"playback\":%s,\"bt_streaming\":%s,\"bt_volume\":%d,\"volume_sync\":\"%s\",\"volume_epoch\":%u,\"volume_seq\":%u,\"audio_bridge\":%s,\"heart_rate_enabled\":%s,\"heart_rate\":%d,\"heart_rate_confidence\":%d,\"heart_rate_age_ms\":%d,\"heart_rate_state\":\"%s\",\"external_controls\":%s,\"mic_auto\":%s,\"mic_manual\":%s,\"peer_address\":\"%s\",\"local_address\":\"%s\",\"device_name\":\"AirPods\",\"att_ready\":%s,\"att_registered\":%s,\"att_incoming\":%u,\"att_error\":%u,\"control_drops\":%u,\"auth_error\":%u,\"retry_blocked\":%s,\"pairing\":%s,\"pairing_timed_out\":%s,\"diagnostic_drops\":%u,\"mic_gain_db\":%u,\"mic_effects\":{\"low_cut_hz\":%u,\"compressor\":%s,\"threshold_db\":%d,\"ratio\":%u,\"isolation\":%s}}\n",
 get_a2dp_connected_flag()?"true":"false",aacp_session_ready()?"true":"false",aacp_mic_active()?"true":"false",s.anc,s.left,s.right,s.case_level,hci_ready?"true":"false",playback_active?"true":"false",check_is_streaming()?"true":"false",get_bt_confirmed_volume(),volume_sync_phase(),volume_sync_epoch(),volume_sync_sequence(),audio_bridge_alive()&&bridge_seen?"true":"false",
 hr.enabled?"true":"false",hr.bpm,hr.confidence,hr.age_ms,hr.state,
 external_control_enabled()?"true":"false",mic_automatic?"true":"false",mic_manual?"true":"false",bd_addr_to_str(*get_device_addr()),local_text,
 att_bridge_ready()?"true":"false",att_bridge_registered()?"true":"false",att_bridge_incoming(),att_bridge_error(),external_control_drops(),
 host_peer_auth_error(),host_peer_retry_blocked()?"true":"false",host_peer_pairing()?"true":"false",host_peer_pairing_timed_out()?"true":"false",external_control_diagnostic_drops(),aacp_mic_gain_db(),
 effects.low_cut_hz,effects.compressor?"true":"false",effects.threshold_db,effects.ratio,effects.isolation?"true":"false");
}
static bool set_volume_profile(uint8_t mode,uint32_t nonce){
 if(shutdown_requested)return false;
 uint8_t data[8]={1,mode,0,0};little_endian_store_32(data,4,nonce);return audio_bridge_send(7,data,sizeof(data));
}
static void volume_event(const char *origin,uint8_t volume,uint32_t epoch,uint32_t sequence,const char *phase,bool muted){
 external_control_printf("@NTPODS {\"event\":\"volume\",\"origin\":\"%s\",\"volume\":%u,\"epoch\":%u,\"seq\":%u,\"sync\":\"%s\",\"muted\":%s}\n",origin,volume,epoch,sequence,phase,muted?"true":"false");
 status();
}
static void volume_boundary(void){audio_bridge_discard_playback();audio_playback_gain_boundary();}
static void ack(const char *command,bool ok,const char *error){char id[32]="";if(ack_has_id)snprintf(id,sizeof(id),",\"id\":%u",ack_id);external_control_printf("@NTPODS {\"event\":\"ack\",\"cmd\":\"%s\",\"ok\":%s,\"error\":\"%s\",\"channel\":\"%s\"%s}\n",command,ok?"true":"false",error?error:"",ack_channel,id);}
static void update_microphone(bool explicit_disable){
 bool want=mic_manual||(mic_automatic&&mic_active);
 aacp_mic_update(want,playback_active,explicit_disable&&!want);
}
static void handle_command(const char *line){
 ack_has_id=false;ack_channel="";
 if(!strcmp(line,"{\"cmd\":\"quit\"}")){shutdown_requested=true;return;}
 ntpods_command command;if(!ntpods_parse_command(line,&command)){ack("invalid",false,"Invalid command");return;}
 ack_has_id=command.have_id;ack_id=command.id;
 switch(command.kind){
 case NTPODS_STATUS:status();break;
 case NTPODS_VOLUME_SYNC:{bool ok=(command.enabled&&!command.have_volume?volume_sync_renew(btstack_run_loop_get_time_ms()):volume_sync_request(command.enabled,command.volume,btstack_run_loop_get_time_ms()));ack("volume_sync",ok,ok?"":"Volume owner unavailable or Bluetooth reconnect required");break;}
 case NTPODS_VOLUME:{bool ok=volume_sync_set(command.volume,btstack_run_loop_get_time_ms());ack("volume",ok,ok?"":"Volume synchronization is unavailable");break;}
 case NTPODS_ANC: {bool ok=aacp_set_anc(command.mode);ack("anc",ok,ok?"":"AirPods control channel not ready");break;}
 case NTPODS_HEART_RATE:if(external_control_enabled()){ack("heart_rate",false,"Heart rate is owned by the NTPods app");break;}heart_rate_set_enabled(command.enabled);ack("heart_rate",true,"");status();break;
 case NTPODS_RAW_SEND:{ack_channel=command.att?"att":"aacp";bool ok=external_control_enabled()&&(command.att?att_bridge_send(command.data,command.size):aacp_send_control(command.data,command.size));ack("raw_send",ok,ok?"":"Control channel unavailable, packet exceeds MTU, or queue full");break;}
 case NTPODS_MIC_MODE:{
  // Repeated automatic-mode synchronization is not an explicit disable.
  // Another live automatic/manual demand still takes precedence in update.
  bool disabled=(mic_automatic&&!command.automatic)||(mic_manual&&!command.manual)
      ||(!command.automatic&&!command.manual);
  mic_automatic=command.automatic;
  mic_manual=command.manual;
  update_microphone(disabled);
  ack("mic_mode",true,"");status();break;
 }
 case NTPODS_MIC_GAIN:{bool ok=aacp_mic_set_gain_db(command.mic_gain_db);ack("mic_gain",ok,ok?"":"Microphone gain must be between 0 and 24 dB");status();break;}
 case NTPODS_MIC_EFFECTS:{bool ok=aacp_mic_set_effects(&command.mic_effects);ack("mic_effects",ok,ok?"":"Microphone processing is unavailable or settings are invalid");status();break;}
 case NTPODS_DISCONNECT:if(hci_ready){a2dp_source_disconnect_peer();external_control_diagnostic("Connection stopped by user");ack("disconnect",true,"");status();}else ack("disconnect",false,"Bluetooth controller not ready");break;
 case NTPODS_PAIR:if(hci_ready){avdtp_disconnect_and_scan();ack("pair",true,"");status();}else ack("pair",false,"Bluetooth controller not ready");break;
 case NTPODS_REPAIR_PAIRING:if(hci_ready){a2dp_source_repair_pairing();ack("repair_pairing",true,"");status();}else ack("repair_pairing",false,"Bluetooth controller not ready");break;
 case NTPODS_RECONNECT:if(hci_ready){a2dp_source_reconnect();external_control_diagnostic("Reconnect requested by user");ack("reconnect",true,"");status();}else ack("reconnect",false,"Bluetooth controller not ready");break;
 default:break;
 }
}
static DWORD WINAPI read_commands(void *arg){(void)arg;char line[NTPODS_COMMAND_MAX];unsigned used=0;bool overflow=false;int ch;while(!InterlockedCompareExchange(&input_quit,0,0)&&(ch=getchar())!=EOF){if(ch=='\r')continue;if(ch=='\n'){if(!overflow&&used){line[used]=0;EnterCriticalSection(&input_lock);if(command_count<32){strcpy(commands[(command_head+command_count)%32],line);command_count++;}else InterlockedExchange(&input_quit,1);LeaveCriticalSection(&input_lock);}else if(overflow)InterlockedExchange(&input_quit,1);used=0;overflow=false;continue;}if(used<sizeof(line)-1)line[used++]=(char)ch;else overflow=true;}InterlockedExchange(&input_quit,1);return 0;}
static void shutdown_stop_work(void){
 external_control_diagnostic("Bluetooth shutdown requested; waiting for controller OFF");
 InterlockedExchange(&input_quit,1);if(input_thread)CancelSynchronousIo(input_thread);
 playback_active=false;mic_active=false;aacp_mic_update(false,false,true);set_usb_streaming(false);
 // Cancels peer retry/inquiry, AACP/ATT activity and the media timer before
 // requesting OFF. Do this once; repeated power-off calls cancel BTstack's
 // internal HALTING watchdog instead of giving it time to finish.
 a2dp_source_disconnect_peer();
 audio_bridge_discard_playback();
}
static void shutdown_power_off(void){hci_power_control(HCI_POWER_OFF);}
static void shutdown_finish(bool timed_out){
 external_control_diagnostic(timed_out?"Bluetooth shutdown deadline reached; closing transport":"Bluetooth shutdown complete (controller OFF)");
 btstack_run_loop_trigger_exit();
 // The Windows loop may still enter its handle wait after processing a timer.
 // Wake it even if OFF/timeout removed the last pending timer or serial source.
 btstack_run_loop_poll_data_sources_from_irq();
}
static const host_shutdown_ops_t shutdown_ops={shutdown_stop_work,shutdown_power_off,shutdown_finish};
static void service_shutdown(btstack_timer_source_t *timer){
 host_shutdown_begin(&shutdown_state,btstack_run_loop_get_time_ms(),&shutdown_ops);
 host_shutdown_poll(&shutdown_state,btstack_run_loop_get_time_ms(),hci_get_state()==HCI_STATE_OFF,&shutdown_ops);
 if(!shutdown_state.finished){btstack_run_loop_set_timer(timer,4);btstack_run_loop_add_timer(timer);}
}
static void hci_handler(uint8_t packet_type,uint16_t channel,uint8_t *packet,uint16_t size){(void)channel;(void)size;if(packet_type!=HCI_EVENT_PACKET)return;if(hci_event_packet_get_type(packet)==BTSTACK_EVENT_STATE){uint8_t state=btstack_event_state_get_state(packet);hci_ready=state==HCI_STATE_WORKING;if(hci_ready)controller_started=true;host_shutdown_poll(&shutdown_state,btstack_run_loop_get_time_ms(),state==HCI_STATE_OFF,&shutdown_ops);status();}}
static BOOL WINAPI control_handler(DWORD type){if(type==CTRL_C_EVENT||type==CTRL_CLOSE_EVENT||type==CTRL_BREAK_EVENT){InterlockedExchange(&input_quit,1);return TRUE;}return FALSE;}
static void poll_main(btstack_timer_source_t *timer){
 if(!shutdown_requested&&(host_hci_transport_failed()||(!controller_started && GetTickCount()-startup_time>20000))){
  external_control_printf("@NTPODS {\"event\":\"error\",\"error\":\"Bluetooth controller unavailable. Check the HCI port and dongle firmware.\"}\n");shutdown_requested=true;
 }
 if(InterlockedCompareExchange(&input_quit,0,0)||!audio_bridge_alive())shutdown_requested=true;
 if(shutdown_requested){service_shutdown(timer);return;}
 heart_rate_poll(btstack_run_loop_get_time_ms());
 host_peer_poll(btstack_run_loop_get_time_ms(),aacp_session_ready());
 bridge_frame frame;for(unsigned i=0;i<64&&audio_bridge_pop(&frame);i++){
  bridge_seen=true;
  if(frame.type==1){if(playback_active&&volume_sync_playback_allowed())audio_slot_push_samples((const int16_t*)frame.data,frame.size/4);}
  else if(frame.type==3){bool play=frame.data[0]!=0,mic=frame.data[1]!=0;playback_active=play;set_usb_streaming(play);mic_active=mic;update_microphone(false);status();}
  else if(frame.type==8)volume_sync_profile_status(frame.data,frame.size,btstack_run_loop_get_time_ms());
  else if(frame.type==6) {
   audio_playback_usb_loss_counter(little_endian_read_32(frame.data,4));
   if(playback_active||mic_active) SETUP_LOG("[USB] mic_underruns=%u playback_drops=%u uart_overruns=%u mic_drops=%u\n",little_endian_read_32(frame.data,0),little_endian_read_32(frame.data,4),little_endian_read_32(frame.data,8),little_endian_read_32(frame.data,12));
  }
 }
 char line[NTPODS_COMMAND_MAX];bool have;unsigned handled=0;do{EnterCriticalSection(&input_lock);have=command_count!=0;if(have){strcpy(line,commands[command_head]);command_head=(command_head+1)%32;command_count--;}LeaveCriticalSection(&input_lock);if(have)handle_command(line);}while(!shutdown_requested&&have&&++handled<4);
 if(!shutdown_requested&&audio_auto_recovery_poll(btstack_run_loop_get_time_ms(),playback_active))shutdown_requested=true;
 if(shutdown_requested){service_shutdown(timer);return;}
 aacp_mic_poll(btstack_run_loop_get_time_ms());
 volume_sync_poll(btstack_run_loop_get_time_ms());
 if(++status_ticks>=250){status_ticks=0;status();}
 btstack_run_loop_set_timer(timer,4);btstack_run_loop_add_timer(timer);
}
static int codec_self_test(void){
 HANDLE_AACENCODER enc=NULL;AACENC_InfoStruct info;int16_t pcm[960];uint8_t encoded[2048];
 if(aacEncOpen(&enc,1,2)!=AACENC_OK)return 1;
 struct {AACENC_PARAM param;UINT value;} params[]={{AACENC_AOT,39},{AACENC_SAMPLERATE,48000},{AACENC_CHANNELMODE,MODE_2},{AACENC_GRANULE_LENGTH,480},{AACENC_BITRATE,265000},{AACENC_TRANSMUX,TT_MP4_RAW},{AACENC_SBR_MODE,0},{AACENC_AFTERBURNER,0}};
 for(unsigned i=0;i<sizeof(params)/sizeof(params[0]);i++)if(aacEncoder_SetParam(enc,params[i].param,params[i].value)!=AACENC_OK){aacEncClose(&enc);return 2;}
 if(aacEncEncode(enc,NULL,NULL,NULL,NULL)!=AACENC_OK||aacEncInfo(enc,&info)!=AACENC_OK){aacEncClose(&enc);return 3;}
 HANDLE_AACDECODER dec=aacDecoder_Open(TT_MP4_RAW,1);if(!dec){aacEncClose(&enc);return 4;}UCHAR *asc[]={info.confBuf};UINT asc_size[]={info.confSize};if(aacDecoder_ConfigRaw(dec,asc,asc_size)!=AAC_DEC_OK){aacDecoder_Close(dec);aacEncClose(&enc);return 5;}
 unsigned successes=0;for(unsigned frame=0;frame<20;frame++){for(unsigned i=0;i<960;i++)pcm[i]=(int16_t)(((i/2+frame*480)%96)*200-9600);void *input=pcm,*output=encoded;int in_id=IN_AUDIO_DATA,out_id=OUT_BITSTREAM_DATA,in_size=sizeof(pcm),out_size=sizeof(encoded),in_element=2,out_element=1;AACENC_BufDesc in={1,&input,&in_id,&in_size,&in_element},out={1,&output,&out_id,&out_size,&out_element};AACENC_InArgs ia={960,0};AACENC_OutArgs oa={0};if(aacEncEncode(enc,&in,&out,&ia,&oa)!=AACENC_OK)break;if(oa.numOutBytes){UCHAR *data[]={encoded};UINT sizes[]={oa.numOutBytes},remaining=oa.numOutBytes;int16_t decoded[2048];if(aacDecoder_Fill(dec,data,sizes,&remaining)==AAC_DEC_OK&&aacDecoder_DecodeFrame(dec,decoded,2048,0)==AAC_DEC_OK){CStreamInfo *stream=aacDecoder_GetStreamInfo(dec);if(stream&&stream->sampleRate==48000&&stream->numChannels==2&&stream->frameSize==480)successes++;}}}
 aacDecoder_Close(dec);aacEncClose(&enc);if(successes<15)return 6;
 // The microphone ASC's nominal rate differs from its measured packet clock.
 // Probe the exact AirPods ASC using a real mono ELD fixture, not comments.
 if(aacEncOpen(&enc,1,1)!=AACENC_OK)return 7;
 for(unsigned i=0;i<sizeof(params)/sizeof(params[0]);i++){
  UINT value=params[i].value;if(params[i].param==AACENC_CHANNELMODE)value=MODE_1;if(params[i].param==AACENC_BITRATE)value=96000;
  if(aacEncoder_SetParam(enc,params[i].param,value)!=AACENC_OK){aacEncClose(&enc);return 8;}
 }
 if(aacEncEncode(enc,NULL,NULL,NULL,NULL)!=AACENC_OK){aacEncClose(&enc);return 9;}
 dec=aacDecoder_Open(TT_MP4_RAW,1);UCHAR mic_asc[]={0xF8,0xE6,0x30,0};UCHAR *mic_config[]={mic_asc};UINT mic_size[]={4};
 if(!dec||aacDecoder_ConfigRaw(dec,mic_config,mic_size)!=AAC_DEC_OK){aacEncClose(&enc);return 10;}
 unsigned mic_successes=0;int mic_reported_rate=0;
 for(unsigned frame=0;frame<20;frame++){
  for(unsigned i=0;i<480;i++)pcm[i]=(int16_t)(((i+frame*480)%96)*200-9600);
  void *input=pcm,*output=encoded;int in_id=IN_AUDIO_DATA,out_id=OUT_BITSTREAM_DATA,in_size=960,out_size=sizeof(encoded),in_element=2,out_element=1;
  AACENC_BufDesc in={1,&input,&in_id,&in_size,&in_element},out={1,&output,&out_id,&out_size,&out_element};AACENC_InArgs ia={480,0};AACENC_OutArgs oa={0};
  if(aacEncEncode(enc,&in,&out,&ia,&oa)!=AACENC_OK)break;
  if(oa.numOutBytes){UCHAR *data[]={encoded};UINT sizes[]={oa.numOutBytes},remaining=oa.numOutBytes;int16_t decoded[960];if(aacDecoder_Fill(dec,data,sizes,&remaining)==AAC_DEC_OK&&aacDecoder_DecodeFrame(dec,decoded,960,0)==AAC_DEC_OK){CStreamInfo *stream=aacDecoder_GetStreamInfo(dec);if(stream&&stream->numChannels==1&&stream->frameSize==480){mic_reported_rate=stream->sampleRate;mic_successes++;}}}
 }
 printf("AirPods ASC F8E63000 probe: reported_rate=%d mono_frames=%u, USB delivery clock=64000\n",mic_reported_rate,mic_successes);
 aacDecoder_Close(dec);aacEncClose(&enc);if(mic_successes<15||mic_reported_rate!=48000)return 11;
 if(!aacp_mic_dec_init())return 12;puts("AAC-ELD stereo and AirPods microphone encode/decode fixtures: PASS");return 0;
}
int main(int argc,char **argv){
 const char *hci_port=NULL,*audio_port=NULL;bool self_test=false,external=false,idle=false;for(int i=1;i<argc;i++){if(!strcmp(argv[i],"--self-test")||!strcmp(argv[i],"-self-test"))self_test=true;else if(!strcmp(argv[i],"--external-controls"))external=true;else if(!strcmp(argv[i],"--idle"))idle=true;else if(!strcmp(argv[i],"--hci-port")&&i+1<argc)hci_port=argv[++i];else if(!strcmp(argv[i],"--audio-port")&&i+1<argc)audio_port=argv[++i];else{fprintf(stderr,"Usage: NTPods-IF820.exe --hci-port COMx --audio-port COMy [--external-controls] [--idle] | --self-test\n");return 2;}}
 setvbuf(stdout,NULL,_IONBF,0);
 if(self_test){
  int result=audio_bridge_self_test();
  if(!result)result=serial_config_self_test();
  if(!result)result=audio_slot_buffer_self_test();
  if(!result)result=codec_self_test();
  if(!result)result=microphone_gain_self_test();
  if(!result)result=microphone_effects_self_test();
  if(!result)result=aaceld_packetizer_self_test();
  if(!result)result=audio_media_send_wait_self_test();
  if(!result)result=audio_auto_recovery_self_test();
  if(!result)result=playback_probe_self_test();
  if(!result)result=if820_chipset_self_test();
  if(!result)result=aacp_self_test();
  if(!result)result=heart_rate_self_test();
  ntpods_command command;
  assert(ntpods_parse_command("{\"cmd\":\"repair_pairing\",\"id\":99}",&command)&&command.kind==NTPODS_REPAIR_PAIRING&&command.id==99);
  assert(!ntpods_parse_command("{\"cmd\":\"repair_pairing\",\"enabled\":true}",&command));
  assert(ntpods_parse_command("{\"cmd\":\"pair\"}",&command)&&command.kind==NTPODS_PAIR);
  assert(ntpods_parse_command("{\"cmd\":\"anc\",\"mode\":4}",&command)&&command.mode==4);
  assert(!ntpods_parse_command("{\"cmd\":\"anc\",\"mode\":9}",&command));
  assert(ntpods_parse_command("{\"cmd\":\"heart_rate\",\"enabled\":true}",&command)&&command.kind==NTPODS_HEART_RATE&&command.enabled);
  assert(ntpods_parse_command("{\"enabled\":false,\"cmd\":\"heart_rate\"}",&command)&&!command.enabled);
  assert(!ntpods_parse_command("{\"cmd\":\"heart_rate\",\"enabled\":1}",&command));
  assert(!ntpods_parse_command("{\"cmd\":\"status\",\"enabled\":true}",&command));
  assert(!ntpods_parse_command("{\"cmd\":\"heart_rate\",\"mode\":1}",&command));
  assert(ntpods_parse_command("{\"cmd\":\"raw_send\",\"channel\":\"aacp\",\"data\":\"0400040009000d02000000\",\"id\":4294967295}",&command)&&command.kind==NTPODS_RAW_SEND&&command.size==11&&command.id==UINT32_MAX&&!command.att);
  assert(ntpods_parse_command("{\"cmd\":\"raw_send\",\"channel\":\"att\",\"data\":\"0a2A00\"}",&command)&&command.att&&command.size==3);
  assert(ntpods_parse_command("{\"cmd\":\"mic_mode\",\"auto\":false,\"manual\":true,\"id\":42}",&command)&&!command.automatic&&command.manual&&command.id==42);
  const char *bad_commands[]={"{\"cmd\":\"raw_send\",\"channel\":\"aacp\",\"data\":\"\"}","{\"cmd\":\"raw_send\",\"channel\":\"aacp\",\"data\":\"001\"}","{\"cmd\":\"raw_send\",\"channel\":\"aacp\",\"data\":\"gh\"}","{\"cmd\":\"raw_send\",\"channel\":\"invalid\",\"data\":\"00\"}","{\"cmd\":\"status\",\"id\":4294967296}","{\"cmd\":\"status\",\"id\":01}","{\"cmd\":\"mic_mode\",\"auto\":true}","{\"cmd\":\"status\",\"id\":1,\"id\":2}"};
  for(unsigned i=0;i<sizeof(bad_commands)/sizeof(bad_commands[0]);i++)assert(!ntpods_parse_command(bad_commands[i],&command));
  char long_command[NTPODS_COMMAND_MAX];strcpy(long_command,"{\"cmd\":\"raw_send\",\"channel\":\"aacp\",\"data\":\"");size_t prefix=strlen(long_command);memset(long_command+prefix,'a',NTPODS_CONTROL_MAX*2);strcpy(long_command+prefix+NTPODS_CONTROL_MAX*2,"\"}");assert(ntpods_parse_command(long_command,&command)&&command.size==NTPODS_CONTROL_MAX);strcpy(long_command+prefix+NTPODS_CONTROL_MAX*2,"aa\"}");assert(!ntpods_parse_command(long_command,&command));
  printf("Host self-test: %s (%d)\n",result?"FAIL":"PASS",result);return result;
 }
 if(!valid_port(hci_port)||!valid_port(audio_port)||!_stricmp(hci_port,audio_port)){serial_startup_error("runtime","ValidatePorts",0);fprintf(stderr,"Select distinct valid HCI and audio COM ports.\n");return 2;}
 char appdata[MAX_PATH],directory[MAX_PATH];DWORD length=GetEnvironmentVariableA("LOCALAPPDATA",appdata,sizeof(appdata));
 if(!length||length>sizeof(appdata)-32){serial_startup_error("runtime","GetEnvironmentVariable",length?ERROR_INSUFFICIENT_BUFFER:GetLastError());fprintf(stderr,"LOCALAPPDATA is unavailable.\n");return 2;}
 snprintf(directory,sizeof(directory),"%s\\NTPods-IF820",appdata);
 if(!CreateDirectoryA(directory,NULL)){DWORD error=GetLastError();if(error!=ERROR_ALREADY_EXISTS){serial_startup_error("runtime","CreateDirectory",error);fprintf(stderr,"Cannot create pairing directory.\n");return 2;}}
 host_set_data_path(directory);snprintf(tlv_path,sizeof(tlv_path),"%s\\bonds.tlv",directory);
 InitializeCriticalSection(&input_lock);timeBeginPeriod(1);SetConsoleCtrlHandler(control_handler,TRUE);
 if(!audio_bridge_open(audio_port)){timeEndPeriod(1);return 3;}if(!aacp_mic_dec_init()){serial_startup_error("decoder","Initialize",0);fprintf(stderr,"Cannot initialize microphone decoder.\n");audio_bridge_close();timeEndPeriod(1);return 4;}
 btstack_memory_init();btstack_run_loop_init(btstack_run_loop_windows_get_instance());hci_dump_init(&diagnostic_dump);
 const btstack_tlv_t *tlv_impl=btstack_tlv_windows_init_instance(&tlv,tlv_path);btstack_tlv_set_instance(tlv_impl,&tlv);hci_transport_config_uart_t config={HCI_TRANSPORT_CONFIG_UART,3000000,0,0,hci_device};snprintf(hci_device,sizeof(hci_device),"\\\\.\\%s",hci_port);
 const hci_transport_t *transport=hci_transport_h4_instance(btstack_uart_block_windows_instance());hci_init(transport,&config);hci_set_link_key_db(btstack_link_key_db_tlv_get_instance(tlv_impl,&tlv));hci_events.callback=hci_handler;hci_add_event_handler(&hci_events);gap_set_local_name("NTPods IF820");gap_ssp_set_io_capability(SSP_IO_CAPABILITY_NO_INPUT_NO_OUTPUT);gap_discoverable_control(0);gap_connectable_control(1);
 if(!external_control_start(external)){audio_bridge_close();timeEndPeriod(1);return 5;}
 host_peer_set_startup_enabled(!idle);
 external_control_diagnostic("IF820 companion started (%s)",idle?"waiting for connection command":"automatic connection");
 const volume_sync_ops volume_ops={bt_volume_send_remote,set_volume_profile,NULL,volume_event,volume_boundary};volume_sync_init(&volume_ops);
 heart_rate_init(aacp_send_control);audio_slot_queue_init();input_thread=CreateThread(NULL,0,read_commands,NULL,0,NULL);if(!input_thread){serial_startup_error("input","CreateThread",GetLastError());external_control_stop();audio_bridge_close();timeEndPeriod(1);return 5;}startup_time=GetTickCount();btstack_run_loop_set_timer_handler(&main_timer,poll_main);btstack_run_loop_set_timer(&main_timer,4);btstack_run_loop_add_timer(&main_timer);btstack_main(0,NULL);btstack_run_loop_execute();
 hci_close();audio_bridge_close();btstack_tlv_windows_deinit(&tlv);external_control_stop();CancelSynchronousIo(input_thread);WaitForSingleObject(input_thread,1000);CloseHandle(input_thread);DeleteCriticalSection(&input_lock);timeEndPeriod(1);return 0;
}
