"""Aufbereitung in nilm-proc (Softwareplan 6.5): Ein/Aus, Betriebszyklen, Lücken, Plausibilität,
mehrphasige Geräte.

``run`` bekommt je Einheit den Zeitpunkt, ab dem neue Daten da sind, und bildet nur den Teil
danach neu. Nachgesendete alte Daten aus dem Flash-Ring liegen weit zurück und ziehen den
Zeitpunkt entsprechend vor. Nichts wird an den Messdaten selbst geändert.

Eine andauernde Lücke steht ebenfalls in ``measurement_gaps``, mit dem Ende „jetzt“: jeder Lauf schreibt
sie fort, und die nachkommenden Daten ersetzen sie durch die endgültige oder lassen sie verschwinden.
"""

from __future__ import annotations

import sqlite3
import statistics
from collections.abc import Iterable
from dataclasses import dataclass
from itertools import pairwise

from . import db, monitor

S = 1_000_000_000  # 1 s in ns
# Bits von events.flags (FORMAT.md 3), FLAG_TEXT in derselben Reihenfolge.
F_OVERRANGE, F_CRC, F_MERGED, F_RAW, F_TIME_COARSE, F_GAP, F_TIMEOUT = (1 << i for i in range(7))
FLAG_TEXT = ("Übersteuerung", "CRC-Fehler", "zusammengefasst", "Rohdaten", "Zeit grob", "Lücke", "Zeitüberschreitung")
DET_TRIGGER = 255          # Prüfeingang, kein Schaltereignis (FORMAT.md 3)

IDLE_TOL_MA = 20           # [Festlegung] „≤ Ruhestrom“ heißt höchstens idle_ma + 20 mA (unter der Ansprechschwelle)
GAP_MIN_S = 3.0            # [Festlegung] kürzere Aussetzer (Neuaufbau der Kette, ≈ 1 s) sind keine Lücke
OPEN_GAP_MIN_NS = 300 * S  # [Festlegung] erst danach gilt eine andauernde Lücke; die Reihe kommt in Paketen
GROUP_NS = 100_000_000     # Plan 6.5: Phasen eines Geräts innerhalb von 100 ms
# In mA bzw. als Anteil von i_post; es gilt der größere der beiden Werte.
CHECK_ABS_MA, CHECK_REL = 50, 0.05   # [Festlegung] Toleranz i_post gegen den 1-s-Wert danach

# Zustände der Einheit, in denen nicht gemessen wird (FORMAT.md 6)
NO_MEASURE = {3: "ANALOG_AUS", 4: "ADC_FEHLER", 5: "AKKU_LEER", 6: "LAGER"}


def flag_text(flags: int, sep: str = ", ") -> str:
    """Flags eines Events als Text; „Rohdaten vorhanden“ fehlt, weil das kein Mangel ist.

    Args:
        flags: Bits aus ``events.flags``.
        sep: Trennzeichen zwischen den Hinweisen.
    """
    return sep.join(t for i, t in enumerate(FLAG_TEXT) if flags >> i & 1 and 1 << i != F_RAW)


def switching(kind: int, i_pre: int, i_post: int, idle_ma: int) -> str:
    """steigend aus dem Ruhestrom = ein, fallend in den Ruhestrom = aus, sonst Laständerung.

    Args:
        kind: 1 steigend, 2 fallend.
        i_pre: Effektivstrom vor dem Übergang in mA.
        i_post: Effektivstrom danach in mA.
        idle_ma: Ruhestrom des Kanals in mA (``channels.idle_ma``).

    Returns:
        ``"ein"``, ``"aus"`` oder ``"aenderung"``, wie in ``event_checks.switching``.
    """
    limit = idle_ma + IDLE_TOL_MA
    if kind == 1 and i_pre <= limit < i_post:
        return "ein"
    if kind == 2 and i_post <= limit < i_pre:
        return "aus"
    return "aenderung"


