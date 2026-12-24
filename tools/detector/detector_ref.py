#!/usr/bin/env python3
"""Referenzdetektor: findet Ein- und Ausschaltvorgänge in Mitschnitten (Softwareplan 4.5, AP7).

Derselbe Algorithmus läuft in C auf der Einheit (firmware/sensor/src/det/det_core.c).
Beide Fassungen sind absichtlich gleich aufgebaut und werden mit denselben
Signalen gegeneinander geprüft (tests/test_c_vs_ref.py). Wer hier etwas ändert,
ändert es dort im selben Commit.

Ablauf je Kanal, Raster aus der Datenrate (nie fest 4000/80/40):

1. Offset abziehen (langsames Mittel, eingefroren während eines Übergangs).
2. Effektivwert über 20 ms in Schritten von 10 ms („Halbschritt“).
3. Detektor DSC: Mittel von W Effektivwerten nach einer Lücke G minus Mittel
   von W Werten davor. Über der Schwelle wird bis zum lokalen Maximum gewartet,
   höchstens ``ARM_MAX`` Halbschritte (langsame Rampen haben kein Maximum).
4. Startzeitpunkt im Differenzsignal e[k] = x[k] - x[k - Periode] mit lokal
   geschätzter Rauschstreuung; sonst „Zeit grob“ (10 ms).
5. Übergang, bis der Effektivwert über 5 Halbschritte ruhig ist (höchstens 5 s).
6. Langsamer Vergleich über 1 s: Der DSC sieht bei W = 3, G = 2 nur Änderungen
   innerhalb von 50 ms, ein Sanftanlauf unter ≈ 0,6 A/s bliebe unsichtbar
   (nur das Ausschalten käme an). Solche Übergänge bekommen „Zeit grob“.

Aufruf mit den Dateien von tools/capture/capture.py::

    python detector_ref.py wasserkocher.csv
    python detector_ref.py led_lampe.csv --thr-abs-ma 50 --json events.json --plot led.png

SPDX-License-Identifier: MIT
"""

from __future__ import annotations

import argparse
import csv
import json
import math
import sys
from dataclasses import asdict, dataclass, field
from pathlib import Path

import numpy as np

# Flags wie im Paketformat (proto/FORMAT.md 3), Bit 0 bis 6
F_OVERRANGE, F_CRC, F_MERGED, F_RAW, F_TIME_COARSE, F_GAP, F_TIMEOUT = (1 << i for i in range(7))
FLAG_NAMES = ("Übersteuerung", "CRC", "zusammengefasst", "Rohdaten", "Zeit grob", "Lücke", "Zeitüberschreitung")
RISING, FALLING = 1, 2  # Feld kind

SETTLE_N = 5            # Halbschritte Ruhe bis zum Ende des Übergangs (Plan 4.5 Punkt 4)
ARM_MAX = 5             # höchstens so viele Halbschritte auf das lokale Maximum warten
START_RUN = 4           # so viele Werte hintereinander über der Schwelle (Punkt 5)
SPIKE_FACTOR = 3.0      # oder ein einzelner Wert weit darüber (Ladestromspitze < 1 ms)
SIGMA_FACTOR = 6.0      # Schwelle der Startsuche in Streuungen des Rauschens
STEP_FRACTION = 0.2     # Schwelle mindestens 20 % der Sprunghöhe (Spitzenwert)
BACKTRACK_FRACTION = 0.01  # beim Zurückgehen gilt 1 % der Sprunghöhe noch als Signal
DISCARD_FACTOR = 0.8    # kleinere bleibende Änderung als 0,8 × Schwelle: verworfen
OFFSET_TAU_S = 30.0     # Zeitkonstante der Offset-Nachführung
FULL_SCALE = (1 << 23) - 1  # Vollausschlag des ADC in LSB
DUR_TIMEOUT = 0xFFFF    # dur_ms bei Zeitüberschreitung
RING_HALVES = 20        # Rohdaten-Ring 200 ms
SLOW_N = 100            # Abstand des langsamen Vergleichs in Halbschritten (1 s)
SLOW_SETTLE_N = 50      # Ruhe nach einem langsamen Übergang (0,5 s)


