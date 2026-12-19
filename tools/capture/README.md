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
