//! System output volume via Core Audio (WASAPI IAudioEndpointVolume). The daemon
//! owns volume so it's the single arbiter — it reports it in the Snapshot, serves
//! the tray's volume commands, and ducks it for Conversational Awareness without
//! an IPC round-trip. Controls the default render device (the AirPods when they
//! are the active output). This is Windows audio, independent of the AAP driver.

use windows::core::Interface;
use windows::Win32::Media::Audio::Endpoints::IAudioEndpointVolume;
use windows::Win32::Media::Audio::{
    AudioSessionStateActive, IAudioSessionControl2, IAudioSessionManager2, IMMDeviceEnumerator,
    IMMDevice, DEVICE_STATE_ACTIVE, MMDeviceEnumerator, eConsole, eRender,
};
use windows::Win32::System::Com::{
    CLSCTX_ALL, COINIT_MULTITHREADED, CoCreateInstance, CoInitializeEx, CoTaskMemFree, STGM_READ,
};
use windows::Win32::System::Com::StructuredStorage::PropVariantToStringAlloc;
use windows::Win32::Devices::FunctionDiscovery::PKEY_Device_FriendlyName;

/// Join the process MTA for the calling thread. Idempotent-safe (a second call
/// returns S_FALSE). Every daemon thread that touches volume must call this.
pub fn init() {
    unsafe {
        let _ = CoInitializeEx(None, COINIT_MULTITHREADED);
    }
}

fn render_device(enumerator: &IMMDeviceEnumerator) -> windows::core::Result<IMMDevice> {
    unsafe {
        if !crate::driver::prefer_if820() { return enumerator.GetDefaultAudioEndpoint(eRender,eConsole); }
        let devices=enumerator.EnumAudioEndpoints(eRender,DEVICE_STATE_ACTIVE)?;
        let mut found=None;
        for i in 0..devices.GetCount()? {
            let device=devices.Item(i)?;
            let Ok(store)=device.OpenPropertyStore(STGM_READ) else {continue};
            let Ok(value)=store.GetValue(&PKEY_Device_FriendlyName) else {continue};
            let Ok(raw)=PropVariantToStringAlloc(&value) else {continue};
            let name=raw.to_string().unwrap_or_default();
            CoTaskMemFree(Some(raw.0 as *const core::ffi::c_void));
            if name.contains("NTPods IF820 Audio") {
                // Never adjust a guessed device when more than one matching output exists.
                if found.is_some() {return Err(windows::core::Error::from_hresult(windows::core::HRESULT(0x80070057u32 as i32)));}
                found=Some(device);
            }
        }
        found.ok_or_else(||windows::core::Error::from_hresult(windows::core::HRESULT(0x80070490u32 as i32)))
    }
}
fn endpoint() -> windows::core::Result<IAudioEndpointVolume> {
    unsafe {
        let enumerator: IMMDeviceEnumerator =
            CoCreateInstance(&MMDeviceEnumerator, None, CLSCTX_ALL)?;
        let device = render_device(&enumerator)?;
        device.Activate(CLSCTX_ALL, None)
    }
}

/// Current master volume of the default output (0..=100), or None if it fails.
pub fn get() -> Option<u8> {
    let vol = endpoint().ok()?;
    let level = unsafe { vol.GetMasterVolumeLevelScalar().ok()? };
    Some((level * 100.0).round().clamp(0.0, 100.0) as u8)
}

pub fn set(percent: u8) {
    let _ = try_set(percent);
}

fn try_set(percent: u8) -> bool {
    if let Ok(vol) = endpoint() {
        let level = percent.min(100) as f32 / 100.0;
        unsafe {
            return vol.SetMasterVolumeLevelScalar(level, std::ptr::null()).is_ok();
        }
    }
    false
}

/// Only negotiate gain bypass when Windows delegates master gain to this
/// endpoint. A software-volume endpoint would otherwise attenuate twice.
pub fn hardware_volume_endpoint() -> Option<(String, u8)> {
    if !crate::driver::prefer_if820() { return None; }
    let (id, endpoint, percent) = duck_endpoint()?;
    let support = unsafe { endpoint.QueryHardwareSupport().ok()? };
    if support & windows::Win32::Media::Audio::ENDPOINT_HARDWARE_SUPPORT_VOLUME == 0 { return None; }
    Some((id, percent))
}

