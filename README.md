# distributed-nilm-sensor

Dezentrales Strommesssystem zur Erfassung von Einschalt-Transienten für die zentrale Last-Disaggregation (Bachelorarbeit).

Batteriebetriebene Sensoreinheiten (XIAO nRF54LM20A, ADS131M08, bis zu 8 Split-Core-Stromwandler) erfassen in Unterverteilungen Ein- und Ausschaltvorgänge mit Zeitstempeln (< 100 ms), puffern sie und senden sie über Thread an eine zentrale Empfangseinheit (Raspberry Pi mit OpenThread Border Router). Dort werden sie in einer Datenbank mit der Messung am Hauptverteiler korreliert.

## Aufbau

```
hardware/   KiCad-Projekt und Fertigungsdaten der Sensoreinheit
firmware/   west.yml (NCS-Version), sensor/ (Zephyr-Anwendung + Board-Definition), rcp/ (Dongle)
pi/         Python-Paket der Empfangseinheit (Ingest, Zeitabgleich, Datenbank)
proto/      Protokollbeschreibung und Testvektoren für C und Python
tools/      Mitschnitt, Plotten, Referenz-Detektor, Prüfstand-Skripte
docs/       Dokumentation
```

Einrichtung der Firmware-Umgebung: [firmware/README.md](firmware/README.md).

## Lizenz

MIT, siehe [LICENSE](LICENSE). Die Board-Definition unter `firmware/sensor/boards/` ist von den Zephyr-Dateien für das Seeed XIAO nRF54LM20A abgeleitet und steht wie diese unter Apache-2.0 (SPDX-Kennung in den Dateien).
