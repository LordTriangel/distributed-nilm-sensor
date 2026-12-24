"""nilm-ingest: CoAP-Server für die Ressourcen e, r, w, s, c (Softwareplan 6.2, 7).

Regeln:
- Erst in die Datenbank schreiben (eine Transaktion, BEGIN IMMEDIATE), dann
  mit 2.04 und ``ack_seq`` antworten (F-PI-02).
- Wiederholungen erzeugen keine Duplikate (INSERT OR IGNORE auf (boot_pk, seq)).
- Unbekannte Einheiten und ``boot_id`` werden angelegt (hello_seen = 0).
- Lücken in ``seq`` je Datenart zählt ``ingest_state``; quittiert wird trotzdem
  die letzte Nummer des Pakets, damit auf der Einheit nichts hängen bleibt.
- 4.00 bei unlesbarer Nutzlast, 5.03 wenn die Datenbank nicht schreiben kann.

``Ingest`` enthält die Logik ohne Netz (testbar), ``serve`` setzt die
aiocoap-Ressourcen darauf. Alle Datenbankzugriffe laufen in einem einzigen
Arbeits-Thread, damit die Ereignisschleife (Wiederholungen, leere ACKs von
aiocoap) nie auf SQLite wartet.
"""

from __future__ import annotations

import asyncio
import logging
import math
import sqlite3
from collections.abc import Callable
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from typing import TypeVar

import aiocoap
import aiocoap.resource
from aiocoap.numbers.codes import Code

from . import db, proto
from .proto import Ack, ProtoError

log = logging.getLogger("nilm.ingest")
T = TypeVar("T")

# [Festlegung] Ack-Flags: Bit 0, wenn von der Einheit seit STATUS_STALE_NS kein Status kam;
# Bit 1, wenn seit SYNC_STALE_NS kein Zeitabgleich ankam (Plan 7.2 lässt die Bedingung offen).
# Das sind die Mindestwerte in ns (FORMAT.md 2). Ist ein längeres Intervall hinterlegt, gelten
# STATUS_STALE_FACTOR bzw. SYNC_STALE_FACTOR Intervalle, sonst fragte der Pi ständig nach Meldungen, die noch
# gar nicht fällig sind, und machte das längere Intervall wirkungslos.
STATUS_STALE_NS = 25 * 60 * 10**9
SYNC_STALE_NS = 15 * 60 * 10**9
STATUS_STALE_FACTOR = 2.5
SYNC_STALE_FACTOR = 1.5


def fw_version_text(fw_ver: int) -> str:
    """fw_ver u32 = Haupt.Neben.Patch.Build je ein Byte (FORMAT.md 6).

    Args:
        fw_ver: Firmwareversion aus dem Status, z. B. 0x00010200.

    Returns:
        Text wie ``"0.1.2"``; ein Build ungleich 0 wird mit ``+`` angehängt.
    """
    major, minor, patch, build = (fw_ver >> 24) & 0xFF, (fw_ver >> 16) & 0xFF, (fw_ver >> 8) & 0xFF, fw_ver & 0xFF
    return f"{major}.{minor}.{patch}" + (f"+{build}" if build else "")


def _check_time(t_us: int) -> None:
    """Weist eine Einheitenzeit ab, die sich nicht speichern lässt.

    Args:
        t_us: Einheitenzeit aus dem Paket in µs (u64).

    Raises:
        ProtoError: ``range`` über ``db.T_US_MAX``. Die Einheit bekommt so 4.00 und verwirft das Paket nach
            drei Versuchen, statt es wegen eines Fehlers am Pi endlos zu wiederholen.
    """
    if t_us > db.T_US_MAX:
        raise ProtoError("range", f"Einheitenzeit {t_us} µs")


