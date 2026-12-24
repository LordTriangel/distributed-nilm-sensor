"""Aufbereitung, Überwachung, Export (Plan 6.5) an einer von Hand gebauten Datenbank."""

from __future__ import annotations

import csv
import sqlite3
from pathlib import Path

import pytest
from nilm import cli, db, export, monitor, prep

S = prep.S
T0 = 1_798_200_000 * S  # UTC beim Start der Einheit, ns
UNIT = 7


class World:
    """Einheit mit einer Epoche, deren Uhr genau stimmt (UTC = T0 + t)."""

    def __init__(self, path: Path) -> None:
        """Legt Datenbank und erste Epoche an."""
        self.con = db.connect(path)
        self.seq = 0
        self.boot = self.new_boot(1, T0)

    def new_boot(self, boot_id: int, t: int, unit: int = UNIT) -> int:
        """Neue Epoche ab ``t`` (ns UTC), liefert ``boot_pk``."""
        with db.write_tx(self.con):
            return db.ensure_boot(self.con, unit, boot_id, t)

    def event(self, t_s: float, kind: int, pre: int, post: int, *, ch: int = 0, flags: int = 0, det: int = 1,
              dur: int = 20, boot: int | None = None) -> int:
        """Fügt ein fertig umgerechnetes Event ein und liefert dessen id.

        ``t_s`` in s seit ``T0``, ``kind`` 1 steigend/2 fallend, ``pre`` und ``post`` in mA, ``dur`` in ms.
        """
        self.seq += 1
        t = round(t_s * S)
        with db.write_tx(self.con):
            cur = self.con.execute(
                "INSERT INTO events (boot_pk, seq, ch, kind, flags, det, t_start_us, dur_ms, i_pre_ma, i_post_ma, "
                "i_os_ma, i_peak_ma, t_start_utc_ns, t_unc_us, utc_final, received_utc_ns) "
                "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, 900, 1, ?)",
                (boot or self.boot, self.seq, ch, kind, flags, det, t // 1000, dur, pre, post, max(pre, post) + 100,
                 5000, T0 + t, T0 + t))
        return int(cur.lastrowid or 0)

    def rms(self, seconds: range, ma: dict[int, int] | int, boot: int | None = None) -> None:
        """c0 je Sekunde; t = Ende des Intervalls.

        ``ma`` ist ein fester Wert oder ein dict {Sekunde: mA}; fehlende Sekunden sind 0 mA.
        """
        with db.write_tx(self.con):
            self.con.executemany(
                "INSERT INTO rms_1s (boot_pk, t_us, t_utc_ns, c0) VALUES (?, ?, ?, ?)",
                [(boot or self.boot, t * 1_000_000, T0 + t * S, ma if isinstance(ma, int) else ma.get(t, 0))
                 for t in seconds])

    def status(self, t_s: float, **f: int) -> None:
        """Fügt eine Statusmeldung bei ``t_s`` ein; ``f`` überschreibt oder ergänzt Spalten."""
        self.seq += 1
        cols = {"boot_pk": self.boot, "seq": self.seq, "received_utc_ns": T0 + round(t_s * S), "state": 2, **f}
        with db.write_tx(self.con):
            self.con.execute(f"INSERT INTO status_log ({', '.join(cols)}) VALUES ({', '.join('?' * len(cols))})",
                             tuple(cols.values()))

    def cycles(self) -> list[tuple[object, ...]]:
        """Alle Betriebszyklen als Tupel, zeitlich geordnet."""
        return [tuple(r) for r in self.con.execute(
            "SELECT on_event, off_event, delta_i_ma, charge_mas, note FROM load_cycles "
            "ORDER BY COALESCE(t_on_utc_ns, t_off_utc_ns)")]


@pytest.fixture
def w(db_path: Path) -> World:
    """Frische ``World`` je Test."""
    return World(db_path)


@pytest.mark.parametrize(("kind", "pre", "post", "idle", "want"), [
    (1, 5, 2000, 0, "ein"), (2, 2000, 5, 0, "aus"), (1, 800, 2000, 0, "aenderung"), (2, 2000, 800, 0, "aenderung"),
    (1, 810, 2000, 800, "ein"), (2, 2000, 790, 800, "aus")])
