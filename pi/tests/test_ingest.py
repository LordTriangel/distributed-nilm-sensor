"""nilm-ingest: Schreiben vor Quittung, Idempotenz, Lücken, Rohdaten, CoAP-Anbindung."""

from __future__ import annotations

import asyncio
import dataclasses
import sqlite3
from pathlib import Path

import aiocoap
import pytest
from conftest import LOOPBACK, free_udp_port, vector_bytes
from nilm import db, proto
from nilm.ingest import SYNC_STALE_NS, Ingest, Server, _Post

T0 = 1_798_200_000_000_000_000  # UTC in ns, 25.12.2026 12:00


class FakeClock:
    """Uhr, die bei jedem Ablesen 1 ms weitergeht: Empfangszeiten sind so vorhersagbar."""

    def __init__(self) -> None:
        """Beginnt bei ``T0``."""
        self.t = T0

    def __call__(self) -> int:
        """Nächste Zeit in ns UTC."""
        self.t += 1_000_000
        return self.t


@pytest.fixture
def ing(db_path: Path) -> Ingest:
    """``Ingest`` ohne Netz auf einer frischen Datenbank mit künstlicher Uhr."""
    return Ingest(db.connect(db_path), clock=FakeClock())


def events_payload(first_seq: int, count: int, boot_id: int = 0x8E3A51C7) -> bytes:
    """Kodiertes Events-Paket der Einheit 1 mit ``count`` fortlaufenden Events."""
    evs = [proto.Event(1000 * (first_seq + i), 50, i % 8, 1, 0, 1, 10, 500, 600, 900, 0) for i in range(count)]
    return proto.encode_events(proto.Events(1, boot_id, first_seq, count, evs))


def count(con: sqlite3.Connection, sql: str, *args: object) -> int:
    """Eine einzelne Zahl aus der Datenbank."""
    return int(con.execute(sql, args).fetchone()[0])


def test_events_written_and_acked_with_last_seq(ing: Ingest) -> None:
    """Alle Events landen in der Datenbank, quittiert wird die letzte Nummer."""
    ack = ing.events(vector_bytes("events_max"), "fd00::5")
    assert ack.ack_seq == 101 + 14
    rows = ing.con.execute("SELECT seq, ch, i_post_ma, raw_id FROM events ORDER BY seq").fetchall()
    assert [r["seq"] for r in rows] == list(range(101, 116))
    assert rows[0]["raw_id"] == 500 and rows[1]["raw_id"] is None  # 0 = keines → NULL
    boot = ing.con.execute("SELECT hello_seen FROM boots").fetchone()
    assert boot["hello_seen"] == 0  # automatisch angelegt
    assert ing.con.execute("SELECT last_addr FROM units").fetchone()[0] == "fd00::5"


def test_repeated_packet_is_idempotent(ing: Ingest) -> None:
    """Geht die Antwort verloren, sendet die Einheit erneut: keine Duplikate, keine Lücke."""
    first = ing.events(events_payload(1, 4))
    again = ing.events(events_payload(1, 4))
    assert first.ack_seq == again.ack_seq == 4
    assert count(ing.con, "SELECT COUNT(*) FROM events") == 4
    assert count(ing.con, "SELECT gap_count FROM ingest_state") == 0


def test_gap_counted_and_last_seq_still_acked(ing: Ingest) -> None:
    """Eine Lücke wird gezählt, aber quittiert, damit die Einheit nicht hängen bleibt."""
    ing.events(events_payload(1, 2))
    ack = ing.events(events_payload(10, 3))  # 3…9 durch Ringüberlauf verloren
    assert ack.ack_seq == 12
    st = ing.con.execute("SELECT last_seq, gap_count, gap_seqs FROM ingest_state WHERE kind = 1").fetchone()
    assert tuple(st) == (12, 1, 7)


def test_gap_detected_across_boot_ids(ing: Ingest) -> None:
    """Verlust beim Neustart fällt auf, ein nachgesendetes altes Paket ist kein neuer Verlust."""
    ing.events(events_payload(1, 5, boot_id=1))
    ing.events(events_payload(8, 2, boot_id=2))  # seq zählt über Neustarts weiter, 6 und 7 fehlen
    rows = ing.con.execute("SELECT b.boot_id, s.gap_seqs FROM ingest_state s JOIN boots b USING (boot_pk) "
                           "ORDER BY b.boot_id").fetchall()
    assert [tuple(r) for r in rows] == [(1, 0), (2, 2)]
    # ein verspätetes Paket der alten Epoche ist kein neuer Fehler
    ing.events(events_payload(1, 5, boot_id=1))
    assert count(ing.con, "SELECT SUM(gap_seqs) FROM ingest_state") == 2


