# Umsetzungsstand Software

Fortschritt gegenüber `software/SOFTWARE-UMSETZUNGSPLAN.md` (Arbeitsordner). Bei jedem erledigten Schritt hier abhaken, mit Datum und Beleg (Commit, Messung, Log).

Legende: ✅ erledigt · 🔶 begonnen / teilweise · ⬜ offen

## Überblick Meilensteine

| MS | Ziel | Status |
|---|---|---|
| **M0 Grundgerüst** | 22.11.2026 | 🔶 Firmware-Seite fertig, Pi/OTBR offen |
| M1 ADC an Einheit 01 (Plan v1.4) | KW 1/2027 | 🔶 Bring-Up 19.12. belegt, `adc`/`acq` Stufe A geschrieben (ungetestet) |
| M2 Hardware-Kette und Zeit | siehe Plan v1.4, 11 | 🔶 Minimalprogramm `firmware/acqtest/` (T-ACQ-0) geschrieben, ungetestet |
| M3 Erkennung und Speicher | 10.01.2027 | 🔶 Referenz und C-Fassung, Flash-Ringe geschrieben und modulgetestet, nicht auf Hardware (22.12.) |
| M4 Gesamtkette | siehe Plan v1.4, 11 | 🔶 Protokoll v1 mit Testvektoren, Pi-Paket `nilm` (pytest grün), auf dem Pi nicht erprobt |
| M5 Betrieb und Energie | 07.02.2027 | 🔶 Betriebszustände, Watchdog, OLED geschrieben (22.12.), Strommessung offen |
| M6 Nachweise und Feldtest | 07.03.2027 | ⬜ |
| M7 Auswertung | 31.03.2027 | ⬜ |

## M0 Grundgerüst

Abnahme laut Plan: Einheit erscheint in `ot-ctl child table`, Echo über 1 h ohne Abriss.

| Schritt | Status | Datum | Beleg / Notiz |
|---|---|---|---|
| Repository-Struktur nach Plan 3.2 | ✅ | 13.11. | lokal `C:\nilm\distributed-nilm-sensor`, Basis = GitHub-Repo, noch nicht gepusht |
| NCS-Workspace, Version fest (E9) | ✅ | 13.11. | `firmware/west.yml` → NCS **v3.4.2** (neueste stabile; v3.5.0 nur Preview). Workspace `C:\nilm` |
| Eigene Board-Definition (E9) | ✅ | 13.11. | `sensoreinheit_rev15/nrf54lm20a/cpuapp`, abgeleitet von Seeed `xiao_nrf54lm20a` (sdk-zephyr main) |
| „Hello“ mit Konsole auf dem XIAO | ✅ | 13.11. | Feld- und Labor-Build bauen und laufen; Konsole COM3, 115200; Labor-Shell (`device list`, `sensor get charger`) |
| nPM1300 erreichbar, Ladeschluss 4,10 V (E6) | ✅ | 13.11. | `npm1300@6b` und `charger` READY, VBAT 4,125 V gelesen; `CONFIG_SENSOR=y` nötig, damit der Treiber `term-microvolt` schreibt |
| OpenThread-CLI-Sample auf dem XIAO (Risiko 21) | ✅ | 13.11. | `nrf/samples/openthread/cli` auf `sensoreinheit_rev15`: Netz gebildet, Zustand **leader**, Kanal 16; Energiescan Kanal 11–26 liefert Werte (−84…−92 dBm) → 802.15.4-Funk auf dem nRF54LM20A läuft |
| RCP für den nRF52840-Dongle bauen | ✅ | 13.11. | baut im selben Workspace (v3.4.2) ohne Snippet; Hex in `firmware/rcp/` |
| RCP flashen | ✅ | 16.11. | statt des Dongles ein **nice!nano** (Board `promicro_nrf52840/nrf52840/uf2`, UF2 kopieren), Konfiguration in `firmware/rcp/nice_nano/` |
| Pi 5: OTBR (`ot-br-posix`) mit RCP | ✅ | 16.11. | Commit `a25e33f`, nativ auf Debian 13, Infrastruktur `wlan0`, Start über `tools/meshtest/pi_otbr_start.sh` |
| Pi: chrony | ✅ | 16.11. | synchron, Abweichung < 1 ms |
| Einheit tritt dem Netz des Pi bei (Datensatz, E14) | ✅ | 16.11. | Testnetz Kanal 25, Datensatz in `tools/meshtest/dataset.secret` (nicht im Git); als Kind, SED und Router geprüft |
| Ping und CoAP-Echo, 1 h ohne Abriss | 🔶 | 16.11. | etwa 40 min Dauerverkehr mit eigener UDP-Quittung statt CoAP (Testfirmware `firmware/meshtest`), 1-h-Lauf steht aus |

