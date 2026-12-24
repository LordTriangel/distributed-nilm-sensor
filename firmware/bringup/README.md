# Bring-Up-Firmware

Inbetriebnahme einer frisch bestückten Sensoreinheit (PCB Rev. 1.5). Plan, Prüfungen und Begründungen: `docs/bringup/BRINGUP-FIRMWARE-PLAN.md`.

Die Anwendung nutzt die Board-Definition aus `../sensor/boards/` (über `BOARD_ROOT`) und ändert sie nicht. Zusätzlich gibt es nur ein Overlay für den Ersatztakt (PWM20 auf P1.00). Rahmen, Befehle und CRC des ADS131M08 kommen aus `../lib/ads131m08/` (gemeinsam mit `sensor/` und `acqtest/`).

## Bauen und Flashen

Aus `C:\nilm` in der Toolchain-Shell (NCS v3.4.2):

```
west build -b sensoreinheit_rev15/nrf54lm20a/cpuapp distributed-nilm-sensor/firmware/bringup -d build/bringup
west flash -d build/bringup --openocd C:/nordic/openocd/xpack-openocd-0.12.0-7/bin/openocd.exe
```

Einheit mit 4,096-MHz-Oszillator (LP-Modus, OSR 512, ebenfalls 4 kSPS): beim Bauen `-- -DEXTRA_CONF_FILE=lp4096.conf` anhängen. `bu info` zeigt dann `X1 Soll 4096000 Hz` und `DRDY Soll 250000 ns`, `bu ads init` meldet `CLOCK=0xff89`. Nach einem Reset arbeitet der ADC immer mit OSR 1024, bei 4,096 MHz also mit 500000 ns, bis `bu ads init` läuft. `bu all` rechnet in A3 und A4 mit diesem Reset-Wert.

Konsole wie beim Sensor-Build: COM-Port des XIAO, 115200 Baud.

## Tests (ohne Hardware)

```
west twister -T distributed-nilm-sensor/firmware/bringup/tests -p native_sim
# ohne 32-bit-Multilib (z. B. Linux-Container): -p native_sim/native/64
```

## Befehle

| Befehl | Zweck |
|---|---|
| `bu info` | Board, Build, Reset-Grund, Soll-Takt |
| `bu pins` | alle Signale mit Pegel, XIAO-Pad und Netz |
| `bu set <signal> <0\|1\|z>` / `bu get <signal>` | Pegel setzen und lesen (physikalisch); `set` beendet das Takten dieses Signals |
| `bu blink <signal> [Hz]` / `bu blink off` | Ausgang dauerhaft takten, zum Messen am TP; danach steht wieder der Pegel von vorher |
| `bu drdy [ms]` | DRDY-Flanken zählen, Periode messen |
| `bu clkout on\|off` | Ersatztakt 4 MHz an P1.00 (A0/TP20), solange X1 fehlt |
| `bu ads id\|rreg\|wreg\|reset [cmd]\|init\|stats [ms]\|dump [n]\|burst [ms]` | ADS131M08 |
| `bu power` | VBAT und Ladestatus vom nPM1300 |
| `bu oled` | OLED versorgen und an 0x3C abfragen |
| `bu cap rms [ms]` | AC-Effektivwert je Kanal in µV und A primär (unkalibriert), Spitze, Scheitelfaktor |
| `bu cap run <ms> [maske] [mA] [vor_ms] [timeout_s]` | Mitschnitt in den RAM; mit `mA` > 0 auf Einschaltflanke warten (Grundlinie 100 ms bei ausgeschalteter Last) |
| `bu cap out` / `bu cap info` | Mitschnitt als Hex-Zeilen ausgeben (für `tools/capture/capture.py`) / Kopfzeile |
| `bu all [i]` | alle automatischen Prüfungen A1–A12, `i` = mit Tastern |

Kriterien von `bu all`, die vom Takt abhängen:

| Prüfung | PASS |
|---|---|
| A3 | DRDY-Periode ±1 % um 2 × 1024 / f_CLKIN: 250 µs (8,192 MHz), 500 µs (4,096 MHz), 512 µs (Ersatztakt) |
| A4 | `clk_en` aus: keine Flanke; an: mehr als die Hälfte der erwarteten Flanken in 10 ms (40 bzw. 20) |
| A8 | in 500 ms mindestens 99 % der erwarteten Rahmen (2000 bei 4 kSPS), kein CRC-Fehler, höchstens 1 verpasst; scheitert `bu ads init`, ist das FAIL |
| A9 | nur bewertet, wenn mindestens die Hälfte der Rahmen gültig ist, sonst SKIP |

`bu all` setzt den ADC zu Beginn zurück und lässt ihn konfiguriert zurück (wie nach `bu ads init`).

Ohne X1: Draht von TP20 (A0) an TP15 (CLKIN), dann `bu clkout on` und `bu all`.
