#!/usr/bin/env python3
"""Auswertung eines Messlaufs von mt_server.py (nur Standardbibliothek).

Aufruf: python mt_analyze.py <Verzeichnis> [--json]

Liest sync.csv, ev.csv und hb.csv. Zuerst entsteht je Einheit und Neustart (unit, boot) ein
Zeitmodell aus dem Zeitabgleich, damit werden dann die Zeitstempel der Ereignisse in Pi-Zeit
umgerechnet. Mit --json landen die Kennwerte zusätzlich in <Verzeichnis>/summary.json.
"""
import csv
import json
import math
import os
import sys
from bisect import bisect_right
from collections import defaultdict

d = sys.argv[1]


def rows(name):
    """Eine CSV-Datei des Messlaufs lesen.

    Args:
        name: Dateiname im Verzeichnis des Laufs.

    Returns:
        Zeilen als dict (alle Werte Text); leere Liste, wenn die Datei fehlt.
    """
    p = os.path.join(d, name)
    if not os.path.exists(p):
        return []
    with open(p, newline="") as f:
        return list(csv.DictReader(f))


def pct(v, p):
    """Perzentil mit linearer Interpolation zwischen den Nachbarwerten.

    Args:
        v: Werte, unsortiert.
        p: Perzentil 0 bis 100.

    Returns:
        Wert in der Einheit von v, NaN bei leerer Liste.
    """
    if not v:
        return float("nan")
    s = sorted(v)
    k = (len(s) - 1) * p / 100
    lo, hi = math.floor(k), math.ceil(k)
    return s[lo] + (s[hi] - s[lo]) * (k - lo)


def stats(v, unit=""):
    """Kennwerte einer Messreihe als Textzeile (Gegenstück für JSON: sdict).

    Args:
        v: Werte.
        unit: Einheit, wird unverändert angehängt.

    Returns:
        Anzahl, Minimum, Median, Mittel, Standardabweichung (Grundgesamtheit), p95, p99, Maximum.
    """
    if not v:
        return "n=0"
    m = sum(v) / len(v)
    sd = math.sqrt(sum((x - m) ** 2 for x in v) / len(v))
    return (f"n={len(v)} min={min(v):.2f} p50={pct(v, 50):.2f} mean={m:.2f} sd={sd:.2f} "
            f"p95={pct(v, 95):.2f} p99={pct(v, 99):.2f} max={max(v):.2f}{unit}")


def sdict(v):
    """Dieselben Kennwerte wie stats als dict für summary.json; bei leerer Liste nur ``n``."""
    if not v:
        return {"n": 0}
    m = sum(v) / len(v)
    return {"n": len(v), "min": min(v), "p50": pct(v, 50), "mean": m,
            "sd": math.sqrt(sum((x - m) ** 2 for x in v) / len(v)),
            "p95": pct(v, 95), "p99": pct(v, 99), "max": max(v)}


res = {}  # Kennwerte für summary.json
out = []  # Textzeilen, am Ende in einem Stück ausgegeben
P = out.append

# ---------- Zeitabgleich ----------
# t1 bis t3 stehen in der Zeile der Anfrage, t4 kommt erst mit einem späteren Paket (prev_seq).
sync = rows("sync.csv")
req = {}  # (unit, boot, seq) -> (t1_us, t2_ns, t3_ns)
t4 = {}   # (unit, boot, seq) -> t4_us
for r in sync:
    k = (int(r["unit"]), int(r["boot"]))
    if r["type"] == "1":
        req[k + (int(r["seq"]),)] = (int(r["t1_us"]), int(r["t2_ns"]), int(r["t3_ns"]))
    ps = int(r["prev_seq"])
    if ps != 0xFFFF:
        t4.setdefault(k + (ps,), int(r["prev_t4_us"]))