@dataclass(frozen=True)
class Raster:
    """Ganzzahlige Raster wie adc_raster.h, abgeleitet aus der Datenrate in mHz."""

    fs_mhz: int = 4_000_000

    @property
    def fs(self) -> float:
        """Datenrate in Hz."""
        return self.fs_mhz / 1000

    @property
    def n_block(self) -> int:
        """Abtastwerte je Block (20 ms), auf ganze Werte gerundet."""
        return (self.fs_mhz + 25_000) // 50_000

    @property
    def n_half(self) -> int:
        """Abtastwerte je Halbschritt (10 ms)."""
        return self.n_block // 2

    @property
    def n_rms_1s(self) -> int:
        """Abtastwerte je 1-s-Effektivwert, gerundet."""
        return (self.fs_mhz + 500) // 1000


@dataclass
class Params:
    """Einstellbare Parameter mit den Startwerten aus Plan 4.5 (in C: ``det_params_default()``)."""

    w: int = 3               # Fenster W in Halbschritten
    g: int = 2               # Lücke G in Halbschritten
    thr_abs_ma: float = 30.0
    thr_rel: float = 0.03    # Anteil des Pegels
    rest_ma: float = 10.0    # Ruhe: Spannweite der Effektivwerte höchstens so groß ...
    rest_rel: float = 0.01   # ... oder dieser Anteil ihres Mittels
    max_trans_ms: int = 5000

    def check(self) -> None:
        """Fenster gegen den Rohdaten-Ring prüfen.

        Raises:
            ValueError: W, G oder ihre Summe liegen außerhalb des Bereichs.
        """
        if not (1 <= self.w <= 6 and 0 <= self.g <= 6 and self.w + self.g <= 8):
            raise ValueError("Fenster W 1–6, Lücke G 0–6, zusammen höchstens 8 Halbschritte (Rohdaten-Ring)")


@dataclass
class Event:
    """Ein erkannter Schaltvorgang; Ströme sind Effektivwerte in mA primär, außer der Spitze."""

    start: int              # Index des Abtastwerts, Beginn des Übergangs
    dur_ms: int             # DUR_TIMEOUT = Zeitüberschreitung
    kind: int               # RISING oder FALLING
    flags: int              # F_*
    i_pre_ma: float
    i_post_ma: float
    i_os_ma: float          # größter 20-ms-Effektivwert im Übergang
    i_peak_ma: float        # betragsgrößter Abtastwert im Übergang

    def flag_text(self) -> str:
        """Gesetzte Flags als Klartext, durch Komma getrennt."""
        return ", ".join(n for i, n in enumerate(FLAG_NAMES) if self.flags >> i & 1)


@dataclass
class Result:
    """Ausgabe des Detektors für einen Kanal."""

    events: list[Event] = field(default_factory=list)
    rms_1s_ma: list[float] = field(default_factory=list)
    discarded: int = 0      # Auslösungen ohne bleibende Änderung


