# Empfangseinheit (Raspberry Pi)

Python-Paket `nilm` für den Pi 5 mit OTBR: nimmt die Daten der Sensoreinheiten an, führt den Zeitdienst und rechnet Einheitenzeiten in UTC um. Datenbank SQLite (E10), Formate nach [`../proto/FORMAT.md`](../proto/FORMAT.md).

| Modul | Aufgabe |
|---|---|
| `proto.py` | Kodierung und Dekodierung aller Pakete (Python-Seite von `proto/`) |
| `schema.sql`, `schema_raw.sql` | Schema von `nilm.db` und `raw.db` (Version 1) und `migrate_2.sql` (Aufbereitung) |
| `db.py` | Verbindungen (WAL, `synchronous=NORMAL`, `busy_timeout=5000`, `foreign_keys`), Migration über `PRAGMA user_version`, Anlegen unbekannter Einheiten/Epochen |
| `ingest.py` | `nilm-ingest`: CoAP-Server (aiocoap) für `e`, `r`, `w`, `s`, `c`; schreibt in einer Transaktion und quittiert erst danach, idempotent über `(boot_pk, seq)`, zählt Lücken in `ingest_state`; unmögliche Einheitenzeiten → 4.00 |
| `timed.py` | `nilm-timed`: Zeitdienst UDP 5690, t2 aus dem Kernel (`SO_TIMESTAMPNS`), antwortet nur bei synchroner Uhr, schreibt erst nach der Antwort (eigener Schreib-Thread; fällt er aus, endet der Dienst und systemd startet ihn neu) |
| `proc.py` | `nilm-proc`, alle 60 s: Uhrmodell je Epoche (Minimum-RTT je Serie, Ausreißerregel, gewichtete lokale Geraden ±30 min, bei längeren Lücken Interpolation zwischen den beiden Rändern, `clock_segments`), UTC für Events und RMS-Reihe, danach `prep` und `monitor`. Schreibt nur Geändertes, Epochen ohne Neues werden übersprungen |
| `prep.py` | Aufbereitung: Ein/Aus/Laständerung und Vergleich mit der Dauerreihe (`event_checks`), Betriebszyklen mit Ladung (`load_cycles`), Zeiten ohne Messung mit Grund (`measurement_gaps`, auch die noch andauernde), Phasen mehrphasiger Geräte |
| `config.py` | `nilm config push`: Änderung mit dem letzten Stand zusammenführen und nach den Regeln der Einheit (`cfg_check()`) prüfen |
| `monitor.py` | Warnungen (kein Kontakt, Akku, Speicher, Zähler, Events der laufenden Epoche ohne Zeit, unerwarteter Neustart, Konfiguration nicht übernommen) mit Beginn und Ende in `alerts` |
| `export.py`, `backup.py` | CSV/Parquet für den Laptop, nächtliche Sicherung beider Datenbanken |
| `chan.py` | `nilm-chan`, alle 6 h: Störpegel an Zentrale und Routern über `ot-ctl`, Empfehlung. **Nur messend**, das Netz zieht nie von selbst um |
| `cli.py` | Kommandozeile `nilm` und Einstiegspunkte `nilm-ingest`, `nilm-timed`, `nilm-proc`, `nilm-chan` |

## Entwickeln und testen (PC, ohne Hardware)

```
python3 -m venv .venv && . .venv/bin/activate
cd pi && pip install -e .[test] && pytest
```

Die Tests laufen ohne Netz nach außen: Codec gegen `proto/vectors/`, Datenbank, `nilm-ingest` mit aiocoap-Server und -Client auf der Loopback-Schnittstelle, `nilm-timed` über UDP, das Uhrmodell mit künstlicher Drift (+45 ppm) und Ausreißerserie, und ein kleiner Ende-zu-Ende-Lauf mit dem Einheiten-Simulator `tools/unit_sim.py` (Verluste von Anfragen und Antworten, zwei Neustarts, Ringüberlauf, Neustart von `nilm-ingest` mitten im Lauf; geprüft werden Vollständigkeit, Duplikate, gezählte Lücken, Rohdatenfenster, Zeitfehler). Ohne IPv6 (z. B. im Container) weichen die Tests auf 127.0.0.1 und den aiocoap-Transport `simplesocketserver` aus.

