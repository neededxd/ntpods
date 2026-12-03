// Tests the actual firmware policy without opening any USB device.
#include <assert.h>
#include <stdio.h>
#include "../firmware/usb_recovery.h"

static void check_normal(usb_recovery *r,uint32_t now) {
    assert(usb_recovery_poll(r,now)==USB_RECOVERY_NORMAL);
}
static void complete_once(usb_recovery *r,uint32_t now) {
    (void)now;
    now=r->awake_at+USB_RECOVERY_HEALTH_GRACE_MS;
    check_normal(r,now-1);
    assert(usb_recovery_poll(r,now)==USB_RECOVERY_DETACH);
    assert(!r->armed&&!r->qualified);
    usb_recovery_boundary(r,now,false); // expected unmount during our own detach
    usb_recovery_arm(r,now+1,33); // stale protocol cannot cancel/re-arm commitment
    usb_recovery_suspend(r,now+2,33);usb_recovery_resume(r,now+9000);
    assert(usb_recovery_poll(r,now+399)==USB_RECOVERY_DETACHED_WAIT);
    assert(usb_recovery_poll(r,now+400)==USB_RECOVERY_REBOOT);
    for(unsigned i=0;i<100;++i) assert(usb_recovery_poll(r,now+401+i*1000)==USB_RECOVERY_REBOOT_WAIT);
    // A real application reboot zeroes BSS. Old USB signals alone cannot re-arm.
    *r=(usb_recovery){0};
    usb_recovery_suspend(r,10,1);usb_recovery_resume(r,1000000);check_normal(r,1000000);
}
int main(void) {
    usb_recovery r={0};
    // Enumeration, initial bus suspend, duplicate resume and time alone do nothing.
    usb_recovery_suspend(&r,0,10);usb_recovery_resume(&r,50000);
    usb_recovery_sample(&r,50001,11,true);check_normal(&r,50001);
    assert(!r.armed&&!usb_recovery_needs_sample(&r,50001));

    usb_recovery_arm(&r,100,10);
    usb_recovery_resume(&r,10000);check_normal(&r,10000);
    usb_recovery_suspend(&r,10000,500);
    usb_recovery_suspend(&r,13000,500); // duplicate must not postpone start
    usb_recovery_resume(&r,13999);check_normal(&r,13999);
    usb_recovery_suspend(&r,14000,600);
    usb_recovery_resume(&r,18000); // both callbacks before next policy poll
    usb_recovery_resume(&r,18001);
    complete_once(&r,18001);

    // No reboot while the host remains asleep, even over long intervals.
    usb_recovery_arm(&r,0,50);usb_recovery_suspend(&r,10,50);
    for(uint32_t now=20;now<=100000;now+=10) {
        usb_recovery_sample(&r,now,50,true);check_normal(&r,now);
    }
    // Hardware SOF progress covers a missing TinyUSB resume notification.
    usb_recovery_sample(&r,100010,51,true);complete_once(&r,100010);

    // No suspend/resume notifications: continuous hardware observations must
    // show a stopped frame counter and then renewed progress after four seconds.
    usb_recovery_arm(&r,0,70);
    for(uint32_t now=10;now<4000;now+=10) {usb_recovery_sample(&r,now,70,true);check_normal(&r,now);}
    usb_recovery_sample(&r,4000,71,true);complete_once(&r,4000);
    usb_recovery_arm(&r,0,70);
    for(uint32_t now=10;now<3990;now+=10) usb_recovery_sample(&r,now,70,true);
    usb_recovery_sample(&r,3990,71,true);check_normal(&r,3990);

    // Healthy frame progression (including 11-bit wrap), regardless of whether
    // any audio is playing or the AirPods are in their case, never resets USB.
    r=(usb_recovery){0};usb_recovery_arm(&r,0,0);
    for(uint32_t now=1;now<120000;now++) {
        usb_recovery_sample(&r,now,(uint16_t)(now&2047),true);check_normal(&r,now);
    }
    // A long gap in main-loop observations cannot manufacture bus-idle proof.
    usb_recovery_sample(&r,124095,(uint16_t)(119990&2047),true);
    usb_recovery_sample(&r,124105,(uint16_t)(124105&2047),true);check_normal(&r,124105);

    // A reset on wake does not itself prove CDC is healthy. Preserve a long
    // suspend, start a fixed grace at the reset, and reboot absent a handshake.
    r=(usb_recovery){0};usb_recovery_arm(&r,0,100);usb_recovery_suspend(&r,10,100);
    usb_recovery_boundary(&r,9000,true);
    assert(r.qualified&&r.awake&&!r.armed&&r.awake_at==9000);
    usb_recovery_boundary(&r,9500,false);usb_recovery_boundary(&r,10000,true);
    assert(r.awake_at==9000); // repeated re-enumeration cannot extend the grace
    complete_once(&r,9000);

    // The alternate event ordering (resume then reset) has the same outcome.
    usb_recovery_arm(&r,0,100);usb_recovery_suspend(&r,10,100);
    usb_recovery_resume(&r,5010);usb_recovery_boundary(&r,5020,true);
    assert(r.qualified&&r.awake_at==5010);complete_once(&r,5010);

    // Fresh valid GET_STATE/gain control during the grace cancels recovery and
    // re-arms only for a later independent sleep, even at the last millisecond.
    usb_recovery_arm(&r,0,100);usb_recovery_suspend(&r,10,100);
    usb_recovery_boundary(&r,5010,true);usb_recovery_arm(&r,7009,42);
    check_normal(&r,7010);assert(r.armed&&!r.qualified&&!r.awake);
    usb_recovery_sample(&r,7019,52,true);check_normal(&r,10000);
    usb_recovery_suspend(&r,10010,100);usb_recovery_resume(&r,14010);complete_once(&r,14010);

    // Unplug while asleep retains qualified evidence but cannot reboot until
    // hardware bus activity returns, even if resume notifications are missing.
    usb_recovery_arm(&r,0,100);usb_recovery_suspend(&r,10,100);
    usb_recovery_boundary(&r,9000,false);assert(r.qualified&&!r.awake);
    for(uint32_t now=9010;now<20000;now+=10) {usb_recovery_sample(&r,now,0,false);check_normal(&r,now);}
    usb_recovery_sample(&r,20000,1,false);assert(r.awake);complete_once(&r,20000);

    // Ordinary resets/short sleeps have no qualified evidence to preserve.
    usb_recovery_arm(&r,0,100);usb_recovery_suspend(&r,10,100);
    usb_recovery_boundary(&r,100,true);usb_recovery_resume(&r,9000);
    assert(!r.armed&&!r.qualified);check_normal(&r,10000);
    usb_recovery_arm(&r,10010,10);usb_recovery_boundary(&r,10020,true);check_normal(&r,20000);

    // Timer wrap is normal on a long-running RP2040; unsigned differences keep
    // both the suspend threshold and detached delay exact across the boundary.
    uint32_t start=UINT32_MAX-2000;
    usb_recovery_arm(&r,start,2045);usb_recovery_suspend(&r,start,2045);
    usb_recovery_resume(&r,start+4000);complete_once(&r,start+4000);
    usb_recovery_arm(&r,0,1);usb_recovery_suspend(&r,100,1);usb_recovery_resume(&r,4100);
    r.awake_at=UINT32_MAX-2100;complete_once(&r,UINT32_MAX-100);
    puts("USB recovery: host arming, short/long/duplicate events, missed notifications, SOF idle/progress/wrap, reset grace/handshake, sampling gaps and one-shot normal reboot PASS");
    return 0;
}
