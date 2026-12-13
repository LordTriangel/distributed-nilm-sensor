# Bring-Up-Firmware für die Sensoreinheit Rev. 1.5

Stand 13.12.2026. Die Bring-Up-Firmware ist eine eigene Zephyr-Anwendung unter `firmware/bringup/`. Mit ihr wird eine frisch bestückte Platine Stufe für Stufe in Betrieb genommen. `bu all` prüft automatisch die Pads unter dem XIAO, den Takt, den ADS131M08 über SPI und die Akkuspannung und schreibt ein `PASS/FAIL`-Protokoll auf die Konsole. Messungen mit dem Multimeter (stromlos, Schienenspannungen) bleiben Handarbeit; die Liste dafür steht in Abschnitt 8.

**Bauzustand:** Die Anwendung baut ohne Fehler und Warnungen mit sdk-zephyr `ncs-v3.4.2` (Zephyr 4.4.2), hal_nordic und Zephyr SDK 1.0.1 (FLASH 128 KB, RAM 23 KB). Gebaut wurde in der Cloud **ohne** die übrigen NCS-Module (sdk-nrf). Ein Build im lokalen NCS-Workspace steht aus. Die 7 Unit-Tests für `ads131m08_ll` laufen auf `native_sim/native/64` grün. Auf der Hardware ist nichts getestet.

## 1. Abgrenzung und Ablage

- Eigene Anwendung, getrennt von `firmware/sensor/`, damit `firmware/sensor/src/acq/` und der ADC-Treiber für die anderen Aufgaben frei bleiben.
- Board und Bindings kommen aus `firmware/sensor/` (`BOARD_ROOT`/`DTS_ROOT` in `CMakeLists.txt`). Die Board-Definition bleibt unverändert. Zusätzlich gibt es nur `boards/sensoreinheit_rev15_nrf54lm20a_cpuapp.overlay` für den Ersatztakt.
- `ads131m08_ll.c/.h` (Rahmen, Befehle, CRC) hat keine Zephyr-Abhängigkeit und kann später nach `firmware/sensor/src/adc/` übernommen werden.

## 2. Aufbau

```
firmware/bringup/
├── CMakeLists.txt, Kconfig, prj.conf, README.md
├── boards/sensoreinheit_rev15_nrf54lm20a_cpuapp.overlay   PWM20 auf P1.00
├── src/
│   ├── main.c            Start, "bu info"
│   ├── bu_pins.c         Signaltabelle aus dem DT, bu pins/set/get/blink
│   ├── bu_drdy.c         DRDY-Interrupt, Flanken zählen, Periode gegen GRTC
│   ├── ads131m08_ll.c/.h Rahmen, RREG/WREG, CRC-CCITT
│   ├── bu_ads.c          SPI, Reset, Startsequenz, bu ads …
│   ├── bu_power.c        nPM1300 über den Sensor-Treiber, bu power
│   ├── bu_clkout.c       Ersatztakt, bu clkout
│   └── bu_selftest.c     bu all, bu oled
└── tests/ads_ll/         ztest für ads131m08_ll
```

## 3. Shell-Befehle

Siehe `firmware/bringup/README.md`. Pegel bei `bu set/get` sind physikalisch (0 = 0 V), unabhängig von `GPIO_ACTIVE_LOW` im Devicetree. `oled_en` wird über den `regulator-fixed`-Knoten `oled_vdd` geschaltet, weil dieser Treiber P3.04 besitzt.

## 4. Automatische Prüfungen (`bu all`)

| Nr. | Prüfung | Belegt Pad/Bauteil | Kriterium |
|---|---|---|---|
| A1 | nPM1300 antwortet, VBAT plausibel | BAT+ (U1.40) | 3,0–4,3 V |
| A2 | DRDY pulst | D18 (P3.07), Takt, AVDD, DVDD | > 50 Flanken in 50 ms (Soll 200 mit X1, 97 mit Ersatztakt) |
| A3 | DRDY-Periode | Taktfrequenz | ± 1 % um 2 × OSR / f_CLKIN: 250 µs (X1, 8,192 MHz), 512 µs (Ersatztakt 4 MHz) |
| A6 | ID lesen | D17 (CS), D8/D9/D10 (SCLK/MISO/MOSI), R1, R2 | oberes Byte 0x28 |
| A7 | GAIN1 = 0x1234 schreiben, zurücklesen, Reset-Wert zurück | SPI in beide Richtungen | Quittung 0x4200 und Wert gleich |
| A5 | RESET-Bit löschen, Reset über SYNC/RESET, Bit muss wieder stehen | D16 (P3.05), R4 | STATUS Bit 10: 0, dann 1 |
| A4 | `clk_en` low lässt DRDY stehen, high startet wieder | D12 (P3.01), R16, X1-OE | 0 Flanken aus, > 20 an; `SKIP` mit Ersatztakt |
| A8 | Ausgangs-CRC über 500 ms nach `bu ads init` | Signalqualität SPI | 0 Fehler |
| A9 | je Kanal ohne SCT: Offset und Rauschen | Messkanäle, AVDD, REFIN | Rauschen < 200 LSB eff., Offset < 2000 LSB [Schätzung] |
| A10 | EH_ON lesen | D11 (P3.00), U7 | INFO; ohne Harvest 0. Volle Prüfung im Harvest-Test |
| A11 | Taster (nur `bu all i`) | D6/D7 (P1.08/P1.09) | Druck innerhalb 10 s |
| A12 | OLED an 0x3C | D15 (P3.04), U5, J3 | INFO, solange U5 fehlt |