def test_rms_rows_with_partial_mask(ing: Ingest) -> None:
    """Nicht enthaltene Kanäle bleiben NULL; die Wiederholung legt keine Zeilen doppelt an."""
    m = proto.decode_rms(vector_bytes("rms_max512"))  # Maske 0xA5, 61 Zeitpunkte
    assert ing.rms(vector_bytes("rms_max512")).ack_seq == m.seq
    assert count(ing.con, "SELECT COUNT(*) FROM rms_1s") == 61
    last = ing.con.execute("SELECT * FROM rms_1s ORDER BY t_us DESC LIMIT 1").fetchone()
    assert last["t_us"] == m.t_last_us and last["c7"] == 65_535 and last["c1"] is None
    ing.rms(vector_bytes("rms_max512"))
    assert count(ing.con, "SELECT COUNT(*) FROM rms_1s") == 61


def raw_chunk(offset: int, count_: int, n: int = 480, raw_id: int = 9) -> proto.RawChunk:
    """Stück eines Rohdatenfensters mit einer Rampe, damit falsch abgelegte Werte auffallen."""
    return proto.RawChunk(1, 0x8E3A51C7, raw_id, 2, 0, n, 5_000_000, 8941.0, offset, count_,
                          [(offset + i) * 1000 - 200_000 for i in range(count_)])


def test_raw_window_in_chunks_with_resume(ing: Ingest) -> None:
    """Das Fenster wird lückenlos zusammengesetzt, auch bei falschem Anfang und Wiederholung."""
    ack = ing.raw(proto.encode_raw(raw_chunk(160, 160)))  # Stück vor dem Anfang: nicht speichern
    assert (ack.ack_seq, ack.next_offset) == (8, 0)
    for off in (0, 160, 160, 320):  # 160 doppelt: Wiederholung nach verlorener Antwort
        ack = ing.raw(proto.encode_raw(raw_chunk(off, 160)))
    assert (ack.ack_seq, ack.next_offset) == (9, 480)
    row = ing.con.execute("SELECT received, complete, data, fs_hz FROM raw.raw_windows").fetchone()
    assert row["received"] == 480 and row["complete"] == 1 and row["fs_hz"] is None
    expected = proto.raw_payload(raw_chunk(0, 480))
    assert row["data"] == expected
    ing.status(vector_bytes("status_hello"))  # bringt fdata_mhz = 4 000 000
    assert ing.con.execute("SELECT fs_hz FROM raw.raw_windows").fetchone()[0] == 4000.0


def test_raw_chunk_with_other_metadata_is_refused(ing: Ingest) -> None:
    """Ein Stück mit anderen Kopfdaten darf ein begonnenes Fenster nicht beschädigen."""
    ing.raw(proto.encode_raw(raw_chunk(0, 160)))
    bad = dataclasses.replace(raw_chunk(160, 160), t_first_us=1)
    with pytest.raises(proto.ProtoError):
        ing.raw(proto.encode_raw(bad))


def test_hello_fills_boot_and_calibration(ing: Ingest) -> None:
    """Ein spätes Hello ergänzt die schon angelegte Epoche um Version und Kalibrierung."""
    ing.events(events_payload(1, 1))  # Epoche zuerst ohne Hello angelegt
    ack = ing.status(vector_bytes("status_hello"))
    assert ack.ack_seq == 17
    boot = ing.con.execute("SELECT hello_seen, fw_version, filter_delay_us, cfg_ver FROM boots").fetchone()
    assert tuple(boot) == (1, "0.1.2", 409, 3)
    assert count(ing.con, "SELECT COUNT(*) FROM boot_channels") == 8
    assert count(ing.con, "SELECT cal_offset FROM boot_channels WHERE ch = 2") == 2267
    st = ing.con.execute("SELECT pwr_flags, fdata_mhz, cnt_tx_fail, rssi_dbm FROM status_log").fetchone()
    assert tuple(st) == (1, 4_000_000, 4, -71)


def test_ack_flags_and_cfg_ver(ing: Ingest) -> None:
    """Die Quittung fordert Status und Zeitabgleich nur an, solange beide fehlen."""
    ack = ing.events(events_payload(1, 1))
    assert ack.flags == proto.ACK_STATUS_REQUEST | proto.ACK_SYNC_NOW and ack.cfg_ver == 0
    ing.status(vector_bytes("status_regular"))
    with db.write_tx(ing.con):
        bp = db.ensure_boot(ing.con, 1, 0x8E3A51C7, ing.clock())
        ing.con.execute("INSERT INTO sync_exchanges (boot_pk, seq, t2_utc_ns) VALUES (?, 0, ?)", (bp, ing.clock()))
        ing.con.execute("INSERT INTO config_versions VALUES (5, 1, 0, x'a10005')")
    ack = ing.events(events_payload(2, 1))
    assert ack.flags == 0 and ack.cfg_ver == 5


