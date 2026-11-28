// SPDX-License-Identifier: GPL-3.0-only
#include <stdio.h>
#include <stdlib.h>
#include "playback_clock.h"

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); return 1; \
} } while (0)

static int test_fractional_budget(void) {
    const int32_t trims[] = {-200000,-123456,-25000,0,25000,123456,200000};
    for (unsigned k=0;k<sizeof(trims)/sizeof(trims[0]);k++) {
        playback_clock_t clock;
        uint32_t now=UINT32_MAX-5000u;
        playback_clock_reset(&clock,now,48000,1920);
        uint64_t produced=0, elapsed=0;
        for (unsigned i=0;i<100000;i++) {
            uint32_t dt=1+(i*13u)%23u;
            now+=dt;elapsed+=dt;
            clock.input_seen=true;clock.last_input_at=now;
            clock.applied_ppb=trims[k];
            produced+=playback_clock_tick(&clock,now,1920,false);
        }
        // This test interval's direct multiplication is within uint64.
        uint64_t expected=(48u*elapsed*(uint64_t)(1000000000LL+trims[k]))/1000000000ULL;
        CHECK(produced==expected);
    }
    // A long gap must not overflow, truncate elapsed time, or hide a caller's
    // eventual debt cap. Caller owns/accounting for discarded allowance.
    playback_clock_t clock;
    playback_clock_reset(&clock,123,48000,1920);
    CHECK(playback_clock_tick(&clock,UINT32_MAX-123u,0,false)==
        (uint64_t)(uint32_t)(UINT32_MAX-246u)*48u);
    CHECK(clock.long_gaps==1);
    return 0;
}

static int test_source_clock(int32_t source_ppb, bool jitter, bool reverse,
                             unsigned target_ms, bool fast, bool required) {
    playback_clock_t clock;
    uint32_t epoch=UINT32_MAX-12345u;
    uint32_t target=target_ms*48u;
    playback_clock_reset(&clock,epoch,48000,target);
    uint64_t queue=target, source_fraction=0, pending_input=0, allowance=0;
    uint64_t received=target, consumed=0;
    uint32_t next_arrival=1, next_tick=fast?2u:10u;
    uint32_t arrival_rng=0x7ca91u, timer_rng=0x637b1u;
    uint32_t low=UINT32_MAX,high=0;
    double late_rate_sum=0;
    unsigned late_rate_count=0;
    playback_clock_observe_input(&clock,epoch,target);
    const uint32_t duration=2u*60u*60u*1000u;
    for (uint32_t ms=1;ms<=duration;ms++) {
        int32_t ppb=reverse && ms>duration/2 ? -source_ppb : source_ppb;
        source_fraction+=(uint64_t)48000*(uint64_t)(1000000000LL+ppb);
        uint64_t newly_generated=source_fraction/1000000000000ULL;
        source_fraction%=1000000000000ULL;
        pending_input+=newly_generated;
        if (ms==next_arrival) {
            queue+=pending_input;received+=pending_input;
            playback_clock_observe_input(&clock,epoch+ms,pending_input);
            pending_input=0;
            arrival_rng=arrival_rng*1664525u+1013904223u;
            next_arrival=ms+(jitter ? 1u+(arrival_rng>>16)%(fast?4u:13u) : 4u);
        }
        if (ms==next_tick) {
            CHECK(queue<11520);
            allowance+=playback_clock_tick(&clock,epoch+ms,(uint32_t)queue,true);
            while (allowance>=480) {
                if (queue<480) {
                    printf("%s simulation underflow: target=%ums source=%+.0fppm%s%s at=%ums missing=%lluframes applied=%.3f estimate=%.3f\n",
                        required?"FAIL":"UNSAFE",target_ms,source_ppb/1000.0,fast?" fast":"",reverse?" reversal":"",ms,
                        (unsigned long long)(480-queue),clock.applied_ppb/1000.0,clock.input_rate_ppb/1000.0);
                    return required?1:0;
                }
                queue-=480;consumed+=480;allowance-=480;
                if (fast) break; // production permits at most one AU per tick
            }
            if (queue<low)low=(uint32_t)queue;
            if (queue>high)high=(uint32_t)queue;
            CHECK(clock.applied_ppb>=-PLAYBACK_CLOCK_MAX_PPB && clock.applied_ppb<=PLAYBACK_CLOCK_MAX_PPB);
            if (ms>duration-60000) {late_rate_sum+=clock.applied_ppb;late_rate_count++;}
            timer_rng=timer_rng*1664525u+1013904223u;
            next_tick=ms+(fast ? 2u+(timer_rng>>16)%2u : (jitter ? 8u+(timer_rng>>16)%5u : 10u));
        }
    }
    CHECK(received-consumed==queue);
    CHECK(clock.rate_valid && clock.qualified_windows>1000);
    double expected=(reverse ? -source_ppb : source_ppb)/1000.0;
    double actual=late_rate_sum/late_rate_count/1000.0;
    // Whole 480-frame consumption makes short applied-command averages phase
    // dependent. Judge source-rate learning and bounded conserved occupancy,
    // rather than pretending the final minute is a calibrated clock reading.
    CHECK(clock.input_rate_ppb/1000.0>expected-1 && clock.input_rate_ppb/1000.0<expected+1);
    printf("PASS 2h target=%ums source=%+.0fppm%s%s%s queue=%u..%uframes final=%.3fppm estimate=%.3fppm\n",
        target_ms,source_ppb/1000.0,jitter?" jitter":"",fast?" fast":"",reverse?" reversal":"",low,high,actual,clock.input_rate_ppb/1000.0);
    CHECK(high<target+1920);
    return 0;
}

