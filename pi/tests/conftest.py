"""Gemeinsame Hilfen für die Tests des Pi-Pakets."""

from __future__ import annotations

import socket
import sys
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
VEC_DIR = REPO / "proto" / "vectors"
sys.path.insert(0, str(REPO / "tools"))  # unit_sim


def _loopback() -> str:
    """::1, wenn der Rechner IPv6 kann (Pi), sonst 127.0.0.1 (z. B. Container ohne IPv6)."""
    try:
        with socket.socket(socket.AF_INET6, socket.SOCK_DGRAM) as s:
            s.bind(("::1", 0))
        return "::1"
    except OSError:
        return "127.0.0.1"


LOOPBACK = _loopback()


def free_udp_port() -> int:
    """Ein gerade freier UDP-Port auf der Loopback-Schnittstelle; vom Kernel gewählt und wieder frei."""
    fam = socket.AF_INET6 if ":" in LOOPBACK else socket.AF_INET
    with socket.socket(fam, socket.SOCK_DGRAM) as s:
        s.bind((LOOPBACK, 0))
        return int(s.getsockname()[1])


def vector_bytes(name: str) -> bytes:
    """Bytes eines Testvektors aus ``proto/vectors/<name>.hex``, ohne die Kommentarzeilen."""
    text = (VEC_DIR / f"{name}.hex").read_text()
    return bytes.fromhex("".join(line.strip() for line in text.splitlines() if not line.startswith("#")))


@pytest.fixture
def db_path(tmp_path: Path) -> Path:
    """Pfad für eine frische nilm.db; raw.db entsteht daneben im selben Temp-Ordner."""
    return tmp_path / "nilm.db"
