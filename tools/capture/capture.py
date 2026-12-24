#!/usr/bin/env python3
"""Mitschnitt der Firmware holen und auswerten (``bu cap``, ``cap``, ``acq``).

Das Format von ``bu cap out`` (firmware/bringup) sprechen auch die
Sensor-Firmware im Labor-Build (``cap run/out``) und firmware/acqtest
(``acq run/out``); mit ``--prefix`` wählt ``run`` die Kommandos.

Beispiele (Windows, Konsole des XIAO auf COM11)::

    # 2 s alle Kanäle, sofort
    python capture.py run --port COM11 --ms 2000 --out wasserkocher

    # Einschaltvorgang auf CH0: warten, bis |I| > 0,3 A, 200 ms Vorlauf, 3 s gesamt
    python capture.py run --port COM11 --ms 3000 --mask 0x01 --trig-ma 300 --out led_lampe

    # Sensor-Firmware (Labor-Build) bzw. T-ACQ-0 statt Bring-Up
    python capture.py run --port COM11 --prefix cap --ms 2000 --out sensor_lab
    python capture.py run --port COM11 --prefix acq --ms 4000 --mask 0x07 --out acqtest

    # Terminal-Mitschnitt (PuTTY o. Ä.) von 'bu cap out' nachträglich auswerten
    python capture.py parse putty.log --out led_lampe

Ergebnis: ``<out>.csv`` (Zeit in s, Strom je Kanal in A), ``<out>.json``
(Kopfzeile und Kennwerte je Kanal) und, wenn matplotlib installiert ist,
``<out>.png``. Gibt es eine davon schon, wird ``_2``, ``_3`` … angehängt.

Die Umrechnung in A nutzt die Nennwerte aus der Kopfzeile (Übersetzung,
Bürde, LSB). Mit ``--cal 0=1.012,3=0.995`` werden Korrekturfaktoren je Kanal
aus der Vergleichsmessung angewendet.

SPDX-License-Identifier: MIT
"""

from __future__ import annotations

import argparse
import csv
import json
import math
import re
import sys
import time
from dataclasses import dataclass, field
from pathlib import Path

# Farbcodes und Cursorbefehle der Zephyr-Shell
ANSI = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]")
MAINS_PERIOD_S = 0.02  # 50 Hz
EXTS = (".csv", ".json", ".png")  # Dateien eines Mitschnitts


class CaptureError(Exception):
    """Mitschnitt unbrauchbar oder Fehlermeldung der Firmware; der Text ist für den Benutzer gedacht."""

    pass


@dataclass
class Capture:
    """Ein Mitschnitt: Kopfzeile und Rohwerte der ausgewählten Kanäle."""

    header: dict         # Schlüssel der Zeile CAP HDR
    channels: list[int]  # Kanalnummern, aufsteigend
    raw: list[list[int]] = field(default_factory=list)  # raw[kanal_index][rahmen]

    @property
    def period_s(self) -> float:
        """Gemessener Abstand der Rahmen in s."""
        return self.header["period_ns"] * 1e-9

    @property
    def amp_per_lsb(self) -> float:
        """Primärstrom in A je LSB aus den Nennwerten: LSB-Spannung × Übersetzung / Bürde."""
        h = self.header
        return h["lsb_nv"] * 1e-9 * h["ratio"] / (h["burden_mohm"] / 1000.0)

    def amps(self, cal: dict[int, float] | None = None) -> list[list[float]]:
        """Ströme in A berechnen.

        Args:
            cal: Korrekturfaktor je Kanalnummer, fehlende gelten als 1.

        Returns:
            ``[kanal_index][rahmen]``, Reihenfolge wie ``channels``.
        """
        cal = cal or {}
        out = []
        for idx, ch in enumerate(self.channels):
            f = self.amp_per_lsb * cal.get(ch, 1.0)
            out.append([v * f for v in self.raw[idx]])
        return out


