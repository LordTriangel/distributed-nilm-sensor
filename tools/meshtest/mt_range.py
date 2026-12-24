#!/usr/bin/env python3
"""Reichweitentest auswerten: Herzschläge einer Einheit je Marker (Taster am XIAO).

Aufruf: python3 mt_range.py <Verzeichnis> [unit]
Je Marker-Abschnitt: Dauer, gesendete und angekommene Herzschläge, Verlust,
RSSI zum Parent (Sicht der Einheit), Parent und Abrisse. Liest hb.csv von mt_server.py;
ohne Angabe gilt Einheit 3 (Kennung aus firmware/meshtest/oled.conf).
"""
import csv
import os
import sys
from collections import OrderedDict

d = sys.argv[1]
unit = sys.argv[2] if len(sys.argv) > 2 else "3"
rows = [r for r in csv.DictReader(open(os.path.join(d, "hb.csv"))) if r["unit"] == unit]
if not rows:
    sys.exit("keine Herzschläge von Einheit " + unit)

# (boot, Markernummer) -> Herzschläge, in der Reihenfolge der Messung
seg = OrderedDict()
for r in rows:
    seg.setdefault((r["boot"], int(r.get("marker") or 0)), []).append(r)

print(f"Einheit {unit}: {len(rows)} Herzschläge, {len(seg)} Abschnitte")
print("Boot      Marker  Dauer  gesendet  angekommen  Verlust  RSSI min/mittel/max  Parent     Abrisse")
prev_seq = {}  # boot -> letzte Nummer des vorigen Abschnitts
for (boot, m), lst in seg.items():
    seqs = [int(r["seq"]) for r in lst]
    # Verluste an der Grenze zweier Abschnitte zählen zum neuen Abschnitt
    first = prev_seq.get(boot, seqs[0] - 1) + 1
    sent = seqs[-1] - first + 1
    prev_seq[boot] = seqs[-1]
    rssi = [int(r["rssi_avg"]) for r in lst if r["rssi_avg"] != "127"]  # 127 = unbekannt
    parents = sorted(set(r["parent"] for r in lst))
    dur = (int(lst[-1]["t_rx_ns"]) - int(lst[0]["t_rx_ns"])) / 1e9
    det = int(lst[-1]["detach"]) - int(lst[0]["detach"])
    rs = f"{min(rssi)}/{sum(rssi) / len(rssi):.0f}/{max(rssi)}" if rssi else "-"
    print(f"{int(boot):08x}  M{m:<5}  {dur:4.0f}s  {sent:8}  {len(seqs):10}  "
          f"{100 * (1 - len(seqs) / max(1, sent)):6.1f}%  {rs:>19}  {','.join(parents):9}  {det}")
