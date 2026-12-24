#!/usr/bin/env python3
"""Einheiten-Simulator: erzeugt echten CoAP- und Zeitabgleich-Verkehr wie eine Sensoreinheit.

Gedacht für kleine Ende-zu-Ende-Tests gegen ``nilm ingest`` und ``nilm timed``
(T-NET-1/2 im Kleinen, Softwareplan 10.3) ohne Hardware. Nachgebildet werden:

- Flash-Ring ``ev_log`` mit begrenzter Größe: Überlauf verwirft die ältesten
  noch nicht quittierten Events (Lücke in seq, der Pi zählt sie).
- Quittungsstand im „RRAM“ nur alle ``persist_every`` Quittungen gespeichert:
  nach einem Neustart sendet die Einheit schon Quittiertes erneut (Duplikate).
- Neustarts mit neuer ``boot_id`` und neu beginnender Einheitenuhr; alte
  Einträge gehen mit ihrer alten ``boot_id`` hinaus, Bündel nie über Epochen.
- Verluste: Anfrage geht verloren (``loss_req``) oder Antwort geht verloren
  (``loss_resp``, der Pi hat dann schon geschrieben).
- Uhrdrift der Einheit (Standard +45 ppm, gemessen am XIAO, Plan 8.1).
- Rohdatenfenster in Stücken mit Fortsetzung an ``next_offset``.
- Konfiguration: nennt eine Quittung einen anderen ``cfg_ver``, holt die Einheit
  ihn mit ``GET c`` und meldet sich mit neuem Hello. Auf ihr Verhalten wirkt nur
  ``op.max_payload``; die übrigen Werte werden gespeichert, Kalibrierung und Stand
  auch gemeldet.
- Aufträge in der Quittung: „Status senden“ und „Zeitabgleich jetzt“.

Benötigt das Pi-Paket (``pip install -e pi``). Beispiel gegen lokale Dienste:
    nilm ingest --db /tmp/n/nilm.db --host ::1 &
    nilm timed --db /tmp/n/nilm.db --host ::1 --no-sync-check &
    python3 tools/unit_sim.py --host ::1 --events 1000 --loss-req 0.15 --loss-resp 0.15 --restarts 3
"""

from __future__ import annotations

import argparse
import asyncio
import json
import random
import socket
import time
from collections import deque
from dataclasses import asdict, dataclass, field, fields
from typing import Any

import aiocoap
from aiocoap.numbers.constants import TransportTuning
from nilm import proto

BOOT_LEAD_NS = 60 * 10**9   # Laufzeit beim ersten Event: eine RMS-Reihe reicht 30 s zurück, Zeiten sind u64
SYNC_HOLD_S = 10.0          # Pause nach einer Serie ohne Antwort (FORMAT.md 2)
LSB_NA = 8941.0             # nA je LSB, Nennwert bei Gain 1


class Rejected(Exception):
    """Der Pi hat die Nutzlast mit 4.00 abgewiesen."""


@dataclass
class SimParams:
    """Einstellungen eines Laufs; jedes Feld ist zugleich eine Option der Kommandozeile."""

    unit_id: int = 1
    host: str = "::1"
    coap_port: int = 5683
    sync_port: int = 5690
    events: int = 200
    restarts: int = 0              # Neustarts, gleichmäßig über den Lauf verteilt
    offline_events: int = 0        # so viele Events entstehen, bevor die Einheit das Netz erreicht
    ring_events: int = 13_000      # Kapazität ev_log an noch nicht quittierten Events (Plan 4.7)
    loss_req: float = 0.0          # Wahrscheinlichkeit 0–1, dass die Anfrage verloren geht
    loss_resp: float = 0.0         # dito für die Antwort, nachdem der Pi geschrieben hat
    drift_ppm: float = 45.0
    bundle_max: int = 14           # Events je Paket, Vorgabe für die Firmware (FORMAT.md 3)
    rms_every: int = 50            # je n Events ein RMS-Paket (30 s × 8 Kanäle)
    raw_every: int = 10            # jedes n-te Event mit Rohdatenfenster, 0 = keine
    raw_samples: int = 960         # 40 + 200 ms bei 4 kSPS
    sync_every: int = 100          # je n Events eine Serie, 0 = nie, auch nicht auf Anforderung
    sync_burst: int = 8            # Anfragen je Serie
    sync_gap_s: float = 0.15       # mittlerer Abstand, gestreut um ±20 %
    ack_timeout: float = 2.0       # Plan 4.8: mAckTimeout 2000 ms, eine Wiederholung
    retry_delay: float = 0.5       # s bis zur nächsten Wiederholung
    persist_every: int = 5         # Quittungsstand nach so vielen Quittungen sichern
    seed: int = 1                  # Startwert des Zufallsgenerators


