"""Aufbereitung in nilm-proc (Softwareplan 6.5): Ein/Aus, Betriebszyklen, Lücken, Plausibilität,
mehrphasige Geräte.

``run`` bekommt je Einheit den Zeitpunkt, ab dem neue Daten da sind, und bildet nur den Teil
danach neu. Nachgesendete alte Daten aus dem Flash-Ring liegen weit zurück und ziehen den
Zeitpunkt entsprechend vor. Nichts wird an den Messdaten selbst geändert.
"""

from __future__ import annotations

import sqlite3
import statistics
from collections.abc import Iterable
from dataclasses import dataclass
from itertools import pairwise

from . import db

S = 1_000_000_000
F_OVERRANGE, F_CRC, F_MERGED, F_RAW, F_TIME_COARSE, F_GAP, F_TIMEOUT = (1 << i for i in range(7))
FLAG_TEXT = ("Übersteuerung", "CRC-Fehler", "zusammengefasst", "Rohdaten", "Zeit grob", "Lücke", "Zeitüberschreitung")
DET_TRIGGER = 255          # Prüfeingang, kein Schaltereignis (FORMAT.md 3)

IDLE_TOL_MA = 20           # [Festlegung] „≤ Ruhestrom“ heißt höchstens idle_ma + 20 mA (unter der Ansprechschwelle)
GAP_MIN_S = 3.0            # [Festlegung] kürzere Aussetzer (Neuaufbau der Kette, ≈ 1 s) sind keine Lücke
GROUP_NS = 100_000_000     # Plan 6.5: Phasen eines Geräts innerhalb von 100 ms
CHECK_ABS_MA, CHECK_REL = 50, 0.05   # [Festlegung] Toleranz i_post gegen den 1-s-Wert danach

# Zustände der Einheit, in denen nicht gemessen wird (FORMAT.md 6)
NO_MEASURE = {3: "ANALOG_AUS", 4: "ADC_FEHLER", 5: "AKKU_LEER", 6: "LAGER"}


def flag_text(flags: int, sep: str = ", ") -> str:
    return sep.join(t for i, t in enumerate(FLAG_TEXT) if flags >> i & 1 and 1 << i != F_RAW)


def switching(kind: int, i_pre: int, i_post: int, idle_ma: int) -> str:
    """steigend aus dem Ruhestrom = ein, fallend in den Ruhestrom = aus, sonst Laständerung."""
    limit = idle_ma + IDLE_TOL_MA
    if kind == 1 and i_pre <= limit < i_post:
        return "ein"
    if kind == 2 and i_post <= limit < i_pre:
        return "aus"
    return "aenderung"


@dataclass(frozen=True)
class Cycle:
    on: sqlite3.Row | None
    off: sqlite3.Row | None
    note: str | None = None


def pair(events: Iterable[sqlite3.Row]) -> list[Cycle]:
    """Zeitlich geordnete Events eines Kanals (mit Spalte switching) zu Betriebszyklen."""
    out: list[Cycle] = []
    on: sqlite3.Row | None = None
    for e in events:
        if e["switching"] == "ein":
            if on is not None:
                out.append(Cycle(on, None, "Aus fehlt"))
            on = e
        elif e["switching"] == "aus":
            out.append(Cycle(on, e, None if on is not None else "Ein fehlt"))
            on = None
    if on is not None:
        out.append(Cycle(on, None, "läuft"))
    return out


def run(con: sqlite3.Connection, dirty: dict[int, int]) -> dict[str, int]:
    stats = {"gaps": 0, "cycles": 0}
    for unit_id, since in sorted(dirty.items()):
        step = _rms_step_ns(con, unit_id)
        with db.write_tx(con):
            stats["gaps"] += _gaps(con, unit_id, since, step)
        with db.write_tx(con):
            _classify(con, unit_id, since)
            for ch in range(8):
                stats["cycles"] += _cycles(con, unit_id, ch, since, step)
    if dirty:
        with db.write_tx(con):
            _group_phases(con, min(dirty.values()))
    return stats


