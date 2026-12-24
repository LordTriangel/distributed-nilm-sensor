"""Bildschirmfotos von der echten Einheit über den COM-Port.

Schickt Tasten wie im Terminal (n, b, o, l, x) und speichert nach jedem
Schritt "s" ein PNG. "i" druckt den Zustand, "." wartet eine Sekunde.

Beispiel, alle zehn Seiten nacheinander:
    python shot.py COM11 fotos "s n..s n..s n..s n..s n..s n..s n..s n..s n..s"

Braucht pyserial.

SPDX-License-Identifier: MIT
"""

from __future__ import annotations

import sys
import time
from pathlib import Path

import serial

from bild import from_pages, write_png


def read_for(port: serial.Serial, seconds: float) -> str:
    """Liest eine feste Zeit lang mit.

    Args:
        port: offener Port.
        seconds: Dauer in s.

    Returns:
        Empfangener Text.
    """
    end, buf = time.monotonic() + seconds, b""
    while time.monotonic() < end:
        buf += port.read(4096)
    return buf.decode("utf-8", "replace")


def main() -> None:
    """Führt die Schritte aus dem dritten Argument aus."""
    name, out, steps = sys.argv[1], Path(sys.argv[2]), sys.argv[3]
    out.mkdir(parents=True, exist_ok=True)
    count = 0
    with serial.Serial(name, 115200, timeout=0.05) as port:
        for step in steps:
            if step == " ":
                continue
            if step == ".":
                print(read_for(port, 1.0), end="")
                continue
            port.write(step.encode())
            text = read_for(port, 0.8)
            for line in text.splitlines():
                if line.startswith("FB:") and len(line) == 3 + 2048:
                    count += 1
                    path = out / f"bild_{count:02d}.png"
                    write_png(path, from_pages(bytes.fromhex(line[3:])))
                    print(path)
                elif line.strip():
                    print(line)


if __name__ == "__main__":
    main()
