# Einheit 01: Bestückungsstand

PCB Rev. 1.5, erste Sensoreinheit. Stand **13.12.2026, nach dem ersten Reflow**. Quelle: Foto der Platinenoberseite vom 12./13.12.2026 und Angaben von Noah. Referenzen, die auf dem Foto nicht eindeutig lesbar sind, tragen **[prüfen]**.

## Bestückt (SMD, Reflow auf der Heizplatte)

| Bereich | Bauteile | Anmerkung |
|---|---|---|
| MCU | U1 XIAO nRF54LM20A (SMD) | Kantenpads mit sichtbarer Lotkehle; Pads unter dem Modul nur elektrisch prüfbar (Bring-Up Stufe 2) |
| ADC | U2 ADS131M08, C1–C5, C8, C24, R3, R4, R15 | Brückenfreiheit an U2 ist auf dem Foto nicht beurteilbar [prüfen unter der Lupe] |
| Takt | C6, R5, R13, R16 | **X1 fehlt** (Lieferrückstand) |
| Versorgung | U3 LP5907, C7, C9, C10, C11, C21, C22, R7, R12, R14 | U5 und Q1 fehlen, siehe unten |
| Harvester | U6 LTC3331, U7 NC7SZ58, D1 (18 V), L1, L2 (22 µH), C15, C16, C17, C18, C19 | Zuordnung C16/C17 auf dem Foto [prüfen] |
| Messkanäle CH0–CH7 | D101–D108, R101–R108, R201–R208, R301–R308, R401–R408, C101–C108, C201–C208, C301–C308 | alle acht Kanäle vollständig |
| Bedienung | R1, C13, C14 [prüfen] | Taster SW1/SW2 (THT) fehlen |

R2 (33 Ω an `ADC_DOUT`) ist auf dem Foto nicht zuzuordnen [prüfen].

## Nicht bestückt

| Ref | Grund | Folge für den Bring-Up |
|---|---|---|
| X1 (8,192 MHz) | Lieferrückstand Mouser | kein ADC-Takt; Überbrückung siehe `BRINGUP-FIRMWARE-PLAN.md`, Stufe 3a |
| U5 TPS22917 | Lieferrückstand | OLED bleibt aus; nicht überbrücken |
| Q1 DMP2035U-7 | Lieferrückstand | `VBAT_IN` (J1) ist nicht mit `VBAT` verbunden. Für den Bring-Up Pad 3 (D) mit Pad 2 (S) verbinden, dann ohne Verpolschutz: nur Labornetzteil mit Strombegrenzung |
| C20 22 µF | Lieferrückstand | Laborteil 22 µF ≥ 6,3 V, 0805, X5R/X7R einsetzen, **vor** dem ersten Einschalten (Buck-Boost-Eingang `LTC_BBIN`) |
| R10 750 Ω | Wert nicht vorhanden | nur Ladeweg aus der Ernte (CHARGE → BAT_OUT); für den Bring-Up ohne Bedeutung. Ersatz siehe unten |
| D2, D3, R11 | DNP laut Stückliste | – |
| J1, J2, J3, J101–J108, SW1, SW2, TP20–TP24 | THT, folgt mit dem Kolben | J1 wird für die Versorgung über das Netzteil gebraucht (alternativ Litze an TP1/VBAT nach der Q1-Brücke) |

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
