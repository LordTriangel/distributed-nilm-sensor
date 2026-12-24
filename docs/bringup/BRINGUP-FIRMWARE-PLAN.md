# Bring-Up-Firmware für die Sensoreinheit Rev. 1.5

Stand 13.12.2026. Die Bring-Up-Firmware ist eine eigene Zephyr-Anwendung unter `firmware/bringup/`. Mit ihr wird eine frisch bestückte Platine Stufe für Stufe in Betrieb genommen. `bu all` prüft automatisch die Pads unter dem XIAO, den Takt, den ADS131M08 über SPI und die Akkuspannung und schreibt ein `PASS/FAIL`-Protokoll auf die Konsole. Messungen mit dem Multimeter (stromlos, Schienenspannungen) bleiben Handarbeit; die Liste dafür steht in Abschnitt 8.

**Bauzustand (13.12.2026, zweite Prüfung):** Die Anwendung baut ohne Fehler und Warnungen im NCS-Aufbau wie lokal: Sysbuild, sdk-nrf `v3.4.2`, sdk-zephyr `ncs-v3.4.2` (Zephyr 4.4.2), sdk-hal_nordic `2a63cca` (Revision aus dem sdk-nrf-Manifest), nrfxlib, oberon-psa-crypto, mbedtls, Zephyr SDK 1.0.1. Das Board kommt über `zephyr/module.yml` des Repos. FLASH 130 KB, RAM 24 KB. Einzige Meldung ist `Deprecated symbol NRF_PLATFORM_LUMOS`, die auch die Sensor-App hat (kommt aus dem SoC, nicht von uns). Die 7 Unit-Tests für `ads131m08_ll` laufen auf `native_sim/native/64` grün. Nicht nachgestellt: die Windows-Toolchain selbst. Auf der Hardware ist nichts getestet.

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
│   │   (ads131m08_ll.c/.h: seit AP1 in firmware/lib/ads131m08/, geteilt mit sensor/acqtest)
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
| A3 | DRDY-Periode | Taktfrequenz | ± 1 % um 2 × OSR / f_CLKIN mit der OSR nach dem Reset (1024): 250 µs (X1, 8,192 MHz), 500 µs (X1, 4,096 MHz), 512 µs (Ersatztakt 4 MHz) |
| A6 | ID lesen | D17 (CS), D8/D9/D10 (SCLK/MISO/MOSI), R1, R2 | oberes Byte 0x28 |
| A7 | GAIN1 = 0x1234 schreiben, zurücklesen, Reset-Wert zurück | SPI in beide Richtungen | Quittung 0x4200 und Wert gleich |
| A5 | RESET-Bit löschen, Reset über SYNC/RESET, Bit muss wieder stehen | D16 (P3.05), R4 | STATUS Bit 10: 0, dann 1 |
| A4 | `clk_en` low lässt DRDY stehen, high startet wieder | D12 (P3.01), R16, X1-OE | 0 Flanken aus, an mehr als die Hälfte der erwarteten; `SKIP` mit Ersatztakt |
| A8 | Ausgangs-CRC über 500 ms nach `bu ads init` | Signalqualität SPI | 0 Fehler, mindestens 99 % der erwarteten Rahmen, höchstens 1 verpasst |
| A9 | je Kanal ohne SCT: Offset und Rauschen | Messkanäle, AVDD, REFIN | Rauschen < 200 LSB eff., Offset < 10000 LSB (~±1,43 mV ohne Global-Chop) [Schätzung; am 19.12.2026 nach Einheit-01-Bring-Up von 2000 auf 10000 LSB angepasst] |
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
- Der PWM-Takt ist 16 MHz (PRESCALER DIV_1). Mit Periode 4 und Puls 2 ergeben sich **4 MHz bei 50 %**. 8 MHz bräuchte COUNTERTOP = 2, zulässig ist beim nRF54LM20A aber 3 bis 32767 [belegt, nrfx-MDK `nrf54lm20a_types.h`: `PWM_COUNTERTOP_COUNTERTOP_Min 0x0003`]. Der Zephyr-Treiber prüft das nicht, deshalb steht in `bu_clkout.c` ein `BUILD_ASSERT`. 8,192 MHz sind aus 16 MHz ohnehin nicht teilbar.
- P1.00 ist ein reiner GPIO. Der 32,768-kHz-Quarz liegt beim nRF54LM20A an P1.20/P1.21, NFC an P1.01/P1.02 [belegt, nRF54LM20 DK HW User Guide v0.3.4, Abschnitt 2.6, Tabellen 2 und 3]. Der Pin läuft mit starkem Treiber (H0H1).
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

## 9. Zweite Prüfung am 13.12.2026

Gefunden und korrigiert:

- **Pegel von Ausgängen lasen immer 0.** Der nRF-GPIO-Treiber trennt bei reinen Ausgängen den Eingangspuffer ab (`gpio_nrfx.c`, `INPUT_DISCONNECT`). `bu pins` und `bu get` hätten für `clk_en`, `sync`, `cs` und die LEDs immer 0 gezeigt. Jetzt sind alle Ausgänge zusätzlich Eingang und zeigen den echten Pegel am Pad.
- **RESET-Befehl:** Zwischen RESET und dem nächsten Rahmen fehlte die Wartezeit t_REGACQ = 5 µs [belegt, SBAS950B 6.7, 8.4.1.3]. Jetzt 10 µs. Die Antwort 0x0011 statt 0xFF28 bedeutet: Rahmen unvollständig, kein Reset.
- **OLED-Test:** Statt eines Lesezugriffs (den der SSD1306 über I2C nicht kann) wird jetzt „Display aus“ (0x00, 0xAE) geschrieben. Das ist der Zustand nach dem Einschalten ohnehin.
- **Ersatztakt:** `BUILD_ASSERT` für COUNTERTOP ≥ 3, ganzzahligen Teiler von 16 MHz und den CLKIN-Bereich 0,3–8,4 MHz.

