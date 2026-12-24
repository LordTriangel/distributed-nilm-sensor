#!/usr/bin/env python3
"""Erzeugt die Testvektoren unter proto/vectors/ (je Vektor <name>.hex und <name>.json).

Die Bytes werden hier bewusst unabhängig von pi/nilm/proto.py und vom C-Codec
gebaut: Feld für Feld mit struct und dem Layout aus proto/FORMAT.md. Beide
Codecs werden gegen diese Dateien geprüft, nicht gegeneinander.

Die Dateien sind die eine Quelle der Wahrheit und werden mit eingecheckt.
Aufruf:
    python3 proto/vectors/gen_vectors.py          # Dateien neu schreiben
    python3 proto/vectors/gen_vectors.py --check  # nur vergleichen (Exit 1 bei Abweichung)
"""

from __future__ import annotations

import json
import struct
import sys
from pathlib import Path

OUT = Path(__file__).resolve().parent
U32_MAX = 0xFFFFFFFF
U64_MAX = 0xFFFFFFFFFFFFFFFF


def f32(x: float) -> float:
    """Wert, den ein float32 tatsächlich trägt (damit JSON und Bytes übereinstimmen)."""
    return struct.unpack("<f", struct.pack("<f", x))[0]


def hdr(typ: int, unit_id: int, boot_id: int, ver: int = 1) -> bytes:
    """Kopf der Messdaten, 8 Byte (FORMAT.md 1.2).

    Args:
        typ: Nachrichtentyp 1 bis 4.
        unit_id: Kennung der Einheit.
        boot_id: Epoche der Einträge.
        ver: Protokollversion, abweichend nur für Fehlervektoren.
    """
    return struct.pack("<BBHI", ver, typ, unit_id, boot_id)


# ---------------------------------------------------------------- POST e
def event_rec(e: dict) -> bytes:
    """Ein Event-Datensatz, 32 Byte, das reservierte Feld ist 0 (FORMAT.md 3)."""
    return struct.pack(
        "<QHBBBBHHHIII", e["t_start_us"], e["dur_ms"], e["ch"], e["kind"], e["flags"],
        e["det"], e["i_pre_ma"], e["i_post_ma"], e["i_os_ma"], e["i_peak_ma"], e["raw_id"], 0)


def events_msg(f: dict, ver: int = 1, rec_size: int = 32) -> bytes:
    """Events-Paket; ver und rec_size lassen sich für Fehlervektoren verfälschen."""
    body = struct.pack("<IBBH", f["first_seq"], f["count"], rec_size, 0)
    return hdr(1, f["unit_id"], f["boot_id"], ver) + body + b"".join(map(event_rec, f["events"]))


def make_event(i: int) -> dict:
    """Plausible, aber je Index verschiedene Werte (keine zwei Datensätze gleich)."""
    return {
        "t_start_us": 3_600_000_000 + i * 1_234_567,
        "dur_ms": 40 + 10 * i,
        "ch": i % 8,
        "kind": 1 if i % 2 == 0 else 2,
        "flags": (1 << 3) if i % 3 == 0 else 0,
        "det": 1,
        "i_pre_ma": 120 + i,
        "i_post_ma": 2_350 + 7 * i,
        "i_os_ma": 2_900 + 11 * i,
        "i_peak_ma": 4_100 + 13 * i,
        "raw_id": 500 + i if i % 3 == 0 else 0,
    }


def events_fields(n: int, first_seq: int = 101) -> dict:
    """Felder eines Pakets mit n Events ab Nummer first_seq."""
    return {"unit_id": 1, "boot_id": 0x8E3A51C7, "first_seq": first_seq, "count": n,
            "events": [make_event(i) for i in range(n)]}


# ---------------------------------------------------------------- POST r
def rms_msg(f: dict, typ: int = 2) -> bytes:
    """RMS-Paket (FORMAT.md 4); typ lässt sich für den Fehlervektor verfälschen."""
    body = struct.pack("<IQHBB", f["seq"], f["t_last_us"], f["interval_ms"], f["n"], f["ch_mask"])
    return hdr(typ, f["unit_id"], f["boot_id"]) + body + struct.pack(f"<{len(f['values'])}H", *f["values"])


