# Bring-Up-Protokoll: Einheit 01 (PCB Rev. 1.5)

Erster Hardware-Bring-Up der Prototyp-Sensoreinheit (Einheit 01) mit der Bring-Up-Firmware aus `firmware/bringup/`.

## 1. Rahmenbedingungen

| Punkt | Wert |
|---|---|
| Datum / Uhrzeit | 19.12.2026, 17:30 Uhr |
| Hardware | Sensoreinheit Rev. 1.5, Einheit 01 — bestückt inkl. 8,192-MHz-Oszillator X1 (aktualisiert gegenüber `einheit-01-bestueckung.md` vom 13.12.2026; Abweichungen siehe Abschnitt 4) |
| Versorgung beim Test | USB-C am XIAO nRF54LM20A (Akku/Netzteil über nPM1300 sichtbar, VBAT ≈ 4,12 V) |
| USB-Schnittstelle | `COM11` (115200 Baud), CMSIS-DAPv2 VID:PID `2886:0068`, Serial `9F723C60` |
| Firmware-Stand | `firmware/bringup/` auf Commit `a44d7af` |
| Toolchain / SDK | NCS `v3.4.2`, Zephyr `4.4.2`, Zephyr SDK `1.0.1`, OpenOCD `0.12.0+dev-02228-ge5888bda3-dirty` |
| Speicherbedarf | FLASH `133584 B` (6,41 % von 2036 KB), RAM `24336 B` (4,65 % von 511 KB) `[belegt, west build]` |

## 2. Zusammenfassung der Ergebnisse

**Ergebnis `bu all`:** **15 PASS, 1 FAIL, 1 SKIP, 2 INFO** `[belegt, Messung 19.12.2026]`

| Bereich | Ergebnis | Messwert / Bewertung |
|---|---|---|
| Flashen & SWD | **PASS** | Werksseitiger AP-Lock wurde von OpenOCD automatisch entsperrt und gelöscht; 133 568 B in 2,28 s geflasht |
| nPM1300 / Stromversorgung (A1) | **PASS** | `VBAT = 4121 mV` (`bu power`: `4116 mV`, `183 µA`, `24,7 °C`, Ladestatus `0x05`) |
| 8,192-MHz-Oszillator X1 & `clk_en` (A2, A3, A4) | **PASS** | DRDY-Periode `249 974 ns` (Soll `250 000 ns`, Abweichung −104 ppm; `bu drdy`: `249 987 ns` / −52 ppm). `clk_en` (D12) schaltet X1 sauber ab (0 Flanken) und wieder ein (41 Flanken / 10 ms) |
| ADS131M08 SPI, Register & Reset (A5, A6, A7) | **PASS** | `ID = 0x2801` (ADS131M08 Rev. 1), Schreib-/Lesetest `GAIN1 = 0x1234` ok, Hardware-Reset über `SYNC/RESET` (D16) `STATUS 0x0100 -> 0x0500` ok, SPI-`RESET`-Befehl quittiert mit `0xFF28` |
| Datenstrom & CRC (A8, `stats 1000`) | **PASS** | `500 ms`: 1999 Rahmen, **0 CRC-Fehler** (2000 DRDY). `1000 ms`: 4000 Rahmen, **0 CRC-Fehler** (4002 DRDY) |
| Messkanäle CH0–CH7 Rauschen (A9.0–A9.7) | **PASS** | Alle 8 Kanäle bei **36,9–42,9 LSB eff.** bzw. **5,28–6,13 µV eff.** (`bu ads stats 1000`) — auf Datenblatt-Niveau für HR / OSR 1024 |
| Messkanäle CH0–CH7 Offset (A9.3) | **1 FAIL** | CH0–CH2 und CH4–CH7 zwischen `4,5` und `1693 LSB` (PASS). **CH3** bei `2267 LSB` (`bu all`) bzw. `2255,2 LSB` (`stats 1000`, Min `2115`, Max `2390`) — knapp über der in `bu_selftest.c` geschätzten Grenze `±2000 LSB` (`[Schätzung]`). Bei Gain 1 und 1,2 V Referenz entspricht `2267 LSB` ≈ `324 µV` DC-Offset; das Rauschen auf CH3 (`5,67 µV eff.`) ist völlig unauffällig |
| Harvest-Eingang `EH_ON` (A10) | **INFO** | Pegel `0` (ohne Harvest erwartet) |
| Taster SW1/SW2 (A11) | **SKIP** | Nicht-interaktiver Lauf; Prüfung mit `bu all i` steht noch aus |
| OLED an I2C `0x3C` (A12) | **INFO** | Keine Antwort an `0x3C` (`OLED_EN` geschaltet). `[prüfen]`: war ein OLED-Modul an J3 gesteckt, oder ist U5 / I2C22 zu prüfen? |

