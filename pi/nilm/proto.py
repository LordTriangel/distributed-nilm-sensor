"""Paketformate Sensoreinheit ↔ Pi (Python-Seite von proto/FORMAT.md).

Alle Messdaten-Nachrichten (CoAP-Nutzlast) beginnen mit dem 8-Byte-Kopf
``ver u8, type u8, unit_id u16, boot_id u32``, Little-Endian, höchstens
512 Byte. Der Zeitabgleich (UDP 5690) hat ein eigenes Format mit Version 2,
die Konfiguration ist eine CBOR-Teilmenge (FORMAT.md 7).

``decode_*`` prüft in der Reihenfolge aus FORMAT.md 1.3 und wirft bei jedem
Fehler ``ProtoError`` mit einem der Codes aus ``ERRORS``. ``encode_*`` prüft
dieselben Regeln, indem es das Ergebnis wieder dekodiert.
"""

from __future__ import annotations

import struct
from collections.abc import Callable
from dataclasses import dataclass, field, fields
from typing import Any

VERSION = 1
SYNC_VERSION = 2
MAX_PAYLOAD = 512
HDR = struct.Struct("<BBHI")

TYPE_EVENTS, TYPE_RMS, TYPE_RAW, TYPE_STATUS = 1, 2, 3, 4
SYNC_REQ, SYNC_RESP, SYNC_FOLLOWUP = 1, 2, 3
SEQ_NONE = 0xFFFFFFFF

STATUS_REGULAR, STATUS_HELLO, STATUS_CHANGE = 0, 1, 2
N_CH = 8
EVENT_REC_SIZE = 32
EV_MAX = (MAX_PAYLOAD - 16) // EVENT_REC_SIZE  # 15 Events je Paket
RAW_FMT_INT24 = 0
RAW_MAX_COUNT = (MAX_PAYLOAD - 32) // 3  # 160 Abtastwerte je Stück

ACK_STATUS_REQUEST = 1 << 0
ACK_SYNC_NOW = 1 << 1

ERRORS = ("short", "length", "too_long", "version", "type", "range")


class ProtoError(ValueError):
    """Nachricht verletzt FORMAT.md; ``code`` ist einer der Werte aus ``ERRORS``."""

    def __init__(self, code: str, detail: str = "") -> None:
        assert code in ERRORS
        super().__init__(f"{code}: {detail}" if detail else code)
        self.code = code


def _require(cond: bool, code: str, detail: str) -> None:
    if not cond:
        raise ProtoError(code, detail)


# ---------------------------------------------------------------- Datentypen
@dataclass
class Event:
    t_start_us: int
    dur_ms: int
    ch: int
    kind: int  # 1 steigend, 2 fallend
    flags: int
    det: int
    i_pre_ma: int
    i_post_ma: int
    i_os_ma: int
    i_peak_ma: int
    raw_id: int


@dataclass
class Events:
    unit_id: int
    boot_id: int
    first_seq: int
    count: int
    events: list[Event]

    @property
    def last_seq(self) -> int:
        return self.first_seq + self.count - 1


@dataclass
class Rms:
    unit_id: int
    boot_id: int
    seq: int
    t_last_us: int
    interval_ms: int
    n: int
    ch_mask: int
    values: list[int]  # zeitlich geordnet, je Zeitpunkt die gesetzten Kanäle aufsteigend

    def rows(self) -> list[tuple[int, dict[int, int]]]:
        """(t_us am Intervallende, {Kanal: mA}) je Zeitpunkt."""
        chans = [c for c in range(N_CH) if self.ch_mask >> c & 1]
        k = len(chans)
        return [(self.t_last_us - (self.n - 1 - i) * self.interval_ms * 1000,
                 dict(zip(chans, self.values[i * k:(i + 1) * k])))
                for i in range(self.n)]


@dataclass
class RawChunk:
    unit_id: int
    boot_id: int
    raw_id: int
    ch: int
    fmt: int
    n_samples: int
    t_first_us: int
    lsb_na: float
    offset: int
    count: int
    samples: list[int]  # int24 vorzeichenrichtig


@dataclass
class StatusChannel:
    pga: int
    cal_gain: float
    enabled: int
    cal_offset: int  # LSB


