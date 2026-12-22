"""nilm-chan (Softwareplan 6.6, F-PI-10): Störpegel der Funkkanäle an der Zentrale und an den
Routern messen, in ``channel_scans`` ablegen und einen Kanal empfehlen.

Im ersten Feldtest wird nur gemessen (Plan 6.6 Punkt 8): dieses Modul zieht das Netz nie um.

Eigenheiten von ``ot-ctl`` [belegt im Quelltext von ot-br-posix/OpenThread, nicht am Pi erprobt]:
der Rückgabewert ist auch bei Fehlern 0, Erfolg zeigt nur die Schlusszeile ``Done``; es gibt nur
eine CLI-Sitzung zugleich; ``scan energy`` unterbricht den Empfang für die Messdauer, deshalb
wird im Betrieb Kanal für Kanal mit Pausen gemessen; die Berichte von ``commissioner energy``
kommen erst nach ``Done`` und ohne Absender, deshalb ein Router nach dem anderen in einer
offenen Sitzung.
"""

from __future__ import annotations

import fcntl
import logging
import os
import re
import select
import sqlite3
import subprocess
import tempfile
import time
from collections import defaultdict
from collections.abc import Iterator
from contextlib import contextmanager
from pathlib import Path

from . import db

log = logging.getLogger("nilm.chan")

CHANNELS = range(11, 27)
IMPROVE_DB = 10                  # Plan 6.6 Punkt 4
IMPROVE_PCT = 10.0
EVALUATIONS = 2
OCT = "OTCTL"                    # Umgebungsvariable: anderer Aufruf, z. B. "sudo ot-ctl"


class OtError(RuntimeError):
    pass


# ---------------------------------------------------------------- Ausgaben lesen
def parse_energy(text: str) -> dict[int, int]:
    """Tabelle von ``scan energy``: ``| 11 |  -59 |``; Kanäle können fehlen."""
    return {int(m[1]): int(m[2]) for m in re.finditer(r"^\|\s*(\d+)\s*\|\s*(-?\d+)\s*\|", text, re.M)}


def parse_monitor(text: str) -> dict[int, float]:
    """``channel monitor``: ``ch 11 (0x0cb7)  4.96% busy`` → Belegung in %; leer, wenn abgeschaltet."""
    if re.search(r"^enabled:\s*0", text, re.M):
        return {}
    return {int(m[1]): int(m[2], 16) / 0xFFFF * 100
            for m in re.finditer(r"^ch\s+(\d+)\s+\((0x[0-9a-fA-F]+)\)", text, re.M)}


def parse_reports(text: str, channels: list[int]) -> dict[int, int]:
    """Berichte ``Energy: 00050000 -85 -79 …``: Maske, dann reihum je gemessenem Kanal ein Wert."""
    worst: dict[int, int] = {}
    for m in re.finditer(r"Energy:\s*([0-9a-fA-F]{8})((?:\s+-?\d+)+)", text):
        mask = int(m[1], 16)
        chans = [c for c in channels if mask >> c & 1] or channels
        for i, v in enumerate(m[2].split()):
            c = chans[i % len(chans)]
            worst[c] = max(worst.get(c, -128), int(v))
    return worst


def parse_routers(text: str) -> list[int]:
    """RLOC16 aus ``router table``, Spalte nach der Kopfzeile."""
    col, out = None, []
    for line in text.splitlines():
        cells = [c.strip() for c in line.strip().strip("|").split("|")]
        if "RLOC16" in cells:
            col = cells.index("RLOC16")
        elif col is not None and len(cells) > col and re.fullmatch(r"0x[0-9a-fA-F]{4}", cells[col]):
            out.append(int(cells[col], 16))
    return out


