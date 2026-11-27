// SPDX-License-Identifier: GPL-3.0-only
#ifndef NTPODS_PAIRING_POLICY_H
#define NTPODS_PAIRING_POLICY_H
#include <stdbool.h>
#include <stdint.h>
static bool pairing_peer_valid(const uint8_t address[6]) {
    if(address[0]==0xff)return false;
    for(unsigned i=1;i<6;i++)if(address[i]!=address[0])return true;
    return false;
}
static bool pairing_candidate_matches(bool known_peer,bool named_airpods,uint32_t cod) {
    // A selected peer can omit its EIR name or have a custom name. Unknown
    // devices still require the AirPods name and audio/rendering class bits.
    const uint32_t audio_rendering_cod=0x240400;
    return known_peer||(named_airpods&&(cod&audio_rendering_cod)==audio_rendering_cod);
}
#endif
