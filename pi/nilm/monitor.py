"""Überwachung der Einheiten (Softwareplan 6.5, F-PI-08): Warnungen bestimmen, in ``alerts``
festhalten (Beginn und Ende) und für ``nilm status`` bereitstellen."""

from __future__ import annotations

import logging
import sqlite3
from dataclasses import dataclass

from . import db

log = logging.getLogger("nilm.monitor")

MIN = 60 * 10**9  # 1 min in ns
NO_CONTACT_NS = 30 * MIN         # Plan 6.5
# Grenzen für Ladestand und Füllstand der Flash-Ringe in % (Plan 6.5).
SOC_LOW_PCT = 20
FILL_HIGH_PCT = 80
NO_TIME_NS = 30 * MIN            # [Festlegung] so lange darf ein Event auf seine UTC-Zeit warten
COUNTER_WINDOW_NS = 60 * MIN     # [Festlegung] Anstieg der Zähler innerhalb dieser Zeit
CFG_PENDING_NS = 30 * MIN        # [Festlegung] so lange darf die Einheit für eine neue Konfiguration brauchen
CFG_SEEN_NS = 5 * MIN            # [Festlegung] und so lange mindestens nach der ersten Meldung seit dem Ablegen
RESTART_WINDOW_NS = 24 * 60 * MIN  # so lange wird ein unerwarteter Neustart gemeldet

# Klartext zu status_log.state, Index = Wert (FORMAT.md 6).
STATES = ("START", "INBETRIEBNAHME", "MESSEN", "ANALOG_AUS", "ADC_FEHLER", "AKKU_LEER", "LAGER")
# Klartext zu boots.reset_reason, Index = Wert (FORMAT.md 6).
RESET_REASONS = ("unbekannt", "Einschalten", "Reset-Pin", "Watchdog", "Software", "Unterspannung", "CPU-Fehler",
                 "Wecken aus System OFF")
UNEXPECTED_RESETS = (3, 5, 6)  # Watchdog, Unterspannung, CPU-Fehler: niemand hat sie ausgelöst
# Zähler, deren Anstieg auf Datenverlust oder einen Fehler zeigt. Sendefehler und
# MAC-Wiederholungen gehören zum Normalbetrieb und stehen nur in ``nilm status``.
COUNTERS = {"cnt_crc": "CRC-Fehler am ADC", "cnt_lost_blocks": "verlorene Blöcke",
            "cnt_chain_restart": "Neuaufbauten der Erfassung", "cnt_overflow": "überschriebene Daten"}


@dataclass(frozen=True)
class Alert:
    """Eine zurzeit bestehende Warnung."""

    unit_id: int  # Kennung der Einheit
    kind: str  # Art, zusammen mit unit_id eindeutig, z. B. "akku" oder "cnt_crc"
    text: str  # Meldung für Menschen, darf sich ändern, solange die Warnung besteht


def state_text(state: int | None) -> str:
    """Betriebszustand als Text; ein unbekannter Wert als Zahl, None als Gedankenstrich."""
    return "–" if state is None else STATES[state] if state < len(STATES) else str(state)


def reset_text(reason: int | None) -> str:
    """Grund des Neustarts als Text; None heißt, dass das Hello der Epoche nie ankam."""
    if reason is None:
        return "Grund nicht gemeldet"
    return RESET_REASONS[reason] if reason < len(RESET_REASONS) else str(reason)


def current_boot(con: sqlite3.Connection, unit_id: int) -> int | None:
    """``boot_pk`` der laufenden, sonst der jüngsten Epoche einer Einheit; None ohne Epoche.

    ``boots.first_seen_utc_ns`` genügt dafür nicht: Daten einer alten Epoche können erst aus dem Flash kommen,
    wenn die neue schon läuft. Status und Zeitabgleich sendet die Einheit dagegen nur für die laufende.
    """
    # Jüngste Zeile je Epoche über die laufende Nummer, das geht über den Index statt über alle Zeilen.
    row = con.execute(
        "SELECT boot_pk FROM boots b WHERE unit_id = ? ORDER BY MAX("
        "COALESCE((SELECT s.received_utc_ns FROM status_log s WHERE s.boot_pk = b.boot_pk "
        " ORDER BY s.seq DESC LIMIT 1), 0), "
        "COALESCE((SELECT x.t2_utc_ns FROM sync_exchanges x WHERE x.boot_pk = b.boot_pk "
        " AND x.t2_utc_ns IS NOT NULL ORDER BY x.seq DESC LIMIT 1), 0)) DESC, first_seen_utc_ns DESC LIMIT 1",
        (unit_id,)).fetchone()
    return None if row is None else int(row[0])