def rms_fields(n: int, ch_mask: int, seq: int = 42) -> dict:
    """Felder einer RMS-Reihe mit n Zeitpunkten je gesetztem Bit in ch_mask.

    Die Werte (mA) hängen von Zeitpunkt und Kanal ab, damit eine vertauschte Reihenfolge auffällt.
    """
    k = bin(ch_mask).count("1")
    values = [(97 * i + 13 * j) % 60_000 for i in range(n) for j in range(k)]
    if values:
        values[-1] = 65_535  # Sättigungswert kommt mit vor
    return {"unit_id": 1, "boot_id": 0x8E3A51C7, "seq": seq, "t_last_us": 7_200_000_000,
            "interval_ms": 1000, "n": n, "ch_mask": ch_mask, "values": values}


# ---------------------------------------------------------------- POST w
def raw_msg(f: dict, fmt: int | None = None) -> bytes:
    """Rohdatenstück (FORMAT.md 5); fmt überschreibt das Feld für den Fehlervektor."""
    body = struct.pack("<IBBHQfHH", f["raw_id"], f["ch"], f["fmt"] if fmt is None else fmt,
                       f["n_samples"], f["t_first_us"], f["lsb_na"], f["offset"], f["count"])
    data = b"".join(s.to_bytes(3, "little", signed=True) for s in f["samples"])
    return hdr(3, f["unit_id"], f["boot_id"]) + body + data


def raw_fields(n_samples: int, offset: int, count: int) -> dict:
    """Felder eines Stücks: count Werte ab Index offset aus einem Fenster mit n_samples Werten.

    Unzulässige Kombinationen sind erlaubt, daraus entstehen Fehlervektoren.
    """
    # Grenzen des int24-Bereichs am Anfang des Stücks, danach ein Sägezahn mit Vorzeichenwechseln
    samples = [-(1 << 23), (1 << 23) - 1, -1, 0][:count]
    samples += [((offset + i) * 70_001) % 200_000 - 100_000 for i in range(len(samples), count)]
    return {"unit_id": 1, "boot_id": 0x8E3A51C7, "raw_id": 501, "ch": 3, "fmt": 0,
            "n_samples": n_samples, "t_first_us": 3_599_960_000, "lsb_na": f32(8941.0 * 1.0122),
            "offset": offset, "count": count, "samples": samples}


# ---------------------------------------------------------------- POST s
# Fester Teil ohne Kopf; drei Gruppen: bis parent_rloc16, die sieben Zähler, ab fill_ev_pct
STATUS_FIXED = ("<IBBBBIQHHIBbH" "HHHHHHH" "BBBbHBBI")
STATUS_KEYS = ("seq", "kind", "state", "reset_reason", "soc_pct", "uptime_s", "t_now_us",
               "vbat_mv", "cfg_ver", "fw_ver", "eh_on_pct", "rssi_dbm", "parent_rloc16",
               "cnt_crc", "cnt_lost_blocks", "cnt_chain_restart", "cnt_overflow",
               "cnt_tx_fail", "cnt_mac_retry", "cnt_cca_fail",
               "fill_ev_pct", "fill_rms_pct", "fill_raw_pct", "temp_c",
               "filter_delay_us", "adc_mode", "pwr_flags", "fdata_mhz")


def status_msg(f: dict) -> bytes:
    """Statusmeldung (FORMAT.md 6): fester Teil 66 Byte, dann 10 Byte je Eintrag in ``channels``."""
    out = hdr(4, f["unit_id"], f["boot_id"]) + struct.pack(STATUS_FIXED, *(f[k] for k in STATUS_KEYS))
    for c in f["channels"]:
        out += struct.pack("<BfBi", c["pga"], c["cal_gain"], c["enabled"], c["cal_offset"])
    return out