def test_config_responses(ing: Ingest) -> None:
    """4.04 ohne, 2.05 mit neuerer und 2.03 bei schon bekannter Konfiguration."""
    assert ing.config(1, 0)[0] == aiocoap.NOT_FOUND
    payload = proto.encode_config(proto.Config(cfg_ver=2, op=proto.CfgOp(sync_interval_s=120)))
    with db.write_tx(ing.con):
        ing.con.execute("INSERT INTO config_versions VALUES (2, 1, 0, ?)", (payload,))
    assert ing.config(1, 1) == (aiocoap.CONTENT, payload)
    assert ing.config(1, 2)[0] == aiocoap.VALID


def test_bad_payload_and_locked_database(db_path: Path) -> None:
    """4.00 bei falschem Format, 5.03 bei gesperrter Datenbank, danach geht es normal weiter."""
    ing = Ingest(db.connect(db_path))
    # Ohne __init__: nur _handle wird gebraucht, kein Server.
    post = _Post.__new__(_Post)
    post.handler = ing.events
    assert post._handle(vector_bytes("events_err_version"), None)[0] == aiocoap.BAD_REQUEST
    ing.con.execute("PRAGMA busy_timeout = 50")
    blocker = db.connect(db_path)
    blocker.execute("BEGIN IMMEDIATE")
    try:
        assert post._handle(events_payload(1, 1), None)[0] == aiocoap.SERVICE_UNAVAILABLE
    finally:
        blocker.execute("ROLLBACK")
    assert post._handle(events_payload(1, 1), None)[0] == aiocoap.CHANGED


def test_coap_roundtrip(db_path: Path) -> None:
    """Dieselbe Logik über echtes CoAP: 2.04, 4.00 und 4.04 kommen beim Client an."""
    async def run() -> None:
        """Server und Client in derselben Ereignisschleife."""
        port = free_udp_port()
        server = Server(db_path)
        await server.start(LOOPBACK, port, "simplesocketserver")
        client = await aiocoap.Context.create_client_context(transports=["simple6"])
        host = f"[{LOOPBACK}]" if ":" in LOOPBACK else LOOPBACK
        try:
            resp = await client.request(aiocoap.Message(
                code=aiocoap.POST, uri=f"coap://{host}:{port}/e", payload=events_payload(1, 3))).response
            assert resp.code == aiocoap.CHANGED
            assert proto.decode_ack(resp.payload).ack_seq == 3
            resp = await client.request(aiocoap.Message(
                code=aiocoap.POST, uri=f"coap://{host}:{port}/s", payload=b"\x01\x04")).response
            assert resp.code == aiocoap.BAD_REQUEST
            resp = await client.request(aiocoap.Message(
                code=aiocoap.GET, uri=f"coap://{host}:{port}/c?u=1&v=0")).response
            assert resp.code == aiocoap.NOT_FOUND
            for query in ("v=0", "u=x", "u=99999999999999999999"):      # ohne oder mit unsinnigem u
                resp = await client.request(aiocoap.Message(
                    code=aiocoap.GET, uri=f"coap://{host}:{port}/c?{query}")).response
                assert resp.code == aiocoap.BAD_REQUEST
        finally:
            await client.shutdown()
            await server.stop()
        con = db.connect(db_path)
        assert count(con, "SELECT COUNT(*) FROM events") == 3

    asyncio.run(run())


def test_gap_before_first_number(ing: Ingest) -> None:
    """Eine neue Einheit zählt ab 1 (FORMAT.md 1.4): beginnt der Empfang bei 8, fehlen 7."""
    ing.events(events_payload(8, 2))
    assert tuple(ing.con.execute("SELECT last_seq, gap_count, gap_seqs FROM ingest_state").fetchone()) == (9, 1, 7)


