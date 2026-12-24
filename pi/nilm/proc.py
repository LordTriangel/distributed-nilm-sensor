"""nilm-proc: Uhrmodell je Epoche und UTC-Umrechnung (Softwareplan 6.4), danach die
Aufbereitung (prep.py, 6.5) und die Überwachung (monitor.py).

Ablauf je boot_pk:
1. Austausche mit allen vier Zeitstempeln zu Serien gruppieren (Abstand der
   t1 > BURST_GAP_US beginnt eine neue Serie) und je Serie den mit der
   kleinsten Laufzeit wählen.
2. Serien verwerfen, deren Mindestlaufzeit über min(1,3 × Median, Median + 5 ms)
   der letzten 20 Serien liegt.
3. Stützpunkt je Serie: Einheitenzeit (t1 + t4)/2, UTC (t2 + t3)/2, Laufzeit.
4. Stückweise lineares Modell: je Abschnitt zwischen zwei Stützpunkten eine
   gewichtete Gerade (Gewicht 1/Laufzeit²) über die Stützpunkte im Fenster
   ±30 min um die Mitte des Abschnitts; davor und dahinter extrapoliert. Liegen
   die beiden begrenzenden Stützpunkte weiter auseinander, wird allein zwischen
   ihnen interpoliert.
5. Events und RMS-Zeilen umrechnen; ein Event gilt als endgültig, sobald ein
   späterer Stützpunkt existiert (utc_final = 1). RMS-Zeilen werden neu gerechnet,
   solange sich ihr Abschnitt noch ändert.
6. Zuletzt die geänderten Abschnitte speichern. Bricht ein Lauf vorher ab, findet
   der nächste dieselben Änderungen wieder und holt alles nach.

Epochen, zu denen seit dem letzten Lauf nichts dazukam, werden übersprungen.

Ein Laufintervall (systemd-Timer, 60 s) ruft ``run_once`` auf.
"""

from __future__ import annotations

import bisect
import logging
import math
import sqlite3
import statistics
from dataclasses import dataclass

from . import db, monitor, prep

log = logging.getLogger("nilm.proc")

BURST_GAP_US = 5_000_000            # [Festlegung] Serie = Anfragen mit < 5 s Abstand (8 × 150 ms, Plan 8.4)
OUTLIER_WINDOW = 20                 # Plan 6.4: Median über die letzten 20 Serien
OUTLIER_FACTOR = 1.3  # Grenze relativ zum Median, greift bei kurzen Laufzeiten
OUTLIER_ADD_US = 5_000  # Grenze absolut (5 ms), greift bei Medianen über ≈ 17 ms
FIT_HALF_WINDOW_US = 30 * 60 * 1_000_000  # ±30 min in µs (Plan 6.4)
EXTRAP_RATE_FIT = 5e-6              # [Festlegung] Unsicherheit der Rate beim Extrapolieren, ≥ 2 Punkte,
                                    # und in langen Lücken zwischen zwei Stützpunkten
EXTRAP_RATE_SINGLE = 100e-6         # [Festlegung] nur 1 Punkt: Rate unbekannt (gemessen bis +51 ppm, Plan 8.1)
T_END = (1 << 63) - 1  # offenes Ende des letzten Abschnitts: größte Ganzzahl in SQLite
CHUNK = 1000                        # Zeilen je Transaktion (Plan 6.2)


@dataclass(frozen=True)
class Point:
    """Stützpunkt des Uhrmodells: ein gewählter Austausch als Zeitpaar.

    Die Mitte aus Senden und Empfangen hebt gleich lange Hin- und Rückwege auf. Der verbleibende Fehler
    ist die halbe Differenz der beiden Wege, höchstens also die halbe Laufzeit.
    """

    x_us: float     # Einheitenzeit (t1 + t4)/2
    y_ns: int       # UTC (t2 + t3)/2, ganzzahlig: als float64 wären es nur 256 ns Auflösung
    rtt_us: float  # Laufzeit (t4 − t1) − (t3 − t2) in µs, bestimmt Gewicht und Unsicherheit


