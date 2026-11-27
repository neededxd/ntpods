//! User-mode transport to the IF820 audio companion. The child alone owns USB,
//! Bluetooth pairing, AACP initialization and audio; this module carries controls.
use std::collections::{HashMap, VecDeque};
use std::io::{self, BufRead, BufReader, Read, Write};
use std::os::windows::process::CommandExt;
use std::path::PathBuf;
use std::process::{Child, ChildStdin, Command, Stdio};
use std::sync::{mpsc, Arc, Mutex, OnceLock};
use std::sync::atomic::{AtomicBool, AtomicU32, Ordering};
use std::thread;
use std::time::{Duration, Instant};
use serde_json::{json, Value};
use windows_sys::core::GUID;
use windows_sys::Win32::Devices::DeviceAndDriverInstallation::*;
use windows_sys::Win32::Foundation::{CloseHandle, HANDLE, INVALID_HANDLE_VALUE};
use windows_sys::Win32::System::Registry::*;
use windows_sys::Win32::System::Threading::{CreateMutexW, OpenMutexW};

const MAX_PACKET: usize = 4092;
const MAX_LINE: usize = 16384;
const CREATE_NO_WINDOW: u32 = 0x08000000;
const COM_GUID: GUID = GUID { data1: 0x86e0d1e0, data2: 0x8089, data3: 0x11d0, data4: [0x9c,0xe4,0x08,0x00,0x3e,0x30,0x1f,0x73] };

#[derive(Clone, Debug)]
pub struct Ports { pub hci: String, pub audio: String }
fn wide(s: &str) -> Vec<u16> { s.encode_utf16().chain(Some(0)).collect() }
fn error(s: impl Into<String>) -> io::Error { io::Error::new(io::ErrorKind::Other, s.into()) }

