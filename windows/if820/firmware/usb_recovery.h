// SPDX-License-Identifier: MIT
#ifndef NTPODS_USB_RECOVERY_H
#define NTPODS_USB_RECOVERY_H
#include <stdbool.h>
#include <stdint.h>

#define USB_RECOVERY_SUSPEND_MS 4000u
#define USB_RECOVERY_DETACH_MS 400u
#define USB_RECOVERY_HEALTH_GRACE_MS 2000u
#define USB_RECOVERY_SAMPLE_MS 10u
#define USB_RECOVERY_SAMPLE_GAP_MS 100u
#define USB_MAIN_WATCHDOG_MS 8000u

typedef enum {
    USB_RECOVERY_NORMAL, USB_RECOVERY_DETACH, USB_RECOVERY_DETACHED_WAIT,
    USB_RECOVERY_REBOOT, USB_RECOVERY_REBOOT_WAIT
} usb_recovery_action;

typedef struct {
    bool armed, suspended, qualified, awake, have_sof;
    uint8_t phase; // 0: observing; 1: detached; 2: awaiting normal watchdog reset
    uint16_t sof;
    uint32_t suspended_at, sampled_at, sof_changed_at, awake_at, detached_at;
} usb_recovery;

// Callers serialize accesses with the USB IRQ. No device I/O is done here.
static inline bool usb_recovery_long_idle(const volatile usb_recovery *r,uint32_t now) {
    return r->qualified || (r->armed &&
        ((r->suspended && (uint32_t)(now-r->suspended_at)>=USB_RECOVERY_SUSPEND_MS) ||
         (r->have_sof && (uint32_t)(now-r->sampled_at)<=USB_RECOVERY_SAMPLE_GAP_MS &&
          (uint32_t)(now-r->sof_changed_at)>=USB_RECOVERY_SUSPEND_MS)));
}
static inline void usb_recovery_awake(volatile usb_recovery *r,uint32_t now) {
    // Repeated reset/resume events must not postpone an already-started grace.
    if (r->qualified&&!r->awake) { r->awake=true;r->awake_at=now; }
}
static inline void usb_recovery_boundary(volatile usb_recovery *r,uint32_t now,bool bus_active) {
    if (r->phase) return; // our own detach cannot cancel committed reboot
    bool qualified=usb_recovery_long_idle(r,now);
    bool awake=r->awake;
    uint32_t awake_at=r->awake_at;
    *r=(usb_recovery){.qualified=qualified,.awake=qualified&&awake,.awake_at=awake_at};
    // A reset on wake may leave USB broken. Retain qualified sleep evidence
    // until a real protocol handshake proves the new configuration healthy.
    if (bus_active) usb_recovery_awake(r,now);
}
static inline void usb_recovery_arm(volatile usb_recovery *r, uint32_t now, uint16_t sof) {
    if (r->phase) return;
    // Fresh valid host control proves USB is working, cancelling old sleep
    // evidence even during a post-reset grace period.
    *r=(usb_recovery){.armed=true,.have_sof=true,.sof=sof,
        .sampled_at=now,.sof_changed_at=now};
}
static inline void usb_recovery_suspend(volatile usb_recovery *r, uint32_t now, uint16_t sof) {
    if (!r->armed || r->phase || r->suspended || r->qualified) return;
    r->suspended=true; r->suspended_at=now;
    r->sof=sof; r->sampled_at=r->sof_changed_at=now; r->have_sof=true;
}
static inline bool usb_recovery_needs_sample(const volatile usb_recovery *r, uint32_t now) {
    return (r->armed||r->qualified) && !r->phase && (!r->have_sof ||
        (uint32_t)(now-r->sampled_at)>=USB_RECOVERY_SAMPLE_MS);
}
static inline void usb_recovery_resume(volatile usb_recovery *r, uint32_t now) {
    if (r->phase) return;
    if (r->armed&&r->suspended&&(uint32_t)(now-r->suspended_at)>=USB_RECOVERY_SUSPEND_MS) r->qualified=true;
    r->suspended=false;
    usb_recovery_awake(r,now);
    // A short explicit suspend must not borrow a previous SOF idle interval.
    r->sampled_at=r->sof_changed_at=now; r->have_sof=false;
}
static inline void usb_recovery_sample(volatile usb_recovery *r, uint32_t now,
                                       uint16_t sof, bool mounted) {
    if (r->phase) return;
    if (!mounted&&!r->qualified) usb_recovery_boundary(r,now,false);
    if (!r->armed&&!r->qualified) return;
    if (!r->have_sof) {
        r->sof=sof; r->sampled_at=r->sof_changed_at=now; r->have_sof=true; return;
    }
    uint32_t interval=now-r->sampled_at;
    if (interval<USB_RECOVERY_SAMPLE_MS) return;
    // A stalled main loop or exactly aliased frame counter is not proof of a
    // stopped bus. Only continuously sampled silence supplies fallback evidence.
    if (interval>USB_RECOVERY_SAMPLE_GAP_MS && !r->suspended) r->sof_changed_at=now;
    if (sof!=r->sof) {
        if (r->suspended) usb_recovery_resume(r,now);
        else if ((uint32_t)(now-r->sof_changed_at)>=USB_RECOVERY_SUSPEND_MS) r->qualified=true;
        usb_recovery_awake(r,now);
        r->sof_changed_at=now;
    }
    r->sof=sof; r->sampled_at=now; r->have_sof=true;
}
static inline usb_recovery_action usb_recovery_poll(volatile usb_recovery *r, uint32_t now) {
    if (r->phase==2) return USB_RECOVERY_REBOOT_WAIT;
    if (r->phase==1) {
        if ((uint32_t)(now-r->detached_at)<USB_RECOVERY_DETACH_MS) return USB_RECOVERY_DETACHED_WAIT;
        r->phase=2; return USB_RECOVERY_REBOOT;
    }
    if (!r->qualified || !r->awake || (uint32_t)(now-r->awake_at)<USB_RECOVERY_HEALTH_GRACE_MS)
        return USB_RECOVERY_NORMAL;
    r->armed=r->qualified=r->suspended=false;
    r->phase=1; r->detached_at=now;
    return USB_RECOVERY_DETACH;
}
#endif
