"""Konfiguration der Einheiten auf der Pi-Seite: zusammenführen, prüfen, ablegen (FORMAT.md 7).

Die Einheit holt immer nur den höchsten hinterlegten Stand. Jeder Stand muss deshalb alles enthalten,
was je eingestellt wurde: ``push`` führt eine Teil-Konfiguration mit dem letzten Stand zusammen. Sonst
verpasste eine Einheit, die gerade nicht erreichbar war, die Werte der übersprungenen Stände.

``check`` spiegelt ``cfg_check()`` aus ``firmware/sensor/src/cfg/cfg_core.c``. Die Einheit meldet eine
abgelehnte Konfiguration nicht zurück, sie behält nur ihren alten ``cfg_ver``; ein Fehler soll deshalb
schon beim Ablegen auffallen. Ändern sich dort die Regeln, müssen sie hier nachgezogen werden.
"""

from __future__ import annotations

import sqlite3
from dataclasses import fields
from typing import Any

from . import db, proto

RAW_WINDOW_MAX = 960  # DET_RAW_MAX in firmware/sensor/src/det/det_core.h, Abtastwerte je Fenster

# Startwerte der Einheit aus cfg_defaults(), nur für Regeln über mehrere Felder: fehlt eines davon, gilt an der
# Einheit noch der Startwert, denn der Stand auf dem Pi enthält alles, was je gesetzt wurde.
DEFAULTS = {"w_half": 3, "gap_half": 2, "rest_ma": 10, "rest_permille": 10, "pre_samples": 160, "post_samples": 800,
            "poll_idle_ms": 10000, "poll_active_ms": 100}


class ConfigError(ValueError):
    """Die Konfiguration lässt sich nicht ablegen; der Text ist für die Kommandozeile bestimmt."""


def _merge_fields(base: Any, new: Any) -> Any:
    """Neues Objekt derselben Klasse: gesetzte Felder aus ``new``, die übrigen aus ``base``."""
    pairs = {f.name: (getattr(new, f.name), getattr(base, f.name)) for f in fields(new)}
    return type(new)(**{k: b if n is None else n for k, (n, b) in pairs.items()})


def merge(base: proto.Config, new: proto.Config) -> proto.Config:
    """Legt eine Teil-Konfiguration über einen vorhandenen Stand.

    Args:
        base: bisheriger Stand.
        new: Änderungen; ihr ``cfg_ver`` gilt. Kanäle werden über ``ch`` zugeordnet, nicht über ihren
            Platz in der Liste.

    Returns:
        Gesamtstand, Kanäle aufsteigend.
    """
    channels = {c.ch: c for c in base.channels}
    for c in new.channels:
        channels[c.ch] = _merge_fields(channels.get(c.ch, proto.CfgChannel(c.ch)), c)
    return proto.Config(new.cfg_ver, [channels[ch] for ch in sorted(channels)], _merge_fields(base.det, new.det),
                        _merge_fields(base.raw, new.raw), _merge_fields(base.op, new.op))


def check(cfg: proto.Config) -> list[str]:
    """Prüft einen Stand mit den Regeln der Einheit (``cfg_check()``).

    Args:
        cfg: Gesamtstand; Wertebereiche der Übertragung hat der Codec schon geprüft.

    Returns:
        Verstöße als Klartext, leer = die Einheit nimmt die Konfiguration an. Nicht gesetzte Felder werden
        nur geprüft, wo eine Regel mehrere Felder verbindet; dann zählt ihr Startwert aus ``DEFAULTS``.
    """
    bad: list[str] = []

    def rule(ok: bool, text: str) -> None:
        """Merkt sich den Verstoß, wenn die Bedingung nicht erfüllt ist."""
        if not ok:
            bad.append(text)

    def within(name: str, value: float | None, low: float, high: float) -> None:
        """Prüft einen einzelnen Wert; ein nicht gesetzter ist in Ordnung."""
        rule(value is None or low <= value <= high, f"{name} = {value} außerhalb {low} bis {high}")

    def pair(group: Any, a: str, b: str) -> tuple[int, int, str]:
        """Zwei verbundene Werte und ein Hinweis, welcher davon nur der angenommene Startwert ist."""
        va, vb = getattr(group, a), getattr(group, b)
        given = [f"{n} = {DEFAULTS[n]} angenommen" for n, v in ((a, va), (b, vb)) if v is None]
        # Ist keines der beiden gesetzt, gelten zwei Startwerte, und die passen zusammen.
        return (DEFAULTS[a] if va is None else va, DEFAULTS[b] if vb is None else vb,
                f" (nicht gesetzt: {given[0]})" if given else "")

    for c in cfg.channels:
        k = f"Kanal {c.ch}: "
        within(k + "cal_gain", c.cal_gain, 0.5, 2.0)   # NaN fällt durch beide Vergleiche
        within(k + "cal_offset", c.cal_offset, -1_000_000, 1_000_000)
        rule(c.pga is None or c.pga.bit_count() == 1, f"{k}pga = {c.pga} ist keine Zweierpotenz 1 bis 128")
        within(k + "thr_abs_ma", c.thr_abs_ma, 5, 0xFFFF)
        within(k + "thr_rel_permille", c.thr_rel_permille, 0, 500)
    w, g, note = pair(cfg.det, "w_half", "gap_half")
    rule(1 <= w <= 6 and g <= 6 and w + g <= 8,
         f"w_half = {w} (1 bis 6) und gap_half = {g} (0 bis 6) dürfen zusammen höchstens 8 sein{note}")
    within("max_trans_ms", cfg.det.max_trans_ms, 100, 60000)
    a, b, note = pair(cfg.det, "rest_ma", "rest_permille")
    rule(a >= 1 or b >= 1, f"Ruhekriterium fehlt: rest_ma und rest_permille sind beide 0{note}")
    pre, post, note = pair(cfg.raw, "pre_samples", "post_samples")
    rule(post >= 1 and pre + post <= RAW_WINDOW_MAX,
         f"pre_samples = {pre} und post_samples = {post} müssen zusammen höchstens {RAW_WINDOW_MAX} sein, "
         f"post_samples mindestens 1{note}")
    op = cfg.op
    rule(op.rms_interval_ms is None or (op.rms_interval_ms >= 1000 and op.rms_interval_ms % 1000 == 0),
         f"rms_interval_ms = {op.rms_interval_ms} muss ein Vielfaches von 1000 sein")
    within("sync_interval_s", op.sync_interval_s, 10, 0xFFFF)
    within("status_interval_s", op.status_interval_s, 10, 0xFFFF)
    idle, active, note = pair(op, "poll_idle_ms", "poll_active_ms")
    rule(100 <= idle <= 60000 and 10 <= active <= idle,
         f"poll_idle_ms = {idle} (100 bis 60000) und poll_active_ms = {active} (10 bis poll_idle_ms){note}")
    within("bundle_ms", op.bundle_ms, 0, 60000)
    # max_payload prüft schon der Codec (146 bis 512).
    return bad


