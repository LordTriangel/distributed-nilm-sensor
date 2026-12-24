# Protokoll zwischen Sensoreinheit und Pi

Die Einheit sendet Ereignisse, Effektivwerte, Rohdaten und Status in einem festen Binärformat mit Versionsbyte, der Pi quittiert jedes Paket. Nur die Konfiguration (Pi → Einheit) ist in CBOR kodiert. Byte für Byte beschrieben ist alles in [FORMAT.md](FORMAT.md).

| Inhalt | Ort |
|---|---|
| Format, Prüfregeln, Festlegungen | [`FORMAT.md`](FORMAT.md) |
| Testvektoren: Beispielpakete (`<name>.hex`) mit erwartetem Inhalt (`<name>.json`) | `vectors/` |
| Erzeuger der Vektoren, unabhängig von beiden Codecs | `vectors/gen_vectors.py` |
| Codec der Einheit (C) | `firmware/sensor/include/proto/nilm_proto.h`, `firmware/sensor/src/net/nilm_proto*.c` |
| Codec des Pi (Python) | `pi/nilm/proto.py` |

## Format ändern

Die C-Tests (`firmware/sensor/tests/proto`) und die Python-Tests (`pi/tests/test_proto.py`) lesen dieselben Vektoren, damit beide Seiten nicht auseinanderlaufen. Deshalb gehören in **einen** Commit: `FORMAT.md`, `gen_vectors.py`, beide Codecs und die neu erzeugten Vektoren.

Aus dem Hauptordner des Repositorys:

```
python3 proto/vectors/gen_vectors.py                   # Vektoren neu schreiben
python3 proto/vectors/gen_vectors.py --check           # nur prüfen, ob sie aktuell sind
(cd pi && pytest tests/test_proto.py)                  # Python-Codec
make -C firmware/sensor/tests/proto -f Makefile.host   # C-Codec mit gcc, ohne Zephyr
```

Den C-Codec mit Zephyr testen, aus dem Workspace-Ordner darüber:

```
west build -b native_sim/native/64 distributed-nilm-sensor/firmware/sensor/tests/proto -t run
```