def test_switching(kind: int, pre: int, post: int, idle: int, want: str) -> None:
    """Ein, Aus und Laständerung, mit und ohne Ruhestrom des Kanals."""
    assert prep.switching(kind, pre, post, idle) == want


def test_cycle_charge_and_plausibility(w: World) -> None:
    """Ladung aus der Dauerreihe (2 A über 10 s) und Widerspruch zwischen Event und Reihe."""
    on, off = w.event(10.0, 1, 0, 2000), w.event(20.0, 2, 2000, 0)
    w.rms(range(1, 40), {t: 2000 for t in range(11, 21)})
    w.event(30.0, 1, 0, 3000)            # Dauerreihe zeigt 0 mA: unplausibel
    prep.run(w.con, {UNIT: T0})
    assert w.cycles()[0] == (on, off, 2000, 20_000, None)
    assert w.cycles()[1][4] == "läuft"
    assert [r[0] for r in w.con.execute("SELECT plausible FROM event_checks ORDER BY event_id")] == [1, 1, 0]


def test_unpaired_and_trigger_ignored(w: World) -> None:
    """Unpaarige Events bekommen einen Hinweis, Flanken am Prüfeingang zählen nicht."""
    a = w.event(5, 2, 2000, 0)
    b = w.event(10, 1, 0, 2000)
    w.event(12, 1, 0, 2000, det=prep.DET_TRIGGER)
    c = w.event(15, 1, 0, 2000)
    prep.run(w.con, {UNIT: T0})
    assert [(r[0], r[1], r[4]) for r in w.cycles()] == [(None, a, "Ein fehlt"), (b, None, "Aus fehlt"), (c, None, "läuft")]


def test_incremental_equals_full_rebuild(w: World) -> None:
    """Stückweise, auch mit nachgereichtem alten Event, muss dasselbe herauskommen wie auf einmal."""
    w.rms(range(1, 400), 1500)
    for k in range(8):
        w.event(10 + 40 * k, 1, 0, 1500)
        prep.run(w.con, {UNIT: T0 + (10 + 40 * k) * S})
        if k != 3:
            w.event(30 + 40 * k, 2, 1500, 0)
            prep.run(w.con, {UNIT: T0 + (30 + 40 * k) * S})
    assert [c[4] for c in w.cycles()].count("Aus fehlt") == 1
    w.event(150, 2, 1500, 0)             # das fehlende Aus kommt später aus dem Flash
    prep.run(w.con, {UNIT: T0 + 150 * S})
    step = w.cycles()
    assert len(step) == 8 and all(c[4] is None for c in step)
    prep.run(w.con, {UNIT: T0})
    assert w.cycles() == step


def test_gaps_with_reason_and_in_cycle(w: World) -> None:
    """Lücken tragen ihren Grund, markieren den Zyklus und verschwinden nach dem Nachsenden."""
    w.event(5, 1, 0, 1000)
    w.event(95, 2, 1000, 0)
    w.rms(range(1, 21), 1000)
    w.rms(range(22, 41), 1000)           # eine einzelne fehlende Sekunde ist keine Lücke
    w.status(41, state=3)                # ANALOG_AUS
    w.rms(range(61, 101), 1000)
    b2 = w.new_boot(2, T0 + 120 * S)
    w.rms(range(121, 130), 0, b2)
    w.rms(range(160, 170), 0, b2)
    prep.run(w.con, {UNIT: T0})
    gaps = [((r[0] - T0) / S, (r[1] - T0) / S, r[2]) for r in w.con.execute(
        "SELECT from_utc_ns, to_utc_ns, reason FROM measurement_gaps ORDER BY from_utc_ns")]
    assert gaps == [(40, 60, "ANALOG_AUS"), (100, 120, "Neustart"), (129, 159, "Daten fehlen")]
    assert w.cycles()[0][4] == "Lücke im Zyklus"
    w.rms(range(130, 160), 0, b2)        # nachgesendet: die Lücke verschwindet
    prep.run(w.con, {UNIT: T0 + 130 * S})
    assert w.con.execute("SELECT COUNT(*) FROM measurement_gaps").fetchone()[0] == 2