class Ingest:
    """Verarbeitet eine Nutzlast vollständig (prüfen, schreiben) und liefert die Antwort.

    Die Methoden ``events``, ``rms``, ``raw`` und ``status`` folgen demselben Ablauf: dekodieren,
    Epoche bestimmen, schreiben, Lücken zählen, Quittung bilden. Sie laufen im Datenbank-Thread des
    ``Server`` und kehren erst nach dem Commit zurück.
    """

    def __init__(self, con: sqlite3.Connection, clock: Callable[[], int] = db.now_ns) -> None:
        """Übernimmt Verbindung und Uhr.

        Args:
            con: Verbindung aus ``db.connect``.
            clock: liefert die Empfangszeit in ns UTC; austauschbar für Tests.
        """
        self.con = con
        self.clock = clock
        # {unit_id: (cfg_ver, Grenze Status, Grenze Zeitabgleich)}; ein abgelegter Stand ändert sich nie,
        # deshalb genügt einmaliges Dekodieren je Stand.
        self._stale: dict[int, tuple[int, int, int]] = {}

    # ------------------------------------------------------------ POST e
    def events(self, payload: bytes, addr: str | None = None) -> Ack:
        """``POST e``: schreibt ein Events-Paket in ``events`` (FORMAT.md 3).

        Args:
            payload: CoAP-Nutzlast.
            addr: Quelladresse der Einheit.

        Returns:
            Quittung mit der Nummer des letzten Events im Paket, auch bei einer Wiederholung.

        Raises:
            ProtoError: Nutzlast verletzt das Format; es wurde nichts geschrieben.
            sqlite3.OperationalError: Datenbank gesperrt oder voll; es wurde nichts geschrieben.
        """
        m = proto.decode_events(payload)
        for e in m.events:
            _check_time(e.t_start_us)
        t = self.clock()
        with db.write_tx(self.con):
            boot_pk = db.ensure_boot(self.con, m.unit_id, m.boot_id, t, addr)
            self.con.executemany(
                "INSERT OR IGNORE INTO events (boot_pk, seq, ch, kind, flags, det, t_start_us, dur_ms, "
                "i_pre_ma, i_post_ma, i_os_ma, i_peak_ma, raw_id, received_utc_ns) "
                "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
                [(boot_pk, m.first_seq + i, e.ch, e.kind, e.flags, e.det, e.t_start_us, e.dur_ms,
                  e.i_pre_ma, e.i_post_ma, e.i_os_ma, e.i_peak_ma, e.raw_id or None, t)
                 for i, e in enumerate(m.events)])
            self._note_seq(boot_pk, m.unit_id, db.KIND_EVENTS, m.first_seq, m.last_seq)
            return self._ack(m.unit_id, m.last_seq, t)

    # ------------------------------------------------------------ POST r
    def rms(self, payload: bytes, addr: str | None = None) -> Ack:
        """``POST r``: schreibt ein Paket der Dauerreihe in ``rms_1s`` (FORMAT.md 4).

        Bei kleinem ``max_payload`` teilt die Einheit eine Reihe auf mehrere Pakete mit derselben Nummer auf.
        Das geht ohne Sonderfall: eindeutig ist eine Zeile durch ihre Zeit, nicht durch die Nummer.

        Args:
            payload: CoAP-Nutzlast.
            addr: Quelladresse der Einheit.

        Returns:
            Quittung mit der Nummer des Pakets.

        Raises:
            ProtoError: Nutzlast verletzt das Format.
            sqlite3.OperationalError: Datenbank gesperrt oder voll.
        """
        m = proto.decode_rms(payload)
        _check_time(m.t_last_us)
        t = self.clock()
        # Nur die Kanäle aus ch_mask stehen im Paket; die übrigen Spalten bleiben NULL und nicht 0, damit
        # „nicht gemessen“ von „kein Strom“ unterscheidbar ist.
        cols = [f"c{c}" for c in range(proto.N_CH) if m.ch_mask >> c & 1]
        sql = (f"INSERT OR IGNORE INTO rms_1s (boot_pk, t_us, {', '.join(cols)}) "
               f"VALUES (?, ?{', ?' * len(cols)})")
        with db.write_tx(self.con):
            boot_pk = db.ensure_boot(self.con, m.unit_id, m.boot_id, t, addr)
            self.con.executemany(sql, [(boot_pk, t_us, *vals.values()) for t_us, vals in m.rows()])
            self._note_seq(boot_pk, m.unit_id, db.KIND_RMS, m.seq, m.seq)
            return self._ack(m.unit_id, m.seq, t)

    # ------------------------------------------------------------ POST w
    def raw(self, payload: bytes, addr: str | None = None) -> Ack:
        """Stück eines Rohdatenfensters; gespeichert wird lückenlos ab Index 0 (FORMAT.md 5).

        Args:
            payload: CoAP-Nutzlast.
            addr: Quelladresse der Einheit.

        Returns:
            Quittung mit ``next_offset`` = Zahl der lückenlos empfangenen Abtastwerte. ``ack_seq`` ist
            ``raw_id``, sobald das Fenster vollständig ist, vorher ``raw_id − 1``.

        Raises:
            ProtoError: Format verletzt oder das Stück passt nicht zum schon angelegten Fenster.
            sqlite3.OperationalError: Datenbank gesperrt oder voll.
        """
        m = proto.decode_raw(payload)
        _check_time(m.t_first_us)
        # SQLite macht aus NaN NULL; und NaN gleicht nie sich selbst, das nächste Stück passte nicht mehr dazu.
        if not math.isfinite(m.lsb_na):
            raise ProtoError("range", f"lsb_na = {m.lsb_na}")
        t = self.clock()
        with db.write_tx(self.con):
            boot_pk = db.ensure_boot(self.con, m.unit_id, m.boot_id, t, addr)
            row = self.con.execute(
                "SELECT ch, t_first_us, n_samples, lsb_na, data, received FROM raw.raw_windows "
                "WHERE boot_pk = ? AND raw_id = ?", (boot_pk, m.raw_id)).fetchone()
            if row is None:
                # Erstes Stück: BLOB gleich in voller Länge anlegen, die Stücke werden an ihre Stelle kopiert.
                data, received = bytearray(3 * m.n_samples), 0
                self.con.execute(
                    "INSERT INTO raw.raw_windows (boot_pk, raw_id, ch, t_first_us, n_samples, fs_hz, lsb_na, data) "
                    "VALUES (?, ?, ?, ?, ?, ?, ?, ?)",
                    (boot_pk, m.raw_id, m.ch, m.t_first_us, m.n_samples, self._fs_hz(boot_pk), m.lsb_na,
                     bytes(data)))
                self._note_seq(boot_pk, m.unit_id, db.KIND_RAW, m.raw_id, m.raw_id)
            else:
                if (row["ch"], row["t_first_us"], row["n_samples"], row["lsb_na"]) != \
                        (m.ch, m.t_first_us, m.n_samples, m.lsb_na):
                    raise ProtoError("range", f"Stück passt nicht zu Fenster {m.raw_id}")
                data, received = bytearray(row["data"]), row["received"]
            # Ein Stück hinter einer Lücke wird nicht gespeichert, die Einheit setzt bei next_offset fort. Ein
            # schon bekanntes Stück (Antwort ging verloren) wird überschrieben und schadet nicht.
            if m.offset <= received < m.n_samples:
                data[3 * m.offset:3 * (m.offset + m.count)] = proto.raw_payload(m)
                received = max(received, m.offset + m.count)
                self.con.execute(
                    "UPDATE raw.raw_windows SET data = ?, received = ?, complete = ? "
                    "WHERE boot_pk = ? AND raw_id = ?",
                    (bytes(data), received, int(received == m.n_samples), boot_pk, m.raw_id))
            complete = received == m.n_samples
            ack_seq = m.raw_id if complete else (m.raw_id - 1) & 0xFFFFFFFF
            ack = self._ack(m.unit_id, ack_seq, t)
        ack.next_offset = received
        return ack

    def _fs_hz(self, boot_pk: int) -> float | None:
        """Abtastrate der Epoche in Hz aus dem jüngsten Status; None, solange keiner da ist.

        Die Rate steht nicht im Rohdatenstück (FORMAT.md 5).
        """
        row = self.con.execute(
            "SELECT fdata_mhz FROM status_log WHERE boot_pk = ? AND fdata_mhz > 0 ORDER BY seq DESC LIMIT 1",
            (boot_pk,)).fetchone()
        return row[0] / 1000 if row else None

    # ------------------------------------------------------------ POST s
    def status(self, payload: bytes, addr: str | None = None) -> Ack:
        """``POST s``: schreibt eine Statusmeldung in ``status_log`` (FORMAT.md 6).

        Ein Hello (``kind`` = 1) ergänzt zusätzlich die Epoche in ``boots`` und die Kalibrierung in
        ``boot_channels``. Die Datenrate wird bei Rohdatenfenstern nachgetragen, die vorher ankamen.

        Args:
            payload: CoAP-Nutzlast.
            addr: Quelladresse der Einheit.

        Returns:
            Quittung mit der Nummer der Statusmeldung.

        Raises:
            ProtoError: Nutzlast verletzt das Format.
            sqlite3.OperationalError: Datenbank gesperrt oder voll.
        """
        m = proto.decode_status(payload)
        _check_time(m.t_now_us)
        t = self.clock()
        with db.write_tx(self.con):
            boot_pk = db.ensure_boot(self.con, m.unit_id, m.boot_id, t, addr)
            self.con.execute(
                "INSERT OR IGNORE INTO status_log (boot_pk, received_utc_ns, seq, kind, t_now_us, cfg_ver, "
                "uptime_s, state, vbat_mv, soc_pct, eh_on_pct, rssi_dbm, parent_rloc16, cnt_crc, "
                "cnt_lost_blocks, cnt_chain_restart, cnt_overflow, cnt_tx_fail, cnt_mac_retry, cnt_cca_fail, "
                "fill_ev_pct, fill_rms_pct, fill_raw_pct, temp_c, filter_delay_us, adc_mode, pwr_flags, "
                "fdata_mhz) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, "
                "?, ?, ?, ?)",
                (boot_pk, t, m.seq, m.kind, m.t_now_us, m.cfg_ver, m.uptime_s, m.state, m.vbat_mv, m.soc_pct,
                 m.eh_on_pct, m.rssi_dbm, m.parent_rloc16, m.cnt_crc, m.cnt_lost_blocks, m.cnt_chain_restart,
                 m.cnt_overflow, m.cnt_tx_fail, m.cnt_mac_retry, m.cnt_cca_fail, m.fill_ev_pct, m.fill_rms_pct,
                 m.fill_raw_pct, m.temp_c, m.filter_delay_us, m.adc_mode, m.pwr_flags, m.fdata_mhz))
            if m.kind == proto.STATUS_HELLO:
                self.con.execute(
                    "UPDATE boots SET hello_seen = 1, fw_version = ?, reset_reason = ?, cfg_ver = ?, "
                    "filter_delay_us = ? WHERE boot_pk = ?",
                    (fw_version_text(m.fw_ver), m.reset_reason, m.cfg_ver, m.filter_delay_us, boot_pk))
                self.con.executemany(
                    "INSERT OR REPLACE INTO boot_channels (boot_pk, ch, pga, cal_gain, enabled, cal_offset) "
                    "VALUES (?, ?, ?, ?, ?, ?)",
                    [(boot_pk, ch, c.pga, c.cal_gain, c.enabled, c.cal_offset) for ch, c in enumerate(m.channels)])
            if m.fdata_mhz:
                self.con.execute("UPDATE raw.raw_windows SET fs_hz = ? WHERE boot_pk = ? AND fs_hz IS NULL",
                                 (m.fdata_mhz / 1000, boot_pk))
            self._note_seq(boot_pk, m.unit_id, db.KIND_STATUS, m.seq, m.seq)
            return self._ack(m.unit_id, m.seq, t)

    # ------------------------------------------------------------ GET c
    def config(self, unit_id: int, cfg_ver: int) -> tuple[Code, bytes]:
        """(Antwortcode, Nutzlast): 2.05 mit CBOR, 2.03 wenn aktuell, 4.04 ohne Konfiguration.

        Args:
            unit_id: Kennung der Einheit.
            cfg_ver: Stand, den die Einheit schon hat; −1, wenn sie keinen nennt.

        Geliefert wird immer nur der höchste hinterlegte Stand (FORMAT.md 7). Schreibt nichts.
        """
        row = self.con.execute(
            "SELECT cfg_ver, payload FROM config_versions WHERE unit_id = ? ORDER BY cfg_ver DESC LIMIT 1",
            (unit_id,)).fetchone()
        if row is None:
            return aiocoap.NOT_FOUND, b""
        if row["cfg_ver"] == cfg_ver:
            return aiocoap.VALID, b""
        return aiocoap.CONTENT, bytes(row["payload"])

    # ------------------------------------------------------------ Hilfen
    def _note_seq(self, boot_pk: int, unit_id: int, kind: int, first: int, last: int) -> None:
        """Lücken je Datenart zählen. seq zählt über Neustarts weiter (Plan 7.2), deshalb wird
        bei der ersten Nachricht einer Epoche gegen die höchste Nummer der übrigen Epochen geprüft.
        Eine neue Einheit beginnt bei 1 (FORMAT.md 1.4), davor gilt 0 als quittiert.

        Args:
            boot_pk: Epoche des Pakets.
            unit_id: Kennung der Einheit.
            kind: Datenart ``db.KIND_*``; jede Datenart hat ihre eigene Nummernfolge.
            first: erste Nummer im Paket.
            last: letzte Nummer im Paket.

        Schreibt in ``ingest_state``; muss innerhalb der Schreibtransaktion des Pakets laufen.
        """
        row = self.con.execute("SELECT last_seq FROM ingest_state WHERE boot_pk = ? AND kind = ?",
                               (boot_pk, kind)).fetchone()
        if row is None:
            row = self.con.execute(
                "SELECT MAX(s.last_seq) FROM ingest_state s JOIN boots b ON b.boot_pk = s.boot_pk "
                "WHERE b.unit_id = ? AND s.kind = ?", (unit_id, kind)).fetchone()
        prev = row[0] or 0
        # Eine Wiederholung oder ein nachgesendetes altes Paket hat first ≤ prev und ist keine Lücke.
        gap = max(first - prev - 1, 0)
        self.con.execute(
            "INSERT INTO ingest_state (boot_pk, kind, last_seq, gap_count, gap_seqs) VALUES (?, ?, ?, ?, ?) "
            "ON CONFLICT (boot_pk, kind) DO UPDATE SET last_seq = MAX(last_seq, excluded.last_seq), "
            "gap_count = gap_count + excluded.gap_count, gap_seqs = gap_seqs + excluded.gap_seqs",
            (boot_pk, kind, last, int(gap > 0), gap))
        if gap:
            log.warning("Einheit %d, Datenart %d: %d Nummern fehlen vor %d", unit_id, kind, gap, first)

    def _stale_limits(self, unit_id: int, cfg_ver: int | None) -> tuple[int, int]:
        """Ab welchem Alter Status und Zeitabgleich als überfällig gelten, aus den hinterlegten Intervallen.

        Args:
            unit_id: Kennung der Einheit.
            cfg_ver: höchster hinterlegter Stand, None ohne Konfiguration.

        Returns:
            (Grenze Status, Grenze Zeitabgleich) in ns, nie kleiner als ``STATUS_STALE_NS`` und
            ``SYNC_STALE_NS``.
        """
        if cfg_ver is None:
            return STATUS_STALE_NS, SYNC_STALE_NS
        known = self._stale.get(unit_id)
        if known is None or known[0] != cfg_ver:
            op = proto.CfgOp()
            row = self.con.execute("SELECT payload FROM config_versions WHERE unit_id = ? AND cfg_ver = ?",
                                   (unit_id, cfg_ver)).fetchone()
            try:
                op = proto.decode_config(bytes(row[0])).op
            except ProtoError as exc:  # Stand einer anderen Programmversion: mit den Mindestwerten weiter
                log.warning("Einheit %d: Konfiguration %d nicht lesbar: %s", unit_id, cfg_ver, exc)
            known = self._stale[unit_id] = (
                cfg_ver, max(STATUS_STALE_NS, round(STATUS_STALE_FACTOR * (op.status_interval_s or 0) * 10**9)),
                max(SYNC_STALE_NS, round(SYNC_STALE_FACTOR * (op.sync_interval_s or 0) * 10**9)))
        return known[1], known[2]

    def _ack(self, unit_id: int, ack_seq: int, t: int) -> Ack:
        """Bildet die Quittung mit Sollstand der Konfiguration und den Flags aus FORMAT.md 2.

        Args:
            unit_id: Kennung der Einheit.
            ack_seq: quittierte Nummer (u32).
            t: Empfangszeit in ns UTC.
        """
        # Drei Werte in einer Zeile: höchster hinterlegter Konfigurationsstand, letzter Status, letzter
        # Zeitabgleich. Alle je Einheit, nicht je Epoche: sonst würde das Nachsenden alter Epochen die Flags
        # immer wieder setzen.
        row = self.con.execute(
            "SELECT (SELECT MAX(cfg_ver) FROM config_versions WHERE unit_id = :u), "
            "(SELECT MAX(s.received_utc_ns) FROM status_log s JOIN boots b ON b.boot_pk = s.boot_pk "
            " WHERE b.unit_id = :u), "
            "(SELECT MAX(x.t2_utc_ns) FROM sync_exchanges x JOIN boots b ON b.boot_pk = x.boot_pk "
            " WHERE b.unit_id = :u)", {"u": unit_id}).fetchone()
        cfg_ver, last_status, last_sync = row
        status_stale, sync_stale = self._stale_limits(unit_id, cfg_ver)
        flags = 0
        if last_status is None or t - last_status > status_stale:
            flags |= proto.ACK_STATUS_REQUEST
        if last_sync is None or t - last_sync > sync_stale:
            flags |= proto.ACK_SYNC_NOW
        return Ack(ack_seq & 0xFFFFFFFF, cfg_ver or 0, flags)


