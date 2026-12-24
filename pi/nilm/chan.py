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

CHANNELS = range(11, 27)  # alle 16 Kanäle von IEEE 802.15.4 bei 2,4 GHz
# Ein anderer Kanal muss um IMPROVE_DB (dB, Störpegel) oder IMPROVE_PCT (Prozentpunkte Belegung) besser sein,
# und das in EVALUATIONS Auswertungen hintereinander. Ein Umzug stört das ganze Netz, deshalb reicht ein
# einzelner guter Messwert nicht.
IMPROVE_DB = 10                  # Plan 6.6 Punkt 4
IMPROVE_PCT = 10.0
EVALUATIONS = 2
OCT = "OTCTL"                    # Umgebungsvariable: anderer Aufruf, z. B. "sudo ot-ctl"


class OtError(RuntimeError):
    """``ot-ctl`` war nicht erreichbar, meldete einen Fehler oder ist durch eine andere Messung belegt."""
    pass


# ---------------------------------------------------------------- Ausgaben lesen
def parse_energy(text: str) -> dict[int, int]:
    """Tabelle von ``scan energy``: ``| 11 |  -59 |``; Kanäle können fehlen.

    Args:
        text: Ausgabe von ``ot-ctl scan energy``.

    Returns:
        {Kanal: größter Empfangspegel in dBm}.
    """
    return {int(m[1]): int(m[2]) for m in re.finditer(r"^\|\s*(\d+)\s*\|\s*(-?\d+)\s*\|", text, re.M)}


def parse_monitor(text: str) -> dict[int, float]:
    """``channel monitor``: ``ch 11 (0x0cb7)  4.96% busy`` → Belegung in %; leer, wenn abgeschaltet.

    Args:
        text: Ausgabe von ``ot-ctl channel monitor``.

    Returns:
        {Kanal: Belegung 0…100 %}, berechnet aus dem Hexwert (0xFFFF = 100 %), weil er feiner
        auflöst als die gerundete Prozentangabe.
    """
    if re.search(r"^enabled:\s*0", text, re.M):
        return {}
    return {int(m[1]): int(m[2], 16) / 0xFFFF * 100
            for m in re.finditer(r"^ch\s+(\d+)\s+\((0x[0-9a-fA-F]+)\)", text, re.M)}


def parse_reports(text: str, channels: list[int]) -> dict[int, int]:
    """Berichte ``Energy: 00050000 -85 -79 …``: Maske, dann reihum je gemessenem Kanal ein Wert.

    Args:
        text: gesammelte Ausgabe der offenen CLI-Sitzung mit beliebig vielen Berichten.
        channels: angefragte Kanäle; gelten, wenn die Maske im Bericht keinen davon enthält.

    Returns:
        {Kanal: größter Pegel in dBm über alle Berichte und Durchgänge}.
    """
    worst: dict[int, int] = {}
    for m in re.finditer(r"Energy:\s*([0-9a-fA-F]{8})((?:\s+-?\d+)+)", text):
        mask = int(m[1], 16)
        chans = [c for c in channels if mask >> c & 1] or channels
        for i, v in enumerate(m[2].split()):
            c = chans[i % len(chans)]
            worst[c] = max(worst.get(c, -128), int(v))
    return worst