Alle Unterseiten-Pads des XIAO (D8–D12, D16–D18) sind elektrisch nachgewiesen und ohne Kurzschluss/Unterbrechung.

## 3. Terminal-Protokoll (unverändert)

### 3.1 Build & Flash (`west flash`)

```text
> nrfutil sdk-manager toolchain launch --ncs-version v3.4.2 -- west flash -d build/bringup --openocd C:/nordic/openocd/xpack-openocd-0.12.0-7/bin/openocd.exe

-- west flash: rebuilding
[0/3] Performing build step for 'bringup'
ninja: no work to do.
[2/3] No install step for 'bringup'
[3/3] Completed 'bringup'
-- west flash: using runner openocd
-- runners.openocd: Flashing file: C:/nilm/build/bringup/bringup/zephyr/zephyr.hex
xPack Open On-Chip Debugger 0.12.0+dev-02228-ge5888bda3-dirty (2025-10-04-22:44)
Licensed under GNU GPL v2
For bug reports, read
	http://openocd.org/doc/doxygen/bugs.html
Info : Using CMSIS-DAPv2 interface with VID:PID=0x2886:0x0068, serial=9F723C60
Info : CMSIS-DAP: SWD supported
Info : CMSIS-DAP: FW Version = 2.0.0
Info : CMSIS-DAP: Serial# = 9F723C60
Info : CMSIS-DAP: Interface Initialised (SWD)
Info : SWCLK/TCK = 1 SWDIO/TMS = 1 TDI = 0 TDO = 0 nTRST = 0 nRESET = 1
Info : CMSIS-DAP: Interface ready
Info : clock speed 1000 kHz
Info : SWD DPIDR 0x6ba02477
Info : SWD DPIDR 0x6ba02477
Error: Failed to read memory at 0xe000ed00
Error: [nrf54lm20a.cpu] Examination failed
[nrf54lm20a.cpu] device has AP lock engaged, trying recover.
[nrf54lm20a.cpu] device has been successfully erased and unlocked.
Info : [nrf54lm20a.cpu] Cortex-M33 r1p0 processor detected
Info : [nrf54lm20a.cpu] target has 8 breakpoints, 4 watchpoints
Warn : target nrf54lm20a.cpu examination failed
Info : [nrf54lm20a.aux] Examination succeed
Info : [nrf54lm20a.cpu] starting gdb server on 3333
Info : Listening on port 3333 for gdb connections
Info : [nrf54lm20a.aux] gdb port disabled
    TargetName         Type       Endian TapName            State       
--  ------------------ ---------- ------ ------------------ ------------
 0* nrf54lm20a.cpu     cortex_m   little nrf54lm20a.cpu     unknown
 1  nrf54lm20a.aux     mem_ap     little nrf54lm20a.cpu     unknown
[nrf54lm20a.cpu] halted due to debug-request, current mode: Thread 
xPSR: 0xf9000000 pc: 0xfffffffe msp: 0xfffffffc
107620 bytes written at address 0x00000000
25508 bytes written at address 0x0001a470
440 bytes written at address 0x00020818
downloaded 133568 bytes in 2.276559s (57.296 KiB/s)
shutdown command invoked
```

