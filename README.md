# distributed-nilm-sensor

Dezentrales Strommesssystem zur Erfassung von Einschalt-Transienten: Batteriebetriebene Sensoreinheiten messen in Unterverteilungen eines Gebäudes, wann welcher Verbraucher ein- und ausschaltet, und melden das per Funk an einen Raspberry Pi. Dort lassen sich die Ereignisse mit der Messung am Hauptverteiler vergleichen, um Geräte an ihrem Einschaltverhalten zu erkennen (NILM, zentrale Last-Disaggregation). Das Projekt entsteht als Bachelorarbeit.

```mermaid
flowchart LR
  CT["bis zu 8 Stromwandler<br/>(Split-Core, ohne Eingriff)"] --> SE["Sensoreinheit<br/>XIAO nRF54LM20A + ADS131M08<br/>erkennt und puffert Ereignisse"]
  SE -- "Thread-Funk" --> PI["Empfangseinheit<br/>Raspberry Pi 5 mit OpenThread Border Router<br/>Zeitabgleich, Datenbank"]
  PI --> EX["Auswertung<br/>CSV / Parquet"]
```

Ziele: Zeitfehler unter 100 ms, mehrere Wochen Akkubetrieb, keine Änderung an der Hausinstallation.

**Stand:** Die Messkette einer Einheit ist mit der Bring-Up-Firmware auf der Platine geprüft. Hauptfirmware und Pi-Software sind geschrieben und am Rechner getestet, aber noch nicht auf der Hardware gelaufen. Einzelheiten: [docs/UMSETZUNGSSTAND.md](docs/UMSETZUNGSSTAND.md).

## Wo finde ich was?

| Ordner | Inhalt | Einstieg |
|---|---|---|
| `firmware/` | Programme der Sensoreinheit und des Funkmoduls am Pi | [Umgebung einrichten, bauen, flashen](firmware/README.md) |
| `pi/` | Python-Paket `nilm` der Empfangseinheit | [Installieren und bedienen](pi/README.md) |
| `proto/` | Datenformat zwischen Einheit und Pi, Testvektoren | [Überblick](proto/README.md) |
| `tools/` | Mitschnitt, Referenzdetektor, Simulator, Funktest | [Welches Werkzeug wofür](tools/README.md) |
| `hardware/` | Platine der Sensoreinheit | [Stand der Unterlagen](hardware/README.md) |
| `docs/` | Umsetzungsstand, Inbetriebnahme und Messungen | [Übersicht](docs/README.md) |

Ohne Hardware ausprobieren: [Pi-Software mit simulierter Einheit](pi/README.md#ausprobieren-ohne-hardware).

In allen Dokumenten bedeutet **[belegt]** mit Quelle nachgewiesen, **[Schätzung]** gerechnet oder angenommen, **[prüfen]** noch ungeprüft und **[Festlegung]** eine eigene Entscheidung.

## Lizenz

MIT, siehe [LICENSE](LICENSE). Ausnahme: Die Board-Definition unter `firmware/sensor/boards/` ist von den Zephyr-Dateien für das Seeed XIAO nRF54LM20A abgeleitet und steht wie diese unter Apache-2.0 (SPDX-Kennung in den Dateien).
