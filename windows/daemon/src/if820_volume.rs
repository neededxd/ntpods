//! One volume control for Windows and AirPods. The bridge only bypasses its PCM
//! gain after the companion confirms the AirPods' gain and negotiates firmware
//! support. Older firmware and the standalone companion retain legacy gain.
use serde_json::Value;
use std::sync::Arc;
use std::time::{Duration, Instant};
use crate::{driver::Driver, if820::Session, volume, Ctx};

#[derive(Clone, Debug)]
pub struct VolumeEvent {
    epoch: u64,
    seq: u64,
    volume: u8,
    remote: bool,
    active: bool,
    muted: bool,
    received: Instant,
}
impl VolumeEvent {
    pub fn parse(v: &Value) -> Option<Self> {
        let level = v["volume"].as_u64()?;
        if level > 127 { return None; }
        let origin = v["origin"].as_str()?;
        if !matches!(origin, "remote" | "confirmed" | "snapshot") { return None; }
        Some(Self { epoch: v["epoch"].as_u64()?, seq: v["seq"].as_u64()?,
            volume: level as u8, remote: origin == "remote", active: v["sync"] == "active",
            muted: v["muted"].as_bool()?, received: Instant::now() })
    }
}
fn to_remote(percent: u8) -> u8 { ((percent.min(100) as u16 * 127 + 50) / 100) as u8 }
fn to_percent(remote: u8) -> u8 { ((remote.min(127) as u16 * 100 + 63) / 127) as u8 }

/// The viewer reports a device-confirmed level, never a queued request or a
/// synthesized percentage. Stale/disconnected readings are explicitly unknown.
pub fn hardware_reading(status: Option<&crate::if820::HostStatus>) -> (Option<u8>, String) {
    let Some(status) = status.filter(|s| s.received.elapsed() < Duration::from_secs(3)
        && s.value["connected"] == true) else { return (None, String::new()); };
    let volume = status.value["bt_volume"].as_u64().filter(|n| *n <= 127).map(|n| n as u8);
    let phase = status.value["volume_sync"].as_str().unwrap_or("").to_owned();
    (volume, phase)
}

struct SyncState {
    endpoint: String,
    observed: u8,
    desired: u8,
    cursor: (u64, u64),
    pending_mirror: Option<VolumeEvent>,
    ownership_active: bool,
    last_event: Instant,
}
impl SyncState {
    fn new(endpoint: String, percent: u8) -> Self {
        Self { endpoint, observed: percent, desired: to_remote(percent), cursor: (0, 0),
            pending_mirror: None, ownership_active: false, last_event: Instant::now() }
    }
    fn local(&mut self, percent: u8) -> bool {
        if self.observed == percent { return false; }
        self.observed = percent;
        self.desired = to_remote(percent);
        self.pending_mirror = None;
        true
    }
    fn remote(&mut self, event: &VolumeEvent, local_changed: bool) -> Option<u8> {
        self.new_epoch(event.epoch);
        let cursor = (event.epoch, event.seq);
        if cursor <= self.cursor { return None; }
        self.cursor = cursor;
        self.last_event = event.received;
        if !event.active { self.ownership_active = false; }
        else if self.pending_mirror.as_ref().is_none_or(|pending| pending.volume == event.volume) || event.remote {
            self.ownership_active = true;
        }
        if local_changed || !event.remote || !event.active || event.muted { return None; }
        // Remote gain already changed. Even if the Windows write fails, never
        // send the old (possibly louder) value back in a lease renewal.
        self.desired = event.volume;
        self.pending_mirror = Some(event.clone());
        Some(to_percent(event.volume))
    }
    fn new_epoch(&mut self, epoch: u64) {
        if epoch <= self.cursor.0 { return; }
        self.cursor = (epoch, 0); self.pending_mirror = None;
        self.ownership_active = false; self.desired = to_remote(self.observed);
    }
    fn mirrored(&mut self, event: &VolumeEvent, actual_percent: u8) {
        self.observed = actual_percent;
        // Keep the exact 7-bit value. 63 and 64 both display as 50%; a mirror or
        // lease renewal must not turn a gesture to 63 into a fresh command to 64.
        self.desired = event.volume;
        self.pending_mirror = None;
    }
}

fn host_ready_for_volume(status: &crate::if820::HostStatus) -> bool {
    status.received.elapsed() < Duration::from_secs(5) && status.value["hci_ready"] == true
}

