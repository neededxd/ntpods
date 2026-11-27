//! Clock-driven HR recovery and a single-worker gate, independent of Bluetooth.
use std::time::{Duration, Instant};

pub const STALE_AFTER: Duration = Duration::from_secs(5);
pub const RECOVER_AFTER: Duration = Duration::from_secs(12);

/// Call under one mutex. Finishing a worker and accepting a new request cannot
/// race: either the existing worker consumes pending work or a new one starts.
#[derive(Default)]
pub struct RetryGate {
    generation: u64,
    worker_active: bool,
    pending: bool,
}

impl RetryGate {
    pub fn request(&mut self) -> bool {
        self.generation = self.generation.wrapping_add(1);
        self.pending = true;
        if self.worker_active { false } else { self.worker_active = true; true }
    }
    pub fn cancel(&mut self) {
        self.generation = self.generation.wrapping_add(1);
        self.pending = false;
    }
    pub fn next_generation(&mut self) -> Option<u64> {
        if self.pending {
            self.pending = false;
            Some(self.generation)
        } else {
            self.worker_active = false;
            None
        }
    }
    pub fn is_current(&self, generation: u64) -> bool { self.generation == generation }
    pub fn generation(&self) -> u64 { self.generation }
    pub fn worker_active(&self) -> bool { self.worker_active }
}

/// A valid sample arms exactly one bounded recovery campaign after a stall.
/// Failed startup attempts alone must never arm endless background campaigns.
#[derive(Default)]
pub struct ReadingWatchdog {
    generation: u64,
    sample_at: Option<Instant>,
    recovery_armed: bool,
}

impl ReadingWatchdog {
    pub fn synchronize(&mut self, generation: u64) -> bool {
        if self.generation == generation { return false; }
        self.generation = generation;
        self.sample_at = None;
        self.recovery_armed = false;
        true
    }
    pub fn sample(&mut self, now: Instant) {
        self.sample_at = Some(now);
        self.recovery_armed = true;
    }
    pub fn age(&self, now: Instant) -> Option<Duration> {
        self.sample_at.map(|at| now.saturating_duration_since(at))
    }
    pub fn take_recovery(&mut self, now: Instant) -> bool {
        if self.recovery_armed && self.age(now).is_some_and(|age| age >= RECOVER_AFTER) {
            self.recovery_armed = false;
            true
        } else { false }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn reconnect_request_is_consumed_by_old_worker_without_lost_wakeup() {
        let mut gate = RetryGate::default();
        assert!(gate.request());
        let old = gate.next_generation().unwrap();
        gate.cancel();
        assert!(!gate.is_current(old));
        assert!(!gate.request()); // A worker is still unwinding the old session.
        let new = gate.next_generation().unwrap();
        assert_ne!(old, new);
        assert!(gate.is_current(new));
        assert!(gate.next_generation().is_none());
        assert!(!gate.worker_active());
    }

    #[test]
    fn request_after_worker_exit_starts_a_new_worker() {
        let mut gate = RetryGate::default();
        assert!(gate.request());
        assert!(gate.next_generation().is_some());
        assert!(gate.next_generation().is_none());
        assert!(gate.request());
        assert!(gate.next_generation().is_some());
    }

    #[test]
    fn cancellation_discards_pending_work_and_invalidates_old_sends() {
        let mut gate = RetryGate::default();
        assert!(gate.request());
        let generation = gate.next_generation().unwrap();
        assert!(!gate.request());
        gate.cancel();
        assert!(!gate.is_current(generation));
        assert!(gate.next_generation().is_none());
    }

    #[test]
    fn silence_recovers_once_per_successful_stream_not_forever() {
        let now = Instant::now();
        let mut readings = ReadingWatchdog::default();
        assert!(!readings.take_recovery(now + Duration::from_secs(60)));
        readings.sample(now);
        assert_eq!(readings.age(now + STALE_AFTER), Some(STALE_AFTER));
        assert!(!readings.take_recovery(now + RECOVER_AFTER - Duration::from_millis(1)));
        assert!(readings.take_recovery(now + RECOVER_AFTER));
        assert!(!readings.take_recovery(now + Duration::from_secs(600)));
        readings.sample(now + Duration::from_secs(601));
        assert!(readings.take_recovery(now + Duration::from_secs(613)));
    }

    #[test]
    fn off_on_or_reconnect_drops_old_reading_and_stall_deadline() {
        let now = Instant::now();
        let mut readings = ReadingWatchdog::default();
        readings.synchronize(1);
        readings.sample(now);
        assert!(!readings.synchronize(1));
        assert!(readings.synchronize(2));
        assert_eq!(readings.age(now + RECOVER_AFTER), None);
        assert!(!readings.take_recovery(now + RECOVER_AFTER));
    }
}