@dataclass(frozen=True)
class Cycle:
    """Betriebszyklus aus Ein- und Aus-Event; bei unpaarigen Events fehlt eine Seite."""

    on: sqlite3.Row | None  # Ein-Event, None: „Ein fehlt“
    off: sqlite3.Row | None  # Aus-Event, None: „Aus fehlt“ oder „läuft“
    note: str | None = None  # Auffälligkeit, None beim vollständigen Zyklus


def pair(events: Iterable[sqlite3.Row]) -> list[Cycle]:
    """Zeitlich geordnete Events eines Kanals (mit Spalte switching) zu Betriebszyklen.

    Args:
        events: Zeilen aus ``events`` mit ``event_checks.switching``. Laständerungen werden
            übergangen, sie beenden keinen Zyklus.

    Returns:
        Zyklen in zeitlicher Reihenfolge. Nur der letzte kann „läuft“ tragen; ein Ein ohne Aus vor
        einem weiteren Ein heißt „Aus fehlt“.
    """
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


def run(con: sqlite3.Connection, dirty: dict[int, int], now: int | None = None) -> dict[str, int]:
    """Bringt alle abgeleiteten Tabellen auf den Stand der Messdaten.

    Args:
        con: Verbindung zu nilm.db; ersetzt Zeilen in ``measurement_gaps``, ``event_checks`` und
            ``load_cycles``, je Einheit zwei Transaktionen.
        dirty: {unit_id: Zeitpunkt in ns UTC, ab dem es neue oder verschobene Daten gibt}.
        now: Bezugszeit in ns UTC, bis zu der andauernde Lücken aller Einheiten fortgeschrieben werden; ohne
            Angabe bleiben sie außen vor.

    Returns:
        Zahl der neu gebildeten Lücken (``gaps``) und Zyklen (``cycles``).
    """
    stats = {"gaps": 0, "cycles": 0}
    for unit_id, since in sorted(dirty.items()):
        step = _rms_step_ns(con, unit_id)
        with db.write_tx(con):
            # Lücken zuerst: _cycles prüft damit, ob ein Zyklus vollständig gemessen wurde.
            stats["gaps"] += _gaps(con, unit_id, since, step)
        with db.write_tx(con):
            _classify(con, unit_id, since, step)
            for ch in range(8):
                stats["cycles"] += _cycles(con, unit_id, ch, since, step)
    if dirty:
        with db.write_tx(con):
            _group_phases(con, min(dirty.values()))
    # Zuletzt und für alle Einheiten: gerade die, von denen nichts Neues kam, haben eine offene Lücke.
    if now is not None:
        for (unit_id,) in con.execute("SELECT unit_id FROM units ORDER BY unit_id").fetchall():
            _open_gap(con, unit_id, now)
    return stats


