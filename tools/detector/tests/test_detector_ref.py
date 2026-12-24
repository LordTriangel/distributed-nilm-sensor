"""Referenzdetektor gegen synthetische Lasten mit bekannter Wahrheit (Softwareplan 4.5, 10.3)."""

from __future__ import annotations

import csv
import json
import math
from pathlib import Path

import detector_ref as ref
import numpy as np
import pytest
from synth import LSB_MA, Load, motor, ramp, resistive, signal, smps, transformer

RATES = [4_000_000, 3_906_250]  # mHz


def detect(loads: list[Load], dur: float, fs_mhz: int = 4_000_000, **kw) -> ref.Result:
    """Signal aus Lasten erzeugen und auswerten; kw geht an ``synth.signal``."""
    return ref.run(signal(loads, dur, fs_mhz / 1000, **kw), ref.Raster(fs_mhz), LSB_MA)


@pytest.mark.parametrize(("fs_mhz", "block", "half", "sec"), [(4_000_000, 80, 40, 4000), (3_906_250, 78, 39, 3906)])
def test_raster(fs_mhz: int, block: int, half: int, sec: int) -> None:
    """Raster für 4,000 und 3,906 kSPS, damit nirgends fest mit 4000/80/40 gerechnet wird."""
    r = ref.Raster(fs_mhz)
    assert (r.n_block, r.n_half, r.n_rms_1s) == (block, half, sec)


@pytest.mark.parametrize("fs_mhz", RATES)
@pytest.mark.parametrize("rms_ma", [50, 500, 5_000, 30_000])
def test_resistive_steps_time_and_current(fs_mhz: int, rms_ma: float) -> None:
    """Stufen wie T-DET-1, Schaltpunkt über die Netzperiode verteilt. Die gemeldete Zeit darf nie vor
    dem Schalten liegen (1 Abtastwert Toleranz); später nur um die Zeit bis zum ersten Strom."""
    fs = fs_mhz / 1000
    for i in range(10):
        on, off = 1 + i * 0.0021, 2 + i * 0.0021
        res = detect([Load(resistive(rms_ma), on, off)], 3, fs_mhz, seed=i)
        assert [e.kind for e in res.events] == [ref.RISING, ref.FALLING]
        up, down = res.events
        assert -1 <= up.start - on * fs <= 5 and -1 <= down.start - off * fs <= 5
        assert up.i_pre_ma < 1 and up.i_post_ma == pytest.approx(rms_ma, rel=0.005)
        assert down.i_pre_ma == pytest.approx(rms_ma, rel=0.005) and down.i_post_ma < 0.001 * rms_ma + 1
        assert up.flags == down.flags == 0 and up.dur_ms <= 20
        assert up.i_peak_ma == pytest.approx(rms_ma * math.sqrt(2), rel=0.02)


@pytest.mark.parametrize("fs_mhz", RATES)
@pytest.mark.parametrize("wave", [smps(200, 30), smps(1000, 60), motor(3000), transformer(1000)])
def test_inrush_loads_first_event_exact(fs_mhz: int, wave) -> None:
    """Lasten mit Einschaltstrom: Beginn auf 6 Abtastwerte genau, der Überschwinger steht in i_os."""
    fs = fs_mhz / 1000
    for i in range(6):
        on = 1 + i * 0.0031
        res = detect([Load(wave, on, 5)], 6, fs_mhz, seed=i)
        up, down = res.events[0], res.events[-1]
        assert up.kind == ref.RISING and abs(up.start - on * fs) <= 6
        # Netzteile ziehen nur am Scheitel Strom: Ausschalten wird erst am nächsten fehlenden Puls sichtbar
        assert down.kind == ref.FALLING and -1 <= down.start - 5 * fs <= 0.0085 * fs
        assert up.i_os_ma > 2 * down.i_pre_ma and down.i_post_ma < 5


