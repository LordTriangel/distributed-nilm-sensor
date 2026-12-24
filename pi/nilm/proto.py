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

VERSION = 1  # Messdaten über CoAP (FORMAT.md 1.2)
SYNC_VERSION = 2  # Zeitabgleich, zählt getrennt (FORMAT.md 8)
MAX_PAYLOAD = 512  # Byte, in beide Richtungen (FORMAT.md 1.1)
HDR = struct.Struct("<BBHI")  # Kopf: ver, type, unit_id, boot_id (FORMAT.md 1.2)

TYPE_EVENTS, TYPE_RMS, TYPE_RAW, TYPE_STATUS = 1, 2, 3, 4
SYNC_REQ, SYNC_RESP, SYNC_FOLLOWUP = 1, 2, 3  # type beim Zeitabgleich (FORMAT.md 8)
SEQ_NONE = 0xFFFFFFFF  # prev_seq: noch kein beantworteter Austausch

STATUS_REGULAR, STATUS_HELLO, STATUS_CHANGE = 0, 1, 2  # Status.kind (FORMAT.md 6)
N_CH = 8  # Messkanäle je Einheit
EVENT_REC_SIZE = 32  # Byte je Event (FORMAT.md 3)
EV_MAX = (MAX_PAYLOAD - 16) // EVENT_REC_SIZE  # 15 Events je Paket
RAW_FMT_INT24 = 0  # einziges Format in Version 1 (FORMAT.md 5)
RAW_MAX_COUNT = (MAX_PAYLOAD - 32) // 3  # 160 Abtastwerte je Stück

# Flags der Quittung (FORMAT.md 2): „bitte Status senden“ und „Zeitabgleich jetzt“.
ACK_STATUS_REQUEST = 1 << 0
ACK_SYNC_NOW = 1 << 1

# Fehlercodes in beiden Dekodern gleich (FORMAT.md 1.3), in C NILM_PROTO_E_*.
ERRORS = ("short", "length", "too_long", "version", "type", "range")


class ProtoError(ValueError):
    """Nachricht verletzt FORMAT.md; ``code`` ist einer der Werte aus ``ERRORS``."""

    def __init__(self, code: str, detail: str = "") -> None:
        """Baut die Fehlermeldung ``code: detail``.

        Args:
            code: einer der Werte aus ``ERRORS``.
            detail: Erläuterung für Log und CoAP-Antwort.
        """
        assert code in ERRORS
        super().__init__(f"{code}: {detail}" if detail else code)
        self.code = code


def _require(cond: bool, code: str, detail: str) -> None:
    """Wirft ``ProtoError(code, detail)``, wenn die Bedingung nicht erfüllt ist."""
    if not cond:
        raise ProtoError(code, detail)


# ---------------------------------------------------------------- Datentypen
@dataclass
class Event:
    """Ein erkannter Übergang auf einem Kanal, Datensatz aus FORMAT.md 3.

    Ströme in mA primär; u16-Werte sättigen bei 65 535.
    """

    t_start_us: int  # Beginn des Übergangs in Einheitenzeit, µs seit Start
    dur_ms: int  # Dauer in ms, 0xFFFF = Zeitüberschreitung
    ch: int  # Kanal 0 bis 7
    kind: int  # 1 steigend, 2 fallend
    flags: int  # Bits siehe FORMAT.md 3, in Python prep.F_*
    det: int  # Parametersatz des Detektors, 255 = Flanke am Prüfeingang
    i_pre_ma: int  # Effektivstrom vorher
    i_post_ma: int  # Effektivstrom nachher
    i_os_ma: int  # größter Effektivwert im Übergang
    i_peak_ma: int  # betragsgrößter Abtastwert (u32)
    raw_id: int  # Nummer des Rohdatenfensters, 0 = keines


@dataclass
class Events:
    """Paket ``POST e``: Events einer Epoche mit fortlaufenden Nummern (FORMAT.md 3)."""

    unit_id: int  # Kennung der Einheit
    boot_id: int  # Epoche der Einträge, nicht unbedingt die laufende (FORMAT.md 1.2)
    first_seq: int  # Nummer des ersten Events
    count: int  # Zahl der Events, 1 bis EV_MAX
    events: list[Event]  # Nummer des i-ten Events = first_seq + i

    @property
    def last_seq(self) -> int:
        """Nummer des letzten Events im Paket; diese quittiert der Pi."""
        return self.first_seq + self.count - 1