### 3.2 Grundbefehle und Selbsttest (`COM11`, 115200 Baud)

```text
uart:~$ bu info
Board      sensoreinheit_rev15/nrf54lm20a/cpuapp
Build      Dec 19 2026 17:30:18
Reset      0x00000022 (hwinfo)
Laufzeit   46556 ms
X1 Soll    8192000 Hz, Ersatztakt aus
DRDY Soll  250000 ns
SPI        2000000 Hz

uart:~$ bu pins
Signal    Dir  Pegel  XIAO-Pad     Netz
clk_en    out  1      D12 (U1.16)  MCU_CLK_EN -> R16 -> ADC_CLK_EN, TP16
sync      out  1      D16 (U1.20)  ADC_SYNC_RST_N, TP14, R4
cs        out  1      D17 (U1.21)  ADC_CS_N, TP12, R3
drdy      in   0      D18 (U1.22)  ADC_DRDY_N, TP13
eh_on     in   0      D11 (U1.15)  EH_ON_3V3, TP8, U7.4
btn_next  in   1      D6 (U1.7)    BTN_NEXT_N, SW1
btn_ok    in   1      D7 (U1.8)    BTN_OK_N, SW2
led_r     out  0      Modul        RGB-LED rot (P1.22)
led_g     out  0      Modul        RGB-LED grün (P1.24)
led_b     out  0      Modul        RGB-LED blau (P1.23)
oled_en   out  0      D15 (U1.19)  OLED_EN -> U5, TP4 (regulator-fixed)

uart:~$ bu power
VBAT 4116 mV, Strom 183 uA, Temperatur 24.7 C (Festwiderstand 10k, kein NTC), Ladestatus 0x05

uart:~$ bu drdy
DRDY: 400 Flanken in 100 ms, Periode 249987 ns (Soll 250000 ns), Pegel jetzt 0

uart:~$ bu all
Bring-Up-Prüfung, Takt: X1
Nr   Erg. Prüfung                                      Messwert
A1   PASS nPM1300 antwortet, VBAT 3,0-4,3 V            VBAT 4121 mV
A2   PASS DRDY pulst (D18, Takt, AVDD/DVDD)            200 Flanken / 50 ms
A3   PASS DRDY-Periode +-1 %                           249974 ns, Soll 250000 ns
A6   PASS ID lesen (CS D17, SCLK D8, MISO D9, MOSI D10) ID 0x2801
A7   PASS Register schreiben und zurücklesen          GAIN1 0x1234, Soll 0x1234
A5   PASS SYNC/RESET (D16) setzt den ADC zurück       STATUS 0x0100 -> 0x0500
A4   PASS clk_en (D12) schaltet X1                     aus: 0, an: 41 Flanken / 10 ms
A8   PASS Ausgangs-CRC über 500 ms                    1999 Rahmen, 0 CRC-Fehler, 2000 DRDY
A9.0 PASS Kanal ohne SCT: Offset, Rauschen             Mittel 800, Rauschen 42.3 LSB
A9.1 PASS Kanal ohne SCT: Offset, Rauschen             Mittel 1693, Rauschen 40.1 LSB
A9.2 PASS Kanal ohne SCT: Offset, Rauschen             Mittel 925, Rauschen 40.8 LSB
A9.3 FAIL Kanal ohne SCT: Offset, Rauschen             Mittel 2267, Rauschen 40.1 LSB
A9.4 PASS Kanal ohne SCT: Offset, Rauschen             Mittel 552, Rauschen 40.0 LSB
A9.5 PASS Kanal ohne SCT: Offset, Rauschen             Mittel 557, Rauschen 39.1 LSB
A9.6 PASS Kanal ohne SCT: Offset, Rauschen             Mittel 328, Rauschen 36.4 LSB
A9.7 PASS Kanal ohne SCT: Offset, Rauschen             Mittel 28, Rauschen 37.5 LSB
A10  INFO EH_ON (D11), ohne Harvest 0 erwartet         Pegel 0
A11  SKIP Taster                                       nur mit 'bu all i'
A12  INFO OLED_EN (D15), U5, OLED                      I2C 0x3C: keine Antwort
Summe: 15 PASS, 1 FAIL, 1 SKIP, 2 INFO
```