# ---------------------------------------------------------------- ot-ctl
class OtCtl:
    def __init__(self, command: str | None = None) -> None:
        self.argv = (command or os.environ.get(OCT) or "ot-ctl").split()

    def run(self, cmd: str, timeout: float = 15.0) -> str:
        try:
            p = subprocess.run([*self.argv, *cmd.split()], capture_output=True, text=True, timeout=timeout, check=False)
        except (OSError, subprocess.TimeoutExpired) as exc:
            raise OtError(f"ot-ctl {cmd}: {exc}") from exc
        lines = [ln.rstrip() for ln in p.stdout.replace("\r", "").splitlines()]
        if "Done" not in lines[-2:]:
            raise OtError(f"ot-ctl {cmd}: {(lines or [p.stderr.strip() or 'keine Antwort'])[-1]}")
        return "\n".join(ln for ln in lines if ln != "Done")

    def router_energy(self, router: str, channels: list[int], count: int = 4, period_ms: int = 200,
                      scan_ms: int = 100) -> dict[int, int]:
        """Energy-Scan eines Routers über den Commissioner; größter Wert je Kanal in dBm."""
        mask = sum(1 << c for c in channels)
        wait = count * len(channels) * (period_ms + scan_ms) / 1000 + 5
        with subprocess.Popen(self.argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT) as p:
            stdin, stdout = p.stdin, p.stdout
            assert stdin and stdout

            def talk(cmd: str, until: str, timeout: float) -> str:
                stdin.write(cmd.encode() + b"\n")
                stdin.flush()
                buf, end = "", time.monotonic() + timeout
                while (left := end - time.monotonic()) > 0:
                    if select.select([stdout], [], [], left)[0]:
                        chunk = os.read(stdout.fileno(), 4096)
                        if not chunk:
                            break
                        buf += chunk.decode(errors="replace").replace("\r", "")
                        if re.search(until, buf):
                            break
                return buf

            try:
                buf = talk("commissioner start", r"Commissioner: active|Done\n(?s:.*)active|Error", 10)
                if "Error" in buf and "Already" not in buf:
                    raise OtError(f"commissioner start: {buf.strip().splitlines()[-1]}")
                want = r"(?:Energy:[^\n]*\n(?s:.*?)){" + str(count) + "}"
                buf = talk(f"commissioner energy 0x{mask:08x} {count} {period_ms} {scan_ms} {router}",
                           want + "|Error", wait)
                return parse_reports(buf, channels)
            finally:
                try:
                    talk("commissioner stop", r"Done|Error", 5)
                    stdin.close()
                except OSError:
                    pass
                p.terminate()


@contextmanager
def exclusive(timeout: float = 60.0) -> Iterator[None]:
    """Nur ein nilm-chan zugleich: ot-ctl verträgt keine zweite Sitzung."""
    path = Path(tempfile.gettempdir()) / "nilm-chan.lock"
    with path.open("w") as fh:
        end = time.monotonic() + timeout
        while True:
            try:
                fcntl.flock(fh, fcntl.LOCK_EX | fcntl.LOCK_NB)
                break
            except OSError:
                if time.monotonic() > end:
                    raise OtError("eine andere Kanalmessung läuft noch") from None
                time.sleep(0.5)
        yield


# ---------------------------------------------------------------- Messen
def scan_local(ot: OtCtl, rounds: int, pause_s: float, scan_ms: int = 200) -> dict[int, list[int]]:
    """Kanal für Kanal; zwischen den Messungen kann der OTBR wieder empfangen."""
    seen: dict[int, list[int]] = defaultdict(list)
    for _ in range(rounds):
        for c in CHANNELS:
            for ch, dbm in parse_energy(ot.run(f"scan energy {scan_ms} {c}")).items():
                seen[ch].append(dbm)
            time.sleep(pause_s)
    return dict(seen)


def p90(values: list[int]) -> int:
    s = sorted(values)
    return s[min(len(s) - 1, int(0.9 * len(s)))]


def wifi_distance(ch: int) -> int:
    """Abstand der Mittenfrequenz zum nächsten der WLAN-Kanäle 1, 6, 11, 13 in MHz."""
    return min(abs(2405 + 5 * (ch - 11) - f) for f in (2412, 2437, 2462, 2472))


def best_first_start(seen: dict[int, list[int]]) -> list[int]:
    """Kanäle, der ruhigste zuerst; bei Gleichstand der mit dem größten Abstand zum WLAN."""
    return sorted(seen, key=lambda c: (max(seen[c]), p90(seen[c]), -wifi_distance(c)))


def save(con: sqlite3.Connection, ts: int, node: str, method: str, rssi: dict[int, int] | None = None,
         occupancy: dict[int, float] | None = None) -> None:
    rssi, occupancy = rssi or {}, occupancy or {}
    with db.write_tx(con):
        con.executemany("INSERT INTO channel_scans (ts_utc_ns, node, channel, rssi_max_dbm, occupancy_pct, method) "
                        "VALUES (?, ?, ?, ?, ?, ?)",
                        [(ts, node, c, rssi.get(c), occupancy.get(c), method) for c in sorted({*rssi, *occupancy})])


