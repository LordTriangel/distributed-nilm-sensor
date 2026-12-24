"""nilm-timed: Zeitdienst auf UDP 5690, Protokoll Version 2 (Softwareplan 8.3, FORMAT.md 8).

Kleinster möglicher Pfad je Anfrage:
1. t2 = Empfangszeit aus dem Kernel (SO_TIMESTAMPNS, CLOCK_REALTIME).
2. Antworten nur, wenn die Uhr des Pi synchron ist (chrony, über adjtimex).
3. t3 unmittelbar vor sendto.
4. Erst danach geht der Austausch in eine Warteschlange; ein eigener
   Schreib-Thread schreibt gesammelt in sync_exchanges. Eine gesperrte
   Datenbank verzögert so nie eine Antwort.

Nachträge (type 3) und das t4 in jeder Anfrage ergänzen die Zeile des
vorigen Austauschs.
"""

from __future__ import annotations

import ctypes
import logging
import queue
import socket
import sqlite3
import struct
import threading
import time
from collections.abc import Callable
from dataclasses import dataclass
from pathlib import Path
from typing import Any

from . import db, proto

log = logging.getLogger("nilm.timed")

SO_TIMESTAMPNS = getattr(socket, "SO_TIMESTAMPNS", 35)  # Linux, asm-generic/socket.h
_TIMESPEC = struct.Struct("@qq")  # struct timespec auf 64-bit-Linux (Pi OS 64 bit)
_TIME_ERROR = 5  # Rückgabe von adjtimex, solange die Uhr als nicht synchron gilt (STA_UNSYNC)


def kernel_clock_synchronised() -> bool:
    """True, wenn der Kernel die Uhr als synchron führt (chrony setzt das mit rtcsync/Kernel-PLL).

    adjtimex mit modes = 0 liest nur und braucht keine Rechte. Liefert der Aufruf
    TIME_ERROR, ist STA_UNSYNC gesetzt: chrony hat noch keine gültige Quelle.

    Returns:
        False auch dann, wenn es ``adjtimex`` auf dem System nicht gibt: lieber keine Antwort als eine
        falsche Zeit.
    """
    try:
        libc = ctypes.CDLL(None, use_errno=True)
        buf = ctypes.create_string_buffer(512)  # größer als struct timex; modes = 0 am Anfang
        state = libc.adjtimex(buf)
    except (OSError, AttributeError):
        return False
    return state not in (-1, _TIME_ERROR)


@dataclass(frozen=True)
class Exchange:
    """Ein empfangenes Paket auf dem Weg vom Empfangs- zum Schreib-Thread."""

    req: proto.SyncRequest  # Anfrage oder Nachtrag, wie dekodiert
    t2_utc_ns: int  # Empfangszeit am Pi, ns UTC
    t3_utc_ns: int | None  # None bei Nachtrag (type 3)
    addr: str  # Quelladresse der Einheit


