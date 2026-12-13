# Plan: Bring-Up-Firmware für die Sensoreinheit Rev. 1.5

Stand 13.12.2026. Ziel: eine eigene, kleine Zephyr-Anwendung, mit der eine frisch bestückte Platine Stufe für Stufe in Betrieb genommen wird. Am Ende steht ein `PASS/FAIL`-Protokoll über die Konsole. Die Firmware prüft die Pads unter dem XIAO, den Takt, den ADS131M08 über SPI und die Versorgung, soweit die MCU sie sehen kann. Messungen mit dem Multimeter (stromlos, Schienen) bleiben Handarbeit. Die Liste dafür steht in der Bring-Up-Anleitung.

Dieser Plan ist **ungebaut**: Claude hat keine NCS-Toolchain und kein Board. Gebaut und getestet wird lokal (`firmware/README.md`).

## 1. Abgrenzung und Ablage

- Neue Anwendung `firmware/bringup/`, getrennt von `firmware/sensor/`. Grund: Das Aufgabenbrett sieht `firmware/sensor/src/acq/` und den ADC-Treiber für einen anderen Agenten vor. Die Bring-Up-Firmware soll dort nichts belegen.
- Board und Bindings werden aus `firmware/sensor/` mitbenutzt, nicht kopiert. Die Board-Definition bleibt die eine Quelle der Pinbelegung:
  ```cmake
  list(APPEND BOARD_ROOT ${CMAKE_CURRENT_LIST_DIR}/../sensor)
  list(APPEND DTS_ROOT   ${CMAKE_CURRENT_LIST_DIR}/../sensor)
  find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
  ```
- Keine Änderung an `*.dts`/`*.dtsi` der Board-Definition. Was die Bring-Up-Firmware zusätzlich braucht (Takt-Ersatz an P1.00), kommt als `boards/sensoreinheit_rev15_nrf54lm20a_cpuapp.overlay` in `firmware/bringup/`.
- Die ADS131M08-Grundfunktionen (Rahmen, CRC, RREG/WREG, Reset) werden so geschrieben, dass sie später nach `firmware/sensor/src/adc/` übernommen werden können: eigene Datei `ads131m08_ll.c/.h` ohne Shell- und Zephyr-Logging-Abhängigkeit im Kern.

Bauen:

```
west build -b sensoreinheit_rev15/nrf54lm20a/cpuapp distributed-nilm-sensor/firmware/bringup -d build/bringup
west flash -d build/bringup --openocd C:/nordic/openocd/xpack-openocd-0.12.0-7/bin/openocd.exe
```

## 2. Aufbau

```
firmware/bringup/
├── CMakeLists.txt
├── Kconfig                    BRINGUP_ADC_CLK_HZ (8192000), BRINGUP_CLKOUT (n)
├── prj.conf
├── boards/sensoreinheit_rev15_nrf54lm20a_cpuapp.overlay
├── src/
│   ├── main.c                 Start, Versionszeile, Hinweis auf "bu all"
│   ├── bu_pins.c/.h           Tabelle aller Platinensignale (aus dem Devicetree)
│   ├── bu_drdy.c/.h           DRDY-Flanken zählen und Periode gegen den GRTC messen
│   ├── bu_ads.c/.h            Shell-Befehle ADC, Startsequenz, Statistik
│   ├── ads131m08_ll.c/.h      Rahmen bauen/zerlegen, CRC-CCITT, Befehlscodes
│   ├── bu_power.c             nPM1300 (VBAT, Ladezustand) über den Sensor-Treiber
│   ├── bu_clkout.c            Ersatztakt 8 MHz per PWM auf P1.00 (optional)
│   └── bu_selftest.c          "bu all": alle automatischen Prüfungen, PASS/FAIL
└── tests/ads_ll/              ztest auf native_sim für ads131m08_ll (CRC, Rahmen)
```