# ---------------------------------------------------------------- Lücken
def _gaps(con: sqlite3.Connection, unit_id: int, since: int, step: int) -> int:
    """Fehlende Sekunden der Dauerreihe als Intervalle, über Neustarts hinweg."""
    # letzter Wert vor dem neuen Bereich, damit eine Lücke an der Naht gesehen wird
    start = con.execute(
        "SELECT MAX(r.t_utc_ns) FROM rms_1s r JOIN boots b ON b.boot_pk = r.boot_pk "
        "WHERE b.unit_id = ? AND r.t_utc_ns < ?", (unit_id, since)).fetchone()[0] or since
    con.execute("DELETE FROM measurement_gaps WHERE unit_id = ? AND to_utc_ns > ?", (unit_id, start))
    rows = con.execute(
        "SELECT a, t, pa, pk FROM (SELECT r.t_utc_ns AS t, LAG(r.t_utc_ns) OVER w AS a, r.boot_pk AS pk, "
        " LAG(r.boot_pk) OVER w AS pa FROM rms_1s r JOIN boots b ON b.boot_pk = r.boot_pk "
        " WHERE b.unit_id = ? AND r.t_utc_ns >= ? WINDOW w AS (ORDER BY r.t_utc_ns)) "
        "WHERE t - a > ?", (unit_id, start, round(GAP_MIN_S * S))).fetchall()
    found = [(unit_id, r["a"], r["t"] - step, _gap_reason(con, unit_id, r)) for r in rows
             if r["t"] - r["a"] > step + (GAP_MIN_S - 1) * S]
    con.executemany("INSERT OR REPLACE INTO measurement_gaps VALUES (?, ?, ?, ?)", found)
    return len(found)


def _rms_step_ns(con: sqlite3.Connection, unit_id: int) -> int:
    """Üblicher Abstand der Dauerreihe, aus den letzten 600 Zeilen (op.rms_interval_ms ist einstellbar)."""
    t = [r[0] for r in con.execute(
        "SELECT t_us FROM rms_1s WHERE boot_pk = (SELECT MAX(b.boot_pk) FROM boots b WHERE b.unit_id = ? "
        " AND EXISTS (SELECT 1 FROM rms_1s r WHERE r.boot_pk = b.boot_pk)) ORDER BY t_us DESC LIMIT 600",
        (unit_id,))]
    d = [round((a - b) / 1e6) for a, b in pairwise(t)]
    return max(1, statistics.mode(d) if d else 1) * S


def _gap_reason(con: sqlite3.Connection, unit_id: int, gap: sqlite3.Row) -> str:
    # Empfangszeit genügt: der Status kommt bei jedem Zustandswechsel sofort
    row = con.execute(
        "SELECT s.state FROM status_log s JOIN boots b ON b.boot_pk = s.boot_pk WHERE b.unit_id = ? "
        "AND s.state IN (3, 4, 5, 6) AND s.received_utc_ns BETWEEN ? AND ? ORDER BY s.received_utc_ns LIMIT 1",
        (unit_id, gap["a"] - 10 * S, gap["t"] + 10 * S)).fetchone()
    if row is not None:
        return NO_MEASURE[row["state"]]
    return "Neustart" if gap["pa"] != gap["pk"] else "Daten fehlen"


# ---------------------------------------------------------------- Events
def _classify(con: sqlite3.Connection, unit_id: int, since: int) -> None:
    """Einordnung und Vergleich mit der Dauerreihe. Der Wert danach fehlt anfangs oft noch,
    deshalb werden auch die Events der letzten zwei Minuten vor ``since`` neu geprüft."""
    rows = con.execute(
        "SELECT id, boot_pk, ch, kind, flags, COALESCE(dur_ms, 0) AS dur_ms, t_start_us, "
        "COALESCE(i_pre_ma, 0) AS i_pre_ma, COALESCE(i_post_ma, 0) AS i_post_ma, "
        "COALESCE(idle_ma, 0) AS idle_ma, "
        "(SELECT MIN(n.t_start_us) FROM events n WHERE n.boot_pk = v.boot_pk AND n.ch = v.ch "
        " AND n.t_start_us > v.t_start_us AND COALESCE(n.det, 0) != :trig) AS next_us "
        "FROM v_events v WHERE unit_id = :u AND t_start_utc_ns >= :since AND COALESCE(det, 0) != :trig",
        {"u": unit_id, "since": since - 120 * S, "trig": DET_TRIGGER}).fetchall()
    out = []
    for r in rows:
        after = None if r["flags"] & (F_TIMEOUT | F_GAP) else _rms_after(con, r)
        ok = None
        if after is not None:
            ok = int(abs(after - r["i_post_ma"]) <= max(CHECK_ABS_MA, CHECK_REL * r["i_post_ma"]))
        out.append((r["id"], switching(r["kind"], r["i_pre_ma"], r["i_post_ma"], r["idle_ma"]), after, ok))
    con.executemany(
        "INSERT INTO event_checks (event_id, switching, i_rms_after_ma, plausible) VALUES (?, ?, ?, ?) "
        "ON CONFLICT (event_id) DO UPDATE SET switching = excluded.switching, "
        "i_rms_after_ma = excluded.i_rms_after_ma, plausible = excluded.plausible", out)


def _rms_after(con: sqlite3.Connection, e: sqlite3.Row) -> int | None:
    """Erster 1-s-Wert, dessen Sekunde ganz zwischen Übergangsende und nächstem Event liegt."""
    end = e["t_start_us"] + e["dur_ms"] * 1000
    last = e["next_us"] if e["next_us"] is not None else end + 5_000_000
    row = con.execute(f"SELECT c{e['ch']:d} FROM rms_1s WHERE boot_pk = ? AND t_us >= ? AND t_us <= ? "
                      "ORDER BY t_us LIMIT 1", (e["boot_pk"], end + 1_000_000, last)).fetchone()
    return None if row is None else row[0]


