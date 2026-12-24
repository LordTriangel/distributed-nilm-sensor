# meshtest: Funk und Zeitabgleich prüfen

Testknoten für das Thread-Netz. Er sendet simulierte Schaltereignisse und regelmäßige Herzschläge an den Pi und gleicht seine Uhr ab. So lassen sich Paketverlust, Reichweite, Ausfallzeiten und Zeitfehler messen, ohne dass die Hauptfirmware läuft. Das Paketformat ist ein eigenes Testformat, nicht `proto/FORMAT.md`.

Bisherige Ergebnisse: Mesh-Test vom 16.11.2026 in [UMSETZUNGSSTAND.md](../../docs/UMSETZUNGSSTAND.md), [Driftmessung an Einheit 01](../../docs/bringup/einheit-01-drift-2026-12-23.md). Gegenstelle und Auswertung: [`tools/meshtest/`](../../tools/README.md#mesh-test).

## Bauen

Aus `C:\nilm` in der Toolchain-Shell ([Einrichtung](../README.md#einmalige-einrichtung-windows)). Die Aufrufe sind aus Boardnamen und Dateien abgeleitet [prüfen]:

```
# Sensoreinheit bzw. XIAO, Kennung 1
west build -b sensoreinheit_rev15/nrf54lm20a/cpuapp distributed-nilm-sensor/firmware/meshtest -d build/meshtest

# nice!nano, Kennung 2 (flashen: UF2-Datei auf das USB-Laufwerk des Bootloaders kopieren)
west build -b promicro_nrf52840/nrf52840/uf2 distributed-nilm-sensor/firmware/meshtest -d build/meshtest_nano
```

Für den Reichweitentest mit OLED am XIAO `-- -DEXTRA_CONF_FILE=oled.conf -DEXTRA_DTC_OVERLAY_FILE=oled.overlay` anhängen (Kennung 3). Die Anzeige zeigt die Verbindung, ein Taster setzt Marker, nach denen `mt_range.py` auswertet.

## Bedienen

Shell über die Konsole, 115200 Baud. Das Netz wird mit den OpenThread-Kommandos `ot …` eingerichtet, der Test mit `mt …`:

| Kommando | Wirkung |
|---|---|
| `mt server <ipv6>` | Adresse des Pi |
| `mt stat` | Zustand, Einstellungen und Zähler |
| `mt sync` / `mt ev` | sofort eine Serie Zeitabgleich / ein Ereignis |
| `mt gen <min_ms> <max_ms>` | Ereignisse in zufälligem Abstand am Trigger-Pin erzeugen, `0 0` = aus; vorher `mt set pin 1` |
| `mt set <name> <wert>` | Einstellung ändern, siehe unten |
| `mt deny <eui64>\|off` | einen Nachbarn ignorieren, um einen anderen Parent zu erzwingen |
| `mt save` | Einstellungen dauerhaft speichern; ohne gelten sie bis zum Neustart |
| `mt reboot` | Neustart |

| Name für `mt set` | Bedeutung | Vorgabe |
|---|---|---|
| `hb` | Abstand der Herzschläge in ms, 0 = aus | 1000 |
| `syncperiod` | Abstand der Zeitabgleich-Serien in s, 0 = aus | 30 |
| `syncn`, `syncgap` | Anfragen je Serie, Abstand darin in ms | 8, 150 |
| `syncpoll` | Poll-Periode während der Serie in ms (nur schlafendes Endgerät), 0 = nicht ändern | 20 |
| `fastpoll` | Poll-Periode, solange eine Quittung aussteht, in ms (nur schlafendes Endgerät), 0 = nicht ändern | 100 |
| `ack` | Wartezeit auf die erste Quittung in ms | 1500 |
| `txpower` | Sendeleistung in dBm | 8 |
| `pin` | Trigger-Pin: 0 aus, 1 Ausgang (Generator), 2 Eingang | 0 |

Trigger-Pin: P1.00 (D0) am XIAO, P0.06 (Aufdruck „006“) am nice!nano. Verbindet man beide Knoten darüber (einer Ausgang, einer Eingang, gemeinsame Masse), stempeln beide dasselbe Ereignis; der Unterschied der Zeitstempel ist der Zeitfehler.