/// The native shell flyout shows the default console output. Do not display an
/// unrelated speaker's volume when the user has routed IF820 audio separately.
/// The caller must initialize COM on its own thread before querying this.
pub fn is_default_render_endpoint(expected_id: &str) -> bool {
    unsafe {
        let Ok(enumerator) = CoCreateInstance::<_, IMMDeviceEnumerator>(
            &MMDeviceEnumerator, None, CLSCTX_ALL) else { return false; };
        let Ok(device) = enumerator.GetDefaultAudioEndpoint(eRender, eConsole) else { return false; };
        let Ok(raw) = device.GetId() else { return false; };
        let matches = raw.to_string().ok().as_deref() == Some(expected_id);
        CoTaskMemFree(Some(raw.0 as *const core::ffi::c_void));
        matches
    }
}

pub fn is_muted() -> bool {
    endpoint()
        .and_then(|v| unsafe { v.GetMute() })
        .map(|b| b.as_bool())
        .unwrap_or(false)
}

pub fn toggle_mute() {
    if let Ok(vol) = endpoint() {
        let new = !unsafe { vol.GetMute() }.map(|b| b.as_bool()).unwrap_or(false);
        unsafe {
            let _ = vol.SetMute(new, std::ptr::null());
        }
    }
}

/// True if any app is actively rendering audio on the default output — the
/// broad "is this host playing something" test.
///
/// `media::is_playing()` only sees apps that register a System Media Transport
/// Controls session: browsers, Spotify, media players. Teams, Zoom, Discord,
/// games and most VoIP clients never do, so they read as silence there. This
/// asks Core Audio directly instead: enumerate the render sessions on the
/// endpoint and look for one in the Active state.
///
/// **The system-sounds session is skipped on purpose.** That is Apple's tier 3
/// ("Background Audio / System Sounds - ignored unless manually triggered"), and
/// Core Audio hands us exactly that distinction via
/// `IAudioSessionControl2::IsSystemSoundsSession`. A Windows notification chime
/// must not count as "this host owns the audio", or we would fight the phone
/// over a ding of our own.
///
/// Note this deliberately reads the *default* endpoint, not the AirPods
/// specifically: once the buds drop, Windows moves those sessions to the
/// fallback device, and "something of ours is still playing" is what we need to
/// know. Returns false on any COM failure — never claim ownership on a guess.
pub fn any_render_active() -> bool {
    unsafe {
        let Ok(enumerator) = CoCreateInstance::<_, IMMDeviceEnumerator>(
            &MMDeviceEnumerator,
            None,
            CLSCTX_ALL,
        ) else {
            return false;
        };
        let Ok(device) = render_device(&enumerator) else {
            return false;
        };
        let Ok(manager) = device.Activate::<IAudioSessionManager2>(CLSCTX_ALL, None) else {
            return false;
        };
        let Ok(sessions) = manager.GetSessionEnumerator() else {
            return false;
        };
        let count = sessions.GetCount().unwrap_or(0);
        for i in 0..count {
            let Ok(session) = sessions.GetSession(i) else {
                continue;
            };
            if session.GetState() != Ok(AudioSessionStateActive) {
                continue;
            }
            // Skip the system-sounds session (tier 3).
            if let Ok(s2) = session.cast::<IAudioSessionControl2>() {
                if s2.IsSystemSoundsSession().is_ok() {
                    continue;
                }
            }
            return true;
        }
        false
    }
}

/// Conversational Awareness volume ducking. The AirPods only *signal* the state
/// (status byte of the 0x4B event) — the host lowers/restores the media volume.
/// Mirrors the app's MediaController::handle_conversational_awareness.
#[derive(Default)]
pub struct ConvDuck {
    state: crate::conv_duck::DuckState,
    endpoint_id: Option<String>,
}