**Mesh-Test 16.11.2026:** Zeitstempelfehler zwischen zwei Knoten 0,7 ms im Mittel (SED, ein Hop), größter Wert über 992 Flanken 19,8 ms (Poll 100 ms). Bericht: Arbeitsordner `analyse/mesh-test-2026-11-16/MESH-TEST-UND-ARCHITEKTURBEWERTUNG.md`.

## M1/M2/M4: Code für das finale System (Stand 20.12.2026, Zweig `claude/project-thread-el5ltw`)

Termine und Arbeitspakete nach Softwareplan v1.4, Abschnitt 11.1 (Arbeitsordner). Alles in der Cloud gebaut und mit Modultests geprüft, **nichts davon lief bisher auf der Hardware oder auf dem Pi**.

| Schritt | Status | Datum | Beleg / Notiz |
|---|---|---|---|
| Bring-Up Einheit 01 (digitale Kette, 8 Kanäle, 0 CRC-Fehler) | ✅ | 19.12. | `docs/bringup/einheit-01-protokoll.md`, PR #4–#6 |
| AP1 `adc`-Modul, gemeinsamer Grundcode `firmware/lib/ads131m08/` | 🔶 | 20.12. | Commits `6f99dd3`, `bd9967f`; ztest native_sim/native/64: adc hr 31/31, adc vlp (2,000 MHz) 30/30, ads_ll 7/7 |
| AP2 `acq` Stufe A, `pwr`-Gerüst (ANALOG_AUS), Labor-Shell `cap`/`adc`/`acq` | 🔶 | 20.12. | Commit `bd9967f`; Feld-Build 77 160 B FLASH / 21 400 B RAM, Labor-Build 132 684 B / 428 920 B (82 %); Hardwaretest T-ADC-1 steht aus |
| AP4 Minimalprogramm T-ACQ-0 `firmware/acqtest/` | 🔶 | 20.12. | Commit `efd3d47`; 105 984 B / 441 968 B; ztest anchor_stats 7/7; Prüfablauf in `firmware/acqtest/README.md` |
| Übernahme aus `gemini/sensor-m1-m2-adc-acq`: `acq_time` (Abtastzeit aus Ankern, Plan 4.4), `adc_standby`/`adc_wakeup` | 🔶 | 20.12. | Commit `0440779`; ztest native_sim/native/64: adc hr 39/39, vlp 37/37 (+1 übersprungen); Board-Build lokal ohne Fehler (Noah, 20.12., NCS v3.4.2, Stand `251ec9c`: sensor Feld + Labor, acqtest, bringup); Hardwaretest steht aus |
| AP5 Protokoll v1 `proto/FORMAT.md`, 48 Testvektoren, C- und Python-Codec | ✅ | 20.12. | Commit `64b6852`; ztest proto 2/2, Host-Test 48/48 (ASan/UBSan), pytest |
| AP6 Pi-Paket `nilm` (Schema, ingest, timed, Uhrmodell, CLI, systemd), `tools/unit_sim.py` | 🔶 | 20.12. | Commit `64b6852`; `cd pi && pytest` 82 passed (inkl. Ende-zu-Ende mit Simulator); auf dem Pi nicht installiert, `nilm-proc` 6.5 und Export offen |
| `capture.py --prefix bu cap\|cap\|acq` | ✅ | 20.12. | Commit `4ee003b`; pytest tools/capture/tests 11/11 |

