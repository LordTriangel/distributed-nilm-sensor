"""PNG-Ausgabe für 1-Bit-Bilder, ohne weitere Pakete.

SPDX-License-Identifier: MIT
"""

from __future__ import annotations

import struct
import zlib
from pathlib import Path

WIDTH, HEIGHT = 128, 64


def write_png(path: Path, pixels: list[list[int]], scale: int = 4) -> None:
    """Schreibt ein Bild, helle Punkte auf fast schwarzem Grund.

    Args:
        path: Zieldatei.
        pixels: Zeilen aus 0 und 1.
        scale: Vergrößerung je Punkt.
    """
    raw = b""
    for row in pixels:
        raw += (b"\0" + b"".join(bytes([235 if v else 12]) * scale for v in row)) * scale
    head = struct.pack(">IIBBBBB", len(pixels[0]) * scale, len(pixels) * scale, 8, 0, 0, 0, 0)

    def chunk(tag: bytes, data: bytes) -> bytes:
        """Baut einen PNG-Abschnitt mit Länge und Prüfsumme."""
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", head)
                     + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


def from_pages(data: bytes) -> list[list[int]]:
    """Wandelt den Bildspeicher des SSD1306 (8 Seiten zu 128 Spalten) in Zeilen um."""
    return [[(data[(y // 8) * WIDTH + x] >> (y % 8)) & 1 for x in range(WIDTH)]
            for y in range(HEIGHT)]
