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
STATUS_STALE_NS = 25 * 60 * 10**9
SYNC_STALE_NS = 15 * 60 * 10**9


def fw_version_text(fw_ver: int) -> str:
    """fw_ver u32 = Haupt.Neben.Patch.Build je ein Byte (FORMAT.md 6)."""
    major, minor, patch, build = (fw_ver >> 24) & 0xFF, (fw_ver >> 16) & 0xFF, (fw_ver >> 8) & 0xFF, fw_ver & 0xFF
    return f"{major}.{minor}.{patch}" + (f"+{build}" if build else "")


class Ingest:
    """Verarbeitet eine Nutzlast vollständig (prüfen, schreiben) und liefert die Antwort."""

    def __init__(self, con: sqlite3.Connection, clock: Callable[[], int] = db.now_ns) -> None:
        self.con = con
        self.clock = clock

    # ------------------------------------------------------------ POST e
    def events(self, payload: bytes, addr: str | None = None) -> Ack:
        m = proto.decode_events(payload)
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
        m = proto.decode_rms(payload)
        t = self.clock()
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
        """Stück eines Rohdatenfensters; gespeichert wird lückenlos ab Index 0 (FORMAT.md 5)."""
        m = proto.decode_raw(payload)
        t = self.clock()
        with db.write_tx(self.con):
            boot_pk = db.ensure_boot(self.con, m.unit_id, m.boot_id, t, addr)
            row = self.con.execute(
                "SELECT ch, t_first_us, n_samples, lsb_na, data, received FROM raw.raw_windows "
                "WHERE boot_pk = ? AND raw_id = ?", (boot_pk, m.raw_id)).fetchone()
            if row is None:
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
        row = self.con.execute(
            "SELECT fdata_mhz FROM status_log WHERE boot_pk = ? AND fdata_mhz > 0 ORDER BY seq DESC LIMIT 1",
            (boot_pk,)).fetchone()
        return row[0] / 1000 if row else None

    # ------------------------------------------------------------ POST s
    def status(self, payload: bytes, addr: str | None = None) -> Ack:
        m = proto.decode_status(payload)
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
        """(Antwortcode, Nutzlast): 2.05 mit CBOR, 2.03 wenn aktuell, 4.04 ohne Konfiguration."""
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
        Eine neue Einheit beginnt bei 1 (FORMAT.md 1.4), davor gilt 0 als quittiert."""
        row = self.con.execute("SELECT last_seq FROM ingest_state WHERE boot_pk = ? AND kind = ?",
                               (boot_pk, kind)).fetchone()
        if row is None:
            row = self.con.execute(
                "SELECT MAX(s.last_seq) FROM ingest_state s JOIN boots b ON b.boot_pk = s.boot_pk "
                "WHERE b.unit_id = ? AND s.kind = ?", (unit_id, kind)).fetchone()
        prev = row[0] or 0
        gap = max(first - prev - 1, 0)
        self.con.execute(
            "INSERT INTO ingest_state (boot_pk, kind, last_seq, gap_count, gap_seqs) VALUES (?, ?, ?, ?, ?) "
            "ON CONFLICT (boot_pk, kind) DO UPDATE SET last_seq = MAX(last_seq, excluded.last_seq), "
            "gap_count = gap_count + excluded.gap_count, gap_seqs = gap_seqs + excluded.gap_seqs",
            (boot_pk, kind, last, int(gap > 0), gap))
        if gap:
            log.warning("Einheit %d, Datenart %d: %d Nummern fehlen vor %d", unit_id, kind, gap, first)

    def _ack(self, unit_id: int, ack_seq: int, t: int) -> Ack:
        row = self.con.execute(
            "SELECT (SELECT MAX(cfg_ver) FROM config_versions WHERE unit_id = :u), "
            "(SELECT MAX(s.received_utc_ns) FROM status_log s JOIN boots b ON b.boot_pk = s.boot_pk "
            " WHERE b.unit_id = :u), "
            "(SELECT MAX(x.t2_utc_ns) FROM sync_exchanges x JOIN boots b ON b.boot_pk = x.boot_pk "
            " WHERE b.unit_id = :u)", {"u": unit_id}).fetchone()
        cfg_ver, last_status, last_sync = row
        flags = 0
        if last_status is None or t - last_status > STATUS_STALE_NS:
            flags |= proto.ACK_STATUS_REQUEST
        if last_sync is None or t - last_sync > SYNC_STALE_NS:
            flags |= proto.ACK_SYNC_NOW
        return Ack(ack_seq & 0xFFFFFFFF, cfg_ver or 0, flags)


# ---------------------------------------------------------------- CoAP
class _Post(aiocoap.resource.Resource):
    def __init__(self, server: Server, handler: Callable[[bytes, str | None], Ack]) -> None:
        super().__init__()
        self.server = server
        self.handler = handler

    async def render_post(self, request: aiocoap.Message) -> aiocoap.Message:
        addr = getattr(request.remote, "hostinfo", None)
        code, payload = await self.server.run(lambda: self._handle(request.payload, addr))
        return aiocoap.Message(code=code, payload=payload)

    def _handle(self, payload: bytes, addr: str | None) -> tuple[Code, bytes]:
        try:
            return aiocoap.CHANGED, proto.encode_ack(self.handler(payload, addr))
        except ProtoError as exc:
            log.warning("unlesbare Nutzlast von %s: %s", addr, exc)
            return aiocoap.BAD_REQUEST, str(exc).encode()
        except sqlite3.OperationalError as exc:  # gesperrt länger als busy_timeout, Platte voll …
            log.error("Datenbank schreibt nicht: %s", exc)
            return aiocoap.SERVICE_UNAVAILABLE, b""


class _Config(aiocoap.resource.Resource):
    def __init__(self, server: Server) -> None:
        super().__init__()
        self.server = server

    async def render_get(self, request: aiocoap.Message) -> aiocoap.Message:
        query = dict(q.split("=", 1) for q in request.opt.uri_query if "=" in q)
        try:
            unit_id, cfg_ver = int(query["u"]), int(query.get("v", "-1"))
        except (KeyError, ValueError):
            return aiocoap.Message(code=aiocoap.BAD_REQUEST, payload=b"c?u=<unit_id>&v=<cfg_ver>")
        code, payload = await self.server.run(lambda: self.server.ingest.config(unit_id, cfg_ver))
        return aiocoap.Message(code=code, payload=payload)


class Server:
    """CoAP-Server mit einem Datenbank-Thread."""

    def __init__(self, db_path: str | Path, raw_path: str | Path | None = None) -> None:
        self._pool = ThreadPoolExecutor(max_workers=1, thread_name_prefix="nilm-db")
        con = self._pool.submit(db.connect, db_path, raw_path, check_same_thread=False).result()
        self.ingest = Ingest(con)
        self.context: aiocoap.Context | None = None

    async def run(self, fn: Callable[[], T]) -> T:
        return await asyncio.get_running_loop().run_in_executor(self._pool, fn)

    def site(self) -> aiocoap.resource.Site:
        site = aiocoap.resource.Site()
        site.add_resource(["e"], _Post(self, self.ingest.events))
        site.add_resource(["r"], _Post(self, self.ingest.rms))
        site.add_resource(["w"], _Post(self, self.ingest.raw))
        site.add_resource(["s"], _Post(self, self.ingest.status))
        site.add_resource(["c"], _Config(self))
        return site

    async def start(self, host: str = "::", port: int = 5683, transport: str = "udp6") -> None:
        self.context = await aiocoap.Context.create_server_context(
            self.site(), bind=(host, port), transports=[transport])
        log.info("nilm-ingest hört auf [%s]:%d (%s)", host, port, transport)

    async def stop(self) -> None:
        if self.context is not None:
            await self.context.shutdown()
            self.context = None
        await self.run(self.ingest.con.close)
        self._pool.shutdown()


async def serve(db_path: str | Path, raw_path: str | Path | None, host: str, port: int, transport: str) -> None:
    server = Server(db_path, raw_path)
    await server.start(host, port, transport)
    try:
        await asyncio.Event().wait()
    finally:
        await server.stop()