pub fn run(ctx: Ctx) {
    volume::init();
    let mut owner: Option<Arc<Session>> = None;
    let mut state: Option<SyncState> = None;
    let mut requested = false;
    let mut last_send = Instant::now() - Duration::from_secs(10);
    let mut next_probe = Instant::now();
    loop {
        std::thread::sleep(Duration::from_millis(100));
        let session = match ctx.driver_cell.lock().unwrap().clone() {
            Some(Driver::If820(session)) if session.alive() => session,
            _ => { owner = None; state = None; requested = false; continue; }
        };
        if !owner.as_ref().is_some_and(|old| Arc::ptr_eq(old, &session)) {
            owner = Some(session.clone()); state = None; requested = false;
            next_probe = Instant::now();
        }
        // A spawned process is not yet a running controller. In particular,
        // USB re-enumeration after wake must not send volume ownership requests
        // into empty startup pipes or consume the first control transaction.
        let status = session.snapshot();
        if !host_ready_for_volume(&status) { continue; }
        if Instant::now() < next_probe { continue; }
        let events = session.take_volume_events();
        let mut duck = ctx.conv_duck.lock().unwrap();
        let Some((endpoint, current)) = volume::hardware_volume_endpoint() else {
            drop(duck);
            if requested {
                let _ = session.command(serde_json::json!({"cmd":"volume_sync","enabled":false}));
            }
            crate::log("IF820 volume: waiting for a unique endpoint with hardware volume support");
            state = None; requested = false; next_probe = Instant::now() + Duration::from_secs(5);
            continue;
        };
        if state.as_ref().is_some_and(|s| s.endpoint != endpoint) {
            // A different endpoint needs fresh negotiation. Do not mirror queued
            // events from the previous device into its Windows volume.
            drop(duck);
            let _ = session.command(serde_json::json!({"cmd":"volume_sync","enabled":false}));
            state = None; requested = false; next_probe = Instant::now() + Duration::from_secs(3);
            continue;
        }
        let s = state.get_or_insert_with(|| SyncState::new(endpoint, current));
        let local_changed = s.local(current);
        let newest_epoch = events.iter().map(|e| e.epoch)
            .chain(status.value["volume_epoch"].as_u64()).max().unwrap_or(s.cursor.0);
        if newest_epoch > s.cursor.0 { requested = false; }
        s.new_epoch(newest_epoch);
        for event in events {
            let _ = s.remote(&event, local_changed);
        }
        if status.received >= s.last_event && status.value["volume_epoch"].as_u64() == Some(s.cursor.0)
                && status.value["volume_sync"] != "active" {
            s.ownership_active = false;
        }
        // Coalesce a burst of gestures and retry a failed Windows write without
        // replaying an older gain command or abandoning the CA restore early.
        let mut flyout_endpoint = None;
        if let Some(event) = s.pending_mirror.clone().filter(|_| s.ownership_active) {
                if let Some(actual) = duck.remote_set(&s.endpoint, to_percent(event.volume)) {
                    s.mirrored(&event, actual);
                    flyout_endpoint = Some((s.endpoint.clone(), event.received));
                    crate::log(&format!("IF820 volume: earbud gesture -> Windows {actual}%"));
                }
        }
        let desired = s.desired;
        drop(duck);
        // Only a successfully mirrored remote gesture shows the shell OSD.
        // The worker never writes gain and cannot delay CA or the owner lease.
        if let Some((endpoint, received)) = flyout_endpoint { crate::volume_flyout::show_for(endpoint, received); }
        if status.value["volume_sync"] == "unsupported" {
            // A legacy bridge cannot safely remove the second gain stage.
            // Reconnect after its firmware is updated; do not hammer commands.
            next_probe = Instant::now() + Duration::from_secs(5);
            continue;
        }
        if !requested || local_changed || last_send.elapsed() >= Duration::from_secs(1) {
            // A heartbeat carries no target: an in-flight old target could undo
            // a swipe received by the host before its event reaches this worker.
            let command = if !requested || local_changed {
                serde_json::json!({"cmd":"volume_sync","enabled":true,"volume":desired})
            } else { serde_json::json!({"cmd":"volume_sync","enabled":true}) };
            match session.command(command) {
                Ok(()) => { requested = true; last_send = Instant::now(); }
                Err(e) => {
                    crate::log(&format!("IF820 volume: synchronization request failed: {e}"));
                    requested = false;
                    next_probe = Instant::now() + Duration::from_secs(3);
                }
            }
        }
        ctx.sync_volume();
    }
}

