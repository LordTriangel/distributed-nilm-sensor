#!/bin/bash
# Testdienst für einen Messlauf (neu) starten: pi_run.sh <laufname> [--drop 0.3]
# Voraussetzungen: läuft auf dem Pi, mt_server.py liegt in ~/meshtest.
# Ausgabe: CSV-Dateien in ~/meshtest/<laufname>, Meldungen in server_<laufname>.log. Ein zweiter
# Lauf mit demselben Namen hängt an die CSV-Dateien an.
cd ~/meshtest || exit 1
# [m] statt m: das Muster soll nicht auf den eigenen pkill-Aufruf passen
pkill -f '[m]t_server.py' && sleep 0.5
run=$1
shift
# von der SSH-Sitzung lösen, damit der Dienst nach dem Abmelden weiterläuft
setsid nohup python3 mt_server.py "$run" "$@" > "server_$run.log" 2>&1 < /dev/null &
sleep 1
cat "server_$run.log"