// Pin the device identity and use the same interface for the read and write.
// A disconnect/default-output switch must not restore a different speaker.
fn duck_endpoint() -> Option<(String, IAudioEndpointVolume, u8)> {
    unsafe {
        let enumerator: IMMDeviceEnumerator = CoCreateInstance(&MMDeviceEnumerator, None, CLSCTX_ALL).ok()?;
        let device = render_device(&enumerator).ok()?;
        let raw = device.GetId().ok()?;
        let id = raw.to_string().ok();
        CoTaskMemFree(Some(raw.0 as *const core::ffi::c_void));
        let id = id?;
        let volume: IAudioEndpointVolume = device.Activate(CLSCTX_ALL, None).ok()?;
        let current = volume.GetMasterVolumeLevelScalar().ok()?;
        Some((id, volume, (current * 100.0).round().clamp(0.0, 100.0) as u8))
    }
}

fn set_duck_endpoint(endpoint: &Option<(String, IAudioEndpointVolume, u8)>, percent: u8) -> bool {
    endpoint.as_ref().is_some_and(|(_, volume, _)| unsafe {
        volume.SetMasterVolumeLevelScalar(percent.min(100) as f32 / 100.0, std::ptr::null()).is_ok()
    })
}

impl ConvDuck {
    /// A genuine earbud gesture takes ownership only after its volume was
    /// mirrored successfully to the same Windows endpoint. Telemetry alone
    /// must not abandon a pending Conversational Awareness restoration.
    pub fn remote_set(&mut self, expected_id: &str, percent: u8) -> Option<u8> {
        let endpoint = duck_endpoint().filter(|(id, _, _)| id == expected_id);
        if !set_duck_endpoint(&endpoint, percent) { return None; }
        if self.state.user_override() { crate::log("CA: earbud gesture overrides current conversation"); }
        let (_, volume, _) = endpoint?;
        let actual = unsafe { volume.GetMasterVolumeLevelScalar().ok()? };
        Some((actual * 100.0).round().clamp(0.0, 100.0) as u8)
    }

    /// Apply a Conversational Awareness status, Apple-style (aggressive): the
    /// media drops to a low background level so you focus on the conversation
    /// (the AirPods add the transparency/voice boost themselves). Mirrors iOS /
    /// LibrePods PR #655: 1 = start (→25%), 2 = reduce (→15%), 3 = partial
    /// (→min(original,25)), 4/6/7 = end (→restore original).
    pub fn on_status(&mut self, status: u8) {
        let endpoint = duck_endpoint();
        let id = endpoint.as_ref().map(|(id, _, _)| id.as_str());
        if self.state.active() && self.endpoint_id.as_deref() != id {
            self.state.restore(None);
            self.endpoint_id = None;
            crate::log("CA: cleared because audio endpoint changed or became unavailable");
            return;
        }
        if !self.state.active() { self.endpoint_id = id.map(str::to_owned); }
        let current = endpoint.as_ref().map(|(_, _, current)| *current);
        let target = self.state.on_status(status, current);
        let applied = target.map(|level| set_duck_endpoint(&endpoint, level));
        if applied == Some(false) { self.state.user_override(); }
        if !self.state.active() { self.endpoint_id = None; }
        crate::log(&format!("CA: status={status} current={current:?} target={target:?} applied={applied:?}"));
    }

    pub fn user_set(&mut self, percent: u8) {
        if self.state.user_override() { crate::log("CA: manual volume overrides current conversation"); }
        set(percent);
    }

    pub fn user_step(&mut self, delta: i32) {
        if let Some(current) = get() {
            self.user_set((current as i32 + delta).clamp(0, 100) as u8);
        } else {
            self.state.user_override();
        }
    }

    /// Restore the pre-duck volume immediately (e.g. the user turned CA off while
    /// it was mid-duck — no end event will come, so we'd be stuck low otherwise).
    pub fn restore(&mut self, reason: &str) {
        if !self.state.active() { return; }
        let endpoint = duck_endpoint().filter(|(id, _, _)| self.endpoint_id.as_ref() == Some(id));
        let current = endpoint.as_ref().map(|(_, _, current)| *current);
        let target = self.state.restore(current);
        let applied = target.map(|level| set_duck_endpoint(&endpoint, level));
        self.endpoint_id = None;
        crate::log(&format!("CA: clear reason={reason} current={current:?} target={target:?} applied={applied:?}"));
    }
}
