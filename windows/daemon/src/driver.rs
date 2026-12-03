//! Bridge to the NTPodsAAP kernel driver. Cloneable + thread-safe so the
//! background receive loop and the tray's ANC-send can share one handle.

use std::ffi::c_void;
use std::io;
use std::ptr;
use std::sync::Arc;

use windows_sys::Win32::Devices::DeviceAndDriverInstallation::{
    DIGCF_DEVICEINTERFACE, DIGCF_PRESENT, SP_DEVICE_INTERFACE_DATA,
    SP_DEVICE_INTERFACE_DETAIL_DATA_W, SetupDiDestroyDeviceInfoList, SetupDiEnumDeviceInterfaces,
    SetupDiGetClassDevsW, SetupDiGetDeviceInterfaceDetailW,
};
use windows_sys::Win32::Foundation::{CloseHandle, HANDLE, INVALID_HANDLE_VALUE};
use windows_sys::Win32::Storage::FileSystem::{
    CreateFileW, FILE_SHARE_READ, FILE_SHARE_WRITE, OPEN_EXISTING,
};
use windows_sys::Win32::System::IO::DeviceIoControl;
use windows_sys::core::GUID;
use std::sync::OnceLock;

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum TransportMode { Auto, If820, Windows }
static MODE: OnceLock<TransportMode> = OnceLock::new();
pub fn configure(mode: &str) -> io::Result<()> {
    let mode = match mode { "auto" => TransportMode::Auto, "if820" => TransportMode::If820, "windows" => TransportMode::Windows,
        _ => return Err(io::Error::new(io::ErrorKind::InvalidInput,"Transport must be auto, if820 or windows")) };
    MODE.set(mode).map_err(|_| io::Error::new(io::ErrorKind::AlreadyExists,"Transport already configured"))
}
pub fn mode() -> TransportMode { *MODE.get().unwrap_or(&TransportMode::Auto) }
pub fn prefer_if820() -> bool { mode()==TransportMode::If820 || (mode()==TransportMode::Auto && crate::if820::available()) }

#[derive(Clone)]
pub enum Driver { Windows(KernelDriver), If820(Arc<crate::if820::Session>) }
impl Driver {
    pub fn open() -> io::Result<Self> { if prefer_if820() { crate::if820::Session::open().map(Self::If820) } else { KernelDriver::open().map(Self::Windows) } }
    pub fn open_while(current: impl Fn() -> bool) -> io::Result<Self> {
        if !current() { return Err(io::Error::new(io::ErrorKind::Interrupted, "Transport opening was cancelled")); }
        if prefer_if820() { crate::if820::Session::open_while(current).map(Self::If820) }
        else { KernelDriver::open().map(Self::Windows) }
    }
    pub fn is_if820(&self) -> bool { matches!(self,Self::If820(_)) }
    pub fn should_switch(&self) -> bool { self.is_if820()!=prefer_if820() }
    pub fn connect(&self, addr:u64, psm:u16) -> io::Result<bool> { match self { Self::Windows(d)=>d.connect(addr,psm), Self::If820(d)=>d.connect() } }
    pub fn send(&self,data:&[u8]) -> io::Result<()> { match self { Self::Windows(d)=>d.send(data), Self::If820(d)=>d.send("aacp",data) } }
    pub fn recv(&self,t:u32,b:&mut[u8]) -> io::Result<usize> { match self { Self::Windows(d)=>d.recv(t,b), Self::If820(d)=>d.recv("aacp",t.min(500),b) } }
    pub fn att_send(&self,data:&[u8]) -> io::Result<()> { match self { Self::Windows(d)=>d.att_send(data), Self::If820(d)=>d.send("att",data) } }
    pub fn att_recv(&self,t:u32,b:&mut[u8]) -> io::Result<usize> { match self { Self::Windows(d)=>d.att_recv(t,b), Self::If820(d)=>d.recv("att",t,b) } }
    pub fn status(&self) -> io::Result<u32> { match self { Self::Windows(d)=>d.status(), Self::If820(d)=>d.status() } }
    pub fn att_diag(&self) -> io::Result<(i32,u32,u32,i32,u32)> { match self {
        Self::Windows(d)=>d.att_diag(), Self::If820(d)=> { let s=d.snapshot().value; Ok((0,s["att_registered"].as_bool().unwrap_or(false) as u32,s["att_incoming"].as_u64().unwrap_or(0) as u32,s["att_error"].as_i64().unwrap_or(0) as i32,s["att_ready"].as_bool().unwrap_or(false) as u32)) } } }
    pub fn host_status(&self) -> Option<crate::if820::HostStatus> { match self { Self::If820(d)=>Some(d.snapshot()),_=>None } }
    pub fn if820_alive(&self) -> bool { matches!(self, Self::If820(d) if d.alive() && d.snapshot().received.elapsed()<std::time::Duration::from_secs(8)) }
    pub fn pair_airpods(&self, new_device: bool) -> io::Result<()> { match self { Self::If820(d)=>d.command(serde_json::json!({"cmd":if new_device {"pair"} else {"repair_pairing"}})),_=>Err(io::Error::new(io::ErrorKind::Unsupported,"Pair AirPods requires the IF820 dongle")) } }
    pub fn flush_if820_controls(&self) { if let Self::If820(d)=self { d.flush_controls(); } }
    pub fn mic_mode(&self,auto:bool,manual:bool)->io::Result<()> { match self { Self::If820(d)=>d.command(serde_json::json!({"cmd":"mic_mode","auto":auto,"manual":manual})),_=>Ok(()) } }
    pub fn mic_gain(&self,db:u8)->io::Result<()> { match self { Self::If820(d)=>d.command(serde_json::json!({"cmd":"mic_gain","db":db})),_=>Err(io::Error::new(io::ErrorKind::Unsupported,"Microphone gain requires the IF820 dongle")) } }
    pub fn mic_effects(&self,settings:ntpods_ipc::MicEffectsSettings)->io::Result<()> { match self {
        Self::If820(d)=>d.command(serde_json::json!({"cmd":"mic_effects","low_cut_hz":settings.low_cut_hz,
            "compressor":settings.compressor,"threshold_db":settings.threshold_db,"ratio":settings.ratio,"isolation":settings.isolation})),
        _=>Err(io::Error::new(io::ErrorKind::Unsupported,"Microphone effects require the IF820 dongle"))
    } }
    pub fn disconnect(&self)->io::Result<()> { match self { Self::If820(d)=>d.command(serde_json::json!({"cmd":"disconnect"})),_=>Ok(()) } }
    pub fn reconnect(&self)->io::Result<()> { match self { Self::If820(d)=>d.command(serde_json::json!({"cmd":"reconnect"})),_=>Ok(()) } }
    pub fn close_now(&self) { match self { Self::Windows(d)=>d.close_now(),Self::If820(d)=>d.close() } }
    pub fn close_if820(&self) { if let Self::If820(d)=self {d.close();} }
}

