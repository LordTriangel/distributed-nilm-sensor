"""Ende-zu-Ende im Kleinen (T-NET-1/2, T-TIME-3): Simulator ↔ nilm-ingest + nilm-timed + nilm-proc.

Echter CoAP- und UDP-Verkehr auf der Loopback-Schnittstelle. Der Simulator
verliert Anfragen und Antworten, startet neu (neue boot_id), läuft offline
über (Ringüberlauf), und nilm-ingest wird mitten im Lauf neu gestartet.
Dazu: Konfiguration mit kleiner Nutzlast, Aufträge in der Quittung und zwei
Einheiten, die dasselbe Schalten sehen (gemeinsame Zeitbasis).
"""

from __future__ import annotations

import asyncio
import contextlib
import socket
import sqlite3
import threading
import time
from collections.abc import AsyncIterator, Iterator
from pathlib import Path

import aiocoap
import pytest
from conftest import LOOPBACK, free_udp_port
from nilm import db, ingest, proc, proto
from nilm.ingest import Server
from nilm.timed import TimeServer
from unit_sim import SimParams, UnitSim


@contextlib.contextmanager
def _timed(db_path: Path) -> Iterator[int]:
    """Lässt nilm-timed in einem Thread laufen und liefert seinen Port; am Ende ist alles geschrieben."""
    # Erst das Schema anlegen: öffnen zwei Dienste eine ganz neue Datei gleichzeitig, kann das
    # Umschalten auf WAL mit „database is locked“ scheitern. Darum geht es in diesen Tests nicht.
    db.connect(db_path).close()
    server = TimeServer(db_path, host=LOOPBACK, port=0, sync_check=lambda: True)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        yield server.port
    finally:
        server.shutdown()
        thread.join(5)


@contextlib.asynccontextmanager
async def _running(db_path: Path, *sims: UnitSim) -> AsyncIterator[None]:
    """nilm-ingest und die Einheiten starten; der Test erzeugt danach selbst Daten und ruft ``flush``."""
    server = Server(db_path)
    await server.start(LOOPBACK, sims[0].p.coap_port, "simplesocketserver")
    try:
        for sim in sims:
            await sim.start()
        yield
    finally:
        for sim in sims:
            await sim.stop()
        await server.stop()


def _push_config(con: sqlite3.Connection, cfg_ver: int, payload: bytes, unit_id: int = 1) -> None:
    """Kodierten Konfigurationsstand dort ablegen, wo nilm-ingest ihn sucht."""
    with db.write_tx(con):
        con.execute("INSERT INTO config_versions (cfg_ver, unit_id, created_utc_ns, payload) VALUES (?, ?, ?, ?)",
                    (cfg_ver, unit_id, time.time_ns(), payload))


async def _restart_ingest_once(server: list[Server], db_path: Path, port: int, after_events: int) -> None:
    """Startet nilm-ingest einmal neu, sobald ``after_events`` Events gespeichert sind.

    ``server`` ist eine einelementige Liste, damit der Aufrufer den neuen Server sieht.
    """
    con = db.connect(db_path)
    try:
        while con.execute("SELECT COUNT(*) FROM events").fetchone()[0] < after_events:
            await asyncio.sleep(0.02)
    finally:
        con.close()
    await server[0].stop()
    await asyncio.sleep(0.3)  # Einheit läuft in Zeitüberschreitungen und wiederholt
    server[0] = Server(db_path)
    await server[0].start(LOOPBACK, port, "simplesocketserver")


