# Firmware

| Ordner | Was es ist | Wann man es braucht |
|---|---|---|
| `sensor/` | Hauptprogramm der Sensoreinheit, enthält auch die Board-Definition `sensoreinheit_rev15` | normaler Betrieb (Feld-Build) und Labor (mit Shell) |
| [`bringup/`](bringup/README.md) | Prüfprogramm mit Shell `bu …` | frisch bestückte Platine in Betrieb nehmen |
| [`acqtest/`](acqtest/README.md) | Test der stromsparenden Erfassung per Hardware-Kette (T-ACQ-0) | einmalig, bevor diese Kette ins Hauptprogramm kommt |
| [`meshtest/`](meshtest/README.md) | Testknoten für Funk und Zeitabgleich, Gegenstelle in [`tools/meshtest/`](../tools/README.md#mesh-test) | Funkmessungen |
| [`showcase/`](showcase/README.md) | Sensoreinheit als Messzange mit OLED und Tasten, ohne Funk | Vorführung, schnelles Nachsehen; [im Browser](showcase/README.md#ohne-display-und-ohne-einheit) ohne Hardware |
| [`rcp/`](rcp/README.md) | Firmware für das Funkmodul am Pi | Pi einrichten |
| `lib/` | gemeinsamer Code ohne Zephyr-Abhängigkeit: `ads131m08/` (ADC-Rahmen, Befehle, CRC, Registerfelder), `capout/` (Mitschnittformat) | eingebunden von `sensor/`, `bringup/`, `acqtest/`, `showcase/` |

Alles baut mit nRF Connect SDK (NCS) **v3.4.2**. Die Version steht nur in `west.yml`.

| Zielhardware | Ordner |
|---|---|
| XIAO nRF54LM20A auf PCB Rev. 1.5 | `sensor/`, `bringup/`, `acqtest/`, `meshtest/`, `showcase/` |
| nRF52840 (Dongle oder nice!nano) | `rcp/`, nice!nano auch `meshtest/` |

## Bauen und Flashen

Aus `C:\nilm` in der Toolchain-Shell (Schritt 4 der [Einrichtung](#einmalige-einrichtung-windows)):

```
# Feld-Build
west build -b sensoreinheit_rev15/nrf54lm20a/cpuapp distributed-nilm-sensor/firmware/sensor -d build/sensor

# Labor-Build: Shell und mehr Logging (prj_lab.conf statt prj.conf)
west build -b sensoreinheit_rev15/nrf54lm20a/cpuapp distributed-nilm-sensor/firmware/sensor -d build/sensor_lab -- -DFILE_SUFFIX=lab

# Flashen über USB-C (eingebauter Debugger des XIAO)
west flash -d build/sensor --openocd C:/nordic/openocd/xpack-openocd-0.12.0-7/bin/openocd.exe

# Flashen über einen externen J-Link an den SWD-Pads
west flash -d build/sensor -r nrfutil
```

`bringup/` und `acqtest/` bauen genauso, die Befehle stehen in ihren READMEs. Konsole: COM-Port des XIAO, 115200 Baud.

**Mit Funk:** `sensor/secrets.conf.example` nach `sensor/secrets.conf` kopieren, Netzwerkschlüssel, Kennung der Einheit und Adresse des Pi eintragen und beim Bauen `-DEXTRA_CONF_FILE=secrets.conf` anhängen (hinter `--`). Ohne diese Angaben misst und speichert die Einheit, der Funk bleibt aus. `secrets.conf` nie committen.

**Anderer ADC-Takt:** Vorgabe ist 8,192 MHz (Einheit 01). Für einen anderen Oszillator ein Overlay mit `clock-frequency` am Knoten `ads131m08` anlegen; `CONFIG_NILM_ADC_CLK_HZ` übernimmt den Wert von dort. Leistungsmodus, OSR und alle Zeitraster folgen daraus (HR/1024, LP/512 oder VLP/256, `sensor/src/adc/adc_raster.h`). Ein abweichendes `CONFIG_NILM_ADC_CLK_HZ` nur in `prj.conf` bricht den Build ab (BUILD_ASSERT). Beim Start misst die Firmware den Takt nach und verweigert den Messbetrieb bei mehr als 1 % Abweichung.

## Einmalige Einrichtung (Windows)

Der Workspace liegt in `C:\nilm`, dieses Repository darin als `C:\nilm\distributed-nilm-sensor`. Nicht in OneDrive: west legt Tausende Dateien an, Synchronisierung und lange Pfade stören den Build.

1. **Lange Pfade für Git** erlauben:
   ```
   git config --global core.longpaths true
   ```
2. **nRF Util** herunterladen (nordicsemi.com → Products → Development tools → nRF Util), `nrfutil.exe` z. B. nach `C:\nordic\bin` legen und den Ordner in den PATH aufnehmen.
3. **Toolchain** installieren (enthält west, CMake, Ninja, Python, Compiler, dtc):
   ```
   nrfutil install sdk-manager
   nrfutil sdk-manager toolchain install --ncs-version v3.4.2
   ```
4. **Toolchain-Shell** öffnen, alle `west`-Befehle laufen darin:
   ```
   nrfutil sdk-manager toolchain launch --ncs-version v3.4.2 --terminal
   ```
5. **Workspace** anlegen und NCS laden (mehrere GB):
   ```
   cd C:\nilm
   west init -l --mf firmware/west.yml distributed-nilm-sensor
   west update
   west zephyr-export
   ```
6. **OpenOCD** für das Flashen über USB-C: [xPack OpenOCD](https://github.com/xpack-dev-tools/openocd-xpack) 0.12.0-7 (win32-x64) nach `C:\nordic\openocd` entpacken. Die Toolchain v3.4.2 bringt es nicht mit. Getestet am 13.11.2026 über den CMSIS-DAP-Debugger des XIAO. Ist der Chip beim ersten Mal gesperrt, löscht und entsperrt OpenOCD ihn selbst; die Seeed-Demo ist danach weg.
7. **VS Code** mit dem Erweiterungspaket „nRF Connect for VS Code“: unter „Manage SDKs“ oder beim Öffnen der Anwendung Workspace `C:\nilm` und Toolchain v3.4.2 wählen, dann „Open an existing application“ → `C:\nilm\distributed-nilm-sensor\firmware\sensor`.
8. Optional: **SEGGER J-Link Software**, nur für das Flashen über ein nRF54L15-DK.

## Shell im Labor-Build

| Kommando | Zweck |
|---|---|
| `adc info\|probe\|reg\|wreg\|gc\|sclk\|offset` | ADC prüfen und Register lesen oder schreiben |
| `acq stats\|start\|stop` | Erfassung steuern, Zähler |
| `cap run\|out\|info\|rms` | Mitschnitt, auch über [`capture.py run --prefix cap`](../tools/capture/README.md) |
| `cfg show\|unit\|server\|ch` | Konfiguration, bleibt im Flash gespeichert |
| `cal ch <k> <mA>`, `cal gain`, `cal offset` | Kalibrierung gegen ein Referenzgerät |
| `det`, `store`, `net [send]` | Zähler der Erkennung, Flash-Ringe, Funk |
| `pwr [lager]`, `reboot` | Betriebszustand (`lager` schaltet ab), Neustart |

## Aufbau von `sensor/src/`

| Ordner | Aufgabe |
|---|---|
| `adc/`, `acq/` | ADS131M08 ansteuern, Abtastwerte lesen und mit Zeit versehen |
| `det/` | Schaltereignisse und 1-s-Effektivwerte. `det_core.c` ist reines C und liefert dieselben Events wie die Referenz `tools/detector/` |
| `store/` | drei Ringe im externen Flash (Events, RMS, Rohdaten); gelöscht wird erst nach Quittung oder bei vollem Ring |
| `net/`, `tsync/` | Thread als schlafendes Endgerät, CoAP zum Pi, Zeitabgleich |
| `cfg/` | Konfiguration im Flash, Übernahme vom Pi |
| `pwr/` | Betriebszustände, z. B. MESSEN, ANALOG_AUS, AKKU_LEER, LAGER |
| `ui/`, `diag/` | OLED und Taster; Watchdog, Prüfeingang, Shell |

Noch am Gerät zu bestätigen [prüfen]:

- **Erfassung:** Bisher liest die CPU jede Abtastung selbst (Stufe A) und wacht dafür jedes Mal auf, das kostet Strom. Die Hardware-Kette ohne CPU (Stufe B) folgt, sobald `acqtest/` auf der Platine gelaufen ist.
- **Erkennung:** Neben dem Vergleich der letzten Halbwellen gibt es einen langsamen Vergleich über 1 s für sanft anlaufende Verbraucher. Solche Events tragen das Flag „Zeit grob“.
- **Akku:** Ladezustand aus einer geschätzten Spannungstabelle, abschalten bei 3,05 V, wieder an bei 3,30 V [Schätzung].
- **Prüfeingang P1.00:** nur im Labor-Build. Er erzeugt ein Pseudo-Event mit `det` = 255, das der Pi nicht auswertet.

## Regeln für den Code

**Funktionsköpfe:** Jede Funktion hat einen Doxygen-Kopf, den VS Code, Antigravity und CLion beim Überfahren des Aufrufs anzeigen.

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

**Board-Definition:** Alle Pins stehen in [`sensor/boards/hm/sensoreinheit_rev15/`](sensor/boards/hm/sensoreinheit_rev15/README.md). Für eine neue Platinenrevision den Ordner kopieren (`sensoreinheit_rev16`), nicht den alten ändern.

## Warum eigenes Board und feste SDK-Version

- **Eine Stelle für die Version:** `revision: v3.4.2` in `west.yml`. Ein Wechsel ist diese eine Zeile plus `west update`, als eigener Commit.
- **Eigene Board-Definition:** NCS v3.4.2 kennt `xiao_nrf54lm20a` nicht (erst `sdk-zephyr` main). Die eigene Definition ist von den Seeed-Dateien abgeleitet. Sie macht die Einheit von der NCS-Version unabhängig und hält die Pinbelegung an einer Stelle.
- **RCP im selben Workspace, eigener Build-Ordner:** Das Sample `samples/openthread/coprocessor` listet den nRF52840-Dongle nur bis v3.4.x. Wechselt die Einheit auf v3.5 oder neuer, bekommt der RCP einen eigenen Workspace auf v3.4.2 ([Anleitung](rcp/README.md#bei-problemen)).

## Modultests ohne Hardware

```
west twister -p native_sim -T distributed-nilm-sensor/firmware
```

Unter Linux ohne 32-bit-Bibliotheken `-p native_sim/native/64`.

| Test | Prüft |
|---|---|
| `sensor/tests/adc` | ADC-Bibliothek, Modul `adc` gegen einen simulierten ADS131M08, Zeitraster (8,192 und 2,000 MHz), Mitschnittformat |
| `sensor/tests/proto` | Paketformat gegen die Testvektoren aus `proto/` |
| `sensor/tests/net` | Funkablauf mit nachgebildetem OpenThread und Pi (braucht die OpenThread-Header aus dem NCS) |
| `sensor/tests/cfg`, `store`, `det` | Konfiguration, Flash-Ringe, Erkennung |
| `sensor/tests/logic` | Sendeplanung, Zeitabgleich, Betriebszustände, Neustartgrund, RMS-Pakete, Anzeige |
| `bringup/tests/ads_ll`, `acqtest/tests/anchor_stats` | ADC-Bibliothek, Ankerauswertung |
