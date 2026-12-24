"""Zugriff auf nilm.db und raw.db (SQLite, WAL, mehrere Schreiber).

Jede Verbindung bekommt die Einstellungen aus Softwareplan 6.2: WAL,
synchronous=NORMAL, busy_timeout=5000, foreign_keys=ON. raw.db hängt als
Schema ``raw`` an derselben Verbindung. Transaktionen öffnet ``write_tx``
ausdrücklich mit BEGIN IMMEDIATE, die Verbindung selbst läuft ohne
automatische Transaktionen.
"""

from __future__ import annotations

import sqlite3
import time
from collections.abc import Iterator
from contextlib import contextmanager
from importlib import resources
from pathlib import Path

BUSY_TIMEOUT_MS = 5000  # so lange wartet ein Schreiber auf die Sperre eines anderen Dienstes

# Datenart in ingest_state (Plan 6.3)
KIND_EVENTS, KIND_RMS, KIND_RAW, KIND_STATUS = 1, 2, 3, 4

# [Festlegung] Größte glaubhafte Einheitenzeit in µs, rund 142 Jahre Laufzeit. Das Protokoll erlaubt u64, SQLite
# speichert aber nur bis 2^63 − 1, und nilm-proc muss die Zeit in ns auf eine UTC-Zeit addieren können. Ein
# größerer Wert stammt aus einem beschädigten Paket.
T_US_MAX = 1 << 52

# Migrationen je Datei und Zielversion. Eine neue Version hängt hier eine
# SQL-Datei an, alte Einträge bleiben unverändert.
_MIGRATIONS_MAIN = {1: "schema.sql", 2: "migrate_2.sql"}
_MIGRATIONS_RAW = {1: "schema_raw.sql"}
SCHEMA_VERSION = max(_MIGRATIONS_MAIN)


def now_ns() -> int:
    """Aktuelle UTC-Zeit in ns seit 1970 (``CLOCK_REALTIME``)."""
    return time.time_ns()


def default_raw_path(db_path: str | Path) -> Path:
    """Pfad von raw.db, wenn keiner angegeben ist: neben nilm.db."""
    return Path(db_path).with_name("raw.db")


def connect(db_path: str | Path, raw_path: str | Path | None = None, *,
            check_same_thread: bool = True) -> sqlite3.Connection:
    """Öffnet nilm.db und hängt raw.db als Schema ``raw`` an; legt fehlende Schemata an.

    Args:
        db_path: Pfad von nilm.db.
        raw_path: Pfad von raw.db; ohne Angabe neben nilm.db.
        check_same_thread: False, wenn die Verbindung in einem anderen Thread benutzt wird als
            dem, der sie öffnet (``nilm-ingest``); der Aufrufer sorgt dann für die Reihenfolge.

    Returns:
        Verbindung mit ``sqlite3.Row`` als Zeilentyp und ohne automatische Transaktionen.

    Raises:
        RuntimeError: Die Datei stammt von einer neueren Programmversion.
    """
    raw_path = Path(raw_path or default_raw_path(db_path))
    _migrate(Path(db_path), _MIGRATIONS_MAIN)
    _migrate(raw_path, _MIGRATIONS_RAW)
    con = _open(db_path, check_same_thread)
    con.execute("ATTACH DATABASE ? AS raw", (str(raw_path),))
    con.execute("PRAGMA raw.synchronous=NORMAL")
    return con


def _open(path: str | Path, check_same_thread: bool = True) -> sqlite3.Connection:
    """Öffnet eine Datenbankdatei mit den gemeinsamen Einstellungen (siehe Modulkopf)."""
    # isolation_level=None: Python öffnet von sich aus keine Transaktion, das macht nur write_tx.
    con = sqlite3.connect(str(path), isolation_level=None, check_same_thread=check_same_thread)
    con.row_factory = sqlite3.Row
    con.execute(f"PRAGMA busy_timeout={BUSY_TIMEOUT_MS}")
    con.execute("PRAGMA journal_mode=WAL")  # bleibt in der Datei gespeichert
    con.execute("PRAGMA synchronous=NORMAL")
    con.execute("PRAGMA foreign_keys=ON")
    return con


