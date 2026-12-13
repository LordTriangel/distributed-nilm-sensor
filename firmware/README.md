# Firmware

| Ordner | Inhalt | Zielhardware | NCS |
|---|---|---|---|
| `sensor/` | Zephyr-Anwendung der Sensoreinheit, eigene Board-Definition `sensoreinheit_rev15` | XIAO nRF54LM20A auf PCB Rev. 1.5 | v3.4.2 (gepinnt in `west.yml`) |
| `bringup/` | Bring-Up-Firmware für frisch bestückte Platinen (Shell `bu …`), nutzt das Board aus `sensor/` | XIAO nRF54LM20A auf PCB Rev. 1.5 | v3.4.2 |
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

# Flashen über den Onboard-Debugger des XIAO (USB-C, CMSIS-DAP, OpenOCD)
west flash -d build/sensor --openocd C:/nordic/openocd/xpack-openocd-0.12.0-7/bin/openocd.exe

# Flashen über externen J-Link (z. B. nRF54L15-DK an den SWD-Pads)
west flash -d build/sensor -r nrfutil
```

Konsole: serielles Terminal am COM-Port des XIAO-Debuggers, 115200 Baud.

Die Toolchain v3.4.2 bringt kein OpenOCD mit. Getestet am 13.11.2026: xPack OpenOCD 0.12.0-7 (github.com/xpack-dev-tools/openocd-xpack, entpackt nach `C:\nordic\openocd`) flasht das XIAO über CMSIS-DAP. Beim ersten Mal war der Chip gesperrt (AP lock); OpenOCD hat ihn automatisch gelöscht und entsperrt, die Seeed-Demo ist damit weg.

## Board-Definition anpassen

Alle Pins der Platine stehen in `sensor/boards/hm/sensoreinheit_rev15/`:

- `sensoreinheit_rev15_nrf54lm20a_cpuapp.dts`: Trägerplatine (ADS131M08, Taster, OLED, OLED_EN, EH_ON)
- `xiao_nrf54lm20a_modul.dtsi`: was auf dem XIAO sitzt (nPM1300, Flash-Partitionen, Takte, LEDs, Konsole)
- `sensoreinheit_rev15-pinctrl.dtsi`: Pin-Multiplexing von UART20, SPIM23, TWIM22, SPIM00

Bei einer neuen Platinenrevision den Ordner kopieren (`sensoreinheit_rev16`) statt den alten zu ändern.
