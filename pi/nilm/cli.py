"""Kommandozeile ``nilm`` und die Einstiegspunkte der Dienste.

Gemeinsame Optionen hinter dem Unterbefehl: --db, --raw-db, -v.

    nilm initdb                      Datenbanken anlegen bzw. migrieren
    nilm ingest [--host --port]      CoAP-Server (Dienst nilm-ingest)
    nilm timed  [--host --port]      Zeitdienst (Dienst nilm-timed)
    nilm proc                        ein Durchlauf Uhrmodell/UTC und Aufbereitung (Timer nilm-proc)
    nilm units                       Einheiten mit letztem Kontakt und Status
    nilm status                      Warnungen, Zustand je Einheit, Kanalempfehlung
    nilm channels show|set …         Zuordnung Kanal → Abgang, Phase, Gerät (mit Gültigkeit)
    nilm export --from … --to … -o … Events oder Dauerreihe als CSV/Parquet
    nilm raw show UNIT RAW_ID        ein Rohdatenfenster als CSV
    nilm sync report [UNIT]          Güte des Zeitabgleichs je Epoche
    nilm channel measure|scan|recommend   Funkkanäle messen (nur messend, kein Umzug)
    nilm backup ZIEL                 stimmige Sicherung beider Datenbanken
    nilm config push UNIT DATEI      Änderung (JSON) mit dem letzten Stand zusammenführen und ablegen
"""

from __future__ import annotations

import argparse
import asyncio
import json
import logging
import os
import signal
import sqlite3
import statistics
import sys
from collections.abc import Sequence
from pathlib import Path
from typing import Any

from . import chan, config, db, export, monitor, prep

DEFAULT_DB = os.environ.get("NILM_DB", "/var/lib/nilm/nilm.db")  # Ort laut setup.sh


def _connect(args: argparse.Namespace) -> sqlite3.Connection:
    """Öffnet die Datenbanken aus ``--db`` und ``--raw-db``; legt sie bei Bedarf an."""
    return db.connect(args.db, args.raw_db)


def cmd_initdb(args: argparse.Namespace) -> int:
    """``nilm initdb``: legt die Datenbanken an oder bringt sie auf den neuesten Stand."""
    _connect(args).close()
    print(f"Schema-Version {db.SCHEMA_VERSION}: {args.db}, {args.raw_db or db.default_raw_path(args.db)}")
    return 0


def cmd_ingest(args: argparse.Namespace) -> int:
    """``nilm ingest``: betreibt den CoAP-Server, bis der Prozess beendet wird."""
    # Erst hier importieren: die übrigen Befehle sollen nicht auf aiocoap warten.
    from .ingest import serve

    asyncio.run(serve(args.db, args.raw_db, args.host, args.port, args.transport))
    return 0


def cmd_timed(args: argparse.Namespace) -> int:
    """``nilm timed``: betreibt den Zeitdienst, bis SIGTERM oder Strg+C kommt."""
    from .timed import TimeServer, kernel_clock_synchronised

    srv = TimeServer(args.db, args.raw_db, args.host, args.port,
                     sync_check=(lambda: True) if args.no_sync_check else kernel_clock_synchronised)
    # systemd beendet mit SIGTERM; so werden wartende Austausche vorher noch geschrieben.
    signal.signal(signal.SIGTERM, lambda *_: srv.shutdown())
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        srv.shutdown()
    return 0


def cmd_proc(args: argparse.Namespace) -> int:
    """``nilm proc``: ein Durchlauf von ``proc.run_once``, gibt dessen Zähler als JSON aus."""
    from .proc import run_once

    con = _connect(args)
    try:
        print(json.dumps(run_once(con)))
    finally:
        con.close()
    return 0


