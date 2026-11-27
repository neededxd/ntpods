//! Opt-in VRChat chatbox publishing. This runs on its own daemon worker; no
//! Bluetooth, audio, history, or UI thread performs network I/O.
//! https://wiki.vrchat.com/wiki/OSC documents /chatbox/input (string, bool, bool).

use ntpods_ipc::Snapshot;
use std::io;
use std::net::{SocketAddrV4, Ipv4Addr, UdpSocket};
use std::time::{Duration, Instant};

pub const UPDATE_INTERVAL: Duration = Duration::from_secs(2);
const STALE_AFTER: Duration = Duration::from_secs(5);
pub const VRCHAT: SocketAddrV4 = SocketAddrV4::new(Ipv4Addr::LOCALHOST, 9000);

fn osc_string(packet: &mut Vec<u8>, text: &str) {
    packet.extend_from_slice(text.as_bytes());
    packet.push(0);
    while packet.len() % 4 != 0 { packet.push(0); }
}

fn message(bpm: u16) -> Vec<u8> {
    let mut packet = Vec::with_capacity(36);
    osc_string(&mut packet, "/chatbox/input");
    // Immediate display, notification sound off. OSC boolean tags have no payload.
    osc_string(&mut packet, ",sTF");
    osc_string(&mut packet, &format!("♥ {bpm} bpm"));
    packet
}

/// Bound lazily, so disabled sharing does not even open a socket. Nonblocking
/// loopback datagrams cannot wait for VRChat or interfere with the audio worker.
pub struct Transport { socket: Option<UdpSocket>, target: SocketAddrV4 }
impl Transport {
    pub fn new(target: SocketAddrV4) -> Self { Self { socket: None, target } }
    pub fn send(&mut self, packet: &[u8]) -> io::Result<()> {
        if self.socket.is_none() {
            let socket = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0))?;
            socket.set_nonblocking(true)?;
            self.socket = Some(socket);
        }
        match self.socket.as_ref().unwrap().send_to(packet, self.target) {
            Ok(n) if n == packet.len() => Ok(()),
            Ok(_) => Err(io::Error::new(io::ErrorKind::WriteZero, "Incomplete OSC datagram")),
            Err(error) => { self.socket = None; Err(error) }
        }
    }
}

#[derive(Default)]
pub struct Publisher {
    // Set only by the validated live decoder. Snapshot polling cannot refresh
    // this timestamp, so a stalled receiver cannot broadcast a frozen reading.
    sample: Option<(u16, Instant)>,
    last_attempt: Option<Instant>,
    failed: bool,
}
impl Publisher {
    pub fn record_sample(&mut self, bpm: u16, now: Instant) {
        self.sample = (30..=220).contains(&bpm).then_some((bpm, now));
    }

    /// Caller holds the snapshot lock until this returns. Turning sharing off
    /// uses the same lock, so no queued send can race past that acknowledgement.
    /// There is no backlog; each attempt uses only the newest fresh sample.
    pub fn poll(&mut self, state: &Snapshot, now: Instant,
                mut send: impl FnMut(&[u8]) -> io::Result<()>) -> &'static str {
        if !state.heart_rate_osc_enabled { return "disabled"; }
        if !state.heart_rate_enabled { return "waiting_for_monitoring"; }
        let sample = self.sample.filter(|(bpm, at)|
            state.connected && !state.link_stale && state.heart_rate_state == "streaming"
                && state.heart_rate == Some(*bpm) && (0..5000).contains(&state.heart_rate_age_ms)
                && now.saturating_duration_since(*at) < STALE_AFTER);
        let Some((bpm, _)) = sample else { return "waiting_for_reading"; };
        if self.last_attempt.map_or(true, |at| now.saturating_duration_since(at) >= UPDATE_INTERVAL) {
            // Retain pacing across toggles, failures and reconnects; never burst.
            self.last_attempt = Some(now);
            self.failed = send(&message(bpm)).is_err();
        }
        if self.failed { "error" } else { "sending" }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn live() -> Snapshot {
        Snapshot { connected: true, heart_rate_enabled: true, heart_rate_osc_enabled: true,
            heart_rate: Some(112), heart_rate_state: "streaming".into(), heart_rate_age_ms: 0,
            ..Default::default() }
    }

