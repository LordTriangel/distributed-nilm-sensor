"""Zeichnet alle Bildschirme der Showcase am PC, ohne Einheit.

Übersetzt render.c mit den Quellen der Firmware (gcc oder clang nötig) und
wandelt die Bilder in PNG um. Aufruf: python render.py <zielordner>

SPDX-License-Identifier: MIT
"""

from __future__ import annotations

import os
import subprocess
import sys
import tempfile
from pathlib import Path

from bild import write_png

HERE = Path(__file__).resolve().parent
CORE = HERE.parent / "src" / "core"
SENSOR = HERE.parent.parent / "sensor"


def main() -> None:
    """Baut, zeichnet, wandelt um."""
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "render.exe"
        subprocess.run([
            os.environ.get("CC", "gcc"), "-std=gnu11", "-O2", "-Wall", "-Wextra",
            f"-I{CORE}", f"-I{SENSOR / 'src/det'}", f"-I{SENSOR / 'src/acq'}",
            f"-I{SENSOR / 'include'}", str(HERE / "render.c"), *map(str, sorted(CORE.glob("*.c"))),
            str(SENSOR / "src/det/det_core.c"), str(SENSOR / "src/acq/acq_time.c"),
            "-lm", "-o", str(exe)], check=True)
        subprocess.run([str(exe), tmp], check=True)
        for pbm in sorted(Path(tmp).glob("*.pbm")):
            rows = pbm.read_text().splitlines()[2:]
            write_png(out / f"{pbm.stem}.png", [[int(v) for v in r.split()] for r in rows])
            print(out / f"{pbm.stem}.png")


if __name__ == "__main__":
    main()
