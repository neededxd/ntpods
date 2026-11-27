//! Conversational Awareness volume ownership, independent of Windows audio.
#[derive(Default)]
pub struct DuckState {
    cycle: bool,
    suppressed: bool,
    original: Option<u8>,
    applied: Option<u8>,
}

impl DuckState {
    pub fn active(&self) -> bool { self.cycle }

    /// A manual adjustment owns the remainder of this conversation. Repeated
    /// START/REDUCE messages must not undo it or restore an obsolete original.
    pub fn user_override(&mut self) -> bool {
        if !self.cycle { return false; }
        self.suppressed = true;
        self.original = None;
        self.applied = None;
        true
    }

    pub fn on_status(&mut self, status: u8, current: Option<u8>) -> Option<u8> {
        if matches!(status, 4 | 6 | 7) { return self.restore(current); }
        if !matches!(status, 1 | 2 | 3) { return None; }
        let owned = self.applied.or(self.original);
        if self.cycle && owned.is_some() && current.is_some() && current != owned {
            self.user_override(); // A Windows slider or another app changed it.
        }
        if status == 1 && !self.cycle {
            self.cycle = true;
            self.original = current;
        }
        if !self.cycle || self.suppressed { return None; }
        let original = self.original?;
        let current = current?;
        let target = match status {
            1 => original.min(current).min(25), // Duplicate START never raises REDUCE.
            2 => original.min(15),
            3 => original.min(25),
            _ => return None,
        };
        if target == current { return None; }
        self.applied = Some(target);
        Some(target)
    }

    /// Only undo a level still owned by this cycle. Clear state even if the
    /// endpoint disappeared, its level changed externally, or the user opted out.
    pub fn restore(&mut self, current: Option<u8>) -> Option<u8> {
        let target = if self.cycle && !self.suppressed && self.applied.is_some()
            && current == self.applied { self.original.filter(|value| Some(*value) != current) }
            else { None };
        *self = Self::default();
        target
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn normal_conversation_restores_only_the_original_owned_level() {
        let mut duck = DuckState::default();
        assert_eq!(duck.on_status(1, Some(80)), Some(25));
        assert_eq!(duck.on_status(2, Some(25)), Some(15));
        assert_eq!(duck.on_status(1, Some(15)), None);
        assert_eq!(duck.on_status(3, Some(15)), Some(25));
        assert_eq!(duck.on_status(4, Some(25)), Some(80));
        assert!(!duck.active());
        assert_eq!(duck.on_status(4, Some(80)), None);
    }

    #[test]
    fn manual_slider_cancels_stale_restore_and_suppresses_repeated_start() {
        let mut duck = DuckState::default();
        assert_eq!(duck.on_status(1, Some(100)), Some(25));
        assert!(duck.user_override()); // User selects 60% in NTPods.
        for status in [1, 2, 3, 1] { assert_eq!(duck.on_status(status, Some(60)), None); }
        assert_eq!(duck.on_status(7, Some(60)), None);
        assert_eq!(duck.on_status(1, Some(60)), Some(25));
        assert_eq!(duck.on_status(6, Some(25)), Some(60));
    }

    #[test]
    fn external_volume_change_wins_both_mid_cycle_and_at_restore() {
        let mut duck = DuckState::default();
        assert_eq!(duck.on_status(1, Some(80)), Some(25));
        assert_eq!(duck.on_status(2, Some(40)), None);
        assert_eq!(duck.on_status(1, Some(40)), None);
        assert_eq!(duck.on_status(4, Some(40)), None);
        assert_eq!(duck.on_status(1, Some(70)), Some(25));
        assert_eq!(duck.restore(Some(60)), None);
        assert!(!duck.active());
    }

    #[test]
    fn mic_start_off_or_disconnect_restores_and_clears_pending_cycle() {
        let mut duck = DuckState::default();
        assert_eq!(duck.on_status(1, Some(65)), Some(25));
        assert_eq!(duck.restore(Some(25)), Some(65));
        assert_eq!(duck.on_status(2, Some(65)), None);
        assert_eq!(duck.on_status(7, Some(65)), None);
        assert_eq!(duck.on_status(1, Some(40)), Some(25));
        assert_eq!(duck.restore(Some(25)), Some(40)); // No old 65% survives teardown.
    }

    #[test]
    fn quiet_or_unreadable_endpoint_is_not_raised_or_restored_on_a_guess() {
        let mut duck = DuckState::default();
        assert_eq!(duck.on_status(1, Some(10)), None);
        assert_eq!(duck.on_status(2, Some(10)), None);
        assert_eq!(duck.restore(Some(10)), None);
        assert_eq!(duck.on_status(1, None), None);
        assert_eq!(duck.restore(None), None);
        assert_eq!(duck.on_status(1, Some(60)), Some(25));
        assert_eq!(duck.restore(None), None); // disconnected endpoint
        assert!(!duck.active());
    }

    #[test]
    fn external_adjustment_also_wins_when_quiet_start_required_no_write() {
        let mut duck = DuckState::default();
        assert_eq!(duck.on_status(1, Some(10)), None);
        assert_eq!(duck.on_status(2, Some(60)), None);
        assert_eq!(duck.on_status(1, Some(60)), None);
        assert_eq!(duck.on_status(4, Some(60)), None);
    }
}