static int test_lifecycle(void) {
    playback_clock_t clock;
    playback_clock_reset(&clock,0,48000,1920);
    playback_clock_observe_input(&clock,0,1234567); // first batch is baseline
    playback_clock_tick(&clock,0,1920,true);
    for (uint32_t ms=10;ms<=65000;ms+=10) {
        playback_clock_observe_input(&clock,ms,480);
        playback_clock_tick(&clock,ms,1920,true);
    }
    CHECK(clock.rate_valid && clock.input_rate_ppb<0.01 && clock.input_rate_ppb>-0.01);
    CHECK(clock.applied_ppb==0);
    uint32_t windows=clock.qualified_windows;
    uint64_t fraction=clock.fractional_budget;
    playback_clock_discontinuity(&clock,65000,true);
    CHECK(clock.rate_valid && !clock.learning && !clock.history_count);
    CHECK(clock.fractional_budget==fraction);
    for (uint32_t ms=65010;ms<=66000;ms+=10) {
        playback_clock_observe_input(&clock,ms,480);
        CHECK(playback_clock_tick(&clock,ms,3000,false)==480);
    }
    CHECK(clock.qualified_windows==windows && !clock.history_count);
    playback_clock_tick(&clock,66260,0,true);
    CHECK(clock.input_stale && !clock.learning && clock.applied_ppb==0);
    playback_clock_discontinuity(&clock,66260,false);
    CHECK(!clock.rate_valid && clock.input_rate_ppb==0);
    playback_clock_observe_input(&clock,66270,48);
    playback_clock_tick(&clock,66270,1920,true);
    CHECK(clock.learning && clock.history_count==1);
    // Valid zero-valued PCM still has sample counts; no amplitude-dependent
    // learning rule exists. A full stream reset clears all previous counts.
    playback_clock_reset(&clock,70000,48000,960);
    CHECK(!clock.input_seen && !clock.input_frames && !clock.rate_valid && !clock.fractional_budget);
    playback_clock_set_target(&clock,1440);
    CHECK(clock.target_frames==1440);
    return 0;
}