exch = defaultdict(list)  # (unit, boot) -> [(t1, t2, t3, t4, rtt_us)]
n_req = defaultdict(int)
for k, (t1, t2, t3) in req.items():
    n_req[k[:2]] += 1
    if k in t4 and t4[k] > t1:
        rtt = (t4[k] - t1) - (t3 - t2) / 1000  # µs, ohne die Bearbeitungszeit im Pi
        exch[k[:2]].append((t1, t2, t3, t4[k], rtt))

models = {}  # (unit, boot) -> (Stützpunkte, Mittel x, Mittel y, Steigung in ns je µs)
for k, ex in sorted(exch.items()):
    ex.sort()
    bursts = [[ex[0]]]
    for e in ex[1:]:
        if e[0] - bursts[-1][-1][0] > 3_000_000:  # Pause über 3 s: neue Serie
            bursts.append([])
        bursts[-1].append(e)
    # Je Serie zählt nur der Austausch mit der kürzesten Laufzeit: er hat am wenigsten gewartet,
    # sein Fehler durch ungleiche Hin- und Rückwege ist höchstens die halbe Laufzeit.
    anchors = []
    for b in bursts:
        t1, t2, t3, t4_, rtt = min(b, key=lambda e: e[4])
        anchors.append(((t1 + t4_) / 2, (t2 + t3) / 2, rtt))  # us Einheit, ns Pi
    med = pct([a[2] for a in anchors], 50)
    good = [a for a in anchors if a[2] <= 3 * med] or anchors  # Serien mit Ausreißer weglassen
    # Gesamtgerade (kleinste Quadrate); 1000 ns je µs = gleich schnelle Uhren
    n = len(good)
    mx = sum(a[0] for a in good) / n
    my = sum(a[1] for a in good) / n
    sxx = sum((a[0] - mx) ** 2 for a in good)
    slope = (sum((a[0] - mx) * (a[1] - my) for a in good) / sxx) if sxx > 0 else 1000.0
    resid = [(a[1] - (my + slope * (a[0] - mx))) / 1e6 for a in good]
    # Leave-one-out: Stützpunkt aus den Nachbarn interpolieren
    loo = []
    for i in range(1, n - 1):
        a, b, c = good[i - 1], good[i], good[i + 1]
        pred = a[1] + (c[1] - a[1]) * (b[0] - a[0]) / (c[0] - a[0])
        loo.append((pred - b[1]) / 1e6)
    models[k] = (good, mx, my, slope)
    rtts = [e[4] / 1000 for e in ex]
    P(f"\n== Zeitabgleich Einheit {k[0]} boot {k[1]:08x} ==")
    P(f"Anfragen {n_req[k]}, vollständige Austausche {len(ex)} "
      f"({100 * len(ex) / max(1, n_req[k]):.1f} %), Serien {len(bursts)}, Stützpunkte {n}")
    P(f"Laufzeit alle Austausche [ms]:   {stats(rtts)}")
    P(f"Laufzeit Serienminimum [ms]:    {stats([a[2] / 1000 for a in anchors])}")
    P(f"Drift gegen Pi: {(slope / 1000 - 1) * 1e6:+.2f} ppm")
    P(f"Rest um Gesamtgerade [ms]:      {stats(resid)}")
    P(f"Leave-one-out-Fehler [ms]:      {stats(loo)}")
    res[f"sync_{k[0]}_{k[1]:08x}"] = {
        "requests": n_req[k], "complete": len(ex), "bursts": len(bursts),
        "rtt_ms": sdict(rtts), "rtt_min_ms": sdict([a[2] / 1000 for a in anchors]),
        "drift_ppm": (slope / 1000 - 1) * 1e6, "resid_ms": sdict(resid), "loo_ms": sdict(loo)}