@dataclass
class Status:
    unit_id: int
    boot_id: int
    seq: int
    kind: int
    state: int
    reset_reason: int
    soc_pct: int
    uptime_s: int
    t_now_us: int
    vbat_mv: int
    cfg_ver: int
    fw_ver: int
    eh_on_pct: int
    rssi_dbm: int
    parent_rloc16: int
    cnt_crc: int
    cnt_lost_blocks: int
    cnt_chain_restart: int
    cnt_overflow: int
    cnt_tx_fail: int
    cnt_mac_retry: int
    cnt_cca_fail: int
    fill_ev_pct: int
    fill_rms_pct: int
    fill_raw_pct: int
    temp_c: int
    filter_delay_us: int
    adc_mode: int
    pwr_flags: int
    fdata_mhz: int
    channels: list[StatusChannel] = field(default_factory=list)  # nur bei kind = 1, dann 8


@dataclass
class Ack:
    ack_seq: int
    cfg_ver: int
    flags: int
    next_offset: int | None = None  # nur in der Antwort auf w


@dataclass
class SyncRequest:
    type: int  # 1 Anfrage, 3 Nachtrag
    unit_id: int
    boot_id: int
    seq: int
    prev_seq: int
    t1_us: int
    prev_t4_us: int


@dataclass
class SyncResponse:
    unit_id: int
    boot_id: int
    seq: int
    t1_us: int
    t2_utc_ns: int
    t3_utc_ns: int


# ---------------------------------------------------------------- Kopf
def peek_header(data: bytes) -> tuple[int, int, int, int]:
    """(ver, type, unit_id, boot_id) ohne weitere Prüfung; für Fehlermeldungen."""
    _require(len(data) >= HDR.size, "short", "kürzer als der Kopf")
    return HDR.unpack_from(data)


def _check_header(data: bytes, typ: int, fixed: int) -> tuple[int, int]:
    _require(len(data) <= MAX_PAYLOAD, "too_long", f"{len(data)} > {MAX_PAYLOAD} Byte")
    ver, t, unit_id, boot_id = peek_header(data)
    _require(ver == VERSION, "version", f"ver = {ver}")
    _require(t == typ, "type", f"type = {t}, erwartet {typ}")
    _require(len(data) >= fixed, "short", f"{len(data)} < {fixed} Byte")
    return unit_id, boot_id


def _check_total(data: bytes, total: int) -> None:
    _require(len(data) >= total, "short", f"{len(data)} < {total} Byte")
    _require(len(data) == total, "length", f"{len(data)} > {total} Byte")


# ---------------------------------------------------------------- e
_EV_FIX = struct.Struct("<IBBH")
_EV_REC = struct.Struct("<QHBBBBHHHIII")


def decode_events(data: bytes) -> Events:
    unit_id, boot_id = _check_header(data, TYPE_EVENTS, 16)
    first_seq, count, rec_size, _ = _EV_FIX.unpack_from(data, 8)
    _require(count >= 1, "range", "count = 0")
    _require(rec_size == EVENT_REC_SIZE, "range", f"rec_size = {rec_size}")
    _check_total(data, 16 + count * EVENT_REC_SIZE)
    events = []
    for i in range(count):
        e = Event(*_EV_REC.unpack_from(data, 16 + i * EVENT_REC_SIZE)[:11])
        _require(e.ch < N_CH, "range", f"ch = {e.ch}")
        _require(e.kind in (1, 2), "range", f"kind = {e.kind}")
        events.append(e)
    return Events(unit_id, boot_id, first_seq, count, events)


def encode_events(m: Events) -> bytes:
    _require(m.count == len(m.events), "range", "count passt nicht zur Liste")
    return _validated(lambda: HDR.pack(VERSION, TYPE_EVENTS, m.unit_id, m.boot_id)
                      + _EV_FIX.pack(m.first_seq, m.count, EVENT_REC_SIZE, 0)
                      + b"".join(_EV_REC.pack(*_astuple(e), 0) for e in m.events), decode_events)


# ---------------------------------------------------------------- r
_RMS_FIX = struct.Struct("<IQHBB")


