"""Rechenkern der Firmware (det_core.c) gegen die Python-Referenz: gleiche Signale, gleiche Events.

Zulässig sind 1 Abtastwert und 1 mA bzw. 0,02 % (float32 gegen float64). Übersetzt wird mit dem
C-Compiler des PCs (CC, sonst cc); ohne Compiler entfallen die Tests.

SPDX-License-Identifier: MIT
"""

from __future__ import annotations

import ctypes as ct
import os
import shutil
import subprocess
from dataclasses import dataclass
from pathlib import Path

import detector_ref as ref
import numpy as np
import pytest
from synth import LSB_MA, Load, motor, ramp, resistive, signal, smps, transformer

HERE = Path(__file__).resolve().parent
SENSOR = HERE.parents[2] / "firmware" / "sensor"
CC = shutil.which(os.environ.get("CC", "cc"))
RATES = [4_000_000, 3_906_250]  # mHz, Raster 80/40 und 78/39
RAW_MAX, CH = 960, 8            # DET_RAW_MAX, DET_CH aus det_core.h

pytestmark = pytest.mark.skipif(CC is None, reason="kein C-Compiler")


class HostEvent(ct.Structure):
    """Gegenstück zu ``struct host_event`` in det_host.c, Reihenfolge und Typen müssen gleich sein."""

    _fields_ = [(n, ct.c_double) for n in ("t_start_us", "i_pre", "i_post", "i_os", "i_peak")] + [
        (n, ct.c_int32) for n in ("start", "dur_ms", "ch", "kind", "flags", "raw_n", "raw_first")] + [
        ("raw_t_us", ct.c_double)]


class HostOut(ct.Structure):
    """Gegenstück zu ``struct host_out`` in det_host.c, Reihenfolge und Typen müssen gleich sein."""

    _fields_ = [("ev", ct.POINTER(HostEvent)), ("raw", ct.POINTER(ct.c_int32)), ("rms", ct.POINTER(ct.c_float))] + [
        (n, ct.c_int32) for n in ("max_ev", "n_ev", "max_rms", "n_rms", "keep_slots")]


@dataclass
class Out:
    """Ergebnis des C-Kerns: Events, Rohdatenfenster (Zeile = Event), 1-s-Werte in mA, Zähler."""

    events: list[HostEvent]
    raw: np.ndarray
    rms: np.ndarray
    stats: dict[str, int]


@pytest.fixture(scope="session")
def lib(tmp_path_factory: pytest.TempPathFactory) -> ct.CDLL:
    """Rechenkern und Brücke einmal je Testlauf übersetzen (Warnungen sind Fehler) und laden."""
    so = tmp_path_factory.mktemp("det") / "det_host.so"
    src = SENSOR / "src"
    subprocess.run([CC, "-std=c99", "-O2", "-Wall", "-Wextra", "-Werror", "-shared", "-fPIC", f"-I{src / 'det'}",
                    f"-I{src / 'acq'}", f"-I{SENSOR / 'include'}", str(HERE / "det_host.c"),
                    str(src / "det" / "det_core.c"), str(src / "acq" / "acq_time.c"), "-lm", "-o", str(so)], check=True)
    return ct.CDLL(str(so))


