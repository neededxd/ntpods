//! Main-app IF820 intent and readable connection state. Host authentication
//! failures are healthy paused sessions, not a reason to restart the controller.
use serde_json::Value;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Action { Connect, Repair, Pair, PairReady, PairNew, PairNewReady, Stop }

#[derive(Default)]
pub struct Requests { pending: Option<Action> }
impl Requests {
    pub fn set(&mut self, action: Action) { self.pending = Some(action); }
    pub fn take(&mut self) -> Option<Action> { self.pending.take() }
    pub fn pending(&self) -> bool { self.pending.is_some() }
    pub fn connected_noop(&mut self) {
        if self.pending == Some(Action::Connect) { self.pending = None; }
    }
    pub fn pairing(&self) -> bool { matches!(self.pending, Some(Action::Pair | Action::PairReady | Action::PairNew | Action::PairNewReady)) }
}

pub fn status(host: &Value, requested: bool) -> &'static str {
    if host["pairing_timed_out"] == true {
        "Pairing timed out. Open the AirPods case, enable pairing mode, then choose Pair AirPods."
    } else if host["retry_blocked"] == true {
        match host["auth_error"].as_u64() {
            Some(0x17) => "AirPods blocked repeated attempts. Wait one minute, then reconnect or choose Pair AirPods.",
            Some(0x18) => "AirPods did not allow pairing. Put them in the open case with the light flashing white, then choose Pair AirPods.",
            _ => "AirPods rejected authentication. Automatic retries paused. Choose Pair AirPods to replace the saved pairing.",
        }
    } else if host["pairing"] == true {
        "Pairing AirPods. Keep the case open with the light flashing white."
    } else if !requested {
        "Stopped. Choose Connect or Pair AirPods."
    } else if host["hci_ready"] != true {
        "Starting the IF820 Bluetooth controller"
    } else if host["aacp"] == true {
        "IF820 connected · USB audio"
    } else if host["connected"] == true {
        "Audio connected; starting AirPods controls. Choose Repair if this does not complete."
    } else {
        "Connecting to AirPods. Choose Stop to pause retries."
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;
    #[test]
    fn newest_user_intent_wins_without_replaying_old_pair_or_repair() {
        let mut requests = Requests::default();
        requests.set(Action::Repair);
        requests.set(Action::Pair);
        assert!(requests.pairing());
        requests.set(Action::Stop);
        assert_eq!(requests.take(), Some(Action::Stop));
        assert!(!requests.pending());
        requests.set(Action::Pair);
        assert_eq!(requests.take(), Some(Action::Pair));
        assert_eq!(requests.take(), None);
        requests.set(Action::Connect);
        requests.connected_noop();
        assert!(!requests.pending());
        for action in [Action::Pair, Action::PairReady, Action::PairNew, Action::PairNewReady, Action::Repair, Action::Stop] {
            requests.set(action);
            requests.connected_noop();
            assert_eq!(requests.take(), Some(action));
        }
    }
    #[test]
    fn security_and_pairing_statuses_are_not_hidden_by_old_connected_flags() {
        assert!(status(&json!({"aacp":true,"retry_blocked":true,"auth_error":23}),true).contains("Wait one minute"));
        assert!(status(&json!({"aacp":true,"pairing":true}),true).starts_with("Pairing"));
        assert!(status(&json!({"retry_blocked":true,"auth_error":5}),true).contains("rejected authentication"));
        assert!(status(&json!({"pairing_timed_out":true,"retry_blocked":true}),true).starts_with("Pairing timed out"));
        assert!(status(&json!({"hci_ready":true}),false).starts_with("Stopped"));
        assert!(status(&json!({"hci_ready":true,"aacp":true}),true).contains("connected"));
    }
}