## M3/M4/M5: übrige Module (Stand 22.12.2026, Zweig `claude/project-thread-326nf7`)

In der Cloud gebaut und getestet, **nichts davon lief bisher auf der Hardware oder auf dem Pi**. Prüfstand: Firmware 133 Testfälle auf native_sim/native/64, `pi` 106 Tests, `tools` 59 Tests, alle grün. Feld-Build 298 784 B FLASH / 165 120 B RAM, Labor-Build 403 740 B / 489 560 B (93,6 % RAM).

| Schritt | Status | Beleg / Notiz |
|---|---|---|
| AP7 Referenzdetektor `tools/detector/` mit künstlichen Lasten | ✅ | `tools/detector/tests/`; mit echten Mitschnitten noch nicht geprüft |
| `det` in C | 🔶 | `test_c_vs_ref.py`: gleiche Events wie die Referenz bei 4000 und 3906,25 SPS |
| `store` Flash-Ringe, `cfg` Konfiguration | 🔶 | ztest `store` (auch Stromausfall beim Schreiben), `cfg` |
| `net`, `tsync` (Thread-SED, CoAP, Zeitabgleich) | 🔶 | Paketbildung und Sendeplanung in ztest `logic`, Ablauf in `net.c` gegen nachgebildetes OpenThread in ztest `net` (24.12.2026, 17 Tests); Funkbetrieb nicht erprobt |
| `pwr`, `diag`, `ui` | 🔶 | ztest `logic`; Akkuschwellen und Ladezustand sind Schätzwerte |
| Festlegungen aus `proto/FORMAT.md` vollständig umgesetzt, Fehler aus dem Abgleich behoben, Kommentare im ganzen Repo | 🔶 | 24.12.: Zweig `claude/project-thread-xw9zc1`, Zuordnung zu Code und Tests in `proto/FORMAT.md` 10; ztest 158/158, `pi` 186, `tools` 69 Tests grün; `sensor` (Feld 300 476 B FLASH / 165 960 B RAM, Labor 406 216 B / 490 408 B = 93,7 %), `bringup` (8,192 und 4,096 MHz), `acqtest`, `meshtest` mit NCS v3.4.2 gebaut; nicht auf Hardware oder Pi gelaufen |
| `nilm-proc` 6.5, Export, Überwachung, Sicherung | 🔶 | `pi/tests/test_prep.py` |
| `nilm-chan`, nur messend | 🔶 | `pi/tests/test_chan.py` gegen nachgebildetes `ot-ctl` |
| Funktionsköpfe (Doxygen) in `sensor/` und `lib/`, Code vereinfacht | 🔶 | 22.12.: PR #13; ztest 133/133, `pytest tools` 59, Feld-Build 298 704 B FLASH / 165 128 B RAM, Labor-Build 403 644 B / 489 568 B; nicht auf Hardware gelaufen |
| Board-Definition: LFXO 13 pF, RGB-LED aktiv low, LDO1 aus | 🔶 | 23.12., Freigabe Noah, Commit `1901210`; `sensor` (Feld, Labor), `acqtest`, `bringup`, `meshtest` mit NCS v3.4.2 gebaut. Drift an Einheit 01 am 23.12.: +37,9 ppm mit 17 pF, −33,9 ppm mit 13 pF, Ziel < 10 ppm verfehlt (`docs/bringup/einheit-01-drift-2026-12-23.md`); 14,5 und 15 pF messen, LED am Board offen |
| Vorführ-Firmware `firmware/showcase/` (Messzange) mit Simulator im Browser | 🔶 | 24.12.: Zweig `claude/project-thread-vswa41`; ztest 12/12 mit nachgebildeten Lasten, mit NCS v3.4.2 gebaut (130 076 B FLASH / 148 296 B RAM); Einheit 01 am 24.12.: Messkette ohne Last läuft (2501 Blöcke, 0 verpasst, 0 CRC-Fehler, Rechenzeit max. 2,5 von 20 ms, 372 µA eff. an CH1), OLED antwortet, seit die Firmware 100 ms nach dem Einschalten wartet; Bild, Tasten und Messung mit Last noch nicht geprüft |
| `acq` Stufe B | ⬜ | wartet auf T-ACQ-0 auf der Hardware |