def test_longer_rms_interval_is_no_gap(w: World) -> None:
    """Ein eingestelltes Intervall von 10 s wird erkannt und nicht als Lücke gezählt."""
    w.rms(range(10, 600, 10), 100)
    prep.run(w.con, {UNIT: T0})
    assert w.con.execute("SELECT COUNT(*) FROM measurement_gaps").fetchone()[0] == 0


def test_three_phase_group_and_channels_set(w: World, db_path: Path) -> None:
    """Drei Phasen innerhalb von 100 ms werden eine Gruppe, auch bei nachträglicher Zuordnung."""
    ids = [w.event(10 + d, 1, 0, 4000, ch=c) for c, d in enumerate((0.0, 0.004, 0.009))]
    late = w.event(10.3, 1, 0, 4000, ch=0)
    prep.run(w.con, {UNIT: T0})
    for c in range(3):
        assert cli.main(["channels", "set", str(UNIT), str(c), "--db", str(db_path), "--from", "anfang",
                         "--device", "Drehbank", "--three-phase", "1", "--phase", f"L{c + 1}"]) == 0
    got = {r[0]: r[1] for r in w.con.execute("SELECT event_id, group_event FROM event_checks")}
    assert [got[i] for i in ids] == [ids[0]] * 3 and got[late] is None


def test_channels_set_keeps_other_fields(w: World, db_path: Path) -> None:
    """Eine neue Zuordnung übernimmt nicht genannte Angaben von der vorherigen."""
    base = ["channels", "set", str(UNIT), "0", "--db", str(db_path)]
    cli.main([*base, "--from", "2026-01-01", "--device", "Ofen", "--idle-ma", "40"])
    cli.main([*base, "--from", "2026-06-01", "--phase", "L2"])
    row = w.con.execute("SELECT device, idle_ma, phase FROM channels ORDER BY valid_from_utc_ns DESC").fetchone()
    assert tuple(row) == ("Ofen", 40, "L2")


def test_monitor_raises_and_clears(w: World) -> None:
    """Warnungen beginnen und enden je einmal; der Überlauf eines Zählers wird richtig gerechnet."""
    kinds = lambda now: {a.kind for a in monitor.update(w.con, T0 + now * S)}  # noqa: E731
    w.status(10, soc_pct=60, vbat_mv=3900, cnt_crc=65530, fill_ev_pct=10)
    assert kinds(20) == set()
    w.status(600, soc_pct=15, vbat_mv=3500, cnt_crc=4, fill_ev_pct=81)     # Zähler läuft über
    assert kinds(620) == {"akku", "speicher_ev", "cnt_crc"}
    assert kinds(7 * 3600) >= {"kontakt", "akku"}
    w.status(8 * 3600, soc_pct=50, vbat_mv=3800, cnt_crc=4, fill_ev_pct=5)
    w.con.execute("UPDATE units SET last_seen_utc_ns = ?", (T0 + 8 * 3600 * S,))
    assert kinds(8 * 3600 + 5) == set()
    rows = w.con.execute("SELECT kind, cleared_utc_ns IS NOT NULL FROM alerts").fetchall()
    assert len(rows) == 4 and all(r[1] for r in rows)


def test_export_csv_and_parquet(w: World, tmp_path: Path, db_path: Path) -> None:
    """Der Export enthält die Merkmale und exakte Zeiten, aber keine Flanken vom Prüfeingang."""
    e = w.event(10.5, 1, 100, 2100, flags=prep.F_CRC | prep.F_RAW)
    w.event(11, 1, 0, 1, det=prep.DET_TRIGGER)
    w.rms(range(1, 30), 7)
    prep.run(w.con, {UNIT: T0})
    day = export.iso(T0)[:10]  # type: ignore[index]
    args = ["export", "--db", str(db_path), "--from", day, "--to", "2099-01-01", "--rms"]
    out = tmp_path / "e.csv"
    assert cli.main([*args, "-o", str(out)]) == 0
    rows = list(csv.DictReader(out.open(encoding="utf-8")))
    assert len(rows) == 1
    r = rows[0]
    assert int(r["event_id"]) == e and int(r["zeit_ns"]) == T0 + 10_500_000_000
    assert (r["delta_i_ma"], r["delta_os_ma"], r["delta_t_ms"], r["hinweise"]) == ("2000", "100", "20", "CRC-Fehler")
    assert export.parse_time(r["zeit_utc"][:26] + "+00:00") == T0 + 10_500_000_000
    assert len((tmp_path / "e_rms.csv").read_text().splitlines()) == 30
    pq = pytest.importorskip("pyarrow.parquet")
    assert cli.main([*args, "--format", "parquet", "-o", str(tmp_path / "e.parquet")]) == 0
    assert pq.read_table(tmp_path / "e.parquet").to_pylist()[0]["zeit_ns"] == T0 + 10_500_000_000


