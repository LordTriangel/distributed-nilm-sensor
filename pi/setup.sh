#!/usr/bin/env bash
# Einrichtung der Pi-Dienste (Softwareplan 6.1/6.2). Einmal als root auf dem Pi ausführen:
#   sudo ./setup.sh
# Legt den Benutzer nilm, das venv /opt/nilm und die systemd-Units an. OTBR und chrony
# richtet das Skript nicht ein (siehe README). Mehrfaches Ausführen ist unschädlich.
set -euo pipefail

[[ $EUID -eq 0 ]] || { echo "bitte mit sudo ausführen" >&2; exit 1; }
here="$(cd "$(dirname "$0")" && pwd)"

# Dienstbenutzer ohne Anmeldung; ihm gehört nur das Datenverzeichnis
id nilm >/dev/null 2>&1 || useradd --system --home-dir /var/lib/nilm --shell /usr/sbin/nologin nilm
install -d -o nilm -g nilm /var/lib/nilm

# eigenes venv: unabhängig von den Python-Paketen des Betriebssystems
python3 -m venv /opt/nilm
/opt/nilm/bin/pip install --upgrade "$here"

# Bindeadresse der Dienste: ML-EID des OTBR, ersatzweise :: (alle Schnittstellen). Eine vorhandene Datei
# bleibt unverändert, damit eigene Einstellungen ein Update überstehen.
if [[ ! -f /etc/default/nilm ]]; then
  mleid="$(ot-ctl ipaddr mleid 2>/dev/null | head -n1 || true)"
  echo "NILM_COAP_HOST=${mleid:-::}" > /etc/default/nilm
  echo "/etc/default/nilm angelegt: NILM_COAP_HOST=${mleid:-::}"
fi

# Datenbanken als nilm anlegen, damit die Dateien dem Dienstbenutzer gehören
sudo -u nilm /opt/nilm/bin/nilm initdb --db /var/lib/nilm/nilm.db
install -m 644 "$here"/systemd/nilm-*.service "$here"/systemd/nilm-*.timer /etc/systemd/system/
systemctl daemon-reload
systemctl enable --now nilm-ingest.service nilm-timed.service nilm-proc.timer nilm-chan.timer nilm-backup.timer
systemctl --no-pager status nilm-ingest.service nilm-timed.service nilm-proc.timer | head -n 30

# nilm-timed antwortet nur, wenn der Kernel die Uhr als synchron führt. chrony meldet ihm das
# nur mit der Einstellung rtcsync.
if ! grep -qsE '^[[:space:]]*rtcsync' /etc/chrony/chrony.conf /etc/chrony/conf.d/*.conf; then
  echo "ACHTUNG: rtcsync fehlt in /etc/chrony/chrony.conf, nilm-timed würde nie antworten" >&2
fi
