//! Best-effort native Windows volume OSD for a mirrored earbud gesture.
//!
//! This shell service is undocumented and can disappear in a Windows update.
//! Its show-only ABI follows the working implementation at:
//! https://github.com/TheChilliPL/autohotkey/blob/main/VolumeBtns.AHK
//! A dedicated STA worker owns every COM reference. Shell activation/calls can
//! block, so the audio/volume worker only replaces one queued request and wakes
//! this worker. There are no synthesized keys or audio-control writes here.

use std::ffi::c_void;
use std::sync::{mpsc, Arc, Mutex, OnceLock};
use std::time::{Duration, Instant};
use windows::core::{GUID, HRESULT, IUnknown, IUnknown_Vtbl, Interface};
use windows::Win32::System::Com::{
    CoCreateInstance, CoInitializeEx, CoUninitialize, IServiceProvider,
    CLSCTX_LOCAL_SERVER, COINIT_APARTMENTTHREADED,
};

const REQUEST_LIFETIME: Duration = Duration::from_millis(750);
const FAILURE_COOLDOWN: Duration = Duration::from_secs(5);
const IMMERSIVE_SHELL: GUID = GUID::from_u128(0xc2f03a33_21f5_47fa_b4bb_156362a2f239);

// Only slot 3 is used; the interface begins with the standard IUnknown slots.
// QueryService uses this same GUID as both service and interface identifiers.
#[repr(transparent)]
#[derive(Clone)]
struct Flyout(IUnknown);
#[repr(C)]
struct FlyoutVtable {
    base: IUnknown_Vtbl,
    show: unsafe extern "system" fn(*mut c_void, i32, u32) -> HRESULT,
}
unsafe impl Interface for Flyout {
    type Vtable = FlyoutVtable;
    const IID: GUID = GUID::from_u128(0x41f9d2fb_7834_4ab6_8b1b_73e74064b465);
}
impl Flyout {
    fn connect() -> windows::core::Result<Self> {
        unsafe {
            let provider: IServiceProvider =
                CoCreateInstance(&IMMERSIVE_SHELL, None, CLSCTX_LOCAL_SERVER)?;
            provider.QueryService(&Self::IID)
        }
    }
    fn show(&self) -> windows::core::Result<()> {
        // Both arguments are zero: ask the shell to display its current volume.
        // No volume value, relative increment or key event is supplied.
        unsafe { (self.vtable().show)(self.as_raw(), 0, 0).ok() }
    }
}

struct Apartment;
impl Apartment {
    fn initialize() -> windows::core::Result<Self> {
        // Match the STA used by the verified shell invocation. This worker is
        // an outgoing COM client only; it registers no callbacks or windows.
        unsafe { CoInitializeEx(None, COINIT_APARTMENTTHREADED).ok()?; }
        Ok(Self)
    }
}
impl Drop for Apartment {
    fn drop(&mut self) { unsafe { CoUninitialize(); } }
}

struct Request { endpoint: String, queued: Instant }
impl Request {
    fn fresh(&self, now: Instant) -> bool {
        now.saturating_duration_since(self.queued) < REQUEST_LIFETIME
    }
}
type Pending = Mutex<Option<Request>>;
struct Dispatcher { pending: Arc<Pending>, wake: mpsc::SyncSender<()> }
impl Dispatcher {
    fn post(&self, endpoint: String, now: Instant) {
        if let Ok(mut pending) = self.pending.lock() {
            *pending = Some(Request { endpoint, queued: now });
        } else { return; }
        // A full wake channel already guarantees that the latest request will
        // be checked. Never wait for the shell worker to consume a token.
        let _ = self.wake.try_send(());
    }
}
fn take_fresh(pending: &Pending, now: Instant) -> Option<Request> {
    pending.lock().ok()?.take().filter(|request| request.fresh(now))
}

