"""nilm-timed: Antwort mit Kernel-Zeitstempel, erst antworten dann schreiben, Prüfung der Uhr."""

from __future__ import annotations

import socket
import threading
import time
from collections.abc import Iterator
from pathlib import Path

import pytest
from conftest import LOOPBACK, vector_bytes
from nilm import db, proto
from nilm.timed import Exchange, TimeServer, kernel_clock_synchronised

FAKE_T3 = 42  # auffälliger Wert: so ist erkennbar, welche Zeit aus der eingesetzten Uhr stammt


class Running:
    """Laufender ``TimeServer`` in einem Thread mit passendem UDP-Client."""

    def __init__(self, db_path: Path, synced: bool) -> None:
        """Startet den Server auf einem freien Port; ``synced`` ist zur Laufzeit umschaltbar."""
        self.synced = synced
        self.srv = TimeServer(db_path, host=LOOPBACK, port=0, sync_check=lambda: self.synced,
                              clock=lambda: FAKE_T3)
        self.thread = threading.Thread(target=self.srv.serve_forever, daemon=True)
        self.thread.start()
        fam = socket.AF_INET6 if ":" in LOOPBACK else socket.AF_INET
        self.client = socket.socket(fam, socket.SOCK_DGRAM)
        self.client.settimeout(1.0)
        self.addr = (LOOPBACK, self.srv.port)

    def ask(self, req: proto.SyncRequest) -> proto.SyncResponse | None:
        """Schickt eine Anfrage; None beim Nachtrag oder wenn 1 s lang keine Antwort kommt."""
        self.client.sendto(proto.encode_sync_request(req), self.addr)
        if req.type != proto.SYNC_REQ:
            return None
        try:
            return proto.decode_sync_response(self.client.recv(64))
        except TimeoutError:
            return None

    def stop(self) -> None:
        """Beendet Client und Server; danach sind alle Austausche geschrieben."""
        self.client.close()
        self.srv.shutdown()
        self.thread.join(5)


@pytest.fixture
def server(db_path: Path) -> Iterator[Running]:
    """Server mit synchroner Uhr, am Ende des Tests beendet."""
    r = Running(db_path, synced=True)
    yield r
    r.stop()


def req(seq: int, prev_seq: int = proto.SEQ_NONE, t1: int = 0, prev_t4: int = 0,
        typ: int = proto.SYNC_REQ) -> proto.SyncRequest:
    """Anfrage der Einheit 4 mit kurzen Vorgaben."""
    return proto.SyncRequest(typ, 4, 0xABCD0001, seq, prev_seq, t1, prev_t4)


def test_answer_uses_kernel_receive_time_and_writes_afterwards(server: Running, db_path: Path) -> None:
    """t2 kommt aus dem Kernel, t4 wird mit Folgepaket und Nachtrag ergänzt."""
    before = time.time_ns()
    rsp = server.ask(req(0, t1=1_000))
    assert rsp is not None
    assert (rsp.unit_id, rsp.boot_id, rsp.seq, rsp.t1_us) == (4, 0xABCD0001, 0, 1_000)
    # t2 kommt aus dem Kernel (SO_TIMESTAMPNS), nicht aus der eingesetzten Uhr; t3 aus der Uhr
    assert before <= rsp.t2_utc_ns <= time.time_ns() and rsp.t3_utc_ns == FAKE_T3
    assert server.ask(req(1, prev_seq=0, t1=2_000, prev_t4=1_500)) is not None
    server.ask(req(0, prev_seq=1, prev_t4=2_600, typ=proto.SYNC_FOLLOWUP))
    server.stop()
    con = db.connect(db_path)
    rows = con.execute("SELECT seq, t1_us, t3_utc_ns, t4_us, rtt_us FROM sync_exchanges ORDER BY seq").fetchall()
    assert [tuple(r)[:4] for r in rows] == [(0, 1_000, FAKE_T3, 1_500), (1, 2_000, FAKE_T3, 2_600)]
    assert con.execute("SELECT hello_seen FROM boots").fetchone()[0] == 0  # Epoche automatisch angelegt
    assert server.srv.answered == 2


def test_no_answer_while_clock_unsynchronised(db_path: Path) -> None:
    """Ohne synchrone Uhr keine Antwort und keine Zeile, danach ohne Neustart wieder beides."""
    r = Running(db_path, synced=False)
    try:
        assert r.ask(req(0, t1=5)) is None
        r.synced = True
        assert r.ask(req(1, t1=6)) is not None
    finally:
        r.stop()
    con = db.connect(db_path)
    assert [x[0] for x in con.execute("SELECT seq FROM sync_exchanges")] == [1]
    assert r.srv.refused == 1


def test_invalid_and_old_version_ignored(server: Running) -> None:
    """Pakete der Version 1 bleiben unbeantwortet und werden gezählt."""
    server.client.sendto(vector_bytes("sync_req_err_v1"), server.addr)
    with pytest.raises(TimeoutError):
        server.client.recv(64)
    assert server.srv.invalid == 1


def test_kernel_clock_check_runs() -> None:
    """Der Aufruf von adjtimex stürzt nicht ab; das Ergebnis hängt vom Rechner ab."""
    assert isinstance(kernel_clock_synchronised(), bool)


def test_impossible_times_are_dropped(server: Running, db_path: Path) -> None:
    """Zeiten, die SQLite nicht fasst, werden nicht beantwortet; der Dienst speichert danach weiter."""
    for bad in (req(0, t1=1 << 63), req(1, prev_seq=0, t1=1, prev_t4=(1 << 64) - 1)):
        server.client.sendto(proto.encode_sync_request(bad), server.addr)
    # Beim Nachtrag zählt t1 nicht, ohne prev_seq auch t4 nicht (FORMAT.md 8).
    assert server.ask(req(2, t1=7, prev_t4=1 << 63)) is not None
    server.ask(req(0, prev_seq=2, t1=1 << 63, prev_t4=9, typ=proto.SYNC_FOLLOWUP))
    server.stop()
    con = db.connect(db_path)
    assert [tuple(r) for r in con.execute("SELECT seq, t1_us, t4_us FROM sync_exchanges")] == [(2, 7, 9)]
    assert server.srv.invalid == 2


def test_writer_survives_a_bad_row(db_path: Path) -> None:
    """Ein nicht speicherbarer Austausch kostet nur sich selbst, nicht die übrigen im selben Stoß."""
    items = [Exchange(req(seq, t1=t1), 1, 2, "x") for seq, t1 in ((0, 5), (1, 1 << 63), (2, 6))]
    con = db.connect(db_path)
    server = Running(db_path, synced=True)
    server.srv._write(con, items)
    server.srv._queue.put(items[1])            # und im laufenden Thread
    assert server.ask(req(3, t1=8)) is not None
    server.stop()
    assert [r[0] for r in con.execute("SELECT seq FROM sync_exchanges ORDER BY seq")] == [0, 2, 3]


def test_service_ends_when_writer_is_dead(tmp_path: Path) -> None:
    """Ohne Schreib-Thread darf der Dienst nicht weiter antworten; systemd startet ihn neu."""
    srv = TimeServer(tmp_path / "fehlt" / "nilm.db", host=LOOPBACK, port=0, sync_check=lambda: True)
    srv._write_loop = lambda: None  # type: ignore[method-assign]
    srv._writer = threading.Thread(target=srv._write_loop)
    with pytest.raises(RuntimeError, match="Schreib-Thread"):
        srv.serve_forever()