Ohne Takt sind A3–A5 und A7–A9 `SKIP`. A6 wird trotzdem versucht. Ob der ADS131M08 ohne CLKIN über SPI antwortet, sagt das Datenblatt nicht [prüfen am Board]. Ohne Takt meldet A6 deshalb `INFO` statt `FAIL`.

Grundlage für A2: Mit `DRDY_FMT = 0` (Reset-Wert) geht DRDY bei neuen Daten auf low und bleibt low, bis gelesen wird, oder geht vor der nächsten Wandlung kurz auf high [belegt, SBAS950B 8.5.1.5]. Jede Periode liefert also eine fallende Flanke, auch ohne Auslesen. Nach dem Einschalten ohne Takt bleibt DRDY high [belegt, SBAS950B 8.4.1.1].

## 5. ADS131M08: verwendete Werte

| Größe | Wert | Quelle |
|---|---|---|
| SPI | Mode 1 (CPOL 0, CPHA 1); SCLK-Periode ≥ 40 ns bei DVDD 2,7–3,6 V | [belegt, SBAS950B 8.5.1, 6.6] |
| SCLK in der Bring-Up | 2 MHz (`CONFIG_BRINGUP_SPI_HZ`): 30 Byte in 120 µs < 250 µs | [Schätzung] |
| Rahmen | 10 Worte zu 24 bit; Antwort im nächsten Rahmen | [belegt, 8.5.1.7] |
| ID (0x00) | 0x28xx, CHANCNT = 8 | [belegt, 8.6] |
| STATUS (0x01) | Reset 0x0500, Bit 10 = RESET | [belegt, 8.6] |
| MODE (0x02) | Reset 0x0510; Bring-Up schreibt 0x0110 (RESET-Bit gelöscht) | [belegt, 8.6] |
| CLOCK (0x03) | Reset 0xFF0E (alle Kanäle, OSR 1024, HR); Bring-Up schreibt 0xFF8E (zusätzlich XTAL_DIS) | Reset-Wert [belegt, 8.6]; Lage XTAL_DIS Bit 7 laut Softwareplan 4.3 |
| Antwort auf RESET | 0xFF28 | [belegt, 8.6] |
| Antwort auf NULL | STATUS-Register | [belegt, 8.6] |
| Quittung WREG | 010a aaaa ammm mmmm | Befehlstabelle |
| CRC | CCITT x¹⁶ + x¹² + x⁵ + 1, Startwert 0xFFFF; Eingangs-CRC nach Reset aus | [belegt, 8.3.12] |
| Reset über Pin | SYNC/RESET low ≥ 2048 t_CLKIN, danach t_REGACQ 5 µs | [belegt, 6.6, 8.4.1.2] |
| SYNC-Puls | 1–2047 t_CLKIN (Bring-Up: 20 µs) | [belegt, 6.6] |
| Nach Pause | FIFO hält 2 Werte je Kanal: zwei Rahmen sofort lesen oder SYNC | [belegt, 8.5.1.9.1] |
| CLKIN | HR 0,3–8,4 MHz (Gain 1/2), LP 0,3–4,15 MHz, VLP 0,3–2,08 MHz, Tastgrad 40–60 % | [belegt, 6.3] |
| REFIN | interne Referenz 1,2 V | [belegt, 8.3.4] |
| CAP | Ausgang des internen Digital-LDO mit 220 nF; Spannung im Datenblatt nicht angegeben | [belegt, Tab. 5-1] |
| X1 Anlauf | ≤ 5 ms; OE high oder offen = an, low = Ausgang hochohmig; Standby 10 µA | [belegt, ECS-2520MV-Datenblatt] |

