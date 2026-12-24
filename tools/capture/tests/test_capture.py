"""Tests für tools/capture/capture.py ohne Hardware: Ausgabe der Firmware
nachbilden (Format aus firmware/bringup/src/bu_cap.c, cmd_out) und zurücklesen.

SPDX-License-Identifier: MIT
"""

import math
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import capture  # noqa: E402

LSB_NV = 143.0511474609375                 # Spannung je LSB bei Gain 1
PERIOD_NS = 250000                         # 4 kSPS
A_PER_LSB = LSB_NV * 1e-9 * 2000 / 32.0    # Übersetzung 2000, Bürde 32 Ω


def firmware_output(samples, mask, trig=-1, pre=0, echo=True):
    """samples[frame][kanal_index] als LSB, gibt Zeilen wie die Shell zurück.

    Args:
        samples: Rohwerte je Rahmen, Kanäle in der Reihenfolge der Maske.
        mask: Kanalmaske, Bit k = Kanal k.
        trig: Rahmen der Auslösung, -1 = keine.
        pre: Rahmen im Vorlauf.
        echo: True = Echo des Kommandos mit Prompt und Farbcodes voranstellen.
    """
    chans = [k for k in range(8) if mask & (1 << k)]
    data = bytearray()
    for frame in samples:
        for v in frame:
            data += (v & 0xFFFFFF).to_bytes(3, "big")
    lines = []
    if echo:
        lines.append("\x1b[1;32muart:~$ \x1b[mbu cap out")
    lines.append(
        f"CAP HDR v=1 frames={len(samples)} mask=0x{mask:02x} nch={len(chans)} period_ns={PERIOD_NS} "
        f"lsb_nv={LSB_NV:.6f} ratio=2000 burden_mohm=32000 pre={pre} trig={trig} trig_ma=0 crc=0 clip=0 missed=0")
    for off in range(0, len(data), 48):
        chunk = data[off:off + 48]
        lines.append(f"CAP D {off:06x} {chunk.hex()} {sum(chunk) & 0xFFFF:04x}")
    lines.append(f"CAP END lines={math.ceil(len(data) / 48)} bytes={len(data)}")
    lines.append("uart:~$ ")
    return lines


def sine(i_rms, n, phase=0.0):
    """n Rohwerte in LSB eines 50-Hz-Stroms mit Effektivwert i_rms in A."""
    amp = i_rms * math.sqrt(2) / A_PER_LSB
    return [round(amp * math.sin(2 * math.pi * 50 * k * PERIOD_NS * 1e-9 + phase)) for k in range(n)]


def test_roundtrip_values_and_sign():
    """Grenzen des int24-Bereichs und Vorzeichen, Kanäle mit Lücke in der Maske."""
    samples = [[0, -1], [8388607, -8388608], [12345, -12345]]
    cap = capture.parse_lines(firmware_output(samples, mask=0b1001))
    assert cap.channels == [0, 3]
    assert cap.raw == [[0, 8388607, 12345], [-1, -8388608, -12345]]


def test_rms_of_sine_matches():
    """Umrechnung LSB → A und Effektivwert an einem Sinus von 5 A."""
    n = 8000  # 2 s
    s = sine(5.0, n)
    cap = capture.parse_lines(firmware_output([[v] for v in s], mask=0x01))
    res = capture.analyse(cap)["CH0"]
    assert res["rms_total_a"] == pytest.approx(5.0, rel=1e-4)
    assert res["rms_end_a"] == pytest.approx(5.0, rel=1e-4)
    assert res["peak_a"] == pytest.approx(5.0 * math.sqrt(2), rel=1e-3)


def test_inrush_ratio_and_calibration():
    """Einschaltspitze bezogen auf den Endwert; der Korrekturfaktor wirkt auf den Strom, nicht darauf."""
    n, pre = 4000, 800
    s = [0] * pre + sine(1.0, n - pre)
    # Einschaltspitze: erste Halbwelle zehnfach
    for k in range(pre, pre + 40):
        s[k] *= 10
    cap = capture.parse_lines(firmware_output([[v] for v in s], mask=0x01, trig=pre, pre=pre))
    res = capture.analyse(cap, cal={0: 1.02})["CH0"]
    assert res["rms_end_a"] == pytest.approx(1.02, rel=1e-3)
    assert res["peak_to_end_rms"] == pytest.approx(10 * math.sqrt(2), rel=0.02)


def test_checksum_error_detected():
    """Eine falsche Prüfsumme bricht ab, statt falsche Messwerte zu liefern."""
    lines = firmware_output([[1, 2]] * 40, mask=0x03)
    bad = list(lines)
    i = next(i for i, line in enumerate(bad) if line.startswith("CAP D 000000"))
    parts = bad[i].split()
    parts[4] = f"{(int(parts[4], 16) + 1) & 0xFFFF:04x}"
    bad[i] = " ".join(parts)
    with pytest.raises(capture.CaptureError, match="Prüfsumme"):
        capture.parse_lines(bad)


def test_missing_line_and_end_detected():
    """Verlorene Datenzeile und abgebrochene Ausgabe werden unterschieden und gemeldet."""
    lines = firmware_output([[1, 2, 3]] * 100, mask=0x07)
    with pytest.raises(capture.CaptureError, match="Lücke"):
        capture.parse_lines([line for line in lines if not line.startswith("CAP D 000030")])
    with pytest.raises(capture.CaptureError, match="CAP END"):
        capture.parse_lines([line for line in lines if not line.startswith("CAP END")])


