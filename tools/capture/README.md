# Mitschnitt mit der Bring-Up-Firmware

`capture.py` holt einen Mitschnitt von `bu cap run` / `bu cap out` über die Konsole des XIAO und rechnet in Strom um. Vorgehen und Skalierung: `docs/bringup/BRINGUP-FIRMWARE-PLAN.md` Abschnitt 11.

```
pip install pyserial matplotlib
python capture.py run --port COM11 --ms 2000 --out wasserkocher
python capture.py run --port COM11 --ms 3000 --mask 0x01 --trig-ma 300 --out led_lampe
python capture.py parse putty.log --out led_lampe --cal 0=1.012
pytest tests
```

Die serielle Konsole muss frei sein (PuTTY/Terminal vorher schließen).

`--out` ist der Name ohne Endung, Punkte darin sind erlaubt (`--out lampe_0.5A` ergibt `lampe_0.5A.csv`, `.json` und `.png`). Vorhandene Mitschnitte werden nicht überschrieben: der nächste mit demselben Namen heißt `lampe_0.5A_2`; der tatsächliche Name steht in der letzten Zeile der Ausgabe.

## Auswertung

`analyse.py` rechnet aus den CSV-Dateien die Kennwerte (braucht `numpy`):

```
python analyse.py datei wasserkocher_steady.csv wasserkocher_ein.csv --md auswertung.md
python analyse.py lin lin_N1.csv:1 lin_N2.csv:2 lin_N4.csv:4 --ch CH0 --ref CH1
```

- `datei`: je Kanal Gleichanteil, Effektivwert, Grundschwingung, Frequenz, Spitze, Scheitelfaktor, THD bis H20, 20-ms-Effektivwerte; bei mehreren Kanälen Verhältnis und Phase gegen den ersten Kanal; bei ausgelösten Mitschnitten das Einschalten (Spitze in den ersten 100 ms, ab wann innerhalb 1 % des Endwerts). Ausgelöste Mitschnitte werden für die Kennwerte erst ab `--skip` (Standard 0,5 s) ausgewertet.
- `lin`: Linearität über Windungen. Der Kanal `--ch` sieht den Leiter N-mal, der Bezugskanal `--ref` einmal am selben Leiter; so kürzt sich eine Änderung der Last zwischen den Dateien heraus. Ohne Zangenwert prüft das nur die Linearität, nicht den absoluten Maßstab.
