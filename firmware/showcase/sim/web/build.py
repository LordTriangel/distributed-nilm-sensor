"""Baut den Simulator der Showcase als einzelne HTML-Datei.

Übersetzt src/core und web.c mit clang nach WebAssembly und bettet das Ergebnis
in page.html ein. Nötig sind clang und wasm-ld (LLVM), sonst nichts.
Aufruf: python build.py <ziel.html>

SPDX-License-Identifier: MIT
"""

from __future__ import annotations

import base64
import os
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
CORE = HERE.parent.parent / "src" / "core"
SENSOR = HERE.parent.parent.parent / "sensor"


def main() -> None:
    """Übersetzt, bettet ein, schreibt die Datei."""
    with tempfile.TemporaryDirectory() as tmp:
        wasm = Path(tmp) / "core.wasm"
        subprocess.run([
            os.environ.get("CLANG", "clang"), "--target=wasm32", "-std=gnu11", "-O2", "-Wall",
            "-Wextra", "-ffreestanding", "-fno-math-errno", "-nostdlib",
            f"-I{HERE / 'libc'}", f"-I{CORE}", f"-I{SENSOR / 'src/det'}",
            f"-I{SENSOR / 'src/acq'}", f"-I{SENSOR / 'include'}",
            "-Wl,--no-entry", "-Wl,--allow-undefined", "-Wl,-z,stack-size=65536",
            "-Wl,--export-memory", str(HERE / "web.c"), *map(str, sorted(CORE.glob("*.c"))),
            str(SENSOR / "src/det/det_core.c"), str(SENSOR / "src/acq/acq_time.c"),
            "-o", str(wasm)], check=True)
        code = base64.b64encode(wasm.read_bytes()).decode()
    page = (HERE / "page.html").read_text(encoding="utf-8").replace("@WASM@", code)
    Path(sys.argv[1]).write_text(page, encoding="utf-8")
    print(f"{sys.argv[1]}: {len(page) // 1024} KiB")


if __name__ == "__main__":
    main()