def test_simulated_unit_end_to_end(db_path: Path) -> None:
    """Trotz Verlusten, Neustarts und Ringüberlauf: vollständig, ohne Duplikate, richtige Zeiten."""
    coap_port = free_udp_port()
    params = SimParams(host=LOOPBACK, coap_port=coap_port, events=400, restarts=2,
                       offline_events=60, ring_events=40, loss_req=0.2, loss_resp=0.2, raw_every=40,
                       raw_samples=400, rms_every=100, sync_every=100, sync_gap_s=0.005, ack_timeout=0.1,
                       retry_delay=0.01, persist_every=3, seed=7)
    sim = UnitSim(params)

    async def run() -> None:
        """Lässt Server, Simulator und den Neustart nebeneinander laufen."""
        server = [Server(db_path)]
        await server[0].start(LOOPBACK, coap_port, "simplesocketserver")
        restart = asyncio.create_task(_restart_ingest_once(server, db_path, coap_port, after_events=150))
        try:
            await sim.run()
            await restart
        finally:
            await server[0].stop()

    with _timed(db_path) as params.sync_port:
        asyncio.run(run())
    st = sim.stats
    con = db.connect(db_path)

    # T-NET-1/2: alles da außer den im Ring verlorenen, keine Duplikate, Lücken gezählt
    got = {(r[0], r[1]) for r in con.execute("SELECT b.boot_id, e.seq FROM events e JOIN boots b USING (boot_pk)")}
    generated, dropped = set(st.generated), set(st.dropped)
    # offline entstehen 60 Events, das 61. vor dem ersten Senden; der Ring fasst 40
    assert len(dropped) == params.offline_events + 1 - params.ring_events
    assert {g for g in generated if g[1] not in dropped} <= got <= generated
    assert con.execute("SELECT COUNT(*) FROM events").fetchone()[0] == len(got)
    lost = con.execute("SELECT SUM(gap_seqs) FROM ingest_state WHERE kind = 1").fetchone()[0]
    assert lost == len(generated) - len(got)
    assert st.lost_req > 0 and st.lost_resp > 0 and st.rejected == 0

    # Epochen: drei boot_id, jede mit Hello; Bündel haben nie Epochen gemischt
    boots = {r[0]: r[1] for r in con.execute("SELECT boot_id, hello_seen FROM boots")}
    assert set(boots) == set(st.boots) and all(boots.values())
    t_by_seq = dict(con.execute("SELECT seq, t_start_us FROM events"))
    assert len(t_by_seq) == len(got)

    # RMS und Rohdatenfenster vollständig
    assert con.execute("SELECT COUNT(*) FROM rms_1s").fetchone()[0] == 30 * st.rms_entries
    raw = con.execute("SELECT COUNT(*), SUM(complete), SUM(received) FROM raw.raw_windows").fetchone()
    assert raw[0] == raw[1] == st.raw_windows > 0 and raw[2] == st.raw_windows * 400

    # Zeit: jede Epoche hat vollständige Austausche, Uhrmodell rechnet alle Events um
    full = con.execute("SELECT COUNT(DISTINCT boot_pk) FROM sync_exchanges WHERE t4_us IS NOT NULL").fetchone()[0]
    assert full == 3
    stats = proc.run_once(con)
    assert stats["boots_without_sync"] == 0
    assert con.execute("SELECT COUNT(*) FROM events WHERE t_start_utc_ns IS NULL").fetchone()[0] == 0
    # T-TIME im Kleinen: UTC aus Einheitenzeit + Uhrmodell gegen die Uhr beim Erzeugen des Events.
    # Auf der Loopback-Schnittstelle bleiben nur Laufzeit-Asymmetrie und Drift über wenige Sekunden.
    created = dict(zip(st.generated, st.created_utc_ns))
    errs = [abs(utc - created[(boot, seq)]) for boot, seq, utc in con.execute(
        "SELECT b.boot_id, e.seq, e.t_start_utc_ns FROM events e JOIN boots b USING (boot_pk)")]
    assert max(errs) < 5_000_000, f"größter Zeitfehler {max(errs) / 1e6:.2f} ms"


