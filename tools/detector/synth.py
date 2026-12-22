"""Synthetische Lastströme für die Tests des Detektors.

Erzeugt Rohwerte (int24, LSB) wie vom ADC: Laststrom in mA, Wandler und
Eingangsstufe als Nennfaktor, dazu Rauschen (≈ 40 LSB eff.) und Offset wie an
Einheit 01 gemessen (docs/bringup/einheit-01-protokoll.md 3.3/3.4). Das
Sinc3-Filter des ADC wird durch Mitteln einer zehnfach feineren Abtastung
angenähert.

Die Formen und Größen der Einschaltströme sind Annahmen in der Größenordnung
üblicher Herstellerangaben [Schätzung], keine Messwerte. Sie ersetzen die
Mitschnitte echter Lasten (AP3) nicht.

SPDX-License-Identifier: MIT
"""

from __future__ import annotations

from collections.abc import Callable
from dataclasses import dataclass

import numpy as np

LSB_MA = 143.0511474609375e-9 * 2000 / 32 * 1000      # mA primär je LSB bei Gain 1
OVERSAMPLE = 10
Wave = Callable[[np.ndarray, np.ndarray], np.ndarray]   # (Zeit seit Einschalten, Netzphase) → mA


def resistive(rms_ma: float) -> Wave:
    return lambda t, ph: rms_ma * np.sqrt(2) * np.sin(ph)


def smps(rms_ma: float, inrush: float = 30.0, tau_s: float = 300e-6) -> Wave:
    """Schaltnetzteil/LED: Ladestrompuls beim Einschalten, danach schmale Pulse am Scheitel."""
    width = 0.12                                        # halbe Pulsbreite als Anteil der Halbwelle
    pk = rms_ma / np.sqrt(width)                        # sin²-Puls über 2·width der Halbwelle

    def wave(t: np.ndarray, ph: np.ndarray) -> np.ndarray:
        x = (ph / np.pi) % 1.0
        pulse = np.where(np.abs(x - 0.5) < width, np.cos((x - 0.5) / width * np.pi / 2), 0.0)
        steady = pk * pulse * np.sign(np.sin(ph))
        kick = np.sign(np.sin(ph[0])) if len(ph) else 1.0
        return steady + kick * inrush * rms_ma * np.sqrt(2) * np.exp(-t / tau_s)
    return wave


def motor(rms_ma: float, factor: float = 6.0, t_start_s: float = 0.4) -> Wave:
    """Direktanlauf: Anlaufstrom factor × Nennstrom, fällt nach t_start_s auf den Nennwert."""
    return lambda t, ph: (rms_ma * (1 + (factor - 1) / (1 + np.exp((t - t_start_s) / (0.08 * t_start_s))))
                          * np.sqrt(2) * np.sin(ph - 0.6))


def transformer(rms_ma: float, factor: float = 10.0, tau_s: float = 0.15) -> Wave:
    """Trafo: einseitige Stromhalbwellen, klingen mit tau_s ab."""
    return lambda t, ph: (rms_ma * np.sqrt(2) * np.sin(ph - 1.4)
                          + factor * rms_ma * np.sqrt(2) * np.exp(-t / tau_s)
                          * np.clip(np.sin(ph), 0, None) ** 3)


def ramp(rms_ma: float, t_ramp_s: float) -> Wave:
    """Sanftanlauf: Strom steigt linear."""
    return lambda t, ph: rms_ma * np.clip(t / t_ramp_s, 0, 1) * np.sqrt(2) * np.sin(ph)


@dataclass
class Load:
    wave: Wave
    t_on: float
    t_off: float = np.inf


def signal(loads: list[Load], dur_s: float, fs: float = 4000.0, *, f_mains: float = 50.0, noise_lsb: float = 40.0,
           offset_lsb: float = 500.0, lsb_ma: float = LSB_MA, seed: int = 1) -> np.ndarray:
    """Rohwerte eines Kanals als int32 im 24-bit-Bereich."""
    n = int(round(dur_s * fs))
    t = (np.arange(n * OVERSAMPLE) + 0.5) / (fs * OVERSAMPLE)
    ph = 2 * np.pi * f_mains * t
    i = np.zeros_like(t)
    for ld in loads:
        on = (t >= ld.t_on) & (t < ld.t_off)
        i[on] += ld.wave(t[on] - ld.t_on, ph[on])
    i = i.reshape(n, OVERSAMPLE).mean(axis=1)
    rng = np.random.default_rng(seed)
    raw = np.rint(i / lsb_ma + offset_lsb + rng.normal(0, noise_lsb, n))
    return np.clip(raw, -(1 << 23), (1 << 23) - 1).astype(np.int32)
