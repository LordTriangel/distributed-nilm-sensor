"""Tests für tools/capture/analyse.py mit künstlichen Signalen.

SPDX-License-Identifier: MIT
"""

import math
import sys
from pathlib import Path

import numpy as np
import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import analyse  # noqa: E402

FS = 4000.0  # Hz


def write_csv(path, t, chans):
    """CSV wie von capture.py schreiben: Zeit in s, Kanäle in A."""
    with path.open("w") as fh:
        fh.write("t_s;" + ";".join(f"{c}_A" for c in chans) + "\n")
        for i in range(len(t)):
            fh.write(f"{t[i]:.6f};" + ";".join(f"{chans[c][i]:.6f}" for c in chans) + "\n")


def sine(n, irms, f=49.99, ph=0.0, h5=0.0, dc=0.0):
    """Netzstrom in A mit Gleichanteil und 5. Harmonischer.

    Args:
        n: Zahl der Werte.
        irms: Effektivwert der Grundschwingung in A.
        f: Frequenz in Hz; der Standard liegt neben 50 Hz, damit die Frequenzschätzung geprüft wird.
        ph: Phase der Grundschwingung in rad.
        h5: 5. Harmonische als Anteil der Grundschwingung.
        dc: Gleichanteil in A.
    """
    k = np.arange(n) / FS
    w = 2 * np.pi * f * k
    return dc + irms * math.sqrt(2) * (np.sin(w + ph) + h5 * np.sin(5 * w))


def test_stats_und_vergleich(tmp_path):
    """Bekannte Frequenz, THD, Offset, Verhältnis und Phase kommen aus der CSV-Datei wieder heraus."""
    n = 8000
    t = np.arange(n) / FS
    ch0 = sine(n, 8.3, h5=0.03, dc=0.01)
    ch1 = 0.9995 * sine(n, 8.3, ph=math.radians(0.16), h5=0.03)
    p = tmp_path / "a.csv"
    write_csv(p, t, {"CH0": ch0, "CH1": ch1})
    t2, chans = analyse.load_csv(p)
    s = analyse.channel_stats(chans["CH0"], analyse._fs(t2))
    assert s["f0_hz"] == pytest.approx(49.99, abs=0.01)
    assert s["i1_a"] == pytest.approx(8.3, rel=1e-3)
    assert s["thd"] == pytest.approx(0.03, abs=1e-3)
    assert s["dc_a"] == pytest.approx(0.01, abs=1e-4)
    r = analyse.compare(chans["CH0"], chans["CH1"], FS, s["f0_hz"])
    assert r["ratio"] == pytest.approx(0.9995, abs=2e-4)
    assert r["phase_deg"] == pytest.approx(0.16, abs=0.02)
    assert r["same_sign"]


def test_einschalten(tmp_path):
    """Einschalten ohne Überhöhung: Endwert, Spitze gleich Scheitelwert, sofort eingeschwungen."""
    n = 12000
    t = (np.arange(n) - 800) / FS
    x = np.where(t >= 0, sine(n, 2.0), 0.0) + 0.001 * np.random.default_rng(1).standard_normal(n)
    o = analyse.onset(t, x, FS)
    assert o["rms_end_a"] == pytest.approx(2.0, rel=0.01)
    assert o["peak100_rel"] == pytest.approx(1.0, abs=0.05)
    assert o["settle_1pct_ms"] is not None and o["settle_1pct_ms"] <= 40


def test_lin_mit_bezug(tmp_path, capsys):
    """Linearität bei sinkender Last: der Bezugskanal gleicht die Laständerung aus."""
    pts = []
    for n_w, last in ((1, 1.00), (2, 0.99), (4, 0.98)):
        t = np.arange(8000) / FS
        p = tmp_path / f"lin_N{n_w}.csv"
        write_csv(p, t, {"CH0": sine(8000, 0.5 * last * n_w), "CH1": sine(8000, 0.5 * last)})
        pts.append(f"{p}:{n_w}")
    analyse.main(["--md", str(tmp_path / "lin.md"), "lin", *pts, "--ref", "CH1"])
    md = (tmp_path / "lin.md").read_text()
    # Laständerung kürzt sich über den Bezugskanal heraus
    assert md.count("+0.00") + md.count("-0.00") == 3


def test_datei_cli(tmp_path, capsys):
    """Unterbefehl ``datei`` gibt bei zwei Kanälen und Vorlauf Vergleich und Einschalten aus."""
    n = 4000
    t = (np.arange(n) - 400) / FS
    p = tmp_path / "ein.csv"
    write_csv(p, t, {"CH0": np.where(t >= 0, sine(n, 3.0), 0.0), "CH1": np.where(t >= 0, sine(n, 3.0), 0.0)})
    analyse.main(["--skip", "0.2", "datei", str(p)])
    out = capsys.readouterr().out
    assert "Kanalvergleich" in out and "Einschalten" in out