def _parse_header(line: str) -> dict:
    """``CAP HDR`` zerlegen: ``schlüssel=wert``, Werte dezimal, hexadezimal (0x) oder Gleitkomma.

    Raises:
        CaptureError: Ein für die Umrechnung nötiger Schlüssel fehlt.
    """
    hdr = {}
    for tok in line.split()[2:]:
        k, _, v = tok.partition("=")
        if v.startswith("0x"):
            hdr[k] = int(v, 16)
        else:
            try:
                hdr[k] = int(v)
            except ValueError:
                hdr[k] = float(v)
    for need in ("frames", "mask", "nch", "period_ns", "lsb_nv", "ratio", "burden_mohm"):
        if need not in hdr:
            raise CaptureError(f"Kopfzeile ohne '{need}'")
    return hdr


def _s24(b: bytes) -> int:
    """Drei Byte (höchstwertiges zuerst, Zweierkomplement) in eine Zahl mit Vorzeichen wandeln."""
    v = (b[0] << 16) | (b[1] << 8) | b[2]
    return v - (1 << 24) if v & 0x800000 else v


def parse_lines(lines) -> Capture:
    """Liest die Ausgabe von 'bu cap out' (Echo, Prompt und Farbcodes erlaubt).

    Args:
        lines: Zeilen des Terminals. Enthalten sie mehrere Ausgaben, zählt die erste vollständige.

    Returns:
        Mitschnitt mit Rohwerten in LSB.

    Raises:
        CaptureError: Lücke, falsche Prüfsumme, fehlender Anfang oder Schluss, Länge passt nicht.
    """
    header = None
    data = bytearray()
    end_seen = False
    for raw in lines:
        line = ANSI.sub("", raw).strip()
        pos = line.find("CAP ")  # der Prompt kann vor der Ausgabe in derselben Zeile stehen
        if pos < 0:
            continue
        line = line[pos:]
        if line.startswith("CAP HDR"):
            header = _parse_header(line)
            data = bytearray()
        elif line.startswith("CAP D") and header is not None:
            # CAP D <Offset hex> <Daten hex> <Summe der Bytes mod 65536, hex>
            parts = line.split()
            if len(parts) != 5:
                raise CaptureError(f"Zeile unvollständig: {line[:40]}…")
            off, payload, chk = int(parts[2], 16), bytes.fromhex(parts[3]), int(parts[4], 16)
            if off != len(data):
                raise CaptureError(f"Lücke: Offset {off:#x}, erwartet {len(data):#x}")
            if sum(payload) & 0xFFFF != chk:
                raise CaptureError(f"Prüfsumme falsch bei Offset {off:#x}")
            data += payload
        elif line.startswith("CAP END") and header is not None:
            end_seen = True
            break
    if header is None:
        raise CaptureError("keine Kopfzeile 'CAP HDR' gefunden")
    if not end_seen:
        raise CaptureError("'CAP END' fehlt, Ausgabe abgebrochen?")

    channels = [k for k in range(8) if header["mask"] & (1 << k)]
    if len(channels) != header["nch"]:
        raise CaptureError("Maske und Kanalzahl passen nicht")
    fbytes = 3 * len(channels)
    if len(data) != header["frames"] * fbytes:
        raise CaptureError(f"{len(data)} Byte, erwartet {header['frames'] * fbytes}")

    cap = Capture(header=header, channels=channels, raw=[[] for _ in channels])
    for f in range(header["frames"]):
        base = f * fbytes
        for i in range(len(channels)):
            cap.raw[i].append(_s24(data[base + 3 * i: base + 3 * i + 3]))
    return cap


def _rms(x: list[float]) -> float:
    """Effektivwert ohne Gleichanteil, in der Einheit von x; 0 bei leerer Liste."""
    if not x:
        return 0.0
    m = sum(x) / len(x)
    return math.sqrt(sum((v - m) ** 2 for v in x) / len(x))


