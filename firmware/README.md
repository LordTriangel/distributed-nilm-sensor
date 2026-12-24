# Firmware

| Ordner | Inhalt | Zielhardware | NCS |
|---|---|---|---|
| `sensor/` | Zephyr-Anwendung der Sensoreinheit, eigene Board-Definition `sensoreinheit_rev15` | XIAO nRF54LM20A auf PCB Rev. 1.5 | v3.4.2 (gepinnt in `west.yml`) |
| `bringup/` | Bring-Up-Firmware für frisch bestückte Platinen (Shell `bu …`), nutzt das Board aus `sensor/` | XIAO nRF54LM20A auf PCB Rev. 1.5 | v3.4.2 |
| `acqtest/` | T-ACQ-0: Minimalprogramm der Erfassungskette Stufe B (DPPI, SPIM23-Listenmodus, GRTC-Anker), Shell `acq …`, Ablauf in `acqtest/README.md` | XIAO nRF54LM20A auf PCB Rev. 1.5 | v3.4.2 |
| `lib/` | Gemeinsamer Code ohne Zephyr-Abhängigkeit: `ads131m08/` (Rahmen, Befehle, CRC, Registerfelder), `capout/` (Mitschnittformat von `bu cap out`); eingebunden von `sensor/`, `bringup/`, `acqtest/` | – | – |
| `rcp/` | Bauanleitung und fertige Datei für den Thread-Funkkoprozessor (RCP) am Pi | nRF52840-Dongle | v3.4.2 |

## SDK-Strategie (E9)

- Die NCS-Version steht an genau einer Stelle: `firmware/west.yml`, `revision: v3.4.2`.
- Das Board `xiao_nrf54lm20a` gibt es in NCS v3.4.2 nicht (erst in `sdk-zephyr` main). Die Sensoreinheit hat deshalb ihre **eigene Board-Definition** in `sensor/boards/hm/sensoreinheit_rev15/`, abgeleitet von den Seeed-Dateien. Damit ist sie von der NCS-Version unabhängig, und die Pinbelegung der Platine steht an einer Stelle.
- Der nRF52840-Dongle ist im Sample `samples/openthread/coprocessor` bis v3.4.x gelistet, ab dem Entwicklungszweig nicht mehr. Solange die Einheit auf v3.4.2 bleibt, wird der RCP **im selben Workspace, aber in einem getrennten Build-Ordner** gebaut. Wechselt die Einheit später auf v3.5 oder neuer, bekommt der RCP einen eigenen Workspace auf v3.4.2 (siehe `rcp/README.md`).

## Einmalige Einrichtung (Windows)

Workspace-Ordner: `C:\nilm` (nicht in OneDrive: west legt Tausende Dateien an, OneDrive-Sync und lange Pfade stören den Build). Dieses Repository liegt darin als `C:\nilm\distributed-nilm-sensor`.

1. **Lange Pfade für Git** (einmalig):
   ```
   git config --global core.longpaths true
   ```
2. **nRF Util** herunterladen (nordicsemi.com → Products → Development tools → nRF Util), `nrfutil.exe` z. B. nach `C:\nordic\bin` legen und diesen Ordner in den PATH aufnehmen.
3. **SDK-Manager und Toolchain** (bringt west, CMake, Ninja, Python, Zephyr-SDK/GCC, dtc mit):
   ```
   nrfutil install sdk-manager
   nrfutil sdk-manager toolchain install --ncs-version v3.4.2
   ```
4. **Shell mit Toolchain öffnen** (alle west-Befehle darin ausführen):
   ```
   nrfutil sdk-manager toolchain launch --ncs-version v3.4.2 --terminal
   ```
5. **Workspace anlegen und NCS laden** (mehrere GB, dauert):
   ```
   cd C:\nilm
   west init -l --mf firmware/west.yml distributed-nilm-sensor
   west update
   west zephyr-export
   ```
