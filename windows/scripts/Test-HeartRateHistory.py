"""Read-only history validation; prints counts, never stored BPM values."""
import json
import os
import sqlite3
from pathlib import Path

path = Path(os.environ["LOCALAPPDATA"]) / "NTPods" / "heart-rate.sqlite3"
with sqlite3.connect(path.as_uri() + "?mode=ro", uri=True) as database:
    latest = database.execute(
        "SELECT id, ended_at FROM sessions ORDER BY id DESC LIMIT 1"
    ).fetchone()
    count = database.execute(
        "SELECT COUNT(*) FROM samples WHERE session_id=?", (latest[0],)
    ).fetchone()[0] if latest else 0
    integrity = database.execute("PRAGMA integrity_check").fetchone()[0]
    print(json.dumps({"database_readable": True, "integrity": integrity, "latest_session_samples": count,
                      "latest_session_open": bool(latest and latest[1] is None)}))
    if integrity != "ok":
        raise SystemExit("History database integrity check failed")
    if not count:
        raise SystemExit("No samples in the latest history session")
