"""Schema, Pragmas und Migration von nilm.db/raw.db."""

from __future__ import annotations

import sqlite3
from pathlib import Path

import pytest
from nilm import db


def test_connect_creates_both_files_with_wal(db_path: Path) -> None:
    """Eine neue Datenbank hat beide Dateien, alle Tabellen und die Einstellungen aus Plan 6.2."""
    con = db.connect(db_path)
    assert con.execute("PRAGMA main.journal_mode").fetchone()[0] == "wal"
    assert con.execute("PRAGMA raw.journal_mode").fetchone()[0] == "wal"
    assert con.execute("PRAGMA busy_timeout").fetchone()[0] == db.BUSY_TIMEOUT_MS
    assert con.execute("PRAGMA foreign_keys").fetchone()[0] == 1
    tables = {r[0] for r in con.execute("SELECT name FROM sqlite_master WHERE type = 'table'")}
    assert {"units", "boots", "events", "rms_1s", "status_log", "sync_exchanges", "clock_segments",
            "ingest_state", "boot_channels"} <= tables
    assert con.execute("SELECT name FROM raw.sqlite_master WHERE name = 'raw_windows'").fetchone()
    cols = {r[1] for r in con.execute("PRAGMA table_info(status_log)")}
    assert {"pwr_flags", "fdata_mhz", "cnt_tx_fail"} <= cols
    con.close()
    assert (db_path.parent / "raw.db").exists()


def test_reopen_keeps_data_and_version(db_path: Path) -> None:
    """Erneutes Öffnen migriert nicht noch einmal und behält die Daten."""
    con = db.connect(db_path)
    with db.write_tx(con):
        db.ensure_boot(con, 7, 0xDEADBEEF, 1)
    con.close()
    con = db.connect(db_path)
    assert con.execute("PRAGMA user_version").fetchone()[0] == db.SCHEMA_VERSION
    assert con.execute("SELECT COUNT(*) FROM boots").fetchone()[0] == 1


def test_newer_schema_is_refused(db_path: Path) -> None:
    """Ein älteres Programm fasst eine Datenbank mit neuerem Schema nicht an."""
    db.connect(db_path).close()
    raw = sqlite3.connect(db_path)
    raw.execute(f"PRAGMA user_version = {db.SCHEMA_VERSION + 1}")
    raw.close()
    with pytest.raises(RuntimeError, match="neuer"):
        db.connect(db_path)


def test_ensure_boot_creates_unit_and_boot_once(db_path: Path) -> None:
    """Einheit und Epoche entstehen genau einmal; eine unbekannte Adresse löscht die alte nicht."""
    con = db.connect(db_path)
    with db.write_tx(con):
        a = db.ensure_boot(con, 3, 1, 100, "fd00::1")
        b = db.ensure_boot(con, 3, 1, 200, None)
        c = db.ensure_boot(con, 3, 2, 300, "fd00::2")
    assert a == b != c
    unit = con.execute("SELECT first_seen_utc_ns, last_seen_utc_ns, last_addr FROM units").fetchone()
    assert tuple(unit) == (100, 300, "fd00::2")
    assert con.execute("SELECT hello_seen FROM boots WHERE boot_pk = ?", (a,)).fetchone()[0] == 0


def test_write_tx_rolls_back(db_path: Path) -> None:
    """Ein Fehler in der Transaktion hinterlässt keine halben Daten."""
    con = db.connect(db_path)
    with pytest.raises(ZeroDivisionError), db.write_tx(con):
        db.ensure_boot(con, 1, 1, 1)
        _ = 1 / 0
    assert con.execute("SELECT COUNT(*) FROM units").fetchone()[0] == 0


def test_v_events_uses_assignment_valid_at_event_time(db_path: Path) -> None:
    """Umklemmen deutet alte Events nicht um: es gilt die Zuordnung zur Zeit des Events."""
    con = db.connect(db_path)
    with db.write_tx(con):
        bp = db.ensure_boot(con, 1, 1, 0)
        con.executemany("INSERT INTO channels (unit_id, ch, valid_from_utc_ns, label) VALUES (1, 0, ?, ?)",
                        [(0, "alt"), (1000, "neu")])
        con.executemany("INSERT INTO events (boot_pk, seq, ch, kind, flags, t_start_us, t_start_utc_ns, "
                        "received_utc_ns) VALUES (?, ?, 0, 1, 0, 0, ?, 2000)",
                        [(bp, 1, 500), (bp, 2, 1500), (bp, 3, None)])
    labels = [r[0] for r in con.execute("SELECT label FROM v_events ORDER BY seq")]
    assert labels == ["alt", "neu", "neu"]  # ohne UTC zählt received_utc_ns