/// Enumerate present COM interfaces and join them by their actual USB parent.
pub fn discover() -> Vec<Ports> {
    unsafe {
        let list = SetupDiGetClassDevsW(&COM_GUID, std::ptr::null(), std::ptr::null_mut(), DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
        if list == INVALID_HANDLE_VALUE as isize { return Vec::new(); }
        let mut pairs: HashMap<u32, (Option<String>, Option<String>)> = HashMap::new();
        let mut index = 0;
        loop {
            let mut info: SP_DEVINFO_DATA = std::mem::zeroed();
            info.cbSize = std::mem::size_of::<SP_DEVINFO_DATA>() as u32;
            if SetupDiEnumDeviceInfo(list, index, &mut info) == 0 { break; }
            index += 1;
            let mut id = [0u16; 512];
            if SetupDiGetDeviceInstanceIdW(list, &info, id.as_mut_ptr(), id.len() as u32, std::ptr::null_mut()) == 0 { continue; }
            let id = String::from_utf16_lossy(&id[..id.iter().position(|v| *v == 0).unwrap_or(id.len())]).to_ascii_uppercase();
            let slot = if id.starts_with("USB\\VID_CAFE&PID_4012&MI_00\\") { 0 }
                else if id.starts_with("USB\\VID_CAFE&PID_4012&MI_02\\") { 1 } else { continue; };
            let mut parent = 0;
            if CM_Get_Parent(&mut parent, info.DevInst, 0) != 0 { continue; }
            let key = SetupDiOpenDevRegKey(list, &info, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
            if key == INVALID_HANDLE_VALUE { continue; }
            let mut port = [0u16; 64];
            let mut len = std::mem::size_of_val(&port) as u32;
            let result = RegQueryValueExW(key, wide("PortName").as_ptr(), std::ptr::null_mut(), std::ptr::null_mut(), port.as_mut_ptr() as *mut u8, &mut len);
            RegCloseKey(key);
            if result != 0 { continue; }
            let port = String::from_utf16_lossy(&port[..port.iter().position(|v| *v == 0).unwrap_or(port.len())]);
            if !valid_port(&port) { continue; }
            let pair = pairs.entry(parent).or_default();
            if slot == 0 { pair.0 = Some(port); } else { pair.1 = Some(port); }
        }
        SetupDiDestroyDeviceInfoList(list);
        let mut result: Vec<_> = pairs.into_values().filter_map(|(hci,audio)| Some(Ports { hci: hci?, audio: audio? })).collect();
        result.sort_by(|a,b| a.hci.cmp(&b.hci)); result
    }
}
fn valid_port(p: &str) -> bool { p.starts_with("COM") && p.len() > 3 && p.len() <= 10 && p[3..].bytes().all(|b| b.is_ascii_digit()) }
pub fn available() -> bool {
    static CACHE: OnceLock<Mutex<(Instant, bool)>> = OnceLock::new();
    let mut cache = CACHE.get_or_init(|| Mutex::new((Instant::now()-Duration::from_secs(3), false))).lock().unwrap();
    if cache.0.elapsed() >= Duration::from_secs(2) { *cache = (Instant::now(), !discover().is_empty()); }
    cache.1
}

/// Signals the standalone panel to release its child. Lifetime matches this session.
struct Ownership(HANDLE);
unsafe impl Send for Ownership {}
unsafe impl Sync for Ownership {}
impl Drop for Ownership { fn drop(&mut self) { unsafe { CloseHandle(self.0); } } }
pub fn own_backend(active: bool) -> io::Result<()> {
    static OWNER: OnceLock<Mutex<Option<Ownership>>> = OnceLock::new();
    let mut owner=OWNER.get_or_init(||Mutex::new(None)).lock().unwrap();
    if !active { *owner=None; }
    else if owner.is_none() {
        let h=unsafe {CreateMutexW(std::ptr::null(),0,wide("Local\\NTPodsIF820.Integrated").as_ptr())};
        if h.is_null() {return Err(io::Error::last_os_error());}
        *owner=Some(Ownership(h));
    }
    Ok(())
}

pub fn flasher_active() -> bool {
    let handle=unsafe { OpenMutexW(0x00100000,0,wide("Local\\NTPodsIF820.Flashing").as_ptr()) };
    if handle.is_null() { return false; }
    unsafe { CloseHandle(handle); }
    true
}

#[derive(Clone, Debug)]
pub struct HostStatus { pub value: Value, pub received: Instant }
struct Shared {
    input: Mutex<Option<ChildStdin>>,
    transaction: Mutex<()>,
    ack: Mutex<mpsc::Receiver<Value>>,
    aacp: Mutex<mpsc::Receiver<Vec<u8>>>,
    att: Mutex<mpsc::Receiver<Vec<u8>>>,
    status: Mutex<HostStatus>,
    volume_events: Mutex<VecDeque<crate::if820_volume::VolumeEvent>>,
    alive: AtomicBool,
    failure: Mutex<String>,
    next_id: AtomicU32,
}
fn read_bounded_line(reader: &mut impl BufRead) -> io::Result<Option<Vec<u8>>> {
    let mut line=Vec::new();
    let n=reader.take((MAX_LINE+1) as u64).read_until(b'\n',&mut line)?;
    if n==0 {return Ok(None);}
    if n>MAX_LINE || !line.ends_with(b"\n") {return Err(error("IF820 output line is oversized or incomplete"));}
    Ok(Some(line))
}
fn route_event(read: &Shared, v: Value, aacp_tx: &mpsc::SyncSender<Vec<u8>>, att_tx: &mpsc::SyncSender<Vec<u8>>, ack_tx: &mpsc::SyncSender<Value>) -> bool {
    match v["event"].as_str() {
        Some("status") => *read.status.lock().unwrap()=HostStatus{value:v,received:Instant::now()},
        Some("ack") => {let _=ack_tx.try_send(v);},
        Some("volume") => if let Some(event) = crate::if820_volume::VolumeEvent::parse(&v) {
            let mut queue = read.volume_events.lock().unwrap();
            if queue.len() >= 128 {
                *read.failure.lock().unwrap() = "IF820 volume receive queue overflow".into();
                return false;
            }
            queue.push_back(event);
        },
        Some("error") => *read.failure.lock().unwrap()=v["error"].as_str().unwrap_or("IF820 error").to_owned(),
        Some("packet") => if let Some(bytes)=decode_hex(v["data"].as_str().unwrap_or("")) {
            let tx=match v["channel"].as_str(){Some("aacp")=>aacp_tx,Some("att")=>att_tx,_=>return true};
            if tx.try_send(bytes).is_err(){*read.failure.lock().unwrap()="IF820 control receive queue overflow".into();return false;}
        },
        _=>{}
    }
    true
}
pub struct Session {
    shared: Arc<Shared>,
    child: Mutex<Child>,
    closed: AtomicBool,
}
impl Drop for Session {
    fn drop(&mut self) {
        self.close();
    }
}
fn host_path() -> io::Result<PathBuf> {
    let base = std::env::current_exe()?.parent().ok_or_else(|| error("No executable directory"))?.to_owned();
    let candidates = [base.join("NTPods-IF820.exe"), base.join("if820/NTPods-IF820.exe"), base.join("../if820/dist/NTPods-IF820.exe"), base.join("../../../if820/dist/NTPods-IF820.exe")];
    candidates.into_iter().find(|p| p.is_file()).ok_or_else(|| error("IF820 companion executable is missing"))
}
impl Session {
    pub fn open() -> io::Result<Arc<Self>> {
        let ports = discover();
        if ports.len() != 1 { return Err(error(if ports.is_empty() { "Waiting for the IF820 dongle" } else { "Connect only one IF820 dongle for the integrated app" })); }
        own_backend(true)?;
        // Allow the standalone panel's timer to notice ownership and close its child.
        thread::sleep(Duration::from_millis(1200));
        let mut child = Command::new(host_path()?).args(["--external-controls", "--idle", "--hci-port", &ports[0].hci, "--audio-port", &ports[0].audio])
            .stdin(Stdio::piped()).stdout(Stdio::piped()).stderr(Stdio::null()).creation_flags(CREATE_NO_WINDOW).spawn()?;
        let input = child.stdin.take(); let output = child.stdout.take().ok_or_else(|| error("IF820 stdout unavailable"))?;
        let (aacp_tx,aacp_rx) = mpsc::sync_channel(128);
        let (att_tx,att_rx) = mpsc::sync_channel(64);
        let (ack_tx,ack_rx) = mpsc::sync_channel(32);
        let shared = Arc::new(Shared { input: Mutex::new(input), transaction: Mutex::new(()), ack: Mutex::new(ack_rx), aacp: Mutex::new(aacp_rx), att: Mutex::new(att_rx),
            status: Mutex::new(HostStatus { value: json!({}), received: Instant::now() }), volume_events: Mutex::new(VecDeque::new()), alive: AtomicBool::new(true), failure: Mutex::new(String::new()), next_id: AtomicU32::new(1) });
        let read = shared.clone();
        thread::spawn(move || {
            let mut reader = BufReader::new(output);
            let mut last_status = String::new();
            loop {
                let Ok(Some(line))=read_bounded_line(&mut reader) else {break;};
                let Ok(line) = std::str::from_utf8(&line) else { continue; };
                let Some(json) = line.strip_prefix("@NTPODS ") else { continue; };
                let Ok(v) = serde_json::from_str::<Value>(json) else { continue; };
                if v["event"] == "diagnostic" {
                    if let Some(message) = v["message"].as_str() { crate::diagnostics::record(message); }
                } else if v["event"] == "status" {
                    // Record transport transitions only: no addresses, sensor
                    // values, raw packets or audio enter this diagnostic line.
                    let status = format!("IF820: radio={} connected={} aacp={} usb_playback={} bt_streaming={} bt_volume={} volume_sync={} mic={} usb_audio={} control_drops={}",
                        v["hci_ready"], v["connected"], v["aacp"], v["playback"], v["bt_streaming"], v["bt_volume"], v["volume_sync"], v["mic"], v["audio_bridge"], v["control_drops"]);
                    if status != last_status { crate::log(&status); crate::diagnostics::record(&status); last_status = status; }
                } else if v["event"] == "error" {
                    let message = format!("IF820 companion error: {}", v["error"].as_str().unwrap_or("unspecified"));
                    crate::log(&message); crate::diagnostics::record(&message);
                }
                if !route_event(&read,v,&aacp_tx,&att_tx,&ack_tx){break;}
            }
            read.alive.store(false, Ordering::Relaxed);
        });
        Ok(Arc::new(Self { shared, child: Mutex::new(child), closed: AtomicBool::new(false) }))
    }
    pub fn close(&self) {
        if self.closed.swap(true,Ordering::SeqCst) {return;}
        self.shared.alive.store(false,Ordering::Relaxed);
        if let Some(mut input)=self.shared.input.lock().unwrap().take() {let _=input.write_all(b"{\"cmd\":\"quit\"}\n");let _=input.flush();}
        let mut child=self.child.lock().unwrap();
        let deadline=Instant::now()+Duration::from_secs(3);
        while Instant::now()<deadline {if child.try_wait().ok().flatten().is_some(){return;}thread::sleep(Duration::from_millis(40));}
        let _=child.kill();let _=child.wait();
    }
    pub fn command(&self, mut value: Value) -> io::Result<()> {
        let _serial = self.shared.transaction.lock().unwrap();
        if !self.alive() { return Err(error(self.failure())); }
        value["id"] = self.shared.next_id.fetch_add(1, Ordering::Relaxed).into();
        let ack = self.shared.ack.lock().unwrap();
        while ack.try_recv().is_ok() {}
        {
            let mut input = self.shared.input.lock().unwrap();
            let stdin = input.as_mut().ok_or_else(|| error("IF820 child stopped"))?;
            serde_json::to_writer(&mut *stdin, &value)?; stdin.write_all(b"\n")?; stdin.flush()?;
        }
        let deadline = Instant::now()+Duration::from_secs(3);
        while let Some(left) = deadline.checked_duration_since(Instant::now()) {
            let response = ack.recv_timeout(left).map_err(|_| error("IF820 command acknowledgement timed out"))?;
            if !ack_matches(&response,&value) {continue;}
            return if response["ok"] == true { Ok(()) } else { Err(error(response["error"].as_str().unwrap_or("IF820 rejected command"))) };
        }
        Err(error("IF820 command acknowledgement timed out"))
    }
    pub fn send(&self, channel: &str, bytes: &[u8]) -> io::Result<()> {
        if bytes.is_empty() || bytes.len()>MAX_PACKET { return Err(error("Invalid control packet length")); }
        self.command(json!({"cmd":"raw_send","channel":channel,"data":encode_hex(bytes)}))
    }
    pub fn recv(&self, channel: &str, timeout: u32, buf: &mut [u8]) -> io::Result<usize> {
        let rx = if channel=="att" { &self.shared.att } else { &self.shared.aacp };
        match rx.lock().unwrap().recv_timeout(Duration::from_millis(timeout as u64)) {
            Ok(bytes) if bytes.len()<=buf.len() => { buf[..bytes.len()].copy_from_slice(&bytes); Ok(bytes.len()) },
            Ok(_) => Err(error("Control receive buffer too small")),
            Err(mpsc::RecvTimeoutError::Timeout) if self.alive() => Ok(0),
            Err(_) => Err(error(self.failure())),
        }
    }
    pub fn alive(&self) -> bool { self.shared.alive.load(Ordering::Relaxed) }
    pub fn failure(&self) -> String { let s=self.shared.failure.lock().unwrap(); if s.is_empty() { "IF820 disconnected".into() } else { s.clone() } }
    pub fn snapshot(&self) -> HostStatus { self.shared.status.lock().unwrap().clone() }
    pub fn take_volume_events(&self) -> Vec<crate::if820_volume::VolumeEvent> {
        self.shared.volume_events.lock().unwrap().drain(..).collect()
    }
    pub fn flush_controls(&self) {
        while self.shared.aacp.lock().unwrap().try_recv().is_ok() {}
        while self.shared.att.lock().unwrap().try_recv().is_ok() {}
        self.shared.volume_events.lock().unwrap().clear();
    }
    pub fn status(&self) -> io::Result<u32> {
        let s=self.snapshot(); if !self.alive() || s.received.elapsed()>Duration::from_secs(5) { return Err(error(self.failure())); }
        if s.value["control_drops"].as_u64().unwrap_or(0)>0 {return Err(error("IF820 control output overflow"));}
        Ok(if s.value["aacp"]==true { 2 } else { 0 })
    }
    pub fn connect(&self) -> io::Result<bool> {
        let deadline=Instant::now()+Duration::from_secs(30);
        while Instant::now()<deadline { if !self.alive() { return Err(error(self.failure())); } if matches!(self.status(),Ok(2)) { return Ok(true); } thread::sleep(Duration::from_millis(100)); }
        Ok(false)
    }
}
fn encode_hex(bytes: &[u8]) -> String { bytes.iter().map(|b|format!("{b:02x}")).collect() }
fn ack_matches(response:&Value,request:&Value)->bool {response["event"]=="ack" && response["cmd"]==request["cmd"] && response["id"].as_u64().is_some() && response["id"]==request["id"]}
fn decode_hex(s: &str) -> Option<Vec<u8>> {
    if s.is_empty() || s.len()>MAX_PACKET*2 || s.len()%2!=0 || !s.is_ascii() { return None; }
    s.as_bytes().chunks_exact(2).map(|c| Some((char::from(c[0]).to_digit(16)?*16+char::from(c[1]).to_digit(16)?) as u8)).collect()
}
pub fn address(v: &Value, key: &str) -> Option<u64> {
    let raw=v[key].as_str()?.replace(':',"");
    if raw.len()!=12 || !raw.bytes().all(|b|b.is_ascii_hexdigit()) { return None; }
    u64::from_str_radix(&raw,16).ok()
}
#[cfg(test)] mod tests {
    use super::*;
    #[test] fn bounded_hex_and_address() {
        assert_eq!(decode_hex("0400ff"),Some(vec![4,0,255]));
        for invalid in ["", "0", "xx", "é"] { assert!(decode_hex(invalid).is_none()); }
        assert!(decode_hex(&"00".repeat(MAX_PACKET+1)).is_none());
        assert_eq!(decode_hex(&encode_hex(&[1,128,255])),Some(vec![1,128,255]));
        assert_eq!(address(&json!({"peer_address":"02:00:00:12:34:56"}),"peer_address"),Some(0x020000123456));
        assert!(address(&json!({"peer_address":"invalid"}),"peer_address").is_none());
        assert!(valid_port("COM10")); assert!(!valid_port("COM10;anything"));
    }
    #[test] fn bounded_lines_and_late_ack() {
        let mut good=io::Cursor::new(b"first\nsecond\n".to_vec());
        assert_eq!(read_bounded_line(&mut good).unwrap().unwrap(),b"first\n");
        assert_eq!(read_bounded_line(&mut good).unwrap().unwrap(),b"second\n");
        assert!(read_bounded_line(&mut good).unwrap().is_none());
        assert!(read_bounded_line(&mut io::Cursor::new(vec![b'x';MAX_LINE+999])).is_err());
        assert!(read_bounded_line(&mut io::Cursor::new(b"truncated".to_vec())).is_err());
        let req=json!({"cmd":"raw_send","id":9});
        assert!(ack_matches(&json!({"event":"ack","cmd":"raw_send","id":9,"ok":true}),&req));
        assert!(!ack_matches(&json!({"event":"ack","cmd":"raw_send","id":8,"ok":true}),&req));
        assert!(!ack_matches(&json!({"event":"ack","cmd":"mic_mode","id":9,"ok":true}),&req));
    }
    #[test] fn early_packets_are_buffered_and_channels_are_separate() {
        let (at,ar)=mpsc::sync_channel(2);let (tt,tr)=mpsc::sync_channel(2);let (kt,kr)=mpsc::sync_channel(2);
        let shared=Shared{input:Mutex::new(None),transaction:Mutex::new(()),ack:Mutex::new(kr),aacp:Mutex::new(ar),att:Mutex::new(tr),status:Mutex::new(HostStatus{value:json!({}),received:Instant::now()}),volume_events:Mutex::new(VecDeque::new()),alive:AtomicBool::new(true),failure:Mutex::new(String::new()),next_id:AtomicU32::new(1)};
        assert!(route_event(&shared,json!({"event":"packet","channel":"aacp","data":"0400040004"}),&at,&tt,&kt));
        assert!(route_event(&shared,json!({"event":"packet","channel":"att","data":"0b1234"}),&at,&tt,&kt));
        assert!(route_event(&shared,json!({"event":"status","aacp":true}),&at,&tt,&kt));
        assert_eq!(shared.aacp.lock().unwrap().try_recv().unwrap(),[4,0,4,0,4]);
        assert_eq!(shared.att.lock().unwrap().try_recv().unwrap(),[11,18,52]);
        assert_eq!(shared.status.lock().unwrap().value["aacp"],true);
        for _ in 0..2 {assert!(route_event(&shared,json!({"event":"packet","channel":"aacp","data":"00"}),&at,&tt,&kt));}
        assert!(!route_event(&shared,json!({"event":"packet","channel":"aacp","data":"00"}),&at,&tt,&kt));
        assert!(shared.failure.lock().unwrap().contains("overflow"));
    }
}