@dataclass
class Rms:
    """Paket ``POST r``: Dauerreihe der Effektivströme (FORMAT.md 4)."""

    unit_id: int  # Kennung der Einheit
    boot_id: int  # Epoche der Einträge
    seq: int  # Nummer des Pakets
    t_last_us: int  # Ende des letzten Intervalls, µs seit Start
    interval_ms: int  # Abstand der Zeitpunkte in ms, Standard 1000
    n: int  # Zahl der Zeitpunkte
    ch_mask: int  # Bit k = Kanal k enthalten
    values: list[int]  # zeitlich geordnet, je Zeitpunkt die gesetzten Kanäle aufsteigend

    def rows(self) -> list[tuple[int, dict[int, int]]]:
        """(t_us am Intervallende, {Kanal: mA}) je Zeitpunkt.

        Gegenstück zur Reihenfolge der Werte im Paket; die Zeiten laufen von ``t_last_us`` rückwärts.
        """
        chans = [c for c in range(N_CH) if self.ch_mask >> c & 1]
        k = len(chans)
        return [(self.t_last_us - (self.n - 1 - i) * self.interval_ms * 1000,
                 dict(zip(chans, self.values[i * k:(i + 1) * k])))
                for i in range(self.n)]


@dataclass
class RawChunk:
    """Paket ``POST w``: ein Stück eines Rohdatenfensters (FORMAT.md 5)."""

    unit_id: int  # Kennung der Einheit
    boot_id: int  # Epoche des Fensters
    raw_id: int  # Nummer des Fensters, nie 0
    ch: int  # Kanal 0 bis 7
    fmt: int  # Format der Werte, RAW_FMT_INT24
    n_samples: int  # Länge des ganzen Fensters in Abtastwerten
    t_first_us: int  # Zeit des ersten Werts im Fenster, µs seit Start
    lsb_na: float  # nA primär je LSB einschließlich Kalibrierung
    offset: int  # Index des ersten Werts in diesem Stück
    count: int  # Werte in diesem Stück, höchstens RAW_MAX_COUNT
    samples: list[int]  # int24 vorzeichenrichtig


@dataclass
class StatusChannel:
    """Kalibrierung eines Kanals im Hello (FORMAT.md 6, Kanalblock)."""

    pga: int  # PGA-Verstärkung
    cal_gain: float  # Kalibrierfaktor ohne Einheit
    enabled: int  # 1 = Kanal freigegeben
    cal_offset: int  # LSB


@dataclass
class Status:
    """Paket ``POST s``: Zustand der Einheit (FORMAT.md 6).

    Die Reihenfolge der Felder ist die des Pakets, ``decode_status`` und ``encode_status`` verlassen
    sich darauf. Die Zähler ``cnt_*`` laufen seit dem Start und über (u16), ausgewertet wird die
    Differenz.
    """

    unit_id: int  # Kennung der Einheit
    boot_id: int  # Epoche der Meldung
    seq: int  # Nummer der Statusmeldung
    kind: int  # STATUS_REGULAR, STATUS_HELLO oder STATUS_CHANGE
    state: int  # Betriebszustand, Klartext in monitor.STATES
    reset_reason: int  # Grund des letzten Neustarts, Tabelle in FORMAT.md 6
    soc_pct: int  # Ladestand in %, 255 = unbekannt
    uptime_s: int  # Laufzeit seit Start in s
    t_now_us: int  # Einheitenzeit beim Erzeugen, µs seit Start
    vbat_mv: int  # Akkuspannung in mV
    cfg_ver: int  # Konfigurationsstand, den die Einheit benutzt
    fw_ver: int  # Firmwareversion, je Byte Haupt/Neben/Patch/Build
    eh_on_pct: int  # Anteil der Zeit mit aktiver Ernte in %
    rssi_dbm: int  # Empfangspegel vom Parent in dBm, 127 = unbekannt
    parent_rloc16: int  # Kurzadresse des Parent im Thread-Netz
    cnt_crc: int  # CRC-Fehler der ADC-Rahmen
    cnt_lost_blocks: int  # verlorene Blöcke
    cnt_chain_restart: int  # Neuaufbauten der Erfassungskette
    cnt_overflow: int  # Ringüberläufe, Daten überschrieben
    cnt_tx_fail: int  # Sendefehler
    cnt_mac_retry: int  # MAC-Wiederholungen
    cnt_cca_fail: int  # „Kanal belegt“
    fill_ev_pct: int  # Füllstand des Event-Rings in %, noch nicht quittiert
    fill_rms_pct: int  # Füllstand des RMS-Rings in %
    fill_raw_pct: int  # Füllstand des Rohdaten-Rings in %
    temp_c: int  # Temperatur des nRF in °C
    filter_delay_us: int  # Filterlaufzeit in µs, von den Zeiten schon abgezogen
    adc_mode: int  # 0 VLP, 1 LP, 2 HR
    pwr_flags: int  # Bit 0 USB/Laden, Bits 1 bis 3 Störungen (FORMAT.md 6)
    fdata_mhz: int  # Datenrate des ADC in mHz (Millihertz), 4 kSPS = 4 000 000
    channels: list[StatusChannel] = field(default_factory=list)  # nur bei kind = 1, dann 8