#[cfg(test)] mod tests {
    use super::*;
    #[test] fn fresh_child_requires_fresh_controller_ready_status_before_volume_negotiation() {
        for value in [serde_json::json!({}),serde_json::json!({"hci_ready":false}),serde_json::json!({"hci_ready":"true"})] {
            let status=crate::if820::HostStatus {value,received:Instant::now()};
            assert!(!host_ready_for_volume(&status));
        }
        let mut status=crate::if820::HostStatus {value:serde_json::json!({"hci_ready":true,"connected":false}),received:Instant::now()};
        assert!(host_ready_for_volume(&status)); // normal pre-connection negotiation is preserved
        status.received-=Duration::from_secs(6);
        assert!(!host_ready_for_volume(&status));
    }
    fn event(epoch: u64, seq: u64, volume: u8, remote: bool) -> VolumeEvent {
        VolumeEvent { epoch, seq, volume, remote, active: true, muted: false, received: Instant::now() }
    }
    #[test] fn mapping_is_bounded_monotonic_and_percent_roundtrips() {
        for p in 0..=100 { assert_eq!(to_percent(to_remote(p)), p); }
        for r in 0..127 { assert!(to_percent(r) <= to_percent(r + 1)); }
        assert_eq!((to_remote(0), to_remote(100)), (0, 127));
    }
    #[test] fn gesture_preserves_raw_value_without_echo_or_rounding_drift() {
        let mut s = SyncState::new("device".into(), 100);
        let e = event(1, 1, 63, true);
        assert_eq!(s.remote(&e, false), Some(50));
        s.mirrored(&e, 50);
        assert!(!s.local(50)); assert_eq!(s.desired, 63);
        assert!(s.local(51)); assert_eq!(s.desired, 65);
    }
    #[test] fn echoes_pause_stale_epochs_and_failed_writes_do_not_take_ownership() {
        let mut s = SyncState::new("device".into(), 25);
        assert_eq!(s.remote(&event(2, 1, 32, false), false), None);
        assert_eq!(s.remote(&event(1, 99, 100, true), false), None);
        let mut e = event(2, 2, 0, true); e.muted = true;
        assert_eq!(s.remote(&e, false), None);
        e = event(2, 3, 70, true); e.active = false;
        assert_eq!(s.remote(&e, false), None);
        assert_eq!(s.remote(&event(2, 4, 70, true), false), Some(55));
        // If the Windows write fails, no mirrored() commit occurs.
        assert_eq!(s.desired, 70); assert_eq!(s.observed, 25);
        assert!(s.pending_mirror.is_some());
        assert_eq!(s.remote(&event(2, 4, 70, true), false), None);
        assert_eq!(s.desired, 70); // Never send the old volume on renewal.
    }
    #[test] fn new_local_change_wins_over_queued_gesture() {
        let mut s = SyncState::new("device".into(), 25);
        let local = s.local(55);
        assert_eq!(s.remote(&event(1, 1, 20, true), local), None);
        assert_eq!(s.desired, 70);
    }
    #[test] fn inactive_barrier_defers_failed_mirror_until_matching_reactivation() {
        let mut s = SyncState::new("device".into(), 100);
        s.remote(&event(1, 1, 70, true), false);
        let mut barrier = event(1, 2, 70, false); barrier.active = false;
        s.remote(&barrier, false);
        assert!(!s.ownership_active); assert_eq!(s.desired, 70);
        assert!(s.pending_mirror.is_some());
        s.remote(&event(1, 3, 127, false), false);
        assert!(!s.ownership_active);
        s.remote(&event(1, 4, 70, false), false);
        assert!(s.ownership_active);
        s.new_epoch(2);
        assert!(s.pending_mirror.is_none()); assert_eq!(s.desired, 127);
        assert!(!s.ownership_active);
    }
    #[test] fn ca_command_confirmation_restores_but_successful_gesture_owns_cycle() {
        let mut duck = crate::conv_duck::DuckState::default();
        let mut s = SyncState::new("device".into(), 55);
        assert_eq!(duck.on_status(1, Some(55)), Some(25));
        assert!(s.local(25));
        assert_eq!(s.remote(&event(1, 1, 32, false), false), None);
        assert!(s.pending_mirror.is_none());
        assert_eq!(duck.on_status(4, Some(25)), Some(55));
        assert_eq!(duck.on_status(1, Some(55)), Some(25));
        let gesture = event(1, 2, 51, true);
        assert_eq!(s.remote(&gesture, false), Some(40));
        // Production remote_set performs the successful Windows write first.
        assert!(duck.user_override()); s.mirrored(&gesture, 40);
        assert_eq!(duck.on_status(4, Some(40)), None);
        assert!(!s.local(40));
    }
    #[test] fn malformed_events_are_rejected() {
        let good = serde_json::json!({"epoch":1,"seq":1,"volume":64,"origin":"remote","sync":"active","muted":false});
        assert!(VolumeEvent::parse(&good).is_some());
        for (key, value) in [("volume", serde_json::json!(128)), ("epoch", serde_json::json!(-1)),
            ("muted", Value::Null), ("origin", serde_json::json!("unknown"))] {
            let mut bad = good.clone(); bad[key] = value; assert!(VolumeEvent::parse(&bad).is_none());
        }
    }
    #[test] fn hardware_viewer_never_substitutes_requested_or_stale_values() {
        let mut status = crate::if820::HostStatus { received: Instant::now(),
            value: serde_json::json!({"connected":true,"bt_volume":63,"volume_sync":"active"}) };
        assert_eq!(hardware_reading(Some(&status)), (Some(63), "active".into()));
        status.value["bt_volume"] = serde_json::json!(-1);
        assert_eq!(hardware_reading(Some(&status)).0, None);
        status.value["bt_volume"] = serde_json::json!(128);
        assert_eq!(hardware_reading(Some(&status)).0, None);
        status.received = Instant::now() - Duration::from_secs(4);
        assert_eq!(hardware_reading(Some(&status)), (None, String::new()));
    }
}