def decode_rms(data: bytes) -> Rms:
    unit_id, boot_id = _check_header(data, TYPE_RMS, 24)
    seq, t_last_us, interval_ms, n, ch_mask = _RMS_FIX.unpack_from(data, 8)
    _require(n >= 1 and ch_mask != 0 and interval_ms >= 1, "range", "n, ch_mask oder interval_ms = 0")
    nval = n * ch_mask.bit_count()
    _check_total(data, 24 + 2 * nval)
    values = list(struct.unpack_from(f"<{nval}H", data, 24))
    return Rms(unit_id, boot_id, seq, t_last_us, interval_ms, n, ch_mask, values)


def encode_rms(m: Rms) -> bytes:
    _require(len(m.values) == m.n * m.ch_mask.bit_count(), "range", "Zahl der Werte passt nicht")
    return _validated(lambda: HDR.pack(VERSION, TYPE_RMS, m.unit_id, m.boot_id)
                      + _RMS_FIX.pack(m.seq, m.t_last_us, m.interval_ms, m.n, m.ch_mask)
                      + struct.pack(f"<{len(m.values)}H", *m.values), decode_rms)


# ---------------------------------------------------------------- w
_RAW_FIX = struct.Struct("<IBBHQfHH")


def decode_raw(data: bytes) -> RawChunk:
    unit_id, boot_id = _check_header(data, TYPE_RAW, 32)
    raw_id, ch, fmt, n_samples, t_first_us, lsb_na, offset, count = _RAW_FIX.unpack_from(data, 8)
    _require(raw_id != 0 and ch < N_CH and fmt == RAW_FMT_INT24, "range", "raw_id, ch oder fmt")
    _require(count >= 1 and offset + count <= n_samples, "range", "offset/count außerhalb des Fensters")
    _check_total(data, 32 + 3 * count)
    samples = [int.from_bytes(data[32 + 3 * i:35 + 3 * i], "little", signed=True) for i in range(count)]
    return RawChunk(unit_id, boot_id, raw_id, ch, fmt, n_samples, t_first_us, lsb_na, offset, count, samples)


def raw_payload(m: RawChunk) -> bytes:
    """Abtastwerte des Stücks als int24 LE, wie sie in raw_windows.data liegen."""
    return b"".join(s.to_bytes(3, "little", signed=True) for s in m.samples)


def encode_raw(m: RawChunk) -> bytes:
    _require(m.count == len(m.samples), "range", "count passt nicht zur Liste")
    return _validated(lambda: HDR.pack(VERSION, TYPE_RAW, m.unit_id, m.boot_id)
                      + _RAW_FIX.pack(m.raw_id, m.ch, m.fmt, m.n_samples, m.t_first_us, m.lsb_na,
                                      m.offset, m.count)
                      + raw_payload(m), decode_raw)


# ---------------------------------------------------------------- s
_ST_FIX = struct.Struct("<IBBBBIQHHIBbH" "HHHHHHH" "BBBbHBBI")
_ST_CH = struct.Struct("<BfBi")
STATUS_LEN = HDR.size + _ST_FIX.size  # 66
HELLO_LEN = STATUS_LEN + N_CH * _ST_CH.size  # 146


def decode_status(data: bytes) -> Status:
    unit_id, boot_id = _check_header(data, TYPE_STATUS, STATUS_LEN)
    vals = _ST_FIX.unpack_from(data, 8)
    kind = vals[1]
    _require(kind <= STATUS_CHANGE, "range", f"kind = {kind}")
    adc_mode = vals[25]
    _require(adc_mode <= 2, "range", f"adc_mode = {adc_mode}")
    _check_total(data, HELLO_LEN if kind == STATUS_HELLO else STATUS_LEN)
    chans = []
    if kind == STATUS_HELLO:
        chans = [StatusChannel(*_ST_CH.unpack_from(data, STATUS_LEN + i * _ST_CH.size)) for i in range(N_CH)]
    names = [f.name for f in fields(Status)][2:-1]  # Reihenfolge = _ST_FIX
    return Status(unit_id=unit_id, boot_id=boot_id, channels=chans, **dict(zip(names, vals, strict=True)))


