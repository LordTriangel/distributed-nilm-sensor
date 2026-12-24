# Einheit 01: Drift mit zwei LFXO-Lastkapazitäten (23.12.2026)

Frage: Verringert `load-capacitance-femtofarad` = 13000 statt 17000 (PR #16) die Drift der Einheitenuhr? **Ergebnis: Nein, der Betrag bleibt fast gleich und das Vorzeichen kehrt sich um.** Der passende Wert liegt dazwischen.

Aufbau: Einheit 01 am USB des PC, Firmware `meshtest` in zwei Fassungen, die sich nur in der Lastkapazität unterscheiden (Wert jeweils im erzeugten `zephyr.dts` geprüft). SED, Poll 20 ms während der Serie, direkt mit dem Border Router verbunden (ein Hop, RCP: nice!nano). Zeitabgleich alle 5 s, in Lauf A in der ersten Minute alle 15 s. Referenz ist die Uhr des Pi (chrony, Frequenzfehler 0,05 ppm). Auswertung mit `tools/meshtest/mt_analyze.py`, Rohdaten lokal unter `C:\nilm\messungen\2026-12-23-drift` (nicht im Repo).

## Ergebnisse [gemessen, 23.12.2026]

| | Lauf A, 17 pF | Lauf B, 13 pF |
|---|---|---|
| Drift gegen den Pi (+ = Einheit geht nach) | **+37,9 ppm** ± 0,6 | **−33,9 ppm** ± 0,2 |
| erste / zweite Hälfte | +41,5 ± 2,3 / +36,2 ± 1,3 ppm | −33,7 ± 0,7 / −33,1 ± 1,2 ppm (ohne die ersten 2 min) |
| Dauer, Stützpunkte | 7,1 min, 61 | 11 min, 104 |
| Reststreuung um die Gerade | 0,57 ms | 0,45 ms |
| Laufzeit hin und zurück, Median | 22,1 ms | 22,0 ms |
| RSSI, Median | −82 dBm | −76 dBm |
| verlorene Herzschläge | 0 von 431 | 0 von 666 |

± ist der Standardfehler aus der Reststreuung. Temperatur und Aufwärmen sind darin nicht enthalten.

## Einordnung

- Die Lastkapazität bestimmt die Drift: 4 pF Unterschied verschieben die Uhr um 72 ppm, im Mittel 18 ppm je pF [Rechnung aus den Messwerten].
- Nulldurchgang linear bei 14,9 pF, mit gekrümmter Quarzkennlinie (Δf ~ 1/(C0 + C_L), C0 = 1 pF, C_PCB = 1 pF) bei 14,7 pF [Schätzung]. Die Annahme aus PR #16 (C_PCB ≈ 1 pF, also 13 pF) trifft damit nicht zu.
- Die Läufe sind kurz und stammen von einem Modul. Einheit 02 und 03 können wegen der Quarztoleranz (± 20 ppm) abweichen.

## Offen

- [ ] 14,5 und 15 pF messen, Ziel Betrag < 10 ppm, danach den Wert in der Board-Definition festlegen
- [ ] Drift über Stunden und bei anderer Temperatur
- [ ] RGB-LED nach dem Start: `meshtest` steuert die LED nicht an, Prüfung nur mit `firmware/sensor`

Hinweis zum Nachmessen: Auf dem Pi belegt `nilm-timed` den UDP-Port 5690, den auch `meshtest` fest verwendet. Für diese Messung lief der Test auf einem anderen Port (lokale Änderung, nicht im Repo).
