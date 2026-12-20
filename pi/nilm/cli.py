"""Kommandozeile ``nilm`` und die Einstiegspunkte der Dienste.

Gemeinsame Optionen hinter dem Unterbefehl: --db, --raw-db, -v.

    nilm initdb                      Datenbanken anlegen bzw. migrieren
    nilm ingest [--host --port]      CoAP-Server (Dienst nilm-ingest)
    nilm timed  [--host --port]      Zeitdienst (Dienst nilm-timed)
    nilm proc                        ein Durchlauf Uhrmodell/UTC (Timer nilm-proc)
    nilm units                       Einheiten mit letztem Kontakt und Status
    nilm config push UNIT DATEI      Konfiguration (JSON) als neuen cfg_ver ablegen
"""

from __future__ import annotations

import argparse
import asyncio
import json
import logging
import os
import signal
import sqlite3
import sys
from collections.abc import Sequence
from pathlib import Path
from typing import Any

from . import db, proto

DEFAULT_DB = os.environ.get("NILM_DB", "/var/lib/nilm/nilm.db")


def _connect(args: argparse.Namespace) -> sqlite3.Connection:
    return db.connect(args.db, args.raw_db)


def cmd_initdb(args: argparse.Namespace) -> int:
    _connect(args).close()
    print(f"Schema-Version {db.SCHEMA_VERSION}: {args.db}, {args.raw_db or db.default_raw_path(args.db)}")
    return 0


def cmd_ingest(args: argparse.Namespace) -> int:
    from .ingest import serve

    asyncio.run(serve(args.db, args.raw_db, args.host, args.port, args.transport))
    return 0


def cmd_timed(args: argparse.Namespace) -> int:
    from .timed import TimeServer, kernel_clock_synchronised

    srv = TimeServer(args.db, args.raw_db, args.host, args.port,
                     sync_check=(lambda: True) if args.no_sync_check else kernel_clock_synchronised)
    signal.signal(signal.SIGTERM, lambda *_: srv.shutdown())
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        srv.shutdown()
    return 0


def cmd_proc(args: argparse.Namespace) -> int:
    from .proc import run_once

    con = _connect(args)
    try:
        print(json.dumps(run_once(con)))
    finally:
        con.close()
    return 0


def cmd_units(args: argparse.Namespace) -> int:
    con = _connect(args)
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
              f"{r['vbat_mv'] or '-':>7}  {r['soc_pct'] if r['soc_pct'] is not None else '-':>3}  "
              f"{r['pwr_flags'] if r['pwr_flags'] is not None else '-':>3}")
    return 0


def cmd_config_push(args: argparse.Namespace) -> int:
    """Liest eine Konfiguration als JSON (Felder wie proto.Config, ohne cfg_ver) und legt sie ab."""
    fields = json.loads(Path(args.file).read_text(encoding="utf-8"))
    con = _connect(args)
    try:
        with db.write_tx(con):
            ver = con.execute("SELECT COALESCE(MAX(cfg_ver), 0) + 1 FROM config_versions WHERE unit_id = ?",
                              (args.unit,)).fetchone()[0]
            payload = proto.encode_config(proto.config_from_dict({**fields, "cfg_ver": ver}))
            con.execute("INSERT INTO config_versions (cfg_ver, unit_id, created_utc_ns, payload) VALUES (?, ?, ?, ?)",
                        (ver, args.unit, db.now_ns(), payload))
    finally:
        con.close()
    print(f"Einheit {args.unit}: cfg_ver {ver} ({len(payload)} Byte), wird mit der nächsten Quittung angekündigt")
    return 0


def build_parser() -> argparse.ArgumentParser:
    common = argparse.ArgumentParser(add_help=False)
    common.add_argument("--db", default=DEFAULT_DB, help=f"nilm.db (Standard {DEFAULT_DB}, Umgebung NILM_DB)")
    common.add_argument("--raw-db", default=None, help="raw.db (Standard: neben nilm.db)")
    common.add_argument("-v", "--verbose", action="store_true")
    p = argparse.ArgumentParser(prog="nilm", description="Empfangseinheit des NILM-Messsystems")
    sub = p.add_subparsers(dest="cmd", required=True)

    def add(name: str, help_text: str, sp: Any = sub) -> argparse.ArgumentParser:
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
    s = add("push", "neue Konfiguration für eine Einheit ablegen", csub)
    s.add_argument("unit", type=int)
    s.add_argument("file", help="JSON, z. B. {\"op\": {\"sync_interval_s\": 120}}")
    s.set_defaults(fn=cmd_config_push)
    return p


def main(argv: Sequence[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    logging.basicConfig(level=logging.DEBUG if args.verbose else logging.INFO,
                        format="%(asctime)s %(name)s %(levelname)s %(message)s")
    return int(args.fn(args))


def main_ingest() -> int:
    return main(["ingest", *sys.argv[1:]])


def main_timed() -> int:
    return main(["timed", *sys.argv[1:]])


def main_proc() -> int:
    return main(["proc", *sys.argv[1:]])


if __name__ == "__main__":
    sys.exit(main())