@dataclass
class Ack:
    """Antwort des Pi auf jeden ``POST`` (FORMAT.md 2)."""

    ack_seq: int  # letzte Nummer des gespeicherten Pakets
    cfg_ver: int  # Sollstand der Konfiguration, 0 = keine hinterlegt
    flags: int  # ACK_STATUS_REQUEST | ACK_SYNC_NOW
    next_offset: int | None = None  # nur in der Antwort auf w


@dataclass
class SyncRequest:
    """Anfrage oder Nachtrag des Zeitabgleichs (FORMAT.md 8).

    t4 eines Austauschs kennt die Einheit erst nach dem Empfang der Antwort, deshalb reist es im
    nächsten Paket mit. Beim Nachtrag sind ``seq`` und ``t1_us`` ohne Bedeutung.
    """

    type: int  # 1 Anfrage, 3 Nachtrag
    unit_id: int  # Kennung der Einheit
    boot_id: int  # laufende Epoche
    seq: int  # Nummer dieses Austauschs, je Epoche ab 0
    prev_seq: int  # letzter beantworteter Austausch, SEQ_NONE = keiner
    t1_us: int  # Einheitenzeit unmittelbar vor dem Senden, µs
    prev_t4_us: int  # Einheitenzeit beim Empfang der Antwort auf prev_seq, µs


@dataclass
class SyncResponse:
    """Antwort des Pi im Zeitabgleich (FORMAT.md 8); die ersten vier Felder sind gespiegelt."""

    unit_id: int  # Kennung der Einheit
    boot_id: int  # Epoche der Anfrage
    seq: int  # Nummer des Austauschs
    t1_us: int  # Sendezeit der Anfrage, µs seit Start der Einheit
    t2_utc_ns: int  # Empfangszeit am Pi, ns seit 1970
    t3_utc_ns: int  # Sendezeit am Pi, ns seit 1970


# ---------------------------------------------------------------- Kopf
def peek_header(data: bytes) -> tuple[int, int, int, int]:
    """(ver, type, unit_id, boot_id) ohne weitere Prüfung; für Fehlermeldungen.

    Raises:
        ProtoError: ``short``, wenn weniger als 8 Byte da sind.
    """
    _require(len(data) >= HDR.size, "short", "kürzer als der Kopf")
    return HDR.unpack_from(data)


def _check_header(data: bytes, typ: int, fixed: int) -> tuple[int, int]:
    """Prüft Schritt 1 bis 5 aus FORMAT.md 1.3 und liefert (unit_id, boot_id).

    Args:
        data: ganze Nutzlast.
        typ: erwarteter ``type`` der Ressource.
        fixed: Länge des festen Teils in Byte, einschließlich Kopf.

    Raises:
        ProtoError: ``too_long``, ``short``, ``version`` oder ``type``.
    """
    _require(len(data) <= MAX_PAYLOAD, "too_long", f"{len(data)} > {MAX_PAYLOAD} Byte")
    ver, t, unit_id, boot_id = peek_header(data)
    _require(ver == VERSION, "version", f"ver = {ver}")
    _require(t == typ, "type", f"type = {t}, erwartet {typ}")
    _require(len(data) >= fixed, "short", f"{len(data)} < {fixed} Byte")
    return unit_id, boot_id


def _check_total(data: bytes, total: int) -> None:
    """Prüft die Gesamtlänge (FORMAT.md 1.3, Schritt 7): ``short`` bei zu wenig, ``length`` bei zu viel."""
    _require(len(data) >= total, "short", f"{len(data)} < {total} Byte")
    _require(len(data) == total, "length", f"{len(data)} > {total} Byte")


# ---------------------------------------------------------------- e
_EV_FIX = struct.Struct("<IBBH")
_EV_REC = struct.Struct("<QHBBBBHHHIII")