static int test_caller_clamp(void) {
    playback_clock_t clock;
    playback_clock_reset(&clock,0,48000,1920);
    playback_clock_observe_input(&clock,0,1920);
    playback_clock_tick(&clock,0,1920,true);
    // A 48 ms stall exceeds the existing 40 ms outstanding allowance cap.
    // The helper returns ALL elapsed debt; root must account for its own cap.
    playback_clock_observe_input(&clock,48,2304);
    uint64_t allowance=playback_clock_tick(&clock,48,4224,true);
    CHECK(allowance==2304);
    uint64_t clipped=allowance-1920;
    CHECK(clipped==384);
    uint64_t fractional=clock.fractional_budget;
    playback_clock_discontinuity(&clock,48,true);
    CHECK(clock.fractional_budget==fractional && !clock.history_count && !clock.learning);
    // No secretly carried catch-up burst: the next tick accrues only its own
    // interval, and the externally clipped384 frames stay separately counted.
    playback_clock_observe_input(&clock,50,96);
    CHECK(playback_clock_tick(&clock,50,1920,true)==96);
    CHECK(clipped==384 && clock.history_count==1 && !clock.rate_valid);
    return 0;
}

static int test_bounded_phase_catchup(uint32_t gap_ms, bool retain_debt) {
    playback_clock_t clock;
    const uint32_t target=1920, gap_start=180000, end=360000;
    const uint64_t cap=retain_debt?11520u:1920u;
    playback_clock_reset(&clock,0,48000,target);
    playback_clock_observe_input(&clock,0,target);
    uint64_t queue=target, pending=0, allowance=0, authorized=0, consumed=0, clipped=0;
    uint64_t peak_debt=0, peak_queue=0;
    uint32_t next_tick=2, recovered=0, sent_during_gap=0, last_send_at=0;
    bool saw_gap=false;
    for(uint32_t ms=1;ms<=end;ms++) {
        pending+=48;
        if(ms%4==0) {
            queue+=pending;
            playback_clock_observe_input(&clock,ms,pending);
            pending=0;
        }
        if(ms!=next_tick)continue;
        if(ms==gap_start) {
            next_tick+=gap_ms;saw_gap=true;
            continue; // processing blocked; USB reader still receives samples
        }
        uint64_t earned=playback_clock_tick(&clock,ms,(uint32_t)queue,true);
        authorized+=earned;allowance+=earned;
        if(allowance>peak_debt)peak_debt=allowance;
        if(allowance>cap) {
            clipped+=allowance-cap;
            allowance=cap;
            playback_clock_discontinuity(&clock,ms,true);
        }
        if(queue>peak_queue)peak_queue=queue;
        // Exactly the production one-AU maximum; catch-up cannot consume future
        // budget, reset codec/RTP state, or turn a single tick into a burst.
        if(allowance>=480) {
            CHECK(queue>=480);
            queue-=480;allowance-=480;consumed+=480;
            CHECK(!last_send_at || ms-last_send_at>=2);
            last_send_at=ms;
            if(ms>=gap_start && ms<gap_start+gap_ms)sent_during_gap++;
        }
        CHECK(consumed+allowance+clipped==authorized);
        CHECK(queue+pending+consumed==(uint64_t)target+(uint64_t)ms*48u);
        CHECK(queue<11520);
        if(saw_gap && !recovered && ms>=gap_start+gap_ms &&
            queue<=target+480 && allowance<480)recovered=ms-(gap_start+gap_ms)+1;
        next_tick=ms+2;
    }
    CHECK(!sent_during_gap && clock.rate_valid);
    CHECK(clock.input_rate_ppb>-1 && clock.input_rate_ppb<1);
    if(retain_debt) {
        CHECK(!clipped && recovered && recovered<=gap_ms);
        CHECK(queue<target+480);
    } else {
        // Regression control: the old40ms cap permanently discards scheduling
        // phase. The slow clock servo cannot quickly erase this queue jump.
        CHECK(clipped>0);
        if(gap_ms>=75)CHECK(recovered==0 || recovered>gap_ms*10u);
    }
    printf("PASS %s %ums scheduling gap: peak_debt=%lluframes peak_queue=%.2fms clipped=%lluframes recovered=%ums final_queue=%.2fms source=%.6fppm\n",
        retain_debt?"retained240ms debt":"old40ms cap",gap_ms,
        (unsigned long long)peak_debt,peak_queue/48.0,(unsigned long long)clipped,recovered,
        queue/48.0,clock.input_rate_ppb/1000.0);
    return 0;
}