def run_c(lib: ct.CDLL, chans: list[np.ndarray], fs_mhz: int, *, bad: np.ndarray | None = None,
          gaps: tuple[int, ...] = (), raw_max: int = 200, keep: bool = False) -> Out:
    """Signal durch den C-Kern schicken.

    Args:
        lib: Bibliothek aus der Fixture.
        chans: Rohwerte je Kanal in LSB; fehlende Kanäle sind 0.
        fs_mhz: Datenrate in mHz.
        bad: Je Abtastwert True = falsches CRC, für alle Kanäle.
        gaps: Nummern der Blöcke, vor denen eine Lücke liegt.
        raw_max: Rohdatenfenster je Stunde.
        keep: True = Fenster nie freigeben, wie bei vollem Flash.

    Returns:
        Kopien der Ausgabefelder.
    """
    r = ref.Raster(fs_mhz)
    n_blk = len(chans[0]) // r.n_block
    n = n_blk * r.n_block
    x = np.zeros((n, CH), dtype=np.int32)
    for i, c in enumerate(chans):
        x[:, i] = c[:n]
    b = np.zeros(n, dtype=np.uint8) if bad is None else bad[:n].astype(np.uint8)
    g = np.zeros(n_blk, dtype=np.uint8)
    g[list(gaps)] = 1
    ev, raw = (HostEvent * 500)(), np.zeros((500, RAW_MAX), dtype=np.int32)
    rms = np.zeros((1000, CH), dtype=np.float32)
    out = HostOut(ev, raw.ctypes.data_as(ct.POINTER(ct.c_int32)), rms.ctypes.data_as(ct.POINTER(ct.c_float)),
                  500, 0, 1000, 0, int(keep))
    st = (ct.c_uint32 * 6)()
    assert lib.host_run(ct.c_uint32(fs_mhz), ct.c_uint16(r.n_half), ct.c_uint16(r.n_rms_1s), ct.c_float(LSB_MA),
                        ct.c_uint32(raw_max), x.ctypes.data_as(ct.c_void_p), b.ctypes.data_as(ct.c_void_p),
                        g.ctypes.data_as(ct.c_void_p), ct.c_uint32(n_blk), ct.byref(out), st) == 0
    # Reihenfolge wie struct det_stats
    names = ("events", "discarded", "no_slot", "quota", "gaps", "bad_frames")
    return Out(list(ev[:out.n_ev]), raw, rms[:out.n_rms], dict(zip(names, st)))


