"""Export für die Auswertung am Laptop (Softwareplan 6.5, F-PI-07): Events und Dauerreihe als CSV
oder Parquet, dazu ein Rohdatenfenster als CSV.

Merkmale je Event: delta_i = i_nach − i_vor, delta_os = i_max − i_nach (Überhöhung), delta_t = Dauer
des Übergangs. Zeiten als ISO-Text und als ganzzahlige ns seit 1970, beide UTC.
"""

from __future__ import annotations

import csv
import sqlite3
from collections.abc import Iterable, Iterator
from datetime import UTC, datetime
from pathlib import Path
from typing import Any

from .prep import DET_TRIGGER, flag_text

# Spalten des Event-Exports in der Reihenfolge, in der events() die Werte liefert.
EVENT_COLUMNS = (
    "event_id", "einheit", "verteiler", "kanal", "abgang", "phase", "geraet", "zeit_utc", "zeit_ns",
    "unsicherheit_us", "zeit_endgueltig", "richtung", "schaltung", "i_vor_ma", "i_nach_ma", "i_max_ma",
    "i_spitze_ma", "delta_i_ma", "delta_os_ma", "delta_t_ms", "gruppe", "plausibel", "hinweise", "raw_id")


def parse_time(text: str) -> int:
    """ISO-Datum oder -Zeit → ns; ohne Zeitzone gilt UTC.

    Args:
        text: z. B. ``2027-02-01`` oder ``2027-02-01T12:00:00+01:00``.

    Returns:
        ns seit 1970, ganzzahlig gerechnet: float64 könnte die Nanosekunden nicht halten.

    Raises:
        ValueError: kein gültiges ISO-Format.
    """
    t = datetime.fromisoformat(text)
    if t.tzinfo is None:
        t = t.replace(tzinfo=UTC)
    delta = t - datetime(1970, 1, 1, tzinfo=UTC)
    return (delta.days * 86400 + delta.seconds) * 10**9 + delta.microseconds * 1000