def encode_status(m: Status) -> bytes:
    _require(len(m.channels) == (N_CH if m.kind == STATUS_HELLO else 0), "range",
             "Kanalblöcke nur und vollständig bei kind = 1")
    return _validated(lambda: HDR.pack(VERSION, TYPE_STATUS, m.unit_id, m.boot_id)
                      + _ST_FIX.pack(*_astuple(m)[2:-1])
                      + b"".join(_ST_CH.pack(*_astuple(c)) for c in m.channels), decode_status)


# ---------------------------------------------------------------- Antwort auf POST
def decode_ack(data: bytes) -> Ack:
    _require(len(data) >= 8, "short", f"{len(data)} < 8 Byte")
    _require(len(data) in (8, 10), "length", f"{len(data)} Byte")
    ack_seq, cfg_ver, flags = struct.unpack_from("<IHH", data)
    next_offset = struct.unpack_from("<H", data, 8)[0] if len(data) == 10 else None
    return Ack(ack_seq, cfg_ver, flags, next_offset)


def encode_ack(m: Ack) -> bytes:
    tail = () if m.next_offset is None else (m.next_offset,)
    return _validated(lambda: struct.pack("<IHH" + "H" * len(tail), m.ack_seq, m.cfg_ver, m.flags, *tail),
                      decode_ack)


# ---------------------------------------------------------------- Zeitabgleich (Version 2)
_SYNC_REQ = struct.Struct("<BBHIIIQQ")
_SYNC_RESP = struct.Struct("<BBHIIQQQ")


def _check_sync(data: bytes, types: tuple[int, ...], size: int) -> None:
    _require(len(data) >= 2, "short", "kürzer als ver/type")
    _require(data[0] == SYNC_VERSION, "version", f"ver = {data[0]}")
    _require(data[1] in types, "type", f"type = {data[1]}")
    _check_total(data, size)


def decode_sync_request(data: bytes) -> SyncRequest:
    _check_sync(data, (SYNC_REQ, SYNC_FOLLOWUP), _SYNC_REQ.size)
    return SyncRequest(*_SYNC_REQ.unpack(data)[1:])


def encode_sync_request(m: SyncRequest) -> bytes:
    return _validated(lambda: _SYNC_REQ.pack(SYNC_VERSION, *_astuple(m)), decode_sync_request)


def decode_sync_response(data: bytes) -> SyncResponse:
    _check_sync(data, (SYNC_RESP,), _SYNC_RESP.size)
    return SyncResponse(*_SYNC_RESP.unpack(data)[2:])


def encode_sync_response(m: SyncResponse) -> bytes:
    return _validated(lambda: _SYNC_RESP.pack(SYNC_VERSION, SYNC_RESP, *_astuple(m)), decode_sync_response)


# ---------------------------------------------------------------- Konfiguration (CBOR-Teilmenge, FORMAT.md 7)
@dataclass
class CfgChannel:
    ch: int
    enabled: int | None = None
    pga: int | None = None
    cal_gain: float | None = None
    cal_offset: int | None = None
    thr_abs_ma: int | None = None
    thr_rel_permille: int | None = None
    raw_enabled: int | None = None


@dataclass
class CfgDet:
    w_half: int | None = None
    gap_half: int | None = None
    rest_ma: int | None = None
    rest_permille: int | None = None
    max_trans_ms: int | None = None


@dataclass
class CfgRaw:
    pre_samples: int | None = None
    post_samples: int | None = None
    max_per_hour: int | None = None


@dataclass
class CfgOp:
    rms_interval_ms: int | None = None
    sync_interval_s: int | None = None
    poll_idle_ms: int | None = None
    poll_active_ms: int | None = None
    bundle_ms: int | None = None
    status_interval_s: int | None = None
    max_payload: int | None = None


@dataclass
class Config:
    """Nur gesetzte Felder werden übertragen; None = Einheit behält ihren Wert."""

    cfg_ver: int
    channels: list[CfgChannel] = field(default_factory=list)
    det: CfgDet = field(default_factory=CfgDet)
    raw: CfgRaw = field(default_factory=CfgRaw)
    op: CfgOp = field(default_factory=CfgOp)


