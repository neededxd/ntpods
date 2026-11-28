//! Persist microphone gain separately from transient connection state. The UI
//! reads only confirmed host status; a saved preference is never an applied
//! reading. One caller-held mutex serializes runtime changes and fresh-host
//! restoration, so an old restore cannot overwrite a newer slider change.
use std::io::{self, Write};
use std::path::{Path, PathBuf};
use std::time::Duration;
use serde_json::{json, Value};

pub const MAX_DB: u8 = 24;

pub fn validate(db: i32) -> io::Result<u8> {
    u8::try_from(db).ok().filter(|db| *db <= MAX_DB)
        .ok_or_else(|| io::Error::new(io::ErrorKind::InvalidInput, "Microphone gain must be between 0 and 24 dB"))
}

fn parse_db(value: &Value) -> Option<u8> {
    value.as_i64().and_then(|db| i32::try_from(db).ok()).and_then(|db| validate(db).ok())
}

pub fn confirmed(host: Option<&crate::if820::HostStatus>) -> Option<u8> {
    let host = host.filter(|host| host.received.elapsed() < Duration::from_secs(5))?;
    parse_db(&host.value["mic_gain_db"])
}

pub fn path() -> Option<PathBuf> {
    std::env::var_os("LOCALAPPDATA").map(|base| PathBuf::from(base).join("NTPods/if820-mic-gain.json"))
}

pub struct Preferences { db: u8, path: Option<PathBuf> }

impl Preferences {
    pub fn new(path: Option<PathBuf>) -> Self { Self { db: 0, path } }

    pub fn load(path: Option<PathBuf>) -> io::Result<Self> {
        let mut result = Self::new(path);
        let Some(path) = result.path.as_ref() else { return Ok(result); };
        let bytes = match std::fs::read(path) {
            Ok(bytes) => bytes,
            Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(result),
            Err(error) => return Err(error),
        };
        let value: Value = serde_json::from_slice(&bytes)?;
        result.db = parse_db(&value["mic_gain_db"])
            .ok_or_else(|| io::Error::new(io::ErrorKind::InvalidData, "Saved microphone gain is invalid"))?;
        Ok(result)
    }

    // No saved-state change on a failed host command. If persistence fails
    // after ACK, retain the applied value for reconnects in this process and
    // explicitly tell the caller that it will not survive an app restart.
    pub fn set(&mut self, db: i32, mut apply: impl FnMut(u8) -> io::Result<()>) -> io::Result<()> {
        let db = validate(db)?;
        apply(db)?;
        self.db = db;
        self.save().map_err(|error| io::Error::new(error.kind(),
            format!("Microphone gain applied, but could not be saved for the next app launch: {error}")))
    }

    pub fn restore(&self, reported: Option<u8>, mut apply: impl FnMut(u8) -> io::Result<()>) -> io::Result<()> {
        if reported.is_some_and(|db| db != self.db) { apply(self.db)?; }
        Ok(())
    }

