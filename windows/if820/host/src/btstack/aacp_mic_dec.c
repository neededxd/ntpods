// SPDX-License-Identifier: GPL-3.0-only
// AirPods framing and ASC adapted from han-um/USBPods and librepods.
#include "aacp_mic_dec.h"
#include "../audio_bridge.h"
#include "../external_control.h"
#include <aacdecoder_lib.h>
#include <stdio.h>
#include <string.h>
static HANDLE_AACDECODER decoder;
static uint32_t decoded,errors;
bool aacp_mic_dec_init(void){
 if(decoder)return true;decoder=aacDecoder_Open(TT_MP4_RAW,1);if(!decoder)return false;
 UCHAR asc[]={0xF8,0xE6,0x30,0};UCHAR *config[]={asc};UINT sizes[]={sizeof(asc)};
 if(aacDecoder_ConfigRaw(decoder,config,sizes)!=AAC_DEC_OK){aacDecoder_Close(decoder);decoder=NULL;return false;}return true;
}
bool aacp_mic_dec_ready(void){return decoder!=NULL;}
bool aacp_mic_dec_decode(const uint8_t *au,uint16_t size){
 INT_PCM pcm[960]={0};if(!decoder||!size||size>512){errors++;return false;}
 UCHAR *buffer[]={(UCHAR *)au};UINT lengths[]={size},remaining=size;
 AAC_DECODER_ERROR result=aacDecoder_Fill(decoder,buffer,lengths,&remaining);
 if(result==AAC_DEC_OK)result=aacDecoder_DecodeFrame(decoder,pcm,960,0);
 if(result!=AAC_DEC_OK){errors++;audio_bridge_send(2,pcm,480*sizeof(INT_PCM));return false;}
 CStreamInfo *info=aacDecoder_GetStreamInfo(decoder);
 // F8 E6 30 00 declares 48 kHz; the actual AirPods stream delivers 480-sample
 // units at ~133.3 Hz. Preserve the upstream 64 kHz USB delivery clock.
 if(!info||info->sampleRate!=48000||info->numChannels!=1||info->frameSize!=480){errors++;return false;}
 decoded++;return audio_bridge_send(2,pcm,(uint16_t)(info->frameSize*sizeof(INT_PCM)));
}
void aacp_mic_dec_report(void){printf("[MIC] decoded=%u errors=%u\n",decoded,errors);external_control_diagnostic("MIC decoded=%u errors=%u",decoded,errors);}
void aacp_mic_dec_reset_stats(void){decoded=errors=0;}
uint32_t aacp_mic_pcm_read(int16_t *dst,uint32_t count){(void)dst;(void)count;return 0;}
void aacp_mic_pcm_reset(void){audio_bridge_reset_mic();if(decoder)aacDecoder_SetParam(decoder,AAC_TPDEC_CLEAR_BUFFER,1);}