# ---------------------------------------------------------------- CoAP
class _Post(aiocoap.resource.Resource):
    """CoAP-Ressource für ``POST``; reicht die Nutzlast an eine Methode von ``Ingest`` weiter."""

    def __init__(self, server: Server, handler: Callable[[bytes, str | None], Ack]) -> None:
        """Verbindet die Ressource mit dem Server und ihrer Verarbeitung.

        Args:
            server: liefert den Datenbank-Thread.
            handler: Methode von ``Ingest`` für diese Ressource.
        """
        super().__init__()
        self.server = server
        self.handler = handler

    async def render_post(self, request: aiocoap.Message) -> aiocoap.Message:
        """Beantwortet eine Anfrage; läuft in der Ereignisschleife, die Arbeit im Datenbank-Thread."""
        addr = getattr(request.remote, "hostinfo", None)
        code, payload = await self.server.run(lambda: self._handle(request.payload, addr))
        return aiocoap.Message(code=code, payload=payload)

    def _handle(self, payload: bytes, addr: str | None) -> tuple[Code, bytes]:
        """Verarbeitet die Nutzlast und übersetzt Fehler in CoAP-Codes (läuft im Datenbank-Thread).

        Returns:
            (Code, Nutzlast): 2.04 mit Quittung, 4.00 mit Fehlertext bei falschem Format (die Einheit
            verwirft nach drei Versuchen), 5.03, wenn die Datenbank nicht schreibt (die Einheit behält
            die Daten und versucht es später).
        """
        try:
            return aiocoap.CHANGED, proto.encode_ack(self.handler(payload, addr))
        except ProtoError as exc:
            log.warning("unlesbare Nutzlast von %s: %s", addr, exc)
            return aiocoap.BAD_REQUEST, str(exc).encode()
        # 5.03 statt 4.00: der Fehler liegt am Pi, die Daten sind in Ordnung.
        except sqlite3.OperationalError as exc:  # gesperrt länger als busy_timeout, Platte voll …
            log.error("Datenbank schreibt nicht: %s", exc)
            return aiocoap.SERVICE_UNAVAILABLE, b""