def analyse(cap: Capture, cal: dict[int, float] | None = None) -> dict:
    """Kennwerte je Kanal: Effektivwert gesamt und im eingeschwungenen Teil,
    größter Betrag nach Abzug des Mittelwerts, Verhältnis Spitze/Endwert.

    Args:
        cap: Mitschnitt.
        cal: Korrekturfaktor je Kanalnummer.

    Returns:
        {``CHn``: Kennwerte in A}; Kanäle ohne eine volle Netzperiode fehlen.
    """
    per = max(1, round(MAINS_PERIOD_S / cap.period_s))
    res = {}
    for ch, x in zip(cap.channels, cap.amps(cal)):
        n_full = (len(x) // per) * per
        x = x[:n_full]
        if not x:
            continue
        # Nulllinie aus dem Vorlauf, mindestens einer Netzperiode
        mean_pre = sum(x[: max(per, cap.header.get("pre", 0))]) / max(per, cap.header.get("pre", 0))
        win = [_rms(x[i: i + per]) for i in range(0, n_full, per)]
        tail = x[-min(len(x), 25 * per):]  # letzte 0,5 s
        steady = _rms(tail)
        peak = max(abs(v - mean_pre) for v in x)
        res[f"CH{ch}"] = {
            "rms_total_a": _rms(x),
            "rms_end_a": steady,
            "peak_a": peak,
            "peak_to_end_rms": peak / steady if steady > 0 else None,
            "rms_max_20ms_a": max(win),
            "rms_20ms_a": win,
        }
    return res


def with_ext(base: Path, ext: str) -> Path:
    """Endung anhängen statt ersetzen: ``with_suffix()`` hielte in ``lampe_0.5A`` das ``.5A`` für die Endung."""
    return base.with_name(base.name + ext)


def free_base(out: Path) -> Path:
    """Dateinamen ohne Endung wählen, unter dem noch kein Mitschnitt liegt.

    Eine Nummer statt eines Fehlers, weil der Name erst nach der Messung gebraucht wird: ein Abbruch
    würde einen Einschaltvorgang verwerfen, der schon aufgenommen ist.

    Args:
        out: Wunschname; eine angegebene Endung .csv, .json oder .png entfällt.

    Returns:
        ``out`` oder ``out_2``, ``out_3`` …
    """
    if out.suffix in EXTS:
        out = out.with_suffix("")
    base, n = out, 1
    while any(with_ext(base, e).exists() for e in EXTS):
        n += 1
        base = with_ext(out, f"_{n}")
    return base


def save(cap: Capture, out: Path, cal: dict[int, float] | None = None) -> dict:
    """Mitschnitt als CSV, JSON und (mit matplotlib) PNG schreiben.

    Args:
        cap: Mitschnitt.
        out: Zielname ohne Endung, .csv, .json und .png werden angehängt. Vorhandene Dateien werden
            überschrieben; einen freien Namen liefert ``free_base()``.
        cal: Korrekturfaktor je Kanalnummer.

    Returns:
        Inhalt der JSON-Datei: Kopfzeile, Korrekturfaktoren, Kennwerte je Kanal.
    """
    amps = cap.amps(cal)
    t0 = cap.header.get("trig", -1)  # Rahmen der Auslösung, -1 = nicht ausgelöst
    t0 = t0 if t0 >= 0 else 0
    # 8 Nachkommastellen: 1 LSB sind bei Gain 1 ≈ 9 µA, bei Gain 128 nur 70 nA. detector_ref.py rechnet
    # aus der Datei die Rohwerte zurück und braucht sie auf 1 LSB genau (Vollausschlag).
    with with_ext(out, ".csv").open("w", newline="") as fh:
        w = csv.writer(fh, delimiter=";")
        w.writerow(["t_s"] + [f"CH{c}_A" for c in cap.channels])
        for i in range(cap.header["frames"]):
            w.writerow([f"{(i - t0) * cap.period_s:.6f}"] + [f"{a[i]:.8f}" for a in amps])
    summary = {"header": cap.header, "cal": cal or {}, "kanaele": analyse(cap, cal)}
    with_ext(out, ".json").write_text(json.dumps(summary, indent=2, ensure_ascii=False))
    try:
        import matplotlib

        matplotlib.use("Agg")
        import matplotlib.pyplot as plt

        t = [(i - t0) * cap.period_s * 1e3 for i in range(cap.header["frames"])]
        fig, ax = plt.subplots(figsize=(10, 4))
        for c, a in zip(cap.channels, amps):
            ax.plot(t, a, lw=0.6, label=f"CH{c}")
        ax.set_xlabel("Zeit ab Auslösung [ms]" if cap.header.get("trig", -1) >= 0 else "Zeit [ms]")
        ax.set_ylabel("Strom primär [A]")
        ax.grid(alpha=0.3)
        ax.legend(loc="upper right")
        fig.tight_layout()
        fig.savefig(with_ext(out, ".png"), dpi=150)
    except ImportError:
        pass
    return summary


def print_summary(summary: dict) -> None:
    """Kopfdaten und Kennwerte aus ``save()`` als Tabelle ausgeben."""
    h = summary["header"]
    print(f"{h['frames']} Rahmen, Periode {h['period_ns']} ns, Auslösung bei Rahmen {h.get('trig')}, "
          f"CRC-Fehler {h.get('crc')}, übersteuert {h.get('clip')}, verpasst {h.get('missed')}")
    print("Kanal  I_eff_gesamt[A]  I_eff_Ende[A]  Spitze[A]  Spitze/I_eff_Ende")
    for ch, r in summary["kanaele"].items():
        ratio = r["peak_to_end_rms"]
        print(f"{ch:5}  {r['rms_total_a']:15.4f}  {r['rms_end_a']:13.4f}  {r['peak_a']:9.3f}  "
              f"{ratio:17.2f}" if ratio else f"{ch:5}  {r['rms_total_a']:15.4f}  {r['rms_end_a']:13.4f}  "
              f"{r['peak_a']:9.3f}  –")


def parse_cal(text: str | None) -> dict[int, float]:
    """``0=1.012,3=0.995`` in {Kanalnummer: Faktor} zerlegen; leer oder None ergibt {}."""
    if not text:
        return {}
    cal = {}
    for item in text.split(","):
        k, _, v = item.partition("=")
        cal[int(k)] = float(v)
    return cal


# Fehlermeldungen von bu cap (firmware/bringup/src/bu_cap.c), cap (firmware/sensor/src/diag/cap.c)
# und acq (firmware/acqtest/src/acq_shell.c), bei denen nichts mehr kommt
FW_ERRORS = ("keine Auslösung", " ms bei ", "kein DRDY", "Lesefehler", "Kanalmaske leer",
             "kein Mitschnitt", "Einstellung ungültig", "command not found",
             "wrong parameter count")


def _check_fw_error(line: str) -> None:
    """Zeile auf bekannte Fehlermeldungen prüfen, damit niemand auf die Zeitüberschreitung wartet.

    Raises:
        CaptureError: Die Zeile enthält einen Text aus FW_ERRORS.
    """
    clean = ANSI.sub("", line).strip()
    for pat in FW_ERRORS:
        if pat in clean:
            raise CaptureError(f"Firmware meldet: {clean}")


def _read_until(ser, marker: str, timeout_s: float, keep: list[str] | None = None) -> str:
    """Zeilen lesen, bis eine den gesuchten Text enthält.

    ``readline()`` liefert nach seiner Zeitüberschreitung auch halbe Zeilen, etwa wenn die Firmware mitten
    in der Ausgabe eine Pause macht. Ausgewertet wird deshalb erst ab dem Zeilenende.

    Args:
        ser: Serielle Schnittstelle mit ``readline()``.
        marker: Gesuchter Text.
        timeout_s: Höchste Wartezeit in s.
        keep: Sammelt alle gelesenen Zeilen, falls angegeben.

    Returns:
        Zeile mit dem Text, Farbcodes noch enthalten.

    Raises:
        CaptureError: Zeit abgelaufen oder Fehlermeldung der Firmware.
    """
    end = time.monotonic() + timeout_s
    buf, line = b"", ""
    while time.monotonic() < end:
        buf += ser.readline()
        if not buf.endswith(b"\n"):
            continue
        # erst die ganze Zeile dekodieren: die Pause kann auch in einem Umlaut (2 Byte) liegen
        line, buf = buf.decode("utf-8", "replace"), b""
        if keep is not None:
            keep.append(line)
        if marker in ANSI.sub("", line):
            return line
        _check_fw_error(line)
    last = buf.decode("utf-8", "replace") or line
    raise CaptureError(f"Zeitüberschreitung, '{marker}' nicht gesehen (letzte Zeile: {last.strip()!r})")


def serial_commands(args) -> tuple[str, str]:
    """Kommandos für Mitschnitt und Ausgabe, z. B. 'bu cap run …' und 'bu cap out'."""
    prefix = " ".join(args.prefix.split())
    run = f"{prefix} run {args.ms} {args.mask:#x} {args.trig_ma} {args.pre_ms} {args.timeout}"
    return run, f"{prefix} out"


def run_serial(args) -> Capture:
    """Mitschnitt auslösen, abwarten und über die Konsole abholen.

    Args:
        args: Optionen des Unterbefehls ``run`` (port, baud, ms, mask, trig_ma, pre_ms, timeout, prefix).

    Returns:
        Geprüfter Mitschnitt.

    Raises:
        CaptureError: pyserial fehlt, die Firmware meldet einen Fehler, oder die Zeit läuft ab.
    """
    try:
        import serial  # pyserial
    except ImportError as exc:
        raise CaptureError("pyserial fehlt: pip install pyserial") from exc
    with serial.Serial(args.port, args.baud, timeout=0.5) as ser:
        # Leerzeile vorweg: Nach dem Öffnen des Ports ging am 23.12. das erste
        # Zeichen verloren ("u: command not found"), und eine halbe Eingabe
        # aus einem vorherigen Terminal würde sonst vor dem Befehl stehen.
        ser.write(b"\r\n")
        time.sleep(0.3)
        ser.reset_input_buffer()
        run_cmd, out_cmd = serial_commands(args)
        ser.write(f"{run_cmd}\r\n".encode())
        print(f"> {run_cmd}")
        if args.trig_ma:
            print("Last jetzt AUS lassen (Grundlinie 100 ms) …")
            ready = _read_until(ser, "warte auf", 10)
            print(ANSI.sub("", ready).strip())
            print(">>> Jetzt die Last EINSCHALTEN <<<")
        done = _read_until(ser, "CAP DONE", args.timeout + args.ms / 1000 + 10)
        print(ANSI.sub("", done).strip())
        ser.write(f"{out_cmd}\r\n".encode())
        lines: list[str] = []
        # 11,5 kB/s bei 115200 Baud, Hex verdoppelt: großzügig rechnen
        # (4 Rahmen je ms × 8 Kanäle × 3 Byte × 3 für Hex und Zeilenkopf, dazu 30 s Reserve)
        _read_until(ser, "CAP END", 30 + 3 * 8 * 3 * args.ms * 4 / 11500, keep=lines)
    return parse_lines(lines)


def main(argv=None) -> int:
    """Kommandozeile auswerten: Mitschnitt holen oder lesen, speichern, zusammenfassen.

    Args:
        argv: Argumente ohne Programmname, None = sys.argv.

    Returns:
        0, bei CaptureError 1.
    """
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("run", help="Mitschnitt über die serielle Konsole holen")
    r.add_argument("--port", required=True)
    r.add_argument("--baud", type=int, default=115200)
    r.add_argument("--ms", type=int, default=2000)
    r.add_argument("--mask", type=lambda s: int(s, 0), default=0xFF)
    r.add_argument("--trig-ma", type=int, default=0)
    r.add_argument("--pre-ms", type=int, default=200)
    r.add_argument("--timeout", type=int, default=60)
    r.add_argument("--prefix", default="bu cap",
                   help="Kommando der Firmware: 'bu cap' (Bring-Up), 'cap' (Sensor, Labor-Build), "
                        "'acq' (acqtest)")
    p = sub.add_parser("parse", help="gespeicherte Ausgabe von 'bu cap out' auswerten")
    p.add_argument("logfile", type=Path)
    for s in (r, p):
        s.add_argument("--out", type=Path, default=Path("mitschnitt"))
        s.add_argument("--cal", help="Korrekturfaktoren je Kanal, z. B. 0=1.012,3=0.995")
    args = ap.parse_args(argv)
    try:
        if args.cmd == "run":
            cap = run_serial(args)
        else:
            cap = parse_lines(args.logfile.read_text(encoding="utf-8", errors="replace").splitlines())
        out = free_base(args.out)
        summary = save(cap, out, parse_cal(args.cal))
    except CaptureError as exc:
        print(f"Fehler: {exc}", file=sys.stderr)
        return 1
    print_summary(summary)
    print(f"gespeichert: {with_ext(out, '.csv')}, .json" + (", .png" if with_ext(out, ".png").exists() else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
