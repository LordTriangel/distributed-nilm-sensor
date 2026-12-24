"""Zeilen an die Zephyr-Shell eines Testknotens schicken und die Antwort ausgeben.

Aufruf: python sercmd.py COM9 "ot state" "mt stat" [--wait 0.8]
"""
import re
import sys
import time

import serial

# Farbcodes und Cursorbefehle der Zephyr-Shell
ANSI = re.compile(rb"\x1b\[[0-9;]*[A-Za-z]")


def run(port, cmds, wait=0.8):
    """Kommandos nacheinander absetzen und je Kommando die Ausgabe einsammeln.

    Args:
        port: Serielle Schnittstelle, z. B. COM9.
        cmds: Kommandos ohne Zeilenende.
        wait: Mindestwartezeit je Kommando in s; solange Daten kommen, wird sie verlängert.

    Returns:
        Je Kommando der Text ohne Farbcodes, einschließlich Echo und Prompt.

    Raises:
        serial.SerialException: Schnittstelle fehlt oder ist belegt.
    """
    out = []
    with serial.Serial(port, 115200, timeout=0.1) as s:
        s.dtr = True  # die USB-Konsole (CDC ACM) sendet erst, wenn der PC sie als geöffnet meldet
        time.sleep(0.2)
        s.reset_input_buffer()
        s.write(b"\r\n")  # Leerzeile: angefangene Eingabe abschließen, Rest verwerfen
        time.sleep(0.2)
        s.reset_input_buffer()
        for c in cmds:
            s.write(c.encode() + b"\r\n")
            buf = b""
            t_end = time.time() + wait
            while time.time() < t_end:
                d = s.read(4096)
                if d:
                    buf += d
                    # noch 0,3 s Ruhe abwarten, damit lange Ausgaben vollständig sind
                    t_end = max(t_end, time.time() + 0.3)
            txt = ANSI.sub(b"", buf).decode(errors="replace").replace("\r", "")
            out.append(txt.strip())
    return out


if __name__ == "__main__":
    args = sys.argv[1:]
    wait = 0.8
    if "--wait" in args:
        i = args.index("--wait")
        wait = float(args[i + 1])
        del args[i:i + 2]
    for t in run(args[0], args[1:], wait):
        print(t)
        print("---")
