//! Per-user microphone processing preferences. Only fresh host-confirmed
//! settings are shown in the UI. A caller-held mutex serializes complete
//! changes with fresh-host restoration so individual effects cannot be lost.
use std::io::{self, Write};
use std::path::{Path, PathBuf};
use std::time::Duration;
use ntpods_ipc::MicEffectsSettings;
use serde_json::{json, Value};

fn validate(settings: MicEffectsSettings) -> io::Result<MicEffectsSettings> {
    settings.is_valid().then_some(settings).ok_or_else(|| io::Error::new(
        io::ErrorKind::InvalidInput,
        "Microphone effects require low cut 0–300 Hz, threshold −40–0 dB and ratio 1–10"))
}

fn parse(value: &Value) -> Option<MicEffectsSettings> {
    serde_json::from_value::<MicEffectsSettings>(value.clone()).ok().and_then(|settings| validate(settings).ok())
}

pub fn confirmed(host: Option<&crate::if820::HostStatus>) -> Option<MicEffectsSettings> {
    let host = host.filter(|host| host.received.elapsed() < Duration::from_secs(5))?;
    parse(&host.value["mic_effects"])
}

pub fn path() -> Option<PathBuf> {
    std::env::var_os("LOCALAPPDATA").map(|base| PathBuf::from(base).join("NTPods/if820-mic-effects.json"))
}

pub struct Preferences { settings: MicEffectsSettings, path: Option<PathBuf> }

impl Preferences {
    pub fn new(path: Option<PathBuf>) -> Self { Self { settings: MicEffectsSettings::default(), path } }

    pub fn load(path: Option<PathBuf>) -> io::Result<Self> {
        let mut result = Self::new(path);
        let Some(path) = result.path.as_ref() else { return Ok(result); };
        let bytes = match std::fs::read(path) {
            Ok(bytes) => bytes,
            Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(result),
            Err(error) => return Err(error),
        };
        let value: Value = serde_json::from_slice(&bytes)?;
        result.settings = parse(&value["mic_effects"])
            .ok_or_else(|| io::Error::new(io::ErrorKind::InvalidData, "Saved microphone effects are invalid"))?;
        Ok(result)
    }

    // A rejected command leaves both persisted and runtime preferences intact.
    // After ACK, retain the applied settings even if saving fails, and make
    // that failure explicit rather than claiming persistence succeeded.
    pub fn set(&mut self, settings: MicEffectsSettings,
        mut apply: impl FnMut(MicEffectsSettings) -> io::Result<()>) -> io::Result<()> {
        let settings = validate(settings)?;
        apply(settings)?;
        self.settings = settings;
        self.save().map_err(|error| io::Error::new(error.kind(),
            format!("Microphone effects applied, but could not be saved for the next app launch: {error}")))
    }

    pub fn restore(&self, reported: Option<MicEffectsSettings>,
        mut apply: impl FnMut(MicEffectsSettings) -> io::Result<()>) -> io::Result<()> {
        if reported.is_some_and(|settings| settings != self.settings) { apply(self.settings)?; }
        Ok(())
    }

    fn save(&self) -> io::Result<()> {
        let path = self.path.as_ref().ok_or_else(|| io::Error::new(io::ErrorKind::NotFound,
            "Local application-data folder is unavailable"))?;
        if let Some(parent) = path.parent() { std::fs::create_dir_all(parent)?; }
        write_atomic(path, &serde_json::to_vec(&json!({"mic_effects":self.settings}))?)
    }
}