`prj.conf` (Kern): `CONFIG_GPIO=y`, `CONFIG_SPI=y`, `CONFIG_SHELL=y`, `CONFIG_GPIO_SHELL=y`, `CONFIG_DEVICE_SHELL=y`, `CONFIG_LOG=y`, `CONFIG_SENSOR=y` (nPM1300-Lader, wie in `sensor/prj_lab.conf`), `CONFIG_PWM=y` (nur für den Ersatztakt), `CONFIG_I2C=y` (OLED-Probe), `CONFIG_REBOOT=y`. Kein OpenThread, kein Bluetooth: Die Firmware soll ohne Funk und mit wenig Code laufen.

## 3. Shell-Befehle

Alle unter `bu`:

| Befehl | Funktion |
|---|---|
| `bu info` | Board, Build, Reset-Grund, Laufzeit, `BRINGUP_ADC_CLK_HZ` |
| `bu pins` | alle Platinensignale mit Port/Pin, Richtung und aktuellem Pegel |
| `bu set <signal> <0\|1\|z>` | Ausgang setzen oder hochohmig schalten. Signale: `clk_en`, `oled_en`, `sync`, `cs`, `led_r/g/b` |
| `bu get <signal>` | Eingang lesen: `drdy`, `eh_on`, `btn_next`, `btn_ok` |
| `bu blink <signal> <hz>` | Ausgang dauerhaft takten (für Oszilloskop oder Multimeter an TPs) |
| `bu drdy [ms]` | DRDY-Flanken zählen, Periode messen, Soll 250 µs bei 4 kSPS |
| `bu ads reset` | SYNC/RESET > 2048 CLKIN-Perioden low, dann Statuswort |
| `bu ads id` | RREG 0x00, Erwartung 0x28xx [prüfen SBAS950B, Registertabelle] |
| `bu ads rreg <addr> [n]` / `bu ads wreg <addr> <wert>` | Registerzugriff |
| `bu ads init` | Startsequenz (Abschnitt 5) |
| `bu ads stats <ms>` | Rahmen lesen, je Kanal Mittelwert, Effektivwert, Min/Max in LSB und µV, CRC-Fehler zählen |
| `bu ads dump <n>` | n Rahmen roh als Hex ausgeben |
| `bu power` | VBAT, Ladezustand und Ladestrom vom nPM1300 |
| `bu oled` | `OLED_EN` high, 50 ms warten, I²C-Probe auf 0x3C (nur mit U5 und gestecktem OLED) |
| `bu clkout <on\|off>` | Ersatztakt an P1.00 (Lötauge A0/TP20) |
| `bu all` | automatische Prüfungen nach Abschnitt 4 |

## 4. Automatische Prüfungen (`bu all`)

Ein Teil der Pads unter dem XIAO lässt sich von der MCU selbst prüfen, weil die Wirkung an einem anderen Pin zurückkommt. Jede Prüfung meldet `PASS`, `FAIL` oder `SKIP` mit Grund.

