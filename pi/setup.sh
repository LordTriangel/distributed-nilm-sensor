#!/usr/bin/env bash
# Einrichtung der Pi-Dienste (Softwareplan 6.1/6.2). Einmal als root auf dem Pi ausführen:
#   sudo ./setup.sh
# Legt den Benutzer nilm, das venv /opt/nilm und die systemd-Units an. OTBR und chrony
# richtet das Skript nicht ein (siehe README). Mehrfaches Ausführen ist unschädlich und zugleich
# der Weg für ein Update: die laufenden Dienste werden am Ende neu gestartet.
set -euo pipefail

[[ $EUID -eq 0 ]] || { echo "bitte mit sudo ausführen" >&2; exit 1; }
here="$(cd "$(dirname "$0")" && pwd)"

# Prüft eine IPv6-Adresse, an die sich ein Dienst binden kann ("::" zählt nicht dazu).
ist_ipv6() {
  python3 -c 'import ipaddress, sys
sys.exit(ipaddress.IPv6Address(sys.argv[1]).is_unspecified)' "$1" 2>/dev/null
}

# Bindeadresse der Dienste: ML-EID des OTBR. Vor allen Änderungen am System ermittelt, damit ein Abbruch
# nichts Halbes hinterlässt. Eine vorhandene Datei bleibt unverändert, so überstehen eigene Einstellungen ein
# Update. ot-ctl meldet Fehler nur im Text (Rückgabewert 0) und beendet Zeilen mit CR LF.
mleid=""
if [[ ! -f /etc/default/nilm ]]; then
  mleid="$(ot-ctl ipaddr mleid 2>/dev/null | head -n1 | tr -d '\r' || true)"
  if ! ist_ipv6 "$mleid"; then
    # Ersatzweise auf :: zu hören, öffnete die Dienste unbemerkt für das WLAN.
    echo "Abbruch: ot-ctl nennt keine gültige ML-EID (Antwort: „${mleid:-keine}“)." >&2
    echo "Läuft otbr-agent, und ist das Thread-Netz gebildet? Prüfen mit: sudo ot-ctl ipaddr mleid" >&2
    echo "Oder /etc/default/nilm von Hand anlegen: NILM_COAP_HOST=<Adresse>" >&2
    exit 1
  fi
fi

# Dienstbenutzer ohne Anmeldung; ihm gehört nur das Datenverzeichnis
id nilm >/dev/null 2>&1 || useradd --system --home-dir /var/lib/nilm --shell /usr/sbin/nologin nilm
install -d -o nilm -g nilm /var/lib/nilm

# eigenes venv: unabhängig von den Python-Paketen des Betriebssystems
python3 -m venv /opt/nilm
/opt/nilm/bin/pip install --upgrade "$here"

if [[ -n "$mleid" ]]; then
  echo "NILM_COAP_HOST=$mleid" > /etc/default/nilm
  echo "/etc/default/nilm angelegt: NILM_COAP_HOST=$mleid"
fi

# Datenbanken als nilm anlegen, damit die Dateien dem Dienstbenutzer gehören
sudo -u nilm /opt/nilm/bin/nilm initdb --db /var/lib/nilm/nilm.db
install -m 644 "$here"/systemd/nilm-*.service "$here"/systemd/nilm-*.timer /etc/systemd/system/
systemctl daemon-reload
units=(nilm-ingest.service nilm-timed.service nilm-proc.timer nilm-chan.timer nilm-backup.timer)
systemctl enable "${units[@]}"
# restart startet auch, was noch nicht läuft. enable --now ließe laufende Dienste mit dem alten Code weiterlaufen.
systemctl restart "${units[@]}"
# Nur Anzeige: status endet mit einem Fehler, wenn ein Dienst nicht läuft oder head die Ausgabe vorher schließt.
systemctl --no-pager status "${units[@]}" | head -n 40 || true

# nilm-timed antwortet nur, wenn der Kernel die Uhr als synchron führt. chrony meldet ihm das
# nur mit der Einstellung rtcsync.
if ! grep -qsE '^[[:space:]]*rtcsync' /etc/chrony/chrony.conf /etc/chrony/conf.d/*.conf; then
  echo "ACHTUNG: rtcsync fehlt in /etc/chrony/chrony.conf, nilm-timed würde nie antworten" >&2
fi