class Detector:
    """Ein Kanal, blockweise gefüttert (n_block Werte je Aufruf).

    Zustände: Ruhe (``armed`` = ``trans`` = False), Warten auf das lokale Maximum (``armed``),
    Übergang (``trans``). Halbschritte ``h`` und Startwerte ``start_k`` zählen ab der letzten Lücke
    (``base``), Abtastwerte in den Ergebnissen ab dem Anfang des Signals.
    """

    def __init__(self, raster: Raster, lsb_ma: float, params: Params | None = None,
                 offset: float | None = None) -> None:
        """Detektor anlegen.

        Args:
            raster: Raster zur Datenrate.
            lsb_ma: mA primär je LSB. Das Signal muss in LSB vorliegen, sonst wird Übersteuerung nie erkannt.
            params: Parameter, None = Startwerte.
            offset: Startwert des Offsets in LSB, None = Mittelwert des ersten Blocks.

        Raises:
            ValueError: Parameter unzulässig.
        """
        self.r, self.lsb, self.p = raster, lsb_ma, params or Params()
        self.p.check()
        self.offset = offset
        self.res = Result()
        self.total = 0                       # Abtastwerte insgesamt
        self.gap_level: float | None = None  # Pegel vor der letzten Lücke in mA
        self.gap_start = 0
        self._sq1s, self._n1s = 0.0, 0       # Summe der Quadrate und Anzahl der laufenden Sekunde
        self._restart()

    # ---------------------------------------------------------------- Zustand
    def _restart(self) -> None:
        """Verlauf verwerfen und neu einschwingen (Start oder Lücke); Offset und Ergebnisse bleiben."""
        self.base = self.total               # erster Abtastwert seit der letzten Lücke
        self.x = np.zeros(0)                 # ab self.x0, Rohwerte
        self.bad = np.zeros(0, dtype=bool)
        self.x0 = self.total
        self.msq: list[float] = []           # Mittel der Quadrate je Halbschritt
        self.rms: list[float] = []           # rms[h] über die Halbschritte h-1, h
        self.quiet_from = 1                  # erster Halbschritt, den die Vergleiche nutzen dürfen
        self.armed = False
        self.trans = False

    def gap(self) -> None:
        """Erfassungslücke: laufenden Übergang abschließen, danach neu einschwingen.

        Der letzte Pegel wird gemerkt und nach dem Einschwingen verglichen (``_after_gap``).
        """
        if self.trans:
            self._finish(len(self.rms) - 1, F_GAP | F_TIMEOUT, timeout=True)
        if self.gap_level is None and len(self.rms) > self.p.w:
            self.gap_level = float(np.mean(self.rms[-self.p.w:]))
            self.gap_start = self.total
        self._sq1s, self._n1s = 0.0, 0
        self._restart()

    # ---------------------------------------------------------------- Eingang
    def block(self, raw: np.ndarray, valid: np.ndarray | None = None) -> None:
        """Einen Block verarbeiten; Events landen in ``res``.

        Args:
            raw: n_block Rohwerte in LSB.
            valid: Je Wert False = falsches CRC, None = alle gültig. Ungültige Werte werden durch die
                gleiche Stelle der vorigen Netzperiode ersetzt.
        """
        r = self.r
        raw = np.asarray(raw, dtype=float)
        assert len(raw) == r.n_block
        bad = np.zeros(len(raw), dtype=bool) if valid is None else ~np.asarray(valid, dtype=bool)
        if bad.any():                        # Ersatzwert: gleiche Stelle der vorigen Periode
            prev = self.x[-r.n_block:] if len(self.x) >= r.n_block else np.full(r.n_block, self.offset or 0.0)
            raw = np.where(bad, prev, raw)
        if self.offset is None:
            self.offset = float(raw.mean())
        self.x = np.concatenate([self.x, raw])
        self.bad = np.concatenate([self.bad, bad])
        for h in range(2):
            seg = raw[h * r.n_half:(h + 1) * r.n_half]
            self._half(seg)
        # Offset nur in Ruhe nachführen: einseitige Einschaltströme würden ihn verziehen
        if not (self.trans or self.armed):
            self.offset += (float(raw.mean()) - self.offset) * (r.n_block / r.fs / OFFSET_TAU_S)
        keep = RING_HALVES * r.n_half
        if len(self.x) > keep:
            cut = len(self.x) - keep
            self.x, self.bad, self.x0 = self.x[cut:], self.bad[cut:], self.x0 + cut

    def _half(self, seg: np.ndarray) -> None:
        """Einen Halbschritt verrechnen: 1-s-Effektivwert, gleitender 20-ms-Effektivwert, Zustand."""
        assert self.offset is not None
        v = (seg - self.offset) * self.lsb
        for part in v:                       # Sekundengrenze kann im Halbschritt liegen
            self._sq1s += part * part
            self._n1s += 1
            if self._n1s == self.r.n_rms_1s:
                self.res.rms_1s_ma.append(math.sqrt(self._sq1s / self._n1s))
                self._sq1s, self._n1s = 0.0, 0
        self.total += len(seg)
        self.msq.append(float(np.mean(v * v)))
        h = len(self.msq) - 1
        self.rms.append(math.sqrt((self.msq[h] + self.msq[h - 1]) / 2) if h else math.sqrt(self.msq[0]))
        if self.trans:
            self._track(seg)
            self._transition(h)
        else:
            self._idle(h)

    # ---------------------------------------------------------------- Detektor
    def _dsc(self, h: int) -> tuple[float, float, float] | None:
        """(d, Mittel davor, Schwelle) am Halbschritt h, None ohne vollständige Vorgeschichte.

        d ist das Mittel der jüngsten W Effektivwerte minus das Mittel der W Werte vor der Lücke G, in mA.
        """
        w, g = self.p.w, self.p.g
        lo = h - (2 * w + g - 1)
        if lo < self.quiet_from:
            return None
        pre = float(np.mean(self.rms[lo:lo + w]))
        post = float(np.mean(self.rms[h - w + 1:h + 1]))
        return post - pre, pre, self._thr(pre, post)

    def _thr(self, a: float, b: float) -> float:
        """Auslöseschwelle in mA: absolut, bei großen Strömen relativ zum größeren der beiden Pegel."""
        return max(self.p.thr_abs_ma, self.p.thr_rel * max(a, b))

    def _idle(self, h: int) -> None:
        """Ruhe oder Warten: Schwelle prüfen, das Maximum von |d| abwarten, dann auslösen."""
        if h < self.p.w + self.p.g + SETTLE_N:   # Ring reicht noch nicht für die Startsuche
            return
        if self.gap_level is not None:
            self._after_gap(h)
        d = self._dsc(h)
        if d is None:
            return
        diff, pre, thr = d
        if not self.armed:
            if abs(diff) > thr:
                self.armed, self.arm_h, self.i_pre, self.best = True, h, pre, diff
            else:
                self._slow(h)
            return
        if abs(diff) > abs(self.best) and h - self.arm_h < ARM_MAX:
            self.best = diff
            return
        self._trigger(h)

    def _after_gap(self, h: int) -> None:
        """Pegel vor und nach einer Lücke vergleichen: Schalten in der Lücke bleibt nicht verborgen.

        Das Event trägt den Beginn der Lücke als Zeit und die Dauer 0.
        """
        before, now = self.gap_level, float(np.mean(self.rms[h - self.p.w + 1:h + 1]))
        self.gap_level = None
        assert before is not None
        if abs(now - before) > self._thr(before, now):
            self.res.events.append(Event(self.gap_start, 0, RISING if now > before else FALLING,
                                         F_GAP | F_TIME_COARSE, before, now, max(before, now), 0.0))

    def _slow(self, h: int) -> None:
        """Mittel über W Werte jetzt gegen das Mittel vor 1 s; Beginn auf 10 ms aus dem Verlauf.

        Beginn ist der erste von W Halbschritten hintereinander, die um mehr als ein Viertel der
        Schwelle vom alten Pegel abweichen.
        """
        w, lo = self.p.w, h - SLOW_N - self.p.w + 1
        if lo < self.quiet_from:
            return
        pre, now = float(np.mean(self.rms[lo:lo + w])), float(np.mean(self.rms[h - w + 1:h + 1]))
        thr = self._thr(pre, now)
        if abs(now - pre) <= thr:
            return
        k, run = h, 0
        for i in range(lo + w, h + 1):
            run = run + 1 if abs(self.rms[i] - pre) > thr / 4 else 0
            if run == w:
                k = i - w + 1
                break
        self.trans, self.slow, self.trig_h, self.above = True, True, h, True
        self.i_pre, self.best = pre, now - pre
        self.flags = F_TIME_COARSE
        self.start_h, self.start_k = k, k * self.r.n_half
        self.i_os = max(self.rms[k:h + 1])
        self.i_peak = 0.0
        self._track(self.x[max(0, self.base + self.start_k - self.x0):self.total - self.x0])
        self._transition(h)

    def _trigger(self, h: int) -> None:
        """Übergang eröffnen: Startzeitpunkt suchen und die schon gelaufenen Werte nachholen.

        Findet sich kein Startzeitpunkt, gilt der Halbschritt der Auslösung mit „Zeit grob“.
        """
        r = self.r
        self.armed, self.trans, self.slow, self.trig_h = False, True, False, h
        self.flags = 0
        self.above = True
        lo = (self.arm_h - self.p.w - self.p.g) * r.n_half
        k = self._find_start(lo, (h + 1) * r.n_half)
        if k is None:
            k = self.arm_h * r.n_half
            self.flags |= F_TIME_COARSE
        self.start_k = k                     # relativ zu base
        self.start_h = k // r.n_half
        self.i_os = max(self.rms[min(self.start_h + 1, h):h + 1])
        self.i_peak = 0.0
        self._track(self.x[self.base + k - self.x0:self.total - self.x0])
        self._transition(h)

    def _find_start(self, lo: int, hi: int) -> int | None:
        """Ersten Abtastwert des Übergangs im Differenzsignal suchen (Plan 4.5 Punkt 5).

        Args:
            lo: Beginn der Suche, Abtastwerte ab ``base``; davor liegt eine Periode für die Rauschstreuung.
            hi: Ende der Suche (ausschließlich).

        Returns:
            Abtastwert ab ``base``, None, wenn nichts deutlich genug aus dem Rauschen ragt.
        """
        r = self.r
        x = self.x * self.lsb
        o = self.base - self.x0              # Index relativ zu base → Index in x
        per = r.n_block
        e = lambda a, b: x[o + a:o + b] - x[o + a - per:o + b - per]  # noqa: E731
        # Differenz zur vorigen Netzperiode: ein gleichbleibender Laststrom fällt heraus
        sigma = math.sqrt(float(np.mean(e(lo - per, lo) ** 2)))
        step = abs(self.best) * math.sqrt(2)  # Sprunghöhe als Spitzenwert, sinusförmig gerechnet
        low = max(SIGMA_FACTOR * sigma, BACKTRACK_FRACTION * step)
        thr = max(SIGMA_FACTOR * sigma, STEP_FRACTION * step)
        a = np.abs(e(lo, hi))
        run = 0
        for i, v in enumerate(a):
            run = run + 1 if v > thr else 0
            if run == START_RUN or v > SPIKE_FACTOR * thr:
                i -= run - 1                   # Anfang der Folge
                j = i                          # zurück bis zum Rauschen, über kurze Nulldurchgänge hinweg
                while j > 0 and i - j <= r.n_half // 8:
                    j -= 1
                    if a[j] > low:
                        i = j
                return lo + i
        return None

    def _track(self, seg: np.ndarray) -> None:
        """Spitzenwert, Übersteuerung und CRC-Fehler der jüngsten Werte in den Übergang übernehmen.

        Args:
            seg: Rohwerte in LSB, die mit dem zuletzt verarbeiteten Wert enden.
        """
        assert self.offset is not None
        self.i_peak = max(self.i_peak, float(np.max(np.abs(seg - self.offset))) * self.lsb)
        if np.max(np.abs(seg)) >= FULL_SCALE:
            self.flags |= F_OVERRANGE
        a = (self.total - len(seg)) - self.x0  # Stelle von seg im Ring
        if self.bad[a:a + len(seg)].any():
            self.flags |= F_CRC

    def _transition(self, h: int) -> None:
        """Laufenden Übergang fortschreiben und beenden, sobald der Effektivwert ruhig ist.

        Steigt |d| in gleicher Richtung ein zweites Mal über die Schwelle, gilt das Event als
        „zusammengefasst“. Nach ``max_trans_ms`` endet der Übergang mit Zeitüberschreitung.
        """
        self.i_os = max(self.i_os, self.rms[h])
        d = self._dsc(h)
        if d is not None:
            above = abs(d[0]) > d[2] and (d[0] > 0) == (self.best > 0)
            if above and not self.above:
                self.flags |= F_MERGED
            self.above = above
        n = SLOW_SETTLE_N if self.slow else SETTLE_N
        if h - n > self.start_h:
            win = self.rms[h - n + 1:h + 1]
            if max(win) - min(win) < max(self.p.rest_ma, self.p.rest_rel * float(np.mean(win))):
                self._finish(h, 0)
                return
        if (h - self.trig_h) * self.r.n_half * 1000 >= self.p.max_trans_ms * self.r.fs:
            self._finish(h, F_TIMEOUT, timeout=True)

    def _finish(self, h: int, flags: int, timeout: bool = False) -> None:
        """Übergang abschließen und als Event ablegen, oder ohne bleibende Änderung verwerfen.

        Args:
            h: letzter Halbschritt des Übergangs.
            flags: zusätzliche Flags.
            timeout: True = nicht zur Ruhe gekommen, Dauer wird DUR_TIMEOUT.
        """
        n = SLOW_SETTLE_N if self.slow else SETTLE_N
        i_post = float(np.mean(self.rms[max(0, h - SETTLE_N + 1):h + 1]))
        self.trans = False
        self.quiet_from = h + 1 if timeout else h - n + 1
        if abs(i_post - self.i_pre) < DISCARD_FACTOR * self._thr(self.i_pre, i_post):
            self.res.discarded += 1
            return
        end = (h - n) * self.r.n_half
        dur = DUR_TIMEOUT if timeout else int(max(0, end - self.start_k) * 1000 / self.r.fs + 0.5)
        self.res.events.append(Event(self.base + self.start_k, dur, RISING if i_post > self.i_pre else FALLING,
                                     self.flags | flags, self.i_pre, i_post, max(self.i_os, i_post), self.i_peak))


