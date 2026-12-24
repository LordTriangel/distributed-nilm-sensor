#!/usr/bin/env python3
"""Auswertung von Mitschnitten aus ``capture.py`` (CSV ``t_s;CH0_A;…``).

Unterbefehle:

``datei <csv> …``
    Kennwerte je Datei und Kanal: Gleichanteil, Effektivwert, Grundschwingung,
    Frequenz, THD und Harmonische, Scheitelfaktor, 20-ms-Effektivwerte. Bei zwei
    oder mehr Kanälen der Vergleich jedes Kanals mit dem ersten (Verhältnis,
    Phase, Effektivwert der Differenz). Bei ausgelösten Mitschnitten
    (``t_s`` < 0 vorhanden) das Einschaltverhalten.

``lin <csv>:<N> …``
    Linearität über Windungszahlen: Gemessener Kanal ``--ch`` mit N Durchgängen,
    Bezugskanal ``--ref`` mit einem Durchgang am selben Leiter. Ausgegeben wird
    I(ch)/(N·I(ref)) je Datei und die Abweichung vom Mittel. Ohne ``--ref``
    wird I(ch)/N verglichen (dann geht Laständerung zwischen den Dateien ein).

``--md <datei>`` schreibt die Tabellen zusätzlich als Markdown.

Alle Ampere-Werte sind so kalibriert wie die CSV (``capture.py --cal``).

SPDX-License-Identifier: MIT
"""

from __future__ import annotations

import argparse
import csv
import math
import sys
from pathlib import Path

import numpy as np

MAINS_HZ = 50.0
N_HARM = 20  # höchste Ordnung für Harmonische und THD


def load_csv(path: Path) -> tuple[np.ndarray, dict[str, np.ndarray]]:
    """CSV aus capture.py lesen. Gibt Zeitachse und Ströme je Kanalname zurück.

    Args:
        path: Datei mit Kopf ``t_s;CH0_A;…``.

    Returns:
        (Zeit in s, {Kanalname ohne ``_A``: Strom in A}).
    """
    with path.open(newline="") as fh:
        rows = list(csv.reader(fh, delimiter=";"))
    head, data = rows[0], np.array(rows[1:], dtype=float)
    t = data[:, 0]
    chans = {h.removesuffix("_A"): data[:, i] for i, h in enumerate(head) if i > 0}
    return t, chans


def _rms(x: np.ndarray) -> float:
    """Effektivwert ohne Gleichanteil, in der Einheit von x; 0 bei leerem Feld."""
    return float(np.sqrt(np.mean((x - x.mean()) ** 2))) if len(x) else 0.0


def _full_periods(x: np.ndarray, fs: float, f0: float) -> np.ndarray:
    """Auf eine ganze Zahl Netzperioden kürzen (weniger Leckeffekt).

    Args:
        x: Abtastwerte.
        fs: Abtastrate in Hz.
        f0: Netzfrequenz in Hz.

    Returns:
        Anfang von x; mindestens ein Wert.
    """
    n = int(math.floor(len(x) * f0 / fs) * fs / f0)
    return x[:max(n, 1)]


def fundamental(x: np.ndarray, fs: float) -> tuple[float, float, float]:
    """Grundfrequenz [Hz], Effektivwert [A] und Phase [rad] der Grundschwingung.

    Frequenz aus dem größten FFT-Bin um 50 Hz (40 bis 70 Hz), verfeinert per Parabel durch
    den Logarithmus des Betrags; Amplitude und Phase dann per Projektion auf genau diese
    Frequenz (über ganze Perioden).

    Args:
        x: Strom in A.
        fs: Abtastrate in Hz.

    Returns:
        (Frequenz, Effektivwert, Phase); die Phase zählt ab dem ersten Wert von x.
    """
    x = x - x.mean()
    win = np.hanning(len(x))
    spec = np.abs(np.fft.rfft(x * win))
    freqs = np.fft.rfftfreq(len(x), 1 / fs)
    band = (freqs > 40) & (freqs < 70)
    k = int(np.argmax(np.where(band, spec, 0)))
    if 0 < k < len(spec) - 1:
        a, b, c = np.log(spec[k - 1: k + 2] + 1e-30)
        # Scheitel der Parabel durch drei Punkte, Bruchteil eines Bins
        k = k + 0.5 * (a - c) / (a - 2 * b + c)
    f0 = float(k * fs / len(x))
    xs = _full_periods(x, fs, f0)
    n = np.arange(len(xs))
    z = 2 / len(xs) * np.sum(xs * np.exp(-2j * np.pi * f0 * n / fs))
    return f0, float(abs(z) / math.sqrt(2)), float(np.angle(z))