def parse_routers(text: str) -> list[int]:
    """RLOC16 aus ``router table``, Spalte nach der Kopfzeile.

    Args:
        text: Ausgabe von ``ot-ctl router table``.

    Returns:
        RLOC16 aller Router des Netzes, der eigene eingeschlossen.
    """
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
    """Aufrufe von ``ot-ctl``: einzelne Befehle und die offene Sitzung für den Commissioner."""

    def __init__(self, command: str | None = None) -> None:
        """Legt den Aufruf fest.

        Args:
            command: Befehlszeile, z. B. ``"sudo ot-ctl"``; ohne Angabe gilt die Umgebungsvariable
                ``OTCTL``, sonst ``ot-ctl``.
        """
        self.argv = (command or os.environ.get(OCT) or "ot-ctl").split()

    def run(self, cmd: str, timeout: float = 15.0) -> str:
        """Führt einen Befehl aus und liefert die Ausgabe ohne die Schlusszeile ``Done``.

        Args:
            cmd: Befehl der OpenThread-Kommandozeile, z. B. ``"router table"``.
            timeout: längste Laufzeit in s.

        Raises:
            OtError: Programm fehlt, Zeitüberschreitung oder keine Schlusszeile ``Done``.
        """
        try:
            p = subprocess.run([*self.argv, *cmd.split()], capture_output=True, text=True, timeout=timeout, check=False)
        except (OSError, subprocess.TimeoutExpired) as exc:
            raise OtError(f"ot-ctl {cmd}: {exc}") from exc
        lines = [ln.rstrip() for ln in p.stdout.replace("\r", "").splitlines()]
        # Der Rückgabewert ist auch bei Fehlern 0, nur "Done" belegt den Erfolg (siehe Modulkopf).
        if "Done" not in lines[-2:]:
            raise OtError(f"ot-ctl {cmd}: {(lines or [p.stderr.strip() or 'keine Antwort'])[-1]}")
        return "\n".join(ln for ln in lines if ln != "Done")

    def router_energy(self, router: str, channels: list[int], count: int = 4, period_ms: int = 200,
                      scan_ms: int = 100) -> dict[int, int]:
        """Energy-Scan eines Routers über den Commissioner; größter Wert je Kanal in dBm.

        Args:
            router: IPv6-Adresse des Routers (RLOC-Adresse).
            channels: zu messende Kanäle, 11 bis 26.
            count: Zahl der Messungen je Kanal.
            period_ms: Abstand der Messungen in ms.
            scan_ms: Messdauer je Kanal in ms.

        Returns:
            {Kanal: Pegel in dBm}; leer, wenn der Router in der Wartezeit nichts berichtet hat.

        Raises:
            OtError: Der Commissioner ließ sich nicht starten.
        """
        mask = sum(1 << c for c in channels)
        # Rechnerische Messdauer plus 5 s Reserve für den Weg durch das Netz.
        wait = count * len(channels) * (period_ms + scan_ms) / 1000 + 5
        with subprocess.Popen(self.argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT) as p:
            stdin, stdout = p.stdin, p.stdout
            assert stdin and stdout

            def talk(cmd: str, until: str, timeout: float) -> str:
                """Schickt einen Befehl in die offene Sitzung und liest, bis das Muster erscheint.

                Args:
                    cmd: Befehl ohne Zeilenende.
                    until: regulärer Ausdruck, bei dem das Lesen endet.
                    timeout: längste Wartezeit in s.

                Returns:
                    Alles bis dahin Gelesene, auch wenn das Muster bis zum Ende der Zeit nicht kam.
                """
                stdin.write(cmd.encode() + b"\n")
                stdin.flush()
                buf, end = "", time.monotonic() + timeout
                # select statt readline: ein Router, der nie antwortet, darf die Messung nicht blockieren.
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
                # „Already“ heißt, der Commissioner läuft schon; das ist für die Messung kein Fehler.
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
    """Nur ein nilm-chan zugleich: ot-ctl verträgt keine zweite Sitzung.

    Args:
        timeout: Wartezeit auf die Sperre in s.

    Raises:
        OtError: Eine andere Messung hält die Sperre länger als ``timeout``.

    Gesperrt wird mit ``flock`` auf eine Datei im Temp-Ordner; endet der Prozess, gibt der
    Kernel die Sperre von selbst frei.
    """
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
    """Kanal für Kanal; zwischen den Messungen kann der OTBR wieder empfangen.

    Args:
        ot: Zugang zu ``ot-ctl``.
        rounds: Zahl der Durchgänge über alle Kanäle.
        pause_s: Pause nach jedem Kanal in s; 0, solange noch kein Netz besteht.
        scan_ms: Messdauer je Kanal in ms.

    Returns:
        {Kanal: Messwerte in dBm, einer je Durchgang}.
    """
    seen: dict[int, list[int]] = defaultdict(list)
    for _ in range(rounds):
        for c in CHANNELS:
            for ch, dbm in parse_energy(ot.run(f"scan energy {scan_ms} {c}")).items():
                seen[ch].append(dbm)
            time.sleep(pause_s)
    return dict(seen)