def build(change: Any, cfg_ver: int, last: bytes | None) -> tuple[proto.Config, bytes]:
    """Baut aus einer Änderung den vollständigen, geprüften neuen Stand.

    Args:
        change: Inhalt der JSON-Datei, Felder wie ``proto.Config``; ein ``cfg_ver`` darin zählt nicht.
        cfg_ver: Nummer des neuen Stands.
        last: Nutzlast des letzten Stands oder None für einen Neubeginn.

    Returns:
        (Gesamtstand, CBOR-Nutzlast).

    Raises:
        ConfigError: unbekanntes Feld, falscher Typ, unzulässiger Wert oder mehr als 512 Byte.
    """
    if not isinstance(change, dict):
        raise ConfigError("die Datei muss ein JSON-Objekt enthalten, z. B. {\"op\": {\"sync_interval_s\": 120}}")
    if unknown := change.keys() - {f.name for f in fields(proto.Config)}:
        raise ConfigError(f"unbekannte Felder: {', '.join(sorted(unknown))}")
    try:
        new = proto.config_from_dict({**change, "cfg_ver": cfg_ver})
        proto.encode_config(new)  # prüft Typen und Wertebereiche, bevor zusammengeführt wird
    except (proto.ProtoError, TypeError, AttributeError, OverflowError) as exc:
        raise ConfigError(f"Konfiguration nicht kodierbar: {exc}") from exc
    if len({c.ch for c in new.channels}) < len(new.channels):
        raise ConfigError("ein Kanal steht mehrfach in channels")
    base = proto.Config(cfg_ver)
    if last is not None:
        try:
            base = proto.decode_config(last)
        except proto.ProtoError as exc:
            raise ConfigError(f"letzter Stand nicht lesbar ({exc}); mit --replace neu beginnen") from exc
    cfg = merge(base, new)
    if bad := check(cfg):
        raise ConfigError("die Einheit würde diese Konfiguration ablehnen:\n  " + "\n  ".join(bad))
    try:
        return cfg, proto.encode_config(cfg)
    except proto.ProtoError as exc:
        raise ConfigError(f"Gesamtstand nicht kodierbar: {exc}") from exc


def push(con: sqlite3.Connection, unit_id: int, change: Any, replace: bool = False) -> tuple[proto.Config, bytes]:
    """Legt eine Änderung als neuen Stand ab, ``cfg_ver`` = höchster der Einheit plus 1.

    Args:
        con: Verbindung zu nilm.db; schreibt eine Zeile in ``config_versions`` (eigene Transaktion).
        unit_id: Kennung der Einheit.
        change: Inhalt der JSON-Datei.
        replace: True beginnt neu, ohne die Werte des letzten Stands.

    Returns:
        (abgelegter Gesamtstand, CBOR-Nutzlast).

    Raises:
        ConfigError: siehe ``build``; es wurde nichts geschrieben.
    """
    with db.write_tx(con):
        row = con.execute("SELECT cfg_ver, payload FROM config_versions WHERE unit_id = ? "
                          "ORDER BY cfg_ver DESC LIMIT 1", (unit_id,)).fetchone()
        cfg, payload = build(change, row["cfg_ver"] + 1 if row else 1,
                             None if replace or row is None else bytes(row["payload"]))
        con.execute("INSERT INTO config_versions (cfg_ver, unit_id, created_utc_ns, payload) VALUES (?, ?, ?, ?)",
                    (cfg.cfg_ver, unit_id, db.now_ns(), payload))
    return cfg, payload
