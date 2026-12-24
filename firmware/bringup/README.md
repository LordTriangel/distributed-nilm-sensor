# Bring-Up-Firmware

Prüft eine frisch bestückte Sensoreinheit (PCB Rev. 1.5) über eine Shell. Der wichtigste Befehl ist `bu all`: Er führt alle automatischen Prüfungen aus und meldet PASS, FAIL oder SKIP. Ablauf der Inbetriebnahme und Begründungen: [BRINGUP-FIRMWARE-PLAN.md](../../docs/bringup/BRINGUP-FIRMWARE-PLAN.md).

## Bauen und Flashen

Aus `C:\nilm` in der Toolchain-Shell ([Einrichtung](../README.md#einmalige-einrichtung-windows)):

```
west build -b sensoreinheit_rev15/nrf54lm20a/cpuapp distributed-nilm-sensor/firmware/bringup -d build/bringup
west flash -d build/bringup --openocd C:/nordic/openocd/xpack-openocd-0.12.0-7/bin/openocd.exe
```

Konsole: COM-Port des XIAO, 115200 Baud.

**Einheit mit 4,096-MHz-Oszillator:** beim Bauen `-- -DEXTRA_CONF_FILE=lp4096.conf` anhängen (LP-Modus, OSR 512, ebenfalls 4 kSPS). Kontrolle: `bu info` zeigt `X1 Soll 4096000 Hz` und `DRDY Soll 250000 ns`, `bu ads init` meldet `CLOCK=0xff89`.

**Einheit ohne Oszillator X1:** Draht von TP20 (A0) an TP15 (CLKIN), dann `bu clkout on` und `bu all`.

## Befehle

| Befehl | Zweck |
|---|---|
| `bu all [i]` | alle automatischen Prüfungen A1–A12, mit `i` auch die Taster |
| `bu info` | Board, Build, Reset-Grund, Soll-Takt |
| **Signale** | |
| `bu pins` | alle Signale mit Pegel, XIAO-Pad und Netz |
| `bu get <signal>` / `bu set <signal> <0\|1\|z>` | Pegel lesen und setzen (physikalisch); `set` beendet das Takten dieses Signals |
| `bu blink <signal> [Hz]` / `bu blink off` | Ausgang dauerhaft takten, zum Messen am Testpunkt; danach gilt wieder der alte Pegel |
| **Takt und ADC** | |
| `bu drdy [ms]` | DRDY-Flanken zählen, Periode messen |
| `bu clkout on\|off` | Ersatztakt 4 MHz an P1.00 (A0/TP20), solange X1 fehlt |
| `bu ads id\|rreg\|wreg\|reset [cmd]\|init\|stats [ms]\|dump [n]\|burst [ms]` | ADS131M08 |
| **Strom messen** | |
| `bu cap rms [ms]` | je Kanal AC-Effektivwert in µV und A primär (unkalibriert), Spitze, Scheitelfaktor |
| `bu cap run <ms> [maske] [mA] [vor_ms] [timeout_s]` | Mitschnitt in den RAM. Mit `mA` > 0 wartet er auf das Einschalten; die Last muss beim Start aus sein (Grundlinie 100 ms) |
| `bu cap out` / `bu cap info` | Mitschnitt als Hex-Zeilen für [`capture.py`](../../tools/capture/README.md) / nur die Kopfzeile |
| **Sonstiges** | |
| `bu power` | Akkuspannung und Ladestatus vom nPM1300 |
| `bu oled` | OLED versorgen und an 0x3C abfragen |

## Kriterien von `bu all`, die vom Takt abhängen

| Prüfung | PASS, wenn |
|---|---|
| A3 | DRDY-Periode ±1 % um 2 × 1024 / f_CLKIN: 250 µs (8,192 MHz), 500 µs (4,096 MHz), 512 µs (Ersatztakt) |
| A4 | `clk_en` aus: keine Flanke; an: mehr als die Hälfte der erwarteten Flanken in 10 ms (40 bzw. 20) |
| A8 | in 500 ms mindestens 99 % der erwarteten Rahmen (2000 bei 4 kSPS), kein CRC-Fehler, höchstens 1 verpasst; scheitert `bu ads init`, ist das FAIL |
| A9 | nur bewertet, wenn mindestens die Hälfte der Rahmen gültig ist, sonst SKIP |

`bu all` setzt den ADC zuerst zurück. Danach gilt bis `bu ads init` immer OSR 1024, deshalb erwarten A3 und A4 bei 4,096 MHz 500 µs statt 250 µs. Am Ende bleibt der ADC konfiguriert.

## Tests ohne Hardware

```
west twister -T distributed-nilm-sensor/firmware/bringup/tests -p native_sim
# Linux ohne 32-bit-Bibliotheken: -p native_sim/native/64
```

Die Anwendung nutzt die Board-Definition aus `../sensor/boards/` unverändert. Das eigene Overlay ergänzt nur den Ersatztakt (PWM20 auf P1.00), der ADC-Code kommt aus `../lib/ads131m08/`.
