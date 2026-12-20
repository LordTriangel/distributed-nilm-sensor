#!/usr/bin/env bash
# Einrichtung der Pi-Dienste (Softwareplan 6.1/6.2). Einmal als root auf dem Pi ausführen:
#   sudo ./setup.sh
# Legt den Benutzer nilm, das venv /opt/nilm und die systemd-Units an. OTBR und chrony
# richtet das Skript nicht ein (siehe README). Mehrfaches Ausführen ist unschädlich.
set -euo pipefail

[[ $EUID -eq 0 ]] || { echo "bitte mit sudo ausführen" >&2; exit 1; }
here="$(cd "$(dirname "$0")" && pwd)"

id nilm >/dev/null 2>&1 || useradd --system --home-dir /var/lib/nilm --shell /usr/sbin/nologin nilm
install -d -o nilm -g nilm /var/lib/nilm

python3 -m venv /opt/nilm
/opt/nilm/bin/pip install --upgrade "$here"

if [[ ! -f /etc/default/nilm ]]; then
  mleid="$(ot-ctl ipaddr mleid 2>/dev/null | head -n1 || true)"
  echo "NILM_COAP_HOST=${mleid:-::}" > /etc/default/nilm
  echo "/etc/default/nilm angelegt: NILM_COAP_HOST=${mleid:-::}"
fi

sudo -u nilm /opt/nilm/bin/nilm initdb --db /var/lib/nilm/nilm.db
install -m 644 "$here"/systemd/nilm-*.service "$here"/systemd/nilm-proc.timer /etc/systemd/system/
systemctl daemon-reload
systemctl enable --now nilm-ingest.service nilm-timed.service nilm-proc.timer
systemctl --no-pager status nilm-ingest.service nilm-timed.service nilm-proc.timer | head -n 30