def test_raw_show(w: World, db_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    """Zeitachse relativ zum Beginn des Events, Werte in mA."""
    e = w.event(10, 1, 0, 1000)
    w.con.execute("UPDATE events SET raw_id = 3 WHERE id = ?", (e,))
    data = b"".join(v.to_bytes(3, "little", signed=True) for v in (1000, -1000, 1000, -1000))
    w.con.execute("INSERT INTO raw.raw_windows (boot_pk, raw_id, ch, t_first_us, n_samples, fs_hz, lsb_na, data, "
                  "received, complete) VALUES (?, 3, 0, ?, 4, 4000, 1000, ?, 4, 1)", (w.boot, 9_999_500, data))
    assert cli.main(["raw", "show", str(UNIT), "3", "--db", str(db_path)]) == 0
    assert capsys.readouterr().out.splitlines()[1:] == ["t_ms,i_ma", "-0.5000,1.00", "-0.2500,-1.00", "0.0000,1.00",
                                                        "0.2500,-1.00"]


def test_status_and_sync_report_run(w: World, db_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    """``nilm status`` meldet den fehlenden Kontakt mit Rückgabewert 1, der Bericht läuft auch ohne Daten."""
    w.status(10, soc_pct=60)
    w.con.execute("UPDATE units SET last_seen_utc_ns = ?", (db.now_ns() - 3600 * S,))
    assert cli.main(["status", "--db", str(db_path)]) == 1       # lange kein Kontakt
    assert "kein Kontakt" in capsys.readouterr().out
    assert cli.main(["sync", "report", "--db", str(db_path)]) == 0


def test_migration_from_version_1(tmp_path: Path) -> None:
    """Eine Datenbank der Version 1 wird ohne Datenverlust angehoben, auch beim zweiten Öffnen."""
    p = tmp_path / "old.db"
    con = sqlite3.connect(p)
    con.executescript((Path(db.__file__).parent / "schema.sql").read_text(encoding="utf-8"))
    con.execute("INSERT INTO load_cycles (unit_id, ch) VALUES (1, 2)")
    con.execute("PRAGMA user_version = 1")
    con.commit()
    con.close()
    for _ in range(2):                                            # auch wiederholbar
        new = db.connect(p)
        assert tuple(new.execute("SELECT ch, note FROM load_cycles").fetchone()) == (2, None)
        new.close()


def test_backup_keeps_last(w: World, db_path: Path, tmp_path: Path) -> None:
    """Alte Stände werden gelöscht, fremde Dateien bleiben, eine fehlende Quelle ist ein Fehler."""
    w.event(1, 1, 0, 1000)
    target = tmp_path / "b"
    target.mkdir()
    for d in ("20200101-000000", "20200102-000000"):
        (target / f"nilm-{d}.db").touch()
    (target / "nilm-notizen.db").touch()                          # fremde Datei bleibt
    assert cli.main(["backup", str(target), "--db", str(db_path), "--keep", "2"]) == 0
    names = sorted(p.name for p in target.iterdir())
    assert len(names) == 4 and "nilm-20200101-000000.db" not in names and "nilm-notizen.db" in names
    copy = sqlite3.connect(next(p for p in target.glob("nilm-20*") if p.stat().st_size))
    assert copy.execute("SELECT COUNT(*) FROM events").fetchone()[0] == 1
    with pytest.raises(sqlite3.OperationalError):
        cli.main(["backup", str(target), "--db", str(tmp_path / "gibtsnicht" / "x.db")])