def cmd_units(args: argparse.Namespace) -> int:
    """``nilm units``: eine Zeile je Einheit mit Kontakt, Zählern und letztem Status."""
    con = _connect(args)
    # Zählt je Einheit über alle Epochen: Epochen, Events, Events ohne UTC-Zeit und verlorene Nummern; dazu
    # genau eine Zeile aus status_log, die zuletzt empfangene.
    rows = con.execute(
        "SELECT u.unit_id, u.last_seen_utc_ns, u.last_addr, "
        " (SELECT COUNT(*) FROM boots b WHERE b.unit_id = u.unit_id) AS boots, "
        " (SELECT COUNT(*) FROM events e JOIN boots b ON b.boot_pk = e.boot_pk WHERE b.unit_id = u.unit_id) AS events, "
        " (SELECT COUNT(*) FROM events e JOIN boots b ON b.boot_pk = e.boot_pk "
        "  WHERE b.unit_id = u.unit_id AND e.t_start_utc_ns IS NULL) AS no_time, "
        " (SELECT SUM(gap_seqs) FROM ingest_state i JOIN boots b ON b.boot_pk = i.boot_pk "
        "  WHERE b.unit_id = u.unit_id) AS lost, "
        " s.state, s.vbat_mv, s.soc_pct, s.pwr_flags "
        "FROM units u LEFT JOIN status_log s ON s.id = (SELECT s2.id FROM status_log s2 JOIN boots b "
        " ON b.boot_pk = s2.boot_pk WHERE b.unit_id = u.unit_id ORDER BY s2.received_utc_ns DESC LIMIT 1) "
        "ORDER BY u.unit_id").fetchall()
    con.close()
    print("unit  zuletzt_utc_ns        Epochen  Events  ohne_Zeit  fehlend  Zustand  VBAT_mV  SoC  pwr")
    for r in rows:
        print(f"{r['unit_id']:>4}  {r['last_seen_utc_ns'] or '-':>20}  {r['boots']:>7}  {r['events']:>6}  "
              f"{r['no_time']:>9}  {r['lost'] or 0:>7}  {r['state'] if r['state'] is not None else '-':>7}  "
              f"{r['vbat_mv'] or '-':>7}  {r['soc_pct'] if r['soc_pct'] not in (None, 255) else '-':>3}  "
              f"{r['pwr_flags'] if r['pwr_flags'] is not None else '-':>3}")
    return 0


