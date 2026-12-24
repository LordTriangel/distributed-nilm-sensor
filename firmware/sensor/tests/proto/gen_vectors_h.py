#!/usr/bin/env python3
"""Erzeugt aus proto/vectors/*.json + *.hex einen C-Header für die Codec-Tests.

Aufruf (CMake ruft das beim Bauen auf, siehe CMakeLists.txt):
    gen_vectors_h.py <Vektorordner> <Ausgabe.h>

Die JSON-Feldnamen sind die Namen der C-Strukturglieder in nilm_proto.h.
Drei Sonderregeln, weil C Angaben braucht, die im JSON implizit sind:
  - Ack: .has_next_offset kommt dazu (true, wenn next_offset nicht null ist).
  - Konfiguration: jede Gruppe bekommt .present (Bit k = k-tes Feld nicht null),
    die Kanalliste zusätzlich .n_channels.
  - Leere Listen entfallen (Status ohne Kanalblöcke).
"""

from __future__ import annotations

import json
import sys
from pathlib import Path

ERR = {"short": "NILM_PROTO_E_SHORT", "length": "NILM_PROTO_E_LENGTH",
       "too_long": "NILM_PROTO_E_TOO_LONG", "version": "NILM_PROTO_E_VERSION",
       "type": "NILM_PROTO_E_TYPE", "range": "NILM_PROTO_E_RANGE"}
CTYPE = {"events": "nilm_events", "rms": "nilm_rms", "raw": "nilm_raw", "status": "nilm_status",
         "ack": "nilm_ack", "sync_req": "nilm_sync_req", "sync_resp": "nilm_sync_resp",
         "config": "nilm_cfg"}


def c_value(v, cfg_group: bool = False) -> str:
    """JSON-Wert als C-Initialisierer.

    cfg_group: verschachtelte Abbildungen bekommen .present (siehe c_struct).
    """
    if isinstance(v, bool):
        return "true" if v else "false"
    if isinstance(v, int):
        return f"{v}ULL" if v > 0x7FFFFFFF else str(v)
    if isinstance(v, float):
        return repr(v) + "f"
    if isinstance(v, list):
        return "{" + ", ".join(c_value(x, cfg_group) for x in v) + "}"
    if isinstance(v, dict):
        return c_struct(v, cfg_group)
    raise TypeError(type(v))


def c_struct(d: dict, cfg_group: bool = False) -> str:
    """JSON-Abbildung als C-Struktur-Initialisierer mit benannten Gliedern.

    Fehlende Werte (null, leere Liste) entfallen und sind in C dann 0. Bei cfg_group kommt
    .present dazu; das setzt voraus, dass die Felder im JSON in der Reihenfolge der
    CBOR-Schlüssel stehen.
    """
    parts = []
    if cfg_group:
        mask = sum(1 << i for i, x in enumerate(d.values()) if x is not None)
        parts.append(f".present = 0x{mask:02x}")
    for k, v in d.items():
        if v is None or v == []:
            continue
        parts.append(f".{k} = {c_value(v, cfg_group)}")
    return "{" + ", ".join(parts) + "}"


def expected(message: str, fields: dict) -> str:
    """Erwartete C-Struktur eines Gutfalls, mit den Sonderregeln für Ack und Konfiguration."""
    if message == "ack":
        return c_struct({**fields, "has_next_offset": fields["next_offset"] is not None})
    if message == "config":
        top = {"cfg_ver": fields["cfg_ver"], "n_channels": len(fields["channels"])}
        body = c_struct(top)[1:-1]
        groups = [f".channels = {c_value(fields['channels'], True)}"] if fields["channels"] else []
        groups += [f".{g} = {c_struct(fields[g], True)}" for g in ("det", "raw", "op")]
        return "{" + ", ".join([body] + groups) + "}"
    return c_struct(fields)


def main() -> int:
    """Alle Vektoren lesen, Header schreiben: je Vektor Bytes und Struktur, dann die Tabelle."""
    vec_dir, out = Path(sys.argv[1]), Path(sys.argv[2])
    lines = ["/* Erzeugt von gen_vectors_h.py aus proto/vectors/, nicht von Hand ändern. */",
             "#include \"vector_check.h\"", ""]
    table = []
    for jf in sorted(vec_dir.glob("*.json")):
        doc = json.loads(jf.read_text(encoding="utf-8"))
        hex_text = "".join(ln.strip() for ln in jf.with_suffix(".hex").read_text().splitlines()
                           if not ln.startswith("#"))
        data = bytes.fromhex(hex_text)
        name, msg = doc["name"], doc["message"]
        lines.append(f"static const uint8_t {name}_data[] = {{" + ", ".join(f"0x{b:02x}" for b in data) + "};")
        exp, err, rt = "NULL", "NILM_PROTO_OK", "false"
        if "error" in doc:
            err = ERR[doc["error"]]
        else:
            lines.append(f"static const struct {CTYPE[msg]} {name}_exp = {expected(msg, doc['fields'])};")
            exp, rt = f"&{name}_exp", "true" if doc["roundtrip"] else "false"
        table.append(f"\t{{\"{name}\", MSG_{msg.upper()}, {name}_data, sizeof({name}_data), {err}, {rt}, {exp}}},")
    lines += ["", "static const struct vec vectors[] = {", *table, "};",
              "#define N_VECTORS (sizeof(vectors) / sizeof(vectors[0]))", ""]
    out.write_text("\n".join(lines), encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