def measure(con: sqlite3.Connection, ot: OtCtl) -> list[str]:
    """Eine Auswertung: Channel Monitor und kurzer Scan der Zentrale, Energy-Scan jedes Routers.

    Alle Zeilen tragen denselben Zeitstempel. Liefert Hinweise auf Messungen, die fehlten.
    """
    ts, notes = db.now_ns(), []
    with exclusive():
        occ = parse_monitor(ot.run("channel monitor"))
        if occ:
            save(con, ts, "zentrale", "monitor", occupancy=occ)
        else:
            notes.append("Channel Monitor der Zentrale ist aus (ot-ctl channel monitor start)")
        save(con, ts, "zentrale", "scan", rssi={c: max(v) for c, v in scan_local(ot, 2, 0.3).items()})
        own = int(ot.run("rloc16").split()[-1], 16)
        prefix = ot.run("ipaddr rloc").split()[-1].rsplit(":", 1)[0]
        for r in parse_routers(ot.run("router table")):
            if r == own:
                continue
            try:
                rssi = ot.router_energy(f"{prefix}:{r:x}", list(CHANNELS))
            except (OtError, OSError) as exc:
                rssi = {}
                log.warning("Router 0x%04x: %s", r, exc)
            if rssi:
                save(con, ts, f"router-0x{r:04x}", "commissioner", rssi=rssi)
            else:
                notes.append(f"Router 0x{r:04x} hat nicht gemessen")
    return notes


# ---------------------------------------------------------------- Empfehlung
def worst_by_channel(con: sqlite3.Connection, ts: int) -> tuple[dict[int, int], dict[int, float]]:
    """Schlechtester Wert über alle Messorte, nicht der Mittelwert (Plan 6.6 Punkt 4)."""
    rows = con.execute("SELECT channel, MAX(rssi_max_dbm) AS r, MAX(occupancy_pct) AS o FROM channel_scans "
                       "WHERE ts_utc_ns = ? GROUP BY channel", (ts,)).fetchall()
    return ({r["channel"]: r["r"] for r in rows if r["r"] is not None},
            {r["channel"]: r["o"] for r in rows if r["o"] is not None})


def recommend(con: sqlite3.Connection, current: int, mask: int) -> tuple[int | None, str]:
    """(empfohlener Kanal oder None, Begründung). Nur Kanäle in der ChannelMask des Netzes:
    eine beim Umzug getrennte Einheit findet das Netz sonst nicht wieder (Plan 6.6 Punkt 6)."""
    stamps = [r[0] for r in con.execute("SELECT DISTINCT ts_utc_ns FROM channel_scans WHERE method != 'erststart' "
                                        "ORDER BY ts_utc_ns DESC LIMIT ?", (EVALUATIONS,))]
    if len(stamps) < EVALUATIONS:
        return None, f"erst {len(stamps)} von {EVALUATIONS} Auswertungen"
    common: set[int] | None = None
    latest: dict[int, int] = {}
    for ts in stamps:
        rssi, occ = worst_by_channel(con, ts)
        latest = latest or rssi
        better = {c for c in CHANNELS if mask >> c & 1 and c != current and (
            (c in rssi and current in rssi and rssi[current] - rssi[c] >= IMPROVE_DB)
            or (c in occ and current in occ and occ[current] - occ[c] >= IMPROVE_PCT))}
        # kein Kandidat, der nach dem anderen Maß deutlich schlechter ist
        better = {c for c in better if rssi.get(c, -128) <= rssi.get(current, 127)
                  and occ.get(c, 0.0) <= occ.get(current, 100.0)}
        common = better if common is None else common & better
    if not common:
        return None, f"Kanal {current} bleiben: kein Kanal war zweimal deutlich ruhiger"
    best = min(common, key=lambda c: (latest.get(c, 0), -wifi_distance(c)))
    return best, (f"Kanal {best} war in {EVALUATIONS} Auswertungen an allen Messorten deutlich ruhiger als {current}. "
                  "Umzug nur, wenn auch Wiederholungen oder „Kanal belegt“ der Einheiten steigen")


def network(ot: OtCtl) -> tuple[int, int]:
    """(aktueller Kanal, ChannelMask des aktiven Datensatzes)"""
    current = int(ot.run("channel").split()[-1])
    m = re.search(r"Channel Mask:\s*(0x[0-9a-fA-F]+)", ot.run("dataset active -ns"))
    return current, int(m[1], 16) if m else sum(1 << c for c in CHANNELS)
