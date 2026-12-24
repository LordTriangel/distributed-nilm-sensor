"""Gegenrichtung aufzeichnen: jede Sekunde die Nachbartabelle eines Knotens (Router am PC) lesen.

Aufruf: python uplink_log.py COM9 <ausgabe.csv> [sekunden]
Schreibt je Nachbar: PC-Zeit (ns), Rolle, RLOC16, Alter, mittlerer und letzter RSSI, EUI.
RSSI ist hier der Pegel, mit dem der Router den Nachbarn hört (dBm); Standarddauer 900 s.
"""
import re
import sys
import time

import serial

port, out = sys.argv[1], sys.argv[2]
dur = float(sys.argv[3]) if len(sys.argv) > 3 else 900
# Farbcodes der Shell; ROW ist eine Zeile der Ausgabe von "ot neighbor table"
ANSI = re.compile(rb"\x1b\[[0-9;]*[A-Za-z]")
ROW = re.compile(r"\|\s*([CR])\s*\|\s*0x([0-9a-f]{4})\s*\|\s*(\d+)\s*\|\s*(-?\d+)\s*\|\s*(-?\d+)\s*\|"
                 r".*\|\s*([0-9a-f]{16})\s*\|")
with serial.Serial(port, 115200, timeout=0.05) as s, open(out, "a", buffering=1) as f:
    if f.tell() == 0:
        f.write("t_pc_ns,role,rloc16,age_s,rssi_avg,rssi_last,ext\n")
    t_end = time.time() + dur
    while time.time() < t_end:
        t0 = time.time()
        s.reset_input_buffer()
        s.write(b"ot neighbor table\r\n")
        buf = b""
        while time.time() - t0 < 0.6:  # Antwort einsammeln, der Rest der Sekunde ist Pause
            buf += s.read(4096)
        now = time.time_ns()
        for m in ROW.finditer(ANSI.sub(b"", buf).decode(errors="replace")):
            f.write(f"{now},{m.group(1)},{m.group(2)},{m.group(3)},{m.group(4)},{m.group(5)},{m.group(6)}\n")
        time.sleep(max(0, 1.0 - (time.time() - t0)))