const GENERIC_READ: u32 = 0x8000_0000;
const GENERIC_WRITE: u32 = 0x4000_0000;

const GUID_DEVINTERFACE_NTPODSAAP: GUID = GUID {
    data1: 0xC0FF_EE00,
    data2: 0x1337,
    data3: 0x4A5B,
    data4: [0x9E, 0x6F, 0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6],
};

const IOCTL_LP_CONNECT: u32 = 0x8000_2000;
const IOCTL_LP_SEND: u32 = 0x8000_2008;
const IOCTL_LP_RECEIVE: u32 = 0x8000_200C;
const IOCTL_LP_GET_STATUS: u32 = 0x8000_2010;
const IOCTL_LP_ATT_SEND: u32 = 0x8000_2014;
const IOCTL_LP_ATT_RECEIVE: u32 = 0x8000_2018;

struct DriverHandle(HANDLE);
unsafe impl Send for DriverHandle {}
unsafe impl Sync for DriverHandle {}
impl Drop for DriverHandle {
    fn drop(&mut self) {
        unsafe { CloseHandle(self.0) };
    }
}

#[derive(Clone)]
struct KernelDriver {
    handle: Arc<DriverHandle>,
}

fn ioctl(handle: HANDLE, code: u32, input: &[u8], output: &mut [u8]) -> io::Result<u32> {
    unsafe {
        let mut returned: u32 = 0;
        let in_ptr = if input.is_empty() {
            ptr::null()
        } else {
            input.as_ptr() as *const c_void
        };
        let out_ptr = if output.is_empty() {
            ptr::null_mut()
        } else {
            output.as_mut_ptr() as *mut c_void
        };
        if DeviceIoControl(
            handle, code, in_ptr, input.len() as u32, out_ptr, output.len() as u32, &mut returned,
            ptr::null_mut(),
        ) == 0
        {
            return Err(io::Error::last_os_error());
        }
        Ok(returned)
    }
}

impl KernelDriver {
    pub fn open() -> io::Result<KernelDriver> {
        let handle = open_driver()?;
        Ok(KernelDriver {
            handle: Arc::new(DriverHandle(handle)),
        })
    }

    pub fn connect(&self, addr: u64, psm: u16) -> io::Result<bool> {
        let mut input = [0u8; 10];
        input[0..8].copy_from_slice(&addr.to_le_bytes());
        input[8..10].copy_from_slice(&psm.to_le_bytes());
        let mut out = [0u8; 8];
        ioctl(self.handle.0, IOCTL_LP_CONNECT, &input, &mut out)?;
        Ok(u32::from_le_bytes([out[0], out[1], out[2], out[3]]) != 0)
    }

    pub fn send(&self, data: &[u8]) -> io::Result<()> {
        ioctl(self.handle.0, IOCTL_LP_SEND, data, &mut [])?;
        Ok(())
    }

    pub fn recv(&self, timeout_ms: u32, buf: &mut [u8]) -> io::Result<usize> {
        let to = timeout_ms.to_le_bytes();
        Ok(ioctl(self.handle.0, IOCTL_LP_RECEIVE, &to, buf)? as usize)
    }