def run(raw: np.ndarray, raster: Raster, lsb_ma: float, params: Params | None = None,
        offset: float | None = None) -> Result:
    """Ganzer Mitschnitt eines Kanals; ein unvollständiger letzter Block entfällt.

    Args:
        raw: Rohwerte in LSB.
        raster: Raster zur Datenrate.
        lsb_ma: mA primär je LSB.
        params: Parameter, None = Startwerte.
        offset: Startwert des Offsets in LSB, None = Mittelwert des ersten Blocks.

    Returns:
        Events, 1-s-Effektivwerte und Zahl der verworfenen Auslösungen.
    """
    det = Detector(raster, lsb_ma, params, offset)
    for i in range(0, len(raw) - raster.n_block + 1, raster.n_block):
        det.block(raw[i:i + raster.n_block])
    return det.res


# ---------------------------------------------------------------- Mitschnitte
def load_capture(csv_path: Path) -> tuple[dict[str, np.ndarray], dict[str, float], Raster, np.ndarray]:
    """CSV und JSON von capture.py: Rohwerte je Kanal, Raster aus der gemessenen DRDY-Periode.

    Die CSV trägt Ampere. Der Detektor vergleicht mit dem Vollausschlag des ADC, deshalb geht es mit den
    Nennwerten der Kopfzeile und dem Korrekturfaktor (``capture.py --cal``) zurück auf ganze LSB.

    Args:
        csv_path: CSV-Datei; die JSON-Datei mit demselben Namen muss daneben liegen.

    Returns:
        ({Kanalname: Rohwerte in LSB}, {Kanalname: mA primär je LSB}, Raster, Zeitachse in s).

    Raises:
        OSError: Datei fehlt.
        KeyError: Kopfzeile ohne ``period_ns``, ``lsb_nv``, ``ratio`` oder ``burden_mohm``.
    """
    meta = json.loads(csv_path.with_suffix(".json").read_text(encoding="utf-8"))
    header, cal = meta["header"], meta.get("cal", {})
    with csv_path.open(encoding="utf-8") as fh:
        names = next(csv.reader(fh, delimiter=";"))
        data = np.loadtxt(fh, delimiter=";", ndmin=2)
    raster = Raster(round(1e12 / header["period_ns"]))  # Periode in ns -> Rate in mHz
    # nV × Übersetzung / mΩ ergibt µA
    nominal_ma = header["lsb_nv"] * header["ratio"] / header["burden_mohm"] / 1000
    raw, lsb = {}, {}
    for i, col in enumerate(names[1:], start=1):
        name = col.removesuffix("_A")
        lsb[name] = nominal_ma * cal.get(name.removeprefix("CH"), 1.0)
        raw[name] = np.rint(data[:, i] * 1000 / lsb[name])
    return raw, lsb, raster, data[:, 0]