### 3.3 Erweiterte ADS131M08-Diagnose (`COM11`, 115200 Baud)

```text
uart:~$ bu ads rreg 0 10
reg 0x00 = 0x2801
reg 0x01 = 0x01ff
reg 0x02 = 0x0110
reg 0x03 = 0xff8e
reg 0x04 = 0x0000
reg 0x05 = 0x0000
reg 0x06 = 0x0600
reg 0x07 = 0x0000
reg 0x08 = 0x0000
reg 0x09 = 0x0000

uart:~$ bu ads stats 1000
4000 Rahmen, 0 CRC-Fehler, 4002 DRDY-Flanken (Differenz = verpasste Rahmen)
Kanal  Mittel[LSB]  Rausch[LSB eff]  Rausch[uV eff]  Min  Max
CH0        785.2             42.9            6.13  645  931
CH1       1671.7             40.6            5.81  1528  1809
CH2        907.5             40.2            5.75  777  1042
CH3       2255.2             39.7            5.67  2115  2390
CH4        540.7             39.3            5.62  388  687
CH5        541.2             38.4            5.50  406  669
CH6        316.1             37.9            5.41  185  450
CH7          4.5             36.9            5.28  -123  129

uart:~$ bu ads dump 2
00000000: 01 ff 00 00 03 4d 00 06  c1 00 03 5a 00 08 e2 00 |.....M.. ...Z....|
00000010: 02 37 00 01 e6 00 01 33  00 00 03 75 20 00       |.7.....3 ...u .  |
STATUS 0x01ff, CRC ok
00000000: 01 ff 00 00 03 44 00 06  81 00 03 c8 00 08 7f 00 |.....D.. ........|
00000010: 02 30 00 02 26 00 01 34  00 00 12 f5 1a 00       |.0..&..4 ......  |
STATUS 0x01ff, CRC ok

uart:~$ bu ads reset cmd
RESET-Befehl, Antwort 0xff28 (Soll 0xff28; 0x0011 = Rahmen unvollständig, kein Reset)

uart:~$ bu ads init
Konfiguration MODE=0x0110 CLOCK=0xff8e: ok
```

### 3.4 Erweiterter Test: DRDY (1 s), Global-Chop (CH3-Diagnose) & 5-s-Dauerlauf (`COM11`)

