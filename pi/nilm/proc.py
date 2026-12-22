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
   ±30 min um die Mitte des Abschnitts; davor und dahinter extrapoliert.
5. Events und RMS-Zeilen umrechnen; ein Event gilt als endgültig, sobald ein
   späterer Stützpunkt existiert (utc_final = 1).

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
OUTLIER_FACTOR = 1.3
OUTLIER_ADD_US = 5_000
FIT_HALF_WINDOW_US = 30 * 60 * 1_000_000
EXTRAP_RATE_FIT = 5e-6              # [Festlegung] Unsicherheit der Rate beim Extrapolieren, ≥ 2 Punkte
EXTRAP_RATE_SINGLE = 100e-6         # [Festlegung] nur 1 Punkt: Rate unbekannt (gemessen bis +51 ppm, Plan 8.1)
T_END = (1 << 63) - 1
CHUNK = 1000                        # Zeilen je Transaktion (Plan 6.2)


@dataclass(frozen=True)
class Point:
    x_us: float     # Einheitenzeit (t1 + t4)/2
    y_ns: int       # UTC (t2 + t3)/2, ganzzahlig: als float64 wären es nur 256 ns Auflösung
    rtt_us: float


@dataclass(frozen=True)
class Segment:
    from_us: int
    to_us: int
    utc0_ns: int
    us0: int
    rate_ppb: int
    resid_rms_us: float
    n_points: int
    final: bool
    rtt_us: float   # größere Laufzeit der begrenzenden Stützpunkte

    def utc(self, t_us: int) -> int:
        return self.utc0_ns + round((t_us - self.us0) * 1000 * (1 + self.rate_ppb / 1e9))