## Erkenntnisse und Abweichungen vom Plan

- **E9 umgesetzt, aber ein Workspace statt zwei:** NCS v3.4.2 listet den nRF52840-Dongle im Coprocessor-Sample noch, daher baut der RCP im selben Workspace (eigener Build-Ordner). Zweiter Workspace erst bei NCS ≥ v3.5.
- **Seeed-Board-Definition (sdk-zephyr main) hat Fehler**, am Modul nachgewiesen:
  - nPM1300-I²C liegt auf **SDA P1.18 / SCL P1.17**, nicht P1.15/P1.16 (sonst meldet der Treiber den PMIC als nicht bereit).
  - LED: **P1.22 rot, P1.23 blau**, P1.24 grün (Seeed vertauscht rot/blau).
  - UART21 der Seeed-Datei liegt auf P1.08/P1.09 = Taster der Platine → weggelassen.
- **Sysbuild** findet Boards im Anwendungsordner nicht → `zephyr/module.yml` mit `board_root` im Repo.
- In v3.4.2 braucht der USBHS-Wrapper `&vregusb` (sonst Build-Fehler).
- **CLI-Sample** braucht auf diesem Board größere Stacks (sonst Stack Overflow beim Start), wie die DK-Datei des Samples:
  `-- -DCONFIG_MAIN_STACK_SIZE=6144 -DCONFIG_SHELL_STACK_SIZE=5120`
- **Flashen:** Toolchain v3.4.2 hat kein OpenOCD. xPack OpenOCD 0.12.0-7 (`C:\nordic\openocd`) funktioniert über den CMSIS-DAP des XIAO. Der Chip war ab Werk gesperrt und wurde beim ersten Flashen gelöscht.

- **Thread startet mit aktiver OpenThread-Shell nicht von selbst** (`CONFIG_OPENTHREAD_MANUAL_START=y`): nach einem Neustart bleibt die Einheit ohne Netz, wenn die Anwendung nicht selbst `otIp6SetEnabled` und `otThreadSetEnabled` aufruft (16.11. gemessen und in `firmware/meshtest` behoben).
- **Umschalten zwischen Dauerempfang und SED kostet 3–4 s Abriss**, die Poll-Periode lässt sich dagegen ohne Abriss ändern.

## Nützliche Befehle

```
# Toolchain-Shell
nrfutil sdk-manager toolchain launch --ncs-version v3.4.2 --terminal

# Sensoreinheit (Labor-Build)
west build -b sensoreinheit_rev15/nrf54lm20a/cpuapp distributed-nilm-sensor/firmware/sensor -d build/sensor_lab -- -DFILE_SUFFIX=lab
west flash -d build/sensor_lab --openocd C:/nordic/openocd/xpack-openocd-0.12.0-7/bin/openocd.exe

# OpenThread-CLI-Test
west build -b sensoreinheit_rev15/nrf54lm20a/cpuapp nrf/samples/openthread/cli -d build/ot_cli -- -DCONFIG_MAIN_STACK_SIZE=6144 -DCONFIG_SHELL_STACK_SIZE=5120

# RCP Dongle
west build -b nrf52840dongle/nrf52840 nrf/samples/openthread/coprocessor -d build/rcp
```