# ---------------------------------------------------------------- Lücken
def _gaps(con: sqlite3.Connection, unit_id: int, since: int, step: int) -> int:
    """Fehlende Sekunden der Dauerreihe als Intervalle, über Neustarts hinweg.

    Args:
        con: Verbindung mit offener Schreibtransaktion.
        unit_id: Kennung der Einheit.
        since: ab hier gibt es neue Daten, ns UTC.
        step: üblicher Abstand der Dauerreihe in ns.

    Returns:
        Zahl der eingetragenen Lücken.
    """
    # letzter Wert vor dem neuen Bereich, damit eine Lücke an der Naht gesehen wird
    start = con.execute(
        "SELECT MAX(r.t_utc_ns) FROM rms_1s r JOIN boots b ON b.boot_pk = r.boot_pk "
        "WHERE b.unit_id = ? AND r.t_utc_ns < ?", (unit_id, since)).fetchone()[0] or since
    con.execute("DELETE FROM measurement_gaps WHERE unit_id = ? AND to_utc_ns > ?", (unit_id, start))
    # Je Zeile der Vorgänger in der Zeit (LAG), auch über Epochen hinweg; übrig bleiben Paare mit mehr als
    # GAP_MIN_S Abstand: a = letzter Wert davor, t = erster danach, pa/pk = ihre Epochen.
    rows = con.execute(
        "SELECT a, t, pa, pk FROM (SELECT r.t_utc_ns AS t, LAG(r.t_utc_ns) OVER w AS a, r.boot_pk AS pk, "
        " LAG(r.boot_pk) OVER w AS pa FROM rms_1s r JOIN boots b ON b.boot_pk = r.boot_pk "
        " WHERE b.unit_id = ? AND r.t_utc_ns >= ? WINDOW w AS (ORDER BY r.t_utc_ns)) "
        "WHERE t - a > ?", (unit_id, start, round(GAP_MIN_S * S))).fetchall()
    # t ist das Ende eines Intervalls, die Messung setzt also schon einen Schritt früher wieder ein. Der
    # zweite Vergleich berücksichtigt einen eingestellten Abstand der Reihe über 1 s.
    found = [(unit_id, r["a"], r["t"] - step, _gap_reason(con, unit_id, r)) for r in rows
             if r["t"] - r["a"] > step + (GAP_MIN_S - 1) * S]
    con.executemany("INSERT OR REPLACE INTO measurement_gaps VALUES (?, ?, ?, ?)", found)
    return len(found)


def last_rms(con: sqlite3.Connection, unit_id: int) -> int | None:
    """Zeit des letzten Werts der Dauerreihe einer Einheit in ns UTC, None ohne Werte."""
    # Je Epoche ein Zugriff auf das Ende des Index rms_1s_utc; ein einfacher Join läse alle Zeilen.
    t = con.execute("SELECT MAX((SELECT MAX(r.t_utc_ns) FROM rms_1s r WHERE r.boot_pk = b.boot_pk)) "
                    "FROM boots b WHERE b.unit_id = ?", (unit_id,)).fetchone()[0]
    return None if t is None else int(t)


def _open_gap(con: sqlite3.Connection, unit_id: int, now: int) -> None:
    """Schreibt die andauernde Lücke einer Einheit fort oder entfernt sie (eine kurze Transaktion).

    Args:
        con: Verbindung zu nilm.db.
        unit_id: Kennung der Einheit.
        now: Bezugszeit in ns UTC, wird das vorläufige Ende der Lücke.

    Eine Einheit ganz ohne Dauerreihe bekommt keine Lücke, ihr Beginn wäre unbekannt.
    """
    last = last_rms(con, unit_id)
    if last is None:
        return
    limit = max(OPEN_GAP_MIN_NS, 60 * _rms_step_ns(con, unit_id))  # zwei Pakete zu 30 Werten
    is_open = now - last > limit
    # Nur eine offene Lücke endet nach dem letzten Wert.
    old = con.execute("SELECT 1 FROM measurement_gaps WHERE unit_id = ? AND to_utc_ns > ?", (unit_id, last)).fetchone()
    if not is_open and old is None:
        return
    with db.write_tx(con):
        con.execute("DELETE FROM measurement_gaps WHERE unit_id = ? AND to_utc_ns > ?", (unit_id, last))
        if is_open:
            con.execute("INSERT OR REPLACE INTO measurement_gaps VALUES (?, ?, ?, ?)",
                        (unit_id, last, now, _open_reason(con, unit_id, now, limit)))