def _migrate(path: Path, migrations: dict[int, str]) -> None:
    """Bringt eine Datei auf den neuesten Schemastand, alle fehlenden Versionen in einer Transaktion.

    Args:
        path: Datenbankdatei; eine fehlende Datei wird angelegt (Version 0).
        migrations: {Zielversion: SQL-Datei im Paket}, lückenlos ab 1.

    Raises:
        RuntimeError: Der Stand der Datei (``PRAGMA user_version``) ist neuer als das Programm.
    """
    target = max(migrations)
    con = _open(path)
    try:
        current = con.execute("PRAGMA user_version").fetchone()[0]
        if current > target:
            raise RuntimeError(f"{path}: Schema-Version {current} ist neuer als dieses Programm ({target})")
        if current == target:
            return
        # Startet ein zweiter Dienst gleichzeitig, wartet er hier auf die Sperre und
        # sieht danach die neue Version; ALTER TABLE wäre nicht wiederholbar.
        with write_tx(con):
            current = con.execute("PRAGMA user_version").fetchone()[0]
            for version in range(current + 1, target + 1):
                script = resources.files("nilm").joinpath(migrations[version]).read_text(encoding="utf-8")
                for statement in _statements(script):
                    con.execute(statement)
                con.execute(f"PRAGMA user_version={version}")
    finally:
        con.close()


def _statements(script: str) -> Iterator[str]:
    """Einzelne Anweisungen; executescript() würde die offene Transaktion vorher abschließen.

    Args:
        script: Inhalt einer SQL-Datei. Geprüft wird zeilenweise, eine Anweisung muss deshalb am
            Zeilenende abgeschlossen sein; Kommentare mit ``--`` stören nicht.
    """
    buf = ""
    for line in script.splitlines(keepends=True):
        buf += line
        if sqlite3.complete_statement(buf):
            yield buf
            buf = ""


@contextmanager
def write_tx(con: sqlite3.Connection) -> Iterator[sqlite3.Connection]:
    """Kurze Schreibtransaktion; bei Fehler zurückrollen.

    Args:
        con: Verbindung aus ``connect``; darf keine offene Transaktion haben.

    Raises:
        sqlite3.OperationalError: Ein anderer Schreiber hielt die Sperre länger als
            ``BUSY_TIMEOUT_MS``.
    """
    # IMMEDIATE holt die Schreibsperre sofort. Mit einem einfachen BEGIN könnte erst das erste Schreiben nach
    # einem Lesen scheitern, und darauf wirkt busy_timeout nicht.
    con.execute("BEGIN IMMEDIATE")
    try:
        yield con
    except BaseException:
        con.execute("ROLLBACK")
        raise
    con.execute("COMMIT")


def ensure_boot(con: sqlite3.Connection, unit_id: int, boot_id: int, t_ns: int,
                addr: str | None = None) -> int:
    """boot_pk der Epoche; Einheit und Epoche werden bei Bedarf angelegt (hello_seen = 0).

    Muss innerhalb einer Schreibtransaktion laufen.

    Args:
        con: Verbindung mit offener Schreibtransaktion.
        unit_id: Kennung der Einheit.
        boot_id: Zeitepoche der Einheit (Zufallszahl je Start).
        t_ns: Empfangszeit in ns UTC; wird als letzter Kontakt der Einheit eingetragen.
        addr: Quelladresse; None lässt die gespeicherte Adresse stehen.

    Returns:
        Primärschlüssel ``boots.boot_pk``.
    """
    con.execute(
        "INSERT INTO units (unit_id, first_seen_utc_ns, last_seen_utc_ns, last_addr) VALUES (?, ?, ?, ?) "
        "ON CONFLICT (unit_id) DO UPDATE SET last_seen_utc_ns = excluded.last_seen_utc_ns, "
        "last_addr = COALESCE(excluded.last_addr, last_addr)",
        (unit_id, t_ns, t_ns, addr))
    row = con.execute("SELECT boot_pk FROM boots WHERE unit_id = ? AND boot_id = ?",
                      (unit_id, boot_id)).fetchone()
    if row is not None:
        return int(row[0])
    cur = con.execute("INSERT INTO boots (unit_id, boot_id, first_seen_utc_ns, hello_seen) VALUES (?, ?, ?, 0)",
                      (unit_id, boot_id, t_ns))
    return int(cur.lastrowid or 0)
