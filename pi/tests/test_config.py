"""Konfigurationen ablegen: Zusammenführen, Regeln der Einheit, Fehlermeldungen, Warnung bei Ablehnung."""

from __future__ import annotations

import json
from pathlib import Path
from typing import Any

import pytest
from nilm import cli, config, db, monitor, proto

UNIT = 1
MIN = 60 * 10**9  # 1 min in ns


@pytest.fixture
def push(db_path: Path, tmp_path: Path) -> Any:
    """``nilm config push`` als Funktion: legt ein dict ab und liefert den Rückgabewert."""
    def run(change: Any, *opts: str) -> int:
        """Schreibt die JSON-Datei und ruft die Kommandozeile auf."""
        path = tmp_path / "cfg.json"
        path.write_text(change if isinstance(change, str) else json.dumps(change), encoding="utf-8")
        return cli.main(["config", "push", str(UNIT), str(path), "--db", str(db_path), *opts])
    return run


def stored(db_path: Path) -> list[proto.Config]:
    """Alle abgelegten Stände, ältester zuerst."""
    con = db.connect(db_path)
    return [proto.decode_config(r[0]) for r in con.execute("SELECT payload FROM config_versions ORDER BY cfg_ver")]


def test_push_merges_with_last_version(push: Any, db_path: Path) -> None:
    """Der neue Stand enthält alles bisher Gesetzte; Kanäle werden über ihre Nummer zugeordnet."""
    assert push({"op": {"sync_interval_s": 120}, "channels": [{"ch": 3, "pga": 4, "thr_abs_ma": 50}, {"ch": 5}]}) == 0
    assert push({"det": {"rest_ma": 15}, "channels": [{"ch": 3, "thr_abs_ma": 60}, {"ch": 0, "enabled": 0}]}) == 0
    last = stored(db_path)[-1]
    assert last == proto.Config(
        2, [proto.CfgChannel(0, enabled=0), proto.CfgChannel(3, pga=4, thr_abs_ma=60), proto.CfgChannel(5)],
        proto.CfgDet(rest_ma=15), op=proto.CfgOp(sync_interval_s=120))
    assert push({"op": {"bundle_ms": 1000}}, "--replace") == 0
    assert stored(db_path)[-1] == proto.Config(3, op=proto.CfgOp(bundle_ms=1000))


def test_full_configuration_fits(push: Any, db_path: Path) -> None:
    """Ein Gesamtstand mit allen Feldern und den längsten Werten passt in ein Paket."""
    ch = {"enabled": 1, "pga": 128, "cal_gain": 1.01, "cal_offset": -1_000_000, "thr_abs_ma": 65535,
          "thr_rel_permille": 500, "raw_enabled": 1}
    assert push({"channels": [{"ch": c, **ch} for c in range(8)],
                 "det": {"w_half": 4, "gap_half": 4, "rest_ma": 65535, "rest_permille": 65535, "max_trans_ms": 60000},
                 "raw": {"pre_samples": 300, "post_samples": 660, "max_per_hour": 65535},
                 "op": {"rms_interval_ms": 65000, "sync_interval_s": 65535, "poll_idle_ms": 60000,
                        "poll_active_ms": 60000, "bundle_ms": 60000, "status_interval_s": 65535,
                        "max_payload": 512}}) == 0
    con = db.connect(db_path)
    assert con.execute("SELECT LENGTH(payload) FROM config_versions").fetchone()[0] <= proto.MAX_PAYLOAD