def test_rms_packets_sharing_a_number(ing: Ingest) -> None:
    """Eine Reihe in drei Paketen gleicher Nummer: alle Zeilen da, keine Lücke, auch bei Wiederholung."""
    parts = [proto.encode_rms(proto.Rms(1, 7, 1, last * 1_000_000, 1000, 10, 0b11, list(range(20))))
             for last in (10, 20, 30)]
    for p in (*parts, parts[1]):
        assert ing.rms(p).ack_seq == 1
    ing.rms(proto.encode_rms(proto.Rms(1, 7, 2, 40_000_000, 1000, 10, 0b11, [0] * 20)))
    assert [r[0] for r in ing.con.execute("SELECT t_us FROM rms_1s ORDER BY t_us")] == \
        [k * 1_000_000 for k in range(1, 41)]
    assert tuple(ing.con.execute("SELECT last_seq, gap_seqs FROM ingest_state").fetchone()) == (2, 0)


@pytest.mark.parametrize("bad", [1 << 63, (1 << 64) - 1])
def test_impossible_times_are_refused(ing: Ingest, bad: int) -> None:
    """Zeiten, die SQLite nicht fasst, ergeben 4.00, nicht einen Fehler am Pi."""
    st = dataclasses.replace(proto.decode_status(vector_bytes("status_regular")), t_now_us=bad)
    ev = proto.Event(bad, 1, 0, 1, 0, 1, 0, 0, 0, 0, 0)
    for handler, payload in (
            (ing.events, proto.encode_events(proto.Events(1, 7, 1, 1, [ev]))),
            (ing.rms, proto.encode_rms(proto.Rms(1, 7, 1, bad, 1000, 1, 1, [0]))),
            (ing.raw, proto.encode_raw(dataclasses.replace(raw_chunk(0, 160), t_first_us=bad))),
            (ing.status, proto.encode_status(st))):
        post = _Post.__new__(_Post)
        post.handler = handler
        assert post._handle(payload, None)[0] == aiocoap.BAD_REQUEST
    assert count(ing.con, "SELECT COUNT(*) FROM boots") == 0


@pytest.mark.parametrize("lsb", [float("nan"), float("inf"), float("-inf")])
def test_raw_scale_must_be_finite(ing: Ingest, lsb: float) -> None:
    """Ein Fenster ohne brauchbaren Maßstab wird abgewiesen."""
    with pytest.raises(proto.ProtoError, match="lsb_na"):
        ing.raw(proto.encode_raw(dataclasses.replace(raw_chunk(0, 160), lsb_na=lsb)))


@pytest.mark.parametrize(("op", "status_min", "sync_min"), [
    (None, 25, 15),                                                              # nichts hinterlegt
    (proto.CfgOp(status_interval_s=60, sync_interval_s=60), 25, 15),             # nie unter den Mindestwerten
    (proto.CfgOp(status_interval_s=3600, sync_interval_s=1800), 150, 45)])       # 2,5 × 60 min, 1,5 × 30 min
def test_ack_flag_thresholds(ing: Ingest, op: proto.CfgOp | None, status_min: int, sync_min: int) -> None:
    """Die Flags kommen erst nach der Grenze und richten sich nach den hinterlegten Intervallen."""
    minute = 60 * 10**9
    with db.write_tx(ing.con):
        bp = db.ensure_boot(ing.con, 1, 7, T0)
        ing.con.execute("INSERT INTO sync_exchanges (boot_pk, seq, t2_utc_ns) VALUES (?, 0, ?)", (bp, T0))
        ing.con.execute("INSERT INTO status_log (boot_pk, seq, received_utc_ns) VALUES (?, 1, ?)", (bp, T0))
        if op is not None:
            ing.con.execute("INSERT INTO config_versions VALUES (1, 1, 0, ?)",
                            (proto.encode_config(proto.Config(1, op=op)),))
    assert SYNC_STALE_NS == 15 * minute
    for limit, flag in ((status_min, proto.ACK_STATUS_REQUEST), (sync_min, proto.ACK_SYNC_NOW)):
        assert not ing._ack(1, 1, T0 + limit * minute).flags & flag
        assert ing._ack(1, 1, T0 + limit * minute + 1).flags & flag


def test_ack_limits_follow_a_new_config(ing: Ingest) -> None:
    """Ein neuer Stand wirkt sofort, ein unlesbarer führt auf die Mindestwerte zurück."""
    def put(ver: int, payload: bytes) -> tuple[int, int]:
        """Legt einen Stand ab und liefert die Grenzen."""
        ing.con.execute("INSERT INTO config_versions VALUES (?, 1, 0, ?)", (ver, payload))
        return ing._stale_limits(1, ver)

    default = ing._stale_limits(1, None)
    long = proto.encode_config(proto.Config(1, op=proto.CfgOp(sync_interval_s=3600)))
    assert put(1, long) == (default[0], 5400 * 10**9)
    assert put(2, b"\xff") == default
