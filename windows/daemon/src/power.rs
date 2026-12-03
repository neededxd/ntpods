//! Windows power notifications invalidate the IF820 session, even when its old
//! child starts reporting fresh status again after wake. The callback never
//! touches a driver, mutex, pipe, or thread: the receiver owns all teardown.
use std::io;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::Arc;
use windows_sys::Win32::System::Power::{
    PowerRegisterSuspendResumeNotification, PowerUnregisterSuspendResumeNotification,
    DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS,
};
use windows_sys::Win32::UI::WindowsAndMessaging::{
    DEVICE_NOTIFY_CALLBACK, PBT_APMRESUMEAUTOMATIC, PBT_APMRESUMESUSPEND, PBT_APMSUSPEND,
};

const SUSPENDED: u64 = 1;
const RESUMED: u64 = 2;
const FLAGS: u64 = SUSPENDED | RESUMED;
const NEXT_GENERATION: u64 = 4;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Snapshot { pub generation: u64, pub suspended: bool }

#[derive(Default)]
pub struct Events { state: AtomicU64 }
impl Events {
    pub fn snapshot(&self) -> Snapshot {
        let state = self.state.load(Ordering::Acquire);
        Snapshot { generation: state / NEXT_GENERATION, suspended: state & SUSPENDED != 0 }
    }
    pub fn invalidates(&self, generation: u64) -> bool {
        let current = self.snapshot();
        current.suspended || current.generation != generation
    }
    pub fn can_open(&self, generation: u64, maintenance: bool, shutdown: bool) -> bool {
        !maintenance && !shutdown && !self.invalidates(generation)
    }
    fn notify(&self, event: u32) {
        let mut state = self.state.load(Ordering::Acquire);
        loop {
            let generation = state & !FLAGS;
            let next = match event {
                PBT_APMSUSPEND if state & SUSPENDED == 0 =>
                    generation.wrapping_add(NEXT_GENERATION) | SUSPENDED,
                PBT_APMRESUMEAUTOMATIC if state & SUSPENDED != 0 => generation | RESUMED,
                // A notification can arrive before we have seen a suspend (for
                // example, registration during wake). Still discard old handles.
                PBT_APMRESUMEAUTOMATIC if state & RESUMED == 0 =>
                    generation.wrapping_add(NEXT_GENERATION) | RESUMED,
                // User-present resume normally follows automatic resume. It must
                // not tear down the newly opened session a second time.
                PBT_APMRESUMESUSPEND if state & SUSPENDED != 0 => generation | RESUMED,
                _ => return,
            };
            match self.state.compare_exchange_weak(state, next, Ordering::AcqRel, Ordering::Acquire) {
                Ok(_) => return,
                Err(current) => state = current,
            }
        }
    }
}

unsafe extern "system" fn notification(context: *const core::ffi::c_void, event: u32, _: *const core::ffi::c_void) -> u32 {
    if let Some(events) = (context as *const Events).as_ref() { events.notify(event); }
    0
}

pub struct Registration {
    handle: *mut core::ffi::c_void,
    // Keep both the subscriber and its callback context stable until unregister.
    _subscriber: Box<DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS>,
    _events: Arc<Events>,
}
impl Registration {
    pub fn new(events: Arc<Events>) -> io::Result<Self> {
        let mut subscriber = Box::new(DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS {
            Callback: Some(notification), Context: Arc::as_ptr(&events).cast_mut().cast(),
        });
        let mut handle = std::ptr::null_mut();
        let result = unsafe { PowerRegisterSuspendResumeNotification(
            DEVICE_NOTIFY_CALLBACK, (&mut *subscriber as *mut DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS).cast(), &mut handle) };
        if result != 0 { return Err(io::Error::from_raw_os_error(result as i32)); }
        Ok(Self { handle, _subscriber: subscriber, _events: events })
    }
}
impl Drop for Registration {
    fn drop(&mut self) { unsafe { PowerUnregisterSuspendResumeNotification(self.handle as isize); } }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn suspend_invalidates_before_resume_and_duplicate_resume_does_not_restart() {
        let events = Events::default();
        assert_eq!(events.snapshot(), Snapshot { generation: 0, suspended: false });
        events.notify(PBT_APMSUSPEND);
        assert_eq!(events.snapshot(), Snapshot { generation: 1, suspended: true });
        events.notify(PBT_APMSUSPEND);
        assert_eq!(events.snapshot().generation, 1);
        assert!(events.invalidates(0));
        assert!(events.invalidates(1)); // Opening is forbidden while suspended.
        events.notify(PBT_APMRESUMEAUTOMATIC);
        assert!(!events.invalidates(1));
        events.notify(PBT_APMRESUMEAUTOMATIC);
        events.notify(PBT_APMRESUMESUSPEND);
        assert_eq!(events.snapshot(), Snapshot { generation: 1, suspended: false });
        events.notify(PBT_APMSUSPEND);
        events.notify(PBT_APMRESUMEAUTOMATIC);
        assert_eq!(events.snapshot(), Snapshot { generation: 2, suspended: false });
        assert!(events.invalidates(1));
    }

    #[test]
    fn callback_can_be_simulated_without_windows_sleep_or_device_access() {
        let events = Events::default();
        let context = (&events as *const Events).cast();
        // The real callback entry point, with no registration or OS power call.
        unsafe { notification(context, PBT_APMRESUMESUSPEND, std::ptr::null()); }
        assert_eq!(events.snapshot().generation, 0);
        unsafe { notification(context, PBT_APMRESUMEAUTOMATIC, std::ptr::null()); }
        assert!(events.invalidates(0));
        unsafe { notification(context, 0xffff, std::ptr::null()); }
        assert_eq!(events.snapshot().generation, 1);
        // A whole suspend/wake cycle between receiver polls is not lost.
        unsafe {
            notification(context, PBT_APMSUSPEND, std::ptr::null());
            notification(context, PBT_APMRESUMEAUTOMATIC, std::ptr::null());
        }
        assert_eq!(events.snapshot(), Snapshot { generation: 2, suspended: false });
        assert!(events.invalidates(1));
    }

    #[test]
    fn wake_cannot_bypass_flashing_shutdown_or_newer_user_intent() {
        use crate::if820_control::{Action, Requests};
        let events = Events::default();
        let mut maintenance = crate::dongle_flash::Maintenance::default();
        let mut requests = Requests::default();
        requests.set(Action::Pair);
        events.notify(PBT_APMSUSPEND);
        let generation = events.snapshot().generation;
        assert!(!events.can_open(generation, false, false));
        maintenance.begin(std::time::Instant::now());
        requests.set(Action::Stop);
        events.notify(PBT_APMRESUMEAUTOMATIC);
        events.notify(PBT_APMRESUMESUSPEND);
        assert!(!events.can_open(generation, maintenance.requested(), false));
        assert!(!maintenance.end(true)); // An active flasher still owns USB.
        assert!(!events.can_open(generation, maintenance.requested(), false));
        assert!(maintenance.end(false));
        assert!(!events.can_open(generation, false, true));
        assert!(events.can_open(generation, false, false));
        // Opening an idle host is allowed; reconnecting over Stop is not.
        assert!(!requests.connect_fresh(true, false, false, true));
        assert_eq!(requests.take(), Some(Action::Stop));
    }
}