# Wertebereich je Feld: (kleinster, größter) für Ganzzahlen, "f32" für Gleitkomma.
_U8, _U16, _U32, _BOOL = (0, 0xFF), (0, 0xFFFF), (0, 0xFFFFFFFF), (0, 1)
_CFG_RULES: dict[type, list[Any]] = {
    CfgChannel: [(0, N_CH - 1), _BOOL, (1, 128), "f32", (-(1 << 31), (1 << 31) - 1), _U16, _U16, _BOOL],
    CfgDet: [_U8, _U8, _U16, _U16, _U16],
    CfgRaw: [_U16, _U16, _U16],
    CfgOp: [_U16, _U16, _U32, _U16, _U16, _U16, (64, MAX_PAYLOAD)],
}
_CFG_TOP = {0: "cfg_ver", 1: "channels", 2: "det", 3: "raw", 4: "op"}


class _CborReader:
    def __init__(self, data: bytes) -> None:
        self.d, self.i = data, 0

    def _take(self, n: int) -> bytes:
        _require(self.i + n <= len(self.d), "short", "CBOR abgeschnitten")
        b = self.d[self.i:self.i + n]
        self.i += n
        return b

    def head(self) -> tuple[int, int, int]:
        """(Haupttyp, Zusatzinfo, Wert); bei Gleitkomma ist Wert das Bitmuster."""
        ib = self._take(1)[0]
        major, add = ib >> 5, ib & 31
        if add < 24:
            return major, add, add
        _require(add <= 27, "range", "unbestimmte Länge nicht vorgesehen")
        return major, add, int.from_bytes(self._take(1 << (add - 24)), "big")

    def skip(self, depth: int) -> None:
        _require(depth < 4, "range", "zu tief verschachtelt")
        major, _, val = self.head()
        if major in (2, 3):
            self._take(val)
        elif major == 4:
            for _ in range(val):
                self.skip(depth + 1)
        elif major == 5:
            for _ in range(2 * val):
                self.skip(depth + 1)
        else:
            _require(major in (0, 1, 7), "range", f"Haupttyp {major} nicht vorgesehen")

    def uint(self) -> int:
        major, _, val = self.head()
        _require(major == 0, "range", "Ganzzahl ≥ 0 erwartet")
        return val

    def value(self, rule: Any) -> int | float:
        major, add, val = self.head()
        if rule == "f32":
            _require(major == 7 and add == 26, "range", "float32 erwartet")
            return struct.unpack(">f", val.to_bytes(4, "big"))[0]
        _require(major in (0, 1), "range", "Ganzzahl erwartet")
        v = val if major == 0 else -1 - val
        _require(rule[0] <= v <= rule[1], "range", f"Wert {v} außerhalb {rule}")
        return v

    def map_len(self) -> int:
        major, _, val = self.head()
        _require(major == 5, "range", "Abbildung erwartet")
        return val


def _decode_cfg_group(r: _CborReader, cls: type) -> Any:
    names = [f.name for f in fields(cls)]
    rules = _CFG_RULES[cls]
    vals: dict[str, Any] = {}
    for _ in range(r.map_len()):
        k = r.uint()
        if k < len(names):
            vals[names[k]] = r.value(rules[k])
        else:
            r.skip(1)
    if cls is CfgChannel:
        _require("ch" in vals, "range", "Kanaleintrag ohne ch")
    return cls(**vals)


def decode_config(data: bytes) -> Config:
    _require(len(data) <= MAX_PAYLOAD, "too_long", f"{len(data)} > {MAX_PAYLOAD} Byte")
    r = _CborReader(data)
    cfg = Config(cfg_ver=-1)
    for _ in range(r.map_len()):
        k = r.uint()
        name = _CFG_TOP.get(k)
        if name == "cfg_ver":
            cfg.cfg_ver = int(r.value(_U16))
        elif name == "channels":
            major, _, n = r.head()
            _require(major == 4 and n <= N_CH, "range", "Kanalliste")
            cfg.channels = [_decode_cfg_group(r, CfgChannel) for _ in range(n)]
        elif name is not None:
            setattr(cfg, name, _decode_cfg_group(r, type(getattr(cfg, name))))
        else:
            r.skip(1)
    _require(cfg.cfg_ver >= 0, "range", "cfg_ver fehlt")
    _require(r.i == len(data), "length", "Bytes nach dem Ende der Abbildung")
    return cfg