def status_fields(kind: int) -> dict:
    """Felder einer üblichen Statusmeldung; bei kind = 1 (Hello) mit 8 Kanalblöcken."""
    f = {"unit_id": 1, "boot_id": 0x8E3A51C7, "seq": 17, "kind": kind, "state": 2,
         "reset_reason": 1, "soc_pct": 87, "uptime_s": 3_600, "t_now_us": 3_600_123_456,
         "vbat_mv": 3_912, "cfg_ver": 3, "fw_ver": 0x00010200, "eh_on_pct": 12,
         "rssi_dbm": -71, "parent_rloc16": 0x5C00,
         "cnt_crc": 0, "cnt_lost_blocks": 1, "cnt_chain_restart": 0, "cnt_overflow": 0,
         "cnt_tx_fail": 4, "cnt_mac_retry": 37, "cnt_cca_fail": 2,
         "fill_ev_pct": 1, "fill_rms_pct": 3, "fill_raw_pct": 9, "temp_c": 23,
         "filter_delay_us": 409, "adc_mode": 2, "pwr_flags": 0x01, "fdata_mhz": 4_000_000,
         "channels": []}
    if kind == 1:
        f["channels"] = [{"pga": 1, "cal_gain": f32(1.0122 + 0.001 * ch), "enabled": int(ch != 7),
                          "cal_offset": [12, -340, 2267, -5, 0, 87, -1201, 4][ch]} for ch in range(8)]
    return f


def status_extreme() -> dict:
    """Status mit Grenzwerten der Felder und ohne Kanalblöcke (kind = 2)."""
    f = status_fields(2)
    f.update({"seq": U32_MAX, "state": 255, "reset_reason": 255, "soc_pct": 255,
              "uptime_s": U32_MAX, "t_now_us": U64_MAX, "vbat_mv": 65_535, "cfg_ver": 65_535,
              "fw_ver": U32_MAX, "eh_on_pct": 100, "rssi_dbm": -128, "parent_rloc16": 0xFFFE,
              "cnt_crc": 65_535, "cnt_cca_fail": 65_535, "fill_raw_pct": 100, "temp_c": -40,
              "filter_delay_us": 65_535, "adc_mode": 0, "pwr_flags": 0x0E, "fdata_mhz": 3_906_250})
    return f


# ---------------------------------------------------------------- Antwort
def ack_msg(f: dict) -> bytes:
    """Antwort auf POST (FORMAT.md 2): 8 Byte, mit ``next_offset`` 10 Byte."""
    out = struct.pack("<IHH", f["ack_seq"], f["cfg_ver"], f["flags"])
    if f["next_offset"] is not None:
        out += struct.pack("<H", f["next_offset"])
    return out


# ---------------------------------------------------------------- Zeitabgleich v2
def sync_req_msg(f: dict, ver: int = 2) -> bytes:
    """Anfrage oder Nachtrag des Zeitabgleichs, 32 Byte (FORMAT.md 8)."""
    return struct.pack("<BBHIIIQQ", ver, f["type"], f["unit_id"], f["boot_id"], f["seq"],
                       f["prev_seq"], f["t1_us"], f["prev_t4_us"])


def sync_resp_msg(f: dict, typ: int = 2) -> bytes:
    """Antwort des Zeitabgleichs, 36 Byte (FORMAT.md 8)."""
    return struct.pack("<BBHIIQQQ", 2, typ, f["unit_id"], f["boot_id"], f["seq"],
                       f["t1_us"], f["t2_utc_ns"], f["t3_utc_ns"])


# Eine Serie im Ablauf: erste Anfrage, zweite mit dem t4 der ersten, Nachtrag, Antwort des Pi.
SYNC_REQ_FIRST = {"type": 1, "unit_id": 1, "boot_id": 0x8E3A51C7, "seq": 0, "prev_seq": U32_MAX,
                  "t1_us": 61_000_123, "prev_t4_us": 0}
SYNC_REQ_NEXT = {"type": 1, "unit_id": 1, "boot_id": 0x8E3A51C7, "seq": 1, "prev_seq": 0,
                 "t1_us": 61_150_456, "prev_t4_us": 61_017_890}
SYNC_FOLLOWUP = {"type": 3, "unit_id": 1, "boot_id": 0x8E3A51C7, "seq": 0, "prev_seq": 7,
                 "t1_us": 0, "prev_t4_us": 62_067_001}
SYNC_RESP = {"unit_id": 1, "boot_id": 0x8E3A51C7, "seq": 1, "t1_us": 61_150_456,
             "t2_utc_ns": 1_798_200_000_123_456_789, "t3_utc_ns": 1_798_200_000_123_502_001}


