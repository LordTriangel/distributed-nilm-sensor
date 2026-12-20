# Umsetzungsstand Software

Fortschritt gegenüber `software/SOFTWARE-UMSETZUNGSPLAN.md` (Arbeitsordner). Bei jedem erledigten Schritt hier abhaken, mit Datum und Beleg (Commit, Messung, Log).

Legende: ✅ erledigt · 🔶 begonnen / teilweise · ⬜ offen

## Überblick Meilensteine

| MS | Ziel | Status |
|---|---|---|
| **M0 Grundgerüst** | 22.11.2026 | 🔶 Firmware-Seite fertig, Pi/OTBR offen |
| M1 ADC am Steckbrett | 06.12.2026 | 🔶 `src/adc/` gebaut & 7/7 Host-Tests grün; SCT-Referenzmessung offen |
| M2 Hardware-Kette und Zeit | 20.12.2026 | 🔶 `src/acq/` Stufe A/B gebaut & 2/2 Host-Tests grün; T-ACQ-0 / Hardwaretest offen |
| M3 Erkennung und Speicher | 10.01.2027 | ⬜ |
| M4 Gesamtkette | 24.01.2027 | ⬜ |
| M5 Betrieb und Energie | 07.02.2027 | ⬜ |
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

## M1/M2: Sensoreinheit (`firmware/sensor/src/adc/`, `src/acq/`)

| Schritt | Status | Datum | Beleg / Notiz |
|---|---|---|---|
| Produktiver ADS131M08-Treiber (`src/adc/`) inkl. Unit-Tests (`tests/adc_ll/`) | 🔶 | 20.12. | Commit `7d83700`: `ads131m08_ll.c/.h` (Rahmen, Befehle, `RX_CRC_EN`, `CLOCK` für 8,192/4,096/2,048 MHz mit `XTAL_DIS`, `DRDY`-Periodenprüfung, Gain/OCAL/GCAL, optional Global-Chop) + `ads131m08.c/.h` (transportunabhängig über `bus_ops`, `t_REGACQ`, Register-Verify, `STANDBY`/`WAKEUP`). Host-Tests mit `gcc -Wall -Wextra -Werror` (Minimal-`ztest`-Shim, da `native_sim` unter Windows nicht lokal lief): **7/7 grün**; auf Hardware noch nicht gelaufen. |
| Erfassungskette Stufe A & B (`src/acq/`) inkl. Zeit-Unit-Tests (`tests/acq_time/`) | 🔶 | 20.12. | Commit `e84278a`: `acq_stage_a.c` (Zephyr `spi23` + DRDY-IRQ) und `acq_stage_b.c` (nrfx 4.1: geteiltes `gpiote20`, `DPPIC20`, `SPIM23` RX-ArrayList mit `PRESCALER`, `PSEL.CSN` getrennt, B-CS1/B-CS2 wählbar, Errata `0xC80` umschaltbar, `TIMER21`/`TIMER22` statt MPSL-`TIMER20`, GRTC-Capture A1/A2). Feld-Build `build/sensor` (NCS v3.4.2): **0 Fehler**, FLASH 61 640 B (2,96 %), RAM 9 984 B (1,91 %). Labor-Build `build/sensor_lab` (`-DFILE_SUFFIX=lab`): **0 Fehler**, FLASH 118 704 B (5,69 %), RAM 28 560 B (5,46 %). `tests/acq_time` Host-Tests: **2/2 grün**. Hardwaretest (`T-ACQ-0`, Logikanalysator) und `west twister` auf `native_sim` stehen noch aus. |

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
