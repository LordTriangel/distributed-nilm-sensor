# showcase: Sensoreinheit als Messzange

Eigenständige Vorführ-Firmware: ein SCT-013 am Eingang CH1, das OLED und die zwei Tasten machen aus der Sensoreinheit eine Messzange. Sie zeigt Strom, Wellenform, Oberwellen und Netzfrequenz, meldet jeden Schaltvorgang mit Sprunghöhe und erkennt Geräte wieder, die man ihr einmal gezeigt hat. Kein Funk, kein Pi, keine Zugangsdaten.

![Neun Seiten der Anzeige](bilder.png)

**Vorsicht:** Die Zange nur um einen einzelnen, isolierten Leiter legen (z. B. mit einem Adapter mit herausgeführter Ader). Um das ganze Kabel gelegt heben sich Hin- und Rückstrom auf, die Anzeige bleibt bei null.

**Genauigkeit:** Einheit 01 ist nicht gegen eine Zange kalibriert, die Ströme sind bis dahin aus Nennwerten gerechnet [Schätzung]; Korrektur über `CONFIG_SHOW_CAL_PPM`. Die Spannung wird nicht gemessen: Leistung, Energie und Kosten sind Scheinwerte mit angenommenen 230 V und 35 ct/kWh, die echten liegen darunter oder gleich.

## Bedienung

| Taste | kurz | lang (0,6 s) |
|---|---|---|
| NEXT | nächste Seite | vorige Seite |
| OK | siehe Tabelle | siehe Tabelle |
| beide zusammen | ausprobieren | 3 s: ausschalten, OK schaltet wieder ein |
| Taster auf dem XIAO | NEXT, ab 0,4 s OK | ab 1,3 s OK lang |

| Seite | zeigt | OK | OK lang |
|---|---|---|---|
| ZANGE | Effektivwert, Min, Max, Scheitelfaktor, Frequenz | Werte halten | Nullpunkt setzen/löschen |
| WELLENFORM | zwei Netzperioden | halten | Grundschwingung einblenden |
| OBERWELLEN | Harmonische 1 bis 15, THD | linear/dB | – |
| EREIGNIS | Sprung, Spitze, Dauer, Bild | ältere | Gerät lernen: NEXT wählt den Namen, OK speichert |
| GERÄTE | gelernte Geräte, an/aus, Laufzeit | auswählen | vergessen |
| VERLAUF | Strom über der Zeit mit Schaltmarken | 2/15/60 min | – |
| NETZ | Netzfrequenz, aus dem Strom gemessen | – | – |
| LEISTUNG | Scheinleistung, Energie, Kosten | – | Zähler auf null |
| KANÄLE | alle acht Eingänge | nächster Kanal | stärkster Kanal |
| AKKU | Ladestand (geschätzt), Spannung, Ernte, Temperatur | Helligkeit | Vorführung mit nachgebildeten Lasten |

Jeder Schaltvorgang blendet auf jeder Seite kurz eine Meldung ein, OK öffnet das Ereignis dazu. Die LED blitzt grün beim Einschalten, blau beim Ausschalten, rot bei Übersteuerung. Ohne Taste und Ereignis geht die Anzeige nach 5 min aus.

Bleibt die Anzeige dunkel, zeigt `i` im Terminal, ob das OLED auf dem I2C-Bus antwortet. J3 führt GND, VCC, SCL, SDA (Pin 1 bis 4); Module mit vertauschtem GND und VCC passen nicht.

Startet der Analogteil nicht (ohne Ernte braucht der LTC3331 die Anlaufhilfe, siehe [`docs/bringup/`](../../docs/bringup/einheit-01-protokoll.md)), bietet die Anzeige die Vorführung an und versucht es alle 5 s erneut.

## Bauen und Flashen

Aus `C:\nilm` in der Toolchain-Shell ([Einrichtung](../README.md#einmalige-einrichtung-windows)):

```
west build -b sensoreinheit_rev15/nrf54lm20a/cpuapp distributed-nilm-sensor/firmware/showcase -d build/showcase
west flash -d build/showcase --openocd C:/nordic/openocd/xpack-openocd-0.12.0-7/bin/openocd.exe
```

Die Firmware ersetzt das vorhandene Programm. Gespeichert wird nur `show/state` (Kanal, Geräte), die Konfiguration der Hauptfirmware bleibt unberührt.

Einstellungen (`Kconfig`): Kanal, Kalibrierung, Netzspannung, Strompreis, Abschaltzeit, `CONFIG_SHOW_OLED_COL=2` für Module mit SH1106, `CONFIG_SHOW_OLED_FLIP=y` für ein gedrehtes Display.

## Ohne Display und ohne Einheit

- **Terminal** (COM-Port des XIAO, 115200 Baud): `m` spiegelt das Bild in Blindenschrift-Zeichen, `n`/`b`/`o`/`l`/`x` sind NEXT, zurück, OK, OK lang, beide; `i` gibt den Zustand aus (Rahmenfehler, Rechenzeit, Akku, OLED).
- **Bildschirmfotos** der laufenden Einheit: `python sim/shot.py COM11 <ordner> "s n..s"` (`s` = Foto, `.` = kurz warten).
- **Simulator im Browser** mit demselben C-Code: `python sim/web/build.py messzange.html` (braucht clang und wasm-ld), Datei öffnen.
- **Alle Bilder am PC zeichnen**: `python sim/render.py <ordner>` (braucht gcc oder clang).

## Aufbau

`src/core/` ist reines C ohne Zephyr und läuft auf der Einheit, in den Tests und im Simulator. `src/` bindet es an die Hardware an.

| Datei | Aufgabe |
|---|---|
| `core/meter` | Effektivwert, Harmonische, Frequenz, Ereignisse; nutzt den Detektor `sensor/src/det/det_core.c` |
| `core/sig` | Fingerabdruck eines Geräts, Wiedererkennung |
| `core/app`, `core/pages`, `core/keys` | Bedienung, Seiten, Tasten |
| `core/gfx`, `core/fonts` | Zeichnen, Schriften (erzeugt von `sim/gen_fonts.py`, Lizenz in `LICENSE-spleen`) |
| `core/demo` | nachgebildete Lasten |
| `main`, `oled`, `mirror`, `power`, `persist` | Messthread, Anzeige, Terminal, Akku und LED, Speicher |

**Wiedererkennung:** Beim Schalten wird die Änderung des Stroms in Grundschwingung und Harmonische 3 bis 11 zerlegt und auf Größe und Winkel der Grundschwingung bezogen. So bleibt übrig, was das geschaltete Gerät allein zieht, unabhängig davon, was sonst läuft und wie herum die Zange liegt. Ab 50 % Ähnlichkeit gilt ein Gerät als erkannt. Ein kleines Gerät (rund 50 mA Grundschwingung) neben einem Verbraucher ab etwa 4 A geht unter, die Ereignisschwelle liegt bei 2 % des Stroms.

**Test:** `west twister -T distributed-nilm-sensor/firmware/showcase/tests -p native_sim` (Linux ohne 32-bit-Bibliotheken: `-p native_sim/native/64`).
