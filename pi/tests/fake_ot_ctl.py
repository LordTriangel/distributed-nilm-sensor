"""Nachgebildetes ot-ctl für test_chan.py; Ausgabeformate nach dem Quelltext von OpenThread (cli.cpp,
cli_commissioner.cpp). Der Rückgabewert ist wie beim Original immer 0."""

import sys

QUIET, NOISY = 20, 15  # Kanal 20 ist ruhig, Kanal 15 gestört; darauf bauen die Erwartungen in test_chan.py


def answer(cmd: str) -> str:
    """Antwort auf einen Befehl der OpenThread-Kommandozeile, Unbekanntes als ``Error 35``."""
    w = cmd.split()
    if w[:2] == ["scan", "energy"]:
        ch = int(w[3])
        dbm = {QUIET: -95, NOISY: -60}.get(ch, -80)
        return f"| Ch | RSSI |\n+----+------+\n| {ch} | {dbm:4d} |\nDone"
    fixed = {
        "channel": "15\nDone",
        "rloc16": "0400\nDone",
        "ipaddr rloc": "fd00:db8:0:0:0:ff:fe00:400\nDone",
        "dataset active -ns": "Channel: 15\nChannel Mask: 0x07fff800\nDone",
        "channel monitor": "enabled: 1\ninterval: 41000\nthreshold: -75\nwindow: 960\ncount: 10\noccupancies:\n"
        + "\n".join(f"ch {c} (0x{0x8000 if c == NOISY else 0x0100:04x}) {50.0 if c == NOISY else 0.39:5.2f}% busy"
                    for c in range(11, 27)) + "\n\nDone",
        "router table":
        "| ID | RLOC16 | Next Hop | Path Cost | LQ In | LQ Out | Age | Extended MAC     | Link |\n"
        "+----+--------+----------+-----------+-------+--------+-----+------------------+------+\n"
        "|  1 | 0x0400 |       63 |         0 |     0 |      0 |   0 | 0011223344556677 |    0 |\n"
        "|  9 | 0x2400 |       63 |         0 |     3 |      3 |   9 | 0011223344556688 |    1 |\n\nDone",
        "commissioner start": "Commissioner: petitioning\nDone\nCommissioner: active",
        "commissioner stop": "Commissioner: disabled\nDone",
    }
    return fixed.get(cmd, "Error 35: InvalidCommand")


# Mit Argumenten ein einzelner Befehl (OtCtl.run), sonst eine offene Sitzung über stdin (router_energy). Die
# Energieberichte kommen wie beim Original erst nach "Done".
if len(sys.argv) > 1:
    print(answer(" ".join(sys.argv[1:])))
else:
    for line in sys.stdin:
        cmd = line.strip()
        if cmd.startswith("commissioner energy"):
            print("Done")
            for _ in range(int(cmd.split()[3])):
                print("Energy: 07fff800 " + " ".join({QUIET: "-90", NOISY: "-55"}.get(c, "-70") for c in range(11, 27)))
        else:
            print(answer(cmd))
        sys.stdout.flush()