# ---------------------------------------------------------------- Konfiguration (CBOR-Teilmenge)
def cbor_head(major: int, val: int) -> bytes:
    """CBOR-Kopf in der kürzesten Darstellung, Big-Endian wie in CBOR vorgeschrieben.

    Args:
        major: Haupttyp 0 bis 7.
        val: Zahl, Länge oder Anzahl.

    Raises:
        ValueError: val passt nicht in 64 bit.
    """
    if val < 24:
        return bytes([major << 5 | val])
    # 24 bis 27: der Wert folgt in 1, 2, 4 oder 8 Byte
    for add, fmt in ((24, ">B"), (25, ">H"), (26, ">I"), (27, ">Q")):
        if val < 1 << (8 * struct.calcsize(fmt)):
            return bytes([major << 5 | add]) + struct.pack(fmt, val)
    raise ValueError(val)


def cbor(obj) -> bytes:
    """Kodiert nach den Regeln in FORMAT.md 7: kürzeste Ganzzahl, Gleitkomma immer float32.

    Abbildungen behalten die Reihenfolge des dict; der Aufrufer sorgt für aufsteigende Schlüssel.

    Raises:
        TypeError: Typ kommt in der Teilmenge nicht vor.
    """
    if isinstance(obj, bool):
        raise TypeError("bool nicht vorgesehen")
    if isinstance(obj, int):
        return cbor_head(0, obj) if obj >= 0 else cbor_head(1, -1 - obj)
    if isinstance(obj, float):
        return b"\xfa" + struct.pack(">f", obj)
    if isinstance(obj, list):
        return cbor_head(4, len(obj)) + b"".join(map(cbor, obj))
    if isinstance(obj, dict):
        return cbor_head(5, len(obj)) + b"".join(cbor(k) + cbor(v) for k, v in obj.items())
    raise TypeError(type(obj))


# Schlüssel nach FORMAT.md 7.2; die JSON-Felder tragen die Namen, die Bytes die Zahlen.
CFG_KEYS = {"cfg_ver": 0, "channels": 1, "det": 2, "raw": 3, "op": 4}
CFG_CH_KEYS = {"ch": 0, "enabled": 1, "pga": 2, "cal_gain": 3, "cal_offset": 4,
               "thr_abs_ma": 5, "thr_rel_permille": 6, "raw_enabled": 7}
CFG_DET_KEYS = {"w_half": 0, "gap_half": 1, "rest_ma": 2, "rest_permille": 3, "max_trans_ms": 4}
CFG_RAW_KEYS = {"pre_samples": 0, "post_samples": 1, "max_per_hour": 2}
CFG_OP_KEYS = {"rms_interval_ms": 0, "sync_interval_s": 1, "poll_idle_ms": 2,
               "poll_active_ms": 3, "bundle_ms": 4, "status_interval_s": 5, "max_payload": 6}
CFG_GROUPS = {"det": CFG_DET_KEYS, "raw": CFG_RAW_KEYS, "op": CFG_OP_KEYS}


def cfg_to_cbor_obj(f: dict) -> dict:
    """Feldnamen durch Schlüsselnummern ersetzen; None und leere Gruppen entfallen."""
    out: dict = {CFG_KEYS["cfg_ver"]: f["cfg_ver"]}
    if f["channels"]:
        out[CFG_KEYS["channels"]] = [{CFG_CH_KEYS[k]: v for k, v in c.items() if v is not None}
                                     for c in f["channels"]]
    for g, keys in CFG_GROUPS.items():
        sub = {keys[k]: v for k, v in f[g].items() if v is not None}
        if sub:
            out[CFG_KEYS[g]] = sub
    return out