def main(argv: list[str] | None = None) -> int:
    """Kommandozeile: Mitschnitt auswerten, Events als Tabelle und auf Wunsch als JSON und Bild.

    Args:
        argv: Argumente ohne Programmname, None = sys.argv.

    Returns:
        0, bei unlesbarem Mitschnitt oder unzulässigen Parametern 1.
    """
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("csv", type=Path, help="CSV von capture.py, die JSON-Datei liegt daneben")
    for name, val in asdict(Params()).items():
        ap.add_argument("--" + name.replace("_", "-"), type=type(val), default=val)
    ap.add_argument("--json", type=Path, help="Events zusätzlich als JSON schreiben")
    ap.add_argument("--plot", type=Path, help="Bild mit Effektivwert und Events (braucht matplotlib)")
    args = ap.parse_args(argv)
    params = Params(**{k: getattr(args, k) for k in asdict(Params())})
    try:
        params.check()
        channels, lsb, raster, t = load_capture(args.csv)
    except KeyError as exc:
        print(f"Fehler: {exc} fehlt in der JSON-Datei", file=sys.stderr)
        return 1
    except (OSError, ValueError) as exc:
        print(f"Fehler: {exc}", file=sys.stderr)
        return 1
    results = {name: run(x, raster, lsb[name], params) for name, x in channels.items()}
    print(f"{raster.fs:.2f} SPS, {raster.n_block} Werte je Block, {len(t) / raster.fs:.2f} s")
    print("Kanal     Zeit_s  Richtung  vorher_mA  nachher_mA  max_mA  Spitze_mA  Dauer_ms  Hinweise")
    out = []
    for name, res in results.items():
        for e in res.events:
            print(f"{name:5}  {t[e.start]:9.4f}  {'steigend' if e.kind == RISING else 'fallend ':8}  "
                  f"{e.i_pre_ma:9.1f}  {e.i_post_ma:10.1f}  {e.i_os_ma:6.0f}  {e.i_peak_ma:9.0f}  "
                  f"{'>max' if e.dur_ms == DUR_TIMEOUT else e.dur_ms:>8}  {e.flag_text()}")
            out.append({"kanal": name, "t_s": float(t[e.start]), **asdict(e)})
        if res.discarded:
            print(f"{name:5}  {res.discarded} Auslösung(en) ohne bleibende Änderung verworfen")
    if args.json:
        args.json.write_text(json.dumps(out, indent=2, ensure_ascii=False), encoding="utf-8")
    if args.plot:
        _plot(args.plot, {n: x * lsb[n] for n, x in channels.items()}, results, raster, t)
    return 0