def boot_start(con: sqlite3.Connection, boot_pk: int) -> int:
    """Startzeit einer Epoche in ns UTC, auf Übertragungsdauer und 1 s genau.

    Empfangszeit minus Laufzeit der Einheit; der kleinste Wert hatte die kürzeste Verzögerung. Ohne Status
    gilt der erste Empfang aus dieser Epoche.
    """
    return int(con.execute(
        "SELECT COALESCE((SELECT MIN(received_utc_ns - uptime_s * 1000000000) FROM status_log WHERE boot_pk = :b), "
        "(SELECT first_seen_utc_ns FROM boots WHERE boot_pk = :b), 0)", {"b": boot_pk}).fetchone()[0])


def latest_status(con: sqlite3.Connection, unit_id: int) -> sqlite3.Row | None:
    """Zuletzt empfangene Statusmeldung einer Einheit über alle Epochen, None ohne Meldung."""
    row: sqlite3.Row | None = con.execute(
        "SELECT s.* FROM status_log s JOIN boots b ON b.boot_pk = s.boot_pk WHERE b.unit_id = ? "
        "ORDER BY s.received_utc_ns DESC, s.id DESC LIMIT 1", (unit_id,)).fetchone()
    return row


def counter_rise(con: sqlite3.Connection, st: sqlite3.Row) -> dict[str, int]:
    """Anstieg je Zähler gegenüber dem ältesten Status derselben Epoche im Zeitfenster (u16, läuft über).

    Args:
        con: Verbindung zu nilm.db, wird nur gelesen.
        st: Statuszeile, mit der verglichen wird (``latest_status``).

    Returns:
        {Spalte: Anstieg} für alle Zähler aus ``COUNTERS``. Der Vergleich bleibt in der Epoche,
        weil die Zähler nach einem Neustart wieder bei 0 beginnen.
    """
    old = con.execute(
        "SELECT * FROM status_log WHERE boot_pk = ? AND received_utc_ns >= ? ORDER BY received_utc_ns, id LIMIT 1",
        (st["boot_pk"], st["received_utc_ns"] - COUNTER_WINDOW_NS)).fetchone()
    # & 0xFFFF macht aus der Differenz auch über den Überlauf des u16 den richtigen Anstieg.
    return {c: ((st[c] or 0) - (old[c] or 0)) & 0xFFFF for c in COUNTERS} if old is not None else {}


def _config_pending(con: sqlite3.Connection, unit_id: int, st: sqlite3.Row) -> str | None:
    """Meldung, wenn die Einheit eine hinterlegte Konfiguration nicht übernimmt, sonst None.

    Args:
        con: Verbindung zu nilm.db, wird nur gelesen.
        unit_id: Kennung der Einheit.
        st: letzte Statusmeldung.

    Verlangt eine Meldung über ``CFG_PENDING_NS`` nach dem Ablegen und eine frühere, ebenfalls danach: Eine
    Einheit, die lange fort war, meldet beim ersten Kontakt noch den alten Stand und holt den neuen erst dann.
    """
    cfg = con.execute("SELECT cfg_ver, created_utc_ns FROM config_versions WHERE unit_id = ? "
                      "ORDER BY cfg_ver DESC LIMIT 1", (unit_id,)).fetchone()
    if cfg is None or st["cfg_ver"] is None or st["cfg_ver"] == cfg["cfg_ver"]:
        return None
    first = con.execute(
        "SELECT MIN(s.received_utc_ns) FROM status_log s JOIN boots b ON b.boot_pk = s.boot_pk "
        "WHERE b.unit_id = ? AND s.received_utc_ns >= ?", (unit_id, cfg["created_utc_ns"])).fetchone()[0]
    last = st["received_utc_ns"]
    if first is None or last - cfg["created_utc_ns"] <= CFG_PENDING_NS or last - first < CFG_SEEN_NS:
        return None
    return f"meldet Konfiguration {st['cfg_ver']} statt {cfg['cfg_ver']}, vermutlich abgelehnt (Log der Einheit)"


