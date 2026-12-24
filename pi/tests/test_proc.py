"""Uhrmodell (Plan 6.4) mit künstlichen Austauschen: bekannte Drift, Versatz, Laufzeiten, Ausreißer."""

from __future__ import annotations

import math
import random
import sqlite3
from pathlib import Path

import pytest
from nilm import db, proc

UTC_BOOT = 1_798_200_000_000_000_000   # UTC beim Start der Einheit (GRTC = 0)
DRIFT = 45e-6                          # Einheitenuhr geht +45 ppm vor (Mesh-Test, Plan 8.1)
BURST_PERIOD_S = 60
OUTLIER_BURST = 30                     # diese Serie hat durchweg +40 ms Laufzeit


def unit_us(utc_ns: float) -> int:
    """UTC in ns → Zeit der künstlichen, zu schnell gehenden Einheitenuhr in µs."""
    return int((utc_ns - UTC_BOOT) / 1000 * (1 + DRIFT))


def true_utc(t_us: int) -> float:
    """Umkehrung von ``unit_us``: die wahre UTC-Zeit in ns, gegen die das Modell geprüft wird."""
    return UTC_BOOT + t_us * 1000 / (1 + DRIFT)


def exchanges(n_bursts: int, seed: int = 3, gap_after: int = 0,
              gap_s: float = 0.0) -> list[tuple[int, int, int, int, int]]:
    """(seq, t1, t2, t3, t4) wie sie nilm-timed speichert; Hin- und Rückweg unsymmetrisch verrauscht.

    ``gap_s`` schiebt alle Serien ab Nummer ``gap_after`` nach hinten: eine Lücke im Zeitabgleich.
    """
    rng = random.Random(seed)
    out, seq = [], 0
    for b in range(n_bursts):
        t = UTC_BOOT + 120e9 + b * BURST_PERIOD_S * 1e9 + (gap_s * 1e9 if b >= gap_after else 0)
        for _ in range(8):
            fwd = 8e6 + rng.expovariate(1 / 3e6)          # ns: 8 ms Sockel + Streuung
            back = 8e6 + rng.expovariate(1 / 6e6)         # Rückweg wartet auf den Poll
            if b == OUTLIER_BURST:
                fwd, back = fwd + 20e6, back + 20e6
            t2 = int(t + fwd)
            t3 = t2 + 50_000
            out.append((seq, unit_us(t), t2, t3, unit_us(t3 + back)))
            seq += 1
            t += 150e6
    return out