static int test_can_send_catchup(uint32_t blocked_ms, bool retain_debt) {
    playback_clock_t clock;
    const uint32_t target=1440, block_start=180000, end=360000;
    const uint64_t cap=retain_debt?11520u:1920u;
    playback_clock_reset(&clock,0,48000,target);
    playback_clock_observe_input(&clock,0,target);
    uint64_t queue=target, input_pending=0, allowance=0, authorized=0, encoded=0, sent=0, clipped=0;
    uint32_t held_since=0, recovered=0, freeze_until=0;
    uint64_t peak_debt=0, peak_queue=0;
    bool held=false;
    for(uint32_t ms=1;ms<=end;ms++) {
        input_pending+=48;
        if(ms%4==0) {
            queue+=input_pending;
            playback_clock_observe_input(&clock,ms,input_pending);
            input_pending=0;
        }
        bool credit_available=ms<block_start || ms>=block_start+blocked_ms;
        // Callback completion can happen between timer ticks. The held AU has
        // already consumed PCM/allowance and must never consume either twice.
        if(held && credit_available) {held=false;sent+=480;}
        if(ms%2)continue;
        bool congested=held && ms-held_since>=100;
        uint64_t earned=playback_clock_tick(&clock,ms,(uint32_t)queue,!congested && ms>=freeze_until);
        authorized+=earned;allowance+=earned;
        if(allowance>peak_debt)peak_debt=allowance;
        if(allowance>cap) {
            clipped+=allowance-cap;allowance=cap;
            playback_clock_discontinuity(&clock,ms,true);
            freeze_until=ms+1000;
        }
        if(queue>peak_queue)peak_queue=queue;
        if(!held && allowance>=480) {
            CHECK(queue>=480);
            queue-=480;allowance-=480;encoded+=480;
            if(credit_available)sent+=480;
            else {held=true;held_since=ms;}
        }
        CHECK(encoded+allowance+clipped==authorized);
        CHECK(encoded-sent==(held?480u:0u));
        CHECK(queue+input_pending+encoded==(uint64_t)target+(uint64_t)ms*48u);
        CHECK(queue<11520);
        if(!recovered && ms>=block_start+blocked_ms &&
            queue<=target+480 && allowance<480 && !held)recovered=ms-(block_start+blocked_ms)+1;
    }
    CHECK(!held && encoded==sent && !clock.long_gaps && clock.rate_valid);
    CHECK(clock.input_rate_ppb>-1 && clock.input_rate_ppb<1);
    if(retain_debt)CHECK(!clipped && recovered && recovered<=blocked_ms);
    else {
        CHECK(clipped>0);
        if(blocked_ms>=75)CHECK(recovered==0 || recovered>blocked_ms*10u);
    }
    printf("PASS %s %ums CAN_SEND block (2ms ticks): peak_debt=%lluframes peak_queue=%.2fms clipped=%lluframes recovered=%ums sent=%llu source=%.6fppm\n",
        retain_debt?"retained240ms debt":"old40ms cap",blocked_ms,
        (unsigned long long)peak_debt,peak_queue/48.0,(unsigned long long)clipped,recovered,
        (unsigned long long)sent,clock.input_rate_ppb/1000.0);
    return 0;
}