fn write_atomic(path: &Path, bytes: &[u8]) -> io::Result<()> {
    let temporary = path.with_extension("json.tmp");
    let result = (|| {
        let mut file = std::fs::File::create(&temporary)?;
        file.write_all(bytes)?;
        file.sync_all()?;
        drop(file);
        std::fs::rename(&temporary, path)
    })();
    if result.is_err() { let _ = std::fs::remove_file(&temporary); }
    result
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::Instant;

    fn active() -> MicEffectsSettings {
        MicEffectsSettings { low_cut_hz: 90, compressor: true, threshold_db: -24, ratio: 3, isolation: true }
    }

    fn directory() -> PathBuf {
        let path = std::env::temp_dir().join(format!("ntpods-mic-effects-{}-{}",std::process::id(),
            std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos()));
        std::fs::create_dir_all(&path).unwrap();
        path
    }

    #[test]
    fn only_complete_fresh_supported_validated_host_settings_are_displayed() {
        assert_eq!(confirmed(None), None);
        let defaults = MicEffectsSettings::default();
        assert_eq!(defaults, MicEffectsSettings { low_cut_hz:0, compressor:false, threshold_db:-18, ratio:4, isolation:false });
        let valid = json!(active());
        for field in ["low_cut_hz","compressor","threshold_db","ratio","isolation"] {
            let mut partial = valid.clone(); partial.as_object_mut().unwrap().remove(field);
            assert!(parse(&partial).is_none(), "missing {field} silently reset an effect");
        }
        for (field, invalid) in [
            ("low_cut_hz",json!(-1)),("low_cut_hz",json!(301)),("low_cut_hz",json!(90.5)),
            ("threshold_db",json!(-41)),("threshold_db",json!(1)),("threshold_db",json!("-18")),
            ("ratio",json!(0)),("ratio",json!(11)),("ratio",json!(u64::MAX)),
            ("compressor",json!(1)),("isolation",json!("true")),
        ] {
            let mut invalid_settings = valid.clone(); invalid_settings[field] = invalid;
            let status = crate::if820::HostStatus { value:json!({"mic_effects":invalid_settings}), received:Instant::now() };
            assert_eq!(confirmed(Some(&status)), None, "invalid {field} became confirmed");
        }
        for settings in [defaults, active(), MicEffectsSettings { low_cut_hz:300, threshold_db:-40, ratio:10, ..defaults },
            MicEffectsSettings { threshold_db:0, ratio:1, ..defaults }] {
            let mut status = crate::if820::HostStatus { value:json!({"mic_effects":settings}), received:Instant::now() };
            assert_eq!(confirmed(Some(&status)), Some(settings));
            status.received -= Duration::from_secs(6);
            assert_eq!(confirmed(Some(&status)), None);
        }
        assert!(parse(&json!(null)).is_none());
        assert!(parse(&json!({})).is_none());
    }

    #[test]
    fn atomic_preferences_survive_replacement_reconnect_and_rejected_updates() {
        let directory = directory(); let path = directory.join("mic.json");
        let mut preferences = Preferences::load(Some(path.clone())).unwrap();
        let defaults = MicEffectsSettings::default();
        preferences.restore(Some(defaults), |_| panic!("default effects should remain bypassed")).unwrap();
        let mut applied = Vec::new();
        preferences.set(active(), |settings| {applied.push(settings); Ok(())}).unwrap();
        let changed = MicEffectsSettings { ratio:8, low_cut_hz:150, ..active() };
        preferences.set(changed, |settings| {applied.push(settings); Ok(())}).unwrap();
        let reloaded = Preferences::load(Some(path.clone())).unwrap();
        for _ in 0..2 { reloaded.restore(Some(defaults), |settings| {applied.push(settings); Ok(())}).unwrap(); }
        reloaded.restore(Some(changed), |_| panic!("unchanged effects were reapplied")).unwrap();
        reloaded.restore(None, |_| panic!("unsupported host received effects")).unwrap();
        assert_eq!(applied,[active(),changed,changed,changed]);
        for invalid in [MicEffectsSettings { low_cut_hz:301, ..changed }, MicEffectsSettings { threshold_db:-41, ..changed },
            MicEffectsSettings { ratio:0, ..changed }] {
            assert!(preferences.set(invalid, |_| panic!("invalid effects reached the host")).is_err());
        }
        assert!(preferences.set(defaults, |_| Err(io::Error::new(io::ErrorKind::BrokenPipe,"host stopped"))).is_err());
        assert_eq!(preferences.settings,changed);
        assert_eq!(Preferences::load(Some(path)).unwrap().settings,changed);
        assert!(preferences.restore(Some(defaults), |_| Err(io::Error::new(io::ErrorKind::BrokenPipe,"host stopped"))).is_err());
        std::fs::remove_file(directory.join("mic.json")).unwrap();
        std::fs::remove_dir(directory).unwrap();
    }

    #[test]
    fn corrupt_preferences_are_rejected_and_failed_persistence_is_explicit() {
        let directory = directory(); let path = directory.join("mic.json");
        for contents in ["garbage".to_string(),"{}".into(),json!({"mic_effects":{"isolation":true}}).to_string(),
            json!({"mic_effects":MicEffectsSettings { ratio:0, ..active() }}).to_string()] {
            std::fs::write(&path,contents).unwrap();
            assert!(Preferences::load(Some(path.clone())).is_err());
        }
        let mut preferences = Preferences::new(None);
        assert!(preferences.set(active(), |_| Ok(())).unwrap_err().to_string().contains("applied, but could not be saved"));
        assert_eq!(preferences.settings,active());
        std::fs::remove_file(directory.join("mic.json")).unwrap();
        std::fs::remove_dir(directory).unwrap();
    }

    #[test]
    fn ipc_command_requires_complete_atomic_settings_and_legacy_snapshot_stays_unknown() {
        let wire = json!({"cmd":"set_mic_effects","mic_effects":active()});
        let command: ntpods_ipc::Command = serde_json::from_value(wire.clone()).unwrap();
        assert!(matches!(command,ntpods_ipc::Command::SetMicEffects { mic_effects } if mic_effects == active()));
        assert_eq!(serde_json::to_value(command).unwrap(),wire);
        for field in ["low_cut_hz","compressor","threshold_db","ratio","isolation"] {
            let mut partial = wire.clone(); partial["mic_effects"].as_object_mut().unwrap().remove(field);
            assert!(serde_json::from_value::<ntpods_ipc::Command>(partial).is_err());
        }
        let mut legacy = serde_json::to_value(ntpods_ipc::Snapshot::default()).unwrap();
        legacy.as_object_mut().unwrap().remove("mic_effects");
        assert_eq!(serde_json::from_value::<ntpods_ipc::Snapshot>(legacy).unwrap().mic_effects,None);
    }
}