Bestätigt:

- Befehle RREG `101a aaaa annn nnnn`, WREG `011a …`, Quittung `010a aaaa ammm mmmm`, RESET-Antwort 0xFF28 [belegt, SBAS950B 8.5.1; ebenso Linux-Treiber `drivers/iio/adc/ti-ads131m02.c`, `reset_ack = 0xff28` für M08].
- CRC-CCITT 0x1021, Startwert 0xFFFF, deckt alle Worte des Rahmens [belegt, SBAS950B 8.3.12].
- CLOCK: `XTAL_DIS` = Bit 7, `EXTREF_EN` = Bit 6, nur bei den 32-Pin-Varianten M06/M08 [belegt, Linux-Treiber ebd.; Reset-Wert FF0Eh aus SBAS950B Tabelle 8-12]. `ADS_CLOCK_BRINGUP` = 0xFF8E setzt nur zusätzlich `XTAL_DIS`.
- P3.06/P3.07 lösen Interrupts über GPIOTE20 aus (`gpio3` hat `gpiote-instance = <&gpiote20>`), GPIOTE20 ist im Board an.
- Der nPM1300-Ladetreiber heißt in NCS v3.4.2 `npm13xx_charger`, die Kanäle aus `bu_power.c` gibt es dort.

## 10. Noch offen [prüfen]

- Ob der ADS131M08 ohne CLKIN Register liefert. Das Datenblatt sagt es nicht. Das zeigt sich bei `bu ads id` ohne Takt; A6 meldet dann `INFO` statt `FAIL`.
- Pinfolge AO3401A (Ersatz für Q1): 1 = G, 2 = S, 3 = D laut Pinout-Übersicht components101; das AOS-Datenblatt war nicht maschinenlesbar. Vor dem Einlöten gegen den Q1-Footprint prüfen.

## 11. Messkette mit SCT und Referenzgerät (`bu cap`, ab 19.12.2026)

Nächster Schritt nach `bu all`: echtes Signal durch Wandler, Bürde und ADC. Das ist die Abnahme von M1 im Softwareplan (Effektivwert gegen Referenz < 2 %), hier noch mit Stufe A (ein Rahmen je DRDY über den Zephyr-SPI-Treiber).

| Befehl | Zweck |
|---|---|
| `bu cap rms [ms]` | AC-Effektivwert je Kanal (Mittelwert abgezogen) über ganze Netzperioden, in µV und A primär, dazu Spitze und Scheitelfaktor |
| `bu cap run <ms> [maske] [mA] [vor_ms] [timeout_s]` | Mitschnitt der Rohwerte in den RAM (384 KiB: 4 s mit 8 Kanälen, 32 s mit einem). Mit `mA` > 0: 100 ms Grundlinie bei ausgeschalteter Last, dann Auslösung, sobald ein Kanal um mehr als `mA` abweicht; `vor_ms` Vorlauf (Standard 200 ms) |
| `bu cap out` | Ausgabe als Hex-Zeilen mit Prüfsumme, gelesen von `tools/capture/capture.py` |

Umrechnung in A mit Nennwerten: SCT-013-000 2000 : 1, Bürde 32 Ω, also 62,5 A/V und ≈ 8,9 µA je LSB [Schätzung aus Nennwerten, Kconfig `BRINGUP_CT_RATIO`, `BRINGUP_BURDEN_MOHM`]. Vollausschlag ±1,2 V = 75 A Spitze. Wandler- und Gain-Fehler sind nicht enthalten; die Korrekturfaktoren je Kanal kommen aus der Vergleichsmessung (`capture.py --cal`).

Vorgehen:

1. Netzleitungs-Adapter mit getrenntem L-Leiter (fertiger „Line Splitter“ für Stromzangen), keine selbst aufgetrennte Leitung. SCT und Referenz-Stromzange um denselben Leiter.
2. Ohmsche Last zuerst (Wasserkocher, Heizlüfter): `bu cap rms 1000` gegen True-RMS-Zange, je Kanal. Ziel < 2 %. Für kleine Ströme n Windungen durch den SCT (Anzeige / n).
3. Mehrere Stromstufen (≈ 0,05 / 0,5 / 2 / 8 A) für die Linearität des SCT mit 32 Ω statt der spezifizierten 10 Ω (PROJEKTSTAND Offener Punkt 4).
4. Verbraucher mit Einschaltstrom (LED-Lampe, Schaltnetzteil, Motor): `capture.py run --port COMx --ms 3000 --mask 0x01 --trig-ma 300 --out <name>`. Ergebnis CSV/JSON/PNG, erste Datensätze für den Referenzdetektor (M3).

Gebaut in der Cloud mit NCS v3.4.2 (Sysbuild, 19.12.2026): FLASH 136 528 B, RAM 417 592 B (79,8 %, davon 384 KiB Mitschnittpuffer). Auf der Hardware noch nicht gelaufen.
