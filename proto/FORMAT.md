# Paketformate Sensoreinheit ↔ Pi

Stand 24.12.2026, Protokollversion **1** (Messdaten, CoAP) und **2** (Zeitabgleich, UDP).

**Kurz:** Die Einheit schickt Messdaten in vier Paketarten an den Pi, immer eines nach dem anderen. Der Pi speichert und quittiert; mit der Quittung meldet er auch eine neue Konfiguration oder bittet um Status und Zeitabgleich. Was nicht quittiert ist, bleibt im Flash der Einheit und wird wiederholt. Die Einheit stempelt alles mit ihrer eigenen Uhr, der Zeitabgleich liefert dem Pi die Daten zum Umrechnen in UTC.

| Ich suche … | Abschnitt |
|---|---|
| Regeln für alle Pakete: Transport, Kopf, Fehlercodes, Nummern, Einheiten | [1](#1-gemeinsame-regeln) |
| Quittung des Pi | [2](#2-antwort-auf-post-204-changed) |
| Events `e` · RMS-Reihe `r` · Rohdaten `w` · Status `s` | [3](#3-post-e--events) · [4](#4-post-r--rms-reihe) · [5](#5-post-w--rohdatenfenster-in-stücken) · [6](#6-post-s--status) |
| Konfiguration `c` | [7](#7-get-c--konfiguration) |
| Zeitabgleich | [8](#8-zeitabgleich-udp-5690-version-2) |
| Testvektoren | [9](#9-testvektoren) |
| Wo eine Regel umgesetzt und geprüft ist | [10](#10-festlegungen-und-ihre-umsetzung) |

| Begriff | Bedeutung |
|---|---|
| Event | erkannter Schaltvorgang auf einem Kanal |
| Epoche | Zeit zwischen zwei Neustarts der Einheit, erkennbar an der `boot_id` |
| Hello | erste Statusmeldung nach dem Start, mit den Kanaleinstellungen |
| Serie | mehrere Zeitabgleiche kurz hintereinander |
| Festlegung | eigene Entscheidung, wo der Softwareplan etwas offen ließ |

Grundlage ist der Softwareplan v1.4, Abschnitte 7.2, 7.3 und 8.3, im privaten Arbeits-Repo (`software/SOFTWARE-UMSETZUNGSPLAN.md`); „Plan“ meint im Folgenden dieses Dokument.

Umsetzungen, die gegen dieselben Testvektoren (Abschnitt 9) geprüft werden:

| Seite | Datei | Test |
|---|---|---|
| Einheit (C, ohne Zephyr-Abhängigkeit) | `firmware/sensor/include/proto/nilm_proto.h`, `firmware/sensor/src/net/nilm_proto.c`, `nilm_proto_cfg.c` | `firmware/sensor/tests/proto` (ztest auf `native_sim`, dazu `Makefile.host` für gcc ohne Zephyr) |
| Pi (Python) | `pi/nilm/proto.py` | `pi/tests/test_proto.py` |

## 1. Gemeinsame Regeln

### 1.1 Transport

| Strecke | Weg | Inhalt |
|---|---|---|
| Messdaten | CoAP, UDP 5683, bestätigte Nachrichten (CON), Einheit fragt, Pi antwortet | `POST e` Events, `POST r` RMS-Reihe, `POST w` Rohdatenstück, `POST s` Status, `GET c` Konfiguration |
| Zeitabgleich | eigenes UDP-Protokoll, Port 5690 | Anfrage, Antwort, Nachtrag (Abschnitt 8) |

Die Nutzlast einer CoAP-Nachricht ist höchstens **512 Byte** lang (gilt in beide Richtungen, auch für die Konfiguration). Bei schlechter Funkverbindung senkt `op.max_payload` (Abschnitt 7.2) die Grenze für alles, was die Einheit sendet. Blockweise Übertragung wird nicht verwendet.

### 1.2 Kopf der Messdaten (8 Byte)

Alle Felder **Little-Endian**, ohne Füllbytes. Jede Nutzlast von `e`, `r`, `w`, `s` beginnt mit:

| Offset | Feld | Typ | Bedeutung |
|---|---|---|---|
| 0 | `ver` | u8 | Protokollversion, hier 1 |
| 1 | `type` | u8 | 1 Events, 2 RMS, 3 Rohdaten, 4 Status; 5 ist vorgesehen für die Konfiguration, wird aber nicht gesendet (Abschnitt 7) |
| 2 | `unit_id` | u16 | Kennung der Einheit |
| 4 | `boot_id` | u32 | Zeitepoche der Einträge im Paket (Zufallszahl je Start der Einheit) |

Die `boot_id` im Kopf ist die Epoche der **Einträge**, nicht unbedingt die laufende: Einträge aus dem Flash-Ring, die vor einem Neustart entstanden sind, gehen mit ihrer alten `boot_id` hinaus.

### 1.3 Prüfreihenfolge und Fehlercodes

Beide Dekoder prüfen in dieser Reihenfolge und melden den ersten Verstoß. Die Codes heißen in C `NILM_PROTO_E_*`, in Python `ProtoError.code`.

| Schritt | Prüfung | Code |
|---|---|---|
| 1 | Länge > 512 Byte | `too_long` |
| 2 | Länge < 8 (Kopf) | `short` |
| 3 | `ver` ≠ 1 | `version` |
| 4 | `type` passt nicht zur Ressource | `type` |
| 5 | Länge < fester Teil der Ressource | `short` |
| 6 | Feldwert im festen Teil unzulässig (je Ressource unten) | `range` |
| 7 | Länge ≠ aus den Feldern berechnete Gesamtlänge: kürzer → `short` (abgeschnitten), länger → `length` (Bytes zu viel) | `short` / `length` |
| 8 | Feldwert in einem Datensatz unzulässig | `range` |

Beim Kodieren gelten dieselben Regeln (C: Rückgabe `NILM_PROTO_E_RANGE`, zusätzlich `NILM_PROTO_E_NOSPC` bei zu kleinem Puffer).

**Festlegung, Erweiterungen:**
- Längen sind in Version 1 streng; ein angehängtes Feld bedeutet eine neue Version.
- Reservierte Felder (`rsv`) werden als 0 gesendet und beim Lesen ignoriert.
- Unbekannte Bits in Flag-Feldern werden nicht abgewiesen.

**Was die Einheit nach einer Antwort tut:**

| Antwort des Pi | Anlass | Einheit |
|---|---|---|
| 2.04 | gespeichert | macht mit dem Nächsten weiter |
| 4.00 (Text des Fehlers als Nutzlast) | einer der Fehler oben | verwirft die Nachricht nach drei 4.00 und zählt das |
| 5.03 | Datenbank kann nicht schreiben | wiederholt später |
| keine | Pi aus oder Funk gestört | wiederholt sofort und verwirft nie (**Festlegung**, siehe unten) |

**Festlegung, ausbleibende Antwort:** Ab dem 10. unbeantworteten CoAP-Austausch in Folge legt die Einheit vor jedem weiteren Versuch 30 s Pause ein, bis wieder eine Antwort kommt oder sie sich neu am Netz anmeldet [Schätzung, spart Akku, wenn der Pi länger aus ist].

**Festlegung, nicht speicherbare Werte:** Der Codec lässt jeden u64 und jeden float32 zu, SQLite nicht: Es kennt nur 64-bit-Ganzzahlen mit Vorzeichen, scheitert also ab 2^63, und macht aus NaN ein NULL.
- Mit 4.00 beantwortet der Pi deshalb Einheitenzeiten über 2^52 µs (142 Jahre Laufzeit; bis dahin bleiben auch die Umrechnungen in UTC exakt) und ein `lsb_na`, das NaN oder unendlich ist. Mit 5.03 würde die Einheit ein solches Paket endlos wiederholen.
- Zeitabgleich-Pakete mit solchen Zeiten verwirft er ohne Antwort.

### 1.4 Nummern, Bündel, Epochen

- Jede Datenart hat ihre eigene fortlaufende Nummer (u32). Die Nummern zählen über Neustarts weiter (sie stehen im Flash):
  - Events: `seq` je Event
  - RMS-Reihen: `seq` je Eintrag im Ring `rms_log`; ein Eintrag kann mehrere Pakete füllen (Abschnitt 4)
  - Rohdaten: `raw_id` je Fenster
  - Status: `seq` je Meldung
- **Festlegung:** Eine neue Einheit (leerer Flash) beginnt jede Nummer bei **1**; 0 kommt nicht vor (`raw_id` = 0 heißt im Event „kein Fenster“). Der Pi zählt deshalb auch eine Lücke vor der ersten empfangenen Nummer. Ein Überlauf von u32 ist nicht vorgesehen (bei 2000 Events am Tag nach 5800 Jahren).
- Ein Paket enthält nur Einträge **einer** `boot_id`; das Bündel endet an jedem Wechsel. Ein Events-Paket enthält nur fortlaufende Nummern (`first_seq` … `first_seq + count − 1`); nach einem Ringüberlauf beginnt das nächste Paket an der ersten noch vorhandenen Nummer.
- Die Einheit sendet strikt nacheinander (ein offener Austausch). Die Antwort quittiert die **letzte Nummer des Pakets** (Abschnitt 2). Lücken erkennt und zählt der Pi.

### 1.5 Datentypen und Einheiten

| Größe | Typ | Einheit, Bereich |
|---|---|---|
| Zeiten der Einheit | u64 | µs seit Start (GRTC), Filterlaufzeit bereits abgezogen |
| Zeiten des Pi | u64 | ns seit 1970 (UTC, `CLOCK_REALTIME`) |
| Ströme | u16 (Spitzenwert u32) | mA primär, kalibriert; u16 sättigt bei 65 535 mit Flag „Übersteuerung“ |
| Datenrate | u32 `fdata_mhz` | mHz (4 kSPS = 4 000 000, 3,906 kSPS = 3 906 250) |
| Gleitkomma | float32 | IEEE 754, Little-Endian |
| Rohwerte | int24 | Zweierkomplement, 3 Byte Little-Endian, wie vom ADC (ohne Offsetabzug) |

## 2. Antwort auf POST (2.04 Changed)

| Offset | Feld | Typ | Bedeutung |
|---|---|---|---|
| 0 | `ack_seq` | u32 | letzte Nummer des gespeicherten Pakets (bei `w` siehe Abschnitt 5) |
| 4 | `cfg_ver` | u16 | Sollstand der Konfiguration; **Festlegung:** 0 = für diese Einheit ist keine Konfiguration hinterlegt |
| 6 | `flags` | u16 | Bit 0: bitte Status senden; Bit 1: Zeitabgleich jetzt; übrige 0 |
| 8 | `next_offset` | u16 | **nur** in der Antwort auf `w` (dann 10 Byte): erster noch fehlender Abtastwert |

Länge 8 oder 10 Byte, sonst `length` (< 8: `short`). Die Antwort hat keinen Kopf; sie gehört über das CoAP-Token zur Anfrage.

**Festlegung für die Flags** (der Plan nennt nur ihre Bedeutung):

| Flag | Der Pi setzt es, wenn seit … nichts kam | bei längeren hinterlegten Intervallen |
|---|---|---|
| Bit 0, Status | 25 min | 2,5 Statusintervalle |
| Bit 1, Zeitabgleich | 15 min | 1,5 Abstände der Serien |

- Ohne die rechte Spalte wäre die Meldung bei langen Intervallen mit jeder Quittung überfällig.
- Beide Fristen gelten je Einheit, nicht je Epoche, damit das Nachsenden alter Epochen keine Schleife auslöst.
- Bleibt eine Serie des Zeitabgleichs ohne Antwort, folgt die nächste frühestens nach 10 s, auch wenn Bit 1 gesetzt ist. Sonst löste bei fehlendem Zeitdienst jede Quittung eine Serie aus.

## 3. POST `e` – Events

Fester Teil 16 Byte, dann `count` Datensätze zu 32 Byte.

| Offset | Feld | Typ | Bedeutung |
|---|---|---|---|
| 0 | Kopf | 8 Byte | `type` = 1 |
| 8 | `first_seq` | u32 | Nummer des ersten Events |
| 12 | `count` | u8 | Zahl der Datensätze, ≥ 1 |
| 13 | `rec_size` | u8 | = 32 |
| 14 | `rsv` | u16 | 0 |

Datensatz (Offset relativ zum Datensatz):

| Offset | Feld | Typ | Bedeutung |
|---|---|---|---|
| 0 | `t_start_us` | u64 | Beginn des Übergangs |
| 8 | `dur_ms` | u16 | Dauer des Übergangs, 0xFFFF = Zeitüberschreitung |
| 10 | `ch` | u8 | Kanal 0–7 |
| 11 | `kind` | u8 | 1 steigend, 2 fallend |
| 12 | `flags` | u8 | Bit 0 Übersteuerung, 1 CRC-Fehler im Fenster, 2 zusammengefasst, 3 Rohdaten vorhanden, 4 Zeit grob (10 ms), 5 Lücke im Block, 6 Zeitüberschreitung |
| 13 | `det` | u8 | Nummer des Parametersatzes des Detektors (`cfg_ver` modulo 255); 255 = Flanke am Prüfeingang, kein Schaltereignis |
| 14 | `i_pre_ma` | u16 | Effektivstrom vorher |
| 16 | `i_post_ma` | u16 | Effektivstrom nachher |
| 18 | `i_os_ma` | u16 | größter Effektivwert im Übergang |
| 20 | `i_peak_ma` | u32 | betragsgrößter Abtastwert |
| 24 | `raw_id` | u32 | Nummer des Rohdatenfensters, 0 = keines |
| 28 | `rsv` | u32 | 0 |

Prüfungen: `count` ≥ 1 und `rec_size` = 32 (Schritt 6), `ch` ≤ 7 und `kind` ∈ {1, 2} (Schritt 8). Antwort: `ack_seq` = `first_seq + count − 1`.

Größe: 16 + 32 · `count`. In 512 Byte passen **15** Events (496 Byte); der Plan sieht bis zu 14 je Nachricht vor (464 Byte), das bleibt die Vorgabe für die Firmware. Die Dekoder nehmen bis 15 an (**Festlegung:** Grenze ist allein die Nutzlastgröße).

## 4. POST `r` – RMS-Reihe

| Offset | Feld | Typ | Bedeutung |
|---|---|---|---|
| 0 | Kopf | 8 Byte | `type` = 2 |
| 8 | `seq` | u32 | Nummer des Pakets |
| 12 | `t_last_us` | u64 | Ende des letzten Intervalls |
| 20 | `interval_ms` | u16 | Intervall, ≥ 1 (Standard 1000) |
| 22 | `n` | u8 | Zahl der Zeitpunkte, ≥ 1 |
| 23 | `ch_mask` | u8 | Bit k = Kanal k enthalten, ≠ 0 |
| 24 | Werte | u16 × `n` · popcount(`ch_mask`) | mA |

**Festlegung, Reihenfolge der Werte:** zeitlich geordnet, je Zeitpunkt die enthaltenen Kanäle aufsteigend (`v[i·k + j]` = Zeitpunkt i, j-ter gesetzter Kanal). Zeit des i-ten Zeitpunkts: `t_last_us − (n − 1 − i) · interval_ms · 1000`.

Größe 24 + 2 · `n` · popcount. Standard 30 × 8 Kanäle = 504 Byte. Antwort: `ack_seq` = `seq`.

**Festlegung, mehrere Pakete mit gleicher `seq`:** Ist `op.max_payload` kleiner als die Reihe, teilt die Einheit sie zeitlich aufsteigend in mehrere Pakete mit **derselben** `seq`.
- Jeder Teil ist für sich ein gültiges Paket mit eigenem `n` und eigenem `t_last_us`; die Zeitpunkte sind dieselben wie in der ganzen Reihe. Bei 146 Byte und 8 Kanälen sind das höchstens 7 Zeitpunkte je Paket, also 5 Pakete je Reihe.
- **Einheit:** Als quittiert gilt der Eintrag im Flash erst nach dem letzten Teil. Einen unbeantworteten Teil wiederholt sie, nach einem Neustart beginnt sie die Reihe von vorn, nach drei 4.00 verwirft sie die ganze Reihe.
- **Pi:** braucht keinen Sonderfall. Eindeutig ist eine Zeile durch Epoche und Zeitpunkt, und eine schon bekannte `seq` ist keine Lücke. Ob von einer Reihe Teile fehlen, zeigt ihm nur die Zeitachse.

## 5. POST `w` – Rohdatenfenster in Stücken

| Offset | Feld | Typ | Bedeutung |
|---|---|---|---|
| 0 | Kopf | 8 Byte | `type` = 3 |
| 8 | `raw_id` | u32 | Nummer des Fensters, ≠ 0 |
| 12 | `ch` | u8 | Kanal 0–7 |
| 13 | `fmt` | u8 | 0 = int24 LE, Rohwerte (einziges Format in Version 1) |
| 14 | `n_samples` | u16 | Länge des ganzen Fensters in Abtastwerten |
| 16 | `t_first_us` | u64 | Zeit des ersten Abtastwerts des Fensters |
| 24 | `lsb_na` | float32 | nA primär je LSB einschließlich Kalibrierung |
| 28 | `offset` | u16 | Index des ersten Abtastwerts dieses Stücks |
| 30 | `count` | u16 | Abtastwerte in diesem Stück, ≥ 1 |
| 32 | Daten | 3 · `count` Byte | int24 LE |

Prüfungen (Schritt 6): `raw_id` ≠ 0, `ch` ≤ 7, `fmt` = 0, `count` ≥ 1, `offset + count` ≤ `n_samples`. Größe 32 + 3 · `count`, höchstens **160** Abtastwerte je Stück (genau 512 Byte). Ein Fenster mit 960 Werten (40 + 200 ms bei 4 kSPS) braucht 6 Stücke.

**Festlegung zur Quittung:**
- Der Pi speichert nur lückenlos ab Index 0. Ein Stück mit `offset` > bisher empfangen wird nicht gespeichert.
- Die Antwort trägt immer `next_offset` = Zahl der lückenlos empfangenen Werte. `ack_seq` = `raw_id`, wenn das Fenster vollständig ist, sonst `raw_id − 1`.
- Die Einheit setzt nach jeder Antwort bei `next_offset` fort. Nach einem Neustart (von Einheit oder Pi) beginnt sie mit `offset` 0 und springt mit der ersten Antwort an die richtige Stelle.
- Stücke, deren `ch`, `n_samples`, `t_first_us` oder `lsb_na` nicht zum schon angelegten Fenster passen, beantwortet der Pi mit 4.00.

Die Abtastrate steht nicht im Stück; der Pi nimmt `fdata_mhz` aus dem Status derselben Epoche (Abschnitt 6).

## 6. POST `s` – Status

Fester Teil 66 Byte, beim Hello (`kind` = 1) zusätzlich 8 Kanalblöcke zu 10 Byte (146 Byte).

| Offset | Feld | Typ | Bedeutung |
|---|---|---|---|
| 0 | Kopf | 8 Byte | `type` = 4 |
| 8 | `seq` | u32 | Nummer der Statusmeldung |
| 12 | `kind` | u8 | 0 regelmäßig, 1 Hello nach Start, 2 Zustandswechsel; andere Werte: `range` |
| 13 | `state` | u8 | Betriebszustand, Tabelle unten |
| 14 | `reset_reason` | u8 | Grund des letzten Neustarts, Tabelle unten |
| 15 | `soc_pct` | u8 | Ladestand in %, 255 = unbekannt (z. B. beim Laden über USB) |
| 16 | `uptime_s` | u32 | Laufzeit seit Start |
| 20 | `t_now_us` | u64 | Einheitenzeit beim Erzeugen der Meldung |
| 28 | `vbat_mv` | u16 | Akkuspannung |
| 30 | `cfg_ver` | u16 | aktueller Konfigurationsstand |
| 32 | `fw_ver` | u32 | Firmwareversion, siehe unten |
| 36 | `eh_on_pct` | u8 | Anteil der Zeit mit aktiver Ernte im Statusintervall |
| 37 | `rssi_dbm` | i8 | Empfangspegel vom Parent, 127 = unbekannt |
| 38 | `parent_rloc16` | u16 | RLOC16 des Parent |
| 40 | `cnt_crc` | u16 | CRC-Fehler der ADC-Rahmen |
| 42 | `cnt_lost_blocks` | u16 | verlorene Blöcke, auch solche, die nach einer verpassten DRDY-Flanke mitten im Aufnehmen verworfen wurden |
| 44 | `cnt_chain_restart` | u16 | Neuaufbauten der Erfassungskette |
| 46 | `cnt_overflow` | u16 | Ringüberläufe |
| 48 | `cnt_tx_fail` | u16 | Sendefehler |
| 50 | `cnt_mac_retry` | u16 | MAC-Wiederholungen |
| 52 | `cnt_cca_fail` | u16 | „Kanal belegt“ |
| 54 | `fill_ev_pct` | u8 | Füllstand `ev_log` (noch nicht quittiert) |
| 55 | `fill_rms_pct` | u8 | Füllstand `rms_log` |
| 56 | `fill_raw_pct` | u8 | Füllstand `raw_log` |
| 57 | `temp_c` | i8 | Temperatur des nRF |
| 58 | `filter_delay_us` | u16 | abgezogene Filterlaufzeit |
| 60 | `adc_mode` | u8 | 0 VLP, 1 LP, 2 HR (wie Feld `PWR` im CLOCK-Register); andere Werte: `range` |
| 61 | `pwr_flags` | u8 | Bit 0 USB/Laden, 1 Analogteil nie angelaufen, 2 Analogteil ausgefallen, 3 Trennung bei Unterspannung vermutet |
| 62 | `fdata_mhz` | u32 | Datenrate des ADC in mHz |

Kanalblock (nur bei `kind` = 1, Kanal 0 bis 7 nacheinander):

| Offset | Feld | Typ | Bedeutung |
|---|---|---|---|
| 0 | `pga` | u8 | PGA-Verstärkung |
| 1 | `cal_gain` | float32 | Kalibrierfaktor |
| 5 | `enabled` | u8 | Kanal freigegeben |
| 6 | `cal_offset` | i32 | Offset in LSB |

Die Zähler sind fortlaufend seit Start (u16, laufen über); der Pi bildet Differenzen. Antwort: `ack_seq` = `seq`.

**Festlegungen:**
- `kind` = 2 heißt: `state` ist ein anderer als in der zuletzt erzeugten Meldung. Die Einheit sendet sie sofort nach dem Wechsel. Ein vom Pi oder mit der Taste angeforderter Status ohne Wechsel trägt `kind` = 0; nach einer Anmeldung oder geänderten Konfiguration geht der Zustand mit dem Hello hinaus.
- **Wiederholung:** Eine unbeantwortete, mit 5.03 oder mit 4.00 beantwortete Meldung sendet die Einheit unverändert mit derselben `seq` noch einmal, auch über einen Abriss hinweg. Wird inzwischen ein neuer Status angefordert, folgt er nach der Quittung der alten mit neuer Nummer. Nach drei 4.00 verwirft sie die Meldung; der Pi zählt diese Nummer als Lücke, und bei einem Hello läuft der Betrieb trotzdem weiter. Der Pi speichert jede Nummer einmal und quittiert auch die Wiederholung.
- Reihenfolge und Breite aller Felder wie oben (der Plan zählt die Felder auf, legt aber Offsets und die Reihenfolge der Zähler nicht fest). Die Kanalblöcke stehen genau dann da, wenn `kind` = 1, immer alle 8.
- `state`: 0 `START`, 1 `INBETRIEBNAHME`, 2 `MESSEN`, 3 `ANALOG_AUS`, 4 `ADC_FEHLER`, 5 `AKKU_LEER`, 6 `LAGER` (Zustände aus Plan 4.9). Unbekannte Werte werden gespeichert, nicht abgewiesen.
- `reset_reason`: 0 unbekannt, 1 Einschalten, 2 Reset-Pin, 3 Watchdog, 4 Software, 5 Unterspannung, 6 CPU-Fehler (Lockup/Fault), 7 Wecken aus System OFF. 3 gilt auch für den Task-Watchdog, der per Software neu startet; die Firmware erkennt ihn an einer Marke im RAM [prüfen, ob das RAM den Software-Reset übersteht]. Abbildung aus `hwinfo_get_reset_cause()` in der Firmware [prüfen, welche Bits der nRF54LM20A liefert].
- `fw_ver`: Byte 3 Haupt-, Byte 2 Neben-, Byte 1 Patch-Version, Byte 0 Build (0 = Release); 0x00010200 = 0.1.2.

## 7. GET `c` – Konfiguration

**Festlegung:** Anfrage `GET c?u=<unit_id>&v=<cfg_ver>` (der Plan nennt nur `v`; ohne `u` müsste der Pi die Einheit aus der Quelladresse erraten).

| Antwort | Bedeutung |
|---|---|
| 2.05 mit CBOR-Nutzlast | ein anderer Stand ist hinterlegt |
| 2.03 | `v` entspricht schon dem Sollstand |
| 4.04 | für die Einheit ist nichts hinterlegt |
| 4.00 | kein gültiges `u` |

Einen Stand, den die Einheit nicht lesen kann oder der ihre Grenzen verletzt, übernimmt sie gar nicht und fragt erst wieder, wenn der Pi einen anderen `cfg_ver` meldet oder sie neu gestartet ist. Der Kopf aus 1.2 wird hier nicht verwendet, `type` = 5 bleibt frei.

### 7.1 CBOR-Teilmenge

- Oberste Ebene: eine Abbildung (Haupttyp 5) mit Ganzzahl-Schlüsseln (Haupttyp 0).
- Werte: Ganzzahlen (Haupttyp 0 und 1), Gleitkomma **nur als float32** (`0xFA`), Listen (4), Abbildungen (5). Nur bestimmte Längen; keine Tags.
- Kodiert wird mit der kürzesten Ganzzahl-Darstellung, Schlüssel aufsteigend.
- **Nur gesetzte Werte werden übertragen**; was fehlt, behält die Einheit (Teil-Konfiguration). `cfg_ver` (Schlüssel 0) muss immer da sein.
- **Unbekannte Schlüssel** werden übersprungen (alle obigen Haupttypen, auch Text/Bytes, Verschachtelung insgesamt höchstens 4 Ebenen), damit der Pi neue Parameter einführen kann.
- Fehler: abgeschnitten → `short`, Bytes nach dem Ende der Abbildung → `length`, falscher Typ oder Wert außerhalb des Bereichs → `range`, > 512 Byte → `too_long`.

### 7.2 Schlüssel

| Schlüssel | Name | Wert |
|---|---|---|
| 0 | `cfg_ver` | u16 |
| 1 | `channels` | Liste von höchstens 8 Abbildungen, Schlüssel unten |
| 2 | `det` | Abbildung: 0 `w_half` u8 (Fensterlänge W in Halbschritten), 1 `gap_half` u8 (Lücke G), 2 `rest_ma` u16 und 3 `rest_permille` u16 (Ruhekriterium), 4 `max_trans_ms` u16 |
| 3 | `raw` | Abbildung: 0 `pre_samples` u16, 1 `post_samples` u16, 2 `max_per_hour` u16 |
| 4 | `op` | Abbildung: 0 `rms_interval_ms` u16, 1 `sync_interval_s` u16, 2 `poll_idle_ms` u32, 3 `poll_active_ms` u16, 4 `bundle_ms` u16, 5 `status_interval_s` u16, 6 `max_payload` u16 (146–512; ein Hello ist 146 Byte lang und wird nicht geteilt) |

Kanaleintrag: 0 `ch` (0–7, Pflicht), 1 `enabled` (0/1), 2 `pga` (1–128), 3 `cal_gain` (float32), 4 `cal_offset` (i32, LSB), 5 `thr_abs_ma` u16, 6 `thr_rel_permille` u16 (‰ statt %, damit 3 % ganzzahlig bleibt), 7 `raw_enabled` (0/1).

Die Parameter folgen der Tabelle in Plan 4.6. Thread-Datensatz und Serveradresse werden bewusst nicht über Funk gesetzt (E14). In C liefert `nilm_cfg_decode()` je Gruppe eine Maske `present` (Bit k = Schlüssel k war da).

## 8. Zeitabgleich, UDP 5690 (Version 2)

Eigene Versionsnummer **2**, weil `seq` und `prev_seq` gegenüber dem Mesh-Test (`tools/meshtest/mt_server.py`, Version 1, u16) auf u32 verbreitert sind. Little-Endian, keine Längenreserve.

Anfrage (`type` = 1) und Nachtrag (`type` = 3), je 32 Byte:

| Offset | Feld | Typ | Bedeutung |
|---|---|---|---|
| 0 | `ver` | u8 | 2 |
| 1 | `type` | u8 | 1 Anfrage, 3 Nachtrag |
| 2 | `unit_id` | u16 | |
| 4 | `boot_id` | u32 | |
| 8 | `seq` | u32 | Nummer dieses Austauschs (je Epoche ab 0) |
| 12 | `prev_seq` | u32 | Nummer des vorigen beantworteten Austauschs, 0xFFFFFFFF = keiner |
| 16 | `t1_us` | u64 | GRTC unmittelbar vor dem Senden |
| 24 | `prev_t4_us` | u64 | GRTC beim Empfang der Antwort auf `prev_seq` |

Antwort (`type` = 2), 36 Byte:

| Offset | Feld | Typ | Bedeutung |
|---|---|---|---|
| 0 | `ver`, `type` | u8, u8 | 2, 2 |
| 2 | `unit_id` | u16 | gespiegelt |
| 4 | `boot_id` | u32 | gespiegelt |
| 8 | `seq` | u32 | gespiegelt |
| 12 | `t1_us` | u64 | gespiegelt |
| 20 | `t2_utc_ns` | u64 | Empfangszeit (Kernel-Zeitstempel `SO_TIMESTAMPNS`) |
| 28 | `t3_utc_ns` | u64 | unmittelbar vor dem Senden |

Prüfung: Länge < 2 → `short`, `ver` ≠ 2 → `version`, falscher `type` → `type`, dann genaue Länge (`short`/`length`).

**Festlegungen:**
- Der Nachtrag hat dasselbe 32-Byte-Format wie die Anfrage; `seq` und `t1_us` werden als 0 gesendet und ignoriert. Auf einen Nachtrag antwortet der Pi nicht.
- `seq` beginnt je Epoche bei 0 und zählt über alle Serien weiter. `prev_seq` nennt den letzten Austausch, **dessen Antwort ankam**; ging eine Antwort verloren, bleibt der vorige stehen.
- Die Serien-Zugehörigkeit steht nicht im Paket; `nilm-proc` gruppiert Austausche mit weniger als 5 s Abstand der `t1` zu einer Serie (Serie: 8 × 150 ms, Abstand der Serien ≥ 60 s).
- Der Pi antwortet nur, wenn der Kernel seine Uhr als synchron führt (`adjtimex` liefert nicht `TIME_ERROR`, d. h. chrony hat eine gültige Quelle) [prüfen am Pi: chrony muss dafür die Kernel-Uhr führen, Standard bei Raspberry Pi OS].

## 9. Testvektoren

`proto/vectors/<name>.hex` (Bytes als Hex, 32 Byte je Zeile, Zeilen mit `#` sind Kommentare) und `<name>.json`:

```json
{"name": "events_normal", "message": "events", "description": "…", "len": 80,
 "roundtrip": true, "fields": { … }}
```

oder bei Fehlerfällen `"error": "short" | "length" | "too_long" | "version" | "type" | "range"` statt `fields`. `message` ist einer von `events`, `rms`, `raw`, `status`, `ack`, `sync_req`, `sync_resp`, `config`. Die Feldnamen in `fields` sind die Namen der Strukturglieder in `nilm_proto.h` und der Datenklassen in `proto.py`; Gleitkommawerte stehen als der Wert, den ein float32 tatsächlich trägt. `roundtrip: false` heißt: nur Dekodieren prüfen (Konfiguration mit unbekannten Schlüsseln, die der Kodierer nicht erzeugt).

Je Nachricht gibt es mindestens einen Normalfall, einen Grenzfall und einen Fehlerfall. Grenzfälle mit genau 512 Byte: `rms_max512` (61 Zeitpunkte × 4 Kanäle), `raw_chunk512` (160 Abtastwerte); `events_max` ist mit 15 Events (496 Byte) das größte Events-Paket. Für die Nachrichten fester Länge (Status, Antwort, Zeitabgleich) sind die Grenzfälle Extremwerte der Felder.

Erzeugt werden die Dateien mit `proto/vectors/gen_vectors.py`. Das Skript baut die Bytes Feld für Feld selbst (mit `struct`), unabhängig von beiden Codecs; die Dateien werden eingecheckt und sind die eine Quelle der Wahrheit:

```
python3 proto/vectors/gen_vectors.py --check   # Dateien unverändert?
python3 proto/vectors/gen_vectors.py           # nach einer Formatänderung neu schreiben
```

Geprüft wird in beide Richtungen: Python dekodiert jeden Vektor und vergleicht mit `fields`, kodiert `fields` und vergleicht mit den Bytes; Fehlervektoren müssen genau den genannten Code liefern. Der C-Test bekommt die Vektoren als Header, den `firmware/sensor/tests/proto/gen_vectors_h.py` beim Bauen aus denselben Dateien erzeugt.

## 10. Festlegungen und ihre Umsetzung

Pfade der Einheit relativ zu `firmware/sensor/`, des Pi relativ zu `pi/`. „Vektoren“ sind die Dateien aus Abschnitt 9; sie laufen in `tests/proto` (`test_vectors`) und in `tests/test_proto.py` (`test_vector`). Alle genannten Tests laufen ohne Hardware; was erst am Gerät zu prüfen ist, steht unter der Tabelle.

| Festlegung | Einheit | Pi | geprüft durch |
|---|---|---|---|
| Strenge Längen, `rsv` = 0, unbekannte Flag-Bits erlaubt (1.3) | `src/net/nilm_proto.c` | `nilm/proto.py` | Vektoren `*_err_*`; `tests/proto` `test_encode_limits` |
| Drei 4.00: verwerfen; 5.03: später wiederholen (1.3) | `net_plan.c`, `net.c` `drop_message()` | `ingest.py` `_handle()` | `tests/logic` `test_dropped_after_three_rejects`, `test_rejected_hello_lets_data_pass`, `test_server_busy_waits`; `test_ingest.py` `test_bad_payload_and_locked_database` |
| Nicht speicherbare Zeiten und `lsb_na`: 4.00 (1.3) | erzeugt keine | `ingest.py`, `timed.py` | `tests/test_ingest.py`, `tests/test_timed.py` |
| Pause nach 10 unbeantworteten Austauschen (1.3) | `net_plan.c` | – | `tests/logic` `test_timeout_repeats_forever`, `test_attach_ends_pause` |
| Nummern ab 1, Lücke vor der ersten zählt (1.4) | `src/store/ring.c`, `store.c` | `ingest.py` `_note_seq()` | `tests/store` `test_events_bundle_and_ack`, `test_status_seq_survives_restart`; `test_ingest.py` `test_gap_counted_and_last_seq_still_acked`, `test_gap_detected_across_boot_ids` |
| `cfg_ver` = 0: nichts hinterlegt; Bedingungen der Flags (2) | `net.c` `check_cfg_ver()`, `post()` | `ingest.py` `_ack()` | `tests/net` `test_config_is_applied_and_followed_by_hello`; `test_ingest.py` `test_ack_flags_and_cfg_ver` |
| Sperrzeit nach unbeantworteter Serie (2) | `net_plan.c` | – | `tests/logic` `test_requested_sync_respects_lockout`, `test_unanswered_sync_does_not_block_data` |
| Events: bis 15 je Paket zulässig, die Einheit sendet bis 14 (3) | `net_plan.c` `net_plan_ev_max()` | `proto.py` | Vektor `events_max`; `tests/logic` `test_sizes_and_backoff` |
| RMS: Werte zeitlich geordnet, Kanäle aufsteigend (4) | `src/store/rms_pack.c` | `proto.py` `Rms.rows()` | Vektoren `rms_*`; `tests/logic` `test_thirty_seconds_make_one_packet`; `test_proto.py` `test_rms_rows_time_axis` |
| RMS-Reihe in mehreren Paketen mit gleicher `seq` (4) | `net_plan.c` `net_plan_rms_part()`, `net.c` `send_rms()` | kein Sonderfall, `ingest.py` `rms()` | `tests/logic` `test_rms_parts`; `tests/net` `test_rms_in_parts_acked_after_last`; `tests/test_ingest.py`, `tests/test_e2e.py` |
| Rohdaten: lückenlos ab 0, `next_offset`, abweichende Metadaten → 4.00 (5) | `net.c` `send_raw()` | `ingest.py` `raw()` | `tests/net` `test_raw_resumes_where_pi_says`; `test_ingest.py` `test_raw_window_in_chunks_with_resume`, `test_raw_chunk_with_other_metadata_is_refused` |
| Status: Felder, Kanalblöcke bei `kind` = 1 (6) | `src/net/status.c`, `nilm_proto.c` | `ingest.py` `status()` | Vektoren `status_*`; `test_ingest.py` `test_hello_fills_boot_and_calibration` |
| `kind` = 2 und Wiederholung mit gleicher Nummer (6) | `net.c` `send_status()` | `ingest.py` `status()` | `tests/net` `test_status_repeats_unchanged_then_reports_change`, `test_radio_off_gives_up_and_old_status_precedes_hello`; echter Funk siehe unten |
| `reset_reason`, auch Task-Watchdog (6) | `src/diag/reset_reason.c`, `diag.c` | speichert den Wert | `tests/logic` `test_codes_match_format`, `test_task_watchdog_mark` |
| `GET c?u=&v=`, 2.03, 4.04 (7) | `net.c` `fetch_config()` | `ingest.py` `config()` | `tests/net` `test_unusable_config_is_fetched_once`; `test_ingest.py` `test_config_responses` |
| CBOR-Teilmenge, unbekannte Schlüssel überspringen (7.1) | `src/net/nilm_proto_cfg.c` | `proto.py` | Vektoren `config_*` |
| Teil-Konfiguration, ganz oder gar nicht übernehmen (7) | `src/cfg/cfg.c`, `cfg_core.c` | `proto.py` | `tests/cfg` `test_partial_remote_config_survives_restart`, `test_invalid_config_changes_nothing`; `test_proto.py` `test_config_partial_leaves_unset_fields_none` |
| `max_payload` 146 bis 512 (7.2) | `cfg_core.c`, `nilm_proto_cfg.c` | `proto.py` | `tests/cfg` `test_check_ranges`, `tests/proto` `test_encode_limits` |
| Zeitabgleich: Nachtrag, `seq` je Epoche ab 0 (8) | `src/tsync/tsync.c` | `timed.py` | Vektoren `sync_*`; `tests/logic` `test_series_carries_previous_t4`, `test_foreign_stale_and_duplicate_answers`; `test_timed.py` `test_answer_uses_kernel_receive_time_and_writes_afterwards` |
| Serie = Abstand unter 5 s (8) | – | `proc.py` | `tests/test_proc.py` |
| Antwort nur bei synchroner Uhr (8) | wartet die Sperrzeit ab | `timed.py` `kernel_clock_synchronised()` | `test_timed.py` `test_no_answer_while_clock_unsynchronised` |

Offen, nur mit Hardware zu prüfen:

- Ablauf in `net.c` mit echtem Funk (gegen ein nachgebildetes OpenThread prüft ihn `tests/net`): Wiederholung des Status über einen Abriss, `kind` = 2 beim Zustandswechsel, letzter Status vor dem Abschalten, geteilte RMS-Reihe bei `max_payload` = 200, Zeitabgleich nach Parent-Wechsel.
- Welche Reset-Bits der nRF54LM20A liefert und ob die Watchdog-Marke im RAM den Software-Reset übersteht (6).
- `adjtimex` mit chrony auf dem Pi (8).