def decode_events(data: bytes) -> Events:
    """Dekodiert ``POST e`` (FORMAT.md 3).

    Raises:
        ProtoError: erster Verstoß in der Reihenfolge aus FORMAT.md 1.3.
    """
    unit_id, boot_id = _check_header(data, TYPE_EVENTS, 16)
    first_seq, count, rec_size, _ = _EV_FIX.unpack_from(data, 8)
    _require(count >= 1, "range", "count = 0")
    _require(rec_size == EVENT_REC_SIZE, "range", f"rec_size = {rec_size}")
    _check_total(data, 16 + count * EVENT_REC_SIZE)
    events = []
    for i in range(count):
        # [:11] lässt das reservierte Feld am Ende weg.
        e = Event(*_EV_REC.unpack_from(data, 16 + i * EVENT_REC_SIZE)[:11])
        _require(e.ch < N_CH, "range", f"ch = {e.ch}")
        _require(e.kind in (1, 2), "range", f"kind = {e.kind}")
        events.append(e)
    return Events(unit_id, boot_id, first_seq, count, events)


def encode_events(m: Events) -> bytes:
    """Kodiert ein Events-Paket (FORMAT.md 3).

    Raises:
        ProtoError: ``range``, wenn ``count`` oder ein Feldwert nicht passt.
    """
    _require(m.count == len(m.events), "range", "count passt nicht zur Liste")
    return _validated(lambda: HDR.pack(VERSION, TYPE_EVENTS, m.unit_id, m.boot_id)
                      + _EV_FIX.pack(m.first_seq, m.count, EVENT_REC_SIZE, 0)
                      + b"".join(_EV_REC.pack(*_astuple(e), 0) for e in m.events), decode_events)


# ---------------------------------------------------------------- r
_RMS_FIX = struct.Struct("<IQHBB")


def decode_rms(data: bytes) -> Rms:
    """Dekodiert ``POST r`` (FORMAT.md 4).

    Raises:
        ProtoError: erster Verstoß in der Reihenfolge aus FORMAT.md 1.3.
    """
    unit_id, boot_id = _check_header(data, TYPE_RMS, 24)
    seq, t_last_us, interval_ms, n, ch_mask = _RMS_FIX.unpack_from(data, 8)
    _require(n >= 1 and ch_mask != 0 and interval_ms >= 1, "range", "n, ch_mask oder interval_ms = 0")
    nval = n * ch_mask.bit_count()
    _check_total(data, 24 + 2 * nval)
    values = list(struct.unpack_from(f"<{nval}H", data, 24))
    return Rms(unit_id, boot_id, seq, t_last_us, interval_ms, n, ch_mask, values)


def encode_rms(m: Rms) -> bytes:
    """Kodiert ein RMS-Paket (FORMAT.md 4).

    Raises:
        ProtoError: ``range``, wenn die Zahl der Werte nicht zu ``n`` und ``ch_mask`` passt.
    """
    _require(len(m.values) == m.n * m.ch_mask.bit_count(), "range", "Zahl der Werte passt nicht")
    return _validated(lambda: HDR.pack(VERSION, TYPE_RMS, m.unit_id, m.boot_id)
                      + _RMS_FIX.pack(m.seq, m.t_last_us, m.interval_ms, m.n, m.ch_mask)
                      + struct.pack(f"<{len(m.values)}H", *m.values), decode_rms)


# ---------------------------------------------------------------- w
_RAW_FIX = struct.Struct("<IBBHQfHH")


def decode_raw(data: bytes) -> RawChunk:
    """Dekodiert ``POST w`` (FORMAT.md 5).

    Raises:
        ProtoError: erster Verstoß in der Reihenfolge aus FORMAT.md 1.3.
    """
    unit_id, boot_id = _check_header(data, TYPE_RAW, 32)
    raw_id, ch, fmt, n_samples, t_first_us, lsb_na, offset, count = _RAW_FIX.unpack_from(data, 8)
    _require(raw_id != 0 and ch < N_CH and fmt == RAW_FMT_INT24, "range", "raw_id, ch oder fmt")
    _require(count >= 1 and offset + count <= n_samples, "range", "offset/count außerhalb des Fensters")
    _check_total(data, 32 + 3 * count)
    samples = [int.from_bytes(data[32 + 3 * i:35 + 3 * i], "little", signed=True) for i in range(count)]
    return RawChunk(unit_id, boot_id, raw_id, ch, fmt, n_samples, t_first_us, lsb_na, offset, count, samples)


