//! Bounded, asynchronous IF820 diagnostic logging. Bluetooth/control readers
//! only format and enqueue bounded text; slow disks never block those readers.

use std::fs::{self, File, OpenOptions};
use std::io::{self, Write};
use std::path::PathBuf;
use std::sync::{mpsc, OnceLock};
use std::time::{SystemTime, UNIX_EPOCH};

const QUEUE_CAPACITY: usize = 256;
const MESSAGE_BYTES: usize = 1024;
const FILE_BYTES: u64 = 2 * 1024 * 1024;

struct Entry { at: SystemTime, message: String }

/// Best effort: full queues, worker failure and disk errors only lose diagnostic
/// text. They never interrupt the control protocol or retry it as a command.
pub fn record(message: &str) {
    static SENDER: OnceLock<Option<mpsc::SyncSender<Entry>>> = OnceLock::new();
    let sender = SENDER.get_or_init(|| {
        let root = std::env::var_os("LOCALAPPDATA")?;
        let path = PathBuf::from(root).join("NTPods").join("if820.log");
        let (sender, receiver) = mpsc::sync_channel::<Entry>(QUEUE_CAPACITY);
        std::thread::Builder::new().name("if820-diagnostics".into()).spawn(move || {
            let mut log = RotatingLog::new(path, FILE_BYTES);
            for entry in receiver {
                let at = entry.at.duration_since(UNIX_EPOCH).unwrap_or_default();
                let line = format!("{} {}\n", crate::utc_timestamp(at), entry.message);
                let _ = log.append(line.as_bytes());
            }
        }).ok()?;
        Some(sender)
    });
    if let Some(sender) = sender {
        let _ = sender.try_send(Entry { at: SystemTime::now(), message: bounded_text(message) });
    }
}

/// Cap UTF-8 bytes without splitting a character, and keep one event on one
/// physical line. Apply this before queueing so queue memory is bounded too.
fn bounded_text(message: &str) -> String {
    let mut text = String::with_capacity(MESSAGE_BYTES.min(message.len()));
    for ch in message.chars() {
        let ch = if ch.is_control() { ' ' } else { ch };
        if text.len() + ch.len_utf8() > MESSAGE_BYTES { break; }
        text.push(ch);
    }
    text
}

struct RotatingLog {
    path: PathBuf,
    backup: PathBuf,
    limit: u64,
    file: Option<File>,
    length: u64,
}
impl RotatingLog {
    fn new(path: PathBuf, limit: u64) -> Self {
        let mut backup = path.as_os_str().to_os_string();
        backup.push(".1");
        Self { path, backup: PathBuf::from(backup), limit, file: None, length: 0 }
    }

    fn open(&mut self) -> io::Result<()> {
        if self.file.is_some() { return Ok(()); }
        if let Some(parent) = self.path.parent() { fs::create_dir_all(parent)?; }
        let file = OpenOptions::new().create(true).append(true).open(&self.path)?;
        self.length = file.metadata()?.len();
        self.file = Some(file);
        Ok(())
    }