def test_soft_start_is_found() -> None:
    """Sanftanlauf: schnelle Rampe über den DSC, langsame nur über den 1-s-Vergleich mit „Zeit grob“."""
    fast = detect([Load(ramp(5000, 2), 1, 6)], 7).events
    assert [e.kind for e in fast] == [1, 2] and fast[0].dur_ms == pytest.approx(2000, abs=60)
    # 500 mA/s: unter der Schwelle des DSC (50 ms × 0,5 A/s = 25 mA), nur der langsame Vergleich sieht das
    slow = detect([Load(ramp(500, 1), 1.5, 6)], 8).events
    assert [e.kind for e in slow] == [1, 2]
    assert slow[0].flags & ref.F_TIME_COARSE and 0 <= slow[0].start / 4000 - 1.5 < 0.1
    assert slow[0].i_pre_ma < 1 and slow[0].i_post_ma == pytest.approx(500, abs=5)


def test_no_false_alarm() -> None:
    """Leerlauf und konstante Last, auch neben 50 Hz (F-SE-03 im Kleinen; 1 h gehört an die Hardware)."""
    for f in (49.8, 50.0, 50.2):
        for loads in ([], [Load(resistive(30_000), 0)], [Load(smps(500, 0), 0)]):
            res = detect(loads, 60, f_mains=f)
            assert res.events == [] and res.discarded == 0


def test_small_step_on_large_load() -> None:
    """Kleine Last neben 10 A: 200 mA liegen unter der relativen Schwelle, 600 mA werden erkannt."""
    base = Load(resistive(10_000), 0)
    assert detect([base, Load(resistive(200), 1)], 3).events == []       # unter 3 % des Pegels
    ev = detect([base, Load(resistive(600), 1, 2)], 3, f_mains=50.05).events
    assert [e.kind for e in ev] == [1, 2]
    assert abs(ev[0].start / 4000 - 1) < 0.02                              # Zeit grob ist hier erlaubt


def test_short_pulse_is_discarded_and_double_step_merged() -> None:
    """30-ms-Puls ohne bleibende Änderung ergibt kein Event; zwei dichte Lasten enden im Summenpegel."""
    assert detect([Load(resistive(1000), 1, 1.03)], 3).events == []
    res = detect([Load(motor(1000, 3, 0.2), 1), Load(resistive(2000), 1.18)], 3)
    assert res.events[0].kind == 1 and res.events[-1].i_post_ma > 2500


def test_dense_switching() -> None:
    """Schalten alle 150 ms: jede Flanke bleibt ein eigenes Event."""
    loads = [Load(resistive(1000), 1 + 0.3 * i, 1.15 + 0.3 * i) for i in range(10)]
    ev = detect(loads, 5).events
    assert [e.kind for e in ev] == [1, 2] * 10


def test_timeout_and_overrange() -> None:
    """Unruhige Last endet nach 5 s mit Zeitüberschreitung, zu großer Strom setzt „Übersteuerung“."""
    wobble = lambda t, ph: 2000 * (1 + 0.3 * np.sin(2 * np.pi * 3 * t)) * np.sqrt(2) * np.sin(ph)  # noqa: E731
    ev = detect([Load(wobble, 1)], 7).events
    assert ev[0].dur_ms == ref.DUR_TIMEOUT and ev[0].flags & ref.F_TIMEOUT
    ev = detect([Load(resistive(80_000), 1)], 2).events
    assert ev[0].flags & ref.F_OVERRANGE


def test_rms_1s_true_rms() -> None:
    """1-s-Wert ist der echte Effektivwert über die Sekunde, nicht das Mittel kurzer Effektivwerte."""
    res = detect([Load(resistive(1000), 0.0, 0.5)], 2.02, noise_lsb=0, offset_lsb=0)
    assert res.rms_1s_ma[0] == pytest.approx(1000 * math.sqrt(0.5), rel=0.01)  # Mittel der RMS wäre 500