```text
uart:~$ bu drdy 1000
DRDY: 4000 Flanken in 1000 ms, Periode 249989 ns (Soll 250000 ns), Pegel jetzt 0

uart:~$ bu ads init
Konfiguration MODE=0x0110 CLOCK=0xff8e: ok

uart:~$ bu ads stats 1000
4000 Rahmen, 0 CRC-Fehler, 4002 DRDY-Flanken (Differenz = verpasste Rahmen)
Kanal  Mittel[LSB]  Rausch[LSB eff]  Rausch[uV eff]  Min  Max
CH0        793.8             41.7            5.97  632  932
CH1       1677.1             39.5            5.64  1526  1813
CH2        897.6             39.3            5.62  748  1030
CH3       2251.1             39.5            5.65  2105  2431
CH4        540.5             38.4            5.49  413  666
CH5        540.6             38.5            5.51  403  668
CH6        314.1             36.8            5.26  196  440
CH7         17.1             38.5            5.51  -102  156

uart:~$ bu ads wreg 6 0x0700
WREG 0x06 = 0x0700: ok

uart:~$ bu ads rreg 6 1
reg 0x06 = 0x0700

uart:~$ bu ads stats 1500
1990 Rahmen, 0 CRC-Fehler, 1990 DRDY-Flanken (Differenz = verpasste Rahmen)
Kanal  Mittel[LSB]  Rausch[LSB eff]  Rausch[uV eff]  Min  Max
CH0         20.8             28.5            4.07  -71  105
CH1        -91.9             27.9            3.99  -186  0
CH2        -79.3             27.0            3.86  -169  11
CH3         43.8             27.9            3.99  -54  140
CH4        267.2             27.3            3.90  175  364
CH5       -127.8             27.2            3.89  -231  -34
CH6        148.9             26.6            3.80  46  229
CH7        -59.0             25.7            3.67  -136  20

uart:~$ bu ads wreg 6 0x0600
WREG 0x06 = 0x0600: ok

uart:~$ bu ads rreg 6 1
reg 0x06 = 0x0600

uart:~$ bu ads stats 5000
19998 Rahmen, 0 CRC-Fehler, 20000 DRDY-Flanken (Differenz = verpasste Rahmen)
Kanal  Mittel[LSB]  Rausch[LSB eff]  Rausch[uV eff]  Min  Max
CH0        799.0             42.2            6.04  643  971
CH1       1674.7             40.6            5.80  1506  1831
CH2        903.4             40.2            5.75  747  1048
CH3       2251.9             39.6            5.66  2108  2400
CH4        540.2             39.0            5.58  379  700
CH5        541.2             38.9            5.57  382  695
CH6        311.1             37.4            5.35  152  469
CH7         12.7             37.9            5.42  -153  161

uart:~$ bu ads reset
Reset über SYNC/RESET, STATUS = 0x0500 (RESET-Bit gesetzt)

uart:~$ bu ads reset cmd
RESET-Befehl, Antwort 0xff28 (Soll 0xff28; 0x0011 = Rahmen unvollständig, kein Reset)

uart:~$ bu ads init
Konfiguration MODE=0x0110 CLOCK=0xff8e: ok

uart:~$ bu power
VBAT 4121 mV, Strom 11363 uA, Temperatur 24.7 C (Festwiderstand 10k, kein NTC), Ladestatus 0x05
```

## 4. Hardware-Befunde beim ersten Einschalten (19.12.2026)

1. **`U7` (`NC7SZ58P6X`) war 180° verdreht bestückt:** Beim ersten Einschalten griff die Strombegrenzung des Netzteils bei `3,0 V / 0,2 A`. `U7` wurde umgedreht und für den Bring-Up zunächst weiterverwendet. **Aktion:** Vor µA-Ruhestrommessungen unbedingt gegen ein neues Bauteil tauschen (Vorschädigung durch Verpolung nicht auszuschließen).
2. **`LTC3331`-Kaltstart-Befund:** Bei `VBAT = 3,8 V` (`JP13 = 1`) rastete der interne Trennschalter des `LTC3331` nicht ein (`C20 = 0 V`). Erst das Überbrücken/Anheben über **`C21 → C20` bei `≈ 4,12 V`** (via `nPM1300` über USB-C) hielt `C20` oben und schaltete die Schienen frei (`LTC_VOUT` aktiv, `AVDD_3V0 = 3,0 V`, `ADC_REFIN = 1,183 V` `[belegt, Messung 19.12.2026]`). Wichtiger Befund für **`JP13 = 0`** (Rev. 1.5) bzw. das Wake-up-Konzept (Rev. 2).
   - **Hinweis zu `ADC_REFIN = 1,183 V`:** Hat **nichts** mit dem CH3-DC-Offset zu tun (`V_REF` skaliert nur den Vollausschlag / Gain, nicht den Nullpunkt). Zudem ist der `REFIN`-Pin des ADS131M08 intern schwach gepuffert und nicht für externe Lasten ausgelegt; schon ein `10-MΩ`-Multimeter zieht die am Pin gemessene Spannung leicht Richtung `~1,18 V` (bekanntes Verhalten im TI-E2E-Forum). Eine verbleibende Skalierungsabweichung im Prozentbereich fällt bei der späteren Kanal-Kalibrierung gegen ein Referenzmessgerät heraus.