def p90(values: list[int]) -> int:
    """90-%-Wert einer Messreihe: höchstens jeder zehnte Wert liegt darüber."""
    s = sorted(values)
    # Nächstliegender Rang, ⌈0,9 · n⌉ ab 1 gezählt; ganzzahlig gerechnet. Bei 10 Werten der neunte, nicht der
    # Höchstwert, sonst sagte die Zahl nichts Neues.
    return s[(9 * len(s) + 9) // 10 - 1]


def wifi_distance(ch: int) -> int:
    """Abstand der Mittenfrequenz zum nächsten der WLAN-Kanäle 1, 6, 11, 13 in MHz.

    Args:
        ch: Kanal 11 bis 26 nach IEEE 802.15.4.
    """
    # Kanal 11 liegt bei 2405 MHz, Abstand der Kanäle 5 MHz.
    return min(abs(2405 + 5 * (ch - 11) - f) for f in (2412, 2437, 2462, 2472))


def best_first_start(seen: dict[int, list[int]]) -> list[int]:
    """Kanäle, der ruhigste zuerst; bei Gleichstand der mit dem größten Abstand zum WLAN.

    Args:
        seen: Messwerte in dBm je Kanal aus ``scan_local``.
    """
    # Der Höchstwert zuerst: ein seltener, aber starker Störer stört auch das spätere Netz.
    return sorted(seen, key=lambda c: (max(seen[c]), p90(seen[c]), -wifi_distance(c)))


def save(con: sqlite3.Connection, ts: int, node: str, method: str, rssi: dict[int, int] | None = None,
         occupancy: dict[int, float] | None = None) -> None:
    """Schreibt die Werte eines Messorts in ``channel_scans`` (eigene Transaktion).

    Args:
        con: Verbindung zu nilm.db.
        ts: Zeitstempel der Auswertung in ns UTC, für alle Messorte derselbe.
        node: Messort, ``"zentrale"`` oder ``"router-0x<RLOC16>"``.
        method: ``"monitor"``, ``"scan"``, ``"commissioner"`` oder ``"erststart"``.
        rssi: größter Pegel je Kanal in dBm.
        occupancy: Belegung je Kanal in %.
    """
    rssi, occupancy = rssi or {}, occupancy or {}
    with db.write_tx(con):
        con.executemany("INSERT INTO channel_scans (ts_utc_ns, node, channel, rssi_max_dbm, occupancy_pct, method) "
                        "VALUES (?, ?, ?, ?, ?, ?)",
                        [(ts, node, c, rssi.get(c), occupancy.get(c), method) for c in sorted({*rssi, *occupancy})])


def measure(con: sqlite3.Connection, ot: OtCtl) -> list[str]:
    """Eine Auswertung: Channel Monitor und kurzer Scan der Zentrale, Energy-Scan jedes Routers.

    Alle Zeilen tragen denselben Zeitstempel. Liefert Hinweise auf Messungen, die fehlten.

    Args:
        con: Verbindung zu nilm.db; schreibt in ``channel_scans``.
        ot: Zugang zu ``ot-ctl``.

    Raises:
        OtError: Die Zentrale selbst ließ sich nicht messen. Fehlt nur ein Router, steht das in
            den Hinweisen und die übrigen Werte bleiben erhalten.
    """
    ts, notes = db.now_ns(), []
    with exclusive():
        occ = parse_monitor(ot.run("channel monitor"))
        if occ:
            save(con, ts, "zentrale", "monitor", occupancy=occ)
        else:
            notes.append("Channel Monitor der Zentrale ist aus (ot-ctl channel monitor start)")
        save(con, ts, "zentrale", "scan", rssi={c: max(v) for c, v in scan_local(ot, 2, 0.3).items()})
        # Die Zentrale steht selbst in der Routertabelle. Die Adresse eines Routers entsteht aus dem eigenen
        # RLOC-Präfix und seiner RLOC16.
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
    """Schlechtester Wert über alle Messorte, nicht der Mittelwert (Plan 6.6 Punkt 4).

    Args:
        con: Verbindung zu nilm.db.
        ts: Zeitstempel der Auswertung in ns UTC.

    Returns:
        ({Kanal: Pegel in dBm}, {Kanal: Belegung in %}); fehlende Messgrößen fehlen im dict.
    """
    rows = con.execute("SELECT channel, MAX(rssi_max_dbm) AS r, MAX(occupancy_pct) AS o FROM channel_scans "
                       "WHERE ts_utc_ns = ? GROUP BY channel", (ts,)).fetchall()
    return ({r["channel"]: r["r"] for r in rows if r["r"] is not None},
            {r["channel"]: r["o"] for r in rows if r["o"] is not None})


def recommend(con: sqlite3.Connection, current: int, mask: int) -> tuple[int | None, str]:
    """(empfohlener Kanal oder None, Begründung). Nur Kanäle in der ChannelMask des Netzes:
    eine beim Umzug getrennte Einheit findet das Netz sonst nicht wieder (Plan 6.6 Punkt 6).

    Args:
        con: Verbindung zu nilm.db, wird nur gelesen.
        current: aktueller Kanal des Netzes.
        mask: ChannelMask, Bit k = Kanal k erlaubt.
    """
    # Die Messung vor dem Bilden des Netzes zählt nicht mit: sie hat keine Werte der Router.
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
        # Nur Kanäle behalten, die in jeder Auswertung besser waren.
        common = better if common is None else common & better
    if not common:
        return None, f"Kanal {current} bleiben: kein Kanal war zweimal deutlich ruhiger"
    best = min(common, key=lambda c: (latest.get(c, 0), -wifi_distance(c)))
    return best, (f"Kanal {best} war in {EVALUATIONS} Auswertungen an allen Messorten deutlich ruhiger als {current}. "
                  "Umzug nur, wenn auch Wiederholungen oder „Kanal belegt“ der Einheiten steigen")


def network(ot: OtCtl) -> tuple[int, int]:
    """(aktueller Kanal, ChannelMask des aktiven Datensatzes)

    Fehlt die Maske im Datensatz, gelten alle 16 Kanäle als erlaubt.

    Raises:
        OtError: ``ot-ctl`` antwortet nicht oder es gibt keinen aktiven Datensatz.
    """
    current = int(ot.run("channel").split()[-1])
    m = re.search(r"Channel Mask:\s*(0x[0-9a-fA-F]+)", ot.run("dataset active -ns"))
    return current, int(m[1], 16) if m else sum(1 << c for c in CHANNELS)