def cfg_fields(full: bool) -> dict:
    """Felder einer Konfiguration; None heißt nicht übertragen.

    Args:
        full: True = alle Werte gesetzt, False = nur einzelne (Teil-Konfiguration).
    """
    none_group = {g: dict.fromkeys(keys) for g, keys in CFG_GROUPS.items()}
    if not full:
        f = {"cfg_ver": 4, "channels": [
            {"ch": 2, "enabled": None, "pga": None, "cal_gain": f32(1.025), "cal_offset": None,
             "thr_abs_ma": 50, "thr_rel_permille": None, "raw_enabled": None}]}
        f.update(none_group)
        f["op"]["sync_interval_s"] = 120
        return f
    chans = [{"ch": ch, "enabled": 1, "pga": 1, "cal_gain": f32(1.0122 + 0.002 * ch),
              "cal_offset": [12, -340, 2267, -5, 0, 87, -1201, 4][ch], "thr_abs_ma": 30,
              "thr_rel_permille": 30, "raw_enabled": 1} for ch in range(8)]
    return {"cfg_ver": 5, "channels": chans,
            "det": {"w_half": 3, "gap_half": 2, "rest_ma": 10, "rest_permille": 10,
                    "max_trans_ms": 5000},
            "raw": {"pre_samples": 160, "post_samples": 800, "max_per_hour": 60},
            "op": {"rms_interval_ms": 1000, "sync_interval_s": 600, "poll_idle_ms": 10_000,
                   "poll_active_ms": 100, "bundle_ms": 5000, "status_interval_s": 600,
                   "max_payload": 512}}


