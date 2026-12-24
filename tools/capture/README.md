# Mitschnitt über USB

`capture.py` löst auf der Einheit einen Mitschnitt aus, liest ihn über die serielle Konsole und rechnet ihn in Strom um. `analyse.py` berechnet daraus Kennwerte. Vorgehen und Skalierung: [BRINGUP-FIRMWARE-PLAN.md](../../docs/bringup/BRINGUP-FIRMWARE-PLAN.md), Abschnitt 11.

```
pip install pyserial matplotlib numpy
```

## Aufzeichnen

Vorher PuTTY oder ein anderes Terminal schließen, der COM-Port muss frei sein.

```
# 2 s, alle Kanäle
python capture.py run --port COM11 --ms 2000 --out wasserkocher
# 3 s, nur Kanal 0, Start beim Einschalten (Strom über 300 mA)
python capture.py run --port COM11 --ms 3000 --mask 0x01 --trig-ma 300 --out led_lampe
# gespeicherte Konsolenausgabe umrechnen, Kanal 0 mit Korrekturfaktor
python capture.py parse putty.log --out led_lampe --cal 0=1.012
```

| Firmware auf der Einheit | Option |
|---|---|
| `bringup` | keine (`--prefix "bu cap"` ist Standard) |
| `sensor`, Labor-Build | `--prefix cap` |
| `acqtest` | `--prefix acq` |

Ergebnis sind `<name>.csv`, `.json` und `.png`. `--out` ist der Name ohne Endung, Punkte darin sind erlaubt (`lampe_0.5A`). Vorhandenes wird nie überschrieben: Der nächste Mitschnitt heißt `<name>_2`, der tatsächliche Name steht in der letzten Zeile der Ausgabe.

## Auswerten

**Kennwerte je Kanal** (`datei`):

```
python analyse.py --md auswertung.md datei wasserkocher_steady.csv wasserkocher_ein.csv
```

- Immer: Gleichanteil, Effektivwert (auch je 20 ms), Grundschwingung, Frequenz, Spitze, Scheitelfaktor, THD bis zur 20. Harmonischen.
- Bei mehreren Kanälen: Verhältnis und Phase gegen den ersten Kanal.
- Bei ausgelösten Mitschnitten: Spitze in den ersten 100 ms und ab wann der Strom innerhalb 1 % des Endwerts bleibt. Die übrigen Kennwerte beginnen dort erst nach `--skip` (Standard 0,5 s).

**Linearität über Windungen** (`lin`), Zahl hinter dem Doppelpunkt = Durchgänge N:

```
python analyse.py lin lin_N1.csv:1 lin_N2.csv:2 lin_N4.csv:4 --ch CH0 --ref CH1
```

`--ch` sieht den Leiter N-mal, `--ref` einmal am selben Leiter. So kürzt sich eine Laständerung zwischen den Dateien heraus. Ohne Vergleichsmessung mit einer Stromzange zeigt das nur die Linearität, nicht den absoluten Maßstab.

Tests: `pytest tests`
