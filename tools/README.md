# Werkzeuge

Mitschnitt über USB, Plotten, Referenz-Detektor in Python, Prüfstand-Skripte.

`detector/detector_ref.py`: Referenzdetektor für Schaltereignisse, liest Mitschnitte von `capture/capture.py` und gibt die gefundenen Events als Tabelle, JSON oder Bild aus. Die Firmware rechnet denselben Algorithmus in `firmware/sensor/src/det/det_core.c`; `detector/tests/test_c_vs_ref.py` vergleicht beide mit nachgebildeten Lasten (`synth.py`). Tests: `python -m pytest tools/detector` (braucht numpy und einen C-Compiler).

`unit_sim.py`: Einheiten-Simulator für Ende-zu-Ende-Tests gegen `nilm ingest`/`nilm timed` (Verluste, Neustarts, Ringüberlauf, Drift), siehe `pi/README.md`.