def to_pi_ns(k, t_us):
    """Einheitenzeit -> Pi-Zeit, stückweise linear, außen mit der Gesamtgeraden.

    Args:
        k: (unit, boot); jede Epoche hat ihre eigene Uhr und damit ihr eigenes Modell.
        t_us: Einheitenzeit in µs.

    Returns:
        Pi-Zeit in ns seit 1970, None ohne Zeitabgleich in dieser Epoche.
    """
    if k not in models:
        return None
    good, mx, my, slope = models[k]
    xs = [a[0] for a in good]
    i = bisect_right(xs, t_us)
    if i == 0:
        return good[0][1] + slope * (t_us - good[0][0])
    if i == len(good):
        return good[-1][1] + slope * (t_us - good[-1][0])
    a, b = good[i - 1], good[i]
    return a[1] + (b[1] - a[1]) * (t_us - a[0]) / (b[0] - a[0])


# ---------- Ereignisse ----------
ev = rows("ev.csv")
first = {}                # (unit, boot, seq) -> Zeile des ersten Empfangs
att = defaultdict(list)   # (unit, boot, seq) -> Versuchsnummern in der Reihenfolge des Empfangs
for r in ev:
    k = (int(r["unit"]), int(r["boot"]), int(r["seq"]))
    att[k].append(int(r["attempt"]))
    if k not in first:
        first[k] = r
by_unit = defaultdict(list)
for k, r in first.items():
    by_unit[k[:2]].append(r)

ev_pi = defaultdict(list)  # unit -> [(pi_ns, evsrc, level, trig)]
for k, lst in sorted(by_unit.items()):
    seqs = sorted(int(r["seq"]) for r in lst)
    missing = (seqs[-1] - seqs[0] + 1) - len(seqs)
    first_att = [att[k + (int(r["seq"]),)][0] for r in lst]
    n_dup = sum(len(att[k + (int(r["seq"]),)]) - 1 for r in lst)
    lat, lat0 = [], []
    for r in lst:
        p = to_pi_ns(k, int(r["t_ev_us"]))
        if p is None:
            continue
        l = (int(r["t_rx_ns"]) - p) / 1e6
        lat.append(l)
        if int(r["attempt"]) == 0:
            lat0.append(l)
        ev_pi[k[0]].append((p, int(r["evsrc"]), int(r["level"]), int(r["trig"])))
    hist = defaultdict(int)
    for a in first_att:
        hist[a] += 1
    P(f"\n== Ereignisse Einheit {k[0]} boot {k[1]:08x} ==")
    P(f"angekommen {len(lst)} (seq {seqs[0]}..{seqs[-1]}), fehlend {missing}, "
      f"zusätzliche Empfänge (Wiederholungen) {n_dup}")
    P(f"erster angekommener Versuch: {dict(sorted(hist.items()))}")
    P(f"Latenz Ereignis->Pi, alle [ms]:         {stats(lat)}")
    P(f"Latenz Ereignis->Pi, 1. Versuch [ms]:   {stats(lat0)}")
    res[f"ev_{k[0]}_{k[1]:08x}"] = {
        "received": len(lst), "missing": missing, "extra_rx": n_dup,
        "first_attempt_hist": dict(sorted(hist.items())),
        "latency_ms": sdict(lat), "latency_first_try_ms": sdict(lat0)}

# ---------- Vergleich zweier Knoten an derselben Flanke ----------
# Quelle 1 = Generator (Pin-Ausgang), 2 = Eingang; beide Pins sind miteinander verbunden.
gen = sorted((p, u) for u, l in ev_pi.items() for (p, s, _, _) in l if s == 1)
inp = sorted((p, u) for u, l in ev_pi.items() for (p, s, _, _) in l if s == 2)
if gen and inp:
    xs = [p for p, _ in inp]
    diffs = []
    unmatched = 0
    for p, _ in gen:
        i = bisect_right(xs, p)
        cand = [xs[j] for j in (i - 1, i) if 0 <= j < len(xs)]
        best = min(cand, key=lambda x: abs(x - p))
        if abs(best - p) < 400e6:  # 400 ms, sonst gilt die Flanke als verloren
            diffs.append((best - p) / 1e6)
        else:
            unmatched += 1
    ad = [abs(x) for x in diffs]
    P("\n== Zeitstempelvergleich: dieselbe Flanke auf zwei Knoten ==")
    P(f"Flanken Generator {len(gen)}, Eingang {len(inp)}, zugeordnet {len(diffs)}, "
      f"ohne Partner {unmatched}")
    P(f"Differenz Eingang - Generator [ms]: {stats(diffs)}")
    P(f"Betrag [ms]:                        {stats(ad)}")
    if ad:
        P(f"Anteil < 1 ms: {100 * sum(a < 1 for a in ad) / len(ad):.1f} %, "
          f"< 10 ms: {100 * sum(a < 10 for a in ad) / len(ad):.1f} %, "
          f"< 100 ms: {100 * sum(a < 100 for a in ad) / len(ad):.1f} %")
    res["pair"] = {"gen": len(gen), "inp": len(inp), "matched": len(diffs),
                   "diff_ms": sdict(diffs), "abs_ms": sdict(ad)}

