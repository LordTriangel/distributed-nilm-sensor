#!/bin/bash
# Testdienst für einen Messlauf (neu) starten: pi_run.sh <laufname> [--drop 0.3]
cd ~/meshtest || exit 1
pkill -f '[m]t_server.py' && sleep 0.5
run=$1
shift
setsid nohup python3 mt_server.py "$run" "$@" > "server_$run.log" 2>&1 < /dev/null &
sleep 1
cat "server_$run.log"