    fn append(&mut self, line: &[u8]) -> io::Result<()> {
        // A caller cannot bypass the disk bound with one oversized entry.
        if line.len() as u64 > self.limit {
            return Err(io::Error::new(io::ErrorKind::InvalidInput, "Diagnostic entry exceeds log limit"));
        }
        self.open()?;
        if self.length.saturating_add(line.len() as u64) > self.limit {
            // Close the file before renaming on Windows; keep only one backup.
            self.file = None;
            match fs::remove_file(&self.backup) {
                Ok(()) => {},
                Err(error) if error.kind() == io::ErrorKind::NotFound => {},
                Err(error) => return Err(error),
            }
            fs::rename(&self.path, &self.backup)?;
            self.open()?;
        }
        let result = self.file.as_mut().unwrap().write_all(line);
        match result {
            Ok(()) => { self.length += line.len() as u64; Ok(()) },
            Err(error) => {
                // Reopen/stat before the next entry in case the write was partial.
                self.file = None;
                Err(error)
            },
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::path::Path;
    use std::sync::atomic::{AtomicU64, Ordering};

    struct TemporaryDirectory(PathBuf);
    impl TemporaryDirectory {
        fn new() -> Self {
            static SEQUENCE: AtomicU64 = AtomicU64::new(0);
            let unique = SystemTime::now().duration_since(UNIX_EPOCH).unwrap().as_nanos();
            let path = std::env::temp_dir().join(format!("ntpods-diagnostics-{}-{unique}-{}",
                std::process::id(), SEQUENCE.fetch_add(1, Ordering::Relaxed)));
            fs::create_dir(&path).unwrap();
            Self(path)
        }
        fn path(&self) -> &Path { &self.0 }
    }
    impl Drop for TemporaryDirectory {
        fn drop(&mut self) {
            // Delete only the unique directory created by this test, resolved
            // underneath the system temporary directory.
            if let (Ok(path), Ok(root)) = (self.0.canonicalize(), std::env::temp_dir().canonicalize()) {
                if path.parent() == Some(root.as_path())
                    && path.file_name().and_then(|v| v.to_str()).is_some_and(|v| v.starts_with("ntpods-diagnostics-")) {
                    let _ = fs::remove_dir_all(path);
                }
            }
        }
    }

    #[test]
    fn text_is_bounded_valid_utf8_and_one_physical_line() {
        assert_eq!(bounded_text("HCI\r\nauth\t\0\u{0085}error"), "HCI  auth   error");
        let text = bounded_text(&format!("{}♥", "a".repeat(MESSAGE_BYTES - 1)));
        assert_eq!(text.len(), MESSAGE_BYTES - 1);
        let text = bounded_text(&"♥".repeat(MESSAGE_BYTES));
        assert!(text.len() <= MESSAGE_BYTES);
        assert_eq!(text.len() % 3, 0);
        assert!(text.chars().all(|ch| ch == '♥'));
    }

    #[test]
    fn rotates_before_crossing_limit_and_retains_only_one_backup() {
        let dir = TemporaryDirectory::new();
        let path = dir.path().join("if820.log");
        let mut log = RotatingLog::new(path.clone(), 12);
        log.append(b"first\n").unwrap();
        log.append(b"other\n").unwrap();
        assert_eq!(fs::read(&path).unwrap(), b"first\nother\n");
        log.append(b"second\n").unwrap();
        assert_eq!(fs::read(&path).unwrap(), b"second\n");
        assert_eq!(fs::read(path.with_extension("log.1")).unwrap(), b"first\nother\n");
        log.append(b"third\n").unwrap();
        assert_eq!(fs::read(&path).unwrap(), b"third\n");
        assert_eq!(fs::read(path.with_extension("log.1")).unwrap(), b"second\n");
        assert_eq!(fs::read_dir(dir.path()).unwrap().count(), 2);
        drop(log);
    }

    #[test]
    fn reopens_existing_log_and_recovers_after_path_failure() {
        let dir = TemporaryDirectory::new();
        let folder = dir.path().join("logs");
        let path = folder.join("if820.log");
        // An invalid parent path represents a transient filesystem failure.
        fs::write(&folder, b"blocked").unwrap();
        let mut log = RotatingLog::new(path.clone(), 12);
        assert!(log.append(b"one\n").is_err());
        fs::remove_file(&folder).unwrap();
        log.append(b"one\n").unwrap();
        drop(log);
        let mut log = RotatingLog::new(path.clone(), 12);
        log.append(b"two\n").unwrap();
        assert_eq!(fs::read(&path).unwrap(), b"one\ntwo\n");
        assert!(log.append(&[b'x'; 13]).is_err());
        assert_eq!(fs::read(&path).unwrap(), b"one\ntwo\n");
        log.append(b"three\n").unwrap();
        assert_eq!(fs::read(&path).unwrap(), b"three\n");
        assert_eq!(fs::read(path.with_extension("log.1")).unwrap(), b"one\ntwo\n");
        drop(log);
    }
}