def harmonics(x: np.ndarray, fs: float, f0: float) -> list[float]:
    """Effektivwerte der Harmonischen 1..N_HARM (unter Nyquist) per Projektion.

    Args:
        x: Strom in A.
        fs: Abtastrate in Hz.
        f0: Grundfrequenz in Hz.

    Returns:
        Effektivwerte in A, Index 0 = Grundschwingung.
    """
    xs = _full_periods(x - x.mean(), fs, f0)
    n = np.arange(len(xs))
    out = []
    for h in range(1, N_HARM + 1):
        if h * f0 >= fs / 2:
            break
        z = 2 / len(xs) * np.sum(xs * np.exp(-2j * np.pi * h * f0 * n / fs))
        out.append(float(abs(z) / math.sqrt(2)))
    return out


def channel_stats(x: np.ndarray, fs: float) -> dict:
    """Kennwerte eines Kanals im eingeschwungenen Zustand.

    Args:
        x: Strom in A.
        fs: Abtastrate in Hz.

    Returns:
        dict; ``*_a`` in A, ``thd`` und ``h_rel`` als Anteil der Grundschwingung (``h_rel[0]`` = 1),
        ``rms20_*`` aus aufeinanderfolgenden 20-ms-Fenstern.
    """
    f0, i1, ph = fundamental(x, fs)
    h = harmonics(x, fs, f0)
    per = max(1, round(fs / MAINS_HZ))  # Werte je Netzperiode (20 ms)
    win = [_rms(x[i:i + per]) for i in range(0, len(x) - per + 1, per)]
    rms = _rms(x)
    peak = float(np.max(np.abs(x - x.mean())))
    thd = math.sqrt(sum(v * v for v in h[1:])) / h[0] if h and h[0] > 0 else float("nan")
    return {
        "dc_a": float(_full_periods(x, fs, f0).mean()), "rms_a": rms, "i1_a": i1, "f0_hz": f0, "phase_rad": ph,
        "peak_a": peak, "crest": peak / rms if rms > 0 else float("nan"),
        "thd": thd, "h_rel": [v / h[0] if h[0] > 0 else float("nan") for v in h],
        "rms20_min": min(win) if win else rms, "rms20_max": max(win) if win else rms,
        "rms20_std": float(np.std(win)) if win else 0.0,
    }


def compare(x: np.ndarray, y: np.ndarray, fs: float, f0: float) -> dict:
    """y gegen x: Verhältnis der Grundschwingungen, Phase y−x, Differenz.

    Args:
        x: Bezugskanal, Strom in A.
        y: verglichener Kanal, Strom in A.
        fs: Abtastrate in Hz.
        f0: Grundfrequenz in Hz, für beide Kanäle dieselbe.

    Returns:
        dict; ``diff_rms_a`` ist der kleinere Wert aus Differenz und Summe, damit ein umgekehrt
        aufgesteckter Wandler nicht als Abweichung zählt; ``same_sign`` sagt, welcher es war.
    """
    xs, ys = _full_periods(x - x.mean(), fs, f0), _full_periods(y - y.mean(), fs, f0)
    n = np.arange(len(xs))
    e = np.exp(-2j * np.pi * f0 * n / fs)
    zx, zy = np.sum(xs * e), np.sum(ys * e)
    diff = min(_rms(xs - ys), _rms(xs + ys))
    return {
        "ratio": float(abs(zy) / abs(zx)) if abs(zx) > 0 else float("nan"),
        "phase_deg": float(np.degrees(np.angle(zy / zx))) if abs(zx) > 0 else float("nan"),
        "corr": float(np.corrcoef(xs, ys)[0, 1]),
        "diff_rms_a": diff,
        "same_sign": bool(_rms(xs - ys) <= _rms(xs + ys)),
    }


