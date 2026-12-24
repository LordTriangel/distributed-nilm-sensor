# acqtest: Erfassung ohne CPU testen (T-ACQ-0)

**Frage:** Kann die Hardware des nRF54LM20A die Abtastwerte des ADC allein in den Speicher holen, ohne dass die CPU bei jedem Wert aufwacht? Das spart Strom und heißt im Projekt „Stufe B“. Dieses kleine Programm baut die Kette auf, lässt sie bis zu 20 s laufen und zählt jeden Fehler. In `firmware/sensor/src/acq/` kommt nur die Variante, die hier besteht.

**Stand 20.12.2026: gebaut, nicht auf der Hardware gelaufen.** Erwartete Werte sind bis zur ersten Messung [Schätzung] oder [prüfen]. „Plan“ meint den Softwareplan im privaten Repo (`software/SOFTWARE-UMSETZUNGSPLAN.md`, der Test steht in 4.4).

Beschädigen kann das Programm nichts: Es schreibt weder Flash noch UICR, ändert keine Spannungen (der nPM1300 wird nicht angesprochen) und treibt nur die Pins, die auch die Bring-Up-Firmware treibt (SCLK, MOSI, CS, SYNC/RESET, MCU_CLK_EN). Ein hängender Lauf endet nach der Zeitüberschreitung in `chain_run` oder mit Reset.

## Bauen und Flashen

