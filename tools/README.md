# Werkzeuge

Mitschnitt über USB, Plotten, Referenz-Detektor in Python, Prüfstand-Skripte.

`detector/detector_ref.py`: Referenzdetektor für Schaltereignisse, liest Mitschnitte von `capture/capture.py` und gibt die gefundenen Events als Tabelle, JSON oder Bild aus. Aus Kopfzeile und Korrekturfaktoren in der JSON-Datei neben der CSV rechnet er die Rohwerte zurück und meldet so auch Übersteuerung. Die Firmware rechnet denselben Algorithmus in `firmware/sensor/src/det/det_core.c`; `detector/tests/test_c_vs_ref.py` vergleicht beide mit nachgebildeten Lasten (`synth.py`). Tests: `python -m pytest tools/detector` (braucht numpy und einen C-Compiler).

`unit_sim.py`: Einheiten-Simulator für Ende-zu-Ende-Tests gegen `nilm ingest`/`nilm timed`, siehe `pi/README.md`. Er bildet nach: Verluste, Neustarts, Ringüberlauf, Uhrdrift, Zeitabgleich wie `firmware/sensor/src/tsync/tsync.c`, Abholen der Konfiguration (`GET c`), kleinere Pakete nach `op.max_payload` und die Aufträge in der Quittung (Status senden, Zeitabgleich jetzt). Andere Konfigurationswerte speichert er nur. Läuft kein `nilm timed`, `--sync-every 0` angeben, sonst hält alle 10 s eine Serie ohne Antwort den Lauf auf. Die Tests stehen in `pi/tests/test_e2e.py`.
