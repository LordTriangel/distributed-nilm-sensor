# Einheit 01: Bestückungsstand

PCB Rev. 1.5, erste Sensoreinheit. Stand **19.12.2026 (nach Nachbestückung und erstem Bring-Up)**; Basis war das Reflow-Foto vom 12./13.12.2026. Bring-Up-Messwerte stehen in `docs/bringup/einheit-01-protokoll.md`.

## Bestückt

| Bereich | Bauteile | Anmerkung |
|---|---|---|
| MCU | U1 XIAO nRF54LM20A (SMD) | alle Kanten- und Unterseiten-Pads (`D8–D12`, `D16–D18`) im Bring-Up elektrisch nachgewiesen `[belegt, einheit-01-protokoll.md]` |
| ADC | U2 ADS131M08, C1–C5, C8, C24, R1, R2, R3, R4, R15 | SPI (`ID 0x2801`, 0 CRC-Fehler über >25 000 Rahmen) und alle 8 Kanäle (`5,3–6,1 µV eff.`) nachgewiesen `[belegt]` |
| Takt | **X1 (8,192 MHz)**, C6, R5, R13, R16 | X1 bestückt; DRDY-Periode `249 989 ns` (−44 ppm), `clk_en` schaltet X1 sauber `[belegt]` |
| Versorgung | U3 LP5907, **U5 TPS22917**, **C20 (22 µF)**, C7, C9, C10, C11, C21, C22, R7, R12, R14 | **Q1 fehlt noch** (gebrückt, kein Verpolschutz — siehe unten); U5 noch nicht unter Last getestet (kein OLED gesteckt) |
| Harvester | U6 LTC3331, **U7 NC7SZ58** (⚠️ tauschen), D1 (18 V), L1, L2 (22 µH), C15, C16, C17, C18, C19 | **U7 war beim ersten Einschalten 180° verdreht** (`3,0 V / 0,2 A` Strombegrenzung), gedreht weiterverwendet → **vor µA-Ruhestrom- und Harvest-Messungen gegen neues Bauteil tauschen!** |
| Messkanäle CH0–CH7 | D101–D108, R101–R108, R201–R208, R301–R308, R401–R408, C101–C108, C201–C208, C301–C308 | alle acht Kanäle bestückt und im Bring-Up verrauscht/offsetgeprüft `[belegt]` |
| Bedienung | C13, C14 `[prüfen]` | Taster `SW1`/`SW2` und OLED noch nicht bestückt |

## Noch nicht bestückt / offen

| Ref | Status | Folge für weitere Tests |
|---|---|---|
| Q1 (`DMP2035U-7` / Ersatz) | fehlt, Pad 3 (D) mit Pad 2 (S) **gebrückt** | **Kein Verpolschutz!** Weiterhin nur mit Strombegrenzung / geprüfter Polarität versorgen, bis Q1 bestückt und die Brücke entfernt ist |
| SW1, SW2 (THT) | fehlen | Taster-Prüfung **A11** (`bu all i`) folgt nach Bestückung |
| OLED an J3 | nicht gesteckt | OLED-Prüfung **A12** (`bu oled`, prüft auch U5 / I2C `0x3C`) folgt nach Bestückung |
| R10 (750 Ω / Ersatz 820 Ω) | Stand `[prüfen]` | wirkt nur beim Laden aus der Ernte (`CHARGE → BAT_OUT`), vor Harvest-Test dokumentieren |
| J101–J108, J1, J2, J3, TP20–TP24 | THT-Stand `[prüfen]` | für SCT-013-Messungen mind. Kanal-Stecker `J101–J108` erforderlich |
| D2, D3, R11 | DNP laut Stückliste | – |

## Auffälligkeiten auf dem Foto

- Die Pads der DNP-Teile R11, D2 und D3 sind verzinnt. **R11 muss offen bleiben:** Eine Lotbrücke dort verbindet `LTC_VIN` direkt mit `LTC_BBIN`, also den Harvest-Eingang ohne Begrenzung mit dem Akkuzweig. Vor dem Einschalten mit dem Durchgangsprüfer kontrollieren.
- Die Lötbrücken JP1–JP13 sind im Werkszustand (Pad 1–2 im Kupfer verbunden), nichts nachzulöten.

## R10: 680 Ω oder 820 Ω statt 750 Ω

R10 legt den Ladestrom aus der Ernte fest. Der LTC3331 verbindet CHARGE nur dann mit VIN2 (4,8 V), wenn der Harvest-Buck schläft. Der Strom über den CHARGE-Pin ist auf **2 mA** begrenzt (S. 26, elektrische Tabelle S. 5: 1–2 mA). Das Datenblatt gibt die Auslegung an [belegt, LTC3331 Rev. C, S. 26]:

R_CHARGE = (4,8 V − V_LBD) / I_CHARGE − 60 Ω   (60 Ω = Widerstand der internen PMOS-Schalter)

Mit V_LBD = 3,20 V (LBSEL = 1, FLOAT 4,2 V, Tab. 2) und I_CHARGE = 2 mA ergibt sich R_CHARGE = 740 Ω. Daher stammen die 750 Ω.

| R10 | I bei VBAT 3,2 V | I bei VBAT 4,2 V | Bewertung |
|---|---|---|---|
| 680 Ω | 2,16 mA | 0,81 mA | **nicht verwenden**: über der 2-mA-Grenze des CHARGE-Pins |
| 750 Ω (Soll) | 1,98 mA | 0,74 mA | Auslegung |
| 820 Ω | 1,82 mA | 0,68 mA | zulässig, 8 % weniger Ladestrom |
| 2 × 1,5 kΩ parallel | 1,98 mA | 0,74 mA | exakt wie Soll |

[Schätzung, I = (4,8 V − VBAT) / (R10 + 60 Ω)]

Empfehlung: **820 Ω** oder zwei 1,5 kΩ huckepack. Für den Bring-Up kann R10 leer bleiben, er wirkt nur beim Laden aus der Ernte.
