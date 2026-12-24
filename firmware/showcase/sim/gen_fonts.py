"""Erzeugt src/core/fonts.c aus BDF-Schriften.

Quellen:
    5x7            X11 misc-fixed, gemeinfrei
    spleen-*.bdf   Spleen von Frederic Cambus, BSD-2-Clause

Aufruf:
    python gen_fonts.py <ordner mit den .bdf> <ziel fonts.c>

SPDX-License-Identifier: MIT
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

ASCII = "".join(chr(c) for c in range(0x20, 0x7F))
SMALL = ASCII + "ÄÖÜäöüß°±²µ·≤≥φΔ→←↑↓×≈€▲▼●○√"
MID = ASCII + "ÄÖÜäöüß°±"
BIG = " 0123456789,.-+~"
FONTS = [
    ("font_s", "5x7.bdf", SMALL),
    ("font_m", "spleen-8x16.bdf", MID),
    ("font_l", "spleen-12x24.bdf", BIG + "AVWkmHz%h"),
    ("font_xl", "spleen-16x32.bdf", BIG),
]
# In 5x7 sieht m fast wie n aus, bei Ä und Ö berühren die Punkte den Buchstaben. m und w nutzen
# alle fünf Spalten, gfx.c lässt dahinter eine Spalte mehr frei.
OWN = {
    "m": "..... ..... ##.#. #.#.# #.#.# #.#.# .....",
    "w": "..... ..... #...# #.#.# #.#.# .#.#. .....",
    "Ä": "#..#. ..... .##.. #..#. ####. #..#. .....",
    "Ö": "#..#. ..... .##.. #..#. #..#. .##.. .....",
}


def load(path: Path) -> tuple[int, int, dict[int, list[int]]]:
    """Liest eine BDF-Datei mit fester Zeichenbreite.

    Args:
        path: BDF-Datei.

    Returns:
        Breite, Höhe und je Codepunkt die Zeilen (Bit width-1 = links).
    """
    txt = path.read_text(encoding="latin-1")
    w, h, x0, y0 = map(int, re.search(r"FONTBOUNDINGBOX (\S+) (\S+) (\S+) (\S+)", txt).groups())
    out = {}
    for m in re.finditer(r"ENCODING (\d+).*?BBX (\S+) (\S+) (\S+) (\S+)\s+BITMAP\n(.*?)ENDCHAR", txt, re.S):
        cp, bw, bh, bx, by = (int(v) for v in m.groups()[:5])
        rows = [0] * h
        top = (h + y0) - (by + bh)
        for i, line in enumerate(m.group(6).split()):
            bits = int(line, 16) >> (len(line) * 4 - bw)
            if 0 <= top + i < h:
                rows[top + i] = (bits << (w - bw - (bx - x0))) & ((1 << w) - 1)
        out[cp] = rows
    return w, h, out


def main() -> None:
    """Schreibt die C-Datei mit allen Schriften."""
    src, dst = Path(sys.argv[1]), Path(sys.argv[2])
    out = [
        "/*",
        " * Schriften der Anzeige. ERZEUGT von sim/gen_fonts.py, nicht von Hand ändern.",
        " *",
        " * font_s: X11 misc-fixed 5x7, gemeinfrei (Markus Kuhn); m, w, Ä, Ö geändert.",
        " * font_m/l/xl: Spleen, Copyright (c) 2018-2026 Frederic Cambus, BSD-2-Clause,",
        " * Lizenztext in LICENSE-spleen.",
        " *",
        " * Je Zeichen w Spalten zu (h + 7) / 8 Byte, Bit 0 = oben.",
        " */",
        "",
        '#include "gfx.h"',
    ]
    for name, file, chars in FONTS:
        w, h, glyphs = load(src / file)
        if name == "font_s":
            for c, rows in OWN.items():
                glyphs[ord(c)] = [int(r.replace("#", "1").replace(".", "0"), 2) for r in rows.split()]
        cps = sorted({ord(c) for c in chars})
        nb = (h + 7) // 8
        out.append(f"\nstatic const uint16_t {name}_cp[] = {{")
        for i in range(0, len(cps), 12):
            out.append("\t" + " ".join(f"0x{c:04x}," for c in cps[i:i + 12]))
        out.append(f"}};\nstatic const uint8_t {name}_px[] = {{")
        for cp in cps:
            data = []
            for x in range(w):
                col = sum(((glyphs[cp][y] >> (w - 1 - x)) & 1) << y for y in range(h))
                data += [(col >> (8 * b)) & 0xFF for b in range(nb)]
            for i in range(0, len(data), 16):
                out.append("\t" + " ".join(f"0x{b:02x}," for b in data[i:i + 16]))
        out.append(f"}};\nconst struct gfx_font {name} = {{ {w}, {h}, {len(cps)}, {name}_cp, {name}_px }};")
    dst.write_text("\n".join(out) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