def raw_payload(m: RawChunk) -> bytes:
    """Abtastwerte des Stücks als int24 LE, wie sie in raw_windows.data liegen.

    3 Byte je Wert im Zweierkomplement; dieselbe Form wie im Paket.
    """
    return b"".join(s.to_bytes(3, "little", signed=True) for s in m.samples)


def encode_raw(m: RawChunk) -> bytes:
    """Kodiert ein Rohdatenstück (FORMAT.md 5).

    Raises:
        ProtoError: ``range``, z. B. bei einem Abtastwert außerhalb von int24.
    """
    _require(m.count == len(m.samples), "range", "count passt nicht zur Liste")
    return _validated(lambda: HDR.pack(VERSION, TYPE_RAW, m.unit_id, m.boot_id)
                      + _RAW_FIX.pack(m.raw_id, m.ch, m.fmt, m.n_samples, m.t_first_us, m.lsb_na,
                                      m.offset, m.count)
                      + raw_payload(m), decode_raw)


# ---------------------------------------------------------------- s
# Drei Gruppen wie in der Tabelle FORMAT.md 6: Zustand (Offset 8 bis 39), sieben Zähler (40 bis 53),
# Füllstände bis Datenrate (54 bis 65).
_ST_FIX = struct.Struct("<IBBBBIQHHIBbH" "HHHHHHH" "BBBbHBBI")
_ST_CH = struct.Struct("<BfBi")
STATUS_LEN = HDR.size + _ST_FIX.size  # 66
HELLO_LEN = STATUS_LEN + N_CH * _ST_CH.size  # 146


def decode_status(data: bytes) -> Status:
    """Dekodiert ``POST s`` (FORMAT.md 6).

    Raises:
        ProtoError: erster Verstoß in der Reihenfolge aus FORMAT.md 1.3.
    """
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
    """Kodiert eine Statusmeldung (FORMAT.md 6), beim Hello mit genau 8 Kanalblöcken.

    Raises:
        ProtoError: ``range``, wenn die Kanalblöcke nicht zu ``kind`` passen.
    """
    _require(len(m.channels) == (N_CH if m.kind == STATUS_HELLO else 0), "range",
             "Kanalblöcke nur und vollständig bei kind = 1")
    return _validated(lambda: HDR.pack(VERSION, TYPE_STATUS, m.unit_id, m.boot_id)
                      + _ST_FIX.pack(*_astuple(m)[2:-1])
                      + b"".join(_ST_CH.pack(*_astuple(c)) for c in m.channels), decode_status)


# ---------------------------------------------------------------- Antwort auf POST
def decode_ack(data: bytes) -> Ack:
    """Dekodiert die Quittung mit 8 Byte, bei ``w`` 10 Byte (FORMAT.md 2).

    Raises:
        ProtoError: ``short`` oder ``length``.
    """
    _require(len(data) >= 8, "short", f"{len(data)} < 8 Byte")
    _require(len(data) in (8, 10), "length", f"{len(data)} Byte")
    ack_seq, cfg_ver, flags = struct.unpack_from("<IHH", data)
    next_offset = struct.unpack_from("<H", data, 8)[0] if len(data) == 10 else None
    return Ack(ack_seq, cfg_ver, flags, next_offset)


def encode_ack(m: Ack) -> bytes:
    """Kodiert die Quittung; ``next_offset`` wird nur angehängt, wenn es gesetzt ist (FORMAT.md 2)."""
    tail = () if m.next_offset is None else (m.next_offset,)
    return _validated(lambda: struct.pack("<IHH" + "H" * len(tail), m.ack_seq, m.cfg_ver, m.flags, *tail),
                      decode_ack)


# ---------------------------------------------------------------- Zeitabgleich (Version 2)
_SYNC_REQ = struct.Struct("<BBHIIIQQ")
_SYNC_RESP = struct.Struct("<BBHIIQQQ")


def _check_sync(data: bytes, types: tuple[int, ...], size: int) -> None:
    """Prüft Version, Typ und genaue Länge eines Zeitabgleich-Pakets (FORMAT.md 8).

    Args:
        data: ganzes UDP-Paket.
        types: zulässige Werte von ``type``.
        size: verlangte Länge in Byte.
    """
    _require(len(data) >= 2, "short", "kürzer als ver/type")
    _require(data[0] == SYNC_VERSION, "version", f"ver = {data[0]}")
    _require(data[1] in types, "type", f"type = {data[1]}")
    _check_total(data, size)