# ---------- Herzschlag ----------
hb = rows("hb.csv")
hbu = defaultdict(list)
for r in hb:
    hbu[(int(r["unit"]), int(r["boot"]))].append(r)
for k, lst in sorted(hbu.items()):
    seqs = [int(r["seq"]) for r in lst]
    # Die Einheit nummeriert nur Herzschläge, die sie im Netz sendet: Abrisse zählen nicht als Verlust.
    sent = max(seqs) - min(seqs) + 1
    t = [int(r["t_rx_ns"]) / 1e9 for r in lst]
    gaps = [b - a for a, b in zip(t, t[1:])]
    med = pct(gaps, 50) if gaps else 1.0  # tatsächlicher Takt; einzelne Verluste sind keine Lücke
    outages = [(a, b - a) for a, b in zip(t, t[1:]) if b - a > max(3.5 * med, 3.5)]
    parents = []  # Wechsel von Rolle oder Parent mit Zeitpunkt
    for r in lst:
        st = (r["role"], r["sleepy"], r["rloc16"], r["parent"])
        if not parents or parents[-1][1] != st:
            parents.append((int(r["t_rx_ns"]) / 1e9, st))
    rssi = [int(r["rssi_avg"]) for r in lst if r["rssi_avg"] != "127"]  # 127 = unbekannt
    last = lst[-1]
    P(f"\n== Herzschlag Einheit {k[0]} boot {k[1]:08x} ==")
    P(f"gesendet (seq-Spanne) {sent}, angekommen {len(set(seqs))}, "
      f"Verlust {100 * (1 - len(set(seqs)) / sent):.2f} %, Dauer {t[-1] - t[0]:.0f} s")
    P(f"RSSI zum Parent (Mittel): {stats(rssi, ' dBm')}")
    P(f"Zähler am Ende: detach={last['detach']} parentchg={last['parentchg']} "
      f"last_outage_ms={last['last_outage_ms']} ev_retx={last['ev_retx']} "
      f"ev_failed={last['ev_failed']} tx_err={last['tx_err']} ev_dropped={last['ev_dropped']}")
    for t0, dur in outages:
        P(f"  Lücke: {dur:.1f} s ab t={t0 - t[0]:.0f} s")
    for t0, st in parents:
        P(f"  t={t0 - t[0]:7.0f} s: Rolle {st[0]} sleepy {st[1]} rloc {st[2]} parent {st[3]}")
    res[f"hb_{k[0]}_{k[1]:08x}"] = {
        "sent": sent, "received": len(set(seqs)), "loss_pct": 100 * (1 - len(set(seqs)) / sent),
        "duration_s": t[-1] - t[0], "rssi": sdict(rssi),
        "outages_s": [round(x[1], 1) for x in outages],
        "last_outage_ms": int(last["last_outage_ms"]), "detach": int(last["detach"])}

print("\n".join(out))
if "--json" in sys.argv:
    with open(os.path.join(d, "summary.json"), "w") as f:
        json.dump(res, f, indent=1)