def _cbor_head(major: int, val: int) -> bytes:
    if val < 24:
        return bytes([major << 5 | val])
    for add, n in ((24, 1), (25, 2), (26, 4), (27, 8)):
        if val < 1 << (8 * n):
            return bytes([major << 5 | add]) + val.to_bytes(n, "big")
    raise ProtoError("range", "Ganzzahl zu groß")


def _cbor_value(v: int | float) -> bytes:
    if isinstance(v, float):
        return b"\xfa" + struct.pack(">f", v)
    return _cbor_head(0, v) if v >= 0 else _cbor_head(1, -1 - v)


def _cbor_group(obj: Any) -> bytes:
    """Abbildung der gesetzten Felder (Schlüssel = Feldnummer); b"" wenn keines gesetzt ist."""
    items = [(k, v) for k, v in enumerate(_astuple(obj)) if v is not None]
    if not items:
        return b""
    return _cbor_head(5, len(items)) + b"".join(_cbor_head(0, k) + _cbor_value(v) for k, v in items)


def _build_config(cfg: Config) -> bytes:
    parts = [_cbor_head(0, 0) + _cbor_value(cfg.cfg_ver)]
    if cfg.channels:
        parts.append(_cbor_head(0, 1) + _cbor_head(4, len(cfg.channels))
                     + b"".join(map(_cbor_group, cfg.channels)))
    for key, name in ((2, "det"), (3, "raw"), (4, "op")):
        g = _cbor_group(getattr(cfg, name))
        if g:
            parts.append(_cbor_head(0, key) + g)
    return _cbor_head(5, len(parts)) + b"".join(parts)


def encode_config(cfg: Config) -> bytes:
    return _validated(lambda: _build_config(cfg), decode_config)


def config_from_dict(d: dict[str, Any]) -> Config:
    return Config(cfg_ver=d["cfg_ver"], channels=[CfgChannel(**c) for c in d.get("channels", [])],
                  det=CfgDet(**d.get("det", {})), raw=CfgRaw(**d.get("raw", {})), op=CfgOp(**d.get("op", {})))


# ---------------------------------------------------------------- Hilfen
def _astuple(obj: Any) -> tuple[Any, ...]:
    """Flache Feldwerte (anders als dataclasses.astuple ohne Rekursion)."""
    return tuple(getattr(obj, f.name) for f in fields(obj))


def _validated(build: Callable[[], bytes], decoder: Callable[[bytes], Any]) -> bytes:
    """Baut die Nachricht und prüft sie mit dem Dekoder (gleiche Regeln in beide Richtungen)."""
    try:
        data = build()
    except (struct.error, OverflowError) as exc:  # Feldwert passt nicht in seine Breite
        raise ProtoError("range", str(exc)) from exc
    decoder(data)
    return data


DECODERS: dict[str, Callable[[bytes], Any]] = {
    "events": decode_events, "rms": decode_rms, "raw": decode_raw, "status": decode_status,
    "ack": decode_ack, "sync_req": decode_sync_request, "sync_resp": decode_sync_response,
    "config": decode_config,
}
ENCODERS: dict[str, Callable[[Any], bytes]] = {
    "events": encode_events, "rms": encode_rms, "raw": encode_raw, "status": encode_status,
    "ack": encode_ack, "sync_req": encode_sync_request, "sync_resp": encode_sync_response,
    "config": encode_config,
}


def from_dict(message: str, d: dict[str, Any]) -> Any:
    """Baut die Datenklasse einer Nachricht aus einem dict (Form wie in den Vektor-JSONs)."""
    if message == "events":
        return Events(**{**d, "events": [Event(**e) for e in d["events"]]})
    if message == "status":
        return Status(**{**d, "channels": [StatusChannel(**c) for c in d.get("channels", [])]})
    if message == "config":
        return config_from_dict(d)
    cls = {"rms": Rms, "raw": RawChunk, "ack": Ack, "sync_req": SyncRequest, "sync_resp": SyncResponse}
    return cls[message](**d)
