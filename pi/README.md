# Empfangseinheit (Raspberry Pi)

Das Python-Paket `nilm` empfängt die Daten der Sensoreinheiten, rechnet deren Zeiten in UTC um und legt alles in SQLite-Datenbanken ab. Es läuft auf einem Pi 5 mit OpenThread Border Router (OTBR). **Noch nicht auf dem Pi erprobt**, nur mit simulierten Einheiten.

```mermaid
flowchart LR
  E[Sensoreinheiten] -- "Messdaten<br/>CoAP 5683" --> I[nilm-ingest]
  E <-- "Zeitabgleich<br/>UDP 5690" --> T[nilm-timed]
  I --> DB[(nilm.db<br/>raw.db)]
  T --> DB
  DB <--> P[nilm-proc]
  DB --> C["nilm status, export, …"]
```

| Dienst | Läuft | Aufgabe |
|---|---|---|
| `nilm-ingest` | dauernd | nimmt Messdaten an und quittiert erst, wenn sie gespeichert sind |
| `nilm-timed` | dauernd | Zeitdienst für die Einheiten, antwortet nur bei synchroner Uhr |
| `nilm-proc` | alle 60 s | rechnet Einheitenzeit in UTC um, bildet Betriebszyklen und Warnungen |
| `nilm-chan` | alle 6 h | misst den Störpegel der Funkkanäle und empfiehlt einen. Das Netz zieht nie von selbst um |
| `nilm-backup` | nachts | sichert beide Datenbanken |

Begriffe: Eine **Epoche** ist die Zeit zwischen zwei Neustarts einer Einheit. Ein **Event** ist ein erkannter Schaltvorgang, die **Dauerreihe** der Effektivstrom je Sekunde.

## Ausprobieren ohne Hardware

```
python3 -m venv .venv && . .venv/bin/activate
pip install -e "pi[test]"

nilm ingest --db /tmp/n/nilm.db --host ::1 &
nilm timed  --db /tmp/n/nilm.db --host ::1 --no-sync-check &
python3 tools/unit_sim.py --host ::1 --events 100 --loss-req 0.15 --loss-resp 0.15 --restarts 3
nilm proc   --db /tmp/n/nilm.db
nilm units  --db /tmp/n/nilm.db
```

Der Simulator läuft etwa 45 s; mit `--events 1000` dauert es mehrere Minuten, weil er auf jedes verlorene Paket wartet. Am Ende zeigt `nilm units` 100 Events, keines fehlend. Auf einem Rechner ohne IPv6 überall `127.0.0.1` statt `::1` angeben und bei `nilm ingest` zusätzlich `--transport simplesocketserver`.

