# Werkzeuge

| Werkzeug | Wofür |
|---|---|
| [`capture/`](capture/README.md) | Rohdaten der Einheit über USB aufzeichnen und Kennwerte berechnen |
| `detector/detector_ref.py` | Schaltereignisse in einem Mitschnitt finden (Referenz für die Firmware) |
| `unit_sim.py` | Sensoreinheiten simulieren, um die Pi-Software ohne Hardware zu testen |
| `meshtest/` | Funk- und Zeitabgleichstest mit der Firmware `firmware/meshtest/` |

## Referenzdetektor

```
python detector/detector_ref.py wasserkocher.csv --json events.json --plot events.png
python -m pytest detector          # braucht numpy und einen C-Compiler
```

Eingabe ist eine CSV von `capture.py`; die JSON-Datei gleichen Namens muss danebenliegen. Aus Kopfzeile und Korrekturfaktoren darin rechnet das Skript die Rohwerte zurück und meldet so auch Übersteuerung. Die Events erscheinen als Tabelle, auf Wunsch zusätzlich als JSON oder Bild (`--plot` braucht matplotlib).

Die Firmware rechnet denselben Algorithmus in `firmware/sensor/src/det/det_core.c`. `detector/tests/test_c_vs_ref.py` vergleicht beide mit künstlichen Lasten aus `synth.py`.

## Einheiten-Simulator

Aufruf und Zusammenspiel mit den Pi-Diensten: [pi/README.md](../pi/README.md#ausprobieren-ohne-hardware). Automatisch läuft er in `pi/tests/test_e2e.py`.

- **Nachgebildet:** Paketverluste, Neustarts, Ringüberlauf, Uhrdrift, Zeitabgleich wie in `firmware/sensor/src/tsync/tsync.c`, Abholen der Konfiguration (`GET c`), kleinere Pakete nach `op.max_payload` und die Aufträge in der Quittung (Status senden, Zeitabgleich jetzt).
- **Nicht nachgebildet:** die Wirkung der übrigen Konfigurationswerte; sie werden nur gespeichert.
- Läuft kein `nilm timed`, `--sync-every 0` angeben. Sonst hält alle 10 s ein unbeantworteter Zeitabgleich den Lauf auf.

## Mesh-Test

Skripte zur Testfirmware [`firmware/meshtest/`](../firmware/meshtest/README.md). Aufruf und Voraussetzungen stehen im Kopf jeder Datei.

| Datei | Läuft auf | Aufgabe |
|---|---|---|
| `pi_otbr_start.sh` | Pi | OTBR auf das Funkmodul einstellen und starten |
| `mt_server.py`, `pi_run.sh` | Pi | Gegenstelle der Testknoten, schreibt CSV; `pi_run.sh` startet sie neu |
| `mt_analyze.py`, `mt_range.py` | Pi oder PC | Messlauf bzw. Reichweitentest auswerten |
| `phase.ps1`, `rejoin.ps1` | PC | ganzer Messlauf bzw. Ausfalltest; vorher `lokal.ps1` nach `lokal.ps1.example` anlegen |
| `sercmd.py`, `uplink_log.py` | PC | Shell-Kommandos an einen Knoten schicken, Empfangspegel des Routers aufzeichnen |