def test_save_writes_csv_and_json(tmp_path):
    """Dateien entstehen, und die Spalte trägt die Kanalnummer statt des Index."""
    s = sine(2.0, 400)
    cap = capture.parse_lines(firmware_output([[v] for v in s], mask=0x04))
    summary = capture.save(cap, tmp_path / "x")
    assert (tmp_path / "x.csv").read_text().splitlines()[0] == "t_s;CH2_A"
    assert "CH2" in summary["kanaele"]
    assert (tmp_path / "x.json").exists()


class FakeSerial:
    """Serielle Schnittstelle, die vorgegebene Zeilen liefert."""

    def __init__(self, lines):
        """Zeilen (Text) merken."""
        self.lines = [x.encode() for x in lines]

    def readline(self):
        """Nächste Zeile als Bytes, danach leer wie bei einer Zeitüberschreitung."""
        return self.lines.pop(0) if self.lines else b""


def test_firmware_error_aborts_immediately():
    """Fehlermeldung der Firmware bricht sofort ab, statt auf die Zeitüberschreitung zu warten."""
    ser = FakeSerial(["uart:~$ bu cap run 3000 0x1 300 200 2\r\n",
                      "\x1b[1;31mkeine Auslösung in 2 s\x1b[m\r\n"])
    with pytest.raises(capture.CaptureError, match="Firmware meldet: keine Auslösung"):
        capture._read_until(ser, "CAP DONE", 5)


def test_marker_found():
    """„warte auf |I|“ enthält „mA“ und Zeitangaben, darf aber nicht als Fehlermeldung gelten."""
    ser = FakeSerial(["warte auf |I| > 300 mA (33557 LSB) auf Maske 0x01, höchstens 60 s\r\n", "CAP DONE frames=1 trig=0\r\n"])
    assert "CAP DONE" in capture._read_until(ser, "CAP DONE", 5)


def test_serial_commands_prefix():
    """capture.py run spricht Bring-Up ('bu cap'), Sensor-Labor-Build ('cap') und acqtest ('acq')."""
    args = capture.argparse.Namespace(prefix="bu cap", ms=2000, mask=0xFF, trig_ma=0, pre_ms=200, timeout=60)
    assert capture.serial_commands(args) == ("bu cap run 2000 0xff 0 200 60", "bu cap out")
    args.prefix = " acq "
    args.mask = 0x07
    assert capture.serial_commands(args) == ("acq run 2000 0x7 0 200 60", "acq out")


def test_header_with_extra_keys_from_capout():
    """firmware/lib/capout hängt fdata_mhz an; zusätzliche Schlüssel stören nicht."""
    lines = firmware_output([[1, -1]] * 4, 0x03)
    lines[1] = lines[1] + " fdata_mhz=3906250"
    cap = capture.parse_lines(lines)
    assert cap.header["fdata_mhz"] == 3906250
    assert cap.raw[1] == [-1] * 4


def test_acqtest_errors_abort():
    """Auch die Fehlermeldungen von acqtest brechen sofort ab."""
    ser = FakeSerial(["uart:~$ acq run 1000 0x7 0 200 60\r\n", "Einstellung ungültig\r\n"])
    with pytest.raises(capture.CaptureError, match="Einstellung ungültig"):
        capture._read_until(ser, "CAP DONE", 5)


def test_firmware_ausgabe_mit_pause_in_der_zeile():
    """Bruchstücke aus readline() (Pause mitten in der Zeile, auch in einem Umlaut) ergeben ganze Zeilen."""
    want = firmware_output([[v] for v in range(40)], mask=0x01)[1:-1]
    stream = "\r\n".join(["höchstens 60 s", *want, ""]).encode()
    ser = FakeSerial([])
    ser.lines = [b"h\xc3", b"", b"\xb6", stream[3:10], b"", *stream[10:].splitlines(True)]
    keep = []
    assert capture._read_until(ser, "CAP END", 5, keep=keep).startswith("CAP END")
    assert [x.strip() for x in keep] == ["höchstens 60 s", *want]
    assert capture.parse_lines(keep).raw == [list(range(40))]


def test_marker_und_fehler_erst_bei_ganzer_zeile():
    """Die Fehlermeldung kommt vollständig an, und die Zeitüberschreitung nennt auch eine halbe Zeile."""
    ser = FakeSerial(["keine Auslö", "", "sung in 2 s\r\n"])
    with pytest.raises(capture.CaptureError, match="keine Auslösung in 2 s"):
        capture._read_until(ser, "CAP DONE", 5)
    with pytest.raises(capture.CaptureError, match="CAP D 00"):
        capture._read_until(FakeSerial(["CAP D 00"]), "CAP END", 0.05)


def test_namen_mit_punkt_und_vorhandene_dateien(tmp_path, capsys):
    """„lampe_0.5A“ bleibt ganz, und ein zweiter Mitschnitt überschreibt den ersten nicht."""
    log = tmp_path / "putty.log"
    for name, value in (("lampe_0.5A", 1), ("lampe_0.7A", 2), ("lampe_0.5A", 3), ("lampe_0.5A.csv", 4)):
        log.write_text("\n".join(firmware_output([[value]] * 80, mask=0x01)), encoding="utf-8")
        assert capture.main(["parse", str(log), "--out", str(tmp_path / name)]) == 0
    assert "lampe_0.5A_3.csv" in capsys.readouterr().out
    lsb = [float((tmp_path / f"{n}.csv").read_text().splitlines()[1].split(";")[1]) / A_PER_LSB
           for n in ("lampe_0.5A", "lampe_0.7A", "lampe_0.5A_2", "lampe_0.5A_3")]
    assert lsb == pytest.approx([1, 2, 3, 4], abs=0.01)
    assert (tmp_path / "lampe_0.5A_2.json").exists()