# ---------------------------------------------------------------- Liste der Vektoren
def vectors() -> list[tuple[str, str, str, bytes, dict | None, str | None, bool]]:
    """(Name, Nachricht, Beschreibung, Bytes, Felder oder None, Fehler oder None, Rückweg).

    Rückweg = False: nur Dekodieren prüfen, weil der Kodierer die Bytes nicht
    erzeugt (übersprungene unbekannte Schlüssel).
    """
    v = []

    def ok(name, msg, desc, data, fields, roundtrip=True):
        """Gültigen Vektor anhängen."""
        v.append((name, msg, desc, data, fields, None, roundtrip))

    def err(name, msg, desc, data, code):
        """Fehlervektor anhängen; code ist der erwartete Fehlercode (FORMAT.md 1.3)."""
        v.append((name, msg, desc, data, None, code, False))

    # e
    ok("events_normal", "events", "zwei Events in einem Paket", events_msg(events_fields(2)), events_fields(2))
    ok("events_max", "events", "Grenzfall: 15 Events = 496 Byte, das größte Paket unter 512 Byte",
       events_msg(events_fields(15)), events_fields(15))
    err("events_err_too_long", "events", "16 Events = 528 Byte, über der Grenze von 512 Byte",
        events_msg(events_fields(16)), "too_long")
    err("events_err_version", "events", "Versionsbyte 2 statt 1",
        events_msg(events_fields(2), ver=2), "version")
    err("events_err_truncated", "events", "letztes Byte fehlt",
        events_msg(events_fields(2))[:-1], "short")
    err("events_err_rec_size", "events", "rec_size 28 statt 32",
        events_msg(events_fields(2), rec_size=28), "range")
    bad_ch = events_fields(2)
    bad_ch["events"][1]["ch"] = 8
    err("events_err_channel", "events", "Kanal 8 im zweiten Datensatz", events_msg(bad_ch), "range")
    err("events_err_count_zero", "events", "count = 0",
        hdr(1, 1, 0x8E3A51C7) + struct.pack("<IBBH", 101, 0, 32, 0), "range")

    # r
    ok("rms_normal", "rms", "Standardpaket: 30 s × 8 Kanäle = 504 Byte",
       rms_msg(rms_fields(30, 0xFF)), rms_fields(30, 0xFF))
    ok("rms_max512", "rms", "Grenzfall: 61 Zeitpunkte × 4 Kanäle (Maske 0xA5) = genau 512 Byte",
       rms_msg(rms_fields(61, 0xA5)), rms_fields(61, 0xA5))
    ok("rms_single", "rms", "ein Zeitpunkt, ein Kanal (Kanal 7)", rms_msg(rms_fields(1, 0x80)),
       rms_fields(1, 0x80))
    err("rms_err_too_long", "rms", "245 Zeitpunkte × 1 Kanal = 514 Byte",
        rms_msg(rms_fields(245, 0x01)), "too_long")
    err("rms_err_trailing", "rms", "ein Byte zu viel am Ende",
        rms_msg(rms_fields(30, 0xFF)) + b"\x00", "length")
    err("rms_err_type", "rms", "Kopf meldet type 1 (Events) auf der Ressource r",
        rms_msg(rms_fields(30, 0xFF), typ=1), "type")
    err("rms_err_mask_zero", "rms", "ch_mask = 0", rms_msg(rms_fields(1, 0x00)),
        "range")

    # w
    ok("raw_small", "raw", "kleines Fenster, ein Stück mit 10 Abtastwerten", raw_msg(raw_fields(10, 0, 10)),
       raw_fields(10, 0, 10))
    ok("raw_chunk512", "raw", "Grenzfall: Stück mit 160 Abtastwerten = genau 512 Byte (Fenster 960)",
       raw_msg(raw_fields(960, 160, 160)), raw_fields(960, 160, 160))
    err("raw_err_too_long", "raw", "161 Abtastwerte = 515 Byte", raw_msg(raw_fields(960, 0, 161)),
        "too_long")
    err("raw_err_overrun", "raw", "offset + count > n_samples", raw_msg(raw_fields(960, 900, 100)),
        "range")
    err("raw_err_fmt", "raw", "fmt = 1 (unbekannt)", raw_msg(raw_fields(10, 0, 10), fmt=1), "range")
    err("raw_err_truncated", "raw", "letzter Abtastwert unvollständig",
        raw_msg(raw_fields(10, 0, 10))[:-2], "short")

    # s
    ok("status_regular", "status", "regelmäßiger Status (kind 0), 66 Byte", status_msg(status_fields(0)),
       status_fields(0))
    ok("status_hello", "status", "Hello (kind 1) mit 8 Kanalblöcken, 146 Byte",
       status_msg(status_fields(1)), status_fields(1))
    ok("status_extreme", "status", "Grenzwerte: u32/u64-Maxima, rssi −128, temp −40, 3,906 kSPS",
       status_msg(status_extreme()), status_extreme())
    err("status_err_hello_short", "status", "kind 1 ohne Kanalblöcke",
        status_msg(status_fields(1) | {"channels": []}), "short")
    err("status_err_kind", "status", "kind 3 (unbekannt)", status_msg(status_fields(0) | {"kind": 3}),
        "range")
    err("status_err_trailing", "status", "kind 0 mit angehängtem Kanalblock",
        status_msg(status_fields(1) | {"kind": 0}), "length")

    # Antwort
    a = {"ack_seq": 104, "cfg_ver": 3, "flags": 0x0002, "next_offset": None}
    ok("ack_normal", "ack", "Quittung 8 Byte, Bit 1 = Zeitabgleich jetzt", ack_msg(a), a)
    aw = {"ack_seq": 500, "cfg_ver": 0, "flags": 0x0001, "next_offset": 320}
    ok("ack_raw", "ack", "Quittung auf w, 10 Byte, Fenster 501 noch unvollständig", ack_msg(aw), aw)
    ax = {"ack_seq": U32_MAX, "cfg_ver": 65_535, "flags": 0xFFFF, "next_offset": 65_535}
    ok("ack_extreme", "ack", "Grenzwerte", ack_msg(ax), ax)
    err("ack_err_length", "ack", "9 Byte", ack_msg(a) + b"\x00", "length")
    err("ack_err_short", "ack", "6 Byte", ack_msg(a)[:6], "short")

    # Zeitabgleich
    ok("sync_req_first", "sync_req", "erste Anfrage einer Serie, prev_seq = keiner",
       sync_req_msg(SYNC_REQ_FIRST), SYNC_REQ_FIRST)
    ok("sync_req_next", "sync_req", "Anfrage mit t4 der vorigen Antwort", sync_req_msg(SYNC_REQ_NEXT),
       SYNC_REQ_NEXT)
    ok("sync_followup", "sync_req", "Nachtrag type 3 nach der letzten Antwort einer Serie",
       sync_req_msg(SYNC_FOLLOWUP), SYNC_FOLLOWUP)
    ext = {"type": 1, "unit_id": 65_535, "boot_id": U32_MAX, "seq": U32_MAX - 1,
           "prev_seq": U32_MAX - 2, "t1_us": U64_MAX, "prev_t4_us": U64_MAX - 1}
    ok("sync_req_extreme", "sync_req", "Grenzwerte", sync_req_msg(ext), ext)
    ok("sync_resp", "sync_resp", "Antwort des Pi, 36 Byte", sync_resp_msg(SYNC_RESP), SYNC_RESP)
    err("sync_req_err_v1", "sync_req", "altes Format Version 1 (seq u16, 28 Byte, meshtest)",
        struct.pack("<BBHIHHQQ", 1, 1, 1, 0x8E3A51C7, 5, 4, 61_000_123, 60_900_000), "version")
    err("sync_req_err_short", "sync_req", "31 Byte", sync_req_msg(SYNC_REQ_NEXT)[:31], "short")
    err("sync_req_err_type", "sync_req", "type 2 an den Anfrage-Dekoder", sync_resp_msg(SYNC_RESP)[:32],
        "type")
    err("sync_resp_err_length", "sync_resp", "37 Byte", sync_resp_msg(SYNC_RESP) + b"\x00", "length")

    # Konfiguration
    ok("config_full", "config", "vollständige Konfiguration", cbor(cfg_to_cbor_obj(cfg_fields(True))),
       cfg_fields(True))
    ok("config_partial", "config", "Teil-Konfiguration: Kanal 2 und Zeitabgleich-Abstand",
       cbor(cfg_to_cbor_obj(cfg_fields(False))), cfg_fields(False))
    unknown = cfg_to_cbor_obj(cfg_fields(False))
    unknown[9] = [1, -2, {0: 3}]  # unbekannter Schlüssel wird übersprungen
    unknown[CFG_KEYS["op"]][15] = 7
    ok("config_unknown_keys", "config", "unbekannte Schlüssel (9 oben, 15 in op) werden übersprungen",
       cbor(unknown), cfg_fields(False), roundtrip=False)
    err("config_err_truncated", "config", "abgeschnitten", cbor(cfg_to_cbor_obj(cfg_fields(True)))[:-3],
        "short")
    err("config_err_type", "config", "cfg_ver als Text statt Ganzzahl", b"\xa1\x00\x61\x35", "range")
    err("config_err_channel", "config", "Kanalnummer 8", cbor({0: 1, 1: [{0: 8, 1: 1}]}), "range")
    err("config_err_too_long", "config", "über 512 Byte",
        cbor({0: 1, 9: list(range(1000, 1200))}), "too_long")
    return v