def onset(t: np.ndarray, x: np.ndarray, fs: float) -> dict | None:
    """Einschaltverhalten bei ausgelösten Mitschnitten (t < 0 = Vorlauf).

    Args:
        t: Zeit in s, 0 = Auslösung.
        x: Strom in A.
        fs: Abtastrate in Hz.

    Returns:
        dict mit Spitze der ersten 100 ms, Endwert (Median des letzten Fünftels der 20-ms-Werte) und
        der Zeit, ab der alle weiteren Werte innerhalb 1 % davon bleiben (None = nie); insgesamt
        None, wenn vor oder nach der Auslösung weniger als 10 Werte liegen.
    """
    pre = t < 0
    if pre.sum() < 10 or (~pre).sum() < 10:
        return None
    base = x[pre].mean()  # Offset aus dem Vorlauf: danach verfälscht ihn ein einseitiger Einschaltstrom
    post = x[~pre] - base
    per = max(1, round(fs / MAINS_HZ))
    win = np.array([_rms(post[i:i + per]) for i in range(0, len(post) - per + 1, per)])
    end = float(np.median(win[-max(1, len(win) // 5):])) if len(win) else 0.0
    first100 = post[: int(0.1 * fs)]
    settle = next((i for i, w in enumerate(win) if all(abs(v - end) <= 0.01 * end for v in win[i:])), None)
    return {
        "rms_pre_a": _rms(x[pre]), "rms_end_a": end,
        "peak100_a": float(np.max(np.abs(first100))) if len(first100) else 0.0,
        "peak100_rel": float(np.max(np.abs(first100)) / (end * math.sqrt(2))) if end > 0 else float("nan"),
        "rms20_max_a": float(win.max()) if len(win) else 0.0,
        "settle_1pct_ms": settle * per / fs * 1e3 if settle is not None else None,
    }


class Out:
    """Ausgabe auf Konsole und optional als Markdown."""

    def __init__(self, md: Path | None):
        """Leere Ausgabe anlegen; md ist die Markdown-Datei oder None."""
        self.md = md
        self.lines: list[str] = []

    def table(self, title: str, head: list[str], rows: list[list[str]]) -> None:
        """Tabelle ausgeben (Spalten auf gleiche Breite) und für Markdown vormerken.

        Args:
            title: Überschrift.
            head: Spaltenköpfe.
            rows: Zeilen aus fertig formatierten Texten.
        """
        print(f"\n{title}")
        w = [max(len(h), *(len(r[i]) for r in rows)) for i, h in enumerate(head)]
        print("  ".join(h.ljust(w[i]) for i, h in enumerate(head)))
        for r in rows:
            print("  ".join(c.ljust(w[i]) for i, c in enumerate(r)))
        self.lines += [f"### {title}", "", "| " + " | ".join(head) + " |",
                       "|" + "---|" * len(head)] + ["| " + " | ".join(r) + " |" for r in rows] + [""]

    def close(self) -> None:
        """Vorgemerkte Tabellen in die Markdown-Datei schreiben, falls eine verlangt ist."""
        if self.md:
            self.md.write_text("\n".join(self.lines), encoding="utf-8")
            print(f"\nMarkdown: {self.md}")


def _fs(t: np.ndarray) -> float:
    """Abtastrate in Hz aus der Zeitachse in s; der Median ist gegen gerundete Zeiten unempfindlich."""
    return 1.0 / float(np.median(np.diff(t)))


def cmd_datei(args) -> None:
    """Unterbefehl ``datei``: je Datei Kennwerte, Kanalvergleich und Einschaltverhalten ausgeben."""
    out = Out(args.md)
    for path in args.csv:
        t, chans = load_csv(path)
        fs = _fs(t)
        steady = t >= args.skip if (t < 0).any() else np.ones_like(t, bool)
        stats = {c: channel_stats(x[steady], fs) for c, x in chans.items()}
        rows = []
        for c, s in stats.items():
            h = s["h_rel"]
            rows.append([c, f"{s['dc_a']*1e3:.1f}", f"{s['rms_a']:.4f}", f"{s['i1_a']:.4f}",
                         f"{s['f0_hz']:.3f}", f"{s['peak_a']:.3f}", f"{s['crest']:.3f}",
                         f"{s['thd']*100:.2f}",
                         " / ".join(f"{h[k]*100:.1f}" for k in (2, 4, 6) if k < len(h)),
                         f"{s['rms20_min']:.4f}…{s['rms20_max']:.4f}", f"{s['rms20_std']*1e3:.2f}"])
        note = f" (ab t = {args.skip} s)" if (t < 0).any() else ""
        out.table(f"{path.name}: {len(t)} Werte, fs {fs:.1f} Hz{note}",
                  ["Kanal", "DC [mA]", "I_eff [A]", "I1 [A]", "f0 [Hz]", "Spitze [A]", "Scheitel",
                   "THD [%]", "H3/H5/H7 [%]", "I_eff 20 ms [A]", "Std 20 ms [mA]"], rows)
        names = list(chans)
        if len(names) > 1:
            ref = names[0]
            f0 = stats[ref]["f0_hz"]
            rows = []
            for c in names[1:]:
                r = compare(chans[ref][steady], chans[c][steady], fs, f0)
                rows.append([f"{c}/{ref}", f"{r['ratio']:.5f}", f"{r['phase_deg']:+.3f}",
                             f"{r['corr']:.6f}", f"{r['diff_rms_a']*1e3:.1f}",
                             "gleich" if r["same_sign"] else "entgegen"])
            out.table(f"{path.name}: Kanalvergleich", ["Paar", "Verhältnis I1", "Phase [°]", "Korrelation",
                                                         "I_eff Differenz [mA]", "Richtung"], rows)
        if (t < 0).any():
            rows = []
            for c, x in chans.items():
                o = onset(t, x, fs)
                if o:
                    rows.append([c, f"{o['rms_pre_a']*1e3:.2f}", f"{o['rms_end_a']:.4f}",
                                 f"{o['peak100_a']:.3f}", f"{o['peak100_rel']:.2f}",
                                 f"{o['rms20_max_a']:.4f}",
                                 f"{o['settle_1pct_ms']:.0f}" if o["settle_1pct_ms"] is not None else "–"])
            out.table(f"{path.name}: Einschalten", ["Kanal", "I_eff vorher [mA]", "I_eff Ende [A]",
                                                     "Spitze 100 ms [A]", "Spitze/(√2·I_Ende)",
                                                     "max I_eff 20 ms [A]", "innerhalb 1 % ab [ms]"], rows)
    out.close()


def cmd_lin(args) -> None:
    """Unterbefehl ``lin``: Verhältnis je Windungszahl und Abweichung vom Mittel ausgeben."""
    out = Out(args.md)
    pts = []  # (Datei, N, I1 Kanal, I1 Bezug, Verhältnis)
    for item in args.punkte:
        name, _, n = item.rpartition(":")  # von rechts: Windows-Pfade enthalten selbst einen Doppelpunkt
        path, n = Path(name), float(n)
        t, chans = load_csv(path)
        fs = _fs(t)
        sel = t >= args.skip if (t < 0).any() else np.ones_like(t, bool)
        x = chans[args.ch][sel]
        f0, i1, _ = fundamental(x, fs)
        if args.ref:
            _, iref, _ = fundamental(chans[args.ref][sel], fs)
            k = i1 / (n * iref)
        else:
            iref, k = float("nan"), i1 / n
        pts.append((path.name, n, i1, iref, k))
    kmean = float(np.mean([p[4] for p in pts]))
    rows = [[p[0], f"{p[1]:g}", f"{p[2]:.4f}", f"{p[3]:.4f}" if args.ref else "–",
             f"{p[4]:.5f}", f"{(p[4]/kmean - 1)*100:+.2f}"] for p in pts]
    kname = f"I1({args.ch})/(N·I1({args.ref}))" if args.ref else f"I1({args.ch})/N [A]"
    out.table(f"Linearität {args.ch}" + (f" gegen {args.ref}" if args.ref else ""),
              ["Datei", "N", f"I1 {args.ch} [A]", f"I1 {args.ref or 'Bezug'} [A]", kname,
               "Abweichung vom Mittel [%]"], rows)
    out.close()


def main(argv=None) -> int:
    """Kommandozeile auswerten und den Unterbefehl ausführen.

    Args:
        argv: Argumente ohne Programmname, None = sys.argv.

    Returns:
        0; Lesefehler brechen mit einer Ausnahme ab.
    """
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--md", type=Path, help="Tabellen zusätzlich als Markdown schreiben")
    p.add_argument("--skip", type=float, default=0.5,
                   help="bei ausgelösten Mitschnitten erst ab dieser Zeit [s] auswerten (Standard 0,5)")
    sub = p.add_subparsers(dest="cmd", required=True)
    d = sub.add_parser("datei", help="Kennwerte je Datei")
    d.add_argument("csv", type=Path, nargs="+")
    d.set_defaults(fn=cmd_datei)
    li = sub.add_parser("lin", help="Linearität über Windungszahl")
    li.add_argument("punkte", nargs="+", help="<datei.csv>:<N>")
    li.add_argument("--ch", default="CH0", help="Kanal mit N Durchgängen (Standard CH0)")
    li.add_argument("--ref", default=None, help="Bezugskanal mit 1 Durchgang, z. B. CH1")
    li.set_defaults(fn=cmd_lin)
    args = p.parse_args(argv)
    args.fn(args)
    return 0


if __name__ == "__main__":
    sys.exit(main())
