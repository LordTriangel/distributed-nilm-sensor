# Einheit 01: erste SCT-Messung (23.12.2026)

Aufbau: Einheit 01 (PCB Rev. 1.5, X1 8,192 MHz, HR, OSR 1024, 4 kSPS, JP13 = 0), Bring-Up-Firmware (Build 23.12.2026 16:32), Versorgung über USB. Last: Wasserkocher, zwei SCT-013-000 (CH0, CH1) am selben L-Leiter, gleiche Pfeilrichtung. Auswertung mit `tools/capture/capture.py` und numpy. Rohdaten lokal unter `C:\nilm\messungen\2026-12-23` (nicht im Repo). Alle Ampere-Werte: Nennumrechnung 2000 : 1, 32 Ω, **unkalibriert** [Schätzung aus Nennwerten]; kein Referenzwert der Zange notiert.

## Dateien

| Datei | Inhalt | Rahmen | CRC / übersteuert / verpasst |
|---|---|---|---|
| `00_leer` | CH0, ohne Last, 2 s | 8000 | 0 / 0 / 0 |
| `wasserkocher_ein` | CH0+CH1, Auslösung 300 mA, 3 s, Vorlauf 200 ms | 12000 | 0 / 0 / 0 |
| `wasserkocher_steady` | CH0+CH1, eingeschwungen, 2 s | 8000 | 0 / 0 / 0 |

Abtastperiode aus den Daten 250,0 µs [gemessen].

## Ergebnisse [gemessen, 23.12.2026]

**Leermessung CH0 mit gestecktem SCT:** AC-Effektivwert 1,31 mA, davon 1,24 mA als 50-Hz-Linie (H3 11 %, H5 9 % bezogen auf diese Linie). Ohne SCT am 19.12.: ca. 0,4 mA. Der Grundpegel mit SCT ist also fast nur Netzbrumm; Ursache (Kabel, Restströme) offen [prüfen].

**Stationär (`wasserkocher_steady`):**

| | CH0 | CH1 |
|---|---|---|
| AC-eff gesamt | 8,311 A | 8,307 A |
| Grundschwingung eff | 8,306 A | 8,302 A |
| Spitze / Scheitelfaktor | 11,28 A / 1,358 | 11,28 A / 1,358 |
| 20-ms-eff min / max / std | 8,306 / 8,316 / 0,0026 A | 8,302 / 8,311 / 0,0026 A |
| f0 | 49,993 Hz | 49,993 Hz |
| THD bis H20 (H3 / H5 / H7) | 3,44 % (1,2 / 3,1 / 0,5 %) | 3,44 % |

Kanalgleichlauf: CH1/CH0 = 0,99947, Korrelation 0,999996, Phase CH1 − CH0 = +0,16° (≈ 9 µs), Effektivwert der Differenz 23,9 mA (0,29 %), fast vollständig durch die Phasendifferenz erklärt (2 · 8,3 A · sin 0,08° ≈ 23 mA) [Schätzung]. Enthalten sind Streuung von SCT, Bürde und RC-Filter je Kanal.

Scheitelfaktor 1,358 und H5 3 %: ohmsche Last bildet die abgeflachte Netzspannung ab [Schätzung].

**Einschalten (`wasserkocher_ein`):** Erster Wert über 0,3 A genau auf der Auslösung (Rahmen 800, Auflösung 0,25 ms); eingeschaltet nahe dem Spannungsmaximum (0,68 → 5,74 → 7,79 A in 0,5 ms). Größter Betrag in den ersten 100 ms 11,68 A (CH0) / 11,71 A (CH1), eingeschwungen ca. 11,4 A Spitze: keine Einschaltspitze, wie für eine ohmsche Last zu erwarten. 20-ms-Effektivwert ab dem ersten vollen Fenster innerhalb 1 % des Endwerts. Die Halbwellenspitzen wechseln anfangs zwischen ca. 11,0 und 11,7 A und gleichen sich über einige 100 ms an; vermutlich Gleichanteil im Ausgleichsvorgang des SCT [Schätzung, prüfen]. Zwischen den Messungen (ca. 30 s) sank der Strom um 1 % (8,395 → 8,311 A), passend zum sich erwärmenden Heizelement; Netzspannung nicht gemessen [Schätzung].

## Bewertung

- Datenweg fehlerfrei; zwei unabhängige Kanäle stimmen auf 0,05 % im Betrag und 0,16° in der Phase überein.
- Einschaltflanke auf 0,25 ms erfasst; Anforderung < 100 ms um Größenordnungen erfüllt (zeitliche Zuordnung zur UTC ist damit nicht gezeigt, das ist T-TIME).
- Absolute Genauigkeit offen: Referenzwert fehlt (M1-Abnahme „< 2 % gegen Referenz“ noch nicht erbracht).

## Nächste Schritte

1. Wasserkocher erneut, mit Zangenwert vor und nach der Messung → erster Kalibrierfaktor bei 8,3 A.
2. Linearität: 3–4 weitere Stufen (≈ 3 A, ≈ 0,3 A mit 1 und 10 Windungen, ≈ 0,05 A mit 10 Windungen), Zange an einem Durchgang.
3. Lasten mit echtem Einschaltstrom (LED-Lampe, Schaltnetzteil, Motor, Glühlampe), je 3–5 Mal.
4. Wasserkocher 3–4 Mal einschalten: Unsymmetrie der ersten Halbwellen abhängig vom Einschaltzeitpunkt?
5. Brumm: `00_leer` ohne SCT und mit SCT bei verlegtem Kabel.