class _Config(aiocoap.resource.Resource):
    """CoAP-Ressource für ``GET c?u=<unit_id>&v=<cfg_ver>`` (FORMAT.md 7)."""

    def __init__(self, server: Server) -> None:
        """Merkt sich den Server, über den die Abfrage im Datenbank-Thread läuft."""
        super().__init__()
        self.server = server

    async def render_get(self, request: aiocoap.Message) -> aiocoap.Message:
        """Beantwortet eine Konfigurationsanfrage; 4.00, wenn ``u`` fehlt oder nicht in u16 passt."""
        query = dict(q.split("=", 1) for q in request.opt.uri_query if "=" in q)
        try:
            unit_id, cfg_ver = int(query["u"]), int(query.get("v", "-1"))
            if not 0 <= unit_id <= 0xFFFF:
                raise ValueError("u außerhalb u16")
        except (KeyError, ValueError):
            return aiocoap.Message(code=aiocoap.BAD_REQUEST, payload=b"c?u=<unit_id>&v=<cfg_ver>")
        code, payload = await self.server.run(lambda: self.server.ingest.config(unit_id, cfg_ver))
        return aiocoap.Message(code=code, payload=payload)


class Server:
    """CoAP-Server mit einem Datenbank-Thread.

    Ein einziger Arbeits-Thread genügt: SQLite lässt ohnehin nur einen Schreiber zu, und die Anfragen
    bleiben so in der Reihenfolge ihres Eintreffens.
    """

    def __init__(self, db_path: str | Path, raw_path: str | Path | None = None) -> None:
        """Öffnet die Datenbanken im Arbeits-Thread und legt fehlende Schemata an.

        Args:
            db_path: Pfad von nilm.db.
            raw_path: Pfad von raw.db; ohne Angabe neben nilm.db.
        """
        self._pool = ThreadPoolExecutor(max_workers=1, thread_name_prefix="nilm-db")
        con = self._pool.submit(db.connect, db_path, raw_path, check_same_thread=False).result()
        self.ingest = Ingest(con)
        self.context: aiocoap.Context | None = None

    async def run(self, fn: Callable[[], T]) -> T:
        """Führt ``fn`` im Datenbank-Thread aus und wartet, ohne die Ereignisschleife zu blockieren."""
        return await asyncio.get_running_loop().run_in_executor(self._pool, fn)

    def site(self) -> aiocoap.resource.Site:
        """Baut den CoAP-Ressourcenbaum mit ``e``, ``r``, ``w``, ``s`` und ``c`` (FORMAT.md 1.1)."""
        site = aiocoap.resource.Site()
        site.add_resource(["e"], _Post(self, self.ingest.events))
        site.add_resource(["r"], _Post(self, self.ingest.rms))
        site.add_resource(["w"], _Post(self, self.ingest.raw))
        site.add_resource(["s"], _Post(self, self.ingest.status))
        site.add_resource(["c"], _Config(self))
        return site

    async def start(self, host: str = "::", port: int = 5683, transport: str = "udp6") -> None:
        """Öffnet den CoAP-Server und kehrt zurück, sobald er Anfragen annimmt.

        Args:
            host: Bindeadresse; auf dem Pi die ML-EID, damit nur das Thread-Netz den Dienst erreicht.
            port: UDP-Port.
            transport: Name des aiocoap-Transports, siehe ``nilm ingest --help``.
        """
        self.context = await aiocoap.Context.create_server_context(
            self.site(), bind=(host, port), transports=[transport])
        log.info("nilm-ingest hört auf [%s]:%d (%s)", host, port, transport)

    async def stop(self) -> None:
        """Beendet zuerst CoAP, dann Verbindung und Thread.

        In dieser Reihenfolge trifft keine neue Anfrage auf eine geschlossene Verbindung.
        """
        if self.context is not None:
            await self.context.shutdown()
            self.context = None
        await self.run(self.ingest.con.close)
        self._pool.shutdown()


async def serve(db_path: str | Path, raw_path: str | Path | None, host: str, port: int, transport: str) -> None:
    """Betreibt ``nilm-ingest``, bis die Aufgabe abgebrochen wird (Einstieg für die Kommandozeile).

    Args:
        db_path: Pfad von nilm.db.
        raw_path: Pfad von raw.db oder None für den Standard.
        host: Bindeadresse.
        port: UDP-Port.
        transport: Name des aiocoap-Transports.
    """
    server = Server(db_path, raw_path)
    await server.start(host, port, transport)
    try:
        await asyncio.Event().wait()
    finally:
        await server.stop()