    fn save(&self) -> io::Result<()> {
        let path = self.path.as_ref().ok_or_else(|| io::Error::new(io::ErrorKind::NotFound, "Local application-data folder is unavailable"))?;
        if let Some(parent) = path.parent() { std::fs::create_dir_all(parent)?; }
        write_atomic(path, &serde_json::to_vec(&json!({"mic_gain_db":self.db}))?)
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

    fn directory() -> PathBuf {
        let path = std::env::temp_dir().join(format!("ntpods-mic-gain-{}-{}",std::process::id(),
            std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos()));
        std::fs::create_dir_all(&path).unwrap();
        path
    }

    #[test]
    fn only_fresh_supported_validated_host_values_are_displayed() {
        assert_eq!(confirmed(None), None);
        for invalid in [json!(null),json!(-1),json!(25),json!(6.5),json!("6"),json!(u64::MAX)] {
            let status = crate::if820::HostStatus { value:json!({"mic_gain_db":invalid}), received:Instant::now() };
            assert_eq!(confirmed(Some(&status)), None);
        }
        for db in [0,6,24] {
            let mut status = crate::if820::HostStatus { value:json!({"mic_gain_db":db}), received:Instant::now() };
            assert_eq!(confirmed(Some(&status)), Some(db));
            status.received -= Duration::from_secs(6);
            assert_eq!(confirmed(Some(&status)), None);
        }
    }

    #[test]
    fn validated_preferences_survive_replacement_and_restore_each_new_host() {
        let directory = directory(); let path = directory.join("mic.json");
        let mut preferences = Preferences::load(Some(path.clone())).unwrap();
        let mut applied = Vec::new();
        preferences.restore(Some(0), |db| {applied.push(db);Ok(())}).unwrap();
        assert!(applied.is_empty()); // fresh installations preserve unity
        preferences.set(6, |db| {applied.push(db);Ok(())}).unwrap();
        preferences.set(12, |db| {applied.push(db);Ok(())}).unwrap(); // atomic replacement on Windows
        let reloaded = Preferences::load(Some(path.clone())).unwrap();
        for _ in 0..2 { reloaded.restore(Some(0), |db| {applied.push(db);Ok(())}).unwrap(); }
        reloaded.restore(Some(12), |_| panic!("matching value should not be reapplied")).unwrap();
        reloaded.restore(None, |_| panic!("old host must remain supported without gain")).unwrap();
        assert_eq!(applied,[6,12,12,12]);
        for value in [-1,25,i32::MAX] { assert!(preferences.set(value, |_| panic!("invalid gain reached host")).is_err()); }
        assert!(preferences.set(24, |_| Err(io::Error::new(io::ErrorKind::BrokenPipe,"host stopped"))).is_err());
        assert_eq!(Preferences::load(Some(path)).unwrap().db,12);
        assert_eq!(preferences.db,12);
        std::fs::remove_file(directory.join("mic.json")).unwrap();
        std::fs::remove_dir(directory).unwrap();
    }

    #[test]
    fn corrupt_saved_values_do_not_become_unbounded_boosts_and_save_failures_are_explicit() {
        let directory = directory(); let path = directory.join("mic.json");
        for contents in ["garbage", "{}", "{\"mic_gain_db\":100}", "{\"mic_gain_db\":-6}", "{\"mic_gain_db\":6.5}"] {
            std::fs::write(&path,contents).unwrap();
            assert!(Preferences::load(Some(path.clone())).is_err());
        }
        let mut preferences = Preferences::new(None);
        assert!(preferences.set(6, |_| Ok(())).unwrap_err().to_string().contains("applied, but could not be saved"));
        assert_eq!(preferences.db,6);
        assert!(preferences.restore(Some(0), |_| Err(io::Error::new(io::ErrorKind::BrokenPipe,"host stopped"))).is_err());
        std::fs::remove_file(directory.join("mic.json")).unwrap();
        std::fs::remove_dir(directory).unwrap();
    }

    #[test]
    fn ipc_command_and_legacy_snapshot_keep_the_cross_language_contract() {
        let command: ntpods_ipc::Command = serde_json::from_value(json!({"cmd":"set_mic_gain","db":12})).unwrap();
        assert!(matches!(command,ntpods_ipc::Command::SetMicGain { db:12 }));
        assert_eq!(serde_json::to_value(command).unwrap(),json!({"cmd":"set_mic_gain","db":12}));
        assert!(serde_json::from_value::<ntpods_ipc::Command>(json!({"cmd":"set_mic_gain","db":1.5})).is_err());
        let mut legacy = serde_json::to_value(ntpods_ipc::Snapshot::default()).unwrap();
        legacy.as_object_mut().unwrap().remove("mic_gain_db");
        assert_eq!(serde_json::from_value::<ntpods_ipc::Snapshot>(legacy).unwrap().mic_gain_db,None);
    }
}