| Nr. | Prüfung | Belegt Pad/Bauteil | Kriterium |
|---|---|---|---|
| A1 | nPM1300 antwortet, VBAT plausibel | BAT+ (U1.40), I²C intern | 3,0–4,3 V |
| A2 | DRDY pulst | D18 (P3.07), X1 oder Ersatztakt, AVDD, DVDD | > 100 Flanken in 50 ms |
| A3 | DRDY-Periode | X1-Frequenz | 250 µs ± 1 % bei 8,192 MHz (256 µs bei Ersatztakt 8,000 MHz) |
| A4 | `clk_en` low lässt DRDY stehen | D12 (P3.01), R16, X1-OE | keine Flanke in 10 ms; nach high wieder Flanken. `SKIP` ohne X1 |
| A5 | `sync` low lässt DRDY stehen, danach RESET-Bit im Status | D16 (P3.05), R4 | wie beschrieben |
| A6 | ID lesen | D17 (P3.06, CS), D8/D9/D10 (SCLK/MISO/MOSI), R1, R2 | oberes Byte 0x28 |
| A7 | Register schreiben und zurücklesen | SPI in beide Richtungen | GAIN1 = 0x1234 → zurück, danach Reset-Wert wiederherstellen |
| A8 | CRC des Ausgangsrahmens | Signalqualität SPI | 0 Fehler in 1000 Rahmen |
| A9 | Rauschen je Kanal ohne SCT | Messkanäle, AVDD, REFIN | Effektivwert < 200 LSB, Mittelwert < 2000 LSB [Schätzung; Datenblatt-Rauschen ≈ 37 LSB eff. bei HR/OSR 1024] |
| A10 | `eh_on` lesen | D11 (P3.00), U7 | 0 ohne Harvest-Wandler. Volle Prüfung erst im Harvest-Test |
| A11 | Taster | D6/D7 (P1.08/P1.09) | interaktiv: "SW1 drücken" innerhalb 10 s, sonst `SKIP` |
| A12 | OLED | D15 (P3.04), U5, J3 | `SKIP`, solange U5 fehlt |

Reihenfolge: A1, dann A2/A3 (ohne Takt sind A4–A9 sinnlos und werden `SKIP`), dann A6 vor A4/A5, weil ein Reset die Register löscht.

Was die Firmware nicht prüfen kann und am Multimeter bleibt: `+3V3`, `LTC_VOUT`, `AVDD_3V0` als Zahlenwert, `OLED_EN`-Pegel am Pad (nur über A12), `LTC_PGVOUT` (nur TP7).

## 5. ADS131M08-Startsequenz

Registeradressen und Bits nach SBAS950B. Was nicht gegen das Datenblatt geprüft ist, trägt [prüfen].

1. `clk_en` high, 10 ms warten (Anlauf X1 ≤ 5 ms laut ECS-Datenblatt [prüfen]).
2. `sync` mindestens 2048 CLKIN-Perioden low (bei 8,192 MHz ≥ 250 µs, gewählt 1 ms), dann high. Auf DRDY warten.
3. Ersten Rahmen lesen. Das Statuswort muss das RESET-Bit zeigen. Die Antwort auf den Reset ist `0xFF28` [prüfen SBAS950B].
4. ID lesen (A6).
5. MODE schreiben: 24 bit, `RESET` = 0, `DRDY_FMT` Standard, `TIMEOUT` an, CRC wie Reset-Wert.
6. CLOCK schreiben: alle 8 Kanäle an, `XTAL_DIS` = 1, `OSR` = 1024, `PWR` = HR. Mit Ersatztakt dieselben Werte.
7. Alle geschriebenen Register zurücklesen und vergleichen.
8. Kurzer SYNC-Puls (< 2048 Perioden), die ersten 3 Rahmen verwerfen.

SPI: Mode 1 (CPOL 0, CPHA 1), anfangs **1 MHz** (in der DTS stehen 8 MHz). CS über `cs-gpios` (P3.06). Ein Rahmen sind 10 Worte zu 3 Byte = 30 Byte, die Antwort auf einen Befehl kommt im nächsten Rahmen. CRC: CCITT, Polynom 0x1021, Startwert 0xFFFF über Status- und Kanalworte [prüfen SBAS950B, CRC-Abschnitt].

Auslesen in `stats`/`dump`: GPIO-Interrupt auf DRDY (fallende Flanke), im Thread einen Rahmen per `spi_transceive_dt` lesen. Bei 4 kSPS reicht das für die Bring-Up-Statistik. Fehlen Rahmen, zählt die Firmware DRDY-Flanken gegen gelesene Rahmen und meldet die Differenz. Die Hardware-Erfassungskette (DPPI, SPIM-Liste) ist nicht Teil dieses Plans.

## 6. Ersatztakt ohne X1 (Stufe 3a)