def _open_reason(con: sqlite3.Connection, unit_id: int, now: int, limit: int) -> str:
    """Vorläufiger Grund einer andauernden Lücke.

    Args:
        con: Verbindung zu nilm.db, wird nur gelesen.
        unit_id: Kennung der Einheit.
        now: Bezugszeit in ns UTC.
        limit: ab dieser Zeit ohne Paket gilt der Kontakt als abgerissen, ns.

    Returns:
        Der zuletzt gemeldete Zustand ohne Messung, sonst „kein Kontakt“ (die Einheit misst wahrscheinlich
        weiter und sendet nach), „kein Zeitabgleich“ (Werte sind da, aber ohne UTC-Zeit) oder „Daten stehen aus“
        (Kontakt besteht, die Reihe fehlt oder wird noch nachgesendet).
    """
    st = monitor.latest_status(con, unit_id)
    if st is not None and st["state"] in NO_MEASURE:
        return NO_MEASURE[st["state"]]
    seen = con.execute("SELECT last_seen_utc_ns FROM units WHERE unit_id = ?", (unit_id,)).fetchone()[0]
    if now - (seen or 0) > limit:
        return "kein Kontakt"
    if con.execute("SELECT 1 FROM rms_1s WHERE boot_pk = ? AND t_utc_ns IS NULL LIMIT 1",
                   (monitor.current_boot(con, unit_id),)).fetchone():
        return "kein Zeitabgleich"
    return "Daten stehen aus"


def _rms_step_ns(con: sqlite3.Connection, unit_id: int) -> int:
    """Üblicher Abstand der Dauerreihe, aus den letzten 600 Zeilen (op.rms_interval_ms ist einstellbar).

    Args:
        con: Verbindung zu nilm.db, wird nur gelesen.
        unit_id: Kennung der Einheit.

    Returns:
        Häufigster Abstand, auf ganze Sekunden gerundet, in ns; mindestens 1 s.
    """
    # Jüngste Epoche der Einheit, die überhaupt eine Dauerreihe hat.
    t = [r[0] for r in con.execute(
        "SELECT t_us FROM rms_1s WHERE boot_pk = (SELECT MAX(b.boot_pk) FROM boots b WHERE b.unit_id = ? "
        " AND EXISTS (SELECT 1 FROM rms_1s r WHERE r.boot_pk = b.boot_pk)) ORDER BY t_us DESC LIMIT 600",
        (unit_id,))]
    d = [round((a - b) / 1e6) for a, b in pairwise(t)]
    return max(1, statistics.mode(d) if d else 1) * S


def _gap_reason(con: sqlite3.Connection, unit_id: int, gap: sqlite3.Row) -> str:
    """Grund einer Lücke: gemeldeter Zustand ohne Messung, sonst „Neustart“ oder „Daten fehlen“.

    Args:
        con: Verbindung zu nilm.db, wird nur gelesen.
        unit_id: Kennung der Einheit.
        gap: Zeile mit letztem Wert davor (``a``, ``pa``) und erstem danach (``t``, ``pk``), jeweils
            Zeit in ns UTC und Epoche.
    """
    # Empfangszeit genügt: der Status kommt bei jedem Zustandswechsel sofort
    row = con.execute(
        "SELECT s.state FROM status_log s JOIN boots b ON b.boot_pk = s.boot_pk WHERE b.unit_id = ? "
        "AND s.state IN (3, 4, 5, 6) AND s.received_utc_ns BETWEEN ? AND ? ORDER BY s.received_utc_ns LIMIT 1",
        (unit_id, gap["a"] - 10 * S, gap["t"] + 10 * S)).fetchone()
    if row is not None:
        return NO_MEASURE[row["state"]]
    return "Neustart" if gap["pa"] != gap["pk"] else "Daten fehlen"