def test_config_with_small_payload(db_path: Path) -> None:
    """Einheit holt die Konfiguration, teilt ihre Pakete auf, und am Pi kommt alles genau einmal an.

    Der zweite Stand ist eine Teil-Konfiguration ohne ``max_payload``: die Einheit behält den alten Wert.
    """
    limit = 150                                  # RMS 7, Rohdaten 39 je Paket: beides geht nicht glatt auf
    sim = UnitSim(SimParams(host=LOOPBACK, coap_port=free_udp_port(), raw_samples=400, raw_every=10,
                            loss_req=0.1, loss_resp=0.1, sync_burst=2, sync_gap_s=0.005, ack_timeout=0.1,
                            retry_delay=0.005, seed=3))
    sent: list[tuple[str, int, int]] = []        # (Ressource, Länge, Stand der Einheit)
    post = sim.post

    async def spy(path: str, payload: bytes) -> proto.Ack | None:
        """Länge jeder Nachricht mitschreiben."""
        sent.append((path, len(payload), sim.cfg.cfg_ver))
        return await post(path, payload)

    sim.post = spy  # type: ignore[method-assign]
    rms: dict[int, list[int]] = {}               # Wahrheit: Zeit → Werte aller Kanäle
    windows: dict[int, bytes] = {}

    async def data(events: int) -> None:
        """Events, eine RMS-Reihe und Rohdatenfenster erzeugen, merken und senden."""
        for _ in range(events):
            sim.make_event()
        sim.make_rms()
        rms.update({t: list(v.values()) for t, v in sim.rms_queue[-1].rows()})
        windows.update({w.raw_id: b"".join(x.to_bytes(3, "little", signed=True) for x in w.samples)
                        for w in sim.raw_queue})
        await sim.flush()

    con = db.connect(db_path)

    async def run() -> None:
        """Erst Werkseinstellung, dann zwei Stände nacheinander."""
        async with _running(db_path, sim):
            await data(20)
            _push_config(con, 1, proto.encode_config(proto.Config(
                1, [proto.CfgChannel(2, cal_gain=1.5, thr_abs_ma=50)], op=proto.CfgOp(max_payload=limit))))
            await data(30)
            _push_config(con, 2, proto.encode_config(proto.Config(2, [proto.CfgChannel(3, cal_gain=0.5)])))
            await data(30)

    with _timed(db_path) as sim.p.sync_port:
        asyncio.run(run())

    assert (sim.cfg.cfg_ver, sim.cfg.op.max_payload, sim.stats.configs) == (2, limit, 2)
    assert max(n for path, n, ver in sent if ver == 0) > limit   # vorher größere Pakete
    small = {path: max(n for p, n, ver in sent if p == path and ver > 0) for path in "ersw"}
    assert all(n <= limit for n in small.values()) and set(small) == set("ersw")

    # Stand und Kalibrierung stehen im letzten Hello; Kanal 2 behält seinen Wert aus Stand 1
    kind, ver = con.execute("SELECT kind, cfg_ver FROM status_log ORDER BY seq DESC LIMIT 1").fetchone()
    assert (kind, ver) == (proto.STATUS_HELLO, 2)
    gains = dict(con.execute("SELECT ch, cal_gain FROM boot_channels"))
    assert (gains[1], gains[2], gains[3]) == (1.0, 1.5, 0.5)

    assert sim.stats.lost_req > 0 and sim.stats.lost_resp > 0 and sim.stats.rejected == sim.stats.bad_acks == 0
    assert [r[0] for r in con.execute("SELECT seq FROM events ORDER BY seq")] == list(range(1, 81))
    got = {r[0]: list(r)[1:] for r in con.execute("SELECT t_us, c0, c1, c2, c3, c4, c5, c6, c7 FROM rms_1s")}
    assert got == rms and len(rms) == 90
    raw = {r[0]: bytes(r[1]) for r in con.execute("SELECT raw_id, data FROM raw.raw_windows WHERE complete = 1")}
    assert raw == windows and len(raw) == 8
    assert con.execute("SELECT SUM(gap_seqs) FROM ingest_state").fetchone()[0] == 0


def test_refused_config_is_not_fetched_again(db_path: Path) -> None:
    """``max_payload`` unter der Länge eines Hello: Einheit bleibt beim alten Stand und fragt nur einmal."""
    sim = UnitSim(SimParams(host=LOOPBACK, coap_port=free_udp_port(), sync_every=0, raw_every=0))
    con = db.connect(db_path)
    # 150 (0x96) nachträglich durch 100 (0x64) ersetzen: der Kodierer lehnt zu kleine Werte selbst ab
    good = proto.encode_config(proto.Config(1, op=proto.CfgOp(max_payload=150)))
    _push_config(con, 1, good.replace(b"\x18\x96", b"\x18\x64"))
    gets = 0
    request = sim._request

    async def spy(code: aiocoap.Code, path: str, payload: bytes = b"") -> aiocoap.Message | None:
        """Anfragen nach der Konfiguration zählen."""
        nonlocal gets
        gets += code == aiocoap.GET
        return await request(code, path, payload)

    sim._request = spy  # type: ignore[method-assign]

    async def run() -> None:
        """Mehrere Quittungen, die alle Stand 1 nennen."""
        async with _running(db_path, sim):
            for _ in range(3):
                sim.make_event()
                await sim.flush()

    asyncio.run(run())
    assert gets == 1 and sim.cfg.cfg_ver == 0 and sim.stats.configs == 0


