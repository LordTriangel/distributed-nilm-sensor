# Umsetzungsstand Software

Fortschritt gegenüber `software/SOFTWARE-UMSETZUNGSPLAN.md` (Arbeitsordner). Bei jedem erledigten Schritt hier abhaken, mit Datum und Beleg (Commit, Messung, Log).

Legende: ✅ erledigt · 🔶 begonnen / teilweise · ⬜ offen

## Überblick Meilensteine

| MS | Ziel | Status |
|---|---|---|
| **M0 Grundgerüst** | 22.11.2026 | 🔶 Firmware-Seite fertig, Pi/OTBR offen |
| M1 ADC am Steckbrett | 06.12.2026 | ⬜ |
| M2 Hardware-Kette und Zeit | 20.12.2026 | ⬜ |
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
| RCP auf den Dongle flashen | ⬜ | | braucht `nrfutil install nrf5sdk-tools` und den Dongle |
| Pi 5: OTBR (`ot-br-posix`) mit Dongle | ⬜ | | Pi 5 4 GB mit RPi OS und Tailscale ist in Betrieb |
| Pi: chrony | ⬜ | | |
| Einheit tritt dem Netz des Pi bei (Datensatz, E14) | ⬜ | | `secrets.conf.example` vorhanden |
| Ping und CoAP-Echo, 1 h ohne Abriss | ⬜ | | |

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
