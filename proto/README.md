# Protokoll

Pakete Sensoreinheit → Pi (E11: festes Binärformat mit Versionsbyte für Messdaten, CBOR nur für die Konfiguration) und Testvektoren. Die genaue Beschreibung Byte für Byte steht in [`FORMAT.md`](FORMAT.md).

| Inhalt | Ort |
|---|---|
| Format, Prüfregeln, Festlegungen | `FORMAT.md` |
| Testvektoren (`<name>.hex` + `<name>.json`) | `vectors/` |
| Erzeuger der Vektoren (unabhängig von beiden Codecs) | `vectors/gen_vectors.py` |
| C-Codec der Einheit | `firmware/sensor/include/proto/nilm_proto.h`, `firmware/sensor/src/net/nilm_proto*.c` |
| Python-Codec des Pi | `pi/nilm/proto.py` |

Die C-Tests (`firmware/sensor/tests/proto`) und die Python-Tests (`pi/tests/test_proto.py`) lesen dieselben Vektordateien. Eine Formatänderung heißt: `FORMAT.md`, `gen_vectors.py`, beide Codecs und die Vektoren in einem Commit ändern (AGENTS.md §3).

```
python3 proto/vectors/gen_vectors.py --check                   # Vektoren aktuell?
cd pi && pytest tests/test_proto.py                             # Python
make -C firmware/sensor/tests/proto -f Makefile.host           # C mit gcc, ohne Zephyr
west build -b native_sim/native/64 distributed-nilm-sensor/firmware/sensor/tests/proto -t run   # ztest
```