def evaluate(con: sqlite3.Connection, now: int) -> list[Alert]:
    """Bestimmt alle Warnungen, die jetzt gelten; schreibt nichts.

    Args:
        con: Verbindung zu nilm.db.
        now: Bezugszeit in ns UTC.

    Returns:
        Warnungen, geordnet nach Einheit.
    """
    out: list[Alert] = []
    for u in con.execute("SELECT unit_id, last_seen_utc_ns FROM units ORDER BY unit_id").fetchall():
        uid = u["unit_id"]

        def add(kind: str, text: str, uid: int = uid) -> None:
            """Hängt eine Warnung an; ``uid`` ist als Vorgabewert an den Schleifendurchlauf gebunden."""
            out.append(Alert(uid, kind, text))

        silent = now - (u["last_seen_utc_ns"] or 0)
        if silent > NO_CONTACT_NS:
            add("kontakt", f"seit {silent // MIN} min kein Kontakt")
        # Events, die länger als NO_TIME_NS da sind und noch keine UTC-Zeit haben: der Epoche fehlt ein
        # Zeitabgleich. Kurz nach dem Empfang ist das normal, nilm-proc läuft nur alle 60 s. Nur die laufende
        # Epoche: einer beendeten kann niemand mehr helfen, die Warnung bliebe für immer stehen.
        no_time = con.execute(
            "SELECT COUNT(*) FROM events WHERE +boot_pk = ? AND t_start_utc_ns IS NULL AND received_utc_ns < ?",
            (current_boot(con, uid), now - NO_TIME_NS)).fetchone()[0]
        if no_time:
            add("zeit", f"{no_time} Events ohne UTC-Zeit")
        # Vorauswahl über den ersten Empfang; der liegt nie vor dem Start.
        crashes = [(t, r["reset_reason"]) for r in con.execute(
            f"SELECT boot_pk, reset_reason FROM boots WHERE unit_id = ? AND first_seen_utc_ns > ? "
            f"AND reset_reason IN ({', '.join(map(str, UNEXPECTED_RESETS))})", (uid, now - RESTART_WINDOW_NS))
            if (t := boot_start(con, r["boot_pk"])) > now - RESTART_WINDOW_NS]
        if crashes:
            add("neustart", f"{len(crashes)} unerwartete Neustarts in 24 h, zuletzt {reset_text(max(crashes)[1])}")
        st = latest_status(con, uid)
        if st is None:
            continue
        # ANALOG_AUS, ADC_FEHLER, AKKU_LEER. LAGER (6) ist gewollt und keine Warnung.
        if st["state"] in (3, 4, 5):
            add("zustand", f"misst nicht: {state_text(st['state'])}")
        if text := _config_pending(con, uid, st):
            add("konfig", text)
        # 255 = unbekannt (FORMAT.md 6) liegt über der Grenze und löst keine Warnung aus.
        if st["soc_pct"] is not None and st["soc_pct"] < SOC_LOW_PCT:
            add("akku", f"Akku bei {st['soc_pct']} % ({st['vbat_mv']} mV)")
        for col, name in (("fill_ev_pct", "Events"), ("fill_rms_pct", "RMS"), ("fill_raw_pct", "Rohdaten")):
            if (st[col] or 0) > FILL_HIGH_PCT:
                add("speicher_" + col[5:-4], f"Speicher für {name} zu {st[col]} % voll")
        for col, rise in counter_rise(con, st).items():
            if rise:
                add(col, f"{COUNTERS[col]}: +{rise} in der letzten Stunde")
    return out


def update(con: sqlite3.Connection, now: int | None = None) -> list[Alert]:
    """Warnungen fortschreiben; Beginn und Ende kommen einmal ins Log.

    Args:
        con: Verbindung zu nilm.db; schreibt in ``alerts`` (eigene Transaktion).
        now: Bezugszeit in ns UTC; ohne Angabe die aktuelle Zeit.

    Returns:
        Die zurzeit bestehenden Warnungen.
    """
    now = db.now_ns() if now is None else now
    current = evaluate(con, now)
    active = {(a.unit_id, a.kind): a for a in current}
    # Offene Zeilen des letzten Laufs. Der Abgleich mit ``active`` ergibt neu, fortbestehend, beendet.
    known = {(r["unit_id"], r["kind"]): r["id"] for r in con.execute(
        "SELECT id, unit_id, kind FROM alerts WHERE cleared_utc_ns IS NULL")}
    with db.write_tx(con):
        for key, a in active.items():
            if key in known:
                con.execute("UPDATE alerts SET text = ? WHERE id = ?", (a.text, known[key]))
            else:
                log.warning("Einheit %d: %s", a.unit_id, a.text)
                con.execute("INSERT INTO alerts (unit_id, kind, text, since_utc_ns) VALUES (?, ?, ?, ?)",
                            (a.unit_id, a.kind, a.text, now))
        for key, alert_id in known.items():
            if key not in active:
                log.info("Einheit %d: Warnung „%s“ beendet", *key)
                con.execute("UPDATE alerts SET cleared_utc_ns = ? WHERE id = ?", (now, alert_id))
    return current