def select_points(exchanges: list[tuple[int, int, int, int, int]]) -> tuple[list[Point], list[int], list[int]]:
    """exchanges: (seq, t1_us, t2_utc_ns, t3_utc_ns, t4_us), nach t1 sortiert.

    Liefert die Stützpunkte, je Austausch die Seriennummer und die seq der gewählten Austausche.
    """
    bursts: list[list[tuple[int, float, Point]]] = []
    burst_of: list[int] = []
    last_t1 = None
    for seq, t1, t2, t3, t4 in exchanges:
        if last_t1 is None or t1 - last_t1 > BURST_GAP_US:
            bursts.append([])
        last_t1 = t1
        rtt = (t4 - t1) - (t3 - t2) / 1000
        bursts[-1].append((seq, rtt, Point((t1 + t4) / 2, (t2 + t3) // 2, rtt)))
        burst_of.append(len(bursts) - 1)
    minima = [min(b, key=lambda e: e[1]) for b in bursts]
    points, used = [], []
    for k, (seq, rtt, p) in enumerate(minima):
        med = statistics.median(m[1] for m in minima[max(0, k - OUTLIER_WINDOW + 1):k + 1])
        if rtt <= min(OUTLIER_FACTOR * med, med + OUTLIER_ADD_US):
            points.append(p)
            used.append(seq)
    return points, burst_of, used


def _fit(points: list[Point], center: float) -> tuple[int, float, float, int]:
    """Gewichtete Gerade über das Fenster ±30 min um center.

    Liefert (UTC bei center in ns, Steigung b in ns/µs, Reststreuung in µs, Zahl der Punkte).
    """
    win = [p for p in points if abs(p.x_us - center) <= FIT_HALF_WINDOW_US]
    if not win:  # Abschnitt länger als das Fenster: nächster Stützpunkt
        win = [min(points, key=lambda p: abs(p.x_us - center))]
    y_ref = win[0].y_ns  # klein rechnen, damit float64 die ns trägt
    xs = [p.x_us - center for p in win]
    ys = [float(p.y_ns - y_ref) for p in win]
    w = [1 / max(p.rtt_us, 1.0) ** 2 for p in win]
    sw = sum(w)
    mx = sum(wi * x for wi, x in zip(w, xs)) / sw
    my = sum(wi * y for wi, y in zip(w, ys)) / sw
    sxx = sum(wi * (x - mx) ** 2 for wi, x in zip(w, xs))
    b = (sum(wi * (x - mx) * (y - my) for wi, x, y in zip(w, xs, ys)) / sxx
         if len(win) >= 2 and sxx > 0 else 1000.0)  # sonst Nennrate 1 µs = 1000 ns
    a = my - b * mx
    resid = math.sqrt(sum(wi * (y - a - b * x) ** 2 for wi, x, y in zip(w, xs, ys)) / sw) / 1000
    return y_ref + round(a), b, resid, len(win)


def build_segments(points: list[Point], epoch_closed: bool = False) -> list[Segment]:
    """Abschnitte vor dem ersten, zwischen je zwei und nach dem letzten Stützpunkt."""
    if not points:
        return []
    pts = sorted(points, key=lambda p: p.x_us)
    x_last = pts[-1].x_us

    def seg(lo: int, hi: int, center: float, rtt: float, extrapolated_end: bool = False) -> Segment:
        utc_c, b, resid, n = _fit(pts, center)
        us0 = round(center)
        # endgültig, wenn kein späterer Stützpunkt mehr ins Fenster fallen kann
        final = epoch_closed or (not extrapolated_end and x_last > center + FIT_HALF_WINDOW_US)
        return Segment(lo, hi, utc_c + round(b * (us0 - center)), us0, round((b / 1000 - 1) * 1e9),
                       resid, n, final, rtt)

    out = [seg(0, math.floor(pts[0].x_us), pts[0].x_us, pts[0].rtt_us)]
    for p, q in zip(pts, pts[1:]):
        out.append(seg(math.floor(p.x_us), math.floor(q.x_us), (p.x_us + q.x_us) / 2,
                       max(p.rtt_us, q.rtt_us)))
    out.append(seg(math.floor(x_last), T_END, x_last, pts[-1].rtt_us, extrapolated_end=True))
    return out


class ClockModel:
    """Umrechnung Einheitenzeit → UTC für eine Epoche mit mindestens einem Stützpunkt."""

    def __init__(self, segments: list[Segment]) -> None:
        assert segments, "ohne Stützpunkt gibt es kein Uhrmodell (Plan 6.4 Punkt 7)"
        self.segments = segments
        self._starts = [s.from_us for s in segments]
        self.x_first = segments[0].to_us
        self.x_last = segments[-1].from_us

    @classmethod
    def from_points(cls, points: list[Point], epoch_closed: bool = False) -> ClockModel | None:
        segments = build_segments(points, epoch_closed)
        return cls(segments) if segments else None

    def to_utc(self, t_us: int) -> tuple[int, int, bool]:
        """(UTC ns, Unsicherheit µs, endgültig = ein späterer Stützpunkt existiert)."""
        s = self.segments[max(0, bisect.bisect_right(self._starts, t_us) - 1)]
        unc = math.hypot(s.resid_rms_us, s.rtt_us / 2)
        outside = max(self.x_first - t_us, t_us - self.x_last, 0)
        if outside:
            unc += outside * (EXTRAP_RATE_FIT if s.n_points >= 2 else EXTRAP_RATE_SINGLE)
        return s.utc(t_us), round(unc), t_us <= self.x_last


# ---------------------------------------------------------------- Datenbank
def update_boot(con: sqlite3.Connection, boot_pk: int, epoch_closed: bool) -> ClockModel | None:
    rows = con.execute(
        "SELECT seq, t1_us, t2_utc_ns, t3_utc_ns, t4_us FROM sync_exchanges WHERE boot_pk = ? AND "
        "t1_us IS NOT NULL AND t2_utc_ns IS NOT NULL AND t3_utc_ns IS NOT NULL AND t4_us IS NOT NULL "
        "ORDER BY t1_us", (boot_pk,)).fetchall()
    points, burst_of, used = select_points([tuple(r) for r in rows])
    model = ClockModel.from_points(points, epoch_closed)
    segments = model.segments if model else []
    with db.write_tx(con):
        con.executemany("UPDATE sync_exchanges SET burst = ?, used = 0 WHERE boot_pk = ? AND seq = ?",
                        [(b, boot_pk, r["seq"]) for b, r in zip(burst_of, rows)])
        con.executemany("UPDATE sync_exchanges SET used = 1 WHERE boot_pk = ? AND seq = ?",
                        [(boot_pk, s) for s in used])
        con.execute("DELETE FROM clock_segments WHERE boot_pk = ?", (boot_pk,))
        con.executemany(
            "INSERT INTO clock_segments (boot_pk, from_us, to_us, utc0_ns, us0, rate_ppb, resid_rms_us, "
            "n_points, final) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)",
            [(boot_pk, s.from_us, s.to_us, s.utc0_ns, s.us0, s.rate_ppb, round(s.resid_rms_us), s.n_points,
              int(s.final)) for s in segments])
    return model


def _convert_events(con: sqlite3.Connection, boot_pk: int, model: ClockModel) -> tuple[int, int | None]:
    """(umgerechnete Zeilen, früheste UTC-Zeit unter den neuen oder verschobenen)"""
    rows = con.execute("SELECT id, t_start_us, t_start_utc_ns FROM events WHERE boot_pk = ? AND utc_final = 0",
                       (boot_pk,)).fetchall()
    changed: list[int] = []
    for i in range(0, len(rows), CHUNK):
        upd = []
        for r in rows[i:i + CHUNK]:
            utc, unc, final = model.to_utc(r["t_start_us"])
            upd.append((utc, unc, int(final), r["id"]))
            if utc != r["t_start_utc_ns"]:
                changed.append(min(utc, r["t_start_utc_ns"] or utc))
        with db.write_tx(con):
            con.executemany("UPDATE events SET t_start_utc_ns = ?, t_unc_us = ?, utc_final = ? WHERE id = ?", upd)
    return len(rows), min(changed, default=None)


def _convert_rms(con: sqlite3.Connection, boot_pk: int, model: ClockModel) -> tuple[int, int | None]:
    # Neu umrechnen: noch ohne UTC, oder im Bereich, den neue Stützpunkte noch verändern
    since = model.x_last - FIT_HALF_WINDOW_US
    rows = con.execute("SELECT t_us, t_utc_ns FROM rms_1s WHERE boot_pk = ? AND (t_utc_ns IS NULL OR t_us >= ?)",
                       (boot_pk, since)).fetchall()
    new = [r["t_us"] for r in rows if r["t_utc_ns"] is None]
    for i in range(0, len(rows), CHUNK):
        upd = [(model.to_utc(r[0])[0], boot_pk, r[0]) for r in rows[i:i + CHUNK]]
        with db.write_tx(con):
            con.executemany("UPDATE rms_1s SET t_utc_ns = ? WHERE boot_pk = ? AND t_us = ?", upd)
    return len(rows), model.to_utc(min(new))[0] if new else None


def run_once(con: sqlite3.Connection) -> dict[str, int]:
    """Ein Durchlauf über alle Epochen; liefert Zähler für das Log."""
    stats = {"boots": 0, "boots_without_sync": 0, "events": 0, "rms": 0}
    boots = con.execute(
        "SELECT b.boot_pk, b.unit_id, EXISTS (SELECT 1 FROM boots n WHERE n.unit_id = b.unit_id "
        "AND n.first_seen_utc_ns > b.first_seen_utc_ns) AS closed FROM boots b").fetchall()
    dirty: dict[int, int] = {}   # je Einheit: ab hier gibt es neue Daten mit UTC-Zeit
    for boot_pk, unit_id, closed in boots:
        model = update_boot(con, boot_pk, bool(closed))
        stats["boots"] += 1
        if model is None:
            stats["boots_without_sync"] += 1  # Events bleiben ohne UTC (Plan 6.4 Punkt 7)
            continue
        for key, convert in (("events", _convert_events), ("rms", _convert_rms)):
            n, first = convert(con, boot_pk, model)
            stats[key] += n
            if first is not None:
                dirty[unit_id] = min(first, dirty.get(unit_id, first))
    with db.write_tx(con):  # fs_hz der Rohdatenfenster nachtragen, sobald ein Status mit Datenrate da ist
        con.execute(
            "UPDATE raw.raw_windows SET fs_hz = (SELECT s.fdata_mhz / 1000.0 FROM status_log s "
            "WHERE s.boot_pk = raw_windows.boot_pk AND s.fdata_mhz > 0 ORDER BY s.seq DESC LIMIT 1) "
            "WHERE fs_hz IS NULL")
    stats |= prep.run(con, dirty)
    stats["alerts"] = len(monitor.update(con))
    log.info("proc: %s", stats)
    return stats