class TimeServer:
    """Zeitdienst mit zwei Threads: Empfang samt Antwort und getrennt davon das Schreiben.

    ``answered``, ``refused`` und ``invalid`` zählen beantwortete, wegen nicht synchroner Uhr
    abgelehnte und unlesbare Anfragen.
    """

    def __init__(self, db_path: str | Path, raw_path: str | Path | None = None, host: str = "::",
                 port: int = 5690, sync_check: Callable[[], bool] = kernel_clock_synchronised,
                 clock: Callable[[], int] = time.time_ns) -> None:
        """Öffnet und bindet den UDP-Socket; die Threads starten erst mit ``serve_forever``.

        Args:
            db_path: Pfad von nilm.db.
            raw_path: Pfad von raw.db; ohne Angabe neben nilm.db.
            host: Bindeadresse, auf dem Pi die ML-EID.
            port: UDP-Port; 0 wählt einen freien, der dann in ``self.port`` steht.
            sync_check: sagt, ob die Uhr des Pi als synchron gilt; austauschbar für Tests.
            clock: Uhr für t3 in ns UTC; austauschbar für Tests.
        """
        self.db_path, self.raw_path = db_path, raw_path
        self.sync_check = sync_check
        self.clock = clock
        family = socket.getaddrinfo(host, port, type=socket.SOCK_DGRAM)[0][0]
        self.sock = socket.socket(family, socket.SOCK_DGRAM)
        # Der Kernel stempelt jedes Paket beim Eintreffen. Die Wartezeit, bis dieser Prozess an die Reihe
        # kommt, steckt damit nicht in t2.
        self.sock.setsockopt(socket.SOL_SOCKET, SO_TIMESTAMPNS, 1)
        self.sock.bind((host, port))
        self.sock.settimeout(0.2)  # nur für das Beenden; eine Anfrage wird sofort gelesen
        self.port = self.sock.getsockname()[1]
        self._queue: queue.Queue[Exchange | None] = queue.Queue()
        self._stop = threading.Event()
        self._writer = threading.Thread(target=self._write_loop, name="nilm-timed-db", daemon=True)
        self.answered = self.refused = self.invalid = 0

    def _recv(self) -> tuple[bytes, tuple[Any, ...], int]:
        """Liest ein Paket samt Empfangszeit.

        Returns:
            (Nutzlast, Absender, t2 in ns UTC).

        Raises:
            TimeoutError: 0,2 s lang kein Paket.
        """
        data, anc, _, addr = self.sock.recvmsg(128, socket.CMSG_SPACE(_TIMESPEC.size))
        for level, typ, val in anc:
            if level == socket.SOL_SOCKET and typ == SO_TIMESTAMPNS and len(val) >= _TIMESPEC.size:
                sec, nsec = _TIMESPEC.unpack_from(val)
                return data, addr, sec * 1_000_000_000 + nsec
        return data, addr, self.clock()  # ohne Kernel-Zeitstempel (anderes OS): sofort nach dem Empfang

    def handle(self, data: bytes, addr: tuple[Any, ...], t2: int) -> None:
        """Beantwortet ein Paket und reiht es danach zum Schreiben ein (Empfangs-Thread).

        Args:
            data: empfangene Bytes.
            addr: Absender, Ziel der Antwort.
            t2: Empfangszeit in ns UTC.

        Unlesbare Pakete, Pakete mit unmöglichen Einheitenzeiten und Anfragen bei nicht synchroner Uhr
        bleiben ohne Antwort und werden nur gezählt. Auf einen Nachtrag (type 3) wird nie geantwortet.
        """
        try:
            req = proto.decode_sync_request(data)
            _check_times(req)
        except proto.ProtoError as exc:
            self.invalid += 1
            log.debug("ungültige Anfrage von %s: %s", addr[0], exc)
            return
        t3 = None
        if req.type == proto.SYNC_REQ:
            if not self.sync_check():
                self.refused += 1
                return
            # Antwort mit t3 = 0 vorbereiten und t3 erst als letzten Schritt an Offset 28 eintragen: so liegt
            # zwischen Zeitstempel und sendto keine Rechenzeit für das Kodieren.
            rsp = bytearray(proto.encode_sync_response(
                proto.SyncResponse(req.unit_id, req.boot_id, req.seq, req.t1_us, t2, 0)))
            t3 = self.clock()
            struct.pack_into("<Q", rsp, 28, t3)
            self.sock.sendto(rsp, addr)
            self.answered += 1
        self._queue.put(Exchange(req, t2, t3, addr[0]))

    def serve_forever(self) -> None:
        """Empfängt, bis ``shutdown`` gerufen wird, und schreibt dann noch alle wartenden Austausche.

        Raises:
            RuntimeError: Der Schreib-Thread ist ausgefallen. Der Dienst endet dann, damit systemd ihn neu
                startet; weiter zu antworten, ohne zu speichern, bliebe unbemerkt.
        """
        self._writer.start()
        log.info("nilm-timed hört auf Port %d", self.port)
        try:
            while not self._stop.is_set():
                if not self._writer.is_alive():
                    raise RuntimeError("Schreib-Thread ausgefallen, siehe Log")
                try:
                    data, addr, t2 = self._recv()
                except TimeoutError:
                    continue
                self.handle(data, addr, t2)
        finally:
            self.sock.close()
            # None ist das Ende-Zeichen für den Schreib-Thread; join wartet, bis die Warteschlange leer ist.
            self._queue.put(None)
            self._writer.join()

    def shutdown(self) -> None:
        """Bittet ``serve_forever`` um das Ende; wirkt nach spätestens 0,2 s, aus jedem Thread aufrufbar."""
        self._stop.set()

    # ------------------------------------------------------------ Schreib-Thread
    def _write_loop(self) -> None:
        """Schreib-Thread: nimmt alles Wartende auf einmal und schreibt es in einer Transaktion.

        Eigene Datenbankverbindung, weil ``sqlite3`` eine Verbindung an ihren Thread bindet.
        """
        # Legt ein anderer Dienst die Datenbank gerade erst an, scheitert der Wechsel in den WAL-Modus trotz
        # busy_timeout mit „database is locked“. Nach fünf Versuchen endet der Thread und mit ihm der Dienst.
        for left in reversed(range(5)):
            try:
                con = db.connect(self.db_path, self.raw_path)
                break
            except sqlite3.OperationalError:
                if not left:
                    raise
                time.sleep(0.5)
        try:
            while True:
                # Auf den ersten Eintrag warten, dann alles mitnehmen, was inzwischen da ist: war die
                # Datenbank länger gesperrt, geht der Rückstand in einer Transaktion hinaus.
                batch = [self._queue.get()]
                while not self._queue.empty():
                    batch.append(self._queue.get_nowait())
                items = [x for x in batch if x is not None]
                if items:
                    self._write(con, items)
                if len(items) < len(batch):
                    return
        finally:
            con.close()

    def _write(self, con: sqlite3.Connection, items: list[Exchange]) -> None:
        """Schreibt die Austausche und wiederholt das, bis die Datenbank es annimmt (Schreib-Thread).

        Args:
            con: Verbindung des Schreib-Threads.
            items: Austausche in der Reihenfolge ihres Eintreffens.

        Lässt sich ein einzelner Austausch nicht speichern, wird nur dieser verworfen.
        """
        while True:
            try:
                with db.write_tx(con):
                    for x in items:
                        write_exchange(con, x)
                return
            except sqlite3.OperationalError:  # gesperrt länger als busy_timeout: nichts verlieren
                log.exception("Schreiben in sync_exchanges fehlgeschlagen, neuer Versuch in 1 s")
                time.sleep(1)
            except Exception:  # Fehler in den Daten: Wiederholen hilft nicht, der Thread muss weiterlaufen
                if len(items) == 1:
                    log.exception("Austausch verworfen: %s", items[0])
                    return
                # Die Transaktion ist zurückgerollt. Einzeln schreiben, damit nur der fehlerhafte fehlt.
                for x in items:
                    self._write(con, [x])
                return


