"""Uhrmodell (Plan 6.4) mit künstlichen Austauschen: bekannte Drift, Versatz, Laufzeiten, Ausreißer."""

from __future__ import annotations

import random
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


def exchanges(n_bursts: int, seed: int = 3) -> list[tuple[int, int, int, int, int]]:
    """(seq, t1, t2, t3, t4) wie sie nilm-timed speichert; Hin- und Rückweg unsymmetrisch verrauscht."""
    rng = random.Random(seed)
    out, seq = [], 0
    for b in range(n_bursts):
        t = UTC_BOOT + 120e9 + b * BURST_PERIOD_S * 1e9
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
