"""nilm-chan (Plan 6.6) gegen ein nachgebildetes ot-ctl."""

from __future__ import annotations

import sys
from pathlib import Path

import pytest
from nilm import chan, cli, db

FAKE = f"{sys.executable} {Path(__file__).with_name('fake_ot_ctl.py')}"
ALL = 0x07FFF800  # ChannelMask mit allen Kanälen 11 bis 26


@pytest.fixture
def ot(monkeypatch: pytest.MonkeyPatch, tmp_path: Path) -> chan.OtCtl:
    """``OtCtl`` gegen die Nachbildung; eigene Sperrdatei und keine Wartezeiten."""
    monkeypatch.setenv(chan.OCT, FAKE)
    monkeypatch.setattr(chan.tempfile, "gettempdir", lambda: str(tmp_path))
    monkeypatch.setattr(chan.time, "sleep", lambda s: None)
    return chan.OtCtl()


def test_parsers() -> None:
    """Die Leser verstehen die Ausgabeformate, auch abgeschalteten Monitor und mehrere Durchgänge."""
    assert chan.parse_energy("| 11 |  -59 |\n| 26 | -101 |") == {11: -59, 26: -101}
    assert chan.parse_monitor("enabled: 0\n\nDone") == {}
    assert chan.parse_monitor("enabled: 1\nch 11 (0xffff) 100.00% busy") == {11: 100.0}
    # zwei Kanäle, zwei Durchgänge in einem Bericht: der größere Wert je Kanal zählt
    assert chan.parse_reports("Energy: 00050000 -85 -79 -60 -90\n", [16, 18]) == {16: -60, 18: -79}


def test_p90_is_nearest_rank() -> None:
    """Bei 10 Messungen der neunte Wert, nicht der Höchstwert; einzelne Werte bleiben sie selbst."""
    assert chan.p90([-90] * 9 + [-40]) == -90
    assert [chan.p90(list(range(1, n + 1))) for n in (1, 2, 9, 10, 11, 20)] == [1, 2, 9, 9, 10, 18]


def test_error_despite_exit_code_zero(ot: chan.OtCtl) -> None:
    """Ein Fehler von ot-ctl fällt auf, obwohl der Rückgabewert 0 ist."""
    with pytest.raises(chan.OtError, match="InvalidCommand"):
        ot.run("gibt es nicht")


def test_measure_and_recommend(ot: chan.OtCtl, db_path: Path) -> None:
    """Empfohlen wird erst nach zwei Auswertungen, nur innerhalb der Maske und nie der eigene Kanal."""
    con = db.connect(db_path)
    assert chan.measure(con, ot) == []
    assert {r[0] for r in con.execute("SELECT DISTINCT node FROM channel_scans")} == {"zentrale", "router-0x2400"}
    assert chan.recommend(con, 15, ALL)[0] is None               # erst eine Auswertung
    chan.measure(con, ot)
    assert chan.recommend(con, 15, ALL)[0] == 20
    assert chan.recommend(con, 15, ALL & ~(1 << 20))[0] not in (None, 20)
    assert chan.recommend(con, 20, ALL)[0] is None


def test_worst_place_decides(db_path: Path) -> None:
    """Kanal 25 ist an der Zentrale ruhig, am Router aber gestört: keine Empfehlung."""
    con = db.connect(db_path)
    for ts in (1, 2):
        chan.save(con, ts, "zentrale", "scan", rssi={15: -70, 25: -95})
        chan.save(con, ts, "router-0x2400", "commissioner", rssi={15: -80, 25: -73})
    assert chan.recommend(con, 15, ALL)[0] is None


def test_first_start_order_and_cli(ot: chan.OtCtl, db_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    """Reihenfolge beim Erststart; dessen Scan zählt danach nicht als Auswertung."""
    assert chan.best_first_start({24: [-90], 26: [-90], 20: [-80]})[0] == 26   # Gleichstand: weit weg vom WLAN
    assert cli.main(["channel", "scan", "--rounds", "1", "--db", str(db_path)]) == 0
    assert "dataset channel 20" in capsys.readouterr().out
    assert cli.main(["channel", "measure", "--db", str(db_path)]) == 0
    assert "erst 1 von 2" in capsys.readouterr().out