def _check_times(req: proto.SyncRequest) -> None:
    """Prüft die Einheitenzeiten, die gespeichert würden (Grenze ``db.T_US_MAX``).

    Der Codec lässt den ganzen u64-Bereich zu (FORMAT.md 8), die Datenbank nicht.

    Raises:
        proto.ProtoError: ``range``.
    """
    if (req.type == proto.SYNC_REQ and req.t1_us > db.T_US_MAX) or \
            (req.prev_seq != proto.SEQ_NONE and req.prev_t4_us > db.T_US_MAX):
        raise proto.ProtoError("range", f"t1 = {req.t1_us} µs, prev_t4 = {req.prev_t4_us} µs")


def write_exchange(con: sqlite3.Connection, x: Exchange) -> None:
    """Ein Austausch in sync_exchanges (innerhalb einer Schreibtransaktion).

    Eine Anfrage legt die Zeile mit t1, t2, t3 an. Jedes Paket mit ``prev_seq`` trägt außerdem t4 beim
    vorigen Austausch nach. Beide Anweisungen sind Upserts, weil die Pakete in beliebiger Reihenfolge
    ankommen oder fehlen können.

    Args:
        con: Verbindung mit offener Schreibtransaktion.
        x: Austausch aus der Warteschlange.
    """
    r = x.req
    boot_pk = db.ensure_boot(con, r.unit_id, r.boot_id, x.t2_utc_ns, x.addr)
    if r.type == proto.SYNC_REQ:
        con.execute(
            "INSERT INTO sync_exchanges (boot_pk, seq, t1_us, t2_utc_ns, t3_utc_ns) VALUES (?, ?, ?, ?, ?) "
            "ON CONFLICT (boot_pk, seq) DO UPDATE SET t1_us = excluded.t1_us, "
            "t2_utc_ns = excluded.t2_utc_ns, t3_utc_ns = excluded.t3_utc_ns",
            (boot_pk, r.seq, r.t1_us, x.t2_utc_ns, x.t3_utc_ns))
    if r.prev_seq != proto.SEQ_NONE:
        con.execute(
            "INSERT INTO sync_exchanges (boot_pk, seq, t4_us) VALUES (?, ?, ?) "
            "ON CONFLICT (boot_pk, seq) DO UPDATE SET t4_us = excluded.t4_us",
            (boot_pk, r.prev_seq, r.prev_t4_us))