Aus `C:\nilm` in der Toolchain-Shell ([Einrichtung](../README.md#einmalige-einrichtung-windows)):

```
west build -b sensoreinheit_rev15/nrf54lm20a/cpuapp distributed-nilm-sensor/firmware/acqtest -d build/acqtest
west flash -d build/acqtest --openocd C:/nordic/openocd/xpack-openocd-0.12.0-7/bin/openocd.exe
```

Konsole: COM-Port des XIAO, 115200 Baud. Beim Start erscheint `T-ACQ-0 bereit: f_DATA 4000000 mHz, N_BLOCK 80, Block 20000 us`.

Modultest ohne Hardware: `west twister -T distributed-nilm-sensor/firmware/acqtest/tests -p native_sim` (Linux ohne 32-bit-Bibliotheken: `-p native_sim/native/64`).

## Ablauf an Einheit 01

### 1. Vorbereiten

Akku an J1, USB am XIAO, Analogteil per Brücke C21 → C20 angelassen (Plan 4.9). Kontrolle: `acq probe` → `ACQ PROBE OK id=0x2801`. Ohne Analogteil erscheint `kein DRDY`; dann gleich für T-ROB-5 a notieren, was `acq probe` zeigt.

Logikanalysator mit 3,3-V-Logik, Masse an GND, Trigger auf fallende Flanke CS, Vorlauf 10 µs:

| Kanal | Signal | Messpunkt |
|---|---|---|
| CH0 | `ADC_CS_N` | TP12 |
| CH1 | `ADC_DRDY_N` | TP13 |
| CH2 | SCLK | R1 (oder XIAO D8) |
| CH3 (optional) | MISO | R2 |

Abtastrate: Für das Rahmenbild reichen 24 MS/s bei SCLK 2 MHz. Für **t_d(CSSC) ≥ 16 ns** (CS-Flanke bis erste SCLK-Flanke, SBAS950B 6.6) braucht es ≥ 200 MS/s oder ein Oszilloskop. Mit einem langsamen Analysator nur prüfen, dass CS vor der ersten SCLK-Flanke fällt, und die CRC-Zähler als indirekten Beleg nehmen.

### 2. Läufe

Je Zeile `acq run 10000`, wenn nichts anderes dasteht. Die Ausgabe vollständig ins Protokoll kopieren.

| # | Einstellungen | Worauf achten |
|---|---|---|
| 1 | `acq cs 1`, `acq sclk 2`, `acq errata on`, `acq anchor a1`, `acq mode ring` | Referenzlauf, `VERDICT ok`. Am Analysator: je DRDY ein CS-Puls und 240 SCLK-Takte (30 Byte), CS geht nach dem letzten Takt hoch, SCLK in Ruhe low (CPOL 0). t_d(CSSC) messen und notieren |
| 2 | wie 1, `acq mode lin`, `acq run 3000` | Listenmodus ohne Zeigereingriff: `crc=0`, `PTR seen = exp`. `acq out` bzw. `capture.py` liest die Daten |
| 3 | wie 1, `acq errata off` | Unterschied zu 1? (Plan: 40 000 Rahmen mit und ohne prüfen) |
| 4 | wie 1, `acq cs 2`; danach noch einmal mit `acq errata off` | CS bleibt während des Laufs low, `rx_crc=0` |
| 5 | wie 1, `acq anchor a2` | Messgröße (c): Anteil gültiger A1-Anker = 1 − `grtc_busy`/`blocks`, dazu `A2D`, `LATJ`, `FIT`. Strom (USB-Leistungsmesser) a1 gegen a2 notieren, soweit sichtbar |
| 6 | wie 1, `acq sclk 4`, danach `acq sclk 8` | Signalintegrität über R1/R2 (33 Ω): `crc=0`, Flanken bei 8 MHz am Analysator ansehen. Bei CRC-Fehlern `acq rxdelay 0` bis `3` probieren und notieren |
| 7 | bessere CS-Variante mit 8 MHz, `acq run 20000` | Langlauf über 1000 Blöcke (Höchstwert `CONFIG_ACQTEST_MAX_BLOCKS`) |

Mitschnitt mit dem Werkzeug, z. B. nach Lauf 1 mit Strom durch Wandler an CH0 bis CH2:

```
python tools/capture/capture.py run --port COM11 --prefix acq --ms 4000 --mask 0x07 --out acqtest_cs1_2mhz
```

`--prefix acq` schickt `acq run …` und `acq out` statt `bu cap run/out`. Die Kopfzeile meldet `missed = drdy − end` und `fdata_mhz`.

### 3. Bewertung

**Bestanden** (Plan 10.3) sind 40 000 Rahmen ohne Verlust: `missed`, `cnt_mismatch`, `late` und `crc` sind 0.

- **CS-Variante:** B-CS1, wenn t_d(CSSC) ≥ 16 ns und die Läufe 1 und 6 fehlerfrei sind, sonst B-CS2 (Lauf 4).
- **Anker:** in der gewählten Variante 100 % gültig (a1: `grtc_busy = 0`). Für a2 die Streuung von `FIT` notieren.

| Abweichung | Bedeutung und nächster Schritt |
|---|---|
| `PTR seen ≠ exp`, aber `crc = 0` und `late = 0` | Zeiger rückt anders weiter als angenommen, z. B. schon bei START. Unkritisch, im Protokoll vermerken |
| `crc > 0` nur bei 8 MHz | Signalintegrität: RXDELAY prüfen, sonst 4 MHz |
| `late > 0` oder `isr_double > 0` | Interrupt kommt zu spät für die Zeigerrücksetzung: Rückfallebene B2 (Plan 4.4) |
| `cnt_mismatch > 0` oder `missed > 0` | DRDY ohne Transfer (SPIM noch beschäftigt oder START verloren): Bild am Analysator ansehen |
| `regmap > 0` | STATUS.REG_MAP bleibt nach dem Lesen von REGMAP_CRC gesetzt: Bedeutung gegen SBAS950B 8.6 prüfen (Modul `adc` liest REGMAP_CRC nach jeder Registeränderung neu) |
| `grtc_busy > 0` bei a1 | SYSCOUNTER schläft trotz Anforderung: Die Kette braucht A2 |

## Shell

| Kommando | Wirkung |
|---|---|
| `acq probe` | ADC über den Pin zurücksetzen und prüfen, ob er da ist (DRDY, ID). Der Reset löscht das Eingangs-CRC eines Laufs mit `acq cs 2` |
| `acq run <ms> [maske]` | Lauf; Maske = gespeicherte Kanäle (Standard 0x07). Argumente wie `bu cap run`, eine Auslösung gibt es nicht (mA muss 0 sein) |
| `acq info` | Ergebnis des letzten Laufs noch einmal |
| `acq out` | Mitschnitt im Format von `bu cap out` |
| `acq hist a1\|a2\|lat\|fit` | Histogramm in 1-µs-Klassen (nur besetzte) |
| `acq blocks [ab] [anzahl]` | Blockprotokoll: Anker A1 und A2 in µs, Kennungen |
| **Einstellungen** | |
| `acq cfg` | Einstellungen zeigen |
| `acq cs 1\|2` | B-CS1: CS je Rahmen über GPIOTE / B-CS2: CS dauerhaft low, `RX_CRC_EN` an |
| `acq mode ring\|lin` | DMA-Ring mit Zeigerrücksetzung / linear |
| `acq anchor a1\|a2` | a1: SYSCOUNTER wach halten (`nrfx_grtc_active_request_set(true)`) / a2: nicht. Erfasst werden immer beide Anker |
| `acq sclk 2\|4\|8` | SCLK in MHz während der Kette (Konfiguration immer mit 2 MHz) |
| `acq errata on\|off` | Register SPIM23+0xC80 = 0x82 während des Laufs (nRF54L Errata 55/69, wie `nrfx_spim.c`) |
| `acq rxdelay 0..7` | SPIM `IFTIMING.RXDELAY` (Reset-Wert für SPIM23: 1) |

### Ausgabe von `acq run`

Eine Zeile je Gruppe, maschinenlesbar:

```
ACQ CFG cs=1 errata=on anchor=a1 sclk=2000000 mode=ring rxdelay=1 n_block=80 fdata_mhz=4000000 block_us=20000
ACQ CNT err=0 blocks=500 drdy=40000 end=40000 missed=0 frames=40000 stored=40000
ACQ CHK crc=0 rx_crc=0 reset=0 drdy_miss=0 regmap=0 clip=0
ACQ RT late=0 worker_late=0 queue_full=0 isr_double=0 cnt_mismatch=0 grtc_busy=0 grtc_err=0
ACQ PTR seen0=0x2000.... exp0=0x2000.... seen1=... exp1=...
ACQ A1D n=499 mean=-0.88 std=0.33 min=-1 max=0 under=0 over=0
ACQ A2D ...
ACQ LAT mean=... min=... max=... (A2 - A1 in us)
ACQ LATJ ...
ACQ FIT ...
ACQ VERDICT ok
CAP DONE frames=40000 trig=-1 crc=0 clip=0 missed=0
```

| Feld | Bedeutung | Soll |
|---|---|---|
| `VERDICT` | `ok` oder `FEHLER:` mit Liste (err, missed, crc/reset, late, irq, cnt, grtc_busy, grtc_err, a1_jitter). `grtc_busy` und `a1_jitter` zählen nur bei `acq anchor a1` | ok |
| **Vollständigkeit** | | |
| `blocks`, `drdy`, `end` | Blöcke (IRQs), DRDY-Flanken (TIMER_C), fertige Transfers (TIMER_D) | 10 s: 500, 40 000, 40 000 |
| `missed` | `drdy − end` | 0 (1 nur, wenn ein DRDY zwischen letztem END und Abschalten kam; dann Lauf wiederholen) |
| `cnt_mismatch` | Blöcke, in denen im IRQ `drdy − end > 1` war (DRDY ohne END) | 0 |
| **Inhalt der Rahmen** | | |
| `crc`, `rx_crc`, `reset` | Ausgangs-CRC falsch, STATUS.CRC_ERR, STATUS.RESET | 0 |
| `drdy_miss` | Statuswort meldet nicht alle Kanäle neu | 0 [prüfen: Bedeutung der DRDY-Bits bei NULL-Rahmen] |
| `regmap` | STATUS.REG_MAP | 0 [prüfen, siehe Bewertung] |
| **Rechtzeitigkeit** | | |
| `late` | Rahmen im Schutzblock. `ring`: Zeiger zu spät zurückgesetzt; `lin`: DRDY nach dem letzten Block zu spät abgeschaltet | 0 |
| `isr_double` | IRQ mehr als einen Block verspätet | 0 |
| `worker_late`, `queue_full` | Prüf-Thread zu langsam | 0 |
| `PTR seen/exp` | `DMA.RX.PTR` im IRQ nach Block 0 und 1 gegen die Erwartung „+30 Byte je Rahmen“, in beiden Modi; 0 = Block kam nicht | gleich [prüfen]; Abweichung ist ein HINWEIS, kein Fehler, solange CRC und `late` stimmen |
| **Zeitanker** (A1 aus der Hardware, A2 aus dem Interrupt) | | |
| `grtc_busy` | Blöcke ohne GRTC-Erfassung (`-EBUSY`) | a1: 0; a2: das ist Messgröße (c) |
| `grtc_err` | andere Fehler beim Lesen der GRTC-Erfassung | 0 |
| `A1D` | A1_j − A1_(j−1) − Blockdauer in µs | Mittel ≈ −0,9 (X1 −44 ppm gegen die GRTC, Bring-Up-Protokoll 3.4), Werte −1/0 [Schätzung] |
| `A2D` | dasselbe mit dem IRQ-Zeitstempel | Streuung einige µs ohne Funk [Schätzung] |
| `LAT` | A2 − A1 | ≈ Transferdauer + IRQ-Latenz: 2 MHz ≈ 125–145 µs, 8 MHz ≈ 35–55 µs [Schätzung] |
| `FIT` | Ausgleichsgerade über 50 A2-Werte minus A1 minus mittlere Latenz | Streuung ≤ 2 µs wäre gut genug für A2 [Schätzung] |

## Wie die Kette arbeitet

```
DRDY P3.07 (fallend) ─ GPIOTE20 IN ─ DPPI ─┬─► SPIM23 TASKS_START
                                           ├─► TIMER22 COUNT  (TIMER_A, Blockanker)
                                           ├─► TIMER24 COUNT  (TIMER_C, alle DRDY)
                                           └─► GPIOTE20 CLR CS (nur B-CS1)
SPIM23 EVENTS_END ──────────────── DPPI ───┬─► TIMER23 COUNT  (TIMER_B, Blockende -> IRQ)
                                           ├─► TIMER21 COUNT  (TIMER_D, alle END)
                                           └─► GPIOTE20 SET CS (nur B-CS1)
TIMER_A COMPARE0/1 (N., 2N. DRDY) ─ DPPI ──► GRTC CAPTURE      (Anker A1)
```

Der ADC meldet neue Werte über DRDY. Das startet ohne CPU die SPI-Übertragung, zählt mit und hält je Block die Zeit fest. Die CPU wacht nur am Blockende auf.

- **Block:** N = `ADC_N_BLOCK` Rahmen (`firmware/sensor/src/adc/adc_raster.h`), 80 bei 8,192 MHz/HR/OSR 1024.
- **DMA-Ring:** Block 0, Block 1, dahinter ein Schutzblock. Nach dem 2N. Rahmen setzt die CPU den Zeiger an den Anfang zurück; Frist bis zum nächsten DRDY ≈ 250 µs minus Transferdauer. Landet ein Rahmen im Schutzblock, war das zu spät (`late`).
- **Modus `lin`:** DMA schreibt linear in den großen Puffer (höchstens ≈ 3,2 s), ohne Zeigereingriff. So lässt sich der Listenmodus allein prüfen.
- **SPIM23:** Mode 1, RX-Listenmodus (`DMA.RX.LIST = ArrayList`, Zeiger rückt je Rahmen um 30 Byte weiter), `RXD.MAXCNT = 30`, `TXD.MAXCNT = 0` und `ORC = 0x00` (getaktete Nullen = Befehl NULL), **kein `PSEL.CSN`**. Bei B-CS2 sendet die Kette stattdessen einen festen NULL-Rahmen mit Eingangs-CRC.
- **Prüfung:** Ein Thread prüft jeden Rahmen (Ausgangs-CRC, Statusbits) und speichert im Ring-Modus die Kanäle der Maske für `acq out` (3 Kanäle passen für 10 s).
- **ADC-Start:** vorher gepollt über dieselbe SPIM23-Instanz mit CS als GPIO (Modul `adc` aus `firmware/sensor`, Startsequenz nach Plan 4.3, 2 MHz).
- **Ressourcen:** DPPI-Kanäle über `nrfx_gppi`, GPIOTE über `nrfx_gpiote_channel_alloc`, GRTC über `z_nrf_grtc_timer_chan_alloc`. TIMER21–24 sind im Devicetree aus und werden direkt über die HAL bedient. `spi23` schaltet das eigene Overlay ab, die Board-Definition bleibt unverändert.

## Offen [prüfen]

- Wortlaut von Errata 55 in der Errata-Liste des nRF54LM20A (nrfx wendet 55/69 für LM20A an [belegt, `nrf54l_erratas.h`]).
- Schaltet die nRF54L-SPIM im Listenmodus den Zeiger nach END oder bei START weiter? (Lauf 2)
- Erstes Statuswort nach dem SYNC-Puls direkt vor dem Kettenstart: Die ersten Rahmen sind Einschwingen des Sinc3 (Plan 4.4: Block 1 verwerfen), CRC ist trotzdem gültig.