def run_ref(x: np.ndarray, fs_mhz: int, bad: np.ndarray | None = None, gaps: tuple[int, ...] = ()) -> ref.Result:
    """Dasselbe für einen Kanal mit der Python-Referenz; Argumente wie ``run_c``."""
    r = ref.Raster(fs_mhz)
    det = ref.Detector(r, LSB_MA)
    for b in range(len(x) // r.n_block):
        if b in gaps:
            det.gap()
        s = slice(b * r.n_block, (b + 1) * r.n_block)
        det.block(x[s], None if bad is None else ~bad[s])
    return det.res


def same(c: HostEvent, p: ref.Event) -> None:
    """Ein Event beider Fassungen vergleichen; F_RAW kennt nur die Firmware."""
    assert abs(c.start - p.start) <= 1 and c.kind == p.kind
    assert c.flags & ~ref.F_RAW == p.flags
    assert abs(c.dur_ms - p.dur_ms) <= 1
    for a, b in ((c.i_pre, p.i_pre_ma), (c.i_post, p.i_post_ma), (c.i_os, p.i_os_ma), (c.i_peak, p.i_peak_ma)):
        assert a == pytest.approx(b, abs=1, rel=2e-4)


def mixed_loads(seed: int) -> list[list[Load]]:
    """Acht Kanäle mit verschiedenen Lasten, Schaltzeiten zufällig über die Netzperiode verteilt."""
    rng = np.random.default_rng(seed)
    t = lambda base: base + float(rng.uniform(0, 0.4))  # noqa: E731
    return [
        [Load(resistive(9000), t(1), t(4)), Load(resistive(2000), t(6), t(8))],
        [Load(resistive(60), t(1), t(5))],
        [Load(smps(300, 40), t(2), t(7)), Load(resistive(1000), t(3.5), t(5))],
        [Load(motor(4000), t(1), t(6))],
        [Load(transformer(800), t(2), t(8))],
        [Load(ramp(3000, 8.0), t(1))],
        [Load(resistive(20), t(2), t(4))],                      # unter der Schwelle
        [Load(resistive(35_000), t(1), t(1.5)), Load(motor(30_000, 8), t(4), t(8))],  # übersteuert
    ]


@pytest.mark.parametrize("fs_mhz", RATES)
@pytest.mark.parametrize("seed", range(6))
def test_same_events_and_rms(lib: ct.CDLL, fs_mhz: int, seed: int) -> None:
    """Gleiche Events und 1-s-Werte auf allen acht Kanälen zugleich, mit verschiedenen Offsets.

    Mindestens 12 Events, damit der Vergleich nicht mit leeren Listen besteht.
    """
    chans = [signal(ld, 10, fs_mhz / 1000, seed=seed * 10 + i, offset_lsb=300.0 * i - 900)
             for i, ld in enumerate(mixed_loads(seed))]
    out = run_c(lib, chans, fs_mhz)
    total = 0
    for i, x in enumerate(chans):
        want = run_ref(x, fs_mhz)
        got = sorted((e for e in out.events if e.ch == i), key=lambda e: e.start)
        assert len(got) == len(want.events), f"Kanal {i}"
        for c, p in zip(got, want.events):
            same(c, p)
        np.testing.assert_allclose(out.rms[:, i], want.rms_1s_ma, rtol=2e-4, atol=0.2)
        total += len(got)
    assert total >= 12 and out.stats["events"] == total


@pytest.mark.parametrize("fs_mhz", RATES)
def test_same_after_gap_and_bad_frames(lib: ct.CDLL, fs_mhz: int) -> None:
    """Lücken in Ruhe und im Übergang sowie 1 % falsche Rahmen führen in beiden Fassungen zum Gleichen."""
    x = signal([Load(resistive(2000), 1.003, 3.5), Load(motor(1000), 4.2), Load(resistive(5000), 5.1)], 7, fs_mhz / 1000)
    bad = np.random.default_rng(3).random(len(x)) < 0.01
    x[bad] = 8_000_000
    gaps = (150, 215, 255)                 # 3 s in Ruhe, 4,3 s im Motoranlauf, 5,1 s
    want, out = run_ref(x, fs_mhz, bad, gaps), run_c(lib, [x], fs_mhz, bad=bad, gaps=gaps)
    assert len(out.events) == len(want.events) >= 4
    for c, p in zip(out.events, want.events):
        same(c, p)
    assert out.stats["gaps"] == 3
    n = ref.Raster(fs_mhz).n_block
    assert out.stats["bad_frames"] == np.count_nonzero(bad[:len(bad) // n * n])


def test_event_time_and_raw_window(lib: ct.CDLL) -> None:
    """Startzeit passt zum Abtastwert, das Fenster beginnt 160 Werte (40 ms) davor und trägt Rohwerte."""
    x = signal([Load(resistive(3000), 1.0071, 3.0042)], 5)
    out = run_c(lib, [x], 4_000_000)
    assert len(out.events) == 2
    for i, e in enumerate(out.events):
        # 250 µs je Wert, Anker beginnt bei 1 s; der Wert k ist am Ende seiner Periode fertig (k + 1)
        assert e.t_start_us == pytest.approx(1e6 + (e.start + 1) * 250, abs=1.5)
        assert e.flags & ref.F_RAW and e.raw_n == RAW_MAX and e.raw_first == e.start - 160
        assert e.raw_t_us == pytest.approx(e.t_start_us - 160 * 250, abs=1.5)
        np.testing.assert_array_equal(out.raw[i], x[e.raw_first:e.raw_first + RAW_MAX])


def test_long_transition_keeps_start_time(lib: ct.CDLL) -> None:
    """Die Blockanker reichen gut 1 s zurück; die Startzeit steht schon beim Auslösen fest."""
    out = run_c(lib, [signal([Load(transformer(3000, 10, 0.6), 1.0)], 7)], 4_000_000)
    e = out.events[0]
    assert e.dur_ms > 1500 and e.t_start_us == pytest.approx(1e6 + (e.start + 1) * 250, abs=1.5)


def test_raw_windows_limited(lib: ct.CDLL) -> None:
    """Stundengrenze oder kein freies Fenster: nur die Rohdaten entfallen, nie das Event."""
    loads = [Load(resistive(1000), 0.5 + i, 1.0 + i) for i in range(12)]
    x = signal(loads, 13)
    out = run_c(lib, [x], 4_000_000, raw_max=5)
    assert len(out.events) == 24 and sum(bool(e.raw_n) for e in out.events) == 5 and out.stats["quota"] == 19
    out = run_c(lib, [x], 4_000_000, keep=True)      # Empfänger gibt nichts frei: Events kommen trotzdem
    assert len(out.events) == 24 and sum(bool(e.raw_n) for e in out.events) == 8 and out.stats["no_slot"] == 16


def test_discarded_trigger_frees_slot(lib: ct.CDLL) -> None:
    """Verworfene Auslösungen geben ihr Fenster zurück, sonst wären nach acht alle belegt."""
    loads = [Load(resistive(1000), 0.5 + 0.7 * i, 0.55 + 0.7 * i) for i in range(12)]
    out = run_c(lib, [signal(loads, 10)], 4_000_000)
    assert out.events == [] and out.stats["discarded"] == 12 and out.stats["no_slot"] == 0


def test_ram_budget(lib: ct.CDLL) -> None:
    """≈ 26 KB Ringe + 23 KB Fenster + Verlauf je Kanal; Reserve im RAM-Budget des Plans (4.2)."""
    assert lib.host_core_size() < 60_000