@dataclass(frozen=True)
class Segment:
    """Abschnitt des Uhrmodells, entspricht einer Zeile in ``clock_segments``."""

    from_us: int  # Beginn in Einheitenzeit, eingeschlossen
    to_us: int  # Ende in Einheitenzeit
    utc0_ns: int  # UTC bei us0
    us0: int  # Bezugspunkt in Einheitenzeit, Mitte des Regressionsfensters
    rate_ppb: int  # Korrektur der Einheitenuhr in 1e-9; negativ, wenn sie vorgeht
    resid_rms_us: float  # Reststreuung der Stützpunkte um die Gerade
    n_points: int  # Stützpunkte in der Geraden; 1 heißt Nennrate angenommen
    final: bool  # Gerade ändert sich nicht mehr; nicht dasselbe wie events.utc_final
    rtt_us: float   # größere Laufzeit der begrenzenden Stützpunkte

    def utc(self, t_us: int) -> int:
        """Rechnet eine Einheitenzeit in µs in UTC (ns) um."""
        # Nur die Differenz zu us0 läuft durch float64, der große UTC-Wert bleibt ganzzahlig.
        return self.utc0_ns + round((t_us - self.us0) * 1000 * (1 + self.rate_ppb / 1e9))


def select_points(exchanges: list[tuple[int, int, int, int, int]]) -> tuple[list[Point], list[int], list[int]]:
    """exchanges: (seq, t1_us, t2_utc_ns, t3_utc_ns, t4_us), nach t1 sortiert.

    Liefert die Stützpunkte, je Austausch die Seriennummer und die seq der gewählten Austausche.

    Eine lange Laufzeit entsteht durch Warten (Poll-Takt der schlafenden Einheit, Wiederholungen im
    Funk), meist nur in einer Richtung. Der schnellste Austausch einer Serie hat deshalb die kleinste
    Asymmetrie und liefert den besten Stützpunkt; die übrigen bleiben ungenutzt.
    """
    bursts: list[list[tuple[int, float, Point]]] = []
    burst_of: list[int] = []
    last_t1 = None
    for seq, t1, t2, t3, t4 in exchanges:
        if last_t1 is None or t1 - last_t1 > BURST_GAP_US:
            bursts.append([])
        last_t1 = t1
        # t4 − t1 in der Uhr der Einheit, davon ab die Bearbeitungszeit am Pi (ns → µs).
        rtt = (t4 - t1) - (t3 - t2) / 1000
        bursts[-1].append((seq, rtt, Point((t1 + t4) / 2, (t2 + t3) // 2, rtt)))
        burst_of.append(len(bursts) - 1)
    minima = [min(b, key=lambda e: e[1]) for b in bursts]
    points, used = [], []
    # Ausreißerregel: war selbst der schnellste Austausch deutlich langsamer als üblich, ist die ganze Serie
    # verdächtig. Der Median läuft über höchstens 20 Serien bis zur aktuellen; neue Serien ändern das Urteil
    # über alte deshalb nicht.
    for k, (seq, rtt, p) in enumerate(minima):
        med = statistics.median(m[1] for m in minima[max(0, k - OUTLIER_WINDOW + 1):k + 1])
        if rtt <= min(OUTLIER_FACTOR * med, med + OUTLIER_ADD_US):
            points.append(p)
            used.append(seq)
    return points, burst_of, used


def _fit(win: list[Point], center: float) -> tuple[int, float, float, int]:
    """Gewichtete Gerade durch die Stützpunkte eines Fensters.

    Liefert (UTC bei center in ns, Steigung b in ns/µs, Reststreuung in µs, Zahl der Punkte).

    Args:
        win: Stützpunkte im Fenster, mindestens einer.
        center: Mitte des Fensters in Einheitenzeit, µs.
    """
    y_ref = win[0].y_ns  # klein rechnen, damit float64 die ns trägt
    xs = [p.x_us - center for p in win]
    ys = [float(p.y_ns - y_ref) for p in win]
    # Gewicht 1/Laufzeit²: die Unsicherheit eines Punkts wächst mit seiner Laufzeit, und in der gewichteten
    # Regression zählt jeder Punkt mit dem Kehrwert der Varianz.
    w = [1 / max(p.rtt_us, 1.0) ** 2 for p in win]
    sw = sum(w)
    mx = sum(wi * x for wi, x in zip(w, xs)) / sw
    my = sum(wi * y for wi, y in zip(w, ys)) / sw
    sxx = sum(wi * (x - mx) ** 2 for wi, x in zip(w, xs))
    # Steigung = gewichtete Kovarianz / gewichtete Varianz, b in ns UTC je µs Einheitenzeit.
    b = (sum(wi * (x - mx) * (y - my) for wi, x, y in zip(w, xs, ys)) / sxx
         if len(win) >= 2 and sxx > 0 else 1000.0)  # sonst Nennrate 1 µs = 1000 ns
    a = my - b * mx
    # Gewichtete Reststreuung, von ns in µs.
    resid = math.sqrt(sum(wi * (y - a - b * x) ** 2 for wi, x, y in zip(w, xs, ys)) / sw) / 1000
    return y_ref + round(a), b, resid, len(win)


def build_segments(points: list[Point], epoch_closed: bool = False) -> list[Segment]:
    """Abschnitte vor dem ersten, zwischen je zwei und nach dem letzten Stützpunkt.

    Args:
        points: Stützpunkte einer Epoche in beliebiger Reihenfolge.
        epoch_closed: True, wenn die Einheit schon neu gestartet ist und keine Punkte mehr folgen.

    Returns:
        Bei n Punkten n + 1 aneinandergrenzende Abschnitte von 0 bis ``T_END``, ohne Punkte [].
    """
    if not points:
        return []
    pts = sorted(points, key=lambda p: p.x_us)
    xs = [p.x_us for p in pts]
    x_last = xs[-1]

    def seg(lo: int, hi: int, i: int, j: int, extrapolated_end: bool = False) -> Segment:
        """Passt die Gerade für einen Abschnitt an und verpackt sie als ``Segment``.

        Args:
            lo: Beginn in µs.
            hi: Ende in µs.
            i: Nummer des begrenzenden Stützpunkts davor.
            j: Nummer des begrenzenden Stützpunkts danach; am Rand derselbe wie i.
            extrapolated_end: True beim offenen letzten Abschnitt; der bleibt vorläufig.
        """
        center = (xs[i] + xs[j]) / 2
        # xs ist sortiert: die Grenzen des Fensters per Halbierung suchen statt alle Punkte zu prüfen. Die
        # begrenzenden Punkte i und j gehören immer dazu; bei einer Lücke über 60 min lägen sie sonst beide
        # außerhalb und die Rate wäre unbekannt.
        a = min(bisect.bisect_left(xs, center - FIT_HALF_WINDOW_US), i)
        e = max(bisect.bisect_right(xs, center + FIT_HALF_WINDOW_US), j + 1)
        utc_c, b, resid, n = _fit(pts[a:e], center)
        us0 = round(center)
        # endgültig, wenn kein späterer Stützpunkt mehr ins Fenster fallen kann
        final = epoch_closed or (not extrapolated_end and x_last > center + FIT_HALF_WINDOW_US)
        # b ist die Steigung in ns je µs, Nennwert 1000; die Abweichung davon wird als ppb gespeichert.
        return Segment(lo, hi, utc_c + round(b * (us0 - center)), us0, round((b / 1000 - 1) * 1e9),
                       resid, n, final, max(pts[i].rtt_us, pts[j].rtt_us))

    k = len(pts) - 1
    out = [seg(0, math.floor(xs[0]), 0, 0)]
    out += [seg(math.floor(xs[i]), math.floor(xs[i + 1]), i, i + 1) for i in range(k)]
    out.append(seg(math.floor(x_last), T_END, k, k, extrapolated_end=True))
    return out


class ClockModel:
    """Umrechnung Einheitenzeit → UTC für eine Epoche mit mindestens einem Stützpunkt.

    ``x_first`` und ``x_last`` sind erster und letzter Stützpunkt in µs; außerhalb wird extrapoliert.
    """

    def __init__(self, segments: list[Segment]) -> None:
        """Übernimmt die lückenlosen, nach ``from_us`` geordneten Abschnitte aus ``build_segments``."""
        assert segments, "ohne Stützpunkt gibt es kein Uhrmodell (Plan 6.4 Punkt 7)"
        self.segments = segments
        self._starts = [s.from_us for s in segments]
        self.x_first = segments[0].to_us
        self.x_last = segments[-1].from_us

    @classmethod
    def from_points(cls, points: list[Point], epoch_closed: bool = False) -> ClockModel | None:
        """Baut das Modell aus Stützpunkten; None, wenn es keinen gibt."""
        segments = build_segments(points, epoch_closed)
        return cls(segments) if segments else None

    def to_utc(self, t_us: int) -> tuple[int, int, bool]:
        """(UTC ns, Unsicherheit µs, endgültig = ein späterer Stützpunkt existiert).

        Args:
            t_us: Einheitenzeit in µs.

        Die Unsicherheit ist die Wurzel aus Reststreuung² + (Laufzeit/2)² (Plan 6.4 Punkt 4). Außerhalb der
        Stützpunkte wächst sie zusätzlich mit dem Abstand mal der angenommenen Unsicherheit der Rate, in einer
        Lücke von mehr als 60 min mit dem Abstand zum näheren der beiden Stützpunkte: die Gerade trifft dort
        beide genau, sagt aber nichts darüber, wie die Uhr dazwischen gelaufen ist.
        """
        s = self.segments[max(0, bisect.bisect_right(self._starts, t_us) - 1)]
        unc = math.hypot(s.resid_rms_us, s.rtt_us / 2)
        outside = max(self.x_first - t_us, t_us - self.x_last, 0)
        if outside:
            unc += outside * (EXTRAP_RATE_FIT if s.n_points >= 2 else EXTRAP_RATE_SINGLE)
        elif s.to_us - s.from_us > 2 * FIT_HALF_WINDOW_US:
            unc += min(t_us - s.from_us, s.to_us - t_us) * EXTRAP_RATE_FIT
        return s.utc(t_us), round(unc), t_us <= self.x_last


# ---------------------------------------------------------------- Datenbank
# Austausche mit allen vier Zeitstempeln: t4 kommt erst mit dem Folgepaket, der jüngste fehlt also oft noch.
_COMPLETE = "t1_us IS NOT NULL AND t2_utc_ns IS NOT NULL AND t3_utc_ns IS NOT NULL AND t4_us IS NOT NULL"


def _has_work(con: sqlite3.Connection, boot_pk: int, epoch_closed: bool) -> bool:
    """True, wenn seit dem letzten Lauf etwas zu dieser Epoche dazukam.

    Args:
        con: Verbindung zu nilm.db, wird nur gelesen.
        boot_pk: Epoche.
        epoch_closed: True, wenn es eine spätere Epoche der Einheit gibt.

    Neu ist ein vollständiger Austausch ohne Seriennummer, ein Datensatz ohne UTC-Zeit (auch spät aus dem
    Flash nachgesendet) oder der Abschluss der Epoche, der alle Abschnitte endgültig macht.
    """
    # +boot_pk hält SQLite vom Index über boot_pk ab: Events ohne UTC-Zeit gibt es wenige, sie stehen im Index
    # events_utc beieinander, während die Epoche Hunderttausende Events haben kann.
    return bool(con.execute(
        f"SELECT EXISTS (SELECT 1 FROM sync_exchanges WHERE boot_pk = :b AND burst IS NULL AND {_COMPLETE}) "
        "OR EXISTS (SELECT 1 FROM events WHERE +boot_pk = :b AND t_start_utc_ns IS NULL) "
        "OR EXISTS (SELECT 1 FROM rms_1s WHERE boot_pk = :b AND t_utc_ns IS NULL) "
        "OR (:closed AND EXISTS (SELECT 1 FROM clock_segments WHERE boot_pk = :b AND final = 0))",
        {"b": boot_pk, "closed": epoch_closed}).fetchone()[0])


def update_boot(con: sqlite3.Connection, boot_pk: int, epoch_closed: bool) -> tuple[int, int, int | None]:
    """Schätzt das Uhrmodell einer Epoche neu, rechnet ihre Daten um und speichert die Änderungen.

    Args:
        con: Verbindung zu nilm.db; schreibt die UTC-Spalten von ``events`` und ``rms_1s``, dann ``burst`` und
            ``used`` in ``sync_exchanges`` und die Zeilen der Epoche in ``clock_segments``.
        boot_pk: Epoche.
        epoch_closed: True, wenn es eine spätere Epoche der Einheit gibt.

    Returns:
        (umgerechnete Events, umgerechnete RMS-Zeilen, früheste UTC-Zeit unter neuen oder verschobenen Daten).
        Ohne vollständigen Austausch (0, 0, None): die Daten bleiben ohne UTC-Zeit (Plan 6.4 Punkt 7).
    """
    rows = con.execute(f"SELECT seq, t1_us, t2_utc_ns, t3_utc_ns, t4_us, burst, used FROM sync_exchanges "
                       f"WHERE boot_pk = ? AND {_COMPLETE} ORDER BY t1_us", (boot_pk,)).fetchall()
    points, burst_of, used = select_points([tuple(r)[:5] for r in rows])
    model = ClockModel.from_points(points, epoch_closed)
    if model is None:
        return 0, 0, None
    old = {r["from_us"]: tuple(r) for r in con.execute(
        "SELECT from_us, to_us, utc0_ns, us0, rate_ppb, resid_rms_us, n_points, final FROM clock_segments "
        "WHERE boot_pk = ?", (boot_pk,))}
    new = {s.from_us: (s.from_us, s.to_us, s.utc0_ns, s.us0, s.rate_ppb, round(s.resid_rms_us), s.n_points,
                       int(s.final)) for s in model.segments}
    # Verglichen wird gegen den Stand der letzten Umrechnung. Ändert sich ein Abschnitt, müssen seine
    # RMS-Zeilen neu gerechnet werden, auch wenn dazwischen Stunden ohne Zeitabgleich lagen.
    changed = [new[k] for k in new if new[k] != old.get(k)]
    n_ev, first_ev = _convert_events(con, boot_pk, model)
    n_rms, first_rms = _convert_rms(con, boot_pk, model, min((c[0] for c in changed), default=T_END))
    # Erst jetzt speichern: nach einem Abbruch weiter oben zählen dieselben Abschnitte wieder als geändert.
    used_set = set(used)
    marks = [(b, int(r["seq"] in used_set), boot_pk, r["seq"]) for b, r in zip(burst_of, rows)
             if (b, int(r["seq"] in used_set)) != (r["burst"], r["used"])]
    gone = [(boot_pk, k) for k in old if k not in new]
    if marks or changed or gone:
        with db.write_tx(con):
            con.executemany("UPDATE sync_exchanges SET burst = ?, used = ? WHERE boot_pk = ? AND seq = ?", marks)
            con.executemany("DELETE FROM clock_segments WHERE boot_pk = ? AND from_us = ?", gone)
            con.executemany(
                "INSERT OR REPLACE INTO clock_segments (boot_pk, from_us, to_us, utc0_ns, us0, rate_ppb, "
                "resid_rms_us, n_points, final) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)",
                [(boot_pk, *c) for c in changed])
    return n_ev, n_rms, min((t for t in (first_ev, first_rms) if t is not None), default=None)


def _convert_events(con: sqlite3.Connection, boot_pk: int, model: ClockModel) -> tuple[int, int | None]:
    """(umgerechnete Zeilen, früheste UTC-Zeit unter den neuen oder verschobenen)

    Umgerechnet werden alle Events mit ``utc_final = 0``, also neue und bisher extrapolierte. Schreibt in
    Stücken von ``CHUNK`` Zeilen, damit die anderen Dienste zwischendurch an die Sperre kommen.

    Args:
        con: Verbindung zu nilm.db.
        boot_pk: Epoche.
        model: Uhrmodell der Epoche.
    """
    rows = con.execute("SELECT id, t_start_us, t_start_utc_ns FROM events WHERE boot_pk = ? AND utc_final = 0",
                       (boot_pk,)).fetchall()
    changed: list[int] = []
    for i in range(0, len(rows), CHUNK):
        upd = []
        for r in rows[i:i + CHUNK]:
            utc, unc, final = model.to_utc(r["t_start_us"])
            upd.append((utc, unc, int(final), r["id"]))
            # Verschiebt sich ein Event, muss die Aufbereitung ab der früheren der beiden Zeiten neu laufen.
            if utc != r["t_start_utc_ns"]:
                changed.append(min(utc, r["t_start_utc_ns"] or utc))
        with db.write_tx(con):
            con.executemany("UPDATE events SET t_start_utc_ns = ?, t_unc_us = ?, utc_final = ? WHERE id = ?", upd)
    return len(rows), min(changed, default=None)


def _convert_rms(con: sqlite3.Connection, boot_pk: int, model: ClockModel,
                 since: int) -> tuple[int, int | None]:
    """Trägt ``t_utc_ns`` in ``rms_1s`` ein, in Stücken von ``CHUNK`` Zeilen je Transaktion.

    Args:
        con: Verbindung zu nilm.db.
        boot_pk: Epoche.
        model: Uhrmodell der Epoche.
        since: Beginn des frühesten geänderten Abschnitts in Einheitenzeit, µs. Alle Zeilen ab hier werden
            neu gerechnet, davor nur die noch ohne UTC-Zeit.

    Returns:
        (umgerechnete Zeilen, früheste UTC-Zeit in ns unter den neuen Zeilen oder None).
    """
    rows = con.execute("SELECT t_us, t_utc_ns FROM rms_1s WHERE boot_pk = ? AND (t_utc_ns IS NULL OR t_us >= ?)",
                       (boot_pk, since)).fetchall()
    new = [r["t_us"] for r in rows if r["t_utc_ns"] is None]
    for i in range(0, len(rows), CHUNK):
        upd = [(utc, boot_pk, r[0]) for r in rows[i:i + CHUNK] if (utc := model.to_utc(r[0])[0]) != r[1]]
        with db.write_tx(con):
            con.executemany("UPDATE rms_1s SET t_utc_ns = ? WHERE boot_pk = ? AND t_us = ?", upd)
    # Als neu zählen nur Zeilen, die vorher keine UTC-Zeit hatten; kleine Verschiebungen der übrigen lösen
    # keine neue Aufbereitung aus.
    return len(rows), model.to_utc(min(new))[0] if new else None


def run_once(con: sqlite3.Connection, now: int | None = None) -> dict[str, int]:
    """Ein Durchlauf über alle Epochen; liefert Zähler für das Log.

    Args:
        con: Verbindung zu nilm.db mit angehängter raw.db.
        now: Bezugszeit für andauernde Lücken und Warnungen in ns UTC; ohne Angabe die aktuelle Zeit.

    Returns:
        ``boots`` und ``boots_without_sync`` (alle Epochen), ``events``, ``rms`` (umgerechnete Zeilen), ``gaps``,
        ``cycles`` und ``alerts``.

    Mehrere kurze Schreibtransaktionen. Bricht der Lauf ab, holt der nächste den Rest nach.
    """
    now = db.now_ns() if now is None else now
    stats = {"boots": 0, "boots_without_sync": 0, "events": 0, "rms": 0}
    # Alle Epochen; closed = 1, wenn von derselben Einheit eine später gesehene Epoche existiert.
    boots = con.execute(
        "SELECT b.boot_pk, b.unit_id, EXISTS (SELECT 1 FROM boots n WHERE n.unit_id = b.unit_id "
        "AND n.first_seen_utc_ns > b.first_seen_utc_ns) AS closed FROM boots b").fetchall()
    dirty: dict[int, int] = {}   # je Einheit: ab hier gibt es neue Daten mit UTC-Zeit
    # Epochen einzeln umrechnen; dirty sammelt je Einheit die früheste Zeit, ab der prep neu rechnet.
    for boot_pk, unit_id, closed in boots:
        stats["boots"] += 1
        if not _has_work(con, boot_pk, bool(closed)):
            continue
        n_ev, n_rms, first = update_boot(con, boot_pk, bool(closed))
        stats["events"] += n_ev
        stats["rms"] += n_rms
        if first is not None:
            dirty[unit_id] = min(first, dirty.get(unit_id, first))
    stats["boots_without_sync"] = con.execute(
        "SELECT COUNT(*) FROM boots WHERE boot_pk NOT IN (SELECT boot_pk FROM clock_segments)").fetchone()[0]
    with db.write_tx(con):  # fs_hz der Rohdatenfenster nachtragen, sobald ein Status mit Datenrate da ist
        con.execute(
            "UPDATE raw.raw_windows SET fs_hz = (SELECT s.fdata_mhz / 1000.0 FROM status_log s "
            "WHERE s.boot_pk = raw_windows.boot_pk AND s.fdata_mhz > 0 ORDER BY s.seq DESC LIMIT 1) "
            # Ohne passenden Status nichts anfassen: jedes UPDATE schreibt die ganze Zeile samt BLOB neu.
            "WHERE fs_hz IS NULL AND EXISTS (SELECT 1 FROM status_log s "
            "WHERE s.boot_pk = raw_windows.boot_pk AND s.fdata_mhz > 0)")
    stats |= prep.run(con, dirty, now)
    stats["alerts"] = len(monitor.update(con, now))
    log.info("proc: %s", stats)
    return stats
