#!/usr/bin/env python3
"""Gegenstelle der Mesh-Testknoten auf dem Pi (nur Standardbibliothek).

UDP 5690: Zeitdienst nach Plan 8.3 (t2 aus dem Kernel, t3 direkt vor dem Senden).
UDP 5691: Ereignisse und Herzschläge, beide werden quittiert (Herzschläge wiederholt die Einheit nie).
Alles wird als CSV in das Ausgabeverzeichnis geschrieben.

Aufruf: sudo python3 mt_server.py /home/pi/meshtest/run1 [--drop 0.0]

--drop: Anteil der Ereignisse, deren Quittung ausbleibt (0 bis 1). Sie werden trotzdem
geschrieben und in ev.csv mit DROP markiert; so lässt sich die Wiederholung der Einheit prüfen.
Paketformate und Pakettypen: firmware/meshtest/src/main.c (T_*, PROTO_VER 1).
"""
import os
import random
import select
import socket
import struct
import sys
import time

SO_TIMESTAMPNS = 35  # Linux-Wert, fehlt im Modul socket
out_dir = sys.argv[1] if len(sys.argv) > 1 else "."
drop = float(sys.argv[sys.argv.index("--drop") + 1]) if "--drop" in sys.argv else 0.0
os.makedirs(out_dir, exist_ok=True)


def sock(port):
    """UDP-Socket (IPv6, alle Adressen) mit Empfangszeitstempeln des Kernels öffnen.

    Args:
        port: UDP-Port.

    Returns:
        Gebundener Socket.
    """
    s = socket.socket(socket.AF_INET6, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.setsockopt(socket.SOL_SOCKET, SO_TIMESTAMPNS, 1)
    s.bind(("::", port))
    return s


def recv(s):
    """Ein Paket mit seiner Empfangszeit lesen.

    Args:
        s: Socket aus sock().

    Returns:
        (Nutzlast, Absender, Empfangszeit in ns seit 1970). Die Zeit stammt aus dem Kernel, damit die
        Wartezeit bis zum Lesen nicht eingeht; ohne Zeitstempel gilt die Zeit nach dem Lesen.
    """
    data, anc, _, addr = s.recvmsg(2048, 256)
    t = time.time_ns()
    for lvl, typ, val in anc:
        if lvl == socket.SOL_SOCKET and typ == SO_TIMESTAMPNS:
            sec, nsec = struct.unpack("ll", val[:16])
            t = sec * 1_000_000_000 + nsec
    return data, addr, t


# Anhängen und zeilenweise schreiben: bei einem Abbruch geht höchstens die laufende Zeile verloren.
f_sync = open(os.path.join(out_dir, "sync.csv"), "a", buffering=1)
f_ev = open(os.path.join(out_dir, "ev.csv"), "a", buffering=1)
f_hb = open(os.path.join(out_dir, "hb.csv"), "a", buffering=1)
if f_sync.tell() == 0:
    f_sync.write("type,unit,boot,seq,prev_seq,t1_us,prev_t4_us,t2_ns,t3_ns,src\n")
if f_ev.tell() == 0:
    f_ev.write("t_rx_ns,unit,boot,seq,t_ev_us,evsrc,level,trig,attempt,queue,t_send_us,src\n")
if f_hb.tell() == 0:
    f_hb.write("t_rx_ns,unit,boot,seq,t_us,role,sleepy,rloc16,parent,rssi_avg,rssi_last,"
               "detach,parentchg,last_outage_ms,ev_retx,ev_failed,tx_err,ev_dropped,src,marker,mac_tx,mac_retry,mac_cca,mac_abort\n")

s_sync = sock(5690)
s_data = sock(5691)
print("mt_server läuft, Ausgabe nach", out_dir, flush=True)

while True:
    r, _, _ = select.select([s_sync, s_data], [], [])
    for s in r:
        data, addr, t_rx = recv(s)
        if len(data) < 8 or data[0] != 1:
            continue
        typ = data[1]
        unit, boot = struct.unpack_from("<HI", data, 2)
        # Zeitabgleich: 1 = Anfrage, 3 = Nachtrag (liefert nur t4, keine Antwort)
        if s is s_sync and typ in (1, 3) and len(data) >= 28:
            seq, prev_seq, t1, prev_t4 = struct.unpack_from("<HHQQ", data, 8)
            t3 = 0
            if typ == 1:
                rsp = bytearray(struct.pack("<BBHIHHQQQ", 1, 2, unit, boot, seq, 0, t1, t_rx, 0))
                t3 = time.time_ns()  # so spät wie möglich, dann an seine Stelle im fertigen Paket
                struct.pack_into("<Q", rsp, 28, t3)
                s.sendto(rsp, addr)
            f_sync.write(f"{typ},{unit},{boot},{seq},{prev_seq},{t1},{prev_t4},{t_rx},{t3},{addr[0]}\n")
        # Ereignis, Quittung = Typ 11
        elif s is s_data and typ == 10 and len(data) >= 36:
            seq, t_ev, evsrc, level, trig, attempt, queue, _, t_send = struct.unpack_from(
                "<IQBBHBBHQ", data, 8)
            dropped = drop > 0 and random.random() < drop
            f_ev.write(f"{t_rx},{unit},{boot},{seq},{t_ev},{evsrc},{level},{trig},{attempt},"
                       f"{queue},{t_send},{addr[0]}{',DROP' if dropped else ''}\n")
            if not dropped:
                s.sendto(struct.pack("<BBHII", 1, 11, unit, boot, seq), addr)
        # Herzschlag, Quittung = Typ 13
        elif s is s_data and typ == 12 and len(data) >= 44:
            (seq, t_us, role, sleepy, rloc, parent, ra, rl, det, pchg, outage,
             retx, failed, txerr, dropped) = struct.unpack_from("<IQBBHHbbHHIHHHH", data, 8)
            # Marker und MAC-Zähler kamen später dazu; ältere Firmware sendet kürzere Pakete
            marker = struct.unpack_from("<H", data, 44)[0] if len(data) >= 46 else 0
            mac = struct.unpack_from("<HHHH", data, 46) if len(data) >= 54 else ("", "", "", "")
            f_hb.write(f"{t_rx},{unit},{boot},{seq},{t_us},{role},{sleepy},{rloc:04x},{parent:04x},"
                       f"{ra},{rl},{det},{pchg},{outage},{retx},{failed},{txerr},{dropped},{addr[0]},{marker},"
                       f"{mac[0]},{mac[1]},{mac[2]},{mac[3]}\n")
            s.sendto(struct.pack("<BBHII", 1, 13, unit, boot, seq), addr)
