"""setup.sh: was sich ohne Pi prüfen lässt. Das Skript selbst läuft hier nie, es verändert das System."""

from __future__ import annotations

import re
import subprocess
from pathlib import Path

import pytest

SCRIPT = Path(__file__).resolve().parents[1] / "setup.sh"


def bash(code: str, *args: str) -> int:
    """Rückgabewert eines Stücks Bash mit Argumenten."""
    return subprocess.run(["bash", "-c", code, "bash", *args], check=False, capture_output=True).returncode


def test_syntax() -> None:
    """Das Skript ist gültiges Bash."""
    assert subprocess.run(["bash", "-n", str(SCRIPT)], check=False).returncode == 0


@pytest.mark.parametrize(("text", "ok"), [
    ("fd4a:1:2:3:0:ff:fe00:1", True), ("", False), ("::", False), ("Error 13: InvalidState", False), ("Done", False),
    ("10.0.0.1", False)])
def test_mleid_check(text: str, ok: bool) -> None:
    """Nur eine echte IPv6-Adresse wird in /etc/default/nilm eingetragen."""
    match = re.search(r"^ist_ipv6\(\) \{.*?^\}", SCRIPT.read_text(encoding="utf-8"), re.M | re.S)
    assert match
    assert (bash(match[0] + '\nist_ipv6 "$1"', text) == 0) == ok