Von Hand mit dem Simulator:

```
nilm ingest --db /tmp/n/nilm.db --host ::1 &
nilm timed  --db /tmp/n/nilm.db --host ::1 --no-sync-check &
python3 tools/unit_sim.py --host ::1 --events 1000 --loss-req 0.15 --loss-resp 0.15 --restarts 3
nilm proc   --db /tmp/n/nilm.db
nilm units  --db /tmp/n/nilm.db
```

## Einrichtung auf dem Pi

Voraussetzungen (nicht Teil des Skripts): OTBR läuft (`otbr-agent`), chrony führt die Uhr (ersetzt `systemd-timesyncd`), Python ≥ 3.11.

```
cd pi && sudo ./setup.sh
```

Dasselbe Skript spielt ein Update ein: es startet die laufenden Dienste am Ende neu.

Das Skript legt den Systembenutzer `nilm`, das venv `/opt/nilm`, `/var/lib/nilm/` und `/etc/default/nilm` an (`NILM_COAP_HOST` = ML-EID aus `ot-ctl ipaddr mleid`, damit die Dienste nur auf `wpan0` hören; ohne gültige Adresse bricht es ab, bevor es etwas ändert), legt die Datenbanken an und aktiviert `nilm-ingest.service`, `nilm-timed.service`, `nilm-proc.timer` (alle 60 s), `nilm-chan.timer` (alle 6 h) und `nilm-backup.timer` (nachts). `nilm-timed` antwortet nur, wenn chrony mit `rtcsync` läuft; das Skript prüft das. Die Units liegen unter `systemd/`, alle mit `TZ=UTC`, Start nach `otbr-agent`, `Restart=always`. Noch nicht auf dem Pi erprobt [prüfen, AP6 Installation].

Konfiguration für eine Einheit ablegen (wird mit der nächsten Quittung über `cfg_ver` angekündigt, die Einheit holt sie mit `GET c`):

```
echo '{"op": {"sync_interval_s": 120}}' > cfg.json
nilm config push 1 cfg.json --db /var/lib/nilm/nilm.db
```

- Die Datei enthält nur die Änderung. Abgelegt wird der Gesamtstand (Kanäle nach `ch` zugeordnet), weil die Einheit immer nur den höchsten Stand holt. `--replace` beginnt ohne den letzten Stand neu; das setzt an der Einheit nichts zurück, nicht genannte Werte behält sie.
- Was die Einheit ablehnen würde (`cfg_check()` in `firmware/sensor/src/cfg/cfg_core.c`), weist der Befehl mit einer Meldung ab. Meldet eine Einheit den neuen Stand trotzdem nicht, warnt `nilm status` nach 30 min.
- **Kalibrierung:** Ein mitgeschicktes `cal_gain` gilt an der Einheit als im aktuellen ADC-Modus kalibriert. Es steckt auch in jedem späteren Gesamtstand. Nach einem Wechsel des Oszillators (anderer ADC-Modus) deshalb neu kalibrieren und den neuen Wert ablegen, bevor andere Einstellungen geändert werden; sonst gilt der alte Faktor still weiter. Dasselbe gilt nach einer Kalibrierung direkt an der Einheit.
- Mit längerem `status_interval_s` oder `sync_interval_s` wartet auch der Pi länger, bevor er Status (2,5 Intervalle, mindestens 25 min) oder Zeitabgleich (1,5 Intervalle, mindestens 15 min) anfordert.

## Bedienen und auswerten