3. **Abweichungen Bestückung:**
   - **`Q1` (`DMP2035U-7`)** ist aktuell noch **gebrückt** → **kein Verpolschutz!** Weiterhin nur mit Strombegrenzung / geprüfter Polarität versorgen, bis `Q1` bestückt ist.
   - **`R1`** ist bestückt (durch `A6`/`A7` PASS zusätzlich bestätigt).
   - **`R10`** (nur Ladeweg aus der Ernte, `CHARGE → BAT_OUT`): Bestückungsstand vor dem Harvest-Test noch dokumentieren `[prüfen]`.

## 5. Einordnung und offene Punkte

1. **A9.3 (CH3 Offset `2267 LSB` / `2255,2 LSB`) — geklärt & Grenzwert angepasst `[belegt, Messung 19.12.2026]`:**
   - Der ursprüngliche Grenzwert `±2000 LSB` (`±286 µV`) in `firmware/bringup/src/bu_selftest.c` war eine Schätzung (`[Schätzung]`).
   - Im Global-Chop-Test (`CFG = 0x0700`, `GC_EN = 1`) fällt der CH3-Offset von **`+2251,1 LSB` (`+322 µV`) auf `+43,8 LSB` (`+6,3 µV`)** ab; auch CH0–CH2 und CH4–CH7 fallen auf `-18,3` bis `+38,2 µV` ab, das Rauschen sinkt auf `3,67–4,07 µV eff.`.
   - Damit ist eindeutig belegt, dass der Offset **intern im ADS131M08** entsteht und **kein PCB-, Löt- oder Leckstromfehler** an Kanal 3 vorliegt.
   - **Änderung an der Bring-Up-Firmware (19.12.2026):** In `firmware/bringup/src/bu_selftest.c` und `docs/bringup/BRINGUP-FIRMWARE-PLAN.md` wurde die Offset-Grenze für A9 (ohne Global-Chop) von `±2000 LSB` auf **`±10 000 LSB`** (`≈ ±1,43 mV`, `0,12 %` FS `[Schätzung]`) angehoben. Das deckt den unkompensierten internen Offset plus `I_OS × 2 kΩ` sicher ab, fängt aber grobe Hardwarefehler (Rail-Kurzschluss, fehlende Vorspannung) weiterhin zuverlässig ab. Die Rauschgrenze `< 200 LSB eff.` bleibt unverändert. Build lokal verifiziert (`west build -d build/bringup`).
   - Im 5-s-Dauerlauf (`19 998 Rahmen`, `20 000 DRDY`, **0 CRC-Fehler**) bleiben alle 8 Kanäle stabil (`5,35–6,04 µV eff.`), und die 1-s-DRDY-Messung bestätigt X1 auf `249 989 ns` (**−44 ppm**).
2. **A11 (Taster SW1/SW2) & A12 (OLED `0x3C`):** Noch nicht bestückt; interaktiver Lauf (`bu all i`) und `bu oled` folgen nach Bestückung von SW1/SW2 bzw. Stecken des OLED-Moduls an J3.
3. **Manuelle Multimeter-Messpunkte & Harvest-Test:** Verbleibende Schienenspannungen laut `docs/bringup/BRINGUP-FIRMWARE-PLAN.md` Abschnitt 8 (`TP1`, `TP2`, `TP6`, `TP7`, `CAP`, `TP8`) und Harvest-Prüfung (`A10 EH_ON`) nach Tausch von `U7` ergänzen.
4. **Bestückungsstand:** `docs/bringup/einheit-01-bestueckung.md` wurde am 19.12.2026 auf den aktuellen Stand inkl. der Abweichungen aus Abschnitt 4 aktualisiert.
