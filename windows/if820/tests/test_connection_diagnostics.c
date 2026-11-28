// SPDX-License-Identifier: GPL-3.0-only
#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include "connection_guard.h"
#include "diagnostic_queue.h"
#include "pairing_policy.h"
#define CHECK(test) do{if(!(test)){fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#test);return 1;}}while(0)

int main(void) {
    connection_guard guard={0};
    CHECK(!guard.allowed&&!guard.pairing);
    const uint8_t security_errors[]={0x05,0x06,0x17,0x18};
    for(unsigned i=0;i<sizeof(security_errors);i++) {
        connection_guard_start(&guard,true,1000);
        CHECK(guard.allowed&&guard.pairing&&!guard.retry_blocked);
        CHECK(connection_guard_auth(&guard,security_errors[i]));
        CHECK(!guard.allowed&&!guard.pairing&&guard.retry_blocked&&guard.auth_error==security_errors[i]);
        CHECK(!connection_guard_auth(&guard,0x05));
        CHECK(guard.auth_error==security_errors[i]);
        // Time alone, success callbacks and disconnect do not clear the latch.
        CHECK(!connection_guard_poll(&guard,900000,true));
        connection_guard_stop(&guard);
        CHECK(guard.retry_blocked&&!guard.allowed);
        // Only explicit reconnect/pair intent starts a new campaign.
        connection_guard_start(&guard,false,900001);
        CHECK(guard.allowed&&!guard.retry_blocked&&!guard.auth_error);
        CHECK(!connection_guard_auth(&guard,0));
        CHECK(!connection_guard_auth(&guard,0x04));
        CHECK(guard.allowed);
    }
    uint32_t start=UINT32_MAX-500;
    connection_guard_start(&guard,true,start);
    CHECK(!connection_guard_poll(&guard,start+NTPODS_PAIRING_TIMEOUT_MS-1,false));
    CHECK(guard.pairing&&guard.allowed);
    CHECK(connection_guard_poll(&guard,start+NTPODS_PAIRING_TIMEOUT_MS,false));
    CHECK(guard.pairing_timed_out&&guard.retry_blocked&&!guard.allowed&&!guard.auth_error);
    connection_guard_start(&guard,true,500);
    CHECK(!connection_guard_poll(&guard,600,true));
    CHECK(!guard.pairing&&guard.allowed);
    CHECK(!connection_guard_poll(&guard,900000,false));
    connection_guard_start(&guard,true,500);
    connection_guard_stop(&guard);
    CHECK(!connection_guard_poll(&guard,900000,false)&&!guard.pairing_timed_out);
    CHECK(!connection_guard_auth(&guard,0x18)&&!guard.retry_blocked);

    const uint8_t known_peer[]={0x12,0x34,0x56,0x78,0x9a,0xbc};
    const uint8_t empty_peer[]={0,0,0,0,0,0},erased_peer[]={0xff,0xff,0xff,0xff,0xff,0xff};
    CHECK(pairing_peer_valid(known_peer));
    CHECK(!pairing_peer_valid(empty_peer)&&!pairing_peer_valid(erased_peer));
    CHECK(pairing_candidate_matches(true,false,0)); // Known renamed/no-EIR peer.
    CHECK(pairing_candidate_matches(false,true,0x240418));
    CHECK(!pairing_candidate_matches(false,false,0x240418));
    CHECK(!pairing_candidate_matches(false,true,0x040400));

    diagnostic_queue queue={0};char line[NTPODS_DIAGNOSTIC_LINE];
    CHECK(diagnostic_json("quoted \"text\"\\path\nsecond\tline",line,sizeof(line)));
    CHECK(!strcmp(line,"@NTPODS {\"event\":\"diagnostic\",\"message\":\"quoted \\\"text\\\"\\\\path second line\"}\n"));
    CHECK(!diagnostic_json("example",line,12));
    // The formatter accepts longer numeric probe diagnostics. JSON escaping
    // must still reject expansion beyond the unchanged bounded queue line.
    char long_message[448];memset(long_message,'1',sizeof(long_message)-1);long_message[sizeof(long_message)-1]=0;
    CHECK(diagnostic_json(long_message,line,sizeof(line)));
    CHECK(strlen(line)<sizeof(line));
    memset(long_message,'"',sizeof(long_message)-1);
    CHECK(!diagnostic_json(long_message,line,sizeof(line)));
    char oversized[NTPODS_DIAGNOSTIC_LINE+1];memset(oversized,'a',sizeof(oversized));oversized[sizeof(oversized)-1]=0;
    CHECK(!diagnostic_json(oversized,line,sizeof(line)));
    CHECK(!diagnostic_queue_push(&queue,oversized));
    CHECK(queue.count==0&&queue.drops==1);
    for(unsigned i=0;i<1000;i++) {
        snprintf(line,sizeof(line),"diagnostic %u",i);
        CHECK(diagnostic_queue_push(&queue,line)==(i<NTPODS_DIAGNOSTIC_SLOTS));
    }
    CHECK(queue.count==NTPODS_DIAGNOSTIC_SLOTS&&queue.drops==969);
    for(unsigned i=0;i<NTPODS_DIAGNOSTIC_SLOTS;i++) {
        CHECK(diagnostic_queue_pop(&queue,line));char expected[64];snprintf(expected,sizeof(expected),"diagnostic %u",i);
        CHECK(!strcmp(line,expected));
    }
    CHECK(!diagnostic_queue_pop(&queue,line));
    CHECK(diagnostic_queue_push(&queue,"recovered")&&diagnostic_queue_pop(&queue,line)&&!strcmp(line,"recovered"));
    puts("Connection security guard, pairing deadline and bounded diagnostics: PASS");return 0;
}