def decode_sync_request(data: bytes) -> SyncRequest:
    """Dekodiert Anfrage oder Nachtrag (FORMAT.md 8).

    Raises:
        ProtoError: ``short``, ``version``, ``type`` oder ``length``.
    """
    _check_sync(data, (SYNC_REQ, SYNC_FOLLOWUP), _SYNC_REQ.size)
    return SyncRequest(*_SYNC_REQ.unpack(data)[1:])


def encode_sync_request(m: SyncRequest) -> bytes:
    """Kodiert Anfrage oder Nachtrag; auf dem Pi nur für Simulator und Tests gebraucht."""
    return _validated(lambda: _SYNC_REQ.pack(SYNC_VERSION, *_astuple(m)), decode_sync_request)


def decode_sync_response(data: bytes) -> SyncResponse:
    """Dekodiert die Antwort des Pi; auf dem Pi nur für Simulator und Tests gebraucht.

    Raises:
        ProtoError: ``short``, ``version``, ``type`` oder ``length``.
    """
    _check_sync(data, (SYNC_RESP,), _SYNC_RESP.size)
    return SyncResponse(*_SYNC_RESP.unpack(data)[2:])


def encode_sync_response(m: SyncResponse) -> bytes:
    """Kodiert die Antwort des Pi (FORMAT.md 8); ``t3_utc_ns`` steht an Offset 28."""
    return _validated(lambda: _SYNC_RESP.pack(SYNC_VERSION, SYNC_RESP, *_astuple(m)), decode_sync_response)


# ---------------------------------------------------------------- Konfiguration (CBOR-Teilmenge, FORMAT.md 7)
@dataclass
class CfgChannel:
    """Einstellungen eines Kanals, Schlüssel 1 der Konfiguration (FORMAT.md 7.2).

    In allen Cfg-Klassen ist die Feldnummer der CBOR-Schlüssel: neue Felder nur hinten anfügen.
    """

    ch: int  # Kanal 0 bis 7, Pflicht
    enabled: int | None = None  # 1 = Kanal messen
    pga: int | None = None  # PGA-Verstärkung, 1 bis 128
    cal_gain: float | None = None  # Kalibrierfaktor, muss ein float sein
    cal_offset: int | None = None  # Offset in LSB
    thr_abs_ma: int | None = None  # Ansprechschwelle absolut in mA
    thr_rel_permille: int | None = None  # Ansprechschwelle relativ in ‰
    raw_enabled: int | None = None  # 1 = Rohdatenfenster für diesen Kanal


@dataclass
class CfgDet:
    """Parameter der Ereigniserkennung, Schlüssel 2 (FORMAT.md 7.2)."""

    w_half: int | None = None  # Fensterlänge W in Halbschritten
    gap_half: int | None = None  # Lücke G in Halbschritten
    rest_ma: int | None = None  # Ruhekriterium in mA
    rest_permille: int | None = None  # Ruhekriterium in ‰
    max_trans_ms: int | None = None  # Höchstdauer eines Übergangs in ms


@dataclass
class CfgRaw:
    """Parameter der Rohdatenfenster, Schlüssel 3 (FORMAT.md 7.2)."""

    pre_samples: int | None = None  # Abtastwerte vor dem Event
    post_samples: int | None = None  # Abtastwerte nach dem Event
    max_per_hour: int | None = None  # Höchstzahl der Fenster je Stunde


@dataclass
class CfgOp:
    """Betriebsparameter, Schlüssel 4 (FORMAT.md 7.2)."""

    rms_interval_ms: int | None = None  # Intervall der Dauerreihe in ms
    sync_interval_s: int | None = None  # Abstand der Zeitabgleich-Serien in s
    poll_idle_ms: int | None = None  # Poll-Periode in Ruhe in ms
    poll_active_ms: int | None = None  # Poll-Periode bei Übertragungen in ms
    bundle_ms: int | None = None  # Wartezeit zum Bündeln von Events in ms
    status_interval_s: int | None = None  # Abstand der Statusmeldungen in s
    max_payload: int | None = None  # größte Nutzlast der Einheit in Byte, 146 bis 512


@dataclass
class Config:
    """Nur gesetzte Felder werden übertragen; None = Einheit behält ihren Wert.

    Gegenstück zur obersten Ebene der CBOR-Abbildung (FORMAT.md 7.2).
    """

    cfg_ver: int  # Stand, vergibt der Pi fortlaufend je Einheit
    channels: list[CfgChannel] = field(default_factory=list)  # nur die geänderten Kanäle, höchstens 8
    det: CfgDet = field(default_factory=CfgDet)  # Ereigniserkennung
    raw: CfgRaw = field(default_factory=CfgRaw)  # Rohdatenfenster
    op: CfgOp = field(default_factory=CfgOp)  # Betrieb


