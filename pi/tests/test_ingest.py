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
from nilm.ingest import Ingest, Server, _Post

T0 = 1_798_200_000_000_000_000


class FakeClock:
    def __init__(self) -> None:
        self.t = T0

    def __call__(self) -> int:
        self.t += 1_000_000
        return self.t


@pytest.fixture
def ing(db_path: Path) -> Ingest:
    return Ingest(db.connect(db_path), clock=FakeClock())


def events_payload(first_seq: int, count: int, boot_id: int = 0x8E3A51C7) -> bytes:
    evs = [proto.Event(1000 * (first_seq + i), 50, i % 8, 1, 0, 1, 10, 500, 600, 900, 0) for i in range(count)]
    return proto.encode_events(proto.Events(1, boot_id, first_seq, count, evs))


def count(con: sqlite3.Connection, sql: str, *args: object) -> int:
    return int(con.execute(sql, args).fetchone()[0])


def test_events_written_and_acked_with_last_seq(ing: Ingest) -> None:
    ack = ing.events(vector_bytes("events_max"), "fd00::5")
    assert ack.ack_seq == 101 + 14
    rows = ing.con.execute("SELECT seq, ch, i_post_ma, raw_id FROM events ORDER BY seq").fetchall()
    assert [r["seq"] for r in rows] == list(range(101, 116))
    assert rows[0]["raw_id"] == 500 and rows[1]["raw_id"] is None  # 0 = keines → NULL
    boot = ing.con.execute("SELECT hello_seen FROM boots").fetchone()
    assert boot["hello_seen"] == 0  # automatisch angelegt
    assert ing.con.execute("SELECT last_addr FROM units").fetchone()[0] == "fd00::5"


def test_repeated_packet_is_idempotent(ing: Ingest) -> None:
    first = ing.events(events_payload(1, 4))
    again = ing.events(events_payload(1, 4))
    assert first.ack_seq == again.ack_seq == 4
    assert count(ing.con, "SELECT COUNT(*) FROM events") == 4
    assert count(ing.con, "SELECT gap_count FROM ingest_state") == 0


def test_gap_counted_and_last_seq_still_acked(ing: Ingest) -> None:
    ing.events(events_payload(1, 2))
    ack = ing.events(events_payload(10, 3))  # 3…9 durch Ringüberlauf verloren
    assert ack.ack_seq == 12
    st = ing.con.execute("SELECT last_seq, gap_count, gap_seqs FROM ingest_state WHERE kind = 1").fetchone()
    assert tuple(st) == (12, 1, 7)


def test_gap_detected_across_boot_ids(ing: Ingest) -> None:
    ing.events(events_payload(1, 5, boot_id=1))
    ing.events(events_payload(8, 2, boot_id=2))  # seq zählt über Neustarts weiter, 6 und 7 fehlen
    rows = ing.con.execute("SELECT b.boot_id, s.gap_seqs FROM ingest_state s JOIN boots b USING (boot_pk) "
                           "ORDER BY b.boot_id").fetchall()
    assert [tuple(r) for r in rows] == [(1, 0), (2, 2)]
    # ein verspätetes Paket der alten Epoche ist kein neuer Fehler
    ing.events(events_payload(1, 5, boot_id=1))
    assert count(ing.con, "SELECT SUM(gap_seqs) FROM ingest_state") == 2


def test_rms_rows_with_partial_mask(ing: Ingest) -> None:
    m = proto.decode_rms(vector_bytes("rms_max512"))  # Maske 0xA5, 61 Zeitpunkte
    assert ing.rms(vector_bytes("rms_max512")).ack_seq == m.seq
    assert count(ing.con, "SELECT COUNT(*) FROM rms_1s") == 61
    last = ing.con.execute("SELECT * FROM rms_1s ORDER BY t_us DESC LIMIT 1").fetchone()
    assert last["t_us"] == m.t_last_us and last["c7"] == 65_535 and last["c1"] is None
    ing.rms(vector_bytes("rms_max512"))
    assert count(ing.con, "SELECT COUNT(*) FROM rms_1s") == 61


def raw_chunk(offset: int, count_: int, n: int = 480, raw_id: int = 9) -> proto.RawChunk:
    return proto.RawChunk(1, 0x8E3A51C7, raw_id, 2, 0, n, 5_000_000, 8941.0, offset, count_,
                          [(offset + i) * 1000 - 200_000 for i in range(count_)])


def test_raw_window_in_chunks_with_resume(ing: Ingest) -> None:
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
    ing.raw(proto.encode_raw(raw_chunk(0, 160)))
    bad = dataclasses.replace(raw_chunk(160, 160), t_first_us=1)
    with pytest.raises(proto.ProtoError):
        ing.raw(proto.encode_raw(bad))


def test_hello_fills_boot_and_calibration(ing: Ingest) -> None:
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
    assert ing.config(1, 0)[0] == aiocoap.NOT_FOUND
    payload = proto.encode_config(proto.Config(cfg_ver=2, op=proto.CfgOp(sync_interval_s=120)))
    with db.write_tx(ing.con):
        ing.con.execute("INSERT INTO config_versions VALUES (2, 1, 0, ?)", (payload,))
    assert ing.config(1, 1) == (aiocoap.CONTENT, payload)
    assert ing.config(1, 2)[0] == aiocoap.VALID


def test_bad_payload_and_locked_database(db_path: Path) -> None:
    ing = Ingest(db.connect(db_path))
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
    async def run() -> None:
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
        finally:
            await client.shutdown()
            await server.stop()
        con = db.connect(db_path)
        assert count(con, "SELECT COUNT(*) FROM events") == 3

    asyncio.run(run())
