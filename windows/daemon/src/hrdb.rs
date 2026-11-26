//! Heart-rate tracking database — a dedicated SQLite file,
//! `%LOCALAPPDATA%\NTPods\heart-rate.sqlite3`, kept apart from everything else.
//!
//! Schema (v1):
//! - `sessions`: one row per monitoring run — the AirPods' address, when the first
//!   reading arrived, and when monitoring stopped (HR switched off or the buds
//!   disconnected; NULL while open or if the daemon died mid-session).
//! - `samples`: every validated reading — its session, Unix time in ms, BPM, and
//!   the sensor's confidence byte (payload[2]; 160..240 once locked).
//!
//! Writes go through a channel to one writer thread, so the AAP receive loop never
//! waits on the disk. If the database can't be opened, tracking is disabled and
//! logged once; heart rate itself keeps working.

use std::sync::mpsc::{self, Sender};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, SystemTime, UNIX_EPOCH};

use rusqlite::{params, Connection};

use crate::hr::HrSample;

const SCHEMA_VERSION: i32 = 1;

enum Event {
    Sample { device: u64, ts_ms: i64, bpm: u16, confidence: u8 },
    EndSession { ts_ms: i64 },
    Flush { reply: Sender<bool> },
}

/// Handle to the writer thread; cheap to clone into `Ctx`.
#[derive(Clone)]
pub struct HrDb {
    tx: Option<Sender<Event>>,
    // Serializes shutdown with in-flight receive threads so no sample can be
    // queued after the final EndSession/Flush barrier.
    closed: Arc<Mutex<bool>>,
}

fn now_ms() -> i64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_millis() as i64)
        .unwrap_or(0)
}

impl HrDb {
    /// Open (or create) the database and start the writer thread. `log` is the
    /// daemon's logger, so failures land in daemon.log.
    pub fn open(log: fn(&str)) -> HrDb {
        let path = match std::env::var("LOCALAPPDATA") {
            Ok(la) => std::path::Path::new(&la).join("NTPods").join("heart-rate.sqlite3"),
            Err(_) => {
                log("hrdb: LOCALAPPDATA not set — heart-rate tracking disabled");
                return HrDb { tx: None, closed: Arc::new(Mutex::new(false)) };
            }
        };
        let conn = match Connection::open(&path).and_then(|c| init(&c).map(|_| c)) {
            Ok(c) => c,
            Err(e) => {
                log(&format!("hrdb: cannot open {} ({e}) — heart-rate tracking disabled", path.display()));
                return HrDb { tx: None, closed: Arc::new(Mutex::new(false)) };
            }
        };
        log(&format!("hrdb: tracking heart rate in {}", path.display()));
        let (tx, rx) = mpsc::channel::<Event>();
        thread::spawn(move || {writer(conn, rx, log);});
        HrDb { tx: Some(tx), closed: Arc::new(Mutex::new(false)) }
    }

    /// Record one validated reading from the AirPods at `device` (their address).
    pub fn sample(&self, device: u64, s: HrSample) {
        let closed=self.closed.lock().unwrap_or_else(|p|p.into_inner());
        if *closed {return;}
        if let Some(tx) = &self.tx {
            let _ = tx.send(Event::Sample { device, ts_ms: now_ms(), bpm: s.bpm, confidence: s.confidence });
        }
    }

    /// Close the open session, if any (HR switched off, or the buds went away).
    pub fn end_session(&self) {
        let closed=self.closed.lock().unwrap_or_else(|p|p.into_inner());
        if *closed {return;}
        if let Some(tx) = &self.tx {
            let _ = tx.send(Event::EndSession { ts_ms: now_ms() });
        }
    }

    /// Terminal shutdown barrier. Stop accepting samples, finish the session,
    /// and wait at most two seconds for all earlier writes to commit.
    pub fn end_session_and_flush(&self) -> bool {
        let (reply,done)=mpsc::channel();
        {
            let mut closed=self.closed.lock().unwrap_or_else(|p|p.into_inner());
            *closed=true;
            let Some(tx)=&self.tx else {return true;};
            if tx.send(Event::EndSession{ts_ms:now_ms()}).is_err() || tx.send(Event::Flush{reply}).is_err() {return false;}
        }
        done.recv_timeout(Duration::from_secs(2)).unwrap_or(false)
    }
}