6. **VS Code** mit dem Erweiterungspaket „nRF Connect for VS Code“. Unter „Manage SDKs“ bzw. beim Öffnen der Anwendung den Workspace `C:\nilm` und die Toolchain v3.4.2 wählen, dann „Open an existing application“ → `C:\nilm\distributed-nilm-sensor\firmware\sensor`.
7. **OpenOCD** (für `west flash` über USB-C): xPack OpenOCD 0.12.0-7 für win32-x64 nach `C:\nordic\openocd` entpacken.
8. Optional: **SEGGER J-Link Software** (nur nötig, wenn über ein nRF54L15-DK als J-Link geflasht wird).

## Bauen und Flashen

Aus `C:\nilm` in der Toolchain-Shell:

```
# Feld-Build
west build -b sensoreinheit_rev15/nrf54lm20a/cpuapp distributed-nilm-sensor/firmware/sensor -d build/sensor

# Labor-Build (Shell, mehr Logging) statt prj.conf mit prj_lab.conf
west build -b sensoreinheit_rev15/nrf54lm20a/cpuapp distributed-nilm-sensor/firmware/sensor -d build/sensor_lab -- -DFILE_SUFFIX=lab

# T-ACQ-0 (Erfassungskette Stufe B)
west build -b sensoreinheit_rev15/nrf54lm20a/cpuapp distributed-nilm-sensor/firmware/acqtest -d build/acqtest

# Flashen über den Onboard-Debugger des XIAO (USB-C, CMSIS-DAP, OpenOCD)
west flash -d build/sensor --openocd C:/nordic/openocd/xpack-openocd-0.12.0-7/bin/openocd.exe

# Flashen über externen J-Link (z. B. nRF54L15-DK an den SWD-Pads)
west flash -d build/sensor -r nrfutil
```

Konsole: serielles Terminal am COM-Port des XIAO-Debuggers, 115200 Baud.

ADC-Takt: `CONFIG_NILM_ADC_CLK_HZ` übernimmt `clock-frequency` des Knotens `ads131m08` aus der Board-Definition (8,192 MHz, X1 auf Einheit 01). Leistungsmodus und OSR folgen daraus (HR/1024, LP/512, VLP/256), ebenso alle Raster (`sensor/src/adc/adc_raster.h`). Für einen anderen Oszillator ein Overlay mit `clock-frequency` anlegen; ein abweichender Wert nur in `prj.conf` bricht den Build ab (BUILD_ASSERT). Beim Start misst die Firmware die DRDY-Periode und verweigert den Messbetrieb bei mehr als 1 % Abweichung.

Labor-Build, wichtigste Kommandos:

| Kommando | Zweck |
|---|---|
| `adc info\|probe\|reg\|wreg\|gc\|sclk\|offset`, `acq stats\|start\|stop` | ADC und Erfassung |
| `cap run\|out\|info\|rms` | Mitschnitt, Format wie `bu cap`, `tools/capture/capture.py run --prefix cap` |
| `cfg show\|unit\|server\|ch` | Konfiguration, wird im Flash gespeichert |
| `cal ch <k> <mA>`, `cal gain`, `cal offset` | Kalibrierung gegen ein Referenzgerät |
| `det`, `store`, `net [send]`, `pwr [lager]`, `reboot` | Zähler der Erkennung, Flash-Ringe, Funk, Betriebszustand |

## Module der Sensoreinheit (`sensor/src/`)

| Ordner | Aufgabe |
|---|---|
| `adc/`, `acq/` | ADS131M08, Erfassung Stufe A (CPU liest je DRDY), Abtastzeit |
| `det/` | Schaltereignisse und 1-s-Effektivwerte. `det_core.c` ist reines C und liefert dieselben Events wie die Referenz `tools/detector/` |
| `store/` | drei Ringe im externen Flash (Events, RMS, Rohdaten); gelöscht wird erst nach Quittung oder bei vollem Ring |
| `net/`, `tsync/` | Thread als schlafendes Endgerät, CoAP zum Pi, Zeitabgleich |
| `cfg/` | Konfiguration im Flash, Übernahme vom Pi |
| `pwr/` | Zustände MESSEN, ANALOG_AUS, AKKU_LEER, LAGER |
| `ui/`, `diag/` | OLED und Taster, Watchdog, Prüfeingang, Shell |