def _plot(path: Path, channels: dict[str, np.ndarray], results: dict[str, Result], raster: Raster,
          t: np.ndarray) -> None:
    """Je Kanal den gleitenden 20-ms-Effektivwert zeichnen, Events als Linien (grün ein, rot aus).

    Args:
        path: Bilddatei, Format nach Endung.
        channels: Strom je Kanal in mA.
        results: Ergebnisse je Kanal.
        raster: Raster zur Datenrate.
        t: Zeitachse in s.
    """
    import matplotlib

    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    fig, axes = plt.subplots(len(channels), 1, figsize=(10, 2.4 * len(channels)), sharex=True, squeeze=False)
    for ax, (name, x) in zip(axes[:, 0], channels.items()):
        n = raster.n_half
        half = ((x[:len(x) // n * n] - x.mean()).reshape(-1, n) ** 2).mean(axis=1)
        rms = np.sqrt((half[1:] + half[:-1]) / 2)
        ax.plot(t[2 * n - 1::n][:len(rms)], rms, lw=0.9)
        for e in results[name].events:
            ax.axvline(t[e.start], color="tab:green" if e.kind == RISING else "tab:red", lw=1)
        ax.set_ylabel(f"{name} [mA eff.]")
        ax.grid(alpha=0.3)
    axes[-1, 0].set_xlabel("Zeit [s]")
    fig.tight_layout()
    fig.savefig(path, dpi=150)


if __name__ == "__main__":
    sys.exit(main())
