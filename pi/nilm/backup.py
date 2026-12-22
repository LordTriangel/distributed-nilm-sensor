"""Nächtliche Sicherung von nilm.db und raw.db mit der Backup-Schnittstelle von SQLite: ein
stimmiger Stand auch bei laufenden Diensten (eine kopierte WAL-Datenbank wäre das nicht)."""

from __future__ import annotations

import sqlite3
from datetime import UTC, datetime
from pathlib import Path


def backup(sources: list[Path], target: Path, keep: int) -> list[Path]:
    """Legt je Datenbank ``<name>-JJJJMMTT-HHMMSS.db`` an und behält je Datenbank ``keep`` Stände."""
    target.mkdir(parents=True, exist_ok=True)
    stamp = datetime.now(UTC).strftime("%Y%m%d-%H%M%S")
    out = []
    for src in sources:
        dest = target / f"{src.stem}-{stamp}.db"
        part = dest.with_suffix(".part")     # abgebrochene Sicherungen sind so erkennbar
        part.unlink(missing_ok=True)
        # nur lesend öffnen, sonst legt ein Tippfehler im Pfad eine leere Datenbank an
        a = sqlite3.connect(f"file:{src}?mode=ro", uri=True)
        b = sqlite3.connect(part)
        try:
            a.backup(b)                      # in einem Zug; Schreiber warten bei WAL nicht
            b.execute("PRAGMA journal_mode=DELETE")
            check = b.execute("PRAGMA quick_check").fetchone()[0]
        finally:
            b.close()
            a.close()
        if check != "ok":
            raise RuntimeError(f"{part}: {check}")
        part.replace(dest)
        out.append(dest)
        for old in sorted(target.glob(f"{src.stem}-????????-??????.db"))[:-keep]:
            old.unlink()
    return out