def _cycles(con: sqlite3.Connection, unit_id: int, ch: int, since: int, step: int) -> int:
    # Zyklen überlappen nicht: neue Daten ab ``since`` können nur den letzten davor noch ändern.
    # Maßgeblich ist die aktuelle Zeit des Events, sie kann seit dem letzten Lauf verfeinert sein.
    old = con.execute(
        "SELECT l.id, e.t_start_utc_ns AS t FROM load_cycles l JOIN events e ON e.id = COALESCE(l.on_event, l.off_event) "
        "WHERE l.unit_id = ? AND l.ch = ? ORDER BY e.t_start_utc_ns DESC", (unit_id, ch))
    start, drop = since, []
    for r in old:
        start = min(start, r["t"])
        drop.append((r["id"],))
        if r["t"] < since:
            break
    old.close()
    con.executemany("DELETE FROM load_cycles WHERE id = ?", drop)
    events = con.execute(
        "SELECT e.id, e.t_start_utc_ns AS t, e.i_pre_ma, e.i_post_ma, k.switching FROM events e "
        "JOIN boots b ON b.boot_pk = e.boot_pk JOIN event_checks k ON k.event_id = e.id "
        "WHERE b.unit_id = ? AND e.ch = ? AND e.t_start_utc_ns >= ? ORDER BY e.t_start_utc_ns",
        (unit_id, ch, start)).fetchall()
    out = []
    for c in pair(events):
        t_on, t_off = c.on["t"] if c.on else None, c.off["t"] if c.off else None
        delta = c.on["i_post_ma"] - c.on["i_pre_ma"] if c.on else c.off["i_pre_ma"] - c.off["i_post_ma"]  # type: ignore[index]
        note, charge = c.note, None
        if t_on is not None and t_off is not None:
            charge = _charge(con, unit_id, ch, t_on, t_off, step)
            if con.execute("SELECT 1 FROM measurement_gaps WHERE unit_id = ? AND from_utc_ns < ? AND to_utc_ns > ?",
                           (unit_id, t_off, t_on)).fetchone():
                note = "Lücke im Zyklus"
        out.append((unit_id, ch, c.on["id"] if c.on else None, c.off["id"] if c.off else None,
                    t_on, t_off, delta, charge, note))
    con.executemany("INSERT INTO load_cycles (unit_id, ch, on_event, off_event, t_on_utc_ns, t_off_utc_ns, "
                    "delta_i_ma, charge_mas, note) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)", out)
    return len(out)


def _charge(con: sqlite3.Connection, unit_id: int, ch: int, t_on: int, t_off: int, step: int) -> int | None:
    """Ladung in mA·s aus der Dauerreihe. Eine Zeile gilt für die Zeit seit der vorigen;
    die letzte Sekunde ragt über das Ausschalten hinaus und zählt mit."""
    total, prev = 0.0, None
    for t, ma in con.execute(
            f"SELECT r.t_utc_ns, r.c{ch:d} FROM rms_1s r JOIN boots b ON b.boot_pk = r.boot_pk WHERE b.unit_id = ? "
            "AND r.t_utc_ns > ? AND r.t_utc_ns < ? ORDER BY r.t_utc_ns", (unit_id, t_on, t_off + step)):
        dt = step if prev is None else min(t - prev, step)
        total += (ma or 0) * dt / S
        prev = t
    return None if prev is None else round(total)


# ---------------------------------------------------------------- mehrphasige Geräte
def _group_phases(con: sqlite3.Connection, since: int) -> None:
    rows = con.execute(
        "SELECT id, unit_id, ch, device, kind, t_start_utc_ns AS t FROM v_events WHERE three_phase = 1 "
        "AND device IS NOT NULL AND t_start_utc_ns >= ? AND COALESCE(det, 0) != ? "
        "ORDER BY device, kind, t_start_utc_ns", (since - S, DET_TRIGGER)).fetchall()
    groups: list[list[sqlite3.Row]] = []
    for r in rows:
        g = groups[-1] if groups else None
        if (g and g[0]["device"] == r["device"] and g[0]["kind"] == r["kind"] and r["t"] - g[0]["t"] <= GROUP_NS
                and (r["unit_id"], r["ch"]) not in {(x["unit_id"], x["ch"]) for x in g}):
            g.append(r)
        else:
            groups.append([r])
    con.executemany("UPDATE event_checks SET group_event = ? WHERE event_id = ?",
                    [(g[0]["id"] if len(g) > 1 else None, r["id"]) for g in groups for r in g])