def iso(ns: int | None) -> str | None:
    """ns seit 1970 → ISO-Text in UTC mit neun Nachkommastellen; None bleibt None."""
    if ns is None:
        return None
    return datetime.fromtimestamp(ns // 10**9, UTC).strftime("%Y-%m-%dT%H:%M:%S") + f".{ns % 10**9:09d}Z"


def events(con: sqlite3.Connection, t_from: int, t_to: int) -> Iterator[tuple[Any, ...]]:
    """Liefert die Events eines Zeitraums als Zeilen passend zu ``EVENT_COLUMNS``.

    Args:
        con: Verbindung zu nilm.db, wird nur gelesen.
        t_from: Beginn in ns UTC, eingeschlossen.
        t_to: Ende in ns UTC, ausgeschlossen.

    Yields:
        Je Event eine Zeile, zeitlich geordnet. Events ohne UTC-Zeit und Flanken am Prüfeingang
        (``det`` = 255) fehlen.
    """
    # v_events liefert die Kanalzuordnung, die zur Zeit des Events galt; event_checks fehlt noch, wenn
    # nilm-proc das Event nicht aufbereitet hat, deshalb LEFT JOIN.
    for r in con.execute(
            "SELECT v.*, k.switching, k.plausible, k.group_event FROM v_events v "
            "LEFT JOIN event_checks k ON k.event_id = v.id "
            "WHERE v.t_start_utc_ns >= ? AND v.t_start_utc_ns < ? AND COALESCE(v.det, 0) != ? "
            "ORDER BY v.t_start_utc_ns", (t_from, t_to, DET_TRIGGER)):
        yield (r["id"], r["unit_id"], r["location"], r["ch"], r["label"], r["phase"], r["device"],
               iso(r["t_start_utc_ns"]), r["t_start_utc_ns"], r["t_unc_us"], r["utc_final"],
               "steigend" if r["kind"] == 1 else "fallend", r["switching"], r["i_pre_ma"], r["i_post_ma"],
               r["i_os_ma"], r["i_peak_ma"], r["i_post_ma"] - r["i_pre_ma"], r["i_os_ma"] - r["i_post_ma"],
               None if r["dur_ms"] == 0xFFFF else r["dur_ms"], r["group_event"], r["plausible"],
               flag_text(r["flags"]), r["raw_id"])


# Spalten der Dauerreihe; die Zeit ist das Ende des Intervalls, die Ströme sind mA primär.
RMS_COLUMNS = ("einheit", "zeit_utc", "zeit_ns", *(f"i{c}_ma" for c in range(8)))


def rms(con: sqlite3.Connection, t_from: int, t_to: int) -> Iterator[tuple[Any, ...]]:
    """Liefert die Dauerreihe eines Zeitraums als Zeilen passend zu ``RMS_COLUMNS``.

    Args:
        con: Verbindung zu nilm.db, wird nur gelesen.
        t_from: Beginn in ns UTC, eingeschlossen.
        t_to: Ende in ns UTC, ausgeschlossen.

    Yields:
        Je Intervall eine Zeile, geordnet nach Einheit und Zeit; nicht gemessene Kanäle sind None.
    """
    for r in con.execute(
            "SELECT b.unit_id, r.* FROM rms_1s r JOIN boots b ON b.boot_pk = r.boot_pk "
            "WHERE r.t_utc_ns >= ? AND r.t_utc_ns < ? ORDER BY b.unit_id, r.t_utc_ns", (t_from, t_to)):
        yield (r["unit_id"], iso(r["t_utc_ns"]), r["t_utc_ns"], *(r[f"c{c}"] for c in range(8)))


def write(path: Path, fmt: str, columns: tuple[str, ...], rows: Iterable[tuple[Any, ...]]) -> int:
    """Schreibt die Zeilen und liefert ihre Zahl.

    Args:
        path: Zieldatei, wird überschrieben.
        fmt: ``"csv"`` (zeilenweise, wenig Speicher) oder ``"parquet"`` (alle Zeilen im Speicher).
        columns: Spaltennamen.
        rows: Zeilen in der Reihenfolge von ``columns``.

    Raises:
        RuntimeError: Parquet verlangt, aber pyarrow ist nicht installiert.
    """
    if fmt == "csv":
        n = 0
        with path.open("w", newline="", encoding="utf-8") as fh:
            w = csv.writer(fh)
            w.writerow(columns)
            for n, row in enumerate(rows, 1):
                w.writerow(row)
        return n
    try:
        import pyarrow as pa
        import pyarrow.parquet as pq
    except ImportError as exc:
        raise RuntimeError("Parquet braucht pyarrow: pip install 'nilm[parquet]'") from exc
    data = list(rows)
    cols = list(zip(*data)) if data else [()] * len(columns)
    pq.write_table(pa.table({c: list(v) for c, v in zip(columns, cols)}), path)
    return len(data)


def raw_window(con: sqlite3.Connection, unit_id: int, raw_id: int) -> tuple[sqlite3.Row, list[float]] | None:
    """Kopf und Abtastwerte in mA (ohne Gleichanteil: Mittel über das Fenster abgezogen).

    Args:
        con: Verbindung mit angehängter raw.db, wird nur gelesen.
        unit_id: Kennung der Einheit.
        raw_id: Nummer des Fensters.

    Returns:
        (Zeile aus ``raw_windows`` samt Startzeit des zugehörigen Events, Ströme in mA primär) oder
        None, wenn es das Fenster nicht gibt.
    """
    # Das Event dient nur als Zeitbezug und kann fehlen (vom Ring überschrieben), deshalb LEFT JOIN.
    r = con.execute(
        "SELECT w.*, e.t_start_utc_ns, e.t_start_us FROM raw.raw_windows w JOIN boots b ON b.boot_pk = w.boot_pk "
        "LEFT JOIN events e ON e.boot_pk = w.boot_pk AND e.raw_id = w.raw_id "
        "WHERE b.unit_id = ? AND w.raw_id = ?", (unit_id, raw_id)).fetchone()
    if r is None:
        return None
    # Der BLOB hat von Anfang an volle Länge; hinter ``received`` stehen nur Nullen.
    d = r["data"][:3 * r["received"]]
    x = [int.from_bytes(d[i:i + 3], "little", signed=True) for i in range(0, len(d), 3)]
    mean = sum(x) / len(x) if x else 0.0
    # lsb_na ist nA je LSB, geteilt durch 1e6 ergibt mA.
    return r, [(v - mean) * r["lsb_na"] / 1e6 for v in x]