@dataclass
class SimStats:
    """Zähler und Wahrheit eines Laufs, zum Vergleich mit dem Inhalt der Datenbank."""

    boots: list[int] = field(default_factory=list)
    generated: list[tuple[int, int]] = field(default_factory=list)   # (boot_id, seq)
    created_utc_ns: list[int] = field(default_factory=list)          # Pi-Uhr beim Erzeugen, je Event
    dropped: list[int] = field(default_factory=list)                 # seq durch Überlauf verloren
    posts: int = 0                 # Versuche einschließlich der simulierten Verluste
    failed_posts: int = 0          # echte Fehler: Zeitüberschreitung, Netz
    lost_req: int = 0
    lost_resp: int = 0
    rejected: int = 0              # nach drei 4.00 verworfen
    bad_acks: int = 0              # 2.04 ohne lesbare oder mit falscher Quittung, wird wiederholt
    configs: int = 0               # übernommene Konfigurationen
    raw_windows: int = 0           # vollständig quittiert
    rms_entries: int = 0           # RMS-Reihen; bei kleinem max_payload mehrere Pakete je Reihe
    sync_answered: int = 0
    sync_requests: int = 0


@dataclass
class _Window:
    """Rohdatenfenster im Ring ``raw_log``, wird in Stücken gesendet (FORMAT.md 5)."""

    boot_id: int
    raw_id: int
    ch: int
    t_first_us: int
    samples: list[int]
    lsb_na: float                  # Stand beim Event: eine neue Kalibrierung ändert alte Fenster nicht
    offset: int = 0                # flüchtig, nach Neustart 0; der Pi sagt next_offset