    #[test]
    fn osc_packet_matches_chatbox_contract_and_reaches_loopback() {
        let expected = b"/chatbox/input\0\0,sTF\0\0\0\0\xe2\x99\xa5 112 bpm\0";
        assert_eq!(message(112), expected);
        assert_eq!(message(30).len() % 4, 0);
        let listener = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
        listener.set_read_timeout(Some(Duration::from_secs(1))).unwrap();
        let std::net::SocketAddr::V4(target) = listener.local_addr().unwrap() else { panic!() };
        let mut transport = Transport::new(target);
        let now = Instant::now();
        let mut publisher = Publisher::default();
        publisher.record_sample(112, now);
        assert_eq!(publisher.poll(&live(), now, |p| transport.send(p)), "sending");
        let mut buffer = [0; 128];
        let (len, peer) = listener.recv_from(&mut buffer).unwrap();
        assert!(peer.ip().is_loopback());
        assert_eq!(&buffer[..len], expected);
    }

    #[test]
    fn disabled_monitoring_disconnect_and_stale_samples_never_send() {
        let now = Instant::now();
        let mut publisher = Publisher::default();
        publisher.record_sample(112, now);
        let no_send = |_: &[u8]| -> io::Result<()> { panic!("Must not broadcast") };
        assert_eq!(publisher.poll(&Snapshot::default(), now, no_send), "disabled");
        for state in [Snapshot { heart_rate_osc_enabled: false, ..live() },
            Snapshot { heart_rate_enabled: false, ..live() },
            Snapshot { connected: false, ..live() }, Snapshot { link_stale: true, ..live() },
            Snapshot { heart_rate_state: "warming_up".into(), ..live() },
            Snapshot { heart_rate_age_ms: -1, ..live() }, Snapshot { heart_rate_age_ms: 5000, ..live() },
            Snapshot { heart_rate: None, ..live() }, Snapshot { heart_rate: Some(113), ..live() }] {
            publisher.poll(&state, now, no_send);
        }
        // Even an unchanged snapshot claiming age zero expires by receipt time.
        assert_eq!(publisher.poll(&live(), now + STALE_AFTER, no_send), "waiting_for_reading");
        for bpm in [0, 29, 221, u16::MAX] {
            publisher.record_sample(bpm, now);
            publisher.poll(&Snapshot { heart_rate: Some(bpm), ..live() }, now, no_send);
        }
    }

    #[test]
    fn coalesces_latest_refreshes_unchanged_and_never_catches_up() {
        let now = Instant::now();
        let mut publisher = Publisher::default();
        let mut sent = Vec::new();
        publisher.record_sample(112, now);
        publisher.poll(&live(), now, |p| { sent.push(p.to_vec()); Ok(()) });
        for ms in [100, 900, 1999] {
            publisher.record_sample(113, now + Duration::from_millis(ms));
            publisher.poll(&Snapshot { heart_rate: Some(113), ..live() }, now + Duration::from_millis(ms),
                |_| panic!("Rate limit"));
        }
        let later = now + Duration::from_secs(20);
        publisher.record_sample(114, later);
        let state = Snapshot { heart_rate: Some(114), ..live() };
        publisher.poll(&state, later, |p| { sent.push(p.to_vec()); Ok(()) });
        publisher.poll(&state, later, |_| panic!("No catch-up burst"));
        publisher.poll(&state, later + UPDATE_INTERVAL, |p| { sent.push(p.to_vec()); Ok(()) });
        assert_eq!(sent, vec![message(112), message(114), message(114)]);
    }

    #[test]
    fn failures_and_toggle_cycles_preserve_pacing_then_recover() {
        let now = Instant::now();
        let mut publisher = Publisher::default();
        publisher.record_sample(112, now);
        assert_eq!(publisher.poll(&live(), now, |_| Err(io::ErrorKind::WouldBlock.into())), "error");
        publisher.poll(&Snapshot { heart_rate_osc_enabled: false, ..live() }, now, |_| panic!());
        assert_eq!(publisher.poll(&live(), now + Duration::from_secs(1), |_| panic!()), "error");
        assert_eq!(publisher.poll(&live(), now + UPDATE_INTERVAL, |_| Ok(())), "sending");
    }
}