def hex_lines(data: bytes) -> str:
    """Bytes als Hex-Text, 32 Byte je Zeile."""
    h = data.hex()
    return "\n".join(h[i:i + 64] for i in range(0, len(h), 64)) + "\n"


def render() -> dict[str, str]:
    """Alle Dateien im Speicher erzeugen.

    Returns:
        {Dateiname: Inhalt}, je Vektor eine .hex- und eine .json-Datei.
    """
    files: dict[str, str] = {}
    names = set()
    for name, msg, desc, data, fields, code, roundtrip in vectors():
        assert name not in names, name
        names.add(name)
        doc = {"name": name, "message": msg, "description": desc, "len": len(data)}
        if code is None:
            doc["roundtrip"] = roundtrip
            doc["fields"] = fields
        else:
            doc["error"] = code
        files[f"{name}.hex"] = hex_lines(data)
        files[f"{name}.json"] = json.dumps(doc, ensure_ascii=False, indent=1) + "\n"
    return files


def main() -> int:
    """Dateien schreiben oder mit ``--check`` vergleichen; überzählige Vektoren zählen als Abweichung.

    Returns:
        0, mit ``--check`` bei Abweichung 1.
    """
    files = render()
    check = "--check" in sys.argv[1:]
    existing = {p.name for p in OUT.glob("*.hex")} | {p.name for p in OUT.glob("*.json")}
    stale = existing - files.keys()
    bad = [n for n, txt in files.items()
           if not (OUT / n).exists() or (OUT / n).read_text(encoding="utf-8") != txt]
    if check:
        for n in sorted(bad) + sorted(stale):
            print("abweichend:", n)
        return 1 if bad or stale else 0
    for n in stale:
        (OUT / n).unlink()
    for n in bad:
        (OUT / n).write_text(files[n], encoding="utf-8")
    print(f"{len(files) // 2} Vektoren, {len(bad)} Dateien geschrieben, {len(stale)} entfernt")
    return 0


if __name__ == "__main__":
    sys.exit(main())
