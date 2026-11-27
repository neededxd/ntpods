//! Keeps Bluetooth/serial ownership paused while the setup helper changes USB
//! personalities. An abandoned UI request expires; a live flasher never does.
use std::time::{Duration, Instant};

#[derive(Default)]
pub struct Maintenance {
    requested: bool,
    ready: bool,
    last_activity: Option<Instant>,
}
impl Maintenance {
    pub fn begin(&mut self, now: Instant) {
        if !self.requested {
            self.requested = true;
            self.ready = false;
            self.last_activity = Some(now);
        }
    }
    pub fn requested(&self) -> bool { self.requested }
    pub fn ready(&self) -> bool { self.requested && self.ready }
    pub fn released(&mut self, now: Instant) {
        if self.requested && !self.ready {
            self.ready = true;
            self.last_activity = Some(now);
        }
    }
    pub fn end(&mut self, helper_active: bool) -> bool {
        if helper_active { return false; }
        *self = Self::default();
        true
    }
    pub fn abandoned(&mut self, now: Instant, helper_active: bool) -> bool {
        if helper_active {
            self.begin(now);
            self.last_activity = Some(now);
            return false;
        }
        if self.ready && self.last_activity.is_some_and(|t| now.duration_since(t) >= Duration::from_secs(60)) {
            self.end(false);
            return true;
        }
        false
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn readiness_requires_release_and_repeated_begin_cannot_reset_it() {
        let now=Instant::now();let mut gate=Maintenance::default();
        gate.begin(now);assert!(gate.requested());assert!(!gate.ready());
        gate.released(now);gate.begin(now);assert!(gate.ready());
        assert!(gate.end(false));assert!(!gate.ready());
        gate.released(now);assert!(!gate.ready());
    }
    #[test]
    fn live_flasher_blocks_end_and_watchdog_even_after_ui_restart() {
        let now=Instant::now();let mut gate=Maintenance::default();
        assert!(!gate.abandoned(now,true));assert!(gate.requested());
        gate.released(now);assert!(!gate.end(true));
        assert!(!gate.abandoned(now+Duration::from_secs(3600),true));assert!(gate.ready());
        assert!(!gate.abandoned(now+Duration::from_secs(3659),false));
        assert!(gate.abandoned(now+Duration::from_secs(3660),false));assert!(!gate.requested());
    }
    #[test]
    fn watchdog_starts_after_handles_are_released() {
        let now=Instant::now();let mut gate=Maintenance::default();
        gate.begin(now);assert!(!gate.abandoned(now+Duration::from_secs(90),false));
        gate.released(now+Duration::from_secs(90));
        assert!(!gate.abandoned(now+Duration::from_secs(149),false));
        assert!(gate.abandoned(now+Duration::from_secs(150),false));
    }
}
