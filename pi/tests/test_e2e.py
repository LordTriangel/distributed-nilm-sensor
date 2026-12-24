"""Ende-zu-Ende im Kleinen (T-NET-1/2, T-TIME-3): Simulator ↔ nilm-ingest + nilm-timed + nilm-proc.

Echter CoAP- und UDP-Verkehr auf der Loopback-Schnittstelle. Der Simulator
verliert Anfragen und Antworten, startet neu (neue boot_id), läuft offline
über (Ringüberlauf), und nilm-ingest wird mitten im Lauf neu gestartet.
"""

from __future__ import annotations

import asyncio
import threading
from pathlib import Path

from conftest import LOOPBACK, free_udp_port
from nilm import db, proc
from nilm.ingest import Server
from nilm.timed import TimeServer
from unit_sim import SimParams, UnitSim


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
    coap_port, sync_port = free_udp_port(), free_udp_port()
    timed = TimeServer(db_path, host=LOOPBACK, port=sync_port, sync_check=lambda: True)
    t_timed = threading.Thread(target=timed.serve_forever, daemon=True)
    t_timed.start()
    params = SimParams(host=LOOPBACK, coap_port=coap_port, sync_port=timed.port, events=400, restarts=2,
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

    asyncio.run(run())
    timed.shutdown()
    t_timed.join(5)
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
    assert con.execute("SELECT COUNT(*) FROM rms_1s").fetchone()[0] == 30 * st.rms_packets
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
