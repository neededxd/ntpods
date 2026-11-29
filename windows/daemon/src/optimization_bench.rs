//! Opt-in CPU benchmarks of production protocol functions. No device/pipe I/O.
//! See docs/if820/RUST-OPTIMIZATION.md for comparison procedure and limitations.

use crate::{aap, if820, if820_control};
use ntpods_ipc::{self as ipc, Command, Event, Snapshot};
use std::hint::black_box;
use std::time::Instant;

fn measure(name: &str, iterations: usize, mut operation: impl FnMut(usize)) {
    // Warm code and allocator before timing. Neither startup nor fixture setup
    // contributes to the reported elapsed time.
    for i in 0..iterations {
        operation(black_box(i));
    }
    for sample in 0..11 {
        let start = Instant::now();
        for i in 0..iterations {
            operation(black_box(i));
        }
        let nanos = start.elapsed().as_nanos();
        println!("BENCH,{name},{sample},{iterations},{nanos}");
    }
}

#[test]
#[ignore = "manual release-profile comparison; no timing assertions"]
fn protocol_cpu() {
    assert!(!cfg!(debug_assertions), "run this benchmark with --release");

    // Synthetic valid packets and addresses, not personal device captures.
    let batteries = [
        [4, 0, 4, 0, 4, 0, 3, 4, 0, 82, 2, 0, 2, 0, 79, 2, 0, 8, 0, 65, 1, 0],
        [4, 0, 4, 0, 4, 0, 3, 4, 0, 99, 5, 0, 2, 0, 97, 5, 0, 8, 0, 43, 2, 0],
    ];
    let connected = [4, 0, 4, 0, 0x2e, 0, 1, 0x22, 2,
        2, 0, 0, 0x12, 0x34, 0x56, 2, 6, 2, 0, 0, 0x65, 0x43, 0x21, 1, 0];
    assert_eq!(aap::parse_battery(&batteries[0]).unwrap().left, Some(82));
    assert_eq!(aap::parse_connected_devices(&connected).unwrap().len(), 2);
    assert_eq!(aap::parse_control_value(&aap::control_command(0x0d, 2), 0x0d), Some(2));
    measure("aap_control_and_packets", 1_000_000, |i| {
        black_box(aap::parse_battery(black_box(&batteries[i % batteries.len()])));
        black_box(aap::parse_connected_devices(black_box(&connected)));
        let command = aap::control_command(black_box(0x0d), black_box((i % 4 + 1) as u8));
        black_box(aap::parse_control_value(black_box(&command), black_box(0x0d)));
        black_box(crate::frame(black_box(&command)));
    });

    let statuses = [
        r#"{"event":"status","hci_ready":true,"connected":true,"aacp":true,"pairing":false,"retry_blocked":false,"peer_address":"02:00:00:12:34:56","volume":77,"mic_gain_db":6}"#,
        r#"{"event":"status","hci_ready":true,"connected":false,"aacp":false,"pairing":true,"retry_blocked":false,"peer_address":"02:00:00:65:43:21","volume":51,"mic_gain_db":0}"#,
        r#"{"event":"status","hci_ready":true,"connected":false,"aacp":false,"pairing":false,"retry_blocked":true,"auth_error":23,"peer_address":"02:00:00:12:34:56","volume":77,"mic_gain_db":6}"#,
        r#"{"event":"status","hci_ready":false,"connected":false,"aacp":false,"pairing":false,"retry_blocked":false,"peer_address":"02:00:00:65:43:21","volume":51,"mic_gain_db":0}"#,
    ];
    let first: serde_json::Value = serde_json::from_str(statuses[0]).unwrap();
    assert_eq!(if820::address(&first, "peer_address"), Some(0x020000123456));
    assert!(if820_control::status(&first, true).contains("connected"));
    measure("if820_status", 200_000, |i| {
        let host: serde_json::Value = serde_json::from_str(black_box(statuses[i % statuses.len()])).unwrap();
        black_box(if820_control::status(black_box(&host), black_box(i % 5 != 0)));
        black_box(if820::address(black_box(&host), black_box("peer_address")));
    });

    let event = Event::State(Snapshot {
        connection_transport: "if820".into(),
        transport_status: if820_control::status(&first, true).into(),
        if820_available: true, auto_connect: true, connected: true,
        dev_name: "Benchmark AirPods".into(),
        battery: ipc::Battery { left: Some(82), right: Some(79), case: Some(65), ..Default::default() },
        anc: 2, mic_available: true, auto_mode: true, volume: 61,
        hardware_volume: Some(77), hardware_volume_sync: "synced".into(),
        mic_gain_db: Some(6), model: "A3063".into(), firmware: "9B123".into(),
        multipoint: vec![ipc::ConnectedDevice {
            address: "02:00:00:12:34:56".into(), is_this_pc: true,
            name: "Benchmark PC".into(), kind: "pc".into(),
        }],
        ..Default::default()
    });
    let commands = [
        "{\"cmd\":\"set_anc\",\"mode\":2}\n",
        "{\"cmd\":\"set_mic_gain\",\"db\":6}\n",
        "{\"cmd\":\"set_volume\",\"percent\":61}\n",
        "{\"cmd\":\"set_feature\",\"feature\":40,\"on\":true}\n",
    ];
    assert!(matches!(ipc::from_line::<Event>(&ipc::to_line(&event)), Some(Event::State(_))));
    for command in commands { assert!(ipc::from_line::<Command>(command).is_some()); }
    measure("ipc_state_and_command", 100_000, |i| {
        black_box(ipc::to_line(black_box(&event)));
        black_box(ipc::from_line::<Command>(black_box(commands[i % commands.len()])));
    });
}