```
nilm status                                   # Warnungen, letzter Neustart, Akku, Speicher, Zähler, Zeiten ohne Messung
nilm channels set 1 0 --from anfang --label F3 --phase L1 --device Kühlschrank --idle-ma 5
nilm channels set 1 4 --device Drehbank --three-phase 1 --phase L2
nilm export --from 2027-02-01 --to 2027-02-08 --rms -o woche1.csv      # Parquet: pip install 'nilm[parquet]'
nilm sync report                              # Laufzeit, Drift, Unsicherheit je Epoche
nilm raw show 1 42 > fenster.csv              # Rohdaten, t = 0 ist der Beginn des Events
sudo nilm channel scan                        # vor dem Bilden des Netzes: ruhigsten Kanal suchen
sudo nilm channel measure                     # sofort messen und Empfehlung ausgeben
```

Eine Zuordnung gilt ab `--from`, damit Umklemmen die alten Daten nicht umdeutet. Ladung ist eine Näherung aus den 1-s-Werten (Energie ≈ 230 V × Ladung, ohne Phasenwinkel). Vor dem Vergleich mit einem Gerät `measurement_gaps` ansehen: ein fehlendes Event in einer Lücke heißt nicht „Gerät war aus“. Eine andauernde Lücke steht dort bis zum letzten Lauf von `nilm-proc`, mit vorläufigem Grund: Zustand der Einheit, `kein Kontakt` (sie misst wahrscheinlich weiter und sendet nach), `kein Zeitabgleich` oder `Daten stehen aus`. Kommen die Daten nach, verschwindet sie oder wird endgültig (`Neustart`, `Daten fehlen`, Zustand).

Die Unsicherheit eines Events in einer Lücke des Zeitabgleichs von mehr als 60 min wächst mit dem Abstand zum näheren Stützpunkt (5 ppm [Festlegung], in der Mitte von 2 h rund 18 ms). Ältere Datenbanken können dort noch falsche, als endgültig markierte Zeiten enthalten. Alles neu rechnen, bei angehaltenem `nilm-proc.timer`:

```
sudo -u nilm sqlite3 /var/lib/nilm/nilm.db "UPDATE events SET utc_final = 0, t_start_utc_ns = NULL; DELETE FROM clock_segments;"
sudo -u nilm /opt/nilm/bin/nilm proc --db /var/lib/nilm/nilm.db
```

Die Sicherung liegt ohne Einstellung auf derselben Karte wie das Original. Für den Feldtest `NILM_BACKUP_DIR` in `/etc/default/nilm` auf einen USB-Datenträger setzen.

## Abweichungen vom Schema im Softwareplan 6.3 [Festlegung]

- `units.last_addr`: letzte Quelladresse der Einheit (für Überwachung; die ML-EID verrät die EUI-64 nicht, `eui64` bleibt leer).
- `boot_channels`: Kalibrierung je Kanal aus dem Hello, je Epoche (NF-05).
- `status_log`: zusätzlich `seq`, `kind`, `t_now_us`, `cfg_ver`, `cnt_tx_fail`, `filter_delay_us`, `adc_mode` (stehen im Statuspaket, hatten keine Spalte), `UNIQUE (boot_pk, seq)` für Idempotenz.
- `raw_windows.fs_hz` darf NULL sein, solange von der Epoche kein Status mit `fdata_mhz` vorliegt; `nilm-ingest` (beim nächsten Status) und `nilm-proc` tragen nach. `received` = lückenlos empfangene Abtastwerte ab 0.
- `events.raw_id` ist NULL statt 0, wenn das Event kein Rohdatenfenster hat.
- Alle `CREATE` mit `IF NOT EXISTS`, damit gleichzeitig startende Dienste das Schema nicht doppelt anlegen.

## Offen

- `nilm-chan` gegen das echte `ot-ctl` prüfen (die Tests nutzen eine Nachbildung nach dem Quelltext); automatischer Umzug (Plan 6.6 Punkte 4 und 5) erst nach einem stabilen Feldtest.
- Auf dem Pi: `setup.sh` (Form der Antwort von `ot-ctl ipaddr mleid`, Neustart der Dienste beim Update), Laufzeit von `nilm-proc` nach mehreren Wochen, Bindung an die ML-EID mit aiocoap `udp6`, Verhalten von `adjtimex` unter chrony (`rtcsync`), Laufzeit der Antwort in `nilm-timed` messen.