Solange X1 fehlt (Lieferrückstand), kann der nRF den ADC-Takt liefern:

- PWM-Instanz mit 16-MHz-Basistakt auf **P1.00** (XIAO D0, Lötauge A0/TP20), `COUNTERTOP` = 2 → 8,000 MHz Rechteck [prüfen: PWM-Takt 16 MHz und P1.00 als PWM-Ausgang beim nRF54LM20A].
- Draht von TP20 an TP15 (`ADC_CLKIN`). R15 (100 kΩ nach GND) stört nicht. Die X1-Pads bleiben leer.
- Datenrate dann 8,000 MHz / 2 / 1024 = 3,906 kSPS, DRDY-Periode 256 µs. A3 prüft gegen 256 µs, wenn `bu clkout on` aktiv ist.
- A4 (`clk_en`) ist mit Ersatztakt `SKIP`.
- Nur für den Bring-Up. Für Messungen wird X1 bestückt und der Draht entfernt.

Fällt die PWM-Lösung aus, bleibt die Prüfung ohne Takt: A1, A10, A11 und die manuellen Pegelmessungen über `bu set` und `bu blink`.

## 7. Umsetzungsschritte

| Schritt | Inhalt | Abnahme |
|---|---|---|
| S1 | Gerüst: CMake mit `BOARD_ROOT` auf `../sensor`, `prj.conf`, `main.c`, `bu info`, `bu pins` | baut, Shell erscheint auf der Konsole |
| S2 | `bu set/get/blink` mit Signaltabelle aus dem Devicetree | jeder Ausgang an seinem TP messbar (Pinliste der Bring-Up-Anleitung) |
| S3 | `bu power` | VBAT stimmt auf ± 50 mV mit dem Netzteil |
| S4 | `bu drdy` mit GPIOTE-Zähler und `k_cycle_get_64()` | Periode 250 µs ± 1 % (oder 256 µs mit Ersatztakt) |
| S5 | `ads131m08_ll` + ztest auf `native_sim` (CRC, Rahmenaufbau, RREG/WREG-Codes) | Tests grün (`west twister -T firmware/bringup/tests -p native_sim`) |
| S6 | `bu ads reset/id/rreg/wreg/init` | ID 0x28xx, Register zurückgelesen |
| S7 | `bu ads stats/dump` | Rauschen je Kanal plausibel, 0 CRC-Fehler |
| S8 | `bu clkout` (Overlay mit PWM-Knoten auf P1.00) | DRDY mit 256 µs ohne X1 |
| S9 | `bu all` und Ausgabe als Protokoll | alle Prüfungen laufen durch, Protokoll wird zur Einheit abgelegt |

S1 bis S4 und S8 sind ohne X1 testbar.

## 8. Protokoll und Ablage

`bu all` schreibt am Ende eine Tabelle (Prüfung, Ergebnis, Messwert). Das Protokoll jeder Einheit kommt als Datei nach `docs/bringup/einheit-NN-protokoll.md`, zusammen mit den Multimeterwerten der stromlosen Prüfung und der Schienen. So steht der Nachweis der Inbetriebnahme neben dem Bestückungsstand (`einheit-01-bestueckung.md`).

## 9. Offen [prüfen]

- ID-Register- und Reset-Antwortwert, CRC-Startwert, `TIMEOUT`-Verhalten: gegen SBAS950B prüfen, bevor S6 kodiert wird.
- PWM auf P1.00 mit 8 MHz: nRF54LM20A-Datenblatt, PWM-Kapitel und Port-Zuordnung (PWM20–22 auf Port 1).
- Ob der `regulator-fixed`-Knoten für das OLED (P3.04) `bu set oled_en` blockiert. Wenn ja, den Regler über `regulator_enable()` schalten.
- Ob der ADS131M08 ohne CLKIN auf SPI antwortet (vermutlich nicht). Davon hängt ab, ob A6 ohne Takt `SKIP` oder `FAIL` meldet.