Zum Funknetz gehören Netzwerkschlüssel, Kennung und Adresse des Pi: `sensor/secrets.conf.example`. Ohne sie misst und speichert die Einheit, der Funk bleibt aus.

Bewusste Festlegungen, die sich am Gerät noch bewähren müssen [prüfen]:

- Neben dem Vergleich der letzten Halbwellen gibt es einen langsamen Vergleich über 1 s. Er erkennt sanft anlaufende Verbraucher; solche Events tragen das Flag „Zeit grob“.
- Ladezustand aus einer geschätzten Spannungstabelle, Schwellen 3,05 V (abschalten) und 3,30 V (wieder an) [Schätzung].
- Prüfeingang P1.00 nur im Labor-Build; er erzeugt ein Pseudo-Event mit `det` = 255, das der Pi nicht auswertet.
- Erfassung Stufe B (DMA-Kette ohne CPU) fehlt, bis `acqtest/` auf der Hardware gelaufen ist. Bis dahin wacht die CPU bei jeder Abtastung auf, der Energiebedarf ist entsprechend höher.

## Funktionsköpfe

Jede Funktion hat einen Kopf im Doxygen-Format. VS Code, Antigravity und CLion zeigen ihn an, wenn der Mauszeiger auf dem Aufruf steht.

```c
/**
 * @brief Was die Funktion tut, in einem Satz.
 *
 * Bei Bedarf: Voraussetzungen, Thread oder Interrupt, Nebenwirkungen.
 *
 * @param[in] ms Eingang, mit Einheit
 * @param[out] info Ausgang, wird beschrieben
 * @return 0 oder negativer Fehlercode
 */
```

- Öffentliche Funktionen: Kopf an der Deklaration in der `.h`, nicht noch einmal in der `.c`.
- `static`-Funktionen: Kopf direkt über der Definition in der `.c`.
- `@param[in,out]` für Zeiger, die gelesen und geändert werden.

## Modultests (ohne Hardware)

```
west twister -p native_sim -T distributed-nilm-sensor/firmware
```

Im Linux-Container ohne 32-bit-Multilib `-p native_sim/native/64`. Enthalten: `sensor/tests/adc` (ads131m08-Bibliothek, Modul `adc` gegen einen simulierten ADS131M08, Raster für 8,192 MHz und 2,000 MHz, Mitschnittformat), `sensor/tests/proto`, `sensor/tests/{cfg,store,logic,det}`, `sensor/tests/net` (Ablauf in `net.c` mit nachgebildetem OpenThread und Pi; braucht die OpenThread-Header aus dem NCS), `bringup/tests/ads_ll`, `acqtest/tests/anchor_stats`.

Die Toolchain v3.4.2 bringt kein OpenOCD mit. Getestet am 13.11.2026: xPack OpenOCD 0.12.0-7 (github.com/xpack-dev-tools/openocd-xpack, entpackt nach `C:\nordic\openocd`) flasht das XIAO über CMSIS-DAP. Beim ersten Mal war der Chip gesperrt (AP lock); OpenOCD hat ihn automatisch gelöscht und entsperrt, die Seeed-Demo ist damit weg.

## Board-Definition anpassen

Alle Pins der Platine stehen in `sensor/boards/hm/sensoreinheit_rev15/`:

- `sensoreinheit_rev15_nrf54lm20a_cpuapp.dts`: Trägerplatine (ADS131M08, Taster, OLED, OLED_EN, EH_ON)
- `xiao_nrf54lm20a_modul.dtsi`: was auf dem XIAO sitzt (nPM1300, Flash-Partitionen, Takte, LEDs, Konsole)
- `sensoreinheit_rev15-pinctrl.dtsi`: Pin-Multiplexing von UART20, SPIM23, TWIM22, SPIM00

Bei einer neuen Platinenrevision den Ordner kopieren (`sensoreinheit_rev16`) statt den alten zu ändern.