fn init(c: &Connection) -> rusqlite::Result<()> {
    c.pragma_update(None, "journal_mode", "WAL")?;
    c.pragma_update(None, "synchronous", "NORMAL")?;
    c.execute_batch(
        "CREATE TABLE IF NOT EXISTS sessions (
             id          INTEGER PRIMARY KEY,
             device      TEXT    NOT NULL,          -- AirPods address, aa:bb:cc:dd:ee:ff
             started_at  INTEGER NOT NULL,          -- Unix ms of the first reading
             ended_at    INTEGER                    -- Unix ms; NULL if open / daemon died
         );
         CREATE TABLE IF NOT EXISTS samples (
             id          INTEGER PRIMARY KEY,
             session_id  INTEGER NOT NULL REFERENCES sessions(id),
             ts          INTEGER NOT NULL,          -- Unix ms
             bpm         INTEGER NOT NULL,
             confidence  INTEGER NOT NULL           -- payload[2]; >= 128 = locked
         );
         CREATE INDEX IF NOT EXISTS samples_ts      ON samples(ts);
         CREATE INDEX IF NOT EXISTS samples_session ON samples(session_id);",
    )?;
    c.pragma_update(None, "user_version", SCHEMA_VERSION)?;
    Ok(())
}

fn format_mac(mac: u64) -> String {
    (0..6)
        .rev()
        .map(|i| format!("{:02x}", (mac >> (i * 8)) & 0xff))
        .collect::<Vec<_>>()
        .join(":")
}

fn writer(conn: Connection, rx: mpsc::Receiver<Event>, log: fn(&str)) -> Connection {
    // (session id, device) of the open session.
    let mut open: Option<(i64, u64)> = None;
    let mut write_failed=false;
    for ev in rx {
        let reply=match &ev {Event::Flush{reply}=>Some(reply.clone()),_=>None};
        let res: rusqlite::Result<()> = (|| {
            match ev {
                Event::Sample { device, ts_ms, bpm, confidence } => {
                    // A different pair of buds starts its own session.
                    if let Some((id, dev)) = open {
                        if dev != device {
                            conn.execute("UPDATE sessions SET ended_at = ?1 WHERE id = ?2", params![ts_ms, id])?;
                            open = None;
                        }
                    }
                    let session = match open {
                        Some((id, _)) => id,
                        None => {
                            conn.execute(
                                "INSERT INTO sessions (device, started_at) VALUES (?1, ?2)",
                                params![format_mac(device), ts_ms],
                            )?;
                            let id = conn.last_insert_rowid();
                            open = Some((id, device));
                            id
                        }
                    };
                    conn.execute(
                        "INSERT INTO samples (session_id, ts, bpm, confidence) VALUES (?1, ?2, ?3, ?4)",
                        params![session, ts_ms, bpm, confidence],
                    )?;
                }
                Event::EndSession { ts_ms } => {
                    if let Some((id, _)) = open.take() {
                        conn.execute("UPDATE sessions SET ended_at = ?1 WHERE id = ?2", params![ts_ms, id])?;
                    }
                }
                Event::Flush { .. } => {
                    // Every insert/update above is already an SQLite autocommit.
                    // A passive checkpoint also drains the WAL when readers allow it.
                    conn.execute_batch("PRAGMA wal_checkpoint(PASSIVE);")?;
                }
            }
            Ok(())
        })();
        if let Err(e) = res {
            write_failed=true;
            log(&format!("hrdb: write failed: {e}"));
        }
        if let Some(reply)=reply {let _=reply.send(!write_failed);write_failed=false;}
    }
    conn
}

#[cfg(test)] mod tests {
    use super::*;
    #[test] fn shutdown_barrier_commits_samples_closes_session_and_rejects_late_samples() {
        let conn=Connection::open_in_memory().unwrap();init(&conn).unwrap();
        let (tx,rx)=mpsc::channel();
        let db=HrDb{tx:Some(tx),closed:Arc::new(Mutex::new(false))};
        let late=db.clone();
        let worker=thread::spawn(move||writer(conn,rx,|_|{}));
        for _ in 0..100 {db.sample(0x112233445566,HrSample{bpm:72,confidence:200});}
        assert!(db.end_session_and_flush());
        late.sample(0x112233445566,HrSample{bpm:73,confidence:200});
        drop(late);drop(db);
        let conn=worker.join().unwrap();
        assert_eq!(conn.query_row("SELECT COUNT(*) FROM samples",[],|r|r.get::<_,i64>(0)).unwrap(),100);
        assert_eq!(conn.query_row("SELECT COUNT(*) FROM sessions WHERE ended_at IS NULL",[],|r|r.get::<_,i64>(0)).unwrap(),0);
        assert_eq!(conn.query_row("PRAGMA integrity_check",[],|r|r.get::<_,String>(0)).unwrap(),"ok");
    }
    #[test] fn shutdown_without_database_or_with_failed_writer_is_bounded() {
        let db=HrDb{tx:None,closed:Arc::new(Mutex::new(false))};assert!(db.end_session_and_flush());
        let (tx,rx)=mpsc::channel();drop(rx);
        let db=HrDb{tx:Some(tx),closed:Arc::new(Mutex::new(false))};assert!(!db.end_session_and_flush());
    }
}