class UnitSim:
    """Eine simulierte Sensoreinheit; ``run()`` fährt den ganzen Lauf.

    Attribute unter „Flash“ überstehen ``reboot()``, die unter „flüchtig“ nicht.
    """

    def __init__(self, p: SimParams) -> None:
        """Einheit mit leerem Flash anlegen; gestartet wird sie erst in ``run()``.

        Args:
            p: Einstellungen; ``p.seed`` macht Verluste und Messwerte wiederholbar.
        """
        self.p = p
        self.rng = random.Random(p.seed)
        self.stats = SimStats()
        # CoAP-Zeiten wie in der Firmware; der Zufallsfaktor 1,0 hält die Wartezeit fest
        self.tuning = type("SimTuning", (TransportTuning,), {
            "ACK_TIMEOUT": p.ack_timeout, "ACK_RANDOM_FACTOR": 1.0, "MAX_RETRANSMIT": 1})()
        self.ctx: aiocoap.Context | None = None
        # „Flash“: überlebt Neustarts
        self.ev_log: deque[tuple[int, int, proto.Event]] = deque()   # (seq, boot_id, Event), seq > acked_flash
        self.next_seq = {"e": 1, "r": 1, "s": 1}
        self.next_raw_id = 1
        self.acked_flash = 0
        # Werkseinstellung (cfg_ver 0), Offsets wie an echten Kanälen verschieden
        self.cfg = proto.Config(0, [proto.CfgChannel(ch, 1, 1, 1.0, self.rng.randrange(-2300, 2300))
                                    for ch in range(proto.N_CH)], op=proto.CfgOp(max_payload=proto.MAX_PAYLOAD))
        self.rms_queue: deque[proto.Rms] = deque()
        self.raw_queue: deque[_Window] = deque()
        # flüchtig
        self.acked_ram = 0                       # letzte quittierte Event-Nummer
        self.acks_since_persist = 0
        self.boot_id = 0
        self.boot_mono = 0
        self.hello_due = False
        self.status_due = False
        self.cfg_wanted = 0                      # Stand, den der Pi angekündigt hat; 0 = nichts zu holen
        self.cfg_refused = 0                     # Stand, den die Einheit nicht annehmen kann
        self.sync_due = False
        self.sync_hold = 0.0                     # vorher keine Serie, Zeit nach time.monotonic()
        self.sync_seq = 0                        # die drei Werte wie struct tsync in der Firmware
        self.prev_seq, self.prev_t4 = proto.SEQ_NONE, 0

    # ------------------------------------------------------------ Uhr und Neustart
    def now_us(self, mono_ns: int | None = None) -> int:
        """Einheitenzeit in µs seit dem letzten Neustart, mit der eingestellten Uhrdrift.

        Args:
            mono_ns: Zeitpunkt nach ``time.monotonic_ns()``, None = jetzt.
        """
        mono_ns = time.monotonic_ns() if mono_ns is None else mono_ns
        return int((mono_ns - self.boot_mono) / 1000 * (1 + self.p.drift_ppm * 1e-6))

    def reboot(self) -> None:
        """Neustart nachbilden: neue ``boot_id``, neue Uhr, flüchtiger Zustand verloren.

        Der Quittungsstand fällt auf den zuletzt gespeicherten zurück; bereits Quittiertes geht deshalb
        noch einmal hinaus.
        """
        old = self.boot_id
        while self.boot_id in (0, old):          # 0 und die alte Kennung ausschließen
            self.boot_id = self.rng.getrandbits(32)
        self.boot_mono = time.monotonic_ns() - BOOT_LEAD_NS
        self.acked_ram = self.acked_flash        # RAM-Stand verloren
        self.acks_since_persist = 0
        self.sync_seq = 0
        self.prev_seq, self.prev_t4 = proto.SEQ_NONE, 0
        self.cfg_wanted = self.cfg_refused = 0
        self.sync_hold = 0.0
        for w in self.raw_queue:
            w.offset = 0
        self.hello_due = True                      # Hello und erste Serie (Plan 4.8 ANMELDEN, ZEIT)
        self.sync_due = bool(self.p.sync_every)
        self.stats.boots.append(self.boot_id)

    # ------------------------------------------------------------ Daten erzeugen
    def make_event(self, mono_ns: int | None = None) -> None:
        """Ein Schaltereignis mit Zufallswerten in ``ev_log`` legen, jedes ``raw_every``-te mit Rohdaten.

        Ist der Ring voll, fällt das älteste noch nicht quittierte Event weg (``stats.dropped``).

        Args:
            mono_ns: Zeitpunkt nach ``time.monotonic_ns()``, None = jetzt. Damit können mehrere Einheiten
                dasselbe Schalten sehen.
        """
        mono_ns = time.monotonic_ns() if mono_ns is None else mono_ns
        seq = self.next_seq["e"]
        self.next_seq["e"] += 1
        t = self.now_us(mono_ns)
        raw_id = 0
        ch = self.rng.randrange(proto.N_CH)
        if self.p.raw_every and seq % self.p.raw_every == 0:
            raw_id = self.next_raw_id
            self.next_raw_id += 1
            # Fenster beginnt 40 ms vor dem Event, Rohwerte über den ganzen int24-Bereich
            self.raw_queue.append(_Window(self.boot_id, raw_id, ch, max(0, t - 40_000),
                                          [self.rng.randrange(-(1 << 23), 1 << 23) for _ in range(self.p.raw_samples)],
                                          LSB_NA * self.cfg.channels[ch].cal_gain / self.cfg.channels[ch].pga))
        i_pre = self.rng.randrange(0, 3000)
        i_post = self.rng.randrange(0, 3000)
        ev = proto.Event(t, self.rng.randrange(20, 2000), ch, 1 if i_post > i_pre else 2,
                         proto_flags(raw_id), self.cfg.cfg_ver % 255, i_pre, i_post, max(i_pre, i_post) + 50,
                         4 * max(i_pre, i_post), raw_id)
        self.ev_log.append((seq, self.boot_id, ev))
        self.stats.generated.append((self.boot_id, seq))
        self.stats.created_utc_ns.append(time.time_ns() - (time.monotonic_ns() - mono_ns))
        first = self._first_unacked()
        if len(self.ev_log) - first > self.p.ring_events:  # Überlauf: ältester nicht quittierter fällt weg
            self.stats.dropped.append(self.ev_log[first][0])
            del self.ev_log[first]

    def _first_unacked(self) -> int:
        """Index des ersten noch nicht quittierten Eintrags (davor liegen nur wenige, Plan 4.7)."""
        i = 0
        while i < len(self.ev_log) and self.ev_log[i][0] <= self.acked_ram:
            i += 1
        return i

    def make_rms(self) -> None:
        """Eine RMS-Reihe mit Zufallswerten ablegen: 30 Zeitpunkte zu 1 s, alle 8 Kanäle (504 Byte)."""
        seq = self.next_seq["r"]
        self.next_seq["r"] += 1
        values = [self.rng.randrange(0, 5000) for _ in range(30 * proto.N_CH)]
        self.rms_queue.append(proto.Rms(self.p.unit_id, self.boot_id, seq, self.now_us(), 1000, 30, 0xFF, values))

    def status(self, kind: int) -> proto.Status:
        """Statusmeldung mit plausiblen Festwerten bauen; verbraucht eine Statusnummer.

        Args:
            kind: ``proto.STATUS_*``; beim Hello kommen die 8 Kanalblöcke dazu.

        Returns:
            Meldung zum Kodieren.
        """
        seq = self.next_seq["s"]
        self.next_seq["s"] += 1
        chans = [proto.StatusChannel(c.pga, c.cal_gain, c.enabled, c.cal_offset)
                 for c in self.cfg.channels] if kind == proto.STATUS_HELLO else []
        t = self.now_us()
        unacked = len(self.ev_log) - self._first_unacked()
        return proto.Status(
            unit_id=self.p.unit_id, boot_id=self.boot_id, seq=seq, kind=kind, state=2, reset_reason=1,
            soc_pct=80, uptime_s=t // 1_000_000, t_now_us=t, vbat_mv=3900, cfg_ver=self.cfg.cfg_ver, fw_ver=0x00010000,
            eh_on_pct=0, rssi_dbm=-70, parent_rloc16=0x5C00, cnt_crc=0, cnt_lost_blocks=0, cnt_chain_restart=0,
            cnt_overflow=len(self.stats.dropped) & 0xFFFF, cnt_tx_fail=self.stats.failed_posts & 0xFFFF,
            cnt_mac_retry=0, cnt_cca_fail=0, fill_ev_pct=min(100, 100 * unacked // self.p.ring_events),
            fill_rms_pct=0, fill_raw_pct=0, temp_c=25, filter_delay_us=409, adc_mode=2, pwr_flags=0,
            fdata_mhz=4_000_000, channels=chans)

    # ------------------------------------------------------------ Senden
    async def _request(self, code: aiocoap.Code, path: str, payload: bytes = b"") -> aiocoap.Message | None:
        """Ein CoAP-Austausch mit simulierten Verlusten.

        Args:
            code: ``aiocoap.GET`` oder ``aiocoap.POST``.
            path: Ressource, bei ``GET`` samt Abfrage.
            payload: Kodierte Nutzlast.

        Returns:
            Antwort des Pi oder None (Verlust, Zeitüberschreitung).
        """
        assert self.ctx is not None
        if self.rng.random() < self.p.loss_req:
            self.stats.lost_req += 1
            await asyncio.sleep(0)               # andere Aufgaben laufen lassen
            return None
        msg = aiocoap.Message(code=code, payload=payload, transport_tuning=self.tuning,
                              uri=f"coap://{_uri_host(self.p.host)}:{self.p.coap_port}/{path}")
        try:
            resp = await asyncio.wait_for(self.ctx.request(msg).response, 3 * self.p.ack_timeout + 1)
        except (TimeoutError, aiocoap.error.Error, OSError):
            self.stats.failed_posts += 1
            return None
        if self.rng.random() < self.p.loss_resp:
            self.stats.lost_resp += 1
            return None
        return resp

    async def post(self, path: str, payload: bytes) -> proto.Ack | None:
        """Nutzlast senden und Quittung lesen; None = keine verwertbare Antwort, später wiederholen.

        Args:
            path: Ressource ``e``, ``r``, ``w`` oder ``s``.
            payload: Kodierte Nutzlast.

        Returns:
            Quittung des Pi oder None (Verlust, Zeitüberschreitung, 5.03, unlesbare Quittung).

        Raises:
            Rejected: Der Pi hat die Nutzlast mit 4.00 abgewiesen.
        """
        self.stats.posts += 1
        resp = await self._request(aiocoap.POST, path, payload)
        if resp is None:
            return None
        if resp.code == aiocoap.BAD_REQUEST:
            raise Rejected(repr(resp.payload))
        if resp.code != aiocoap.CHANGED:
            return None  # 5.03: später erneut
        try:
            return proto.decode_ack(resp.payload)
        except proto.ProtoError:
            # Kein 4.00: die Nutzlast war in Ordnung und darf nicht nach drei Versuchen verworfen werden.
            self.stats.bad_acks += 1
            return None

    async def exchange(self, path: str, payload: bytes, expect: int | None = None) -> proto.Ack | None:
        """Wiederholt bis zur Quittung (Plan 4.8: nie verwerfen); 4.00 nach 3 Versuchen verwerfen.

        Merkt die Aufträge aus der Quittung vor (Status senden, Zeitabgleich jetzt, neue Konfiguration);
        ausgeführt werden sie in ``flush``.

        Args:
            path: Ressource wie bei ``post``.
            payload: Kodierte Nutzlast.
            expect: Nummer, die der Pi quittieren muss. Eine andere heißt, er hat nicht alles gespeichert.

        Returns:
            Quittung, oder None, wenn die Nachricht verworfen wurde (``stats.rejected``).
        """
        bad = 0
        while True:
            try:
                ack = await self.post(path, payload)
            except Rejected:
                bad += 1
                if bad >= 3:
                    self.stats.rejected += 1
                    return None
                continue
            if ack is not None:
                self.status_due |= bool(ack.flags & proto.ACK_STATUS_REQUEST)
                self.sync_due |= bool(ack.flags & proto.ACK_SYNC_NOW and self.p.sync_every)
                if ack.cfg_ver not in (0, self.cfg.cfg_ver, self.cfg_refused):
                    self.cfg_wanted = ack.cfg_ver
                if expect is None or ack.ack_seq == expect:
                    return ack
                self.stats.bad_acks += 1
            await asyncio.sleep(self.p.retry_delay)

    def _note_ack(self, seq: int) -> None:
        """Events bis ``seq`` als quittiert merken; alle ``persist_every`` Quittungen im „Flash“ sichern.

        Erst mit dem Sichern verschwinden die Einträge aus dem Ring.
        """
        self.acked_ram = max(self.acked_ram, seq)
        self.acks_since_persist += 1
        if self.acks_since_persist >= self.p.persist_every:
            self.acked_flash = self.acked_ram
            self.acks_since_persist = 0
            while self.ev_log and self.ev_log[0][0] <= self.acked_flash:
                self.ev_log.popleft()

    async def flush(self) -> None:
        """Alles Wartende senden, Rangfolge wie ``net_plan_next()`` in der Firmware.

        Nach jedem Schritt wird neu entschieden, damit ein Auftrag aus einer Quittung vor den restlichen
        Daten an die Reihe kommt. Kehrt erst zurück, wenn alles quittiert oder verworfen ist.
        """
        while True:
            if self.hello_due or self.status_due:
                await self.send_status()
            elif self.cfg_wanted:
                await self.fetch_config()
            elif self._first_unacked() < len(self.ev_log):
                await self.send_events()
            elif self.sync_due and time.monotonic() >= self.sync_hold:
                await self.sync_burst()
            elif self.rms_queue:
                await self.send_rms(self.rms_queue[0])
                self.rms_queue.popleft()
            elif self.raw_queue:
                await self.send_window(self.raw_queue[0])
                self.raw_queue.popleft()
            else:
                return

    async def send_status(self) -> None:
        """Hello oder regelmäßigen Status senden."""
        kind = proto.STATUS_HELLO if self.hello_due else proto.STATUS_REGULAR
        self.hello_due = False
        m = self.status(kind)
        await self.exchange("s", proto.encode_status(m), m.seq)
        self.status_due = False                  # die Anforderung ist mit dieser Meldung erfüllt

    async def fetch_config(self) -> None:
        """Neuen Konfigurationsstand mit ``GET c`` holen (FORMAT.md 7) und übernehmen.

        Kommt keine Antwort, bleibt der Auftrag stehen. Einen unlesbaren oder unzulässigen Stand (z. B.
        ``max_payload`` unter der Länge eines Hello) merkt sich die Einheit, damit sie ihn nicht nach jeder
        Quittung erneut holt.
        """
        resp = await self._request(aiocoap.GET, f"c?u={self.p.unit_id}&v={self.cfg.cfg_ver}")
        if resp is None or resp.code == aiocoap.SERVICE_UNAVAILABLE:
            await asyncio.sleep(self.p.retry_delay)
            return
        wanted, self.cfg_wanted = self.cfg_wanted, 0
        if resp.code != aiocoap.CONTENT:         # 2.03 aktuell, 4.04 nichts hinterlegt
            return
        try:
            new = proto.decode_config(resp.payload)
        except proto.ProtoError:
            self.cfg_refused = wanted
            return
        self.cfg.cfg_ver = new.cfg_ver
        for ch in new.channels:
            _merge(self.cfg.channels[ch.ch], ch)
        for group in ("det", "raw", "op"):
            _merge(getattr(self.cfg, group), getattr(new, group))
        self.stats.configs += 1
        self.hello_due = True                    # Kalibrierwerte stehen nur im Hello

    def _room(self, fixed: int, item: int, limit: int) -> int:
        """Zahl der Einträge, die nach ``op.max_payload`` in ein Paket passen, mindestens 1.

        Args:
            fixed: Länge des festen Teils in Byte.
            item: Länge eines Eintrags in Byte.
            limit: Obergrenze unabhängig von der Nutzlast.
        """
        return max(1, min(limit, (self.cfg.op.max_payload - fixed) // item))

    async def send_events(self) -> None:
        """Nächstes Bündel Events senden, nie über ``boot_id``-Grenzen und nie über Lücken."""
        pending = list(self.ev_log)[self._first_unacked():]
        boot = pending[0][1]
        bundle: list[tuple[int, int, proto.Event]] = []
        for e in pending[:self._room(16, proto.EVENT_REC_SIZE, self.p.bundle_max)]:
            if e[1] != boot or (bundle and e[0] != bundle[-1][0] + 1):
                break
            bundle.append(e)
        m = proto.Events(self.p.unit_id, boot, bundle[0][0], len(bundle), [e[2] for e in bundle])
        await self.exchange("e", proto.encode_events(m), m.last_seq)
        self._note_ack(m.last_seq)               # quittiert oder verworfen: beides nicht noch einmal

    async def send_rms(self, m: proto.Rms) -> None:
        """Eine RMS-Reihe senden, bei kleinem ``max_payload`` in mehreren Paketen.

        Alle Pakete tragen dieselbe ``seq`` (sie ist die Nummer der Reihe), zeitlich aufsteigend. Der Pi
        unterscheidet die Zeilen an ihrer Zeit.
        """
        k = m.ch_mask.bit_count()
        done = 0
        while done < m.n:
            n = self._room(24, 2 * k, m.n - done)
            part = proto.Rms(m.unit_id, m.boot_id, m.seq,
                             m.t_last_us - (m.n - done - n) * m.interval_ms * 1000,
                             m.interval_ms, n, m.ch_mask, m.values[done * k:(done + n) * k])
            if await self.exchange("r", proto.encode_rms(part), m.seq) is None:
                return
            done += n
        self.stats.rms_entries += 1

    async def send_window(self, w: _Window) -> None:
        """Ein Rohdatenfenster stückweise senden, bis der Pi es als vollständig quittiert.

        Die nächste Stelle gibt der Pi mit ``next_offset`` vor. Weist er ein Stück endgültig ab, wird
        das ganze Fenster aufgegeben.
        """
        n = len(w.samples)
        while True:
            count = min(self._room(32, 3, proto.RAW_MAX_COUNT), n - w.offset)
            chunk = proto.RawChunk(self.p.unit_id, w.boot_id, w.raw_id, w.ch, 0, n, w.t_first_us, w.lsb_na,
                                   w.offset, count, w.samples[w.offset:w.offset + count])
            ack = await self.exchange("w", proto.encode_raw(chunk))
            if ack is None:
                return
            if ack.ack_seq == w.raw_id:
                self.stats.raw_windows += 1
                return
            w.offset = ack.next_offset if ack.next_offset is not None else w.offset + count

    # ------------------------------------------------------------ Zeitabgleich (Plan 8.3/8.4)
    async def sync_burst(self) -> None:
        """Eine Zeitabgleich-Serie in einem eigenen Thread fahren (blockierende Sockets)."""
        self.sync_due = False
        await asyncio.to_thread(self._sync_burst_blocking)

    def _sync_burst_blocking(self) -> None:
        """Serie nach FORMAT.md 8: ``sync_burst`` Anfragen, am Ende ein Nachtrag mit dem letzten t4.

        Wie in der Firmware hängt der Takt der Anfragen nicht von den Antworten ab; zwischen zwei Anfragen
        wird gelauscht. Verlorene Anfragen und Antworten verbrauchen ihre ``seq`` trotzdem.
        """
        fam, _, _, _, addr = socket.getaddrinfo(self.p.host, self.p.sync_port, type=socket.SOCK_DGRAM)[0]
        before = self.stats.sync_answered
        with socket.socket(fam, socket.SOCK_DGRAM) as s:
            for _ in range(self.p.sync_burst):
                req = proto.SyncRequest(proto.SYNC_REQ, self.p.unit_id, self.boot_id, self.sync_seq,
                                        self.prev_seq, 0, self.prev_t4)
                self.sync_seq += 1
                self.stats.sync_requests += 1
                if self.rng.random() >= self.p.loss_req:
                    req.t1_us = self.now_us()    # unmittelbar vor dem Senden
                    s.sendto(proto.encode_sync_request(req), addr)
                self._sync_listen(s, self.p.sync_gap_s * (0.8 + 0.4 * self.rng.random()))
            if self.stats.sync_answered > before:  # Nachtrag: t4 der letzten Antwort
                s.sendto(proto.encode_sync_request(proto.SyncRequest(
                    proto.SYNC_FOLLOWUP, self.p.unit_id, self.boot_id, 0, self.prev_seq, 0, self.prev_t4)), addr)
            else:                                # sonst löste ohne Zeitdienst jede Quittung eine Serie aus
                self.sync_hold = time.monotonic() + SYNC_HOLD_S

    def _sync_listen(self, s: socket.socket, duration_s: float) -> None:
        """Antworten annehmen, bis die Zeit um ist; t4 wird sofort beim Empfang genommen."""
        end = time.monotonic() + duration_s
        while (left := end - time.monotonic()) > 0:
            s.settimeout(left)
            try:
                data = s.recv(64)
            except TimeoutError:
                return
            t4 = self.now_us()
            if self.rng.random() >= self.p.loss_resp:
                self._sync_response(data, t4)

    def _sync_response(self, data: bytes, t4_us: int) -> bool:
        """Antwort ihrem Austausch zuordnen, dieselben Regeln wie ``tsync_response()`` in der Firmware.

        Eine verspätete Antwort gehört zu ihrer eigenen ``seq``, nicht zur zuletzt gesendeten Anfrage.
        ``prev_seq`` bleibt über Serien stehen und beginnt nur mit einer neuen Epoche von vorn.

        Args:
            data: Empfangenes Paket.
            t4_us: Einheitenzeit beim Empfang.

        Returns:
            False, wenn das Paket nicht zählt: unlesbar, fremd, doppelt oder überholt.
        """
        try:
            rsp = proto.decode_sync_response(data)
        except proto.ProtoError:
            return False
        if (rsp.unit_id, rsp.boot_id) != (self.p.unit_id, self.boot_id) or rsp.seq >= self.sync_seq:
            return False
        if self.prev_seq != proto.SEQ_NONE and rsp.seq <= self.prev_seq:
            return False
        self.prev_seq, self.prev_t4 = rsp.seq, t4_us
        self.stats.sync_answered += 1
        return True

    # ------------------------------------------------------------ Lauf
    async def start(self) -> None:
        """CoAP öffnen und die Einheit einschalten; gesendet wird erst mit ``flush``."""
        self.ctx = await aiocoap.Context.create_client_context(transports=["simple6"])
        self.reboot()

    async def stop(self) -> None:
        """CoAP schließen."""
        if self.ctx is not None:
            await self.ctx.shutdown()

    async def run(self) -> SimStats:
        """Ganzer Lauf: Events erzeugen und senden, Neustarts und Offline-Phase einstreuen.

        Returns:
            Zähler und erzeugte Nummern des Laufs.
        """
        await self.start()
        try:
            n = self.p.events
            restart_at = {n * (k + 1) // (self.p.restarts + 1) for k in range(self.p.restarts)}
            for i in range(n):
                if i in restart_at:
                    self.reboot()
                self.make_event()
                if self.p.rms_every and i % self.p.rms_every == 0:
                    self.make_rms()
                if i < self.p.offline_events:    # noch kein Netz: nur sammeln
                    continue
                await self.flush()
                if self.p.sync_every and i % self.p.sync_every == 0:
                    self.sync_due = True
            self.sync_due = bool(self.p.sync_every)
            await self.flush()
        finally:
            await self.stop()
        return self.stats


def _merge(dst: Any, src: Any) -> None:
    """Gesetzte Felder übernehmen; None heißt „nicht übertragen“, die Einheit behält ihren Wert (FORMAT.md 7.1)."""
    for f in fields(src):
        value = getattr(src, f.name)
        if value is not None:
            setattr(dst, f.name, value)


def proto_flags(raw_id: int) -> int:
    """Event-Flags (FORMAT.md 3): Bit 3, wenn ein Rohdatenfenster dazugehört."""
    return 1 << 3 if raw_id else 0  # Bit 3 „Rohdaten vorhanden“


def _uri_host(host: str) -> str:
    """IPv6-Adressen für die URI in eckige Klammern setzen."""
    return f"[{host}]" if ":" in host else host


def main() -> int:
    """Optionen aus den Feldern von SimParams bilden, Lauf fahren, Zusammenfassung als JSON ausgeben.

    Returns:
        Immer 0; das Ergebnis bewertet der Aufrufer (Tests) anhand der Datenbank.
    """
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    for f, default in asdict(SimParams()).items():
        ap.add_argument("--" + f.replace("_", "-"), type=type(default), default=default)
    stats = asyncio.run(UnitSim(SimParams(**vars(ap.parse_args()))).run())
    summary = {k: v for k, v in asdict(stats).items() if k not in ("generated", "created_utc_ns")}
    summary["generated"] = len(stats.generated)
    print(json.dumps(summary, indent=1))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
