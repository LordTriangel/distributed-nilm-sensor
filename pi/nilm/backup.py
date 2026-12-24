"""Nächtliche Sicherung von nilm.db und raw.db mit der Backup-Schnittstelle von SQLite: ein
stimmiger Stand auch bei laufenden Diensten (eine kopierte WAL-Datenbank wäre das nicht)."""

from __future__ import annotations

import sqlite3
from datetime import UTC, datetime
from pathlib import Path


def backup(sources: list[Path], target: Path, keep: int) -> list[Path]:
    """Legt je Datenbank ``<name>-JJJJMMTT-HHMMSS.db`` an und behält je Datenbank ``keep`` Stände.

    Args:
        sources: Datenbankdateien, üblicherweise nilm.db und raw.db.
        target: Zielordner; wird bei Bedarf angelegt.
        keep: Zahl der behaltenen Stände je Datenbank, mindestens 1.

    Returns:
        Pfade der neu angelegten Sicherungen.

    Raises:
        RuntimeError: ``quick_check`` meldet einen Fehler; die Datei bleibt als ``.part`` liegen.
        sqlite3.OperationalError: Quelle fehlt oder ist nicht lesbar.

    Die Datenbanken werden nacheinander gesichert, jede ist für sich stimmig, der Zeitpunkt
    unterscheidet sich aber leicht. Ältere Stände im Zielordner werden gelöscht.
    """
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
            # Die Kopie erbt den WAL-Modus; ohne ihn besteht die Sicherung aus genau einer Datei.
            b.execute("PRAGMA journal_mode=DELETE")
            check = b.execute("PRAGMA quick_check").fetchone()[0]
        finally:
            b.close()
            a.close()
        if check != "ok":
            raise RuntimeError(f"{part}: {check}")
        part.replace(dest)
        out.append(dest)
        # Der Zeitstempel im Namen sortiert zeitlich. Das enge Muster lässt fremde Dateien unberührt.
        for old in sorted(target.glob(f"{src.stem}-????????-??????.db"))[:-keep]:
            old.unlink()
    return out