def test_outlier_burst_not_used() -> None:
    """Eine Serie mit durchweg langer Laufzeit liefert keinen Stützpunkt."""
    points, burst_of, used = proc.select_points(exchanges(60))
    assert len(set(burst_of)) == 60 and len(points) == len(used)
    assert all(s // 8 != OUTLIER_BURST for s in used)
    # die enge Regel min(1,3 × Median, Median + 5 ms) verwirft auch einzelne normale Serien
    # mit zufällig langer Mindestlaufzeit; das ist gewollt (Plan 6.4), die nächste Serie folgt bald
    assert 55 <= len(points) <= 59


def test_interpolation_error_and_rate() -> None:
    """Zwischen Stützpunkten trifft das Modell die Rate und bleibt unter 1 ms Fehler."""
    points, _, _ = proc.select_points(exchanges(120))      # 2 h
    model = proc.ClockModel.from_points(points)
    assert model is not None
    mid = model.segments[len(model.segments) // 2]
    assert mid.rate_ppb == pytest.approx(-DRIFT / (1 + DRIFT) * 1e9, abs=300)
    errs = []
    for k in range(1, 400):
        t = int(model.x_first + k * (model.x_last - model.x_first) / 400)
        utc, unc, final = model.to_utc(t)
        errs.append(abs(utc - true_utc(t)) / 1e3)
        assert final and unc < 15_000  # dominiert von Laufzeit/2 (Plan 6.4 Punkt 4)
    # Rest = halbe Asymmetrie der Mindestlaufzeiten, systematisch < 1 ms
    assert max(errs) < 1_000


def test_extrapolation_marked_and_bounded() -> None:
    """Außerhalb der Stützpunkte wächst die Unsicherheit; nur hinter dem letzten ist es vorläufig."""
    points, _, _ = proc.select_points(exchanges(30))
    model = proc.ClockModel.from_points(points)
    assert model is not None
    t_after = model.x_last + 300_000_000                    # 5 min nach dem letzten Stützpunkt
    utc, unc, final = model.to_utc(t_after)
    assert not final and abs(utc - true_utc(t_after)) < 3e6
    assert unc >= 300e6 * proc.EXTRAP_RATE_FIT
    t_before = 1_000_000                                    # vor dem ersten Stützpunkt: final, größere Unsicherheit
    utc, unc_before, final = model.to_utc(t_before)
    assert final and abs(utc - true_utc(t_before)) < 3e6
    assert unc_before > model.to_utc(int(model.x_first) + 1)[1]


def test_single_point_uses_nominal_rate() -> None:
    """Mit einem einzigen Stützpunkt gilt die Nennrate, mit entsprechend großer Unsicherheit."""
    points, _, _ = proc.select_points(exchanges(1))
    model = proc.ClockModel.from_points(points)
    assert model is not None and all(s.rate_ppb == 0 for s in model.segments)
    utc, unc, _ = model.to_utc(int(points[0].x_us) + 60_000_000)
    assert abs(utc - true_utc(int(points[0].x_us) + 60_000_000)) < 4e6   # 45 ppm × 60 s ≈ 2,7 ms
    assert unc >= 60e6 * proc.EXTRAP_RATE_SINGLE


def test_run_once_on_database(db_path: Path) -> None:
    """Ganzer Durchlauf: endgültige, vorläufige und nicht umrechenbare Events, Wiederholung stabil."""
    con = db.connect(db_path)
    ex = exchanges(40)
    with db.write_tx(con):
        bp = db.ensure_boot(con, 1, 0xAA, UTC_BOOT)
        orphan = db.ensure_boot(con, 1, 0xBB, UTC_BOOT + 1)  # Epoche ohne Zeitabgleich
        con.executemany("INSERT INTO sync_exchanges (boot_pk, seq, t1_us, t2_utc_ns, t3_utc_ns, t4_us) "
                        "VALUES (?, ?, ?, ?, ?, ?)", [(bp, *e) for e in ex])
        t_mid, t_late = ex[20 * 8][1], ex[-1][1] + 120_000_000
        for seq, (boot, t) in enumerate([(bp, t_mid), (bp, t_late), (orphan, t_mid)]):
            con.execute("INSERT INTO events (boot_pk, seq, ch, kind, flags, t_start_us, received_utc_ns) "
                        "VALUES (?, ?, 0, 1, 0, ?, 0)", (boot, seq, t))
        con.executemany("INSERT INTO rms_1s (boot_pk, t_us, c0) VALUES (?, ?, 1)",
                        [(bp, t_mid + k * 1_000_000) for k in range(5)])
    stats = proc.run_once(con)
    assert stats["boots_without_sync"] == 1
    ev = {r["seq"]: r for r in con.execute("SELECT * FROM events")}
    assert abs(ev[0]["t_start_utc_ns"] - true_utc(t_mid)) < 1e6 and ev[0]["utc_final"] == 1
    assert ev[1]["utc_final"] == 0 and abs(ev[1]["t_start_utc_ns"] - true_utc(t_late)) < 3e6
    assert ev[2]["t_start_utc_ns"] is None                   # nicht still geschätzt (Plan 6.4 Punkt 7)
    assert con.execute("SELECT COUNT(*) FROM rms_1s WHERE t_utc_ns IS NULL").fetchone()[0] == 0
    points, _, used = proc.select_points(ex)
    assert [r[0] for r in con.execute("SELECT seq FROM sync_exchanges WHERE used = 1 ORDER BY seq")] == used
    assert con.execute("SELECT COUNT(DISTINCT burst) FROM sync_exchanges").fetchone()[0] == 40
    segs = con.execute("SELECT COUNT(*) FROM clock_segments WHERE boot_pk = ?", (bp,)).fetchone()[0]
    assert segs == len(points) + 1
    # zweiter Lauf: endgültige Events bleiben, vorläufige werden neu gerechnet
    before = ev[0]["t_start_utc_ns"]
    proc.run_once(con)
    assert con.execute("SELECT t_start_utc_ns FROM events WHERE seq = 0").fetchone()[0] == before


def add_exchanges(con: sqlite3.Connection, boot_pk: int, ex: list[tuple[int, int, int, int, int]]) -> None:
    """Trägt vollständige Austausche ein, wie nilm-timed sie hinterlässt."""
    con.executemany("INSERT INTO sync_exchanges (boot_pk, seq, t1_us, t2_utc_ns, t3_utc_ns, t4_us) "
                    "VALUES (?, ?, ?, ?, ?, ?)", [(boot_pk, *e) for e in ex])


def test_long_sync_gap_is_interpolated() -> None:
    """2 h ohne Zeitabgleich: die Gerade geht durch beide Ränder, die Unsicherheit nennt die lange Lücke."""
    points, _, _ = proc.select_points(exchanges(40, gap_after=20, gap_s=7200))
    model = proc.ClockModel.from_points(points)
    assert model is not None
    gap = max(model.segments[1:-1], key=lambda s: s.to_us - s.from_us)
    assert gap.n_points == 2 and gap.rate_ppb == pytest.approx(-DRIFT / (1 + DRIFT) * 1e9, abs=1000)
    for k in range(1, 20):
        t = gap.from_us + k * (gap.to_us - gap.from_us) // 20
        utc, unc, final = model.to_utc(t)
        assert abs(utc - true_utc(t)) < 2e6 and final
    at_edge, mid = model.to_utc(gap.from_us + 1)[1], model.to_utc((gap.from_us + gap.to_us) // 2)[1]
    assert mid - at_edge == pytest.approx(3600e6 * proc.EXTRAP_RATE_FIT, rel=0.02)


def reference_segments(points: list[proc.Point]) -> list[tuple[int, int, int, int, int, float, int]]:
    """Frühere Rechnung: durchsucht je Abschnitt alle Stützpunkte. Gilt ohne Lücken über 60 min."""
    pts = sorted(points, key=lambda p: p.x_us)
    bounds = [(0.0, pts[0].x_us, pts[0].x_us)]
    bounds += [(p.x_us, q.x_us, (p.x_us + q.x_us) / 2) for p, q in zip(pts, pts[1:])]
    bounds += [(pts[-1].x_us, None, pts[-1].x_us)]  # type: ignore[list-item]
    out = []
    for lo, hi, center in bounds:
        win = [p for p in pts if abs(p.x_us - center) <= proc.FIT_HALF_WINDOW_US]
        y_ref = win[0].y_ns
        xs, ys = [p.x_us - center for p in win], [float(p.y_ns - y_ref) for p in win]
        w = [1 / max(p.rtt_us, 1.0) ** 2 for p in win]
        sw = sum(w)
        mx, my = sum(a * b for a, b in zip(w, xs)) / sw, sum(a * b for a, b in zip(w, ys)) / sw
        sxx = sum(a * (x - mx) ** 2 for a, x in zip(w, xs))
        b = (sum(a * (x - mx) * (y - my) for a, x, y in zip(w, xs, ys)) / sxx
             if len(win) >= 2 and sxx > 0 else 1000.0)
        a0 = my - b * mx
        resid = math.sqrt(sum(a * (y - a0 - b * x) ** 2 for a, x, y in zip(w, xs, ys)) / sw) / 1000
        us0 = round(center)
        out.append((math.floor(lo), proc.T_END if hi is None else math.floor(hi),
                    y_ref + round(a0) + round(b * (us0 - center)), us0, round((b / 1000 - 1) * 1e9), resid, len(win)))
    return out


@pytest.mark.parametrize("seed", range(5))
def test_segments_equal_reference(seed: int) -> None:
    """Die Suche per Halbierung liefert auf zufälligen Stützpunkten genau dasselbe wie die frühere Rechnung."""
    rng = random.Random(seed)
    x, points = 60e6, []
    for _ in range(300):
        x += rng.choice((60e6, 60e6, 600e6, 1500e6, 3590e6)) + rng.randrange(-20, 20) / 2
        points.append(proc.Point(x, round(true_utc(int(x)) + rng.gauss(0, 1e6)), rng.uniform(12e3, 40e3)))
    got = [(s.from_us, s.to_us, s.utc0_ns, s.us0, s.rate_ppb, s.resid_rms_us, s.n_points)
           for s in proc.build_segments(points)]
    assert got == reference_segments(points)


def test_rms_refined_after_sync_gap(db_path: Path) -> None:
    """Nach 45 min ohne Zeitabgleich bekommen Event und RMS-Zeile derselben Einheitenzeit dieselbe UTC-Zeit."""
    con = db.connect(db_path)
    ex = exchanges(40, gap_after=2, gap_s=2700)
    # Nur zwei Serien vor der Lücke: die extrapolierte Rate ist dann ungenau und der Fehler gut sichtbar.
    t = ex[2 * 8 - 1][1] + 300_000_000
    with db.write_tx(con):
        bp = db.ensure_boot(con, 1, 0xAA, UTC_BOOT)
        add_exchanges(con, bp, ex[:2 * 8])
        con.execute("INSERT INTO events (boot_pk, seq, ch, kind, flags, t_start_us, received_utc_ns) "
                    "VALUES (?, 1, 0, 1, 0, ?, 0)", (bp, t))
        con.execute("INSERT INTO rms_1s (boot_pk, t_us, c0) VALUES (?, ?, 1)", (bp, t))

    def times() -> tuple[int, int]:
        """UTC-Zeit von Event und RMS-Zeile nach einem Durchlauf."""
        proc.run_once(con)
        return (con.execute("SELECT t_start_utc_ns FROM events").fetchone()[0],
                con.execute("SELECT t_utc_ns FROM rms_1s").fetchone()[0])

    provisional = times()
    assert provisional[0] == provisional[1]
    add_exchanges(con, bp, ex[2 * 8:])       # Zeitabgleich kommt wieder, letzter Punkt > 30 min nach der Zeile
    event, rms = times()
    assert event == rms != provisional[0]
    assert abs(rms - true_utc(t)) < 2e6


def snapshot(con: sqlite3.Connection) -> list[list[tuple[object, ...]]]:
    """Alles, was nilm-proc am Uhrmodell und an den RMS-Zeilen schreibt."""
    return [[tuple(r) for r in con.execute(sql)] for sql in (
        "SELECT * FROM clock_segments ORDER BY boot_pk, from_us",
        "SELECT seq, burst, used FROM sync_exchanges ORDER BY boot_pk, seq",
        "SELECT boot_pk, t_us, t_utc_ns FROM rms_1s ORDER BY boot_pk, t_us")]


def test_incremental_equals_full_and_writes_only_changes(tmp_path: Path) -> None:
    """Viele kleine Läufe ergeben dasselbe wie einer; ohne Neues wird nichts geschrieben."""
    ex = exchanges(100, gap_after=50, gap_s=5400)
    rms = [(1, t, 1) for t in range(ex[0][1], ex[-1][1] + 60_000_000, 60_000_000)]
    snaps = []
    for name, step in (("a", 7 * 8), ("b", len(ex))):
        con = db.connect(tmp_path / f"{name}.db", tmp_path / f"{name}_raw.db")
        with db.write_tx(con):
            bp = db.ensure_boot(con, 1, 0xAA, UTC_BOOT)
        for i in range(0, len(ex), step):
            part = ex[i:i + step]
            until = part[-1][1] if i + step < len(ex) else rms[-1][1]
            add_exchanges(con, bp, part)
            con.executemany("INSERT OR IGNORE INTO rms_1s (boot_pk, t_us, c0) VALUES (?, ?, ?)",
                            [r for r in rms if r[1] <= until])
            proc.run_once(con, UTC_BOOT)
        snaps.append(snapshot(con))
        before = con.total_changes
        proc.update_boot(con, bp, False)
        assert con.total_changes == before
    assert snaps[0] == snaps[1]


def test_closed_epoch_skipped_until_late_data(db_path: Path) -> None:
    """Eine beendete Epoche wird übersprungen, nachgesendete Zeilen aus dem Flash trotzdem umgerechnet."""
    con = db.connect(db_path)
    ex = exchanges(10)
    with db.write_tx(con):
        bp = db.ensure_boot(con, 1, 0xAA, UTC_BOOT)
        db.ensure_boot(con, 1, 0xBB, UTC_BOOT + 1)
        add_exchanges(con, bp, ex)
        # Hinter dem letzten Stützpunkt: bleibt für immer vorläufig und darf die Epoche nicht offen halten.
        con.execute("INSERT INTO events (boot_pk, seq, ch, kind, flags, t_start_us, received_utc_ns) "
                    "VALUES (?, 1, 0, 1, 0, ?, 0)", (bp, ex[-1][1] + 30_000_000))
    assert proc.run_once(con)["events"] == 1
    assert not proc._has_work(con, bp, True)
    con.execute("INSERT INTO rms_1s (boot_pk, t_us, c0) VALUES (?, ?, 1)", (bp, ex[8][1]))
    stats = proc.run_once(con)
    assert (stats["events"], stats["rms"], stats["boots_without_sync"]) == (1, 1, 1)
    assert abs(con.execute("SELECT t_utc_ns FROM rms_1s").fetchone()[0] - true_utc(ex[8][1])) < 2e6


def test_fs_hz_filled_in_by_proc(db_path: Path) -> None:
    """Fehlt die Abtastrate eines Fensters, trägt nilm-proc sie aus dem Status derselben Epoche nach."""
    con = db.connect(db_path)
    with db.write_tx(con):
        a, b = db.ensure_boot(con, 1, 1, 0), db.ensure_boot(con, 1, 2, 1)
    for boot in (a, b):
        con.execute("INSERT INTO raw.raw_windows (boot_pk, raw_id, ch, t_first_us, n_samples, lsb_na, data) "
                    "VALUES (?, 1, 0, 0, 1, 1.0, x'000000')", (boot,))
    con.execute("INSERT INTO status_log (boot_pk, seq, received_utc_ns, fdata_mhz) VALUES (?, 1, 0, 3906250)", (a,))
    proc.run_once(con)
    assert dict(con.execute("SELECT boot_pk, fs_hz FROM raw.raw_windows").fetchall()) == {a: 3906.25, b: None}