def test_integer_cal_gain_accepted(push: Any, db_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    """``1`` statt ``1.0`` im JSON ist in Ordnung; der Hinweis zum ADC-Modus nennt den Kanal."""
    assert push({"channels": [{"ch": 2, "cal_gain": 1}]}) == 0
    assert stored(db_path)[0].channels[0].cal_gain == 1.0
    assert "cal_gain für Kanal 2" in capsys.readouterr().out


@pytest.mark.parametrize(("change", "text"), [
    ({"channels": [{"ch": 1, "cal_gain": 3.0}]}, "cal_gain"),
    ('{"channels": [{"ch": 1, "cal_gain": NaN}]}', "cal_gain"),
    ({"channels": [{"ch": 1, "cal_offset": 1_000_001}]}, "cal_offset"),
    ({"channels": [{"ch": 1, "pga": 3}]}, "pga"),
    ({"channels": [{"ch": 1, "thr_abs_ma": 4}]}, "thr_abs_ma"),
    ({"channels": [{"ch": 1, "thr_rel_permille": 501}]}, "thr_rel_permille"),
    ({"det": {"w_half": 0}}, "w_half"),
    ({"det": {"gap_half": 6}}, "w_half = 3 angenommen"),
    ({"det": {"max_trans_ms": 99}}, "max_trans_ms"),
    ({"det": {"rest_ma": 0, "rest_permille": 0}}, "Ruhekriterium"),
    ({"raw": {"pre_samples": 161}}, "960"),
    ({"raw": {"pre_samples": 0, "post_samples": 0}}, "post_samples"),
    ({"op": {"rms_interval_ms": 1500}}, "Vielfaches"),
    ({"op": {"sync_interval_s": 9}}, "sync_interval_s"),
    ({"op": {"status_interval_s": 9}}, "status_interval_s"),
    ({"op": {"poll_active_ms": 20000}}, "poll_idle_ms = 10000 angenommen"),
    ({"op": {"bundle_ms": 60001}}, "bundle_ms"),
    ({"op": {"max_payload": 145}}, "145"),
    ({"channels": [{"ch": 8}]}, "8"),
    ({"channels": [{"pga": 1}]}, "ch"),
    ({"channels": [{"ch": 1}, {"ch": 1}]}, "mehrfach"),
    ({"channels": [{"ch": 1, "pga": "2"}]}, "nicht kodierbar"),
    ({"channels": 5}, "nicht kodierbar"),
    ({"op": {"sync_intervall": 60}}, "sync_intervall"),
    ({"opp": {}}, "opp"),
    ([1], "JSON-Objekt"),
    ("{kaputt", "cfg.json"),
])
def test_rejected_with_message(push: Any, db_path: Path, capsys: pytest.CaptureFixture[str], change: Any,
                               text: str) -> None:
    """Was die Einheit ablehnt oder nicht kodierbar ist, wird gemeldet und nicht gespeichert."""
    assert push(change) == 1
    assert text in capsys.readouterr().err
    assert db_path.exists() is False or stored(db_path) == []


def test_firmware_defaults_pass() -> None:
    """Die angenommenen Startwerte erfüllen die Regeln selbst; eine leere Konfiguration ist gültig."""
    assert config.check(proto.Config(1)) == []
    d = config.DEFAULTS
    assert config.check(proto.Config(1, det=proto.CfgDet(d["w_half"], d["gap_half"], d["rest_ma"], d["rest_permille"]),
                                     raw=proto.CfgRaw(d["pre_samples"], d["post_samples"]),
                                     op=proto.CfgOp(poll_idle_ms=d["poll_idle_ms"],
                                                    poll_active_ms=d["poll_active_ms"]))) == []


def test_unreadable_last_version_needs_replace(push: Any, db_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    """Ein alter Stand, den der Codec nicht mehr annimmt, führt zu einem Hinweis statt zu einem Absturz."""
    con = db.connect(db_path)
    con.execute("INSERT INTO config_versions VALUES (4, ?, 0, x'a2000404a1061840')", (UNIT,))  # max_payload = 64
    assert push({"op": {"bundle_ms": 1000}}) == 1
    assert "--replace" in capsys.readouterr().err
    assert push({"op": {"bundle_ms": 1000}}, "--replace") == 0


def test_monitor_warns_when_unit_keeps_old_config(db_path: Path) -> None:
    """Gewarnt wird erst, wenn die Einheit den neuen Stand hätte holen können, und nur bis sie ihn meldet."""
    con = db.connect(db_path)
    t0 = 1_798_200_000 * 10**9
    with db.write_tx(con):
        boot = db.ensure_boot(con, UNIT, 1, t0)
    con.execute("INSERT INTO config_versions VALUES (2, ?, ?, x'a10002')", (UNIT, t0))
    seq = 0

    def status(minute: int, cfg_ver: int) -> bool:
        """Statusmeldung zur angegebenen Minute; True, wenn danach die Warnung besteht."""
        nonlocal seq
        seq += 1
        con.execute("INSERT INTO status_log (boot_pk, seq, received_utc_ns, state, cfg_ver) VALUES (?, ?, ?, 2, ?)",
                    (boot, seq, t0 + minute * MIN, cfg_ver))
        return "konfig" in {a.kind for a in monitor.evaluate(con, t0 + minute * MIN)}

    assert not status(5, 1)
    assert not status(25, 1)
    assert status(35, 1)
    assert not status(45, 2)
    # Neuer Stand, danach 10 h kein Kontakt: die erste Meldung darf noch den alten Stand tragen.
    con.execute("INSERT INTO config_versions VALUES (3, ?, ?, x'a10003')", (UNIT, t0 + 50 * MIN))
    assert not status(650, 2)
    assert status(660, 2)