def test_gap_reports_change_inside() -> None:
    """Schalten während einer Lücke wird mit deren Beginn und den Flags Lücke und „Zeit grob“ gemeldet."""
    raw = signal([Load(resistive(1000), 1.5)], 3)
    det = ref.Detector(ref.Raster(), LSB_MA)
    for i in range(0, len(raw) - 79, 80):
        if i == 5600:
            det.gap()
        if not 5600 <= i < 6400:                    # 1,4 … 1,6 s fehlen, darin wird geschaltet
            det.block(raw[i:i + 80])
    assert len(det.res.events) == 1
    ev = det.res.events[0]
    assert ev.flags == ref.F_GAP | ref.F_TIME_COARSE and ev.kind == 1 and ev.start == 5600


def test_crc_errors_bridge_and_flag() -> None:
    """Falsche Rahmen lösen in Ruhe nichts aus; im Übergang setzen sie das CRC-Flag."""
    raw = signal([Load(resistive(1000), 1)], 2)
    det = ref.Detector(ref.Raster(), LSB_MA)
    for i in range(0, len(raw) - 79, 80):
        valid = np.ones(80, dtype=bool)
        block = raw[i:i + 80].copy()
        if i in (2000, 4080):
            valid[10:12], block[10:12] = False, 8_000_000
        det.block(block, valid)
    assert len(det.res.events) == 1 and det.res.events[0].flags & ref.F_CRC


def test_params_limits() -> None:
    """W + G über 8 Halbschritten wird abgewiesen, der Rohdaten-Ring reicht dafür nicht."""
    with pytest.raises(ValueError):
        ref.Params(w=6, g=4).check()


def write_capture(path: Path, raw: np.ndarray, cal: float = 1.0) -> None:
    """Rohwerte von Kanal 2 als CSV und JSON ablegen, wie capture.py bei Gain 1 mit ``--cal 2=…``."""
    with path.open("w", newline="") as fh:
        w = csv.writer(fh, delimiter=";")
        w.writerow(["t_s", "CH2_A"])
        w.writerows([f"{i / 4000:.6f}", f"{v * LSB_MA * cal / 1000:.6f}"] for i, v in enumerate(raw))
    path.with_suffix(".json").write_text(json.dumps({
        "header": {"period_ns": 250_000, "lsb_nv": 143.051147, "ratio": 2000, "burden_mohm": 32000},
        "cal": {"2": cal} if cal != 1 else {}}))


def test_cli_on_capture_files(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    """Kommandozeile mit Dateien wie aus capture.py: Tabelle, JSON und Exit 1 bei fehlender Datei."""
    path = tmp_path / "last_0.5A.csv"
    write_capture(path, signal([Load(resistive(1000), 1)], 2))
    out = tmp_path / "ev.json"
    assert ref.main([str(path), "--json", str(out)]) == 0
    ev = json.loads(out.read_text())
    assert len(ev) == 1 and ev[0]["kanal"] == "CH2" and ev[0]["t_s"] == pytest.approx(1, abs=0.001)
    assert ev[0]["i_post_ma"] == pytest.approx(1000, rel=0.005) and not ev[0]["flags"] & ref.F_OVERRANGE
    assert "steigend" in capsys.readouterr().out
    assert ref.main([str(tmp_path / "fehlt.csv")]) == 1


@pytest.mark.parametrize("cal", [1.0, 1.012, 0.95])
def test_cli_reports_overrange(tmp_path: Path, cal: float) -> None:
    """Übersteuerung wird aus der Datei erkannt, auch mit Korrekturfaktor; der Strom bleibt korrigiert."""
    path, out = tmp_path / "zu_gross.csv", tmp_path / "ev.json"
    raw = signal([Load(resistive(80_000), 1)], 2)
    write_capture(path, raw, cal)
    np.testing.assert_array_equal(ref.load_capture(path)[0]["CH2"], raw)
    assert ref.main([str(path), "--json", str(out)]) == 0
    ev = json.loads(out.read_text())
    assert ev[0]["flags"] & ref.F_OVERRANGE
    assert ev[0]["i_peak_ma"] == pytest.approx((1 << 23) * LSB_MA * cal, rel=1e-3)