/// Queue the OSD only after a genuine earbud gesture was mirrored successfully.
/// The worker checks that this remains the default render endpoint before show.
pub fn show_for(endpoint: String, gesture_at: Instant) {
    // A failed Windows mirror may have been retried much later. Preserve the
    // original gesture time instead of making that old event fresh again.
    if endpoint.is_empty() || gesture_at.elapsed() >= REQUEST_LIFETIME { return; }
    static DISPATCHER: OnceLock<Option<Dispatcher>> = OnceLock::new();
    let dispatcher = DISPATCHER.get_or_init(|| {
        let pending = Arc::new(Mutex::new(None));
        let (wake, receiver) = mpsc::sync_channel(1);
        let work = pending.clone();
        match std::thread::Builder::new().name("volume-flyout".into())
            .spawn(move || run(work, receiver)) {
            Ok(_) => Some(Dispatcher { pending, wake }),
            Err(error) => {
                crate::log(&format!("Volume flyout: worker unavailable: {error}"));
                None
            }
        }
    });
    if let Some(dispatcher) = dispatcher { dispatcher.post(endpoint, gesture_at); }
}

fn run(pending: Arc<Pending>, receiver: mpsc::Receiver<()>) {
    // Declaration order ensures proxy references are released on this worker
    // before its apartment is uninitialized, including during unwinding.
    let mut apartment = None;
    let mut flyout: Option<Flyout> = None;
    let mut retry_after = Instant::now();
    let mut reported_success = false;
    while receiver.recv().is_ok() {
        let Some(request) = take_fresh(&pending, Instant::now()) else { continue; };
        if Instant::now() < retry_after { continue; }
        let result = (|| -> windows::core::Result<bool> {
            if apartment.is_none() { apartment = Some(Apartment::initialize()?); }
            if flyout.is_none() { flyout = Some(Flyout::connect()?); }
            // Activation may have waited for Explorer. Expired gestures must
            // not cause delayed OSD popups after the user has moved on.
            if !request.fresh(Instant::now()) { return Ok(false); }
            if !crate::volume::is_default_render_endpoint(&request.endpoint) { return Ok(false); }
            if !request.fresh(Instant::now()) { return Ok(false); }
            if let Some(proxy) = flyout.as_ref() { proxy.show()?; }
            Ok(true)
        })();
        match result {
            Ok(true) if !reported_success => {
                reported_success = true;
                crate::log("Volume flyout: native shell show request succeeded");
            }
            Err(error) => {
                // Explorer restart/disconnection invalidates this proxy. Drop
                // it in its apartment and acquire a new one after cooldown.
                flyout = None;
                retry_after = Instant::now() + FAILURE_COOLDOWN;
                crate::log(&format!("Volume flyout: shell unavailable ({:#010X}); retrying on a later gesture", error.code().0));
            }
            _ => {}
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn gesture_burst_keeps_one_wake_and_only_latest_endpoint() {
        let pending = Arc::new(Mutex::new(None));
        let (wake, receiver) = mpsc::sync_channel(1);
        let dispatcher = Dispatcher { pending: pending.clone(), wake };
        let now = Instant::now();
        for index in 0..1000 { dispatcher.post(format!("endpoint-{index}"), now); }
        assert!(receiver.try_recv().is_ok());
        assert!(matches!(receiver.try_recv(), Err(mpsc::TryRecvError::Empty)));
        assert_eq!(take_fresh(&pending, now).unwrap().endpoint, "endpoint-999");
        assert!(take_fresh(&pending, now).is_none());
    }
    #[test]
    fn stalled_worker_drops_expired_gesture_but_accepts_fresh_replacement() {
        let pending = Arc::new(Mutex::new(None));
        let (wake, _receiver) = mpsc::sync_channel(1);
        let dispatcher = Dispatcher { pending: pending.clone(), wake };
        let now = Instant::now();
        dispatcher.post("old".into(), now);
        assert!(take_fresh(&pending, now + REQUEST_LIFETIME).is_none());
        dispatcher.post("old".into(), now);
        dispatcher.post("new".into(), now + REQUEST_LIFETIME);
        assert_eq!(take_fresh(&pending, now + REQUEST_LIFETIME).unwrap().endpoint, "new");
        dispatcher.post("boundary".into(), now);
        assert!(take_fresh(&pending, now + REQUEST_LIFETIME - Duration::from_millis(1)).is_some());
    }
}