def test_ack_flags_are_followed(db_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    """„Status senden“ und „Zeitabgleich jetzt“ in der Quittung lösen beides noch im selben ``flush`` aus."""
    sim = UnitSim(SimParams(host=LOOPBACK, coap_port=free_udp_port(), sync_burst=2, sync_gap_s=0.05, raw_every=0))

    async def run() -> int:
        """Normaler Start, danach gelten Status und Zeitabgleich am Pi sofort als überfällig."""
        async with _running(db_path, sim):
            await sim.flush()
            requests = sim.stats.sync_requests
            monkeypatch.setattr(ingest, "STATUS_STALE_NS", -1)
            monkeypatch.setattr(ingest, "SYNC_STALE_NS", -1)
            sim.make_event()
            await sim.flush()
            return sim.stats.sync_requests - requests

    with _timed(db_path) as sim.p.sync_port:
        assert asyncio.run(run()) == 2           # eine Serie, nicht eine je Quittung
    kinds = [r[0] for r in db.connect(db_path).execute("SELECT kind FROM status_log ORDER BY seq")]
    assert kinds == [proto.STATUS_HELLO, proto.STATUS_REGULAR]


def test_no_sync_storm_without_time_service() -> None:
    """Antwortet kein Zeitdienst, folgt trotz „Zeitabgleich jetzt“ in jeder Quittung nur eine Serie."""
    sim = UnitSim(SimParams(host=LOOPBACK, sync_port=free_udp_port(), sync_burst=2, sync_gap_s=0.005, raw_every=0))

    async def fake(path: str, payload: bytes) -> proto.Ack:
        """Pi, der alles quittiert und immer einen Zeitabgleich verlangt."""
        seq = proto.decode_events(payload).last_seq if path == "e" else sim.next_seq[path] - 1
        return proto.Ack(seq, 0, proto.ACK_SYNC_NOW)

    async def run() -> None:
        """Fünf Events, jedes einzeln quittiert."""
        for _ in range(5):
            sim.make_event()
            await sim.flush()

    sim.post = fake  # type: ignore[method-assign]
    sim.reboot()
    asyncio.run(run())
    assert sim.stats.sync_requests == 2 and sim.stats.sync_answered == 0


def test_invalid_ack_is_retried_not_rejected() -> None:
    """Eine unlesbare oder falsche Quittung ist kein 4.00: die Einheit wiederholt, bis sie richtig ankommt."""
    sim = UnitSim(SimParams(retry_delay=0))
    answers = [b"\x01\x02"] * 4 + [proto.encode_ack(proto.Ack(6, 0, 0)), proto.encode_ack(proto.Ack(7, 0, 0))]

    async def fake(code: aiocoap.Code, path: str, payload: bytes = b"") -> aiocoap.Message:
        """Der Reihe nach vier unlesbare Quittungen, eine mit falscher Nummer, eine richtige."""
        return aiocoap.Message(code=aiocoap.CHANGED, payload=answers.pop(0))

    sim._request = fake  # type: ignore[method-assign]
    ack = asyncio.run(sim.exchange("e", b"", expect=7))
    assert ack is not None and ack.ack_seq == 7
    assert sim.stats.bad_acks == 5 and sim.stats.rejected == 0


def test_late_sync_answers_are_matched_by_seq() -> None:
    """Antworten, die später als die nächste Anfrage kommen, behalten ihr eigenes t4.

    Der Zeitdienst hier antwortet erst nach 50 ms, die Einheit fragt alle 16 bis 24 ms.
    """
    delay_us = 50_000
    seen: list[proto.SyncRequest] = []
    fam = socket.AF_INET6 if ":" in LOOPBACK else socket.AF_INET
    with socket.socket(fam, socket.SOCK_DGRAM) as srv:
        srv.bind((LOOPBACK, 0))

        def answer(req: proto.SyncRequest, addr: tuple) -> None:
            """Verspätete Antwort senden."""
            srv.sendto(proto.encode_sync_response(
                proto.SyncResponse(req.unit_id, req.boot_id, req.seq, req.t1_us, 0, 0)), addr)

        def serve() -> None:
            """Alle Pakete der zwei Serien annehmen (je 8 Anfragen und ein Nachtrag)."""
            while len(seen) < 18:
                data, addr = srv.recvfrom(64)
                seen.append(proto.decode_sync_request(data))
                if seen[-1].type == proto.SYNC_REQ:
                    threading.Timer(delay_us / 1e6, answer, (seen[-1], addr)).start()

        srv.settimeout(5)
        thread = threading.Thread(target=serve, daemon=True)
        thread.start()
        sim = UnitSim(SimParams(host=LOOPBACK, sync_port=srv.getsockname()[1], sync_gap_s=0.02))
        sim.reboot()
        for _ in range(2):
            sim._sync_burst_blocking()
        thread.join(5)
        time.sleep(2 * delay_us / 1e6)           # letzte Timer brauchen den Socket noch

    assert len(seen) == 18
    t1 = {r.seq: r.t1_us for r in seen if r.type == proto.SYNC_REQ}
    known = [r for r in seen if r.prev_seq != proto.SEQ_NONE]
    assert len({r.prev_seq for r in known}) >= 6
    # t4 passt zur eigenen Anfrage: nie kürzer als die Verzögerung; um eine verschoben fehlten ≥ 16 ms
    assert all(r.prev_t4_us - t1[r.prev_seq] >= delay_us - 1000 for r in known)
    # prev_seq bleibt über die Serien stehen (tsync.c): Serie 2 beginnt mit dem Nachtrag von Serie 1
    assert seen[8].type == proto.SYNC_FOLLOWUP and seen[9].seq == 8
    assert (seen[9].prev_seq, seen[9].prev_t4_us) == (seen[8].prev_seq, seen[8].prev_t4_us)


def test_sync_response_rules() -> None:
    """Doppelte, überholte, fremde und unlesbare Antworten zählen nicht, wie in ``tsync_response()``."""
    sim = UnitSim(SimParams())
    sim.reboot()
    sim.sync_seq = 5

    def rsp(seq: int, boot_id: int | None = None) -> bytes:
        """Antwort auf ``seq``, wahlweise aus einer anderen Epoche."""
        return proto.encode_sync_response(proto.SyncResponse(1, sim.boot_id if boot_id is None else boot_id, seq, 0, 0, 0))

    assert not sim._sync_response(b"\x02", 1)
    assert not sim._sync_response(rsp(5), 1)      # noch nicht gefragt
    assert not sim._sync_response(rsp(1, sim.boot_id ^ 1), 1)
    assert sim._sync_response(rsp(3), 100)
    assert not sim._sync_response(rsp(3), 200) and not sim._sync_response(rsp(2), 200)
    assert (sim.prev_seq, sim.prev_t4) == (3, 100)
    sim.reboot()
    assert sim.prev_seq == proto.SEQ_NONE         # neue Epoche


@pytest.mark.parametrize("speedup", [1, 100])
def test_two_units_share_one_time_base(db_path: Path, monkeypatch: pytest.MonkeyPatch, speedup: int) -> None:
    """Kernanforderung: dasselbe Schalten, gesehen von zwei Einheiten, liegt am Pi weit unter 100 ms auseinander.

    Drift +45 und −40 ppm (Größenordnung der Messung am XIAO). Mit ``speedup`` = 100 driften die Uhren
    hundertfach: 0,5 s zwischen zwei Serien entsprechen dann 50 s. Ohne Ratenkorrektur liefen die
    Einheiten dabei um 8,5 ms je Sekunde auseinander, der Test prüft also auch das Uhrmodell.

    Geprüft wird die Kette ab dem Zeitstempel der Einheit. Laufzeiten im Funknetz und der Detektor
    kommen auf der Hardware dazu.
    """
    if speedup > 1:
        monkeypatch.setattr(proc, "BURST_GAP_US", 250_000)   # Serien liegen hier enger als 5 s
    port = free_udp_port()
    units = [UnitSim(SimParams(unit_id=u, host=LOOPBACK, coap_port=port, drift_ppm=ppm * speedup, seed=u,
                               raw_every=0, sync_gap_s=0.005)) for u, ppm in ((1, 45.0), (2, -40.0))]

    async def run() -> None:
        """2,5 s lang alle 0,1 s ein gemeinsames Schalten, alle 0,5 s ein Zeitabgleich."""
        async with _running(db_path, *units):
            await asyncio.sleep(0.2)
            units[1].reboot()                    # anderer Nullpunkt der Uhr als Einheit 1
            for i in range(25):
                switched = time.monotonic_ns()
                for u in units:
                    u.make_event(switched)
                    u.sync_due |= i % 5 == 0
                await asyncio.gather(*(u.flush() for u in units))
                await asyncio.sleep(max(0.0, 0.1 - (time.monotonic_ns() - switched) / 1e9))
            for u in units:
                u.sync_due = True
            await asyncio.gather(*(u.flush() for u in units))

    with _timed(db_path) as sync_port:
        for u in units:
            u.p.sync_port = sync_port
        asyncio.run(run())

    con = db.connect(db_path)
    proc.run_once(con)
    rows = con.execute("SELECT a.t_start_us - b.t_start_us, a.t_start_utc_ns - b.t_start_utc_ns FROM events a "
                       "JOIN boots ba ON ba.boot_pk = a.boot_pk AND ba.unit_id = 1 "
                       "JOIN events b ON b.seq = a.seq "
                       "JOIN boots bb ON bb.boot_pk = b.boot_pk AND bb.unit_id = 2").fetchall()
    assert len(rows) == 25
    assert min(abs(r[0]) for r in rows) > 100_000           # die Einheitenuhren selbst passen nicht zusammen
    worst_ms = max(abs(r[1]) for r in rows) / 1e6
    print(f"größter Abstand {worst_ms:.3f} ms")
    # Gemessen auf der Loopback-Schnittstelle deutlich unter 1 ms; Reserve für einen ausgelasteten Rechner.
    assert worst_ms < 10