# ---------------------------------------------------------------- Events
def _classify(con: sqlite3.Connection, unit_id: int, since: int, step: int) -> None:
    """Einordnung und Vergleich mit der Dauerreihe. Der Wert danach fehlt anfangs oft noch,
    deshalb werden auch Events kurz vor ``since`` neu geprüft: zwei Minuten und fünf Schritte der Reihe.

    Args:
        con: Verbindung mit offener Schreibtransaktion; schreibt in ``event_checks``.
        unit_id: Kennung der Einheit.
        since: ab hier gibt es neue Daten, ns UTC.
        step: üblicher Abstand der Dauerreihe in ns.
    """
    # Je Event mit UTC-Zeit: Messwerte, Ruhestrom aus der gültigen Kanalzuordnung und next_us = Beginn des
    # nächsten Events auf demselben Kanal. Flanken am Prüfeingang zählen dabei nicht.
    rows = con.execute(
        "SELECT id, boot_pk, ch, kind, flags, COALESCE(dur_ms, 0) AS dur_ms, t_start_us, "
        "COALESCE(i_pre_ma, 0) AS i_pre_ma, COALESCE(i_post_ma, 0) AS i_post_ma, "
        "COALESCE(idle_ma, 0) AS idle_ma, "
        "(SELECT MIN(n.t_start_us) FROM events n WHERE n.boot_pk = v.boot_pk AND n.ch = v.ch "
        " AND n.t_start_us > v.t_start_us AND COALESCE(n.det, 0) != :trig) AS next_us "
        "FROM v_events v WHERE unit_id = :u AND t_start_utc_ns >= :since AND COALESCE(det, 0) != :trig",
        {"u": unit_id, "since": since - 120 * S - 5 * step, "trig": DET_TRIGGER}).fetchall()
    out = []
    for r in rows:
        # Bei Zeitüberschreitung oder Lücke im Block ist i_post bzw. das Ende des Übergangs nicht verlässlich,
        # ein Vergleich würde nichts aussagen.
        after = None if r["flags"] & (F_TIMEOUT | F_GAP) else _rms_after(con, r, step // 1000)
        ok = None
        if after is not None:
            ok = int(abs(after - r["i_post_ma"]) <= max(CHECK_ABS_MA, CHECK_REL * r["i_post_ma"]))
        out.append((r["id"], switching(r["kind"], r["i_pre_ma"], r["i_post_ma"], r["idle_ma"]), after, ok))
    con.executemany(
        "INSERT INTO event_checks (event_id, switching, i_rms_after_ma, plausible) VALUES (?, ?, ?, ?) "
        "ON CONFLICT (event_id) DO UPDATE SET switching = excluded.switching, "
        "i_rms_after_ma = excluded.i_rms_after_ma, plausible = excluded.plausible", out)


def _rms_after(con: sqlite3.Connection, e: sqlite3.Row, step_us: int) -> int | None:
    """Erster Wert der Dauerreihe, dessen Intervall ganz zwischen Übergangsende und nächstem Event liegt.

    Args:
        con: Verbindung zu nilm.db, wird nur gelesen.
        e: Zeile aus ``_classify`` mit ``next_us`` = Beginn des nächsten Events auf dem Kanal.
        step_us: üblicher Abstand der Dauerreihe in µs.

    Returns:
        Effektivstrom in mA oder None, wenn kein passender Wert da ist.
    """
    # t_us ist das Ende des Intervalls: ab end + step liegt es ganz hinter dem Übergang. Ein früheres enthielte
    # noch den Strom davor, bei 10-s-Werten erschiene das Event dann zu Unrecht als unplausibel.
    # Gerechnet wird in Einheitenzeit, die Unsicherheit der UTC-Zeit spielt so keine Rolle.
    end = e["t_start_us"] + e["dur_ms"] * 1000
    last = e["next_us"] if e["next_us"] is not None else end + 5 * step_us
    row = con.execute(f"SELECT c{e['ch']:d} FROM rms_1s WHERE boot_pk = ? AND t_us >= ? AND t_us <= ? "
                      "ORDER BY t_us LIMIT 1", (e["boot_pk"], end + step_us, last)).fetchone()
    return None if row is None else row[0]


def _cycles(con: sqlite3.Connection, unit_id: int, ch: int, since: int, step: int) -> int:
    """Bildet die Betriebszyklen eines Kanals ab ``since`` neu.

    Args:
        con: Verbindung mit offener Schreibtransaktion; ersetzt Zeilen in ``load_cycles``.
        unit_id: Kennung der Einheit.
        ch: Kanal 0 bis 7.
        since: ab hier gibt es neue Daten, ns UTC.
        step: üblicher Abstand der Dauerreihe in ns.

    Returns:
        Zahl der eingetragenen Zyklen.
    """
    # Zyklen überlappen nicht: neue Daten ab ``since`` können nur den letzten davor noch ändern.
    # Maßgeblich ist die aktuelle Zeit des Events, sie kann seit dem letzten Lauf verfeinert sein.
    # Gespeicherte Zyklen, neueste zuerst, mit der heutigen Zeit ihres ersten Events. Gelöscht werden alle ab
    # ``since`` und der eine davor; dessen Beginn ist der Start der Neubildung.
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
        # Sprunghöhe beim Einschalten; fehlt das Ein-Event, ersatzweise die beim Ausschalten.
        delta = c.on["i_post_ma"] - c.on["i_pre_ma"] if c.on else c.off["i_pre_ma"] - c.off["i_post_ma"]  # type: ignore[index]
        note, charge = c.note, None
        if t_on is not None and t_off is not None:
            charge = _charge(con, unit_id, ch, t_on, t_off, step)
            # Überlappt eine Lücke den Zyklus, ist die Ladung zu klein, und ein Aus und Ein dazwischen kann
            # unbemerkt geblieben sein.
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
    die letzte Sekunde ragt über das Ausschalten hinaus und zählt mit.

    Args:
        con: Verbindung zu nilm.db, wird nur gelesen.
        unit_id: Kennung der Einheit.
        ch: Kanal 0 bis 7.
        t_on: Einschaltzeit in ns UTC.
        t_off: Ausschaltzeit in ns UTC.
        step: üblicher Abstand der Dauerreihe in ns.

    Returns:
        Ladung in mA·s oder None, wenn für den Zyklus keine Werte da sind.
    """
    total, prev = 0.0, None
    for t, ma in con.execute(
            f"SELECT r.t_utc_ns, r.c{ch:d} FROM rms_1s r JOIN boots b ON b.boot_pk = r.boot_pk WHERE b.unit_id = ? "
            "AND r.t_utc_ns > ? AND r.t_utc_ns < ? ORDER BY r.t_utc_ns", (unit_id, t_on, t_off + step)):
        # Höchstens ein Schritt je Zeile: über eine Lücke wird nicht hochgerechnet.
        dt = step if prev is None else min(t - prev, step)
        total += (ma or 0) * dt / S
        prev = t
    return None if prev is None else round(total)


# ---------------------------------------------------------------- mehrphasige Geräte
def _group_phases(con: sqlite3.Connection, since: int) -> None:
    """Fasst gleichzeitige Events der Phasen eines Geräts zusammen (``event_checks.group_event``).

    Args:
        con: Verbindung mit offener Schreibtransaktion.
        since: ab hier gibt es neue Daten, ns UTC; gilt für alle Einheiten gemeinsam.

    Eine Gruppe hat dasselbe Gerät und dieselbe Richtung, jeden Kanal höchstens einmal und reicht vom
    ersten Event 100 ms weit. Alle Mitglieder zeigen auf das erste Event; ein einzelnes bleibt NULL.
    Die Kanäle dürfen an verschiedenen Einheiten liegen.
    """
    # Erst alle Gruppen des Bereichs auflösen: ein Kanal, der nicht mehr zu einem mehrphasigen Gerät gehört, kommt
    # in der Abfrage unten nicht mehr vor und behielte sonst seine alte Gruppe.
    con.execute("UPDATE event_checks SET group_event = NULL WHERE group_event IS NOT NULL AND event_id IN "
                "(SELECT id FROM events WHERE t_start_utc_ns >= ?)", (since - S,))
    # Events mehrphasiger Geräte, je Gerät und Richtung zeitlich geordnet: zusammengehörige stehen direkt
    # hintereinander, ein Durchgang genügt.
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
                    [(g[0]["id"], r["id"]) for g in groups if len(g) > 1 for r in g])
