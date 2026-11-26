// SPDX-License-Identifier: GPL-3.0-only
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <Windows.h>
#include "pico_w_led.h"
#include "compat.h"
static char peer_path[MAX_PATH];
static uint8_t peer[6];
void host_set_data_path(const char *path){snprintf(peer_path,sizeof(peer_path),"%s\\peer.bin",path);FILE *f=fopen(peer_path,"rb");if(f){if(fread(peer,1,6,f)!=6)memset(peer,0,sizeof(peer));fclose(f);}}
uint8_t read_uint8_last_flash(void){return 1;}
bool write_uint8_last_flash(uint8_t value){return value==1;}
void read_slot1_mac(uint8_t mac[6]){memcpy(mac,peer,6);}
bool write_slot1_mac(const uint8_t mac[6]){memcpy(peer,mac,6);FILE *f=fopen(peer_path,"wb");if(!f)return false;bool ok=fwrite(mac,1,6,f)==6;fclose(f);return ok;}
void read_slot2_mac(uint8_t mac[6]){memcpy(mac,peer,6);}
bool write_slot2_mac(const uint8_t mac[6]){return write_slot1_mac(mac);}
void set_led_mode_pairing(void){}
void set_led_mode_playing_sbc(void){}
void set_led_mode_playing_ldac(void){}
void set_led_mode_playing_aac(void){}
void set_led_mode_off(void){}
void set_led_mode_triple_blink(void){}
void set_led_mode_double_blink(void){}
void stop_triple_blink(void){}
void stop_double_blink(void){}