Startsequenz (`bu ads init`): MODE = 0x0110, CLOCK = 0xFF8E schreiben, beide zurücklesen, SYNC-Puls 20 µs, drei Rahmen verwerfen. Danach liest `bu ads stats` bei jeder DRDY-Flanke einen Rahmen, prüft das CRC und zählt DRDY-Flanken gegen gelesene Rahmen.

## 6. Ersatztakt ohne X1

Solange X1 fehlt (Lieferrückstand), liefert der nRF den ADC-Takt:

- PWM20 Kanal 0 auf **P1.00** (XIAO D0, Lötauge A0/TP20), Overlay in `firmware/bringup/boards/`.
- Der PWM-Takt ist 16 MHz (PCLK16M). Mit Periode 4 und Puls 2 ergeben sich **4 MHz bei 50 %**. 8 MHz bräuchte COUNTERTOP = 2. Beim nRF52840 ist COUNTERTOP nur von 3 bis 32767 zulässig [belegt, nRF52840 PS, PWM-Register COUNTERTOP]. Beim nRF54LM20A gilt vermutlich dieselbe Grenze [prüfen]. 8,192 MHz sind aus 16 MHz ohnehin nicht teilbar.
- 4 MHz liegen im HR-Bereich des ADS131M08 (0,3–8,4 MHz, Tastgrad 40–60 %). Die Datenrate ist dann 4 MHz / 2 / 1024 = 1953 SPS, die DRDY-Periode 512 µs.
- Draht von TP20 an TP15 (`ADC_CLKIN`), die X1-Pads bleiben leer, R15 (100 kΩ nach GND) stört nicht.
- `bu clkout on`, dann `bu all`. A4 ist mit Ersatztakt `SKIP`.
- Nur für den Bring-Up. Für Messungen wird X1 bestückt und der Draht entfernt.

## 7. Schritte und Stand

| Schritt | Inhalt | Stand |
|---|---|---|
| S1 | Gerüst, `bu info`, `bu pins` | geschrieben, baut |
| S2 | `bu set/get/blink` | geschrieben, baut |
| S3 | `bu power` | geschrieben, baut |
| S4 | `bu drdy` | geschrieben, baut |
| S5 | `ads131m08_ll` + ztest | 7/7 Tests grün auf native_sim |
| S6 | `bu ads reset/id/rreg/wreg/init` | geschrieben, baut |
| S7 | `bu ads stats/dump/burst` | geschrieben, baut |
| S8 | `bu clkout` | geschrieben, baut |
| S9 | `bu all` | geschrieben, baut |

Abnahme auf der Hardware (offen): lokaler Build im NCS-Workspace, dann `bu all` an Einheit 01 mit Ersatztakt und später mit X1. Das Protokoll kommt nach `docs/bringup/einheit-01-protokoll.md`.

## 8. Manuelle Messwerte (Multimeter)

| Messpunkt | Netz | Soll | Quelle |
|---|---|---|---|
| TP1 | `VBAT` | Netzteilspannung (3,8 V) | – |
| TP2 | `+3V3` | 3,3 V | XIAO-Buck |
| TP6 | `LTC_VOUT` | 3,3 V, nur wenn VBAT ≥ 3,53 V war (LBSEL = 1) | [belegt, LTC3331 Tab. 2] |
| U3 Pin 5, C8 | `AVDD_3V0` | 3,0 V | LP5907-3.0 |
| TP7 | `LTC_PGVOUT` | high = max(BB_IN, VIN2, VOUT), also ≈ VBAT ohne Harvest | [belegt, LTC3331 Tab. 8] |
| U2 Pin 14 | `ADC_REFIN` | ≈ 1,2 V | [belegt, SBAS950B 8.3.4] |
| U2 Pin 24 | `ADC_CAP` | > 0 V, Wert im Datenblatt nicht angegeben | – |
| TP8 | `EH_ON_3V3` | 0 V ohne Harvest | [belegt, LTC3331 S. 14] |

## 9. Noch offen [prüfen]

- COUNTERTOP-Untergrenze beim nRF54LM20A (Annahme wie nRF52840: 3).
- Ob der ADS131M08 ohne CLKIN Register liefert. Das zeigt sich bei `bu ads id` ohne Takt.
- Lage von `XTAL_DIS` im CLOCK-Register: Der Reset-Wert 0xFF0E ist belegt, die Bitlage stammt aus dem Softwareplan. Im Zweifel `bu ads rreg 3` nach `bu ads init` lesen.