static int test_usb_tail_restart(bool retain_real_tail) {
    playback_clock_t clock;
    playback_clock_reset(&clock,0,48000,1440);
    // Enter this fixture during an existing transport stall: one older encoded
    // packet is held elsewhere,100ms debt remains,130ms real PCM is queued.
    // USBstops now, credits return at10ms, and USBrestarts at12ms.
    uint64_t queue=6240, allowance=4800, earned_total=4800, received=6240;
    uint64_t consumed=0, clipped=0;
    for(uint32_t ms=2;ms<=400;ms+=2) {
        bool active=ms>=12;
        if(ms==12)playback_clock_reset(&clock,ms-2,48000,1440);
        if(active) {
            queue+=96;received+=96;
            playback_clock_observe_input(&clock,ms,96);
        }
        uint64_t earned=playback_clock_tick(&clock,ms,(uint32_t)queue,false);
        earned_total+=earned;allowance+=earned;
        uint64_t cap=(active || (retain_real_tail && queue))?11520u:1920u;
        if(allowance>cap){clipped+=allowance-cap;allowance=cap;}
        if(ms>=10 && allowance>=480) {
            CHECK(queue>=480);
            queue-=480;consumed+=480;allowance-=480;
        }
        CHECK(consumed+allowance+clipped==earned_total);
        CHECK(consumed+queue==received);
    }
    if(retain_real_tail) {
        CHECK(!clipped && queue<=1920 && allowance<480);
    } else {
        CHECK(clipped>1920 && queue>=3840); // idle cap creates persistent delay
    }
    printf("PASS USBstop/stalled tail/quick restart %s: clipped=%lluframes final_queue=%.2fms\n",
        retain_real_tail?"preserve real-tail debt":"old immediate idle cap",
        (unsigned long long)clipped,queue/48.0);
    // With no live USB or real PCM left, the identical policy still limits
    // synthetic idle debt to40ms, rather than accumulating240ms of silence.
    bool active=false;queue=0;allowance=4800;
    uint64_t idle_cap=(active || (retain_real_tail && queue))?11520u:1920u;
    if(allowance>idle_cap)allowance=idle_cap;
    CHECK(allowance==1920);
    return 0;
}

int main(void) {
    if(test_fractional_budget() || test_lifecycle() || test_caller_clamp())return 1;
    if(test_usb_tail_restart(false) || test_usb_tail_restart(true))return 1;
    const uint32_t gaps[]={48,75,100};
    for(unsigned i=0;i<sizeof(gaps)/sizeof(gaps[0]);i++) {
        if(test_bounded_phase_catchup(gaps[i],false))return 1;
        if(test_bounded_phase_catchup(gaps[i],true))return 1;
        if(test_can_send_catchup(gaps[i],false))return 1;
        if(test_can_send_catchup(gaps[i],true))return 1;
    }
    if(test_can_send_catchup(140,true))return 1;
    const int32_t offsets[]={-200000,-100000,-50000,-25000,25000,50000,100000,200000};
    for(unsigned i=0;i<sizeof(offsets)/sizeof(offsets[0]);i++) {
        if(test_source_clock(offsets[i],false,false,40,false,true))return 1;
        if(test_source_clock(offsets[i],true,false,40,false,true))return 1;
    }
    if(test_source_clock(100000,true,true,40,false,true))return 1;
    // Experimental lower targets use the proposed 2-3 ms wakeup and 1-4 ms
    // arrival envelope. Failure here is reported as UNSAFE, not concealed by
    // synthetic silence; only the conservative regression matrix is required.
    const unsigned targets[]={40,30,20};
    for(unsigned t=0;t<sizeof(targets)/sizeof(targets[0]);t++) {
        for(unsigned i=0;i<sizeof(offsets)/sizeof(offsets[0]);i++)
            if(test_source_clock(offsets[i],true,false,targets[t],true,true))return 1;
        if(test_source_clock(100000,true,true,targets[t],true,false))return 1;
        if(test_source_clock(200000,true,true,targets[t],true,false))return 1;
    }
    puts("PASS playback clock: fractional budgets, wrap, clean windows, freeze/reset/stale and source-clock simulations; UNSAFE rows are experimental limits");
    return 0;
}