# Wertebereich je Feld: (kleinster, größter) für Ganzzahlen, "f32" für Gleitkomma.
_U8, _U16, _U32, _BOOL = (0, 0xFF), (0, 0xFFFF), (0, 0xFFFFFFFF), (0, 1)
# Je Klasse eine Regel pro Feld, in der Reihenfolge der Felder.
_CFG_RULES: dict[type, list[Any]] = {
    CfgChannel: [(0, N_CH - 1), _BOOL, (1, 128), "f32", (-(1 << 31), (1 << 31) - 1), _U16, _U16, _BOOL],
    CfgDet: [_U8, _U8, _U16, _U16, _U16],
    CfgRaw: [_U16, _U16, _U16],
    CfgOp: [_U16, _U16, _U32, _U16, _U16, _U16, (HELLO_LEN, MAX_PAYLOAD)],  # darunter passt kein Hello
}
# Schlüssel der obersten Ebene (FORMAT.md 7.2)
_CFG_TOP = {0: "cfg_ver", 1: "channels", 2: "det", 3: "raw", 4: "op"}


class _CborReader:
    """Liest die CBOR-Teilmenge aus FORMAT.md 7.1 fortlaufend; ``i`` ist die Leseposition in Byte.

    Ein eigener kleiner Leser statt einer Bibliothek: er lehnt alles ab, was nicht zur Teilmenge gehört.
    """

    def __init__(self, data: bytes) -> None:
        """Beginnt am Anfang der Nutzlast."""
        self.d, self.i = data, 0

    def _take(self, n: int) -> bytes:
        """Liefert die nächsten n Byte; ``short``, wenn sie fehlen."""
        _require(self.i + n <= len(self.d), "short", "CBOR abgeschnitten")
        b = self.d[self.i:self.i + n]
        self.i += n
        return b

    def head(self) -> tuple[int, int, int]:
        """(Haupttyp, Zusatzinfo, Wert); bei Gleitkomma ist Wert das Bitmuster.

        Raises:
            ProtoError: ``range`` bei unbestimmter Länge, ``short``, wenn Bytes fehlen.
        """
        ib = self._take(1)[0]
        # Erstes Byte: oben 3 Bit Haupttyp, unten 5 Bit Zusatzinfo. Bis 23 steht der Wert darin selbst, 24 bis
        # 27 bedeuten 1, 2, 4 oder 8 Folgebytes.
        major, add = ib >> 5, ib & 31
        if add < 24:
            return major, add, add
        _require(add <= 27, "range", "unbestimmte Länge nicht vorgesehen")
        return major, add, int.from_bytes(self._take(1 << (add - 24)), "big")

    def skip(self, depth: int) -> None:
        """Überspringt einen Wert samt Inhalt, damit neue Schlüssel alte Leser nicht stören.

        Args:
            depth: Verschachtelungstiefe; ab 4 wird abgewiesen (FORMAT.md 7.1).
        """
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
        """Liest eine nicht negative Ganzzahl, hier als Schlüssel einer Abbildung."""
        major, _, val = self.head()
        _require(major == 0, "range", "Ganzzahl ≥ 0 erwartet")
        return val

    def value(self, rule: Any) -> int | float:
        """Liest einen Wert und prüft ihn gegen seine Regel.

        Args:
            rule: (kleinster, größter) für Ganzzahlen oder ``"f32"``.

        Raises:
            ProtoError: ``range`` bei falschem Typ oder Wert außerhalb des Bereichs.
        """
        major, add, val = self.head()
        if rule == "f32":
            _require(major == 7 and add == 26, "range", "float32 erwartet")
            return struct.unpack(">f", val.to_bytes(4, "big"))[0]
        _require(major in (0, 1), "range", "Ganzzahl erwartet")
        # Haupttyp 1 kodiert negative Zahlen als −1 − n.
        v = val if major == 0 else -1 - val
        _require(rule[0] <= v <= rule[1], "range", f"Wert {v} außerhalb {rule}")
        return v

    def map_len(self) -> int:
        """Liest den Beginn einer Abbildung und liefert die Zahl ihrer Paare."""
        major, _, val = self.head()
        _require(major == 5, "range", "Abbildung erwartet")
        return val