    /// Send a raw ATT PDU over the ATT (PSM 0x001F) hearing-aid channel.
    pub fn att_send(&self, data: &[u8]) -> io::Result<()> {
        ioctl(self.handle.0, IOCTL_LP_ATT_SEND, data, &mut [])?;
        Ok(())
    }

    /// Receive a raw ATT PDU from the ATT channel (blocking up to timeout_ms).
    pub fn att_recv(&self, timeout_ms: u32, buf: &mut [u8]) -> io::Result<usize> {
        let to = timeout_ms.to_le_bytes();
        Ok(ioctl(self.handle.0, IOCTL_LP_ATT_RECEIVE, &to, buf)? as usize)
    }

    /// Driver connection state (2 = connected). Reads a state variable only —
    /// no L2CAP I/O, so it never disturbs the audio link.
    pub fn status(&self) -> io::Result<u32> {
        let mut out = [0u8; 32];
        ioctl(self.handle.0, IOCTL_LP_GET_STATUS, &[], &mut out)?;
        Ok(u32::from_le_bytes([out[0], out[1], out[2], out[3]]))
    }

    /// ATT (PSM 0x001F) hearing-aid server diagnostics from the driver:
    /// (register_ntstatus, server_registered, connect_indications, accept_ntstatus,
    /// channel_open). Lets us see the hearing-aid channel progress in the daemon log
    /// without a kernel debugger.
    pub fn att_diag(&self) -> io::Result<(i32, u32, u32, i32, u32)> {
        let mut out = [0u8; 32];
        ioctl(self.handle.0, IOCTL_LP_GET_STATUS, &[], &mut out)?;
        Ok((
            i32::from_le_bytes([out[28], out[29], out[30], out[31]]), // register status
            u32::from_le_bytes([out[12], out[13], out[14], out[15]]), // registered 0/1
            u32::from_le_bytes([out[16], out[17], out[18], out[19]]), // indications
            i32::from_le_bytes([out[20], out[21], out[22], out[23]]), // accept status
            u32::from_le_bytes([out[24], out[25], out[26], out[27]]), // channel open
        ))
    }

    /// Close the underlying device handle NOW, without waiting for the last `Arc`
    /// clone to drop. Graceful shutdown needs this: `std::process::exit` skips
    /// destructors, and letting the OS close the handle on process teardown can
    /// leave the AAP devnode stuck in Code 38 (CM_PROB_DRIVER_FAILED_PRIOR_UNLOAD),
    /// so the next daemon's `driver open` fails. Closing it explicitly first runs
    /// the driver's L2CAP channel teardown. All clones share the one handle, so
    /// this frees it for every clone — call it only on the way out (exit right
    /// after), never mid-session.
    pub fn close_now(&self) {
        unsafe { CloseHandle(self.handle.0) };
    }
}

fn open_driver() -> io::Result<HANDLE> {
    unsafe {
        let devinfo = SetupDiGetClassDevsW(
            &GUID_DEVINTERFACE_NTPODSAAP,
            ptr::null(),
            ptr::null_mut(),
            DIGCF_PRESENT | DIGCF_DEVICEINTERFACE,
        );
        if devinfo == INVALID_HANDLE_VALUE as isize {
            return Err(io::Error::last_os_error());
        }

        let mut ifdata: SP_DEVICE_INTERFACE_DATA = std::mem::zeroed();
        ifdata.cbSize = std::mem::size_of::<SP_DEVICE_INTERFACE_DATA>() as u32;
        if SetupDiEnumDeviceInterfaces(
            devinfo,
            ptr::null(),
            &GUID_DEVINTERFACE_NTPODSAAP,
            0,
            &mut ifdata,
        ) == 0
        {
            SetupDiDestroyDeviceInfoList(devinfo);
            return Err(io::Error::new(
                io::ErrorKind::NotFound,
                "NTPodsAAP driver not found (installed and bound to the AirPods?)",
            ));
        }

        let mut required: u32 = 0;
        SetupDiGetDeviceInterfaceDetailW(
            devinfo, &ifdata, ptr::null_mut(), 0, &mut required, ptr::null_mut(),
        );

        let mut buf = vec![0u8; required as usize];
        let detail = buf.as_mut_ptr() as *mut SP_DEVICE_INTERFACE_DETAIL_DATA_W;
        (*detail).cbSize = if cfg!(target_pointer_width = "64") { 8 } else { 6 };

        if SetupDiGetDeviceInterfaceDetailW(
            devinfo, &ifdata, detail, required, ptr::null_mut(), ptr::null_mut(),
        ) == 0
        {
            SetupDiDestroyDeviceInfoList(devinfo);
            return Err(io::Error::last_os_error());
        }

        let path = (*detail).DevicePath.as_ptr();
        let handle = CreateFileW(
            path,
            GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            ptr::null(),
            OPEN_EXISTING,
            0,
            ptr::null_mut(),
        );
        SetupDiDestroyDeviceInfoList(devinfo);

        if handle == INVALID_HANDLE_VALUE {
            return Err(io::Error::last_os_error());
        }
        Ok(handle)
    }
}