def cmd_config_push(args: argparse.Namespace) -> int:
    """``nilm config push``: führt eine JSON-Datei mit dem letzten Stand zusammen und legt ihn ab.

    Args:
        args: ``unit``, ``file`` und ``replace``.

    Rückgabewert 1 mit einer Meldung, wenn die Datei unlesbar ist oder die Einheit die Konfiguration
    ablehnen würde; dann wird nichts gespeichert.
    """
    try:
        change = json.loads(Path(args.file).read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:  # ValueError: kein JSON oder kein UTF-8
        print(f"{args.file}: {exc}", file=sys.stderr)
        return 1
    con = _connect(args)
    try:
        cfg, payload = config.push(con, args.unit, change, args.replace)
    except config.ConfigError as exc:
        print(exc, file=sys.stderr)
        return 1
    finally:
        con.close()
    print(f"Einheit {args.unit}: cfg_ver {cfg.cfg_ver} ({len(payload)} Byte), wird mit der nächsten Quittung angekündigt")
    if gains := [str(c.ch) for c in cfg.channels if c.cal_gain is not None]:
        print(f"Hinweis: enthält cal_gain für Kanal {', '.join(gains)}; die Einheit übernimmt ihn als im aktuellen "
              "ADC-Modus kalibriert")
    return 0


def cmd_status(args: argparse.Namespace) -> int:
    """``nilm status``: zeigt Warnungen und den Zustand jeder Einheit.

    Rückgabewert 1, wenn Warnungen bestehen (für eigene Skripte). Je Einheit erscheinen letzter Neustart,
    Events ohne UTC-Zeit, Zustand, Speicher, Zähler und die letzten drei Lücken der vergangenen 7 Tage. Die
    Warnungen werden frisch bestimmt, nur ihr Beginn stammt aus ``alerts``.
    """
    con = _connect(args)
    now = db.now_ns()
    alerts = monitor.evaluate(con, now)
    since = {(r["unit_id"], r["kind"]): r["since_utc_ns"] for r in con.execute(
        "SELECT unit_id, kind, since_utc_ns FROM alerts WHERE cleared_utc_ns IS NULL")}
    print("Warnungen:" if alerts else "Keine Warnungen.")
    for a in alerts:
        t = since.get((a.unit_id, a.kind))
        print(f"  Einheit {a.unit_id}: {a.text}" + (f" (seit {_time(t)})" if t else ""))
    for u in con.execute("SELECT * FROM units ORDER BY unit_id").fetchall():
        print(f"\nEinheit {u['unit_id']} {u['name'] or ''} {u['location'] or ''}".rstrip()
              + f", letzter Kontakt {_time(u['last_seen_utc_ns'])}")
        boot = monitor.current_boot(con, u["unit_id"])
        if boot is not None:
            reason = con.execute("SELECT reset_reason FROM boots WHERE boot_pk = ?", (boot,)).fetchone()[0]
            print(f"  letzter Neustart {_time(monitor.boot_start(con, boot))}: {monitor.reset_text(reason)}")
        # Alle Epochen: die einer beendeten Epoche lösen keine Warnung mehr aus, fehlen aber im Export.
        n, old = con.execute(
            "SELECT COUNT(*), COALESCE(SUM(e.boot_pk IS NOT ?), 0) FROM events e JOIN boots b ON b.boot_pk = e.boot_pk "
            "WHERE b.unit_id = ? AND e.t_start_utc_ns IS NULL", (boot, u["unit_id"])).fetchone()
        if n:
            print(f"  Events ohne UTC-Zeit: {n}, davon {old} aus früheren Epochen")
        st = monitor.latest_status(con, u["unit_id"])
        if st is None:
            print("  noch kein Statuspaket")
            continue
        print(f"  {monitor.state_text(st['state'])}, Akku {_val(_known(st['soc_pct'], 255), '%')} ({_val(st['vbat_mv'], 'mV')}), "
              f"Funk {_val(_known(st['rssi_dbm'], 127), 'dBm')}, Platine {_val(st['temp_c'], '°C')}")
        print(f"  Speicher: Events {_val(st['fill_ev_pct'], '%')}, RMS {_val(st['fill_rms_pct'], '%')}, "
              f"Rohdaten {_val(st['fill_raw_pct'], '%')}")
        print(f"  Zähler: Sendefehler {_val(st['cnt_tx_fail'])}, MAC-Wiederholungen {_val(st['cnt_mac_retry'])}, "
              f"Kanal belegt {_val(st['cnt_cca_fail'])}, CRC {_val(st['cnt_crc'])}, "
              f"verlorene Blöcke {_val(st['cnt_lost_blocks'])}, überschrieben {_val(st['cnt_overflow'])}")
        last = prep.last_rms(con, u["unit_id"])
        for g in con.execute("SELECT * FROM measurement_gaps WHERE unit_id = ? AND to_utc_ns > ? "
                             "ORDER BY from_utc_ns DESC LIMIT 3", (u["unit_id"], now - 7 * 86400 * 10**9)):
            # Hinter dem letzten Wert liegt nur die andauernde Lücke; ihr Ende ist der letzte Lauf von nilm-proc.
            end = "dauert an" if last is not None and g["to_utc_ns"] > last else f"bis {_time(g['to_utc_ns'])}"
            print(f"  keine Messung ab {_time(g['from_utc_ns'])}, {end}: {g['reason']}")
    last = con.execute("SELECT MAX(ts_utc_ns) FROM channel_scans").fetchone()[0]
    if last:
        print(f"\nLetzte Kanalmessung {_time(last)}, Auswertung mit: nilm channel recommend")
    con.close()
    return 1 if alerts else 0


def _time(ns: int | None) -> str:
    """ns seit 1970 → ``JJJJ-MM-TT hh:mm:ss UTC``, None als Gedankenstrich."""
    return "–" if ns is None else (export.iso(ns) or "")[:19].replace("T", " ") + " UTC"


def _val(v: Any, unit: str = "") -> str:
    """Wert mit Einheit für die Ausgabe, None als Gedankenstrich."""
    return "–" if v is None else f"{v} {unit}".rstrip()


def _known(v: int | None, unknown: int) -> int | None:
    """None statt des Werts, der im Paket „unbekannt“ bedeutet (FORMAT.md 6: SoC 255, RSSI 127)."""
    return None if v == unknown else v


# Spalten von channels, die man auf der Kommandozeile setzen kann.
CHANNEL_FIELDS = ("label", "phase", "device", "three_phase", "ct_type", "burden_ohm", "idle_ma", "enabled")


def cmd_channels_show(args: argparse.Namespace) -> int:
    """``nilm channels show``: alle Zuordnungen mit Beginn ihrer Gültigkeit, wahlweise einer Einheit."""
    con = _connect(args)
    for r in con.execute("SELECT * FROM channels WHERE (? IS NULL OR unit_id = ?) "
                         "ORDER BY unit_id, ch, valid_from_utc_ns", (args.unit, args.unit)):
        print(f"Einheit {r['unit_id']} Kanal {r['ch']} ab {_time(r['valid_from_utc_ns'])}: "
              + ", ".join(f"{f}={r[f]}" for f in CHANNEL_FIELDS if r[f] is not None))
    con.close()
    return 0


def cmd_channels_set(args: argparse.Namespace) -> int:
    """Neue Zeile ab --from; nicht genannte Angaben gelten von der vorherigen Zuordnung weiter.

    Args:
        args: ``unit``, ``ch``, ``since`` (ISO-Zeit, ``anfang`` oder None für jetzt) und die Felder aus
            ``CHANNEL_FIELDS``.

    Legt die Einheit an, falls sie noch unbekannt ist: so lässt sich die Zuordnung vor dem ersten
    Kontakt eintragen. Danach läuft die Aufbereitung ab diesem Zeitpunkt neu.
    """
    con = _connect(args)
    start = 0 if args.since == "anfang" else export.parse_time(args.since) if args.since else db.now_ns()
    try:
        with db.write_tx(con):
            con.execute("INSERT OR IGNORE INTO units (unit_id) VALUES (?)", (args.unit,))
            old = con.execute("SELECT * FROM channels WHERE unit_id = ? AND ch = ? AND valid_from_utc_ns <= ? "
                              "ORDER BY valid_from_utc_ns DESC LIMIT 1", (args.unit, args.ch, start)).fetchone()
            row = dict(old) if old is not None else {}
            row |= {f: getattr(args, f) for f in CHANNEL_FIELDS if getattr(args, f) is not None}
            row |= {"unit_id": args.unit, "ch": args.ch, "valid_from_utc_ns": start}
            con.execute(f"INSERT OR REPLACE INTO channels ({', '.join(row)}) VALUES ({', '.join('?' * len(row))})",
                        tuple(row.values()))
        # Ruhestrom und Gerät wirken auf Ein/Aus und Phasengruppen, auch rückwirkend
        prep.run(con, {args.unit: start}, db.now_ns())
    finally:
        con.close()
    print(f"Einheit {args.unit} Kanal {args.ch}: Zuordnung gilt ab {_time(start) if start else 'Anfang'}")
    return 0


def cmd_export(args: argparse.Namespace) -> int:
    """``nilm export``: schreibt die Events und mit ``--rms`` die Dauerreihe in Dateien."""
    con = _connect(args)
    try:
        t0, t1 = export.parse_time(args.since), export.parse_time(args.until)
        out = Path(args.output)
        n = export.write(out, args.format, export.EVENT_COLUMNS, export.events(con, t0, t1))
        print(f"{n} Events: {out}")
        if args.rms:
            path = out.with_name(f"{out.stem}_rms{out.suffix}")
            print(f"{export.write(path, args.format, export.RMS_COLUMNS, export.rms(con, t0, t1))} RMS-Zeilen: {path}")
        # Ohne UTC-Zeit bleibt nur die Empfangszeit, um Events dem Zeitraum zuzuordnen.
        missing = con.execute("SELECT COUNT(*) FROM events WHERE t_start_utc_ns IS NULL AND received_utc_ns "
                              "BETWEEN ? AND ?", (t0, t1)).fetchone()[0]
        if missing:
            print(f"Hinweis: {missing} Events aus diesem Zeitraum haben noch keine UTC-Zeit und fehlen im Export")
    finally:
        con.close()
    return 0


def cmd_raw_show(args: argparse.Namespace) -> int:
    """``nilm raw show``: gibt ein Rohdatenfenster als CSV aus; Rückgabewert 1, wenn es fehlt."""
    con = _connect(args)
    found = export.raw_window(con, args.unit, args.raw_id)
    con.close()
    if found is None:
        print("dieses Rohdatenfenster gibt es nicht", file=sys.stderr)
        return 1
    r, ma = found
    print(f"# Einheit {args.unit}, Kanal {r['ch']}, {r['received']} von {r['n_samples']} Werten, "
          f"Event {export.iso(r['t_start_utc_ns']) or 'ohne UTC-Zeit'}, Abtastrate {_val(r['fs_hz'], 'Hz')}")
    # t = 0 ist der Beginn des Events, ohne Event der erste Wert; ohne Abtastrate nur der Index
    t0 = (r["t_first_us"] - r["t_start_us"]) / 1000 if r["t_start_us"] is not None else 0.0
    print("t_ms,i_ma" if r["fs_hz"] else "index,i_ma")
    for i, v in enumerate(ma):
        print(f"{t0 + i * 1000 / r['fs_hz']:.4f},{v:.2f}" if r["fs_hz"] else f"{i},{v:.2f}")
    return 0


def cmd_sync_report(args: argparse.Namespace) -> int:
    """``nilm sync report``: Güte des Zeitabgleichs, eine Zeile je Epoche.

    Ausgegeben werden Zahl der Serien, verwendete Austausche, kleinste und mittlere Laufzeit, Drift der
    Einheitenuhr, Reststreuung, mittlere Unsicherheit der Events (Median) und Events ohne UTC-Zeit.
    """
    con = _connect(args)
    print("Einheit  Epoche  Serien  verwendet  RTT_min_ms  RTT_med_ms  Drift_ppm  Rest_µs  Unsich_med_µs  ohne_Zeit")
    for b in con.execute("SELECT boot_pk, unit_id FROM boots WHERE ? IS NULL OR unit_id = ? "
                         "ORDER BY unit_id, first_seen_utc_ns", (args.unit, args.unit)).fetchall():
        pk = b["boot_pk"]
        s = con.execute("SELECT COUNT(DISTINCT burst), SUM(used), MIN(rtt_us) FROM sync_exchanges "
                        "WHERE boot_pk = ? AND t4_us IS NOT NULL", (pk,)).fetchone()
        rtt = [r[0] for r in con.execute("SELECT rtt_us FROM sync_exchanges WHERE boot_pk = ? AND used = 1", (pk,))]
        # Abschnitte mit nur einem Stützpunkt tragen die Nennrate, sie würden die Drift verfälschen.
        seg = con.execute("SELECT AVG(rate_ppb), AVG(resid_rms_us) FROM clock_segments WHERE boot_pk = ? "
                          "AND n_points >= 2", (pk,)).fetchone()
        unc = [r[0] for r in con.execute("SELECT t_unc_us FROM events WHERE boot_pk = ? AND t_unc_us IS NOT NULL", (pk,))]
        none = con.execute("SELECT COUNT(*) FROM events WHERE boot_pk = ? AND t_start_utc_ns IS NULL", (pk,)).fetchone()[0]

        def num(v: float | None, scale: float = 1.0, digits: int = 0) -> str:
            """Zahl skaliert und gerundet als Text, None als Gedankenstrich."""
            return "–" if v is None else f"{v * scale:.{digits}f}"

        # rate_ppb korrigiert die Einheitenuhr; ihre eigene Abweichung hat das umgekehrte Vorzeichen
        print(f"{b['unit_id']:>7}  {pk:>6}  {s[0]:>6}  {s[1] or 0:>9}  {num(s[2], 1e-3, 1):>10}  "
              f"{num(statistics.median(rtt) if rtt else None, 1e-3, 1):>10}  {num(seg[0], -1e-3, 2):>9}  "
              f"{num(seg[1]):>7}  {num(statistics.median(unc) if unc else None):>13}  {none:>9}")
    con.close()
    return 0


def cmd_channel_measure(args: argparse.Namespace) -> int:
    """``nilm channel measure`` und Dienst ``nilm-chan``: misst einmal und gibt die Empfehlung aus."""
    con = _connect(args)
    try:
        for note in chan.measure(con, chan.OtCtl()):
            print(f"Hinweis: {note}")
        return _print_channels(con)
    except chan.OtError as exc:
        print(exc, file=sys.stderr)
        return 1
    finally:
        con.close()


def cmd_channel_recommend(args: argparse.Namespace) -> int:
    """``nilm channel recommend``: Empfehlung aus den gespeicherten Messungen, ohne neu zu messen."""
    con = _connect(args)
    try:
        return _print_channels(con)
    except chan.OtError as exc:
        print(exc, file=sys.stderr)
        return 1
    finally:
        con.close()


def _print_channels(con: sqlite3.Connection) -> int:
    """Gibt die letzte Messung je Kanal und die Empfehlung aus; ``*`` markiert den aktuellen Kanal."""
    current, mask = chan.network(chan.OtCtl())
    ts = con.execute("SELECT MAX(ts_utc_ns) FROM channel_scans WHERE method != 'erststart'").fetchone()[0]
    if ts:
        rssi, occ = chan.worst_by_channel(con, ts)
        print(f"Messung {_time(ts)}, schlechtester Wert über alle Messorte:")
        for c in chan.CHANNELS:
            print(f"  {c}{'*' if c == current else ' '} {_val(rssi.get(c), 'dBm'):>9}  "
                  + (f"{occ[c]:5.1f} % belegt" if c in occ else "    –")
                  + ("" if mask >> c & 1 else "   nicht in der ChannelMask"))
    print(chan.recommend(con, current, mask)[1])
    return 0


def cmd_channel_scan(args: argparse.Namespace) -> int:
    """Vor dem Bilden des Netzes (Plan 6.6 Punkt 1): alle Kanäle an der Zentrale, der ruhigste zuerst.

    Speichert die Höchstwerte als ``erststart`` in ``channel_scans``; ``recommend`` übergeht sie.
    """
    con = _connect(args)
    try:
        with chan.exclusive():
            seen = chan.scan_local(chan.OtCtl(), args.rounds, 0.0)
        if not seen:
            raise chan.OtError("der Scan lieferte keine Werte")
        chan.save(con, db.now_ns(), "zentrale", "erststart", rssi={c: max(v) for c, v in seen.items()})
    except chan.OtError as exc:
        print(exc, file=sys.stderr)
        return 1
    finally:
        con.close()
    order = chan.best_first_start(seen)
    for c in order:
        print(f"  Kanal {c}: höchstens {max(seen[c])} dBm, 90 % unter {chan.p90(seen[c])} dBm")
    print(f"Empfehlung vor „dataset init new“: danach ot-ctl dataset channel {order[0]}")
    return 0


def cmd_backup(args: argparse.Namespace) -> int:
    """``nilm backup``: sichert beide Datenbanken und gibt die neuen Dateien aus."""
    from .backup import backup

    sources = [Path(args.db), Path(args.raw_db) if args.raw_db else db.default_raw_path(args.db)]
    for p in backup(sources, Path(args.target), args.keep):
        print(p)
    return 0


def build_parser() -> argparse.ArgumentParser:
    """Baut den Parser; jeder Unterbefehl setzt mit ``fn`` die Funktion, die ihn ausführt."""
    # --db, --raw-db und -v stehen als gemeinsamer Elternparser hinter jedem Unterbefehl.
    common = argparse.ArgumentParser(add_help=False)
    common.add_argument("--db", default=DEFAULT_DB, help=f"nilm.db (Standard {DEFAULT_DB}, Umgebung NILM_DB)")
    common.add_argument("--raw-db", default=None, help="raw.db (Standard: neben nilm.db)")
    common.add_argument("-v", "--verbose", action="store_true")
    p = argparse.ArgumentParser(prog="nilm", description="Empfangseinheit des NILM-Messsystems")
    sub = p.add_subparsers(dest="cmd", required=True)

    def add(name: str, help_text: str, sp: Any = sub) -> argparse.ArgumentParser:
        """Legt einen Unterbefehl mit den gemeinsamen Optionen an."""
        return sp.add_parser(name, help=help_text, parents=[common])

    add("initdb", "Datenbanken anlegen/migrieren").set_defaults(fn=cmd_initdb)

    s = add("ingest", "CoAP-Server für die Messdaten")
    s.add_argument("--host", default="::", help="Bindeadresse, auf dem Pi die ML-EID auf wpan0")
    s.add_argument("--port", type=int, default=5683)
    s.add_argument("--transport", default="udp6", help="aiocoap-Transport (udp6; simplesocketserver ohne IPv6)")
    s.set_defaults(fn=cmd_ingest)

    s = add("timed", "Zeitdienst UDP 5690")
    s.add_argument("--host", default="::")
    s.add_argument("--port", type=int, default=5690)
    s.add_argument("--no-sync-check", action="store_true", help="auch ohne synchrone Uhr antworten (nur Labor)")
    s.set_defaults(fn=cmd_timed)

    add("proc", "Uhrmodell und UTC-Umrechnung, ein Durchlauf").set_defaults(fn=cmd_proc)
    add("units", "Einheiten und letzter Status").set_defaults(fn=cmd_units)

    c = sub.add_parser("config", help="Konfiguration der Einheiten")
    csub = c.add_subparsers(dest="config_cmd", required=True)
    s = add("push", "Änderung für eine Einheit ablegen, zusammengeführt mit dem letzten Stand", csub)
    s.add_argument("unit", type=int)
    s.add_argument("file", help="JSON, z. B. {\"op\": {\"sync_interval_s\": 120}}")
    s.add_argument("--replace", action="store_true",
                   help="neu beginnen: nur die Werte aus der Datei, ohne den letzten Stand")
    s.set_defaults(fn=cmd_config_push)

    add("status", "Warnungen und Zustand der Einheiten").set_defaults(fn=cmd_status)

    s = add("export", "Events (und Dauerreihe) für die Auswertung")
    s.add_argument("--from", dest="since", required=True, help="ISO-Zeit, ohne Zeitzone gilt UTC")
    s.add_argument("--to", dest="until", required=True)
    s.add_argument("--format", choices=("csv", "parquet"), default="csv")
    s.add_argument("--rms", action="store_true", help="zusätzlich die Dauerreihe, Datei <name>_rms")
    s.add_argument("-o", "--output", required=True)
    s.set_defaults(fn=cmd_export)

    s = add("backup", "nilm.db und raw.db sichern")
    s.add_argument("target", help="Zielordner, am besten auf einem anderen Datenträger")
    s.add_argument("--keep", type=_positive, default=14, help="Zahl der behaltenen Stände je Datenbank")
    s.set_defaults(fn=cmd_backup)

    def group(name: str, help_text: str) -> Any:
        """Legt eine Gruppe an, unter der weitere Unterbefehle hängen, z. B. ``nilm raw …``."""
        return sub.add_parser(name, help=help_text).add_subparsers(dest=f"{name}_cmd", required=True)

    g = group("channels", "Zuordnung der Messkanäle")
    s = add("show", "Zuordnungen mit Gültigkeit", g)
    s.add_argument("unit", type=int, nargs="?")
    s.set_defaults(fn=cmd_channels_show)
    s = add("set", "Zuordnung ab einem Zeitpunkt", g)
    s.add_argument("unit", type=int)
    s.add_argument("ch", type=int, choices=range(8))
    s.add_argument("--from", dest="since", help="ISO-Zeit oder „anfang“; ohne Angabe ab jetzt")
    s.add_argument("--label", help="Abgang")
    s.add_argument("--phase", choices=("L1", "L2", "L3", "?"))
    s.add_argument("--device", help="Gerät")
    s.add_argument("--three-phase", type=int, choices=(0, 1), help="1: Kanal gehört zu einem mehrphasigen Gerät")
    s.add_argument("--ct-type")
    s.add_argument("--burden-ohm", type=float)
    s.add_argument("--idle-ma", type=int, help="Ruhestrom, darunter gilt der Verbraucher als aus")
    s.add_argument("--enabled", type=int, choices=(0, 1))
    s.set_defaults(fn=cmd_channels_set)

    g = group("raw", "Rohdatenfenster")
    s = add("show", "ein Fenster als CSV ausgeben", g)
    s.add_argument("unit", type=int)
    s.add_argument("raw_id", type=int)
    s.set_defaults(fn=cmd_raw_show)

    g = group("sync", "Zeitabgleich")
    s = add("report", "Laufzeiten, Drift und Unsicherheit je Epoche", g)
    s.add_argument("unit", type=int, nargs="?")
    s.set_defaults(fn=cmd_sync_report)

    g = group("channel", "Funkkanäle (nur messend)")
    add("measure", "eine Auswertung an Zentrale und Routern", g).set_defaults(fn=cmd_channel_measure)
    add("recommend", "letzte Messung und Empfehlung", g).set_defaults(fn=cmd_channel_recommend)
    s = add("scan", "vor dem Bilden des Netzes: ruhigsten Kanal suchen", g)
    s.add_argument("--rounds", type=_positive, default=10)
    s.set_defaults(fn=cmd_channel_scan)
    return p


def _positive(text: str) -> int:
    """argparse-Typ für ganze Zahlen ab 1."""
    if (n := int(text)) < 1:
        raise argparse.ArgumentTypeError("muss mindestens 1 sein")
    return n


def main(argv: Sequence[str] | None = None) -> int:
    """Einstieg der Kommandozeile.

    Args:
        argv: Argumente ohne Programmname; None nimmt ``sys.argv``.

    Returns:
        Rückgabewert des Prozesses, 0 = in Ordnung.
    """
    args = build_parser().parse_args(argv)
    logging.basicConfig(level=logging.DEBUG if args.verbose else logging.INFO,
                        format="%(asctime)s %(name)s %(levelname)s %(message)s")
    return int(args.fn(args))


def main_ingest() -> int:
    """Einstieg ``nilm-ingest``: wie ``nilm ingest`` (systemd-Dienst)."""
    return main(["ingest", *sys.argv[1:]])


def main_timed() -> int:
    """Einstieg ``nilm-timed``: wie ``nilm timed`` (systemd-Dienst)."""
    return main(["timed", *sys.argv[1:]])


def main_proc() -> int:
    """Einstieg ``nilm-proc``: wie ``nilm proc`` (systemd-Timer)."""
    return main(["proc", *sys.argv[1:]])


def main_chan() -> int:
    """Einstieg ``nilm-chan``: wie ``nilm channel measure`` (systemd-Timer)."""
    return main(["channel", "measure", *sys.argv[1:]])


if __name__ == "__main__":
    sys.exit(main())