def _decode_cfg_group(r: _CborReader, cls: type) -> Any:
    """Liest eine Abbildung in eine der Cfg-Klassen; unbekannte Schlüssel werden übersprungen.

    Args:
        r: Leser, steht am Beginn der Abbildung.
        cls: ``CfgChannel``, ``CfgDet``, ``CfgRaw`` oder ``CfgOp``.
    """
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
    """Dekodiert die Konfiguration (FORMAT.md 7); nicht übertragene Felder sind None.

    Raises:
        ProtoError: ``too_long``, ``short``, ``length`` oder ``range`` (auch ohne ``cfg_ver``).
    """
    _require(len(data) <= MAX_PAYLOAD, "too_long", f"{len(data)} > {MAX_PAYLOAD} Byte")
    r = _CborReader(data)
    # −1 steht für „noch nicht gelesen“ und wird am Ende geprüft.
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
    """Kodiert Haupttyp und Wert in der kürzesten Form (FORMAT.md 7.1)."""
    if val < 24:
        return bytes([major << 5 | val])
    for add, n in ((24, 1), (25, 2), (26, 4), (27, 8)):
        if val < 1 << (8 * n):
            return bytes([major << 5 | add]) + val.to_bytes(n, "big")
    raise ProtoError("range", "Ganzzahl zu groß")


def _cbor_value(v: int | float) -> bytes:
    """Kodiert eine Zahl: float immer als float32, sonst als Ganzzahl."""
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
    """Setzt die oberste Abbildung zusammen, Schlüssel aufsteigend, leere Gruppen weggelassen."""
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
    """Kodiert eine Konfiguration (FORMAT.md 7).

    Raises:
        ProtoError: ``range`` bei unzulässigem Wert, ``too_long`` über 512 Byte.
    """
    return _validated(lambda: _build_config(cfg), decode_config)


def config_from_dict(d: dict[str, Any]) -> Config:
    """Baut eine ``Config`` aus einem dict, z. B. aus der JSON-Datei von ``nilm config push``.

    ``cal_gain`` darf eine Ganzzahl sein: JSON unterscheidet 1 und 1.0 nicht, die Übertragung schon.

    Raises:
        KeyError: ``cfg_ver`` fehlt.
        TypeError: unbekannter Feldname oder Kanal ohne ``ch``.
    """
    channels = [CfgChannel(**c) for c in d.get("channels", [])]
    for ch in channels:
        if type(ch.cal_gain) is int:  # nicht isinstance: true ist in Python auch eine Ganzzahl
            ch.cal_gain = float(ch.cal_gain)
    return Config(cfg_ver=d["cfg_ver"], channels=channels,
                  det=CfgDet(**d.get("det", {})), raw=CfgRaw(**d.get("raw", {})), op=CfgOp(**d.get("op", {})))


# ---------------------------------------------------------------- Hilfen
def _astuple(obj: Any) -> tuple[Any, ...]:
    """Flache Feldwerte (anders als dataclasses.astuple ohne Rekursion)."""
    return tuple(getattr(obj, f.name) for f in fields(obj))


def _validated(build: Callable[[], bytes], decoder: Callable[[bytes], Any]) -> bytes:
    """Baut die Nachricht und prüft sie mit dem Dekoder (gleiche Regeln in beide Richtungen).

    Args:
        build: baut die Bytes.
        decoder: passende ``decode_*``-Funktion.

    Raises:
        ProtoError: ``range``, wenn ein Wert nicht in sein Feld passt, sonst der Code des Dekoders.
    """
    try:
        data = build()
    except (struct.error, OverflowError) as exc:  # Feldwert passt nicht in seine Breite
        raise ProtoError("range", str(exc)) from exc
    decoder(data)
    return data


# Zugriff über den Namen aus dem Feld "message" der Testvektoren (FORMAT.md 9).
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
    """Baut die Datenklasse einer Nachricht aus einem dict (Form wie in den Vektor-JSONs).

    Args:
        message: Name der Nachricht wie in ``DECODERS``.
        d: Feldwerte.
    """
    if message == "events":
        return Events(**{**d, "events": [Event(**e) for e in d["events"]]})
    if message == "status":
        return Status(**{**d, "channels": [StatusChannel(**c) for c in d.get("channels", [])]})
    if message == "config":
        return config_from_dict(d)
    cls = {"rms": Rms, "raw": RawChunk, "ack": Ack, "sync_req": SyncRequest, "sync_resp": SyncResponse}
    return cls[message](**d)