Was der Simulator nachbildet: [tools/README.md](../tools/README.md#einheiten-simulator).

**Tests:** `cd pi && pytest`, ohne Netz nach außen. Geprüft werden:

- Paketformat gegen `proto/vectors/`, Datenbank, `nilm-ingest` mit echtem CoAP-Client auf der Loopback-Schnittstelle, `nilm-timed` über UDP
- Uhrmodell mit künstlicher Drift (+45 ppm) und einer Serie mit Ausreißern
- der ganze Weg mit `tools/unit_sim.py`: verlorene Anfragen und Antworten, zwei Neustarts, Ringüberlauf, Neustart von `nilm-ingest` mitten im Lauf. Danach müssen Vollständigkeit, Duplikate, gezählte Lücken, Rohdatenfenster und Zeitfehler stimmen

Ohne IPv6, z. B. im Container, weichen die Tests auf 127.0.0.1 und den aiocoap-Transport `simplesocketserver` aus.

## Auf dem Pi einrichten

Voraussetzungen: OTBR läuft (`otbr-agent`) und das Thread-Netz ist gebildet, chrony führt die Uhr (statt `systemd-timesyncd`, mit der Einstellung `rtcsync`), Python ≥ 3.11.

```
cd pi && sudo ./setup.sh
```

Derselbe Aufruf spielt ein Update ein und startet die Dienste neu. Das Skript legt an:

- Benutzer `nilm`, Programm in `/opt/nilm`, Datenbanken in `/var/lib/nilm/`
- `/etc/default/nilm` mit der Thread-Adresse des Pi (`NILM_COAP_HOST` = ML-EID), damit die Dienste nur auf `wpan0` hören, also im Thread-Netz. Nennt `ot-ctl ipaddr mleid` keine gültige Adresse, bricht es ab, bevor es etwas ändert.
- die Dienste aus `systemd/`: `nilm-ingest.service`, `nilm-timed.service`, `nilm-proc.timer`, `nilm-chan.timer`, `nilm-backup.timer`. Alle rechnen in UTC (`TZ=UTC`); die beiden Dauerdienste starten nach `otbr-agent` und nach einem Fehler neu (`Restart=always`)

`nilm-timed` antwortet nie, wenn `rtcsync` fehlt; das Skript warnt davor.

**Vor dem Feldtest:** `NILM_BACKUP_DIR` in `/etc/default/nilm` auf einen USB-Datenträger setzen. Sonst liegt die Sicherung auf derselben Karte wie das Original.

## Bedienen

```
nilm status                      # Warnungen, Neustarts, Akku, Speicher, Zähler, Zeiten ohne Messung
nilm sync report                 # Zeitabgleich: Laufzeit, Drift, Unsicherheit je Epoche
nilm raw show 1 42 > fenster.csv # Rohdatenfenster 42 von Einheit 1, t = 0 ist der Beginn des Events

# Kanäle zuordnen: Einheit 1, Kanal 0 und 4
nilm channels set 1 0 --from anfang --label F3 --phase L1 --device Kühlschrank --idle-ma 5
nilm channels set 1 4 --device Drehbank --three-phase 1 --phase L2

# Export; Parquet mit --format parquet (braucht: pip install 'nilm[parquet]')
nilm export --from 2027-02-01 --to 2027-02-08 --rms -o woche1.csv

sudo nilm channel scan           # vor dem Bilden des Netzes: ruhigsten Funkkanal suchen
sudo nilm channel measure        # sofort messen und Empfehlung ausgeben
```

Eine Kanalzuordnung gilt ab `--from` (ohne Angabe ab jetzt). Wird umgeklemmt, behalten alte Daten so ihre Bedeutung.

### Konfiguration an eine Einheit schicken

```
echo '{"op": {"sync_interval_s": 120}}' > cfg.json
nilm config push 1 cfg.json --db /var/lib/nilm/nilm.db
```

Die Einheit erfährt mit der nächsten Quittung (`cfg_ver`) davon und holt die Konfiguration mit `GET c` ab. Alle Schlüssel stehen in [FORMAT.md, Abschnitt 7.2](../proto/FORMAT.md#72-schlüssel).

- **Nur Änderungen angeben.** Der Befehl führt sie mit dem letzten Stand zusammen und legt den Gesamtstand ab. `--replace` beginnt ohne den letzten Stand neu. Das setzt an der Einheit nichts zurück: Nicht genannte Werte behält sie.
- **Unzulässige Werte** weist der Befehl ab, nach denselben Regeln wie die Einheit (`cfg_check()` in `firmware/sensor/src/cfg/cfg_core.c`). Übernimmt eine Einheit den Stand trotzdem nicht, warnt `nilm status` nach 30 min.
- **Vorsicht bei der Kalibrierung:** Ein einmal geschicktes `cal_gain` steckt in jedem späteren Gesamtstand und gilt an der Einheit als im aktuellen ADC-Modus kalibriert. Nach einem Wechsel des Oszillators (anderer ADC-Modus) oder einer Kalibrierung direkt an der Einheit deshalb zuerst den neuen Wert ablegen (nach dem Oszillatorwechsel vorher neu kalibrieren), dann andere Einstellungen ändern. Sonst gilt der alte Faktor unbemerkt weiter.
- **Längere Intervalle:** Der Pi fordert einen Status erst nach 2,5 `status_interval_s` (mindestens 25 min) an, einen Zeitabgleich nach 1,5 `sync_interval_s` (mindestens 15 min).

## Daten richtig lesen

**Fehlendes Event heißt nicht „Gerät war aus“.** Vor jedem Vergleich mit einem Gerät `measurement_gaps` ansehen. Eine noch andauernde Lücke steht dort bis zum letzten Lauf von `nilm-proc` mit vorläufigem Grund:

| Grund | Bedeutung |
|---|---|
| Zustand der Einheit | sie misst gerade nicht |
| `kein Kontakt` | sie misst wahrscheinlich weiter und sendet nach |
| `kein Zeitabgleich` | Daten lassen sich noch nicht in UTC umrechnen |
| `Daten stehen aus` | Daten sind noch nicht angekommen |

Kommen die Daten nach, verschwindet die Lücke oder bekommt ihren endgültigen Grund (`Neustart`, `Daten fehlen` oder den Zustand der Einheit).

**Ladung ist eine Näherung** aus den 1-s-Werten: Energie ≈ 230 V × Ladung, ohne Phasenwinkel.

**Zeitunsicherheit:** Liegt ein Event in einer Lücke des Zeitabgleichs von mehr als 60 min, wächst sie mit dem Abstand zum näheren Stützpunkt (5 ppm [Festlegung], in der Mitte von 2 h rund 18 ms).

**Alles neu rechnen:** Ältere Datenbanken können in solchen Lücken falsche Zeiten enthalten, die als endgültig markiert sind. Dann bei angehaltenem `nilm-proc.timer`:

```
sudo -u nilm sqlite3 /var/lib/nilm/nilm.db "UPDATE events SET utc_final = 0, t_start_utc_ns = NULL; DELETE FROM clock_segments;"
sudo -u nilm /opt/nilm/bin/nilm proc --db /var/lib/nilm/nilm.db
```

## Module

| Datei in `nilm/` | Aufgabe |
|---|---|
| `cli.py` | Kommandozeile `nilm` und Einstiegspunkte der Dienste |
| `proto.py` | Pakete kodieren und dekodieren nach [FORMAT.md](../proto/FORMAT.md) |
| `ingest.py` | CoAP-Server für `e`, `r`, `w`, `s`, `c`. Schreibt in einer Transaktion und quittiert erst danach. Doppelte Pakete schaden nicht (eindeutig je `(boot_pk, seq)`), Lücken zählt `ingest_state`, unmögliche Einheitenzeiten → 4.00 |
| `timed.py` | Zeitdienst, Empfangszeit aus dem Kernel (`SO_TIMESTAMPNS`). Schreibt erst nach der Antwort in einem eigenen Thread; fällt der aus, endet der Dienst und systemd startet ihn neu |
| `proc.py` | Uhrmodell je Epoche: kürzeste Laufzeit (Minimum-RTT) je Serie, Ausreißerregel, gewichtete lokale Geraden über ±30 min, in längeren Lücken Interpolation zwischen beiden Rändern (`clock_segments`). Damit UTC für Events und Dauerreihe. Schreibt nur Geändertes, Epochen ohne Neues überspringt es. Ruft `prep` und `monitor` auf |
| `prep.py` | Ein/Aus/Laständerung und Vergleich mit der Dauerreihe (`event_checks`), Betriebszyklen mit Ladung (`load_cycles`), Zeiten ohne Messung mit Grund (`measurement_gaps`), Phasen mehrphasiger Geräte |
| `monitor.py` | Warnungen mit Beginn und Ende (`alerts`): kein Kontakt, Akku, Speicher, Zähler, Events der laufenden Epoche ohne Zeit, unerwarteter Neustart, Konfiguration nicht übernommen |
| `config.py` | Konfiguration zusammenführen und prüfen |
| `chan.py` | Störpegel an Zentrale und Routern über `ot-ctl` |
| `export.py`, `backup.py` | CSV/Parquet, Sicherung |
| `db.py` | Verbindungen (WAL, `synchronous=NORMAL`, `busy_timeout=5000`, `foreign_keys`), Migration über `PRAGMA user_version`, unbekannte Einheiten und Epochen anlegen |
| `schema.sql`, `schema_raw.sql`, `migrate_2.sql` | Schema von `nilm.db` und `raw.db` (Version 1), Erweiterung für die Aufbereitung (Version 2) |

## Abweichungen vom Schema im Softwareplan 6.3 [Festlegung]

- `units.last_addr`: letzte Quelladresse der Einheit, für die Überwachung. `eui64` bleibt leer, weil die ML-EID die EUI-64 nicht verrät.
- `boot_channels`: Kalibrierung je Kanal aus dem Hello, je Epoche.
- `status_log`: zusätzlich `seq`, `kind`, `t_now_us`, `cfg_ver`, `cnt_tx_fail`, `filter_delay_us`, `adc_mode` aus dem Statuspaket; `UNIQUE (boot_pk, seq)` gegen Doppelte.
- `raw_windows.fs_hz` ist NULL, solange von der Epoche kein Status mit `fdata_mhz` vorliegt; `nilm-ingest` (beim nächsten Status) und `nilm-proc` tragen den Wert nach. `received` = lückenlos empfangene Abtastwerte ab 0.
- `events.raw_id` ist NULL statt 0, wenn das Event kein Rohdatenfenster hat.
- Alle `CREATE` mit `IF NOT EXISTS`, damit gleichzeitig startende Dienste das Schema nicht doppelt anlegen.

## Offen: auf dem Pi prüfen

- `setup.sh`: Antwort von `ot-ctl ipaddr mleid`, Neustart der Dienste beim Update
- `nilm-timed`: Laufzeit der Antwort, `adjtimex` unter chrony mit `rtcsync`
- `nilm-ingest`: Bindung an die Thread-Adresse (ML-EID) mit aiocoap `udp6`
- `nilm-proc`: Laufzeit nach mehreren Wochen Daten
- `nilm-chan`: gegen das echte `ot-ctl` (die Tests nutzen eine Nachbildung). Automatischer Umzug (Plan 6.6, Punkte 4 und 5) erst nach einem stabilen Feldtest
