# Hardware

Sensoreinheit, PCB Rev. 1.5. **Das KiCad-Projekt und die Fertigungsdaten liegen noch nicht in diesem Repository.** Sie liegen im lokalen Arbeitsordner (`Bachelor_Arbeit/sensoreinheit-kicad`). Übernommen wird der eingefrorene Stand von Rev. 1.5 als `kicad/`, `fertigung/rev1.5/` und `vorschau/`, ohne `archiv/`, Backups und Sperrdateien.

## Was auf der Platine sitzt

| Bereich | Bauteil | Aufgabe |
|---|---|---|
| Rechnen und Funk | U1 XIAO nRF54LM20A | Mikrocontroller mit Thread-Funk; das Modul bringt Laderegler (nPM1300) und Flash (PY25Q64) mit |
| Messen | U2 ADS131M08 | ADC mit 8 Kanälen, je Kanal ein Stromwandler |
| Takt | X1 | 8,192 MHz auf Einheit 01, 4,096 MHz als Alternative ([Umschalten in der Firmware](../firmware/README.md#bauen-und-flashen)) |
| Versorgung | U3 LP5907, U5 TPS22917 | Spannungsregler, Lastschalter |
| Energieernte | U6 LTC3331 | lädt den Akku aus einem zusätzlichen Stromwandler |
| Bedienung | OLED an J3, SW1, SW2 | Anzeige und Taster |

## Vor dem Einschalten von Einheit 01

- **Kein Verpolschutz:** Q1 fehlt und ist gebrückt (Stand 19.12.2026). Nur mit Strombegrenzung und geprüfter Polarität versorgen.
- **Der Analogteil startet ohne Energieernte nicht von selbst.** Zum Starten kurz C21 → C20 brücken, bei einer Akkuspannung ab etwa 3,75 V.

Einzelheiten zu beidem: [einheit-01-bestueckung.md](../docs/bringup/einheit-01-bestueckung.md).

## Weitere Unterlagen

- Pinbelegung aus Sicht der Firmware: [Board `sensoreinheit_rev15`](../firmware/sensor/boards/hm/sensoreinheit_rev15/README.md)
- Inbetriebnahme einer neuen Platine: [Bring-Up-Firmware](../firmware/bringup/README.md)
